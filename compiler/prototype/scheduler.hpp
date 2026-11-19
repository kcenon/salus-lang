#pragma once

#include <atomic>
#include <chrono>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <string>

#include "routine.hpp"
#include "syntax.hpp"

namespace salus::coop {

// A second panic during language cleanup halts every task immediately.
struct Halt {
    Diagnostic diagnostic;
};

struct Waiter;       // parked leaf operation (defined in scheduler.cpp)
struct YieldAwaiter; // child-first spawn yield
class CpuJobPool;
void poll_pool_job(); // Native loop backedge of a kernel whose logical turn may never be reached.
void finish_pool_schedule(); // Validate replay before an ordered callback terminates on double panic.

class AtomicI32 {
public:
    explicit AtomicI32(std::int32_t initial) : value_(initial) {}
private:
    friend struct Scheduler;
    std::atomic<std::int32_t> value_;
};

// Bounded FIFO channel. Invariants: receivers waiting => buffer empty; senders waiting => buffer full.
struct Channel {
    explicit Channel(std::int32_t positive_capacity);
    std::int32_t capacity;
    std::deque<std::int32_t> buffer;
    std::deque<Waiter*> senders;   // non-owning; each Waiter unlinks itself when destroyed
    std::deque<Waiter*> receivers;
};

// Accepted but uncollected CPU jobs per scope; one more submission is rejected before scheduling.
inline constexpr std::size_t kJobLimit = 256;
inline constexpr std::size_t kPoolCaptureLimit = 64 * 1024 * 1024;

// Result slot of one accepted CPU job, shared by the job's task and its scope's queue.
struct JobResult {
    std::uint64_t task = 0;            // job task id, named in the trace
    std::optional<std::int32_t> value; // set once the job returns normally
    JobPriority priority = JobPriority::Normal;
    std::uint64_t submitted_at = 0;    // number of CPU jobs dispatched at submission
    std::size_t capture_bytes = 0;     // charged until the callback and its captures have retired
    std::chrono::steady_clock::time_point submitted_time{}, started_time{}; // Only used with job statistics.
    Position pos;
};

struct Group {
    std::size_t live = 0;          // unfinished tasks spawned into this group or any nested scope
    std::deque<Waiter*> joiners;  // non-owning
    bool expired = false;          // the scope's deadline has fired (or was already due on open)
    std::shared_ptr<Group> parent; // enclosing scope; children own parents, never the reverse
    std::uint64_t owner = 0;       // task running the inline scope body (not counted in live)
    Position deadline_pos{};
    std::int32_t deadline = 0;     // valid when timer != 0
    std::uint64_t timer = 0;       // registry sequence of the pending deadline, 0 = none
    // CPU jobs of this scope only (not plain spawns, not nested scopes), in submission order.
    std::deque<std::shared_ptr<JobResult>> jobs; // accepted and not yet collected
    std::deque<Waiter*> collectors;              // non-owning; parked while the oldest job runs
};

// Local cancellation of a scope; not a Diagnostic and never a global failure.
struct Cancelled {
    std::shared_ptr<Group> group;
};

using TaskHit = std::function<void(const char*, Position)>;
using TaskPanic = std::function<void(const char* kind, Position)>;

struct Scheduler {
    explicit Scheduler(const RunOptions& options, TaskHit hit = {});
    ~Scheduler();
    Scheduler(const Scheduler&) = delete;
    Scheduler& operator=(const Scheduler&) = delete;

    int run(Routine<int> main, Position main_pos, std::int32_t initial_tick = 0);
    void set_trace(std::ostream* sink) { trace_ = sink; }
    Routine<int> spawn(std::shared_ptr<Group> group, Routine<int> child, Position pos);
    // Scoped CPU jobs. A job is an ordinary child of `group` (join still waits for it); its i32
    // result stays queued in submission order until next_job collects it or the scope closes.
    Routine<int> spawn_job(std::shared_ptr<Group> group, Routine<int> child, Position pos, JobPriority priority,
                           std::size_t capture_bytes = 0, std::function<int()> kernel = {}, bool allow_ahead = false);
    Routine<int> next_job(std::shared_ptr<Group> group, Position pos);
    Routine<int> join(std::shared_ptr<Group> group, Position pos);
    Routine<int> send(std::shared_ptr<Channel> channel, std::int32_t value, Position pos);
    Routine<int> receive(std::shared_ptr<Channel> channel, Position pos);
    Routine<int> load(AtomicI32& cell, Position pos, bool synchronous = false);
    Routine<int> store(AtomicI32& cell, std::int32_t value, Position pos, bool synchronous = false,
                       std::optional<std::int32_t>* previous = nullptr);

    // Virtual time and structured timeouts.
    std::shared_ptr<Group> open_scope(std::optional<std::int32_t> deadline, Position pos);
    void leave_scope(const std::shared_ptr<Group>& group) noexcept;
    std::int32_t now() const;
    Routine<int> sleep_until(std::int32_t tick, Position pos);
    // Debugger hook of the current task. A deadlock is reported on the
    // selected parked operation before the scheduler starts waking tasks.
    void observe_panics(TaskPanic observer);
    [[noreturn]] void fail(const char* kind, Position pos, const char* message);

private:
    friend struct Waiter;
    friend struct YieldAwaiter;
    struct Task;
    using TaskId = std::uint64_t;

    // Equal ticks expire deadlines before waking sleepers, then use registration order.
    enum class TimerKind { Deadline, Sleep };
    struct TimerKey {
        std::int32_t tick = 0;
        TimerKind kind = TimerKind::Deadline;
        std::uint64_t seq = 0;
        auto operator<=>(const TimerKey&) const = default;
    };
    struct Timer {
        std::weak_ptr<Group> group; // deadline entries
        Waiter* waiter = nullptr;   // sleep entries (the Waiter unlinks itself)
    };

    Task* enter();
    [[noreturn]] void throw_abort() const;
    void emit(TaskId id, const std::string& event, const char* point = nullptr, Position pos = {});
    void wake(Waiter* waiter);
    Task* add_task(Routine<int> root, std::shared_ptr<Group> group);
    void queue_child(TaskId id);
    void refresh_ready_job();
    Routine<int> pooled_result();
    Task* next_pool_job();
    void dispatch_pool_job(Task& task);
    void stop_pool_jobs();
    void finish(Task* t, int& main_result);
    void complete_job(Task& t, std::int32_t value);
    void retire(TaskId id);
    void begin_abort(std::exception_ptr error);
    void deadlock();
    bool can_switch() const;
    TaskId take_ready();
    void clear_tasks();
    bool timer_live(const Timer& timer) const;
    bool advance_clock();
    void expire(const std::shared_ptr<Group>& group);

    bool child_first_;
    bool newest_first_;
    ScheduleRun* choices_;
    ScheduleTape* tape_;
    std::ostream* trace_;
    TaskHit hit_;
    bool running_ = false;
    bool aborting_ = false;
    TaskId next_id_ = 0;
    std::uint64_t seq_ = 0;
    Task* current_ = nullptr;
    Position main_pos_{};
    std::deque<TaskId> ready_;
    // Only the selected job competes with ordinary ready tasks. Each priority lane is FIFO.
    std::array<std::deque<TaskId>, job_priority_names.size()> pending_jobs_;
    std::optional<TaskId> ready_job_;
    std::uint64_t jobs_dispatched_ = 0;
    unsigned job_workers_;
    std::ostream* job_stats_;
    std::unique_ptr<CpuJobPool> pool_;
    unsigned reserved_workers_ = 0; // Admitted callbacks retain their slot until their logical turn.
    std::uint64_t pool_dispatched_ = 0;
    std::size_t pool_jobs_ = 0, waiting_jobs_ = 0, capture_bytes_ = 0;
    std::size_t peak_pending_ = 0, peak_bytes_ = 0;
    std::map<TaskId, std::unique_ptr<Task>> tasks_;
    std::exception_ptr first_error_;
    std::int32_t now_ = 0;
    std::uint64_t timer_seq_ = 0;
    std::map<TimerKey, Timer> timers_;
};

} // namespace salus::coop
