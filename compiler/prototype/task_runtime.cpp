#include "task_runtime.hpp"

#include <condition_variable>
#include <limits>
#include <map>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <utility>

namespace salus::coop {
namespace {

enum class Op { Channel, Open, Join, Spawn, Send, Receive };

struct Request {
    Op op;
    Position pos;
    std::int32_t handle = 0;
    std::int32_t value = 0;
    StackTasks::Body child{};
    std::int32_t reply = 0;
    std::exception_ptr error{};
};

// The coordinator has the only runnable Salus task. A worker lends its
// request to the coordinator and keeps its MIR or LLVM frames parked until
// the coordinator answers. Its coroutine creates the host thread on first poll.
class Worker;
thread_local Worker* current_worker = nullptr;
struct HardStop {}; // Skip remaining language cleanup when the scheduler destroys a parked task.

class Worker {
public:
    Worker(StackTasks::Body body, Position pos) try
        : thread_([this, body = std::move(body)] {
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

    int result() const {
        if (error_) std::rethrow_exception(error_);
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
    std::int32_t next_handle = 0;
    Scheduler scheduler;

    Runtime(const RunOptions& options, TaskHit hit)
        : scheduler(options.child_first, options.task_trace, options.newest_first, std::move(hit)) {}

    std::int32_t handle() {
        if (next_handle == std::numeric_limits<std::int32_t>::max())
            throw std::overflow_error("task handle space exhausted");
        return ++next_handle;
    }

    Routine<int> task(StackTasks::Body body, Position entry) {
        Worker worker(std::move(body), entry);
        while (auto* request = worker.next()) {
            const auto pos = request->pos;
            const auto id = request->handle;
            try {
                switch (request->op) {
                case Op::Channel:
                    if (request->value <= 0) throw Diagnostic{pos, "E_RUNTIME", "channel capacity must be positive"};
                    request->reply = handle();
                    channels.emplace(request->reply, std::make_shared<Channel>(request->value));
                    break;
                case Op::Open:
                    request->reply = handle();
                    groups.emplace(request->reply, scheduler.open_scope(std::nullopt, pos));
                    break;
                case Op::Join: {
                    auto group = groups.at(id);
                    try {
                        co_await scheduler.join(group, pos);
                    } catch (...) {
                        scheduler.leave_scope(group);
                        groups.erase(id);
                        throw;
                    }
                    scheduler.leave_scope(group);
                    groups.erase(id);
                    break;
                }
                case Op::Spawn:
                    co_await scheduler.spawn(groups.at(id), task(std::move(request->child), pos), pos);
                    break;
                case Op::Send:
                    co_await scheduler.send(channels.at(id), request->value, pos);
                    break;
                case Op::Receive:
                    request->reply = co_await scheduler.receive(channels.at(id), pos);
                    break;
                }
            } catch (...) {
                request->error = std::current_exception();
            }
            worker.answer();
        }
        co_return worker.result();
    }
};

std::int32_t call(Request request) {
    if (!current_worker) throw std::logic_error("task operation outside a stack task");
    return current_worker->call(std::move(request));
}

} // namespace

int StackTasks::run(const RunOptions& options, TaskHit hit, Position pos, Body main) {
    Runtime runtime(options, std::move(hit));
    return runtime.scheduler.run(runtime.task(std::move(main), pos), pos);
}

std::int32_t StackTasks::channel(std::int32_t capacity, Position pos) {
    return call({Op::Channel, pos, 0, capacity});
}

std::int32_t StackTasks::open(Position pos) { return call({Op::Open, pos}); }

void StackTasks::join(std::int32_t scope, Position pos) { call({Op::Join, pos, scope}); }

void StackTasks::spawn(std::int32_t scope, Body child, Position pos) {
    call({Op::Spawn, pos, scope, 0, std::move(child)});
}

void StackTasks::send(std::int32_t channel, std::int32_t value, Position pos) {
    call({Op::Send, pos, channel, value});
}

std::int32_t StackTasks::receive(std::int32_t channel, Position pos) {
    return call({Op::Receive, pos, channel});
}

} // namespace salus::coop
