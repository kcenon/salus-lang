#pragma once

#include "scheduler.hpp"

#include <functional>

namespace salus::coop {

// These synchronous entry points park the calling MIR or native stack at the
// same scheduler operations as the coroutine frontend. Handles belong to one run.
class StackTasks {
public:
    using Body = std::function<int()>;
    static int run(const RunOptions& options, TaskHit hit, Position pos, Body main);
    static void observe_panics(TaskPanic observer);
    static std::istream& input();
    static void finish_schedule(); // Also validates a path on an immediate native double panic.
    static std::int32_t channel(std::int32_t capacity, Position pos);
    static std::int32_t open(Position pos);
    static std::int32_t timed_open(std::int32_t deadline, Position pos);
    static bool expired(std::int32_t scope);
    static bool cancelled();
    static bool close(std::int32_t scope, Position pos);
    static std::int32_t now();
    static void sleep_until(std::int32_t tick, Position pos);
    static std::int32_t atomic(std::int32_t initial, Position pos);
    static std::int32_t load(std::int32_t cell, Position pos);
    static void store(std::int32_t cell, std::int32_t value, Position pos,
                      std::optional<std::int32_t>* previous = nullptr);
    static void join(std::int32_t scope, Position pos);
    static void spawn(std::int32_t scope, Body child, Position pos);
    static bool pooled_jobs();
    static void spawn_job(std::int32_t scope, Body child, Position pos, JobPriority priority,
                          std::size_t capture_bytes = 0, bool allow_ahead = false);
    // The oldest uncollected job result of `scope`, in submission order.
    static std::int32_t next_job(std::int32_t scope, Position pos);
    static void send(std::int32_t channel, std::int32_t value, Position pos);
    static std::int32_t receive(std::int32_t channel, Position pos);
};

} // namespace salus::coop
