#include "../../../runtime/abi/salus_rt_exec.h"
#include "../../../runtime/abi/salus_rt_handle_table.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <memory>
#include <mutex>
#include <new>
#include <thread>
#include <utility>
#include <vector>

#if defined(__clang__) || defined(__GNUC__)
#define SALUS_RT_WEAK __attribute__((weak))
#else
#define SALUS_RT_WEAK
#endif

namespace {

constexpr std::size_t kMaxExecSlots = 64;
constexpr std::int32_t kMaxExecWorkers = 64;
constexpr std::size_t kMaxExecQueued = 65536;

enum class TaskState : std::uint8_t {
    Idle = 0,
    Queued = 1,
    Polling = 2,
    Notified = 3,
    Done = 4,
};

struct ExecSlot;
struct ExecTask;

} // namespace

struct salus_rt_waker {
    std::weak_ptr<ExecTask> task;
    std::weak_ptr<ExecSlot> slot;
};

namespace {

struct ExecTask {
    std::uint64_t id = 0;
    salus_rt_poll_fn poll = nullptr;
    salus_rt_drop_fn drop = nullptr;
    void* frame = nullptr;
    bool is_send = false;
    std::atomic<std::uint8_t> state{static_cast<std::uint8_t>(TaskState::Queued)};
    salus_rt_waker inline_waker{};

    ~ExecTask() {
        const auto prev = state.exchange(static_cast<std::uint8_t>(TaskState::Done), std::memory_order_acq_rel);
        if (prev != static_cast<std::uint8_t>(TaskState::Done) && drop) {
            drop(frame);
        }
        drop = nullptr;
        frame = nullptr;
    }
};

struct WorkerQueue {
    std::mutex mu;
    std::deque<std::shared_ptr<ExecTask>> deque;
};

struct ExecSlot : std::enable_shared_from_this<ExecSlot> {
    std::int32_t handle_id = 0;
    std::int32_t worker_count = 0;
    std::atomic<bool> stopping{false};
    std::atomic<bool> has_panic{false};
    std::atomic<std::uint64_t> next_task_id{1};
    std::atomic<std::uint64_t> batch_completed{0};
    std::atomic<std::size_t> live_tasks{0};
    std::atomic<std::size_t> queued_send{0};
    std::atomic<std::size_t> inflight_send{0};
    std::atomic<std::size_t> rr_cursor{0};

    std::mutex local_mu;
    std::condition_variable local_cv;
    std::deque<std::shared_ptr<ExecTask>> local_ready;

    std::mutex send_mu;
    std::condition_variable send_cv;
    std::deque<std::shared_ptr<ExecTask>> global_send;
    std::vector<std::unique_ptr<WorkerQueue>> worker_queues;
    std::vector<std::thread> workers;

    std::mutex track_mu;
    std::vector<std::shared_ptr<ExecTask>> tracked_tasks;
    std::size_t track_compact_threshold = 1024;

    bool try_reserve_task() noexcept {
        std::size_t cur = live_tasks.load(std::memory_order_relaxed);
        while (cur < kMaxExecQueued) {
            if (live_tasks.compare_exchange_weak(cur, cur + 1, std::memory_order_acq_rel, std::memory_order_relaxed)) {
                return true;
            }
        }
        return false;
    }

    void track(const std::shared_ptr<ExecTask>& task) {
        std::lock_guard<std::mutex> lock(track_mu);
        tracked_tasks.push_back(task);
        if (tracked_tasks.size() >= track_compact_threshold) {
            tracked_tasks.erase(
                std::remove_if(tracked_tasks.begin(), tracked_tasks.end(),
                               [](const std::shared_ptr<ExecTask>& t) {
                                   return t->state.load(std::memory_order_relaxed) ==
                                          static_cast<std::uint8_t>(TaskState::Done);
                               }),
                tracked_tasks.end());
            track_compact_threshold = std::max<std::size_t>(1024, tracked_tasks.size() * 2);
        }
    }

    void push_local(std::shared_ptr<ExecTask> task) {
        {
            std::lock_guard<std::mutex> lock(local_mu);
            local_ready.push_back(std::move(task));
        }
        local_cv.notify_all();
    }

    void push_send(std::shared_ptr<ExecTask> task, std::int32_t current_worker_idx) {
        if (worker_count <= 0) {
            push_local(std::move(task));
            return;
        }
        inflight_send.fetch_add(1, std::memory_order_acq_rel);
        if (current_worker_idx >= 0 && static_cast<std::size_t>(current_worker_idx) < worker_queues.size()) {
            std::lock_guard<std::mutex> lock(worker_queues[static_cast<std::size_t>(current_worker_idx)]->mu);
            worker_queues[static_cast<std::size_t>(current_worker_idx)]->deque.push_front(std::move(task));
        } else {
            const std::size_t idx = rr_cursor.fetch_add(1, std::memory_order_relaxed) % worker_queues.size();
            std::lock_guard<std::mutex> lock(worker_queues[idx]->mu);
            worker_queues[idx]->deque.push_back(std::move(task));
        }
        queued_send.fetch_add(1, std::memory_order_acq_rel);
        {
            std::lock_guard<std::mutex> wake_lock(send_mu);
        }
        send_cv.notify_one();
    }

    void finish_send_step() noexcept {
        if (inflight_send.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            std::lock_guard<std::mutex> lock(local_mu);
            local_cv.notify_all();
        }
    }

    void finish_task(ExecTask& task, std::int32_t status) noexcept {
        const auto prev = task.state.exchange(static_cast<std::uint8_t>(TaskState::Done), std::memory_order_acq_rel);
        if (prev == static_cast<std::uint8_t>(TaskState::Done)) return;
        if (status == SALUS_RT_POLL_PANIC) {
            has_panic.store(true, std::memory_order_release);
        }
        if (auto drop = std::exchange(task.drop, nullptr)) {
            drop(std::exchange(task.frame, nullptr));
        }
        batch_completed.fetch_add(1, std::memory_order_relaxed);
        if (live_tasks.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            std::lock_guard<std::mutex> lock(local_mu);
            local_cv.notify_all();
        }
    }

    void poll_task(const std::shared_ptr<ExecTask>& task, std::int32_t current_worker_idx) noexcept {
        std::uint8_t expected = static_cast<std::uint8_t>(TaskState::Queued);
        if (!task->state.compare_exchange_strong(
                expected, static_cast<std::uint8_t>(TaskState::Polling), std::memory_order_acq_rel)) {
            return;
        }
        salus_rt_poll_context cx{&task->inline_waker, task->id, handle_id};
        std::int32_t status = SALUS_RT_POLL_PANIC;
        try {
            status = task->poll(task->frame, &cx);
        } catch (...) {
            status = SALUS_RT_POLL_PANIC;
        }
        if (status != SALUS_RT_POLL_PENDING) {
            finish_task(*task, status);
            return;
        }
        expected = static_cast<std::uint8_t>(TaskState::Polling);
        if (task->state.compare_exchange_strong(
                expected, static_cast<std::uint8_t>(TaskState::Idle), std::memory_order_acq_rel)) {
            return;
        }
        if (expected == static_cast<std::uint8_t>(TaskState::Notified) && !stopping.load(std::memory_order_acquire)) {
            std::uint8_t notif = static_cast<std::uint8_t>(TaskState::Notified);
            if (task->state.compare_exchange_strong(
                    notif, static_cast<std::uint8_t>(TaskState::Queued), std::memory_order_acq_rel)) {
                if (task->is_send) push_send(task, current_worker_idx);
                else push_local(task);
            }
        }
    }

    std::shared_ptr<ExecTask> try_pop_send(std::size_t worker_idx) noexcept {
        {
            std::lock_guard<std::mutex> lock(worker_queues[worker_idx]->mu);
            auto& q = worker_queues[worker_idx]->deque;
            if (!q.empty()) {
                auto t = std::move(q.front());
                q.pop_front();
                queued_send.fetch_sub(1, std::memory_order_acq_rel);
                return t;
            }
        }
        {
            std::lock_guard<std::mutex> lock(send_mu);
            if (!global_send.empty()) {
                auto t = std::move(global_send.front());
                global_send.pop_front();
                queued_send.fetch_sub(1, std::memory_order_acq_rel);
                return t;
            }
        }
        const std::size_t count = worker_queues.size();
        for (std::size_t offset = 1; offset < count; ++offset) {
            const std::size_t victim = (worker_idx + offset) % count;
            std::unique_lock<std::mutex> lock(worker_queues[victim]->mu, std::try_to_lock);
            if (!lock.owns_lock()) continue;
            auto& vq = worker_queues[victim]->deque;
            if (!vq.empty()) {
                auto t = std::move(vq.back());
                vq.pop_back();
                queued_send.fetch_sub(1, std::memory_order_acq_rel);
                return t;
            }
        }
        return nullptr;
    }

    void worker_loop(std::size_t worker_idx) noexcept {
        while (!stopping.load(std::memory_order_acquire)) {
            auto task = try_pop_send(worker_idx);
            if (!task) {
                std::unique_lock<std::mutex> lock(send_mu);
                send_cv.wait(lock, [&]() {
                    return stopping.load(std::memory_order_acquire) ||
                           queued_send.load(std::memory_order_acquire) > 0;
                });
                if (stopping.load(std::memory_order_acquire)) break;
                if (!global_send.empty()) {
                    task = std::move(global_send.front());
                    global_send.pop_front();
                    queued_send.fetch_sub(1, std::memory_order_acq_rel);
                }
            }
            if (task) {
                poll_task(task, static_cast<std::int32_t>(worker_idx));
                finish_send_step();
            }
        }
    }

    void stop_and_cleanup() noexcept {
        stopping.store(true, std::memory_order_release);
        send_cv.notify_all();
        {
            std::lock_guard<std::mutex> lock(local_mu);
            local_cv.notify_all();
        }
        for (auto& w : workers) {
            if (w.joinable()) w.join();
        }
        workers.clear();
        {
            std::lock_guard<std::mutex> lock(local_mu);
            local_ready.clear();
        }
        {
            std::lock_guard<std::mutex> lock(send_mu);
            global_send.clear();
        }
        for (auto& wq : worker_queues) {
            std::lock_guard<std::mutex> lock(wq->mu);
            wq->deque.clear();
        }
        queued_send.store(0, std::memory_order_release);
        inflight_send.store(0, std::memory_order_release);
        std::vector<std::shared_ptr<ExecTask>> remaining;
        {
            std::lock_guard<std::mutex> lock(track_mu);
            remaining.swap(tracked_tasks);
        }
        for (auto& t : remaining) {
            if (!t) continue;
            const auto prev = t->state.exchange(static_cast<std::uint8_t>(TaskState::Done), std::memory_order_acq_rel);
            if (prev != static_cast<std::uint8_t>(TaskState::Done)) {
                if (auto drop = std::exchange(t->drop, nullptr)) {
                    drop(std::exchange(t->frame, nullptr));
                }
                live_tasks.fetch_sub(1, std::memory_order_acq_rel);
            }
        }
    }
};

struct ExecRegistry {
    std::mutex mu;
    salus::rt::GenSlotTable<std::shared_ptr<ExecSlot>, kMaxExecSlots> table;

    ~ExecRegistry() {
        std::vector<std::shared_ptr<ExecSlot>> remaining;
        {
            std::lock_guard<std::mutex> lock(mu);
            remaining = table.drain_locked();
        }
        for (auto& slot : remaining) {
            if (slot) slot->stop_and_cleanup();
        }
    }
};

ExecRegistry& exec_registry() noexcept {
    static ExecRegistry state;
    return state;
}

std::shared_ptr<ExecSlot> lookup_exec(std::int32_t handle) noexcept {
    auto& reg = exec_registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    return reg.table.get_locked(handle);
}

void wake_task_impl(const std::shared_ptr<ExecTask>& task, const std::shared_ptr<ExecSlot>& slot) noexcept {
    if (!task || !slot || slot->stopping.load(std::memory_order_acquire)) return;
    std::uint8_t cur = task->state.load(std::memory_order_acquire);
    for (;;) {
        if (cur == static_cast<std::uint8_t>(TaskState::Queued) ||
            cur == static_cast<std::uint8_t>(TaskState::Notified) ||
            cur == static_cast<std::uint8_t>(TaskState::Done)) {
            return;
        }
        if (cur == static_cast<std::uint8_t>(TaskState::Idle)) {
            if (task->state.compare_exchange_weak(
                    cur, static_cast<std::uint8_t>(TaskState::Queued),
                    std::memory_order_acq_rel, std::memory_order_acquire)) {
                if (task->is_send) slot->push_send(task, -1);
                else slot->push_local(task);
                return;
            }
            continue;
        }
        if (cur == static_cast<std::uint8_t>(TaskState::Polling)) {
            if (task->state.compare_exchange_weak(
                    cur, static_cast<std::uint8_t>(TaskState::Notified),
                    std::memory_order_acq_rel, std::memory_order_acquire)) {
                return;
            }
        }
    }
}

std::int32_t spawn_impl(
    std::int32_t handle,
    salus_rt_poll_fn poll,
    salus_rt_drop_fn drop,
    void* frame,
    bool is_send,
    std::uint64_t* out_task_id) noexcept {
    if (!poll) return SALUS_RT_EXEC_ERR_INVALID;
    auto slot = lookup_exec(handle);
    if (!slot) return SALUS_RT_EXEC_ERR_NOT_FOUND;
    if (slot->stopping.load(std::memory_order_acquire)) return SALUS_RT_EXEC_ERR_CLOSED;
    if (!slot->try_reserve_task()) return SALUS_RT_EXEC_ERR_FULL;

    try {
        auto task = std::make_shared<ExecTask>();
        task->id = slot->next_task_id.fetch_add(1, std::memory_order_relaxed);
        task->poll = poll;
        task->drop = drop;
        task->frame = frame;
        task->is_send = is_send;
        task->inline_waker.task = task;
        task->inline_waker.slot = slot;
        slot->track(task);
        if (out_task_id) *out_task_id = task->id;
        if (is_send) slot->push_send(std::move(task), -1);
        else slot->push_local(std::move(task));
        return SALUS_RT_EXEC_OK;
    } catch (...) {
        slot->live_tasks.fetch_sub(1, std::memory_order_acq_rel);
        return SALUS_RT_EXEC_ERR_PANIC;
    }
}

} // namespace

extern "C" {

SALUS_RT_WEAK const char* salus_rt_exec_backend_name(void) {
    return "standalone";
}

SALUS_RT_WEAK int32_t salus_rt_exec_create(int32_t workers) {
    if (workers < 0 || workers > kMaxExecWorkers) return SALUS_RT_EXEC_ERR_INVALID;
    try {
        auto slot = std::make_shared<ExecSlot>();
        slot->worker_count = workers;
        for (std::int32_t i = 0; i < workers; ++i) {
            slot->worker_queues.push_back(std::make_unique<WorkerQueue>());
        }
        std::int32_t handle = SALUS_RT_EXEC_ERR_FULL;
        {
            auto& reg = exec_registry();
            std::lock_guard<std::mutex> lock(reg.mu);
            handle = reg.table.alloc_locked(std::shared_ptr<ExecSlot>(slot), SALUS_RT_EXEC_ERR_FULL);
        }
        if (handle < 1) return handle;
        slot->handle_id = handle;
        if (workers > 0) {
            try {
                slot->workers.reserve(static_cast<std::size_t>(workers));
                for (std::int32_t i = 0; i < workers; ++i) {
                    slot->workers.emplace_back([slot, idx = static_cast<std::size_t>(i)]() {
                        slot->worker_loop(idx);
                    });
                }
            } catch (...) {
                std::shared_ptr<ExecSlot> discarded;
                auto& reg = exec_registry();
                std::lock_guard<std::mutex> lock(reg.mu);
                reg.table.take_locked(handle, discarded);
                slot->stop_and_cleanup();
                return SALUS_RT_EXEC_ERR_PANIC;
            }
        }
        return handle;
    } catch (...) {
        return SALUS_RT_EXEC_ERR_PANIC;
    }
}

SALUS_RT_WEAK int32_t salus_rt_exec_spawn_local(
    int32_t handle,
    salus_rt_poll_fn poll,
    salus_rt_drop_fn drop,
    void* frame,
    uint64_t* out_task_id) {
    return spawn_impl(handle, poll, drop, frame, false, out_task_id);
}

SALUS_RT_WEAK int32_t salus_rt_exec_spawn_send(
    int32_t handle,
    salus_rt_poll_fn poll,
    salus_rt_drop_fn drop,
    void* frame,
    uint64_t* out_task_id) {
    return spawn_impl(handle, poll, drop, frame, true, out_task_id);
}

SALUS_RT_WEAK void salus_rt_waker_wake(salus_rt_waker* waker) {
    if (!waker) return;
    auto task = waker->task.lock();
    auto slot = waker->slot.lock();
    wake_task_impl(task, slot);
}

SALUS_RT_WEAK salus_rt_waker* salus_rt_waker_clone(const salus_rt_waker* waker) {
    if (!waker) return nullptr;
    return new (std::nothrow) salus_rt_waker{*waker};
}

SALUS_RT_WEAK void salus_rt_waker_drop(salus_rt_waker* waker) {
    delete waker;
}

SALUS_RT_WEAK int32_t salus_rt_exec_run_until_idle(int32_t handle, uint64_t* out_completed) {
    auto slot = lookup_exec(handle);
    if (!slot) return SALUS_RT_EXEC_ERR_NOT_FOUND;

    for (;;) {
        std::shared_ptr<ExecTask> next;
        {
            std::unique_lock<std::mutex> lock(slot->local_mu);
            if (!slot->local_ready.empty()) {
                next = std::move(slot->local_ready.front());
                slot->local_ready.pop_front();
            } else {
                if (slot->stopping.load(std::memory_order_acquire)) break;
                if (slot->inflight_send.load(std::memory_order_acquire) == 0) break;
                slot->local_cv.wait(lock, [&]() {
                    return slot->stopping.load(std::memory_order_acquire) ||
                           !slot->local_ready.empty() ||
                           slot->inflight_send.load(std::memory_order_acquire) == 0;
                });
                continue;
            }
        }
        if (next) {
            slot->poll_task(next, -1);
        }
    }

    if (out_completed) {
        *out_completed = slot->batch_completed.exchange(0, std::memory_order_acq_rel);
    }
    return slot->has_panic.exchange(false, std::memory_order_acq_rel) ? SALUS_RT_EXEC_ERR_PANIC : SALUS_RT_EXEC_OK;
}

SALUS_RT_WEAK int32_t salus_rt_exec_worker_count(int32_t handle) {
    auto slot = lookup_exec(handle);
    if (!slot) return SALUS_RT_EXEC_ERR_NOT_FOUND;
    return slot->worker_count;
}

SALUS_RT_WEAK int32_t salus_rt_exec_live_tasks(int32_t handle) {
    auto slot = lookup_exec(handle);
    if (!slot) return SALUS_RT_EXEC_ERR_NOT_FOUND;
    return static_cast<int32_t>(slot->live_tasks.load(std::memory_order_acquire));
}

SALUS_RT_WEAK int32_t salus_rt_exec_destroy(int32_t handle) {
    std::shared_ptr<ExecSlot> removed;
    {
        auto& reg = exec_registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        if (!reg.table.take_locked(handle, removed)) return SALUS_RT_EXEC_ERR_NOT_FOUND;
    }
    if (removed) {
        removed->stop_and_cleanup();
    }
    return SALUS_RT_EXEC_OK;
}

} // extern "C"
