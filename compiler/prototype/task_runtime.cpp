#include "task_runtime.hpp"
#include "schedule_path.hpp"
#include "schedule_tape.hpp"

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
    bool synchronous = false; // 동기 소멸자는 양보하지 않고 원자 연산을 사용할 수 있다.
    std::optional<std::int32_t>* previous = nullptr; // 파킹된 워커 스택에 있는 디버거의 결과 슬롯이다.
    std::size_t capture_bytes = 0;
    bool allow_ahead = false;
};

// 코디네이터가 실행 가능한 유일한 Salus 태스크를 가진다. 워커는 자신의
// 요청을 코디네이터에 맡기고, 코디네이터가 응답할 때까지 MIR 또는 LLVM 프레임을 파킹해 둔다.
// 워커의 코루틴은 첫 poll에서 호스트 스레드를 생성한다.
class Worker;
thread_local Worker* current_worker = nullptr;
struct HardStop {}; // 스케줄러가 파킹된 태스크를 파괴하면 남은 언어 정리 작업을 건너뛴다.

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
        // 코루틴으로 태스크를 실행하는 AST 기준에는 없는 호스트 스레드의 한계다. CPU 워커 수와는 상관없다.
        note_host_limit(HostLimit::Host);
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

    // 워커만 호출한다. 요청은 중단 동안 워커 스택에 남아 있다.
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

    // 코디네이터만 호출하며, 코디네이터는 answer()까지 요청을 소유한다.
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

    // 이 워커가 파킹된 동안에는 코디네이터만 취소 대상을 변경한다.
    // 워커는 일반 렉시컬 정리를 실행하는 동안 이를 읽을 수 있다.
    std::shared_ptr<Group> cancellation;
    TaskPanic observer; // 이 워커의 첫 요청 때 코디네이터에 전달된다.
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
    std::thread thread_; // 워커가 완전히 생성된 상태를 보도록 마지막에 초기화한다.
};

struct Runtime {
    // 핸들은 이번 실행 범위에 한정된다. 스케줄러는 파킹된 대기자 뒤의 channel/group 핸들이
    // 해제되기 전에 모든 태스크 프레임을 파괴한다.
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
        // 주 패닉은 언어 프레임의 ScopeClose를 건너뛸 수 있다.
        for (auto it = opened.rbegin(); it != opened.rend(); ++it) {
            scheduler.leave_scope(groups.at(*it));
            groups.erase(*it);
        }
        co_return worker.result();
    }
};

// 네이티브 태스크의 요청은 응답이 올 때까지 호출 스택에 남는다. 대기와 재개를 조정자가 순서대로 처리한다.
std::int32_t call(Request request) {
    if (!current_worker) throw std::logic_error("task operation outside a stack task");
    request.synchronous = detail::sync_depth() != 0;
    return current_worker->call(std::move(request));
}

} // namespace

// 프로그램 진입 함수를 공통 스케줄러 아래에서 실행해 네이티브 태스크에도 같은 실행 순서와 가상 시각을 적용한다.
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
