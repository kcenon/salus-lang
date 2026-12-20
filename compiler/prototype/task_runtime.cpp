#include "task_runtime.hpp"
#include "schedule_path.hpp"
#include "schedule_tape.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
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
    ChannelPayload payload{};
    ChannelPayload reply_payload{};
};

// 코디네이터가 실행 가능한 유일한 Salus 태스크를 가진다. 워커는 자신의
// 요청을 코디네이터에 맡기고, 코디네이터가 응답할 때까지 MIR 또는 LLVM 프레임을 파킹해 둔다.
// 워커의 코루틴은 첫 poll에서 호스트 스레드를 생성한다.
class Worker;
struct CoroTaskState;
thread_local Worker* current_worker = nullptr;
thread_local CoroTaskState* current_coro = nullptr;
thread_local bool hard_stopping_flag = false;
std::atomic<std::uint64_t> legacy_worker_spawns{0};
struct HardStop {}; // 스케줄러가 파킹된 태스크를 파괴하면 남은 언어 정리 작업을 건너뛴다.

enum class CoroOp : std::uint8_t {
    None,
    Spawn,
    SpawnJob,
    NextJob,
    Join,
    Close,
    Sleep,
    Send,
    Receive,
    Load,
    Store,
    LiveIo,
};

struct CoroFrameI32Prefix {
    std::int32_t state;
    std::int32_t depth;
    void* child_ptr;
    void (*child_free)(void*);
    void* fmt;
    std::int32_t retval;
};

struct Runtime;

struct CoroLiveIoSpec {
    live_io::Op op = static_cast<live_io::Op>(0);
    live_io::Scalars scalars{};
    live_io::Resources resources{};
    std::string text;
    std::string extra;
    CoroLiveIoDeliverFn deliver;
};

struct CoroTaskState {
    Runtime* runtime = nullptr;
    CoroOp op = CoroOp::None;
    Position pos{};
    std::int32_t handle = 0;
    std::int32_t value = 0;
    CoroTaskBuildFn spawn_build;
    CoroPollFn spawn_poll = nullptr;
    StackTasks::Body job_kernel;
    std::size_t capture_bytes = 0;
    bool allow_ahead = false;
    CoroLiveIoSpec live_io;
    const char* last_live_source = nullptr;
    std::int32_t last_live_line = 0;
    std::int32_t last_live_col = 0;
    std::int32_t reply = 0;
    ChannelPayload payload{};
    ChannelPayload reply_payload{};
    std::exception_ptr pending_error{};
    std::shared_ptr<Group> cancellation;
    std::vector<std::int32_t> opened;
};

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
        }) {
        legacy_worker_spawns.fetch_add(1, std::memory_order_relaxed);
    }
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
    Request call_request(Request request) {
        std::unique_lock lock(mutex_);
        if (stopping_) throw HardStop{};
        pending_ = &request;
        cv_.notify_one();
        cv_.wait(lock, [&] { return !pending_ || stopping_; });
        if (stopping_) throw HardStop{};
        if (request.error) std::rethrow_exception(request.error);
        return request;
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
                case Op::Send: {
                    ChannelPayload p = std::move(request->payload);
                    if (!p.boxed && p.scalar == 0) p.scalar = request->value;
                    co_await scheduler.send_payload(channels.at(id), std::move(p), pos);
                    break;
                }
                case Op::Receive:
                    request->reply_payload = co_await scheduler.receive_payload(channels.at(id), pos);
                    request->reply = request->reply_payload.scalar;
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

    Routine<int> coro_task(CoroTaskBuildFn build, CoroPollFn poll, CoroEntryResultFn result_fn,
                           bool read_prefix_i32, Position) {
        CoroTaskState state;
        state.runtime = this;
        void* initial_frame = build();
        build = {};
        struct ScopeGuard {
            Runtime& runtime;
            std::vector<std::int32_t>& opened;
            ~ScopeGuard() {
                for (auto it = opened.rbegin(); it != opened.rend(); ++it) {
                    auto git = runtime.groups.find(*it);
                    if (git != runtime.groups.end()) {
                        runtime.scheduler.leave_scope(git->second);
                        runtime.groups.erase(git);
                    }
                }
                opened.clear();
            }
        } scope_guard{*this, state.opened};
        struct FrameGuard {
            CoroTaskState& state;
            CoroPollFn poll;
            void* frame;
            ~FrameGuard() {
                if (!frame) return;
                struct StopFlag {
                    bool saved;
                    explicit StopFlag(bool val) : saved(std::exchange(hard_stopping_flag, val)) {}
                    ~StopFlag() { hard_stopping_flag = saved; }
                } stop_guard(true);
                struct CoroRestore {
                    CoroTaskState* saved;
                    explicit CoroRestore(CoroTaskState* next) : saved(std::exchange(current_coro, next)) {}
                    ~CoroRestore() { current_coro = saved; }
                } coro_restore(&state);
                state.pending_error = std::make_exception_ptr(HardStop{});
                try {
                    (void)poll(frame, &state);
                } catch (...) {
                }
                std::free(frame);
                frame = nullptr;
            }
        } frame_guard{state, poll, initial_frame};

        for (;;) {
            state.op = CoroOp::None;
            int poll_rc = 0;
            {
                struct CoroRestore {
                    CoroTaskState* saved;
                    explicit CoroRestore(CoroTaskState* next) : saved(std::exchange(current_coro, next)) {}
                    ~CoroRestore() { current_coro = saved; }
                } coro_restore(&state);
                try {
                    poll_rc = poll(frame_guard.frame, &state);
                } catch (...) {
                    std::unique_ptr<void, decltype(&std::free)> dead(
                        std::exchange(frame_guard.frame, nullptr), &std::free);
                    throw;
                }
            }
            if (poll_rc == 0) {
                std::unique_ptr<void, decltype(&std::free)> done_frame(
                    std::exchange(frame_guard.frame, nullptr), &std::free);
                int res = 0;
                if (!state.cancellation) {
                    if (result_fn) {
                        struct CoroRestore {
                            CoroTaskState* saved;
                            explicit CoroRestore(CoroTaskState* next) : saved(std::exchange(current_coro, next)) {}
                            ~CoroRestore() { current_coro = saved; }
                        } coro_restore(&state);
                        res = result_fn(done_frame.get());
                    } else if (read_prefix_i32) {
                        res = static_cast<const CoroFrameI32Prefix*>(done_frame.get())->retval;
                    }
                }
                done_frame.reset();
                if (state.cancellation) throw Cancelled{state.cancellation};
                co_return res;
            }
            state.reply = 0;
            const Position pos = state.pos;
            const std::int32_t id = state.handle;
            try {
                switch (state.op) {
                case CoroOp::None:
                    throw std::logic_error("coroutine suspended without an operation");
                case CoroOp::Join:
                    co_await scheduler.join(groups.at(id), pos);
                    break;
                case CoroOp::Close: {
                    if (state.opened.empty() || state.opened.back() != id)
                        throw std::logic_error("invalid scope close order");
                    auto group = groups.at(id);
                    scheduler.leave_scope(group);
                    state.opened.pop_back();
                    groups.erase(id);
                    if (state.cancellation && state.cancellation != group) break;
                    state.cancellation.reset();
                    if (group->expired) co_await scheduler.join(group, pos);
                    state.reply = !group->expired;
                    break;
                }
                case CoroOp::Spawn:
                    co_await scheduler.spawn(
                        groups.at(id),
                        coro_task(std::move(state.spawn_build), state.spawn_poll, nullptr, false, pos),
                        pos);
                    break;
                case CoroOp::SpawnJob: {
                    Routine<int> reference;
                    StackTasks::Body kernel;
                    if (options.job_workers) {
                        kernel = std::move(state.job_kernel);
                    } else {
                        reference = coro_task(std::move(state.spawn_build), state.spawn_poll, nullptr, true, pos);
                    }
                    co_await scheduler.spawn_job(
                        groups.at(id), std::move(reference), pos, static_cast<JobPriority>(state.value),
                        state.capture_bytes, std::move(kernel), state.allow_ahead);
                    break;
                }
                case CoroOp::NextJob:
                    state.reply = co_await scheduler.next_job(groups.at(id), pos);
                    break;
                case CoroOp::Send: {
                    ChannelPayload p = std::move(state.payload);
                    if (!p.boxed && p.scalar == 0) p.scalar = state.value;
                    co_await scheduler.send_payload(channels.at(id), std::move(p), pos);
                    break;
                }
                case CoroOp::Receive:
                    state.reply_payload = co_await scheduler.receive_payload(channels.at(id), pos);
                    state.reply = state.reply_payload.scalar;
                    break;
                case CoroOp::Sleep:
                    co_await scheduler.sleep_until(state.value, pos);
                    break;
                case CoroOp::Load:
                    state.reply = co_await scheduler.load(atomics.at(id), pos, detail::sync_depth() != 0);
                    break;
                case CoroOp::Store:
                    co_await scheduler.store(atomics.at(id), state.value, pos, detail::sync_depth() != 0);
                    break;
                case CoroOp::LiveIo: {
                    live_io::Result lres = co_await scheduler.live_io_call(
                        state.live_io.op, state.live_io.scalars, state.live_io.resources,
                        std::move(state.live_io.text), std::move(state.live_io.extra));
                    state.reply = state.live_io.deliver ? state.live_io.deliver(std::move(lres)) : lres.integer;
                    break;
                }
                }
            } catch (const Halt&) {
                throw;
            } catch (const Cancelled& cancel) {
                state.cancellation = cancel.group;
            } catch (...) {
                state.pending_error = std::current_exception();
            }
            state.spawn_build = {};
            state.spawn_poll = nullptr;
            state.job_kernel = {};
            state.live_io = {};
            state.payload = {};
        }
    }
};

// 네이티브 태스크의 요청은 응답이 올 때까지 호출 스택에 남는다. 대기와 재개를 조정자가 순서대로 처리한다.
Request call_full(Request request) {
    if (!current_worker) throw std::logic_error("task operation outside a stack task");
    request.synchronous = detail::sync_depth() != 0;
    return current_worker->call_request(std::move(request));
}

std::int32_t call(Request request) { return call_full(std::move(request)).reply; }

CoroTaskState* coro_state_of(void* cx) {
    auto* state = static_cast<CoroTaskState*>(cx);
    if (!state || !state->runtime) throw std::logic_error("coroutine operation outside a task");
    return state;
}

} // namespace

bool is_hard_stopping() noexcept { return hard_stopping_flag; }

// 프로그램 진입 함수를 공통 스케줄러 아래에서 실행해 네이티브 태스크에도 같은 실행 순서와 가상 시각을 적용한다.
int StackTasks::run(const RunOptions& options, TaskHit hit, Position pos, Body main) {
    Runtime runtime(options, std::move(hit));
    return runtime.scheduler.run(runtime.task(std::move(main), pos), pos);
}

void StackTasks::observe_panics(TaskPanic observer) {
    if (current_coro) current_coro->runtime->scheduler.observe_panics(std::move(observer));
    else if (current_worker) current_worker->observer = std::move(observer);
}

std::istream& StackTasks::input() {
    if (current_coro) return current_coro->runtime->options.input ? *current_coro->runtime->options.input : std::cin;
    return current_worker && current_worker->options.input ? *current_worker->options.input : std::cin;
}

void StackTasks::finish_schedule() {
    if (current_coro) {
        if (current_coro->runtime->options.choices) current_coro->runtime->options.choices->finish();
        else finish_pool_schedule();
        return;
    }
    if (current_worker && current_worker->options.choices) current_worker->options.choices->finish();
    else finish_pool_schedule();
}

std::int32_t StackTasks::channel(std::int32_t capacity, Position pos) {
    if (current_coro) {
        auto& rt = *current_coro->runtime;
        if (capacity <= 0) rt.scheduler.fail("channel", pos, "channel capacity must be positive");
        const auto id = rt.handle();
        rt.channels.emplace(id, std::make_shared<Channel>(capacity));
        return id;
    }
    return call({Op::Channel, pos, 0, capacity});
}

std::int32_t StackTasks::open(Position pos) {
    if (current_coro) {
        auto& rt = *current_coro->runtime;
        const auto id = rt.handle();
        rt.groups.emplace(id, rt.scheduler.open_scope(std::nullopt, pos));
        current_coro->opened.push_back(id);
        return id;
    }
    return call({Op::Open, pos});
}

std::int32_t StackTasks::timed_open(std::int32_t deadline, Position pos) {
    if (current_coro) {
        auto& rt = *current_coro->runtime;
        const auto id = rt.handle();
        rt.groups.emplace(id, rt.scheduler.open_scope(deadline, pos));
        current_coro->opened.push_back(id);
        return id;
    }
    return call({Op::TimedOpen, pos, 0, deadline});
}

bool StackTasks::expired(std::int32_t scope) {
    if (current_coro) return current_coro->runtime->groups.at(scope)->expired;
    return call({Op::Expired, {}, scope}) != 0;
}

bool StackTasks::cancelled() {
    if (current_coro) return static_cast<bool>(current_coro->cancellation);
    return current_worker && current_worker->cancellation;
}

bool StackTasks::close(std::int32_t scope, Position pos) {
    if (current_coro) {
        auto& rt = *current_coro->runtime;
        if (current_coro->opened.empty() || current_coro->opened.back() != scope)
            throw std::logic_error("invalid scope close order");
        auto group = rt.groups.at(scope);
        rt.scheduler.leave_scope(group);
        current_coro->opened.pop_back();
        rt.groups.erase(scope);
        if (current_coro->cancellation && current_coro->cancellation != group) return false;
        current_coro->cancellation.reset();
        if (group->expired) rt.scheduler.join(group, pos).sync();
        return !group->expired;
    }
    return call({Op::Close, pos, scope}) != 0;
}

std::int32_t StackTasks::now() {
    if (current_coro) return current_coro->runtime->scheduler.now();
    return call({Op::Now, {}});
}

void StackTasks::sleep_until(std::int32_t tick, Position pos) { call({Op::Sleep, pos, 0, tick}); }

std::int32_t StackTasks::atomic(std::int32_t initial, Position pos) {
    if (current_coro) {
        auto& rt = *current_coro->runtime;
        const auto id = rt.handle();
        rt.atomics.try_emplace(id, initial);
        return id;
    }
    return call({Op::Atomic, pos, 0, initial});
}

std::int32_t StackTasks::load(std::int32_t cell, Position pos) {
    if (current_coro && detail::sync_depth() != 0) {
        auto& rt = *current_coro->runtime;
        return rt.scheduler.load(rt.atomics.at(cell), pos, true).sync();
    }
    return call({Op::Load, pos, cell});
}

void StackTasks::store(std::int32_t cell, std::int32_t value, Position pos, std::optional<std::int32_t>* previous) {
    if (current_coro && detail::sync_depth() != 0) {
        auto& rt = *current_coro->runtime;
        rt.scheduler.store(rt.atomics.at(cell), value, pos, true, previous).sync();
        return;
    }
    Request request{Op::Store, pos, cell, value};
    request.previous = previous;
    call(std::move(request));
}

void StackTasks::join(std::int32_t scope, Position pos) { call({Op::Join, pos, scope}); }

void StackTasks::spawn(std::int32_t scope, Body child, Position pos) {
    call({Op::Spawn, pos, scope, 0, std::move(child)});
}

bool StackTasks::pooled_jobs() {
    if (current_coro) return current_coro->runtime->options.job_workers != 0;
    return current_worker && current_worker->options.job_workers != 0;
}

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

void StackTasks::send_payload(std::int32_t channel, ChannelPayload value, Position pos) {
    Request req{Op::Send, pos, channel, value.scalar};
    req.payload = std::move(value);
    call_full(std::move(req));
}

ChannelPayload StackTasks::receive_payload(std::int32_t channel, Position pos) {
    return call_full({Op::Receive, pos, channel}).reply_payload;
}

int CoroTasks::run(const RunOptions& options, TaskHit hit, Position pos, CoroEntryNewFn entry_new,
                   CoroPollFn entry_poll, CoroEntryResultFn entry_result) {
    Runtime runtime(options, std::move(hit));
    return runtime.scheduler.run(
        runtime.coro_task([entry_new]() -> void* { return entry_new(); }, entry_poll, entry_result, false, pos),
        pos);
}

std::int32_t CoroTasks::take_reply(void* cx) {
    auto* state = coro_state_of(cx);
    if (state->pending_error) {
        std::rethrow_exception(std::exchange(state->pending_error, {}));
    }
    return state->reply;
}

ChannelPayload CoroTasks::take_payload(void* cx) {
    auto* state = coro_state_of(cx);
    if (state->pending_error) {
        std::rethrow_exception(std::exchange(state->pending_error, {}));
    }
    return std::exchange(state->reply_payload, {});
}

void CoroTasks::last_live_io_site(void* cx, const char*& source, std::int32_t& line, std::int32_t& col) noexcept {
    const auto* state = static_cast<const CoroTaskState*>(cx);
    if (!state) {
        source = nullptr;
        line = 0;
        col = 0;
        return;
    }
    source = state->last_live_source;
    line = state->last_live_line;
    col = state->last_live_col;
}

std::int32_t CoroTasks::now(void* cx) { return coro_state_of(cx)->runtime->scheduler.now(); }

bool CoroTasks::is_aborting(void* cx) noexcept {
    const auto* state = static_cast<const CoroTaskState*>(cx);
    return state && state->runtime && state->runtime->scheduler.is_aborting();
}

void CoroTasks::req_send(void* cx, std::int32_t channel, std::int32_t value, Position pos) {
    auto* state = coro_state_of(cx);
    state->op = CoroOp::Send;
    state->pos = pos;
    state->handle = channel;
    state->value = value;
    state->payload = ChannelPayload{value, {}};
}

void CoroTasks::req_recv(void* cx, std::int32_t channel, Position pos) {
    auto* state = coro_state_of(cx);
    state->op = CoroOp::Receive;
    state->pos = pos;
    state->handle = channel;
}

void CoroTasks::req_send_payload(void* cx, std::int32_t channel, ChannelPayload value, Position pos) {
    auto* state = coro_state_of(cx);
    state->op = CoroOp::Send;
    state->pos = pos;
    state->handle = channel;
    state->value = value.scalar;
    state->payload = std::move(value);
}

void CoroTasks::req_recv_payload(void* cx, std::int32_t channel, Position pos) {
    auto* state = coro_state_of(cx);
    state->op = CoroOp::Receive;
    state->pos = pos;
    state->handle = channel;
}

void CoroTasks::req_join(void* cx, std::int32_t scope, Position pos) {
    auto* state = coro_state_of(cx);
    state->op = CoroOp::Join;
    state->pos = pos;
    state->handle = scope;
}

void CoroTasks::req_close(void* cx, std::int32_t scope, Position pos) {
    auto* state = coro_state_of(cx);
    state->op = CoroOp::Close;
    state->pos = pos;
    state->handle = scope;
}

void CoroTasks::req_spawn(void* cx, std::int32_t scope, CoroTaskBuildFn build, CoroPollFn poll, Position pos) {
    auto* state = coro_state_of(cx);
    state->op = CoroOp::Spawn;
    state->pos = pos;
    state->handle = scope;
    state->spawn_build = std::move(build);
    state->spawn_poll = poll;
}

void CoroTasks::req_spawn_job(void* cx, std::int32_t scope, CoroTaskBuildFn build, CoroPollFn poll,
                              StackTasks::Body kernel, JobPriority priority, std::size_t capture_bytes,
                              bool allow_ahead, Position pos) {
    auto* state = coro_state_of(cx);
    state->op = CoroOp::SpawnJob;
    state->pos = pos;
    state->handle = scope;
    state->value = static_cast<std::int32_t>(priority);
    state->spawn_build = std::move(build);
    state->spawn_poll = poll;
    state->job_kernel = std::move(kernel);
    state->capture_bytes = capture_bytes;
    state->allow_ahead = allow_ahead;
}

void CoroTasks::req_next_job(void* cx, std::int32_t scope, Position pos) {
    auto* state = coro_state_of(cx);
    state->op = CoroOp::NextJob;
    state->pos = pos;
    state->handle = scope;
}

void CoroTasks::req_sleep(void* cx, std::int32_t tick, Position pos) {
    auto* state = coro_state_of(cx);
    state->op = CoroOp::Sleep;
    state->pos = pos;
    state->value = tick;
}

void CoroTasks::req_load(void* cx, std::int32_t cell, Position pos) {
    auto* state = coro_state_of(cx);
    state->op = CoroOp::Load;
    state->pos = pos;
    state->handle = cell;
}

void CoroTasks::req_store(void* cx, std::int32_t cell, std::int32_t value, Position pos) {
    auto* state = coro_state_of(cx);
    state->op = CoroOp::Store;
    state->pos = pos;
    state->handle = cell;
    state->value = value;
}

void CoroTasks::req_live_io(void* cx, live_io::Op op, live_io::Scalars scalars, live_io::Resources resources,
                            std::string text, std::string extra, const char* source, std::int32_t line,
                            std::int32_t col, CoroLiveIoDeliverFn deliver) {
    auto* state = coro_state_of(cx);
    state->op = CoroOp::LiveIo;
    state->live_io.op = op;
    state->live_io.scalars = scalars;
    state->live_io.resources = resources;
    state->live_io.text = std::move(text);
    state->live_io.extra = std::move(extra);
    state->live_io.deliver = std::move(deliver);
    state->last_live_source = source;
    state->last_live_line = line;
    state->last_live_col = col;
}

} // namespace salus::coop

extern "C" std::uint64_t salus_rt_legacy_worker_spawns(void) noexcept {
    return salus::coop::legacy_worker_spawns.load(std::memory_order_relaxed);
}
