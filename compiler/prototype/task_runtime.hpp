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
    static std::int32_t channel(std::int32_t capacity, Position pos);
    static std::int32_t open(Position pos);
    static void join(std::int32_t scope, Position pos);
    static void spawn(std::int32_t scope, Body child, Position pos);
    static void send(std::int32_t channel, std::int32_t value, Position pos);
    static std::int32_t receive(std::int32_t channel, Position pos);
};

} // namespace salus::coop
