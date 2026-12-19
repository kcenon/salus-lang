#pragma once

// 생성된 LLVM 모듈이 태스크·잡을 만들 때 부르는 런타임 C ABI다. 런타임(native_tasks.cpp)과 직접 C ABI
// 테스트(tests/g2/task_abi.cpp)가 이 선언을 함께 써서, 선언이 어긋나면 컴파일러가 거부한다.
//
// 인수 상자는 불투명한 void* 핸들이다. LLVM은 `ptr`로만 다루고, 태스크 본문은 `void(ptr)`, 잡 본문은
// `i32(ptr)`로 방출된다. 런타임은 정확히 이 함수 타입으로 본문을 부르고, 상자의 내부 타입은 런타임 안에서만 쓴다.
// salus_args_new가 만든 상자는 spawn 호출이 넘겨받으며, 태스크·잡이 끝나거나 취소되어 해제될 때 함께 해제된다.

#include <cstdint>

namespace salus::native {
struct Array;
struct Object;
struct Text;
} // namespace salus::native

using salus_task_body = void (*)(void* args);
using salus_job_body = std::int32_t (*)(void* args);
using salus_failure_notify = void (*)(std::int32_t attempt);

extern "C" {

void* salus_args_new(std::int32_t count);
void* salus_args_cell(void* box, std::int32_t index);
void salus_args_keep_array(void* box, std::int32_t index, salus::native::Array* array);
void salus_args_keep_text(void* box, std::int32_t index, salus::native::Text* text);
void salus_args_keep_owned(void* box, std::int32_t index, salus::native::Object* object);

void* salus_chan_box_new(std::int32_t kind);
void* salus_chan_box_cell(void* box);
void salus_chan_box_take(void* box);
void salus_channel_send_box(std::int32_t channel, void* box, std::int32_t line, std::int32_t col);
void salus_channel_send_box_at(std::int32_t channel, void* box, std::int32_t file, std::int32_t line,
                               std::int32_t col);
void* salus_channel_recv_box(std::int32_t channel, std::int32_t line, std::int32_t col);
void* salus_channel_recv_box_at(std::int32_t channel, std::int32_t file, std::int32_t line, std::int32_t col);
void salus_coro_req_send_box(void* cx, std::int32_t channel, void* box,
                             std::int32_t file, std::int32_t line, std::int32_t col);
void salus_coro_req_recv_box(void* cx, std::int32_t channel,
                             std::int32_t file, std::int32_t line, std::int32_t col);
void* salus_coro_take_box(void* cx);

// 다중 파일 모듈의 위치 인식 진입점이다. file은 진입 래퍼가 받은 경로 표의 색인이다.
void salus_task_spawn_at(std::int32_t scope, salus_task_body child, void* captured, std::int32_t file,
                         std::int32_t line, std::int32_t col);
void salus_job_spawn_at(std::int32_t scope, salus_job_body child, void* captured, std::int32_t file,
                        std::int32_t line, std::int32_t col, std::int32_t priority);
void salus_job_spawn_ahead_at(std::int32_t scope, salus_job_body child, void* captured, std::int32_t file,
                              std::int32_t line, std::int32_t col, std::int32_t priority);

// 이전에 방출된 LLVM 모듈과 단일 파일 프로그램이 쓰는 행·열 진입점이다(파일 0).
void salus_task_spawn(std::int32_t scope, salus_task_body child, void* captured, std::int32_t line,
                      std::int32_t col);
void salus_job_spawn(std::int32_t scope, salus_job_body child, void* captured, std::int32_t line, std::int32_t col,
                     std::int32_t priority);
void salus_job_spawn_ahead(std::int32_t scope, salus_job_body child, void* captured, std::int32_t line,
                           std::int32_t col, std::int32_t priority);
std::int32_t salus_task_supervise_at(std::int32_t max_restarts, std::int32_t within_ticks, salus_task_body child,
                                     void* captured, salus_failure_notify on_failure, std::int32_t file,
                                     std::int32_t line, std::int32_t col);
void salus_set_panic_notifier(salus_failure_notify fn, std::int32_t attempt);

} // extern "C"
