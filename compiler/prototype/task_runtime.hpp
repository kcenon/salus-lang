#pragma once

#include "scheduler.hpp"

#include <functional>

namespace salus::coop {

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
};

} // namespace salus::coop
