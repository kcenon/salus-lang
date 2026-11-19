#include "cpu_job_pool.hpp"

#include <algorithm>
#include <bit>
#include <stdexcept>
#include <utility>

namespace salus::coop {
namespace {
std::uint64_t worker_bit(unsigned worker) noexcept { return std::uint64_t{1} << worker; }
struct YieldForAwaited {};
}

CpuJobPool::CpuJobPool(unsigned workers, const WorkerPriorities& preferences) : priorities_(preferences) {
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
    for (std::thread& thread : threads_) thread.join();
}

std::future<int> CpuJobPool::submit(std::function<int()> body) {
    if (!priorities_.empty()) throw std::logic_error("use batch admission with worker priority lists");
    if (!body) throw std::invalid_argument("CpuJobPool::submit needs a job body");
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

std::vector<std::future<int>> CpuJobPool::submit_prioritized(std::uint64_t awaited, std::vector<Job> jobs) {
    if (priorities_.empty()) throw std::logic_error("batch admission needs worker priority lists");
    if (jobs.size() > kJobLimit) throw std::length_error("CPU job batch exceeds queue capacity");
    std::array<Lane, job_priority_names.size()> batch;
    std::vector<std::future<int>> results;
    results.reserve(jobs.size());
    for (auto& job : jobs) {
        const auto grade = static_cast<std::size_t>(job.priority);
        if (!job.body || grade >= eligible_.size() || !eligible_[grade])
            throw std::invalid_argument("CPU job needs a callback and an eligible worker");
        auto& handoff = batch[grade].emplace_back();
        handoff.id = job.id;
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
        // Allocation and validation are finished. The worker sees all grades in this batch together.
        for (std::size_t i = 0; i < lanes_.size(); ++i) lanes_[i].splice(lanes_[i].end(), batch[i]);
        wake |= awaited != awaited_;
        awaited_ = awaited;
        awaited_workers_.store(queued_workers(awaited), std::memory_order_relaxed);
    }
    if (wake) wake_.notify_all(); // Workers may now claim a new job or resume deferred work.
    return results;
}

void CpuJobPool::cancel_queued(std::uint64_t id) {
    Lane discarded;
    std::lock_guard lock(mutex_);
    for (auto* job : running_)
        if (job && job->id == id) job->cancelled = true; // It may be about to requeue at a safe point.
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
    // lock is destroyed before discarded, so a capture destructor never runs with the queue locked.
}

void CpuJobPool::yield_for_awaited(unsigned worker) {
    if (worker >= priorities_.size()) throw std::out_of_range("invalid priority worker");
    const auto bit = worker_bit(worker);
    if (!(awaited_workers_.load(std::memory_order_relaxed) & bit)) return;
    std::lock_guard lock(mutex_);
    const auto eligible = awaited_workers_.load(std::memory_order_relaxed);
    if ((eligible & bit) && !(eligible & ~busy_workers_)) throw YieldForAwaited{};
}

void CpuJobPool::cancel_pending() noexcept {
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

unsigned CpuJobPool::peak_active() const noexcept { return peak_.load(); }
std::uint64_t CpuJobPool::claims() const noexcept { return claims_.load(); }

void CpuJobPool::work(unsigned worker) noexcept {
    std::unique_lock lock(mutex_);
    for (;;) {
        wake_.wait(lock, [this] { return closed_ || queued_ != 0; });
        if (closed_) return;
        auto job = std::move(slots_[head_]);
        head_ = (head_ + 1) % slots_.size();
        --queued_;
        activate(worker);
        lock.unlock();
        execute(*job, {worker, 0});
        job.reset();
        lock.lock();
    }
}

void CpuJobPool::work_ordered(unsigned worker) noexcept {
    std::unique_lock lock(mutex_);
    for (;;) {
        Next next;
        wake_.wait(lock, [&] { return closed_ || (next = next_job(worker)).lane; });
        if (closed_) return;
        Lane claimed;
        claimed.splice(claimed.end(), *next.lane, next.job);
        auto& job = claimed.front();
        if (!job.first.order) job.first = {worker, ++claims_};
        if (job.id == awaited_) {
            awaited_workers_.store(0, std::memory_order_relaxed);
            wake_.notify_all(); // Previously claimed work can resume on its owning worker.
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

CpuJobPool::Next CpuJobPool::next_job(unsigned worker) noexcept {
    const bool head_queued = awaited_workers_.load(std::memory_order_relaxed) != 0;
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
