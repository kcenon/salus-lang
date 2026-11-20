// 생성된 LLVM 모듈이 쓰는 태스크 런타임 C ABI를 직접 부른다. 이전 모듈의 행·열 진입점과 다중 파일 모듈의
// `_at` 진입점이 같은 런타임에서 함께 동작하고, 진단 경로를 경로 표의 파일 번호로 고르는지 확인한다.
// 각 진입 래퍼는 실패를 표준 오류에 한 줄로 보고하고 1을 돌려주므로, 한 프로세스에서 여러 사례를 차례로 실행한다.
#include <cstdint>
#include <cstdio>
#include <utility>

extern "C" {
using Entry = std::int32_t (*)();
using Hit = void (*)(const char*, std::int32_t, std::int32_t);
using Result = void (*)(std::int32_t);

// 이전 ABI(단일 파일 모듈)
int salus_tasks_main(int, const char* const*, Entry, const char*, std::int32_t, std::int32_t, std::int32_t,
                     std::int32_t, Hit, Result);
int salus_tasks_main_path(int, const char* const*, Entry, const char*, std::int32_t, std::int32_t, std::int32_t,
                          std::int32_t, Hit, Result, const char*);
int salus_tasks_main_pinned(int, const char* const*, Entry, const char*, std::int32_t, std::int32_t, std::int32_t,
                            std::int32_t, Hit, Result, const char*, const char*);
std::int32_t salus_channel_new(std::int32_t, std::int32_t, std::int32_t);
void salus_sleep_until(std::int32_t, std::int32_t, std::int32_t);
std::int32_t salus_scope_open(std::int32_t, std::int32_t);
std::int32_t salus_job_next(std::int32_t, std::int32_t, std::int32_t);
void salus_scope_join(std::int32_t, std::int32_t, std::int32_t);
std::int32_t salus_scope_close(std::int32_t, std::int32_t, std::int32_t);

// 위치 인식 ABI(다중 파일 모듈)
int salus_tasks_main_sources(int, const char* const*, Entry, const char* const*, std::int32_t, std::int32_t,
                             std::int32_t, std::int32_t, std::int32_t, Hit, Result, const char*, const char*);
void* salus_args_new(std::int32_t);
std::int32_t salus_timed_open_at(std::int32_t, std::int32_t, std::int32_t, std::int32_t);
std::int32_t salus_scope_open_at(std::int32_t, std::int32_t, std::int32_t);
void salus_scope_join_at(std::int32_t, std::int32_t, std::int32_t, std::int32_t);
std::int32_t salus_scope_close_at(std::int32_t, std::int32_t, std::int32_t, std::int32_t);
void salus_task_spawn_at(std::int32_t, void (*)(void*), void*, std::int32_t, std::int32_t, std::int32_t);
void salus_job_spawn_at(std::int32_t, std::int32_t (*)(void*), void*, std::int32_t, std::int32_t, std::int32_t,
                        std::int32_t);
std::int32_t salus_job_next_at(std::int32_t, std::int32_t, std::int32_t, std::int32_t);
std::int32_t salus_channel_new_at(std::int32_t, std::int32_t, std::int32_t, std::int32_t);
std::int32_t salus_channel_receive_at(std::int32_t, std::int32_t, std::int32_t, std::int32_t);
std::int32_t salus_atomic_new_at(std::int32_t, std::int32_t, std::int32_t, std::int32_t);
void salus_atomic_store_at(std::int32_t, std::int32_t, std::int32_t, std::int32_t, std::int32_t);
std::int32_t salus_atomic_load_at(std::int32_t, std::int32_t, std::int32_t, std::int32_t);
std::int32_t salus_clock_now_at(std::int32_t, std::int32_t, std::int32_t);
void salus_sleep_until_at(std::int32_t, std::int32_t, std::int32_t, std::int32_t);
}

namespace {

const char* const argv[] = {"task-abi", nullptr};
const char* const two[] = {"app.sal", "lib/b.sal"};
std::int32_t file = 0; // 다음 사례의 연산이 쓰는 파일 번호다.
std::int32_t channel = 0;

void print(std::int32_t value) { std::printf("result %d\n", value); }

std::int32_t old_capacity() { return salus_channel_new(0, 4, 5); }
std::int32_t old_sleep() { salus_sleep_until(-1, 6, 7); return 0; }
std::int32_t old_empty_job() {
    const auto scope = salus_scope_open(2, 3);
    salus_job_next(scope, 8, 9);
    return 0;
}
std::int32_t negative_deadline() { return salus_timed_open_at(-1, file, 2, 3); }
std::int32_t kernel(void*) { return 42; }

// 시계·원자 변수·CPU 잡을 위치 인식 진입점으로 차례로 쓰고 결과를 합한다.
std::int32_t located_work() {
    salus_sleep_until_at(3, file, 1, 1);
    const auto cell = salus_atomic_new_at(5, file, 1, 2);
    salus_atomic_store_at(cell, salus_atomic_load_at(cell, file, 1, 3) + 1, file, 1, 4);
    const auto scope = salus_scope_open_at(file, 2, 1);
    salus_job_spawn_at(scope, kernel, salus_args_new(0), file, 2, 2, 1);
    const auto job = salus_job_next_at(scope, file, 2, 3);
    salus_scope_join_at(scope, file, 2, 1);
    salus_scope_close_at(scope, file, 2, 1);
    return job + salus_atomic_load_at(cell, file, 1, 5) + salus_clock_now_at(file, 1, 6);
}

void stuck_child(void*) { salus_channel_receive_at(channel, 1, 3, 15); }

// 자식은 lib/b.sal의 3:15에서, 부모는 app.sal의 3:15에서 같은 채널을 받으려고 기다린다.
std::int32_t cross_file_deadlock() {
    channel = salus_channel_new_at(1, 0, 1, 1);
    const auto scope = salus_scope_open_at(0, 2, 1);
    salus_task_spawn_at(scope, stuck_child, salus_args_new(0), 0, 2, 2);
    salus_channel_receive_at(channel, 0, 3, 15);
    return 0;
}

} // namespace

int main() {
    int failures = 0;
    // 이전 ABI는 시작 소스 하나의 경로를 쓴다.
    failures += salus_tasks_main(1, argv, old_capacity, "entry.sal", 1, 1, 0, 0, nullptr, nullptr);
    failures += salus_tasks_main_path(1, argv, old_sleep, "entry.sal", 1, 1, 0, 0, nullptr, nullptr, "v1");
    failures += salus_tasks_main_pinned(1, argv, old_empty_job, "entry.sal", 1, 1, 0, 0, nullptr, nullptr, nullptr,
                                        nullptr);
    // 경로 표는 파일 번호로 고르며, 표 밖의 번호는 시작 소스로 보고한다.
    for (const auto [index, count] : {std::pair{1, 2}, std::pair{0, 2}, std::pair{9, 2}, std::pair{1, 1}}) {
        file = index;
        failures += salus_tasks_main_sources(1, argv, negative_deadline, two, count, 1, 1, 0, 0, nullptr, nullptr,
                                             nullptr, nullptr);
    }
    file = 1;
    failures += salus_tasks_main_sources(1, argv, located_work, two, 2, 1, 1, 0, 0, nullptr, print, "v1", nullptr);
    // 행·열이 같은 두 대기자 가운데 먼저 멈춘 쪽을 스케줄러가 고른다. 기본 순서는 부모, child-first(1)는 자식이다.
    failures += salus_tasks_main_sources(1, argv, cross_file_deadlock, two, 2, 1, 1, 0, 0, nullptr, nullptr,
                                         nullptr, nullptr);
    failures += salus_tasks_main_sources(1, argv, cross_file_deadlock, two, 2, 1, 1, 1, 0, nullptr, nullptr,
                                         nullptr, nullptr);
    std::printf("failures %d\n", failures);
    return 0;
}
