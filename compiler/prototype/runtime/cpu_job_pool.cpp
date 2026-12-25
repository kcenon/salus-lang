#include "cpu_job_pool.hpp"
#include "../../../runtime/abi/salus_rt_handle_table.hpp"
#include "../../../runtime/abi/salus_rt_pool.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <condition_variable>
#include <cstdlib>
#include <list>
#include <mutex>
#include <new>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace salus::coop {
namespace {

std::uint64_t worker_bit(unsigned worker) noexcept { return std::uint64_t{1} << worker; }
struct YieldForAwaited {};

std::atomic<const CpuJobPool::ExternalPoolOps*> g_external_pool_ops{nullptr};

struct WorkerFrame {
    void* pool = nullptr;
    const WorkerFrame* prev = nullptr;
};

thread_local const WorkerFrame* g_worker_frame = nullptr;

struct WorkerFrameGuard {
    WorkerFrame frame;
    explicit WorkerFrameGuard(void* pool) noexcept : frame{pool, g_worker_frame} {
        g_worker_frame = &frame;
    }
    ~WorkerFrameGuard() { g_worker_frame = frame.prev; }
    WorkerFrameGuard(const WorkerFrameGuard&) = delete;
    WorkerFrameGuard& operator=(const WorkerFrameGuard&) = delete;
};

struct ShutdownFrame {
    const void* pool = nullptr;
    const ShutdownFrame* prev = nullptr;
};

thread_local const ShutdownFrame* g_shutdown_frame = nullptr;

struct ShutdownFrameGuard {
    ShutdownFrame frame;
    explicit ShutdownFrameGuard(const void* pool) noexcept : frame{pool, g_shutdown_frame} {
        g_shutdown_frame = &frame;
    }
    ~ShutdownFrameGuard() { g_shutdown_frame = frame.prev; }
    ShutdownFrameGuard(const ShutdownFrameGuard&) = delete;
    ShutdownFrameGuard& operator=(const ShutdownFrameGuard&) = delete;
};

struct ReaperSync {
    std::mutex mu;
    std::condition_variable cv;
    std::size_t active = 0;
};

ReaperSync& reaper_sync() noexcept {
    alignas(ReaperSync) static unsigned char buf[sizeof(ReaperSync)];
    static ReaperSync* ptr = ::new (buf) ReaperSync();
    return *ptr;
}

void wait_for_detached_reapers() noexcept {
    if (CpuJobPool::is_current_thread_worker() ||
        salus::rt::exit_quiesce_registry().is_any_pool_worker()) {
        return;
    }
    auto& rs = reaper_sync();
    std::unique_lock<std::mutex> lock(rs.mu);
    rs.cv.wait(lock, [&] { return rs.active == 0; });
}

void register_reaper_exit_hook() noexcept {
    static std::once_flag s_reaper_exit_once;
    std::call_once(s_reaper_exit_once, []() noexcept {
        salus::rt::exit_quiesce_registry().register_pool_quiesce(wait_for_detached_reapers);
        (void)std::atexit(wait_for_detached_reapers);
    });
}

std::int32_t to_rt_priority(JobPriority priority) noexcept {
    switch (priority) {
        case JobPriority::High: return SALUS_RT_PRIO_HIGH;
        case JobPriority::Low: return SALUS_RT_PRIO_LOW;
        case JobPriority::Normal: break;
    }
    return SALUS_RT_PRIO_NORMAL;
}

const std::exception_ptr& broken_promise_exception() {
    alignas(std::exception_ptr) static unsigned char buf[sizeof(std::exception_ptr)];
    static const std::exception_ptr* ptr = ::new (buf) std::exception_ptr(
        std::make_exception_ptr(std::future_error(std::future_errc::broken_promise)));
    return *ptr;
}

void abandon_promise_noalloc(std::optional<std::promise<int>>& p) noexcept {
    if (p.has_value()) {
        try {
            p->set_exception(broken_promise_exception());
        } catch (...) {
        }
        p.reset();
    }
}

void settle_broken_promise_noalloc(std::promise<int>& p, bool& settled) noexcept {
    if (!settled) {
        settled = true;
        try {
            p.set_exception(broken_promise_exception());
        } catch (...) {
        }
    }
}

} // namespace

struct CpuJobPool::Impl : public std::enable_shared_from_this<Impl> {
    struct Handoff {
        std::uint64_t id = 0;
        std::uint64_t external_job_id = 0;
        JobPriority priority = JobPriority::Normal;
        Claim first{};
        std::uint64_t enqueue_seq = 0;
        std::uint64_t enqueued_at_dispatch = 0;
        bool cancelled = false;
        bool result_settled = false;
        std::promise<int> result;
        std::function<int(Claim)> body; // 취소된 promise가 준비 상태가 되기 전에 캡처를 소멸시킨다.
    };

    struct ExternalSubmit {
        static constexpr std::size_t kNoIndex = static_cast<std::size_t>(-1);
        std::weak_ptr<Impl> owner;
        std::uint64_t user_id = 0;
        std::uint64_t batch_tag = 0;
        std::int64_t ext_job_id = 0;
        std::int32_t rt_priority = SALUS_RT_PRIO_NORMAL;
        std::size_t grade = static_cast<std::size_t>(JobPriority::Normal);
        std::size_t inflight_idx = kNoIndex;
        std::size_t retired_idx = kNoIndex;
        Claim first{};
        bool has_first = false;
        bool queued = false;
        bool running = false;
        bool cancelled = false;
        bool result_settled = false;
        unsigned worker = 0;
        std::promise<int> result;
        std::unique_ptr<std::function<int(Claim)>> body;
    };

    using Lane = std::list<Handoff>;
    struct Next {
        Lane* lane = nullptr;
        Lane::iterator job{};
    };

    struct ExternalOpLease {
        const Impl* pool = nullptr;
        std::int32_t handle = -1;
        explicit ExternalOpLease(const Impl& p) noexcept : pool(&p) {
            if (!p.ext_ops_) return;
            std::lock_guard<std::mutex> lock(p.mutex_);
            const std::int32_t h = p.ext_handle_.load(std::memory_order_acquire);
            if (!p.ext_destroying_ && h >= 1) {
                ++p.ext_active_ops_;
                handle = h;
            }
        }
        ~ExternalOpLease() noexcept {
            if (handle < 1 || !pool) return;
            bool notify = false;
            {
                std::lock_guard<std::mutex> lock(pool->mutex_);
                if (pool->ext_active_ops_ > 0) --pool->ext_active_ops_;
                notify = (pool->ext_active_ops_ == 0 && pool->ext_destroying_);
            }
            if (notify) pool->ext_ops_cv_.notify_all();
        }
        explicit operator bool() const noexcept { return handle >= 1; }
        ExternalOpLease(const ExternalOpLease&) = delete;
        ExternalOpLease& operator=(const ExternalOpLease&) = delete;
    };

    const WorkerPriorities priorities_;
    const bool enable_aging_ = false;
    const ExternalPoolOps* ext_ops_ = nullptr;
    std::atomic<std::int32_t> ext_handle_{-1};
    std::array<std::uint64_t, job_priority_names.size()> eligible_{}; // 워커당 1비트이며, 시작 후에는 불변이다.
    std::mutex reap_mu_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable shutdown_cv_;
    mutable std::condition_variable ext_ops_cv_;
    bool shutting_down_ = false;
    bool shutdown_done_ = false;
    bool ext_destroying_ = false;
    mutable std::size_t ext_active_ops_ = 0;
    std::vector<std::unique_ptr<Handoff>> slots_; // 기본 고정 링이다.
    std::size_t head_ = 0, queued_ = 0;
    std::array<Lane, job_priority_names.size()> lanes_;
    std::array<Handoff*, max_workers> running_{};
    std::vector<std::shared_ptr<ExternalSubmit>> ext_inflight_;
    std::vector<std::shared_ptr<ExternalSubmit>> ext_deferred_;
    std::size_t ext_deferred_head_ = 0;
    std::vector<std::shared_ptr<ExternalSubmit>> ext_flush_scratch_;
    std::vector<std::shared_ptr<ExternalSubmit>> ext_retired_;
    std::vector<std::int64_t> ext_completed_ids_;
    std::vector<std::int64_t> ext_reap_scratch_;
    std::size_t zero_id_queued_count_ = 0;
    std::size_t ext_zero_id_inflight_ = 0;
    std::size_t ext_zero_id_deferred_ = 0;
    std::uint64_t awaited_ = 0, busy_workers_ = 0;
    std::uint64_t enqueue_seq_ = 0, dispatches_ = 0, batch_seq_ = 0;
    std::atomic<std::uint64_t> awaited_workers_{0}; // 안전 지점 힌트이며, mutex_ 아래에서 다시 확인한다.
    bool closed_ = false;
    std::atomic<unsigned> peak_{0};
    std::atomic<std::uint64_t> claims_{0};
    std::atomic<bool> owner_destroyed_{false};
    std::vector<std::thread> threads_;

    Impl(const WorkerPriorities& preferences, bool enable_aging)
        : priorities_(preferences), enable_aging_(enable_aging) {}

    ~Impl() {
        detach_self_or_join_others();
    }

    void detach_self_or_join_others() noexcept {
        std::vector<std::thread> rem;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            rem.swap(threads_);
        }
        const auto self_id = std::this_thread::get_id();
        for (std::thread& t : rem) {
            if (!t.joinable()) continue;
            if (t.get_id() == self_id) {
                t.detach();
            } else {
                t.join();
            }
        }
    }

    bool is_current_thread_own_worker() const noexcept {
        for (const auto* f = g_worker_frame; f != nullptr; f = f->prev) {
            if (f->pool == this) return true;
        }
        return false;
    }

    bool is_current_thread_shutting_down() const noexcept {
        for (const auto* f = g_shutdown_frame; f != nullptr; f = f->prev) {
            if (f->pool == this) return true;
        }
        return false;
    }

    bool has_external_backend() const noexcept { return ext_ops_ != nullptr; }
    void mark_owner_destroyed() noexcept { owner_destroyed_.store(true, std::memory_order_release); }
    bool is_owner_destroyed() const noexcept { return owner_destroyed_.load(std::memory_order_acquire); }

    void push_inflight_locked(std::shared_ptr<ExternalSubmit> item) noexcept {
        if (!item) return;
        item->inflight_idx = ext_inflight_.size();
        if (item->user_id == 0) ++ext_zero_id_inflight_;
        ext_inflight_.push_back(std::move(item));
    }

    std::shared_ptr<ExternalSubmit> erase_inflight_at_locked(std::size_t idx) noexcept {
        std::shared_ptr<ExternalSubmit> removed = std::move(ext_inflight_[idx]);
        if (removed) {
            removed->inflight_idx = ExternalSubmit::kNoIndex;
            if (removed->user_id == 0 && ext_zero_id_inflight_ > 0) --ext_zero_id_inflight_;
        }
        const std::size_t last = ext_inflight_.size() - 1u;
        if (idx < last) {
            ext_inflight_[idx] = std::move(ext_inflight_[last]);
            if (ext_inflight_[idx]) ext_inflight_[idx]->inflight_idx = idx;
        }
        ext_inflight_.pop_back();
        return removed;
    }

    void push_retired_locked(std::shared_ptr<ExternalSubmit> item) noexcept {
        if (!item) return;
        item->retired_idx = ext_retired_.size();
        ext_retired_.push_back(std::move(item));
    }

    std::shared_ptr<ExternalSubmit> erase_retired_at_locked(std::size_t idx) noexcept {
        std::shared_ptr<ExternalSubmit> removed = std::move(ext_retired_[idx]);
        if (removed) removed->retired_idx = ExternalSubmit::kNoIndex;
        const std::size_t last = ext_retired_.size() - 1u;
        if (idx < last) {
            ext_retired_[idx] = std::move(ext_retired_[last]);
            if (ext_retired_[idx]) ext_retired_[idx]->retired_idx = idx;
        }
        ext_retired_.pop_back();
        return removed;
    }

    void push_deferred_locked(std::shared_ptr<ExternalSubmit> item) noexcept {
        if (!item) return;
        if (item->user_id == 0) ++ext_zero_id_deferred_;
        ext_deferred_.push_back(std::move(item));
    }

    void compact_deferred_if_half_empty_locked() noexcept {
        const std::size_t n = ext_deferred_.size();
        if (ext_deferred_head_ >= n) {
            ext_deferred_.clear();
            ext_deferred_head_ = 0u;
        } else if (ext_deferred_head_ >= 32u && ext_deferred_head_ * 2u >= n) {
            const std::size_t rem = n - ext_deferred_head_;
            for (std::size_t i = 0u; i < rem; ++i) {
                ext_deferred_[i] = std::move(ext_deferred_[ext_deferred_head_ + i]);
            }
            ext_deferred_.resize(rem);
            ext_deferred_head_ = 0u;
        }
    }

    void compact_deferred_to_front_locked() noexcept {
        if (ext_deferred_head_ == 0u) return;
        const std::size_t n = ext_deferred_.size();
        if (ext_deferred_head_ >= n) {
            ext_deferred_.clear();
            ext_deferred_head_ = 0u;
            return;
        }
        const std::size_t rem = n - ext_deferred_head_;
        for (std::size_t i = 0u; i < rem; ++i) {
            ext_deferred_[i] = std::move(ext_deferred_[ext_deferred_head_ + i]);
        }
        ext_deferred_.resize(rem);
        ext_deferred_head_ = 0u;
    }

    std::size_t deferred_count_locked() const noexcept {
        return ext_deferred_.size() > ext_deferred_head_
            ? (ext_deferred_.size() - ext_deferred_head_)
            : 0u;
    }

    void remove_deferred_at_locked(std::size_t idx) noexcept {
        if (ext_deferred_[idx] && ext_deferred_[idx]->user_id == 0 && ext_zero_id_deferred_ > 0) {
            --ext_zero_id_deferred_;
        }
        if (idx == ext_deferred_head_) {
            ext_deferred_[idx].reset();
            ++ext_deferred_head_;
            compact_deferred_if_half_empty_locked();
            return;
        }
        for (std::size_t k = idx; k + 1u < ext_deferred_.size(); ++k) {
            ext_deferred_[k] = std::move(ext_deferred_[k + 1u]);
        }
        ext_deferred_.pop_back();
    }

    void init(unsigned workers) {
        (void)broken_promise_exception();
        static std::once_flag s_worker_reg_once;
        std::call_once(s_worker_reg_once, []() noexcept {
            salus::rt::exit_quiesce_registry().register_worker_check(
                &CpuJobPool::is_current_thread_worker);
        });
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
            if (priorities_.empty()) slots_.resize(workers);
            const std::size_t init_cap = std::max<std::size_t>(256u, static_cast<std::size_t>(workers) * 4u);
            ext_inflight_.reserve(init_cap);
            ext_deferred_.reserve(init_cap);
            ext_flush_scratch_.reserve(init_cap);
            ext_retired_.reserve(init_cap);
            ext_completed_ids_.reserve(init_cap);
            ext_reap_scratch_.reserve(init_cap);
            std::vector<std::int32_t> flat;
            std::vector<std::int32_t> counts;
            if (!priorities_.empty()) {
                counts.reserve(priorities_.size());
                flat.reserve(priorities_.size() * 3);
                for (const auto& list : priorities_) {
                    counts.push_back(static_cast<std::int32_t>(list.size()));
                    for (const auto p : list) flat.push_back(to_rt_priority(p));
                }
            }
            const std::int32_t handle = priorities_.empty()
                ? ops->create(static_cast<std::int32_t>(workers))
                : ops->create_ordered(static_cast<std::int32_t>(workers), flat.data(), counts.data());
            if (handle < 1) {
                throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again),
                                        "failed to start kcenon worker pool");
            }
            ext_ops_ = ops;
            ext_handle_.store(handle, std::memory_order_release);
            return;
        }

        if (priorities_.empty()) slots_.resize(workers);
        threads_.reserve(workers);
        auto self_pin = shared_from_this();
        try {
            const auto entry = priorities_.empty() ? &Impl::work : &Impl::work_ordered;
            for (unsigned i = 0; i < workers; ++i) threads_.emplace_back(entry, self_pin, i);
        } catch (...) {
            (void)shut_down_impl();
            throw;
        }
    }

    void record_external_completed_locked(std::int64_t jid) noexcept {
        if (jid > 0 && ext_completed_ids_.size() < ext_completed_ids_.capacity()) {
            ext_completed_ids_.push_back(jid);
        }
    }

    void reap_external_completed() noexcept {
        if (!ext_ops_ || !ext_ops_->wait) return;
        ExternalOpLease lease(*this);
        if (!lease) return;
        std::lock_guard reap_lock(reap_mu_);
        for (;;) {
            ext_reap_scratch_.clear();
            std::size_t pending = 0;
            {
                std::lock_guard lock(mutex_);
                pending = ext_completed_ids_.size();
                if (pending == 0) break;
                if (pending <= ext_reap_scratch_.capacity()) {
                    ext_reap_scratch_.assign(ext_completed_ids_.begin(), ext_completed_ids_.end());
                    ext_completed_ids_.clear();
                    pending = 0;
                }
            }
            if (pending > 0) {
                try {
                    ext_reap_scratch_.reserve(pending);
                } catch (...) {
                    std::lock_guard lock(mutex_);
                    const std::size_t cap = ext_reap_scratch_.capacity();
                    if (cap == 0 || ext_completed_ids_.empty()) break;
                    const std::size_t take = std::min(ext_completed_ids_.size(), cap);
                    ext_reap_scratch_.assign(ext_completed_ids_.begin(), ext_completed_ids_.begin() + take);
                    ext_completed_ids_.erase(ext_completed_ids_.begin(), ext_completed_ids_.begin() + take);
                }
                if (ext_reap_scratch_.empty()) continue;
            }
            for (const std::int64_t jid : ext_reap_scratch_) {
                if (jid > 0) {
                    std::int32_t ignored = 0;
                    (void)ext_ops_->wait(lease.handle, jid, &ignored);
                }
            }
            ext_reap_scratch_.clear();
            if (pending == 0) break;
        }
    }

    bool shut_down_impl() noexcept {
        if (is_current_thread_own_worker() || is_current_thread_shutting_down()) {
            return false;
        }
        {
            std::unique_lock lock(mutex_);
            shutdown_cv_.wait(lock, [this] { return !shutting_down_; });
            if (shutdown_done_) return true;
            shutting_down_ = true;
        }
        ShutdownFrameGuard sf_guard(this);
        reap_external_completed();
        cancel_pending();
        if (ext_ops_) {
            std::int32_t h = -1;
            {
                std::unique_lock lock(mutex_);
                // cancel_pending() already closed admission (`closed_ = true`).
                ext_destroying_ = true;
                ext_ops_cv_.wait(lock, [this] { return ext_active_ops_ == 0; });
                h = ext_handle_.load(std::memory_order_acquire);
            }
            if (h >= 1) {
                const std::int32_t drc = ext_ops_->destroy(h);
                if (drc != SALUS_RT_OK && drc != SALUS_RT_ERR_NOT_FOUND) {
                    {
                        std::lock_guard lock(mutex_);
                        ext_destroying_ = false;
                        shutting_down_ = false;
                    }
                    ext_ops_cv_.notify_all();
                    shutdown_cv_.notify_all();
                    return false;
                }
            }
            std::vector<std::shared_ptr<ExternalSubmit>> leftover;
            std::vector<std::shared_ptr<ExternalSubmit>> retired;
            std::vector<std::shared_ptr<ExternalSubmit>> deferred;
            std::vector<std::int64_t> completed;
            {
                std::lock_guard lock(mutex_);
                ext_handle_.store(-1, std::memory_order_release);
                for (auto& item : ext_inflight_) {
                    if (item) item->inflight_idx = ExternalSubmit::kNoIndex;
                }
                for (auto& item : ext_retired_) {
                    if (item) item->retired_idx = ExternalSubmit::kNoIndex;
                }
                ext_zero_id_inflight_ = 0u;
                ext_zero_id_deferred_ = 0u;
                leftover.swap(ext_inflight_);
                retired.swap(ext_retired_);
                deferred.swap(ext_deferred_);
                ext_deferred_head_ = 0u;
                completed.swap(ext_completed_ids_);
                ext_destroying_ = false;
                shutdown_done_ = true;
                shutting_down_ = false;
            }
            ext_ops_cv_.notify_all();
            shutdown_cv_.notify_all();
            leftover.clear();
            retired.clear();
            deferred.clear();
            completed.clear();
            return true;
        }
        std::vector<std::thread> to_join;
        {
            std::lock_guard lock(mutex_);
            to_join.swap(threads_);
        }
        for (std::thread& thread : to_join) {
            if (thread.joinable()) thread.join();
        }
        {
            std::lock_guard lock(mutex_);
            shutdown_done_ = true;
            shutting_down_ = false;
        }
        shutdown_cv_.notify_all();
        return true;
    }

    std::future<int> submit(std::function<int()> body) {
        if (!priorities_.empty()) throw std::logic_error("use batch admission with worker priority lists");
        if (!body) throw std::invalid_argument("CpuJobPool::submit needs a job body");
        if (ext_ops_) {
            reap_external_completed();
            if (ext_handle_.load(std::memory_order_acquire) < 1) {
                throw std::logic_error("CpuJobPool::submit after cancel_pending");
            }
            auto item = std::make_shared<ExternalSubmit>();
            item->owner = weak_from_this();
            item->rt_priority = SALUS_RT_PRIO_NORMAL;
            item->grade = static_cast<std::size_t>(JobPriority::Normal);
            item->body = std::make_unique<std::function<int(Claim)>>([fn = std::move(body)](Claim) { return fn(); });
            auto result = item->result.get_future();
            int32_t fail_rc = SALUS_RT_OK;
            bool queue_full = false;
            {
                ExternalOpLease lease(*this);
                if (!lease) {
                    fail_rc = SALUS_RT_ERR_CLOSED;
                } else {
                    std::lock_guard lock(mutex_);
                    if (closed_ || ext_destroying_) {
                        fail_rc = SALUS_RT_ERR_CLOSED;
                    } else if (ext_inflight_.size() >= slots_.size()) {
                        queue_full = true;
                        fail_rc = SALUS_RT_ERR_FULL;
                    } else {
                        const std::size_t need = ext_completed_ids_.size() + ext_inflight_.size() + ext_retired_.size() + 64u;
                        if (need > ext_completed_ids_.capacity()) {
                            ext_completed_ids_.reserve(need);
                        }
                        ext_inflight_.reserve(ext_inflight_.size() + 1u);
                        ext_retired_.reserve(ext_retired_.size() + ext_inflight_.size() + 1u);
                        item->queued = true;
                        std::int64_t jid = 0;
                        const std::int32_t rc = ext_ops_->submit_with_claim(
                            lease.handle, item->rt_priority, item.get(), &jid);
                        if (rc == SALUS_RT_OK) {
                            item->ext_job_id = jid;
                            push_inflight_locked(std::move(item));
                            return result;
                        }
                        fail_rc = rc;
                    }
                }
            }
            if (fail_rc != SALUS_RT_OK) {
                if (item) {
                    item->body.reset();
                    settle_broken_promise_noalloc(item->result, item->result_settled);
                    item.reset();
                }
                if (fail_rc == SALUS_RT_ERR_CLOSED) throw std::logic_error("CpuJobPool::submit after cancel_pending");
                if (queue_full || fail_rc == SALUS_RT_ERR_FULL) throw std::length_error("CpuJobPool handoff queue is full");
                throw std::runtime_error("CpuJobPool kcenon submit failed");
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

    std::vector<std::future<int>> submit_prioritized(std::uint64_t awaited, std::vector<Job> jobs) {
        if (priorities_.empty()) throw std::logic_error("batch admission needs worker priority lists");
        if (jobs.size() > kJobLimit) throw std::length_error("CPU job batch exceeds queue capacity");
        if (ext_ops_) {
            reap_external_completed();
            if (ext_handle_.load(std::memory_order_acquire) < 1) {
                throw std::logic_error("CpuJobPool::submit_prioritized after cancel_pending");
            }
            std::vector<std::shared_ptr<ExternalSubmit>> batch;
            std::vector<std::future<int>> results;
            batch.reserve(jobs.size());
            results.reserve(jobs.size());
            for (auto& job : jobs) {
                const auto grade = static_cast<std::size_t>(job.priority);
                if (!job.body || grade >= eligible_.size() || !eligible_[grade])
                    throw std::invalid_argument("CPU job needs a callback and an eligible worker");
                auto item = std::make_shared<ExternalSubmit>();
                item->owner = weak_from_this();
                item->user_id = job.id;
                item->rt_priority = to_rt_priority(job.priority);
                item->grade = grade;
                item->body = std::make_unique<std::function<int(Claim)>>(std::move(job.body));
                results.push_back(item->result.get_future());
                batch.push_back(std::move(item));
            }
            std::vector<std::unique_ptr<std::function<int(Claim)>>> dropped_bodies;
            std::vector<std::promise<int>> dropped_promises;
            std::vector<std::int64_t> to_cancel;
            std::vector<std::int64_t> cancelled_ok;
            dropped_bodies.reserve(batch.size());
            dropped_promises.reserve(batch.size());
            to_cancel.reserve(batch.size());
            cancelled_ok.reserve(batch.size());
            std::array<std::shared_ptr<ExternalSubmit>, 32> deferred_failed{};
            std::size_t deferred_failed_count = 0;
            bool more_deferred = false;
            int fail_rc = SALUS_RT_OK;
            bool queue_full = false;
            std::size_t submitted_count = 0;
            {
                ExternalOpLease lease(*this);
                if (!lease) {
                    fail_rc = SALUS_RT_ERR_CLOSED;
                } else {
                    {
                        std::lock_guard lock(mutex_);
                        if (closed_ || ext_destroying_) {
                            fail_rc = SALUS_RT_ERR_CLOSED;
                        } else {
                            const std::size_t def_cnt = deferred_count_locked();
                            const std::size_t pending_now = ext_ops_->queued_count
                                ? static_cast<std::size_t>(std::max<std::int32_t>(0, ext_ops_->queued_count(lease.handle)))
                                : 0;
                            if (!batch.empty() && pending_now + def_cnt + batch.size() > kJobLimit) {
                                queue_full = true;
                                fail_rc = SALUS_RT_ERR_FULL;
                            } else {
                                compact_deferred_to_front_locked();
                                const std::size_t need =
                                    ext_completed_ids_.size() + (ext_inflight_.size() + ext_retired_.size() + def_cnt + batch.size() + 16u) * 4u;
                                if (need > ext_completed_ids_.capacity()) {
                                    ext_completed_ids_.reserve(need);
                                }
                                const std::size_t max_active = ext_inflight_.size() + def_cnt + batch.size();
                                ext_inflight_.reserve(max_active);
                                ext_deferred_.reserve(max_active);
                                ext_flush_scratch_.reserve(max_active);
                                ext_retired_.reserve(ext_retired_.size() + max_active);
                                const std::uint64_t btag = ++batch_seq_;
                                for (auto& item : batch) {
                                    item->batch_tag = btag;
                                    item->queued = true;
                                    std::int64_t jid = 0;
                                    const std::int32_t rc = ext_ops_->submit_with_claim(
                                        lease.handle, item->rt_priority, item.get(), &jid);
                                    if (rc != SALUS_RT_OK) {
                                        fail_rc = rc;
                                        std::size_t write_idx = 0u;
                                        for (std::size_t idx = 0u; idx < ext_inflight_.size(); ++idx) {
                                            auto& prev = ext_inflight_[idx];
                                            if (prev && prev->batch_tag == btag) {
                                                prev->cancelled = true;
                                                if (!prev->running) {
                                                    if (prev->ext_job_id > 0) to_cancel.push_back(prev->ext_job_id);
                                                    dropped_bodies.push_back(std::move(prev->body));
                                                    if (!prev->result_settled) {
                                                        prev->result_settled = true;
                                                        dropped_promises.push_back(std::move(prev->result));
                                                    }
                                                    prev->inflight_idx = ExternalSubmit::kNoIndex;
                                                    if (prev->user_id == 0 && ext_zero_id_inflight_ > 0) {
                                                        --ext_zero_id_inflight_;
                                                    }
                                                    push_retired_locked(std::move(prev));
                                                    continue;
                                                }
                                            }
                                            if (write_idx != idx) ext_inflight_[write_idx] = std::move(prev);
                                            if (ext_inflight_[write_idx]) {
                                                ext_inflight_[write_idx]->inflight_idx = write_idx;
                                            }
                                            ++write_idx;
                                        }
                                        ext_inflight_.resize(write_idx);
                                        break;
                                    }
                                    item->ext_job_id = jid;
                                    push_inflight_locked(item);
                                    ++submitted_count;
                                }
                                if (fail_rc == SALUS_RT_OK) {
                                    awaited_ = awaited;
                                    more_deferred = promote_deferred_awaited_locked(deferred_failed, deferred_failed_count);
                                    awaited_workers_.store(ext_queued_workers(awaited_), std::memory_order_relaxed);
                                    if (deferred_count_locked() > 0u && awaited_workers_.load(std::memory_order_relaxed) == 0) {
                                        if (flush_external_deferred(deferred_failed, deferred_failed_count)) {
                                            more_deferred = true;
                                        }
                                    }
                                }
                            }
                        }
                    }
                    if (fail_rc != SALUS_RT_OK && ext_ops_->cancel_job && !to_cancel.empty()) {
                        for (const std::int64_t jid : to_cancel) {
                            if (ext_ops_->cancel_job(lease.handle, jid) == SALUS_RT_OK) {
                                cancelled_ok.push_back(jid);
                            }
                        }
                    }
                }
            }
            release_failed_items(deferred_failed, deferred_failed_count);
            if (more_deferred) drain_external_deferred_unlocked();
            if (fail_rc != SALUS_RT_OK) {
                if (!cancelled_ok.empty()) {
                    std::sort(cancelled_ok.begin(), cancelled_ok.end());
                    std::lock_guard lock(mutex_);
                    for (std::size_t idx = ext_retired_.size(); idx > 0u;) {
                        --idx;
                        const auto& item = ext_retired_[idx];
                        if (item && std::binary_search(cancelled_ok.begin(), cancelled_ok.end(),
                                                       item->ext_job_id)) {
                            (void)erase_retired_at_locked(idx);
                        }
                    }
                }
                dropped_bodies.clear();
                for (std::size_t idx = submitted_count; idx < batch.size(); ++idx) {
                    if (batch[idx]) batch[idx]->body.reset();
                }
                for (auto& p : dropped_promises) {
                    bool settled = false;
                    settle_broken_promise_noalloc(p, settled);
                }
                for (std::size_t idx = submitted_count; idx < batch.size(); ++idx) {
                    if (batch[idx]) {
                        settle_broken_promise_noalloc(batch[idx]->result, batch[idx]->result_settled);
                    }
                }
                batch.clear();
                dropped_promises.clear();
                if (fail_rc == SALUS_RT_ERR_CLOSED) throw std::logic_error("CpuJobPool::submit_prioritized after cancel_pending");
                if (queue_full || fail_rc == SALUS_RT_ERR_FULL) throw std::length_error("CpuJobPool prioritized handoff queue is full");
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
                    if (item.id == 0) ++zero_id_queued_count_;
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

    bool cancel_queued_if_pending(std::uint64_t id) {
        if (ext_ops_) {
            std::shared_ptr<ExternalSubmit> discarded;
            std::unique_ptr<std::function<int(Claim)>> discarded_body;
            std::array<std::shared_ptr<ExternalSubmit>, 32> deferred_failed{};
            std::size_t deferred_failed_count = 0;
            bool more_deferred = false;
            bool cancelled = false;
            {
                ExternalOpLease lease(*this);
                if (!lease) return false;
                std::lock_guard lock(mutex_);
                for (std::size_t idx = ext_deferred_head_; idx < ext_deferred_.size(); ++idx) {
                    if (ext_deferred_[idx] && ext_deferred_[idx]->user_id == id) {
                        discarded = std::move(ext_deferred_[idx]);
                        discarded_body = std::move(discarded->body);
                        remove_deferred_at_locked(idx);
                        cancelled = true;
                        break;
                    }
                }
                if (!cancelled) {
                    for (std::size_t idx = 0u; idx < ext_inflight_.size(); ++idx) {
                        auto& item = ext_inflight_[idx];
                        if (item->user_id == id && item->queued && !item->running && ext_ops_->cancel_job &&
                            ext_ops_->cancel_job(lease.handle, item->ext_job_id) == SALUS_RT_OK) {
                            discarded = erase_inflight_at_locked(idx);
                            discarded_body = std::move(discarded->body);
                            cancelled = true;
                            break;
                        }
                    }
                }
                if (cancelled && id == awaited_) {
                    awaited_workers_.store(ext_queued_workers(awaited_), std::memory_order_relaxed);
                    if (!closed_ && !ext_destroying_ && deferred_count_locked() > 0u &&
                        awaited_workers_.load(std::memory_order_relaxed) == 0) {
                        more_deferred = flush_external_deferred(deferred_failed, deferred_failed_count);
                    }
                }
            }
            discarded_body.reset();
            if (discarded) {
                settle_broken_promise_noalloc(discarded->result, discarded->result_settled);
                discarded.reset();
            }
            release_failed_items(deferred_failed, deferred_failed_count);
            if (more_deferred) drain_external_deferred_unlocked();
            return cancelled;
        }

        Lane discarded;
        bool cancelled = false;
        {
            std::lock_guard lock(mutex_);
            for (auto& lane : lanes_) {
                const auto job = std::ranges::find(lane, id, &Handoff::id);
                if (job != lane.end()) {
                    if (job->id == 0 && zero_id_queued_count_ > 0) --zero_id_queued_count_;
                    discarded.splice(discarded.end(), lane, job);
                    if (id == awaited_) {
                        awaited_workers_.store(0, std::memory_order_relaxed);
                        wake_.notify_all();
                    }
                    cancelled = true;
                    break;
                }
            }
        }
        for (auto& j : discarded) j.body = nullptr;
        for (auto& j : discarded) settle_broken_promise_noalloc(j.result, j.result_settled);
        discarded.clear();
        return cancelled;
    }

    void cancel_queued(std::uint64_t id) {
        if (ext_ops_) {
            std::shared_ptr<ExternalSubmit> discarded;
            std::unique_ptr<std::function<int(Claim)>> discarded_body;
            std::array<std::shared_ptr<ExternalSubmit>, 32> deferred_failed{};
            std::size_t deferred_failed_count = 0;
            bool more_deferred = false;
            {
                ExternalOpLease lease(*this);
                if (!lease) return;
                std::lock_guard lock(mutex_);
                for (const auto& item : ext_inflight_) {
                    if (item->user_id == id) item->cancelled = true;
                }
                for (std::size_t idx = ext_deferred_head_; idx < ext_deferred_.size(); ++idx) {
                    if (ext_deferred_[idx] && ext_deferred_[idx]->user_id == id) {
                        discarded = std::move(ext_deferred_[idx]);
                        discarded_body = std::move(discarded->body);
                        remove_deferred_at_locked(idx);
                        break;
                    }
                }
                if (!discarded) {
                    for (std::size_t idx = 0u; idx < ext_inflight_.size(); ++idx) {
                        auto& item = ext_inflight_[idx];
                        if (item->user_id == id && item->queued && !item->running && ext_ops_->cancel_job &&
                            ext_ops_->cancel_job(lease.handle, item->ext_job_id) == SALUS_RT_OK) {
                            discarded = erase_inflight_at_locked(idx);
                            discarded_body = std::move(discarded->body);
                            break;
                        }
                    }
                }
                if (id == awaited_) {
                    awaited_workers_.store(ext_queued_workers(awaited_), std::memory_order_relaxed);
                    if (!closed_ && !ext_destroying_ && deferred_count_locked() > 0u &&
                        awaited_workers_.load(std::memory_order_relaxed) == 0) {
                        more_deferred = flush_external_deferred(deferred_failed, deferred_failed_count);
                    }
                }
            }
            discarded_body.reset();
            if (discarded) {
                settle_broken_promise_noalloc(discarded->result, discarded->result_settled);
                discarded.reset();
            }
            release_failed_items(deferred_failed, deferred_failed_count);
            if (more_deferred) drain_external_deferred_unlocked();
            return;
        }

        Lane discarded;
        {
            std::lock_guard lock(mutex_);
            for (auto* job : running_)
                if (job && job->id == id) job->cancelled = true; // 안전 지점에서 다시 대기열에 넣으려는 중일 수 있다.
            for (auto& lane : lanes_) {
                const auto job = std::ranges::find(lane, id, &Handoff::id);
                if (job != lane.end()) {
                    if (job->id == 0 && zero_id_queued_count_ > 0) --zero_id_queued_count_;
                    discarded.splice(discarded.end(), lane, job);
                    if (id == awaited_) {
                        awaited_workers_.store(0, std::memory_order_relaxed);
                        wake_.notify_all();
                    }
                    break;
                }
            }
        }
        for (auto& j : discarded) j.body = nullptr;
        for (auto& j : discarded) settle_broken_promise_noalloc(j.result, j.result_settled);
        discarded.clear();
    }

    void yield_for_awaited(unsigned worker) {
        if (worker >= priorities_.size()) throw std::out_of_range("invalid priority worker");
        const auto bit = worker_bit(worker);
        if (!(awaited_workers_.load(std::memory_order_relaxed) & bit)) return;
        std::lock_guard lock(mutex_);
        if (closed_) return;
        const auto eligible = awaited_workers_.load(std::memory_order_relaxed);
        if ((eligible & bit) && !(eligible & ~busy_workers_)) throw YieldForAwaited{};
    }

    // 큐를 닫아 새 배정을 멈춘다. 캡처 해제에서 다른 코드를 호출할 수 있으므로 락이 풀린 뒤 폐기할 콜백을 파괴한다.
    void cancel_pending() noexcept {
        if (ext_ops_) {
            {
                std::lock_guard lock(mutex_);
                closed_ = true;
                awaited_workers_.store(0, std::memory_order_relaxed);
                for (auto& item : ext_inflight_) {
                    if (item) item->cancelled = true;
                }
            }
            for (;;) {
                std::array<std::optional<std::promise<int>>, 32> promise_chunk{};
                std::array<std::shared_ptr<ExternalSubmit>, 32> deferred_chunk{};
                std::array<std::unique_ptr<std::function<int(Claim)>>, 32> body_chunk{};
                std::size_t d_count = 0;
                std::size_t r_count = 0;
                bool more = false;
                {
                    std::lock_guard lock(mutex_);
                    while (ext_deferred_.size() > ext_deferred_head_) {
                        if (d_count == deferred_chunk.size()) {
                            more = true;
                            break;
                        }
                        auto d = std::move(ext_deferred_.back());
                        if (d && d->user_id == 0 && ext_zero_id_deferred_ > 0) --ext_zero_id_deferred_;
                        deferred_chunk[d_count++] = std::move(d);
                        ext_deferred_.pop_back();
                    }
                    if (ext_deferred_.size() <= ext_deferred_head_) {
                        ext_deferred_.clear();
                        ext_deferred_head_ = 0u;
                    }
                    for (std::size_t idx = ext_inflight_.size(); idx > 0u;) {
                        --idx;
                        auto& item = ext_inflight_[idx];
                        item->cancelled = true;
                        if (!item->running) {
                            if (r_count == body_chunk.size()) {
                                more = true;
                                break;
                            }
                            body_chunk[r_count] = std::move(item->body);
                            if (!item->result_settled) {
                                item->result_settled = true;
                                promise_chunk[r_count].emplace(std::move(item->result));
                            }
                            ++r_count;
                            push_retired_locked(erase_inflight_at_locked(idx));
                        }
                    }
                }
                for (std::size_t i = 0; i < r_count; ++i) body_chunk[i].reset();
                for (std::size_t i = 0; i < d_count; ++i) {
                    if (deferred_chunk[i]) deferred_chunk[i]->body.reset();
                }
                for (std::size_t i = 0; i < d_count; ++i) {
                    if (deferred_chunk[i]) {
                        settle_broken_promise_noalloc(deferred_chunk[i]->result, deferred_chunk[i]->result_settled);
                    }
                    deferred_chunk[i].reset();
                }
                for (std::size_t i = 0; i < r_count; ++i) abandon_promise_noalloc(promise_chunk[i]);
                if (!more) break;
            }
            if (ext_ops_->cancel_pending) {
                ExternalOpLease lease(*this);
                if (lease) ext_ops_->cancel_pending(lease.handle);
            }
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
            zero_id_queued_count_ = 0;
            awaited_workers_.store(0, std::memory_order_relaxed);
        }
        wake_.notify_all();
        for (auto& slot : discarded) {
            if (slot) slot->body = nullptr;
        }
        for (auto& job : ordered) job.body = nullptr;
        for (auto& slot : discarded) {
            if (slot) {
                settle_broken_promise_noalloc(slot->result, slot->result_settled);
                slot.reset();
            }
        }
        for (auto& job : ordered) {
            settle_broken_promise_noalloc(job.result, job.result_settled);
        }
        ordered.clear();
    }

    unsigned peak_active() const noexcept {
        if (ext_ops_) {
            if (ExternalOpLease lease(*this); lease && ext_ops_->peak_active) {
                const auto v = ext_ops_->peak_active(lease.handle);
                return v > 0 ? static_cast<unsigned>(v) : 0u;
            }
            return 0u;
        }
        return peak_.load();
    }

    std::uint64_t claims() const noexcept {
        if (ext_ops_) {
            if (ExternalOpLease lease(*this); lease && ext_ops_->claims) {
                const auto v = ext_ops_->claims(lease.handle);
                return v > 0 ? static_cast<std::uint64_t>(v) : 0u;
            }
            return 0u;
        }
        return claims_.load();
    }

    std::size_t queued_count() noexcept {
        if (ext_ops_) {
            std::size_t ext_q = 0u;
            if (ExternalOpLease lease(*this); lease && ext_ops_->queued_count) {
                const auto v = ext_ops_->queued_count(lease.handle);
                if (v > 0) ext_q = static_cast<std::size_t>(v);
            }
            std::lock_guard lock(mutex_);
            return ext_q + deferred_count_locked();
        }
        std::lock_guard lock(mutex_);
        std::size_t total = queued_;
        for (const auto& lane : lanes_) total += lane.size();
        return total;
    }

    static void release_failed_items(
        std::array<std::shared_ptr<ExternalSubmit>, 32>& items,
        std::size_t count) noexcept {
        std::array<std::optional<std::promise<int>>, 32> promises{};
        std::array<std::unique_ptr<std::function<int(Claim)>>, 32> bodies{};
        for (std::size_t i = 0; i < count; ++i) {
            if (items[i]) {
                if (!items[i]->result_settled) {
                    items[i]->result_settled = true;
                    promises[i].emplace(std::move(items[i]->result));
                }
                bodies[i] = std::move(items[i]->body);
            }
        }
        for (std::size_t i = 0; i < count; ++i) bodies[i].reset();
        for (std::size_t i = 0; i < count; ++i) items[i].reset();
        for (std::size_t i = 0; i < count; ++i) abandon_promise_noalloc(promises[i]);
    }

    void drain_external_deferred_unlocked() noexcept {
        bool more = true;
        while (more) {
            std::array<std::shared_ptr<ExternalSubmit>, 32> deferred_failed{};
            std::size_t chunk_failed = 0;
            {
                ExternalOpLease lease(*this);
                if (!lease) break;
                std::lock_guard lock(mutex_);
                if (!closed_) {
                    more = promote_deferred_awaited_locked(deferred_failed, chunk_failed);
                    awaited_workers_.store(ext_queued_workers(awaited_), std::memory_order_relaxed);
                    if (deferred_count_locked() > 0u && awaited_workers_.load(std::memory_order_relaxed) == 0) {
                        if (flush_external_deferred(deferred_failed, chunk_failed)) {
                            more = true;
                        }
                    }
                } else {
                    more = false;
                }
            }
            release_failed_items(deferred_failed, chunk_failed);
        }
    }

    bool promote_deferred_awaited_locked(
        std::array<std::shared_ptr<ExternalSubmit>, 32>& failed_out,
        std::size_t& failed_count) noexcept {
        const std::int32_t handle = ext_handle_.load(std::memory_order_acquire);
        if (closed_ || ext_destroying_ || !ext_ops_ || handle < 1 || awaited_ == 0) return false;
        std::size_t write_idx = ext_deferred_head_;
        bool need_more = false;
        const std::size_t n = ext_deferred_.size();
        for (std::size_t read_idx = ext_deferred_head_; read_idx < n; ++read_idx) {
            auto& item = ext_deferred_[read_idx];
            if (need_more || !item || item->user_id != awaited_) {
                if (write_idx != read_idx) ext_deferred_[write_idx] = std::move(item);
                ++write_idx;
                continue;
            }
            if (item->cancelled) {
                if (failed_count >= failed_out.size()) {
                    need_more = true;
                    if (write_idx != read_idx) ext_deferred_[write_idx] = std::move(item);
                    ++write_idx;
                    continue;
                }
                if (item->user_id == 0 && ext_zero_id_deferred_ > 0) --ext_zero_id_deferred_;
                failed_out[failed_count++] = std::move(item);
                continue;
            }
            item->queued = true;
            std::int64_t jid = 0;
            if (ext_ops_->submit_with_claim(
                    handle, item->rt_priority, item.get(), &jid) == SALUS_RT_OK) {
                item->ext_job_id = jid;
                if (item->user_id == 0 && ext_zero_id_deferred_ > 0) --ext_zero_id_deferred_;
                push_inflight_locked(std::move(item));
            } else {
                if (failed_count >= failed_out.size()) {
                    item->queued = false;
                    need_more = true;
                    if (write_idx != read_idx) ext_deferred_[write_idx] = std::move(item);
                    ++write_idx;
                    continue;
                }
                if (item->user_id == 0 && ext_zero_id_deferred_ > 0) --ext_zero_id_deferred_;
                failed_out[failed_count++] = std::move(item);
            }
        }
        ext_deferred_.resize(write_idx);
        compact_deferred_if_half_empty_locked();
        return need_more;
    }

    bool flush_external_deferred(
        std::array<std::shared_ptr<ExternalSubmit>, 32>& failed_out,
        std::size_t& failed_count) noexcept {
        const std::int32_t handle = ext_handle_.load(std::memory_order_acquire);
        if (closed_ || ext_destroying_ || !ext_ops_ || handle < 1) return false;
        while (ext_deferred_head_ < ext_deferred_.size()) {
            const std::size_t avail = failed_out.size() - failed_count;
            if (avail == 0) return true;
            const std::size_t def_cnt = ext_deferred_.size() - ext_deferred_head_;
            const std::size_t take = std::min(
                {def_cnt, ext_flush_scratch_.capacity(), avail});
            if (take == 0) break;
            ext_flush_scratch_.clear();
            for (std::size_t i = 0; i < take; ++i) {
                auto d = std::move(ext_deferred_[ext_deferred_head_ + i]);
                if (d && d->user_id == 0 && ext_zero_id_deferred_ > 0) --ext_zero_id_deferred_;
                ext_flush_scratch_.push_back(std::move(d));
            }
            ext_deferred_head_ += take;
            if (ext_deferred_head_ >= ext_deferred_.size()) {
                ext_deferred_.clear();
                ext_deferred_head_ = 0u;
            }
            for (auto& item : ext_flush_scratch_) {
                if (!item) continue;
                if (item->cancelled) {
                    failed_out[failed_count++] = std::move(item);
                    continue;
                }
                item->queued = true;
                std::int64_t jid = 0;
                if (ext_ops_->submit_with_claim(
                        handle, item->rt_priority, item.get(), &jid) == SALUS_RT_OK) {
                    item->ext_job_id = jid;
                    push_inflight_locked(std::move(item));
                } else {
                    failed_out[failed_count++] = std::move(item);
                }
            }
            ext_flush_scratch_.clear();
            if (failed_count == failed_out.size() && ext_deferred_head_ < ext_deferred_.size()) return true;
        }
        return false;
    }

    std::uint64_t ext_queued_workers(std::uint64_t id) const noexcept {
        if (priorities_.empty()) return 0;
        if (id == 0 && ext_zero_id_inflight_ == 0u && ext_zero_id_deferred_ == 0u) return 0;
        for (const auto& item : ext_inflight_) {
            if (!item->cancelled && item->user_id == id && item->queued) {
                return eligible_[item->grade];
            }
        }
        for (std::size_t idx = ext_deferred_head_; idx < ext_deferred_.size(); ++idx) {
            const auto& item = ext_deferred_[idx];
            if (item && !item->cancelled && item->user_id == id) {
                return eligible_[item->grade];
            }
        }
        return 0;
    }

    static void work(std::shared_ptr<Impl> pool, unsigned worker) noexcept {
        WorkerFrameGuard worker_guard(pool.get());
        std::unique_lock lock(pool->mutex_);
        for (;;) {
            pool->wake_.wait(lock, [&pool] { return pool->closed_ || pool->queued_ != 0; });
            if (pool->closed_) return;
            auto job = std::move(pool->slots_[pool->head_]);
            pool->head_ = (pool->head_ + 1) % pool->slots_.size();
            --pool->queued_;
            ++pool->dispatches_;
            pool->activate(worker);
            lock.unlock();
            pool->execute(*job, {worker, 0});
            job.reset();
            lock.lock();
        }
    }

    // 배정할 잡을 워커 소유 목록으로 옮긴 뒤 잠금을 풀고 계산한다. 같은 잡이 재개되어도 최초 워커와 배정 순번은 유지한다.
    static void work_ordered(std::shared_ptr<Impl> pool, unsigned worker) noexcept {
        WorkerFrameGuard worker_guard(pool.get());
        std::unique_lock lock(pool->mutex_);
        for (;;) {
            Next next;
            pool->wake_.wait(lock, [&] { return pool->closed_ || (next = pool->next_job(worker)).lane; });
            if (pool->closed_) return;
            Lane claimed;
            claimed.splice(claimed.end(), *next.lane, next.job);
            auto& job = claimed.front();
            if (job.id == 0 && pool->zero_id_queued_count_ > 0) --pool->zero_id_queued_count_;
            ++pool->dispatches_;
            if (!job.first.order) job.first = {worker, ++pool->claims_};
            if (job.id == pool->awaited_) {
                pool->awaited_workers_.store(0, std::memory_order_relaxed);
                pool->wake_.notify_all(); // 이전에 가져간 작업은 소유 워커에서 재개될 수 있다.
            }
            pool->running_[worker] = &job;
            pool->activate(worker);
            lock.unlock();
            if (!pool->execute(job, job.first)) {
                lock.lock();
                pool->running_[worker] = nullptr;
                pool->busy_workers_ &= ~worker_bit(worker);
                if (!pool->closed_ && !job.cancelled) {
                    if (job.id == 0) ++pool->zero_id_queued_count_;
                    next.lane->splice(next.lane->end(), claimed);
                    if (job.id == pool->awaited_) pool->awaited_workers_.store(worker_bit(worker), std::memory_order_relaxed);
                } else if (job.id == pool->awaited_) {
                    pool->awaited_workers_.store(pool->queued_workers(pool->awaited_), std::memory_order_relaxed);
                    pool->wake_.notify_all();
                }
                lock.unlock();
            }
            for (auto& j : claimed) j.body = nullptr;
            for (auto& j : claimed) settle_broken_promise_noalloc(j.result, j.result_settled);
            claimed.clear();
            lock.lock();
        }
    }

    // 현재 워커에 설정된 등급 순서로 큐를 확인한다. 일시 양보한 잡은 원래 워커가 다시 맡는 조건도 함께 확인한다.
    Next next_job(unsigned worker) noexcept {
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

    std::size_t external_retired_count() noexcept {
        std::lock_guard lock(mutex_);
        return ext_retired_.size();
    }

    std::uint64_t queued_workers(std::uint64_t id) const noexcept {
        if (priorities_.empty()) return 0;
        if (id == 0 && zero_id_queued_count_ == 0u) return 0;
        for (std::size_t i = 0; i < lanes_.size(); ++i) {
            const auto job = std::ranges::find(lanes_[i], id, &Handoff::id);
            if (job != lanes_[i].end()) return job->first.order ? worker_bit(job->first.worker) : eligible_[i];
        }
        return 0;
    }

    void activate(unsigned worker) noexcept {
        busy_workers_ |= worker_bit(worker);
        const auto active = static_cast<unsigned>(std::popcount(busy_workers_));
        if (active > peak_.load()) peak_.store(active);
    }

    bool execute(Handoff& job, Claim claim) noexcept {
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
        job.result_settled = true;
        if (error) job.result.set_exception(error);
        else job.result.set_value(value);
        return true;
    }
};

namespace {

struct RetainedImpls {
    std::mutex mu;
    std::vector<std::shared_ptr<void>> items;
};

RetainedImpls& retained_impls() noexcept {
    alignas(RetainedImpls) static unsigned char buf[sizeof(RetainedImpls)];
    static RetainedImpls* ptr = ::new (buf) RetainedImpls();
    return *ptr;
}

void retain_unquiesced_impl(std::shared_ptr<void> impl) noexcept {
    if (!impl) return;
    try {
        auto& r = retained_impls();
        std::lock_guard<std::mutex> lock(r.mu);
        r.items.push_back(impl);
    } catch (...) {
        (void)new (std::nothrow) std::shared_ptr<void>(std::move(impl));
    }
}

} // namespace

void CpuJobPool::set_external_backend(const ExternalPoolOps* ops) noexcept {
    g_external_pool_ops.store(ops, std::memory_order_release);
}

bool CpuJobPool::is_current_thread_worker() noexcept {
    return g_worker_frame != nullptr;
}

std::shared_ptr<CpuJobPool::Impl> CpuJobPool::load_impl() const noexcept {
    std::lock_guard<std::mutex> lock(impl_mu_);
    return impl_;
}

void CpuJobPool::yield_current_worker_for_awaited(unsigned worker) {
    if (!g_worker_frame || !g_worker_frame->pool) return;
    static_cast<Impl*>(g_worker_frame->pool)->yield_for_awaited(worker);
}

bool CpuJobPool::is_current_thread_own_worker() const noexcept {
    auto keep = load_impl();
    return keep && keep->is_current_thread_own_worker();
}

CpuJobPool::CpuJobPool(unsigned workers, const WorkerPriorities& preferences, bool enable_aging)
    : impl_(std::make_shared<Impl>(preferences, enable_aging)) {
    impl_->init(workers);
}

CpuJobPool::~CpuJobPool() {
    std::shared_ptr<Impl> impl;
    {
        std::lock_guard<std::mutex> lock(impl_mu_);
        impl = std::move(impl_);
    }
    if (!impl) return;
    impl->mark_owner_destroyed();
    if (impl->is_current_thread_shutting_down()) {
        return;
    }
    if (impl->is_current_thread_own_worker()) {
        impl->cancel_pending();
        register_reaper_exit_hook();
        auto& rs = reaper_sync();
        {
            std::lock_guard<std::mutex> lock(rs.mu);
            ++rs.active;
        }
        try {
            auto reap_impl = impl;
            std::thread([reap_impl = std::move(reap_impl)]() mutable noexcept {
                if (reap_impl) {
                    if (!reap_impl->shut_down_impl()) {
                        retain_unquiesced_impl(std::move(reap_impl));
                    } else {
                        reap_impl.reset();
                    }
                }
                auto& s = reaper_sync();
                {
                    std::lock_guard<std::mutex> lock(s.mu);
                    if (s.active > 0) --s.active;
                }
                s.cv.notify_all();
            }).detach();
            impl.reset();
        } catch (...) {
            if (impl) {
                impl->detach_self_or_join_others();
                if (impl->has_external_backend()) {
                    retain_unquiesced_impl(std::move(impl));
                } else {
                    impl.reset();
                }
            }
            {
                std::lock_guard<std::mutex> lock(rs.mu);
                if (rs.active > 0) --rs.active;
            }
            rs.cv.notify_all();
        }
        return;
    }
    if (!impl->shut_down_impl()) {
        retain_unquiesced_impl(std::move(impl));
    }
}

bool CpuJobPool::try_shut_down() noexcept {
    auto keep = load_impl();
    if (!keep) return true;
    const bool ok = keep->shut_down_impl();
    if (!ok && keep->is_owner_destroyed()) {
        retain_unquiesced_impl(std::move(keep));
    }
    return ok;
}

void CpuJobPool::cancel_pending() noexcept {
    auto keep = load_impl();
    if (keep) keep->cancel_pending();
}

std::future<int> CpuJobPool::submit(std::function<int()> body) {
    auto keep = load_impl();
    if (!keep) throw std::logic_error("CpuJobPool after destroy");
    return keep->submit(std::move(body));
}

std::vector<std::future<int>> CpuJobPool::submit_prioritized(std::uint64_t awaited, std::vector<Job> jobs) {
    auto keep = load_impl();
    if (!keep) throw std::logic_error("CpuJobPool after destroy");
    return keep->submit_prioritized(awaited, std::move(jobs));
}

void CpuJobPool::cancel_queued(std::uint64_t id) {
    auto keep = load_impl();
    if (keep) keep->cancel_queued(id);
}

bool CpuJobPool::cancel_queued_if_pending(std::uint64_t id) {
    auto keep = load_impl();
    return keep ? keep->cancel_queued_if_pending(id) : false;
}

void CpuJobPool::yield_for_awaited(unsigned worker) {
    auto keep = load_impl();
    if (keep) keep->yield_for_awaited(worker);
}

unsigned CpuJobPool::peak_active() const noexcept {
    auto keep = load_impl();
    return keep ? keep->peak_active() : 0u;
}

std::uint64_t CpuJobPool::claims() const noexcept {
    auto keep = load_impl();
    return keep ? keep->claims() : 0u;
}

std::size_t CpuJobPool::queued_count() noexcept {
    auto keep = load_impl();
    return keep ? keep->queued_count() : 0u;
}

std::size_t CpuJobPool::external_retired_count() noexcept {
    auto keep = load_impl();
    return keep ? keep->external_retired_count() : 0u;
}

std::int32_t CpuJobPool::external_trampoline(void* ctx, std::uint32_t worker, std::uint64_t order) noexcept {
    auto* raw = static_cast<Impl::ExternalSubmit*>(ctx);
    if (!raw) return 0;
    auto pool = raw->owner.lock();
    if (!pool) return 0;
    WorkerFrameGuard worker_frame(pool.get());
    std::optional<std::promise<int>> dropped_promise;
    std::shared_ptr<Impl::ExternalSubmit> self;
    std::unique_ptr<std::function<int(Claim)>> fn;
    std::int64_t skip_jid = 0;
    bool skipped = false;
    std::array<std::shared_ptr<Impl::ExternalSubmit>, 32> skip_deferred_failed{};
    std::size_t skip_deferred_failed_count = 0;
    bool skip_more_deferred = false;
    Claim claim{worker, order};
    {
        std::lock_guard lock(pool->mutex_);
        if (raw->inflight_idx < pool->ext_inflight_.size() &&
            pool->ext_inflight_[raw->inflight_idx].get() == raw) {
            self = pool->ext_inflight_[raw->inflight_idx];
        } else if (raw->retired_idx < pool->ext_retired_.size() &&
                   pool->ext_retired_[raw->retired_idx].get() == raw) {
            self = pool->erase_retired_at_locked(raw->retired_idx);
            skip_jid = self->ext_job_id;
            fn = std::move(self->body);
            if (!self->result_settled) {
                self->result_settled = true;
                dropped_promise.emplace(std::move(self->result));
            }
            skipped = true;
        } else {
            return 0;
        }
        if (!skipped) {
            if (self->cancelled || pool->closed_) {
                skip_jid = self->ext_job_id;
                fn = std::move(self->body);
                if (!self->result_settled) {
                    self->result_settled = true;
                    dropped_promise.emplace(std::move(self->result));
                }
                (void)pool->erase_inflight_at_locked(self->inflight_idx);
                skipped = true;
            } else {
                self->queued = false;
                self->running = true;
                self->worker = worker;
                if (!self->has_first) {
                    self->has_first = true;
                    self->first = claim;
                }
                claim.worker = worker;
                claim.order = self->first.order;
                if (!pool->priorities_.empty() && self->user_id == pool->awaited_) {
                    pool->awaited_workers_.store(0, std::memory_order_relaxed);
                }
                pool->busy_workers_ |= worker_bit(worker);
                fn = std::move(self->body);
            }
        }
        if (skipped && !pool->priorities_.empty() && self && self->user_id == pool->awaited_) {
            pool->awaited_workers_.store(pool->ext_queued_workers(pool->awaited_), std::memory_order_relaxed);
            if (!pool->closed_ && pool->deferred_count_locked() > 0u &&
                pool->awaited_workers_.load(std::memory_order_relaxed) == 0) {
                skip_more_deferred = pool->flush_external_deferred(
                    skip_deferred_failed, skip_deferred_failed_count);
            }
        }
    }
    if (skipped) {
        fn.reset();
        self.reset();
        abandon_promise_noalloc(dropped_promise);
        Impl::release_failed_items(skip_deferred_failed, skip_deferred_failed_count);
        if (skip_more_deferred) pool->drain_external_deferred_unlocked();
        if (skip_jid > 0) {
            std::lock_guard lock(pool->mutex_);
            pool->record_external_completed_locked(skip_jid);
        }
        return 0;
    }

    int value = 0;
    std::exception_ptr error;
    bool yielded = false;
    try {
        value = (*fn)(claim);
    } catch (const YieldForAwaited&) {
        yielded = true;
    } catch (...) {
        error = std::current_exception();
    }

    if (yielded) {
        std::int64_t done_yield_jid = 0;
        bool drop_yielded = false;
        std::array<std::shared_ptr<Impl::ExternalSubmit>, 32> yield_deferred_failed{};
        std::size_t yield_deferred_failed_count = 0;
        bool yield_more_deferred = false;
        {
            std::lock_guard lock(pool->mutex_);
            pool->busy_workers_ &= ~worker_bit(worker);
            self->running = false;
            done_yield_jid = self->ext_job_id;
            const std::size_t inf_idx = self->inflight_idx;
            const bool still_inflight =
                (inf_idx < pool->ext_inflight_.size() && pool->ext_inflight_[inf_idx] == self);
            if (!pool->closed_ && !self->cancelled) {
                if (pool->awaited_workers_.load(std::memory_order_relaxed) != 0 && self->user_id != pool->awaited_) {
                    self->body = std::move(fn);
                    if (still_inflight) (void)pool->erase_inflight_at_locked(inf_idx);
                    pool->push_deferred_locked(std::move(self));
                    pool->record_external_completed_locked(done_yield_jid);
                    return 0;
                } else {
                    const std::int32_t h = pool->ext_handle_.load(std::memory_order_acquire);
                    self->queued = true;
                    std::int64_t jid = 0;
                    if (!pool->ext_destroying_ && h >= 1 &&
                        pool->ext_ops_->submit_with_claim(
                            h, self->rt_priority, self.get(), &jid) == SALUS_RT_OK) {
                        self->body = std::move(fn);
                        self->ext_job_id = jid;
                        if (!pool->priorities_.empty() && self->user_id == pool->awaited_) {
                            pool->awaited_workers_.store(
                                pool->ext_queued_workers(pool->awaited_), std::memory_order_relaxed);
                        }
                        if (still_inflight) self.reset();
                        pool->record_external_completed_locked(done_yield_jid);
                    } else {
                        if (still_inflight) (void)pool->erase_inflight_at_locked(inf_idx);
                        drop_yielded = true;
                    }
                }
            } else {
                if (still_inflight) (void)pool->erase_inflight_at_locked(inf_idx);
                drop_yielded = true;
            }
            if (drop_yielded && !pool->priorities_.empty() && self && self->user_id == pool->awaited_) {
                pool->awaited_workers_.store(pool->ext_queued_workers(pool->awaited_), std::memory_order_relaxed);
                if (!pool->closed_ && pool->deferred_count_locked() > 0u &&
                    pool->awaited_workers_.load(std::memory_order_relaxed) == 0) {
                    yield_more_deferred = pool->flush_external_deferred(
                        yield_deferred_failed, yield_deferred_failed_count);
                }
            }
        }
        if (drop_yielded) {
            fn.reset();
            if (!self->result_settled) {
                self->result_settled = true;
                dropped_promise.emplace(std::move(self->result));
            }
            self.reset();
            abandon_promise_noalloc(dropped_promise);
            Impl::release_failed_items(yield_deferred_failed, yield_deferred_failed_count);
            if (yield_more_deferred) pool->drain_external_deferred_unlocked();
            if (done_yield_jid > 0) {
                std::lock_guard lock(pool->mutex_);
                pool->record_external_completed_locked(done_yield_jid);
            }
        }
        return 0;
    }

    fn.reset();
    std::int64_t done_jid = 0;
    std::array<std::shared_ptr<Impl::ExternalSubmit>, 32> deferred_failed{};
    std::size_t deferred_failed_count = 0;
    bool more_deferred = false;
    {
        std::lock_guard lock(pool->mutex_);
        pool->busy_workers_ &= ~worker_bit(worker);
        self->running = false;
        done_jid = self->ext_job_id;
        if (self->inflight_idx < pool->ext_inflight_.size() &&
            pool->ext_inflight_[self->inflight_idx] == self) {
            (void)pool->erase_inflight_at_locked(self->inflight_idx);
        }
        if (pool->deferred_count_locked() > 0u &&
            (self->user_id == pool->awaited_ || pool->awaited_workers_.load(std::memory_order_relaxed) == 0)) {
            more_deferred = pool->flush_external_deferred(deferred_failed, deferred_failed_count);
        }
    }
    if (deferred_failed_count > 0 || more_deferred) {
        Impl::release_failed_items(deferred_failed, deferred_failed_count);
        if (more_deferred) pool->drain_external_deferred_unlocked();
    }
    self->result_settled = true;
    if (error) {
        auto ex = std::move(error);
        error = nullptr;
        self->result.set_exception(std::move(ex));
    } else {
        self->result.set_value(value);
    }
    self.reset();
    if (done_jid > 0) {
        std::lock_guard lock(pool->mutex_);
        pool->record_external_completed_locked(done_jid);
    }
    return 0;
}

} // namespace salus::coop
