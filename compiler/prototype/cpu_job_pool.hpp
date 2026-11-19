#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace salus::coop {

// The coordinator selects jobs and publishes results. This bounded FIFO hands admitted
// callbacks to reusable threads. Destroy the pool on the coordinator to join them.
class CpuJobPool {
public:
    static constexpr unsigned max_workers = 64;
    explicit CpuJobPool(unsigned workers);
    ~CpuJobPool();
    CpuJobPool(const CpuJobPool&) = delete;
    CpuJobPool& operator=(const CpuJobPool&) = delete;

    // The result or exception is published after releasing the callback's captures.
    std::future<int> submit(std::function<int()> body);

    // Terminal. Unclaimed futures become broken promises. Claimed callbacks finish.
    void cancel_pending() noexcept;

    unsigned peak_active() const noexcept;

private:
    using Body = std::function<int()>;

    // Keeping captures outside the packaged_task shared state also releases them before a
    // cancelled future becomes ready. The coordinator can hold its future until publication.
    struct Handoff {
        std::packaged_task<int(Body&)> task;
        Body body;
    };

    void work() noexcept;
    int run(Body& body);
    void shut_down() noexcept;

    std::mutex mutex_;
    std::condition_variable wake_;
    std::vector<std::unique_ptr<Handoff>> slots_; // Fixed ring, protected by mutex_.
    std::size_t head_ = 0;
    std::size_t queued_ = 0;
    unsigned active_ = 0;
    bool closed_ = false;
    std::atomic<unsigned> peak_{0};
    std::vector<std::thread> threads_;
};

} // namespace salus::coop
