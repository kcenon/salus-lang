#include "cpu_job_pool.hpp"
#include "../../../runtime/abi/salus_rt_pool.h"

#include <algorithm>
#include <bit>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace salus::coop {
namespace {

std::uint64_t worker_bit(unsigned worker) noexcept { return std::uint64_t{1} << worker; }
struct YieldForAwaited {};

std::atomic<const CpuJobPool::ExternalPoolOps*> g_external_pool_ops{nullptr};

std::int32_t to_rt_priority(JobPriority priority) noexcept {
    switch (priority) {
        case JobPriority::High: return SALUS_RT_PRIO_HIGH;
        case JobPriority::Low: return SALUS_RT_PRIO_LOW;
        case JobPriority::Normal: break;
    }
    return SALUS_RT_PRIO_NORMAL;
}

} // namespace

struct CpuJobPool::ExternalSubmit {
    CpuJobPool* owner = nullptr;
    std::uint64_t user_id = 0;
    std::int64_t ext_job_id = 0;
    std::int32_t rt_priority = SALUS_RT_PRIO_NORMAL;
    std::size_t grade = static_cast<std::size_t>(JobPriority::Normal);
    Claim first{};
    bool has_first = false;
    bool queued = false;
    bool running = false;
    bool cancelled = false;
    unsigned worker = 0;
    std::promise<int> result;
    std::function<int(Claim)> body;
};

void CpuJobPool::set_external_backend(const ExternalPoolOps* ops) noexcept {
    g_external_pool_ops.store(ops, std::memory_order_release);
}

CpuJobPool::CpuJobPool(unsigned workers, const WorkerPriorities& preferences, bool enable_aging)
    : priorities_(preferences), enable_aging_(enable_aging) {
    if (workers < 1 || workers > max_workers) throw std::invalid_argument("CpuJobPool needs 1 to 64 workers");
    if (!priorities_.empty() && priorities_.size() != workers)
        throw std::invalid_argument("CpuJobPool needs one priority list per worker");
    for (unsigned i = 0; i < priorities_.size(); ++i) {
        if (priorities_[i].empty()) throw std::invalid_argument("empty worker priority list");
        for (const auto priority : priorities_[i]) {
            const auto grade = static_cast<std::size_t>(priority);
            if (grade >= eligible_.size() || (eligible_[grade] & worker_bit(i)))
                throw std::invalid_argument("invalid or repeated grade in worker priority list");
            eligible_[grade] |= worker_bit(i);
        }
    }

    const ExternalPoolOps* ops = enable_aging_ ? nullptr : g_external_pool_ops.load(std::memory_order_acquire);
    if (ops && ops->create && ops->create_ordered && ops->submit_with_claim &&
        ops->cancel_pending && ops->destroy) {
        std::int32_t handle = -1;
        if (priorities_.empty()) {
            handle = ops->create(static_cast<std::int32_t>(workers));
        } else {
            std::vector<std::int32_t> flat;
            std::vector<std::int32_t> counts;
            counts.reserve(priorities_.size());
            flat.reserve(priorities_.size() * 3);
            for (const auto& list : priorities_) {
                counts.push_back(static_cast<std::int32_t>(list.size()));
                for (const auto p : list) flat.push_back(to_rt_priority(p));
            }
            handle = ops->create_ordered(static_cast<std::int32_t>(workers), flat.data(), counts.data());
        }
        if (handle < 1) {
            throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again),
                                    "failed to start kcenon worker pool");
        }
        ext_ops_ = ops;
        ext_handle_ = handle;
        if (priorities_.empty()) slots_.resize(workers);
        return;
    }

    if (priorities_.empty()) slots_.resize(workers);
    threads_.reserve(workers);
    try {
        const auto entry = priorities_.empty() ? &CpuJobPool::work : &CpuJobPool::work_ordered;
        for (unsigned i = 0; i < workers; ++i) threads_.emplace_back(entry, this, i);
    } catch (...) {
        shut_down();
        throw;
    }
}

CpuJobPool::~CpuJobPool() { shut_down(); }

void CpuJobPool::shut_down() noexcept {
    cancel_pending();
    if (ext_ops_ && ext_handle_ >= 1) {
        ext_ops_->destroy(ext_handle_);
        ext_handle_ = -1;
        std::vector<std::shared_ptr<ExternalSubmit>> leftover;
        std::vector<std::shared_ptr<ExternalSubmit>> retired;
        std::vector<std::shared_ptr<ExternalSubmit>> deferred;
        {
            std::lock_guard lock(mutex_);
            leftover.swap(ext_inflight_);
            retired.swap(ext_retired_);
            deferred.swap(ext_deferred_);
        }
        leftover.clear();
        retired.clear();
        deferred.clear();
        return;
    }
    for (std::thread& thread : threads_) thread.join();
}

std::future<int> CpuJobPool::submit(std::function<int()> body) {
    if (!priorities_.empty()) throw std::logic_error("use batch admission with worker priority lists");
    if (!body) throw std::invalid_argument("CpuJobPool::submit needs a job body");
    if (ext_ops_) {
        auto item = std::make_shared<ExternalSubmit>();
        item->owner = this;
        item->rt_priority = SALUS_RT_PRIO_NORMAL;
        item->grade = static_cast<std::size_t>(JobPriority::Normal);
        item->body = [fn = std::move(body)](Claim) { return fn(); };
        auto result = item->result.get_future();
        {
            std::lock_guard lock(mutex_);
            if (closed_) throw std::logic_error("CpuJobPool::submit after cancel_pending");
            if (ext_inflight_.size() >= slots_.size()) throw std::length_error("CpuJobPool handoff queue is full");
            item->queued = true;
            std::int64_t jid = 0;
            const std::int32_t rc = ext_ops_->submit_with_claim(
                ext_handle_, item->rt_priority, item.get(), &jid);
            if (rc == SALUS_RT_ERR_CLOSED) throw std::logic_error("CpuJobPool::submit after cancel_pending");
            if (rc == SALUS_RT_ERR_FULL) throw std::length_error("CpuJobPool handoff queue is full");
            if (rc != SALUS_RT_OK) throw std::runtime_error("CpuJobPool kcenon submit failed");
            item->ext_job_id = jid;
            ext_inflight_.push_back(std::move(item));
        }
        return result;
    }

    auto job = std::make_unique<Handoff>();
    job->body = [fn = std::move(body)](Claim) { return fn(); };
    auto result = job->result.get_future();
    {
        std::lock_guard lock(mutex_);
        if (closed_) throw std::logic_error("CpuJobPool::submit after cancel_pending");
        if (queued_ == slots_.size()) throw std::length_error("CpuJobPool handoff queue is full");
        slots_[(head_ + queued_) % slots_.size()] = std::move(job);
        ++queued_;
    }
    wake_.notify_one();
    return result;
}

// 워커가 잠금 안에서 가져갈 수 있도록 잡 묶음을 등급별 큐에 넣는다. 호출자에게 주는 future는 제출한 잡과 대응해야 한다.
std::vector<std::future<int>> CpuJobPool::submit_prioritized(std::uint64_t awaited, std::vector<Job> jobs) {
    if (priorities_.empty()) throw std::logic_error("batch admission needs worker priority lists");
    if (jobs.size() > kJobLimit) throw std::length_error("CPU job batch exceeds queue capacity");
    if (ext_ops_) {
        std::vector<std::shared_ptr<ExternalSubmit>> batch;
        std::vector<std::future<int>> results;
        batch.reserve(jobs.size());
        results.reserve(jobs.size());
        for (auto& job : jobs) {
            const auto grade = static_cast<std::size_t>(job.priority);
            if (!job.body || grade >= eligible_.size() || !eligible_[grade])
                throw std::invalid_argument("CPU job needs a callback and an eligible worker");
            auto item = std::make_shared<ExternalSubmit>();
            item->owner = this;
            item->user_id = job.id;
            item->rt_priority = to_rt_priority(job.priority);
            item->grade = grade;
            item->body = std::move(job.body);
            results.push_back(item->result.get_future());
            batch.push_back(std::move(item));
        }
        std::vector<std::shared_ptr<ExternalSubmit>> rolled_back;
        std::vector<std::function<int(Claim)>> dropped_bodies;
        std::vector<std::promise<int>> dropped_promises;
        std::vector<std::int64_t> to_cancel;
        int fail_rc = SALUS_RT_OK;
        {
            std::lock_guard lock(mutex_);
            if (closed_) throw std::logic_error("CpuJobPool::submit_prioritized after cancel_pending");
            const std::size_t pending_now = ext_ops_->queued_count
                ? static_cast<std::size_t>(std::max<std::int32_t>(0, ext_ops_->queued_count(ext_handle_)))
                : 0;
            if (!batch.empty() && pending_now + ext_deferred_.size() + batch.size() > kJobLimit)
                throw std::length_error("CpuJobPool prioritized handoff queue is full");
            awaited_ = awaited;
            for (auto& item : batch) {
                item->queued = true;
                std::int64_t jid = 0;
                const std::int32_t rc = ext_ops_->submit_with_claim(
                    ext_handle_, item->rt_priority, item.get(), &jid);
                if (rc != SALUS_RT_OK) {
                    fail_rc = rc;
                    for (auto it = ext_inflight_.begin(); it != ext_inflight_.end();) {
                        auto& prev = *it;
                        if (std::find(batch.begin(), batch.end(), prev) != batch.end()) {
                            prev->cancelled = true;
                            if (prev->ext_job_id > 0) to_cancel.push_back(prev->ext_job_id);
                            dropped_bodies.push_back(std::move(prev->body));
                            dropped_promises.push_back(std::move(prev->result));
                            if (!prev->running) {
                                rolled_back.push_back(prev);
                                ext_retired_.push_back(std::move(prev));
                            }
                            it = ext_inflight_.erase(it);
                        } else {
                            ++it;
                        }
                    }
                    break;
                }
                item->ext_job_id = jid;
                ext_inflight_.push_back(item);
            }
            if (fail_rc == SALUS_RT_OK) {
                awaited_workers_.store(ext_queued_workers(awaited_), std::memory_order_relaxed);
                if (!ext_deferred_.empty() && awaited_workers_.load(std::memory_order_relaxed) == 0) {
                    flush_external_deferred();
                }
            }
        }
        if (fail_rc != SALUS_RT_OK) {
            if (ext_ops_->cancel_job) {
                for (const std::int64_t jid : to_cancel) ext_ops_->cancel_job(ext_handle_, jid);
            }
            batch.clear();
            rolled_back.clear();
            dropped_bodies.clear();
            dropped_promises.clear();
            if (fail_rc == SALUS_RT_ERR_CLOSED) throw std::logic_error("CpuJobPool::submit_prioritized after cancel_pending");
            if (fail_rc == SALUS_RT_ERR_FULL) throw std::length_error("CpuJobPool prioritized handoff queue is full");
            throw std::runtime_error("CpuJobPool kcenon submit failed");
        }
        return results;
    }

    std::array<Lane, job_priority_names.size()> batch;
    std::vector<std::future<int>> results;
    results.reserve(jobs.size());
    for (auto& job : jobs) {
        const auto grade = static_cast<std::size_t>(job.priority);
        if (!job.body || grade >= eligible_.size() || !eligible_[grade])
            throw std::invalid_argument("CPU job needs a callback and an eligible worker");
        auto& handoff = batch[grade].emplace_back();
        handoff.id = job.id;
        handoff.priority = job.priority;
        handoff.body = std::move(job.body);
        results.push_back(handoff.result.get_future());
    }
    bool wake = !jobs.empty();
    {
        std::lock_guard lock(mutex_);
        if (closed_) throw std::logic_error("CpuJobPool::submit_prioritized after cancel_pending");
        std::size_t queued = 0;
        for (const auto& lane : lanes_) queued += lane.size();
        if (!jobs.empty() && queued + jobs.size() > kJobLimit)
            throw std::length_error("CpuJobPool prioritized handoff queue is full");
        // 할당과 검증이 끝났다. 워커는 이 배치의 모든 등급을 함께 본다.
        for (std::size_t i = 0; i < lanes_.size(); ++i) {
            for (auto& item : batch[i]) {
                item.enqueue_seq = ++enqueue_seq_;
                item.enqueued_at_dispatch = dispatches_;
            }
            lanes_[i].splice(lanes_[i].end(), batch[i]);
        }
        wake |= awaited != awaited_;
        awaited_ = awaited;
        awaited_workers_.store(queued_workers(awaited), std::memory_order_relaxed);
    }
    if (wake) wake_.notify_all(); // 이제 워커가 새 작업을 가져가거나 연기된 작업을 재개할 수 있다.
    return results;
}

bool CpuJobPool::cancel_queued_if_pending(std::uint64_t id) {
    if (ext_ops_) {
        std::shared_ptr<ExternalSubmit> discarded;
        {
            std::lock_guard lock(mutex_);
            for (auto it = ext_deferred_.begin(); it != ext_deferred_.end(); ++it) {
                if ((*it)->user_id == id) {
                    discarded = std::move(*it);
                    ext_deferred_.erase(it);
                    return true;
                }
            }
            for (auto it = ext_inflight_.begin(); it != ext_inflight_.end(); ++it) {
                auto& item = *it;
                if (item->user_id == id && item->queued && !item->running && ext_ops_->cancel_job &&
                    ext_ops_->cancel_job(ext_handle_, item->ext_job_id) == SALUS_RT_OK) {
                    discarded = std::move(item);
                    ext_inflight_.erase(it);
                    if (id == awaited_) awaited_workers_.store(0, std::memory_order_relaxed);
                    return true;
                }
            }
        }
        discarded.reset();
        return false;
    }

    Lane discarded;
    std::lock_guard lock(mutex_);
    for (auto& lane : lanes_) {
        const auto job = std::ranges::find(lane, id, &Handoff::id);
        if (job != lane.end()) {
            discarded.splice(discarded.end(), lane, job);
            if (id == awaited_) {
                awaited_workers_.store(0, std::memory_order_relaxed);
                wake_.notify_all();
            }
            return true;
        }
    }
    return false;
}

void CpuJobPool::cancel_queued(std::uint64_t id) {
    if (ext_ops_) {
        std::shared_ptr<ExternalSubmit> discarded;
        {
            std::lock_guard lock(mutex_);
            for (const auto& item : ext_inflight_) {
                if (item->user_id == id) item->cancelled = true;
            }
            for (auto it = ext_deferred_.begin(); it != ext_deferred_.end(); ++it) {
                if ((*it)->user_id == id) {
                    discarded = std::move(*it);
                    ext_deferred_.erase(it);
                    break;
                }
            }
            if (!discarded) {
                for (auto it = ext_inflight_.begin(); it != ext_inflight_.end(); ++it) {
                    if ((*it)->user_id == id && (*it)->queued && !(*it)->running && ext_ops_->cancel_job &&
                        ext_ops_->cancel_job(ext_handle_, (*it)->ext_job_id) == SALUS_RT_OK) {
                        discarded = std::move(*it);
                        ext_inflight_.erase(it);
                        if (id == awaited_) awaited_workers_.store(0, std::memory_order_relaxed);
                        break;
                    }
                }
            }
        }
        discarded.reset();
        return;
    }

    Lane discarded;
    std::lock_guard lock(mutex_);
    for (auto* job : running_)
        if (job && job->id == id) job->cancelled = true; // 안전 지점에서 다시 대기열에 넣으려는 중일 수 있다.
    for (auto& lane : lanes_) {
        const auto job = std::ranges::find(lane, id, &Handoff::id);
        if (job != lane.end()) {
            discarded.splice(discarded.end(), lane, job);
            if (id == awaited_) {
                awaited_workers_.store(0, std::memory_order_relaxed);
                wake_.notify_all();
            }
            break;
        }
    }
    // lock이 discarded보다 먼저 소멸되므로 캡처 소멸자는 대기열이 잠긴 상태에서 실행되지 않는다.
}

void CpuJobPool::yield_for_awaited(unsigned worker) {
    if (worker >= priorities_.size()) throw std::out_of_range("invalid priority worker");
    const auto bit = worker_bit(worker);
    if (!(awaited_workers_.load(std::memory_order_relaxed) & bit)) return;
    std::lock_guard lock(mutex_);
    const auto eligible = awaited_workers_.load(std::memory_order_relaxed);
    if ((eligible & bit) && !(eligible & ~busy_workers_)) throw YieldForAwaited{};
}

// 큐를 닫아 새 배정을 멈춘다. 캡처 해제에서 다른 코드를 호출할 수 있으므로 락이 풀린 뒤 폐기할 콜백을 파괴한다.
void CpuJobPool::cancel_pending() noexcept {
    if (ext_ops_ && ext_handle_ >= 1) {
        std::vector<std::shared_ptr<ExternalSubmit>> deferred_only;
        std::vector<std::function<int(Claim)>> dropped_bodies;
        std::vector<std::promise<int>> dropped_promises;
        std::int32_t handle = -1;
        {
            std::lock_guard lock(mutex_);
            handle = ext_handle_;
            closed_ = true;
            awaited_workers_.store(0, std::memory_order_relaxed);
            deferred_only.swap(ext_deferred_);
            for (auto it = ext_inflight_.begin(); it != ext_inflight_.end();) {
                auto& item = *it;
                item->cancelled = true;
                if (!item->running) {
                    dropped_bodies.push_back(std::move(item->body));
                    dropped_promises.push_back(std::move(item->result));
                    ext_retired_.push_back(std::move(item));
                    it = ext_inflight_.erase(it);
                } else {
                    ++it;
                }
            }
        }
        if (ext_ops_->cancel_pending && handle >= 1) ext_ops_->cancel_pending(handle);
        deferred_only.clear();
        dropped_bodies.clear();
        dropped_promises.clear();
        return;
    }

    std::vector<std::unique_ptr<Handoff>> discarded;
    Lane ordered;
    {
        std::lock_guard lock(mutex_);
        closed_ = true;
        discarded.swap(slots_);
        head_ = queued_ = 0;
        for (auto& lane : lanes_) ordered.splice(ordered.end(), lane);
        awaited_workers_.store(0, std::memory_order_relaxed);
    }
    wake_.notify_all();
}

unsigned CpuJobPool::peak_active() const noexcept {
    if (ext_ops_ && ext_handle_ >= 1 && ext_ops_->peak_active) {
        const auto v = ext_ops_->peak_active(ext_handle_);
        return v > 0 ? static_cast<unsigned>(v) : 0u;
    }
    return peak_.load();
}

std::uint64_t CpuJobPool::claims() const noexcept {
    if (ext_ops_ && ext_handle_ >= 1 && ext_ops_->claims) {
        const auto v = ext_ops_->claims(ext_handle_);
        return v > 0 ? static_cast<std::uint64_t>(v) : 0u;
    }
    return claims_.load();
}

std::size_t CpuJobPool::queued_count() noexcept {
    if (ext_ops_ && ext_handle_ >= 1 && ext_ops_->queued_count) {
        std::lock_guard lock(mutex_);
        const auto v = ext_ops_->queued_count(ext_handle_);
        return (v > 0 ? static_cast<std::size_t>(v) : 0u) + ext_deferred_.size();
    }
    std::lock_guard lock(mutex_);
    std::size_t total = queued_;
    for (const auto& lane : lanes_) total += lane.size();
    return total;
}

void CpuJobPool::flush_external_deferred() noexcept {
    if (closed_ || !ext_ops_ || ext_handle_ < 1) return;
    std::vector<std::shared_ptr<ExternalSubmit>> ready;
    ready.swap(ext_deferred_);
    for (auto& item : ready) {
        if (item->cancelled) continue;
        item->queued = true;
        std::int64_t jid = 0;
        if (ext_ops_->submit_with_claim(
                ext_handle_, item->rt_priority, item.get(), &jid) == SALUS_RT_OK) {
            item->ext_job_id = jid;
            ext_inflight_.push_back(std::move(item));
        }
    }
}

std::int32_t CpuJobPool::external_trampoline(void* ctx, std::uint32_t worker, std::uint64_t order) noexcept {
    auto* raw = static_cast<ExternalSubmit*>(ctx);
    if (!raw || !raw->owner) return 0;
    CpuJobPool* pool = raw->owner;
    std::shared_ptr<ExternalSubmit> self;
    std::function<int(Claim)> fn;
    Claim claim{worker, order};
    {
        std::lock_guard lock(pool->mutex_);
        auto inf_it = pool->ext_inflight_.end();
        for (auto it = pool->ext_inflight_.begin(); it != pool->ext_inflight_.end(); ++it) {
            if (it->get() == raw) {
                inf_it = it;
                self = *it;
                break;
            }
        }
        if (!self) {
            for (auto it = pool->ext_retired_.begin(); it != pool->ext_retired_.end(); ++it) {
                if (it->get() == raw) {
                    self = std::move(*it);
                    pool->ext_retired_.erase(it);
                    return 0;
                }
            }
            return 0;
        }
        if (self->cancelled || pool->closed_) {
            pool->ext_inflight_.erase(inf_it);
            return 0;
        }
        self->queued = false;
        self->running = true;
        self->worker = worker;
        if (!self->has_first) {
            self->has_first = true;
            self->first = claim;
        }
        claim = self->first;
        if (self->user_id == pool->awaited_) {
            pool->awaited_workers_.store(0, std::memory_order_relaxed);
        }
        pool->busy_workers_ |= worker_bit(worker);
        fn = std::move(self->body);
    }

    int value = 0;
    std::exception_ptr error;
    bool yielded = false;
    try {
        value = fn(claim);
    } catch (const YieldForAwaited&) {
        yielded = true;
    } catch (...) {
        error = std::current_exception();
    }

    if (yielded) {
        std::lock_guard lock(pool->mutex_);
        pool->busy_workers_ &= ~worker_bit(worker);
        self->running = false;
        const auto it = std::ranges::find(pool->ext_inflight_, self);
        if (!pool->closed_ && !self->cancelled) {
            self->body = std::move(fn);
            if (pool->awaited_workers_.load(std::memory_order_relaxed) != 0 && self->user_id != pool->awaited_) {
                if (it != pool->ext_inflight_.end()) pool->ext_inflight_.erase(it);
                pool->ext_deferred_.push_back(std::move(self));
            } else {
                self->queued = true;
                std::int64_t jid = 0;
                if (pool->ext_ops_->submit_with_claim(
                        pool->ext_handle_, self->rt_priority, self.get(), &jid) == SALUS_RT_OK) {
                    self->ext_job_id = jid;
                } else if (it != pool->ext_inflight_.end()) {
                    pool->ext_inflight_.erase(it);
                }
            }
        } else if (it != pool->ext_inflight_.end()) {
            pool->ext_inflight_.erase(it);
        }
        return 0;
    }

    fn = nullptr;
    {
        std::lock_guard lock(pool->mutex_);
        pool->busy_workers_ &= ~worker_bit(worker);
        self->running = false;
        const auto it = std::ranges::find(pool->ext_inflight_, self);
        if (it != pool->ext_inflight_.end()) pool->ext_inflight_.erase(it);
        if (!pool->ext_deferred_.empty() &&
            (self->user_id == pool->awaited_ || pool->awaited_workers_.load(std::memory_order_relaxed) == 0)) {
            pool->flush_external_deferred();
        }
    }
    if (error) self->result.set_exception(error);
    else self->result.set_value(value);
    return 0;
}

std::uint64_t CpuJobPool::ext_queued_workers(std::uint64_t id) const noexcept {
    for (const auto& item : ext_inflight_) {
        if (item->user_id == id && item->queued) {
            return item->has_first ? worker_bit(item->first.worker) : eligible_[item->grade];
        }
    }
    for (const auto& item : ext_deferred_) {
        if (item->user_id == id) {
            return item->has_first ? worker_bit(item->first.worker) : eligible_[item->grade];
        }
    }
    return 0;
}

void CpuJobPool::work(unsigned worker) noexcept {
    std::unique_lock lock(mutex_);
    for (;;) {
        wake_.wait(lock, [this] { return closed_ || queued_ != 0; });
        if (closed_) return;
        auto job = std::move(slots_[head_]);
        head_ = (head_ + 1) % slots_.size();
        --queued_;
        ++dispatches_;
        activate(worker);
        lock.unlock();
        execute(*job, {worker, 0});
        job.reset();
        lock.lock();
    }
}

// 배정할 잡을 워커 소유 목록으로 옮긴 뒤 잠금을 풀고 계산한다. 같은 잡이 재개되어도 최초 워커와 배정 순번은 유지한다.
void CpuJobPool::work_ordered(unsigned worker) noexcept {
    std::unique_lock lock(mutex_);
    for (;;) {
        Next next;
        wake_.wait(lock, [&] { return closed_ || (next = next_job(worker)).lane; });
        if (closed_) return;
        Lane claimed;
        claimed.splice(claimed.end(), *next.lane, next.job);
        auto& job = claimed.front();
        ++dispatches_;
        if (!job.first.order) job.first = {worker, ++claims_};
        if (job.id == awaited_) {
            awaited_workers_.store(0, std::memory_order_relaxed);
            wake_.notify_all(); // 이전에 가져간 작업은 소유 워커에서 재개될 수 있다.
        }
        running_[worker] = &job;
        activate(worker);
        lock.unlock();
        if (!execute(job, job.first)) {
            lock.lock();
            running_[worker] = nullptr;
            busy_workers_ &= ~worker_bit(worker);
            if (!closed_ && !job.cancelled) {
                next.lane->splice(next.lane->end(), claimed);
                if (job.id == awaited_) awaited_workers_.store(worker_bit(worker), std::memory_order_relaxed);
            }
            lock.unlock();
        }
        claimed.clear();
        lock.lock();
    }
}

// 현재 워커에 설정된 등급 순서로 큐를 확인한다. 일시 양보한 잡은 원래 워커가 다시 맡는 조건도 함께 확인한다.
CpuJobPool::Next CpuJobPool::next_job(unsigned worker) noexcept {
    const bool head_queued = awaited_workers_.load(std::memory_order_relaxed) != 0;
    if (!enable_aging_) {
        for (const auto priority : priorities_[worker]) {
            auto& lane = lanes_[static_cast<std::size_t>(priority)];
            const auto job = std::find_if(lane.begin(), lane.end(), [&](const Handoff& item) {
                if (!item.first.order) return true;
                return item.first.worker == worker && (!head_queued || item.id == awaited_);
            });
            if (job != lane.end()) return {&lane, job};
        }
        return {};
    }

    Next best{};
    int best_eff = 1000;
    std::uint64_t best_seq = 0;
    for (std::size_t pref_idx = 0; pref_idx < priorities_[worker].size(); ++pref_idx) {
        const auto priority = priorities_[worker][pref_idx];
        auto& lane = lanes_[static_cast<std::size_t>(priority)];
        const auto job = std::find_if(lane.begin(), lane.end(), [&](const Handoff& item) {
            if (!item.first.order) return true;
            return item.first.worker == worker && (!head_queued || item.id == awaited_);
        });
        if (job == lane.end()) continue;
        const std::uint64_t age = dispatches_ > job->enqueued_at_dispatch ? (dispatches_ - job->enqueued_at_dispatch) : 0;
        const int boost = static_cast<int>(age / 8);
        const int eff = std::max(0, static_cast<int>(pref_idx) - boost);
        if (!best.lane || eff < best_eff || (eff == best_eff && job->enqueue_seq < best_seq)) {
            best = {&lane, job};
            best_eff = eff;
            best_seq = job->enqueue_seq;
        }
    }
    return best;
}

std::uint64_t CpuJobPool::queued_workers(std::uint64_t id) const noexcept {
    for (std::size_t i = 0; i < lanes_.size(); ++i) {
        const auto job = std::ranges::find(lanes_[i], id, &Handoff::id);
        if (job != lanes_[i].end()) return job->first.order ? worker_bit(job->first.worker) : eligible_[i];
    }
    return 0;
}

void CpuJobPool::activate(unsigned worker) noexcept {
    busy_workers_ |= worker_bit(worker);
    const auto active = static_cast<unsigned>(std::popcount(busy_workers_));
    if (active > peak_.load()) peak_.store(active);
}

bool CpuJobPool::execute(Handoff& job, Claim claim) noexcept {
    int value = 0;
    std::exception_ptr error;
    try { value = job.body(claim); }
    catch (const YieldForAwaited&) { return false; }
    catch (...) { error = std::current_exception(); }
    job.body = nullptr;
    {
        std::lock_guard lock(mutex_);
        running_[claim.worker] = nullptr;
        busy_workers_ &= ~worker_bit(claim.worker);
    }
    if (error) job.result.set_exception(error);
    else job.result.set_value(value);
    return true;
}

} // namespace salus::coop
