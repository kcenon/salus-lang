#pragma once

#include "syntax.hpp"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <list>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace salus::coop {

// A fixed pool. The default queue is a bounded FIFO. An explicit worker profile
// selects from grade-specific FIFO lanes in that worker's order.
class CpuJobPool {
public:
    static constexpr unsigned max_workers = 64;
    struct Claim {
        unsigned worker;     // Zero-based physical worker.
        std::uint64_t order; // One-based claim sequence in a configured pool.
    };
    struct Job {
        std::uint64_t id;
        JobPriority priority;
        std::function<int(Claim)> body;
    };

    explicit CpuJobPool(unsigned workers, const WorkerPriorities& preferences = {});
    ~CpuJobPool();
    CpuJobPool(const CpuJobPool&) = delete;
    CpuJobPool& operator=(const CpuJobPool&) = delete;

    std::future<int> submit(std::function<int()> body);
    // Publish a complete batch and the currently awaited ID together. Futures are in input order.
    std::vector<std::future<int>> submit_prioritized(std::uint64_t awaited, std::vector<Job> jobs);
    void cancel_queued(std::uint64_t id);
    // Only restartable, side-effect-free kernels may call this at a safe point.
    void yield_for_awaited(unsigned worker);
    void cancel_pending() noexcept; // Terminal. Destroy unclaimed callbacks, then join in the destructor.
    unsigned peak_active() const noexcept;
    std::uint64_t claims() const noexcept;

private:
    struct Handoff {
        std::uint64_t id = 0;
        Claim first{};
        bool cancelled = false;
        std::promise<int> result;
        std::function<int(Claim)> body; // Destroy captures before a cancelled promise becomes ready.
    };
    using Lane = std::list<Handoff>;
    struct Next {
        Lane* lane = nullptr;
        Lane::iterator job{};
    };

    void work(unsigned worker) noexcept;
    void work_ordered(unsigned worker) noexcept;
    Next next_job(unsigned worker) noexcept;
    std::uint64_t queued_workers(std::uint64_t id) const noexcept;
    void activate(unsigned worker) noexcept;
    bool execute(Handoff& job, Claim claim) noexcept;
    void shut_down() noexcept;

    const WorkerPriorities priorities_;
    std::array<std::uint64_t, job_priority_names.size()> eligible_{}; // One bit per worker, immutable after startup.
    std::mutex mutex_;
    std::condition_variable wake_;
    std::vector<std::unique_ptr<Handoff>> slots_; // Default fixed ring.
    std::size_t head_ = 0, queued_ = 0;
    std::array<Lane, job_priority_names.size()> lanes_;
    std::array<Handoff*, max_workers> running_{};
    std::uint64_t awaited_ = 0, busy_workers_ = 0;
    std::atomic<std::uint64_t> awaited_workers_{0}; // Safe-point hint, rechecked under mutex_.
    bool closed_ = false;
    std::atomic<unsigned> peak_{0};
    std::atomic<std::uint64_t> claims_{0};
    std::vector<std::thread> threads_;
};

} // namespace salus::coop
