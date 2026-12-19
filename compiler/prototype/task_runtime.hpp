#pragma once

#include "scheduler.hpp"

#include <cstdint>
#include <functional>
#include <string>

namespace salus::coop {

bool is_hard_stopping() noexcept;

using CoroEntryNewFn = void* (*)();
using CoroPollFn = std::int32_t (*)(void* frame, void* cx);
using CoroEntryResultFn = std::int32_t (*)(void* frame);
using CoroTaskBuildFn = std::function<void*()>;
using CoroLiveIoDeliverFn = std::function<std::int32_t(live_io::Result)>;

// 이 동기 진입점들은 호출한 MIR 또는 네이티브 스택을 코루틴 프런트엔드와
// 같은 스케줄러 연산에서 파킹한다. 핸들은 하나의 실행에 속한다.
// 일반 호출 스택을 사용하는 네이티브 태스크가 대기·재개를 협력 스케줄러에 요청하는 경계다. 요청에는 Salus 위치를 함께 넘긴다.
class StackTasks {
public:
    using Body = std::function<int()>;
    static int run(const RunOptions& options, TaskHit hit, Position pos, Body main);
    static void observe_panics(TaskPanic observer);
    static std::istream& input();
    static void finish_schedule(); // 즉시 발생한 네이티브 이중 패닉에서도 경로를 검증한다.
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
    // `scope`에서 아직 수집되지 않은 가장 오래된 작업 결과로, 제출 순서를 따른다.
    static std::int32_t next_job(std::int32_t scope, Position pos);
    static void send(std::int32_t channel, std::int32_t value, Position pos);
    static std::int32_t receive(std::int32_t channel, Position pos);
    static void send_payload(std::int32_t channel, ChannelPayload value, Position pos);
    static ChannelPayload receive_payload(std::int32_t channel, Position pos);
};

class CoroTasks {
public:
    static int run(const RunOptions& options, TaskHit hit, Position pos, CoroEntryNewFn entry_new,
                   CoroPollFn entry_poll, CoroEntryResultFn entry_result);
    static std::int32_t take_reply(void* cx);
    static ChannelPayload take_payload(void* cx);
    static void last_live_io_site(void* cx, const char*& source, std::int32_t& line, std::int32_t& col) noexcept;
    static std::int32_t now(void* cx);
    static bool is_aborting(void* cx) noexcept;
    static void req_send(void* cx, std::int32_t channel, std::int32_t value, Position pos);
    static void req_recv(void* cx, std::int32_t channel, Position pos);
    static void req_send_payload(void* cx, std::int32_t channel, ChannelPayload value, Position pos);
    static void req_recv_payload(void* cx, std::int32_t channel, Position pos);
    static void req_join(void* cx, std::int32_t scope, Position pos);
    static void req_close(void* cx, std::int32_t scope, Position pos);
    static void req_spawn(void* cx, std::int32_t scope, CoroTaskBuildFn build, CoroPollFn poll, Position pos);
    static void req_spawn_job(void* cx, std::int32_t scope, CoroTaskBuildFn build, CoroPollFn poll,
                              StackTasks::Body kernel, JobPriority priority, std::size_t capture_bytes,
                              bool allow_ahead, Position pos);
    static void req_next_job(void* cx, std::int32_t scope, Position pos);
    static void req_sleep(void* cx, std::int32_t tick, Position pos);
    static void req_load(void* cx, std::int32_t cell, Position pos);
    static void req_store(void* cx, std::int32_t cell, std::int32_t value, Position pos);
    static void req_live_io(void* cx, live_io::Op op, live_io::Scalars scalars, live_io::Resources resources,
                            std::string text, std::string extra, const char* source, std::int32_t line,
                            std::int32_t col, CoroLiveIoDeliverFn deliver);
};

} // namespace salus::coop

extern "C" std::uint64_t salus_rt_legacy_worker_spawns(void) noexcept;
