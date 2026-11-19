#include "task_runtime.hpp"
#include "schedule_path.hpp"

#include <condition_variable>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace salus::coop {
namespace {

enum class Op { Channel, Open, TimedOpen, Join, Close, Expired, Spawn, Send, Receive, Now, Sleep, Atomic, Load, Store,
                SpawnJob, NextJob };

struct Request {
    Op op;
    Position pos;
    std::int32_t handle = 0;
    std::int32_t value = 0;
    StackTasks::Body child{};
    std::int32_t reply = 0;
    std::exception_ptr error{};
    bool synchronous = false; // A synchronous destructor may use atomics without yielding.
    std::optional<std::int32_t>* previous = nullptr; // Debugger's result slot on the parked worker's stack.
    std::size_t capture_bytes = 0;
    bool allow_ahead = false;
};

// The coordinator has the only runnable Salus task. A worker lends its
// request to the coordinator and keeps its MIR or LLVM frames parked until
// the coordinator answers. Its coroutine creates the host thread on first poll.
class Worker;
thread_local Worker* current_worker = nullptr;
struct HardStop {}; // Skip remaining language cleanup when the scheduler destroys a parked task.

class Worker {
public:
    Worker(StackTasks::Body body, Position pos, const RunOptions& opts) try
        : options(opts), thread_([this, body = std::move(body)] {
            current_worker = this;
            try { result_ = body(); }
            catch (...) { error_ = std::current_exception(); }
            current_worker = nullptr;
            std::lock_guard lock(mutex_);
            done_ = true;
            cv_.notify_one();
        }) {}
    catch (const std::system_error& error) {
        throw Diagnostic{pos, "E_RUNTIME", "cannot start task worker: " + error.code().message()};
    }

    ~Worker() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
            cv_.notify_one();
        }
        thread_.join();
    }

    // Called only by the worker. The request stays on its stack across suspension.
    std::int32_t call(Request request) {
        std::unique_lock lock(mutex_);
        if (stopping_) throw HardStop{};
        pending_ = &request;
        cv_.notify_one();
        cv_.wait(lock, [&] { return !pending_ || stopping_; });
        if (stopping_) throw HardStop{};
        if (request.error) std::rethrow_exception(request.error);
        return request.reply;
    }

    // Called only by the coordinator, which owns the request until answer().
    Request* next() {
        std::unique_lock lock(mutex_);
        cv_.wait(lock, [&] { return pending_ || done_; });
        return pending_;
    }

    void answer() {
        std::lock_guard lock(mutex_);
        pending_ = nullptr;
        cv_.notify_one();
    }

    // Only the coordinator changes the cancellation target, while this worker
    // is parked. The worker can read it while running normal lexical cleanup.
    std::shared_ptr<Group> cancellation;
    TaskPanic observer; // Handed to the coordinator on this worker's first request.
    const RunOptions& options;

    int result() const {
        if (error_) std::rethrow_exception(error_);
        if (cancellation) throw Cancelled{cancellation};
        return result_;
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    Request* pending_ = nullptr;
    bool done_ = false;
    bool stopping_ = false;
    int result_ = 0;
    std::exception_ptr error_;
    std::thread thread_; // Initialize last so the worker sees fully constructed state.
};

struct Runtime {
    // Handles are scoped to this run. The scheduler destroys all task frames
    // before the channel/group handles behind parked waiters are released.
    std::map<std::int32_t, std::shared_ptr<Channel>> channels;
    std::map<std::int32_t, std::shared_ptr<Group>> groups;
    std::map<std::int32_t, AtomicI32> atomics;
    std::int32_t next_handle = 0;
    const RunOptions& options;
    Scheduler scheduler;

    Runtime(const RunOptions& opts, TaskHit hit)
        : options(opts), scheduler(opts, std::move(hit)) {}

    std::int32_t handle() {
        if (next_handle == std::numeric_limits<std::int32_t>::max())
            throw std::overflow_error("task handle space exhausted");
        return ++next_handle;
    }

    Routine<int> task(StackTasks::Body body, Position entry) {
        Worker worker(std::move(body), entry, options);
        std::vector<std::int32_t> opened;
        while (auto* request = worker.next()) {
            if (worker.observer) scheduler.observe_panics(std::exchange(worker.observer, {}));
            const auto pos = request->pos;
            const auto id = request->handle;
            try {
                switch (request->op) {
                case Op::Channel:
                    if (request->value <= 0) scheduler.fail("channel", pos, "channel capacity must be positive");
                    request->reply = handle();
                    channels.emplace(request->reply, std::make_shared<Channel>(request->value));
                    break;
                case Op::Open:
                case Op::TimedOpen: {
                    const std::optional<std::int32_t> deadline = request->op == Op::TimedOpen
                        ? std::optional(request->value) : std::nullopt;
                    request->reply = handle();
                    groups.emplace(request->reply, scheduler.open_scope(deadline, pos));
                    opened.push_back(request->reply);
                    break;
                }
                case Op::Expired:
                    request->reply = groups.at(id)->expired;
                    break;
                case Op::Join:
                    co_await scheduler.join(groups.at(id), pos);
                    break;
                case Op::Close: {
                    if (opened.empty() || opened.back() != id) throw std::logic_error("invalid scope close order");
                    auto group = groups.at(id);
                    scheduler.leave_scope(group);
                    opened.pop_back();
                    groups.erase(id);
                    if (worker.cancellation && worker.cancellation != group) break;
                    worker.cancellation.reset();
                    if (group->expired) co_await scheduler.join(group, pos);
                    request->reply = !group->expired;
                    break;
                }
                case Op::Spawn:
                    co_await scheduler.spawn(groups.at(id), task(std::move(request->child), pos), pos);
                    break;
                case Op::SpawnJob: {
                    Routine<int> reference;
                    StackTasks::Body kernel;
                    if (options.job_workers) kernel = std::move(request->child);
                    else reference = task(std::move(request->child), pos);
                    co_await scheduler.spawn_job(groups.at(id), std::move(reference), pos,
                                                 static_cast<JobPriority>(request->value), request->capture_bytes,
                                                 std::move(kernel), request->allow_ahead);
                    break;
                }
                case Op::NextJob:
                    request->reply = co_await scheduler.next_job(groups.at(id), pos);
                    break;
                case Op::Send:
                    co_await scheduler.send(channels.at(id), request->value, pos);
                    break;
                case Op::Receive:
                    request->reply = co_await scheduler.receive(channels.at(id), pos);
                    break;
                case Op::Now:
                    request->reply = scheduler.now();
                    break;
                case Op::Sleep:
                    co_await scheduler.sleep_until(request->value, pos);
                    break;
                case Op::Atomic:
                    request->reply = handle();
                    atomics.try_emplace(request->reply, request->value);
                    break;
                case Op::Load:
                    request->reply = co_await scheduler.load(atomics.at(id), pos, request->synchronous);
                    break;
                case Op::Store:
                    co_await scheduler.store(atomics.at(id), request->value, pos, request->synchronous, request->previous);
                    break;
                }
            } catch (const Cancelled& cancel) {
                worker.cancellation = cancel.group;
            } catch (...) {
                request->error = std::current_exception();
            }
            worker.answer();
        }
        // A primary panic may bypass ScopeClose in the language frames.
        for (auto it = opened.rbegin(); it != opened.rend(); ++it) {
            scheduler.leave_scope(groups.at(*it));
            groups.erase(*it);
        }
        co_return worker.result();
    }
};

std::int32_t call(Request request) {
    if (!current_worker) throw std::logic_error("task operation outside a stack task");
    request.synchronous = detail::sync_depth() != 0;
    return current_worker->call(std::move(request));
}

} // namespace

int StackTasks::run(const RunOptions& options, TaskHit hit, Position pos, Body main) {
    Runtime runtime(options, std::move(hit));
    return runtime.scheduler.run(runtime.task(std::move(main), pos), pos);
}

void StackTasks::observe_panics(TaskPanic observer) {
    if (current_worker) current_worker->observer = std::move(observer);
}

std::istream& StackTasks::input() {
    return current_worker && current_worker->options.input ? *current_worker->options.input : std::cin;
}

void StackTasks::finish_schedule() {
    if (current_worker && current_worker->options.choices) current_worker->options.choices->finish();
    else finish_pool_schedule();
}

std::int32_t StackTasks::channel(std::int32_t capacity, Position pos) {
    return call({Op::Channel, pos, 0, capacity});
}

std::int32_t StackTasks::open(Position pos) { return call({Op::Open, pos}); }

std::int32_t StackTasks::timed_open(std::int32_t deadline, Position pos) {
    return call({Op::TimedOpen, pos, 0, deadline});
}

bool StackTasks::expired(std::int32_t scope) { return call({Op::Expired, {}, scope}) != 0; }

bool StackTasks::cancelled() { return current_worker && current_worker->cancellation; }

bool StackTasks::close(std::int32_t scope, Position pos) { return call({Op::Close, pos, scope}) != 0; }

std::int32_t StackTasks::now() { return call({Op::Now, {}}); }

void StackTasks::sleep_until(std::int32_t tick, Position pos) { call({Op::Sleep, pos, 0, tick}); }

std::int32_t StackTasks::atomic(std::int32_t initial, Position pos) { return call({Op::Atomic, pos, 0, initial}); }

std::int32_t StackTasks::load(std::int32_t cell, Position pos) { return call({Op::Load, pos, cell}); }

void StackTasks::store(std::int32_t cell, std::int32_t value, Position pos, std::optional<std::int32_t>* previous) {
    Request request{Op::Store, pos, cell, value};
    request.previous = previous;
    call(std::move(request));
}

void StackTasks::join(std::int32_t scope, Position pos) { call({Op::Join, pos, scope}); }

void StackTasks::spawn(std::int32_t scope, Body child, Position pos) {
    call({Op::Spawn, pos, scope, 0, std::move(child)});
}

bool StackTasks::pooled_jobs() { return current_worker && current_worker->options.job_workers != 0; }

void StackTasks::spawn_job(std::int32_t scope, Body child, Position pos, JobPriority priority,
                           std::size_t capture_bytes, bool allow_ahead) {
    Request request{Op::SpawnJob, pos, scope, static_cast<std::int32_t>(priority), std::move(child)};
    request.capture_bytes = capture_bytes;
    request.allow_ahead = allow_ahead;
    call(std::move(request));
}

std::int32_t StackTasks::next_job(std::int32_t scope, Position pos) {
    return call({Op::NextJob, pos, scope});
}

void StackTasks::send(std::int32_t channel, std::int32_t value, Position pos) {
    call({Op::Send, pos, channel, value});
}

std::int32_t StackTasks::receive(std::int32_t channel, Position pos) {
    return call({Op::Receive, pos, channel});
}

} // namespace salus::coop
