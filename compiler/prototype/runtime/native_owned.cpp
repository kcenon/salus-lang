#include "native_object.hpp"
#include "native_error.hpp"
#include "schedule_path.hpp"
#include "task_runtime.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

using salus::native::Object;
using salus::native::Panic;

thread_local unsigned destructor_depth = 0;
thread_local unsigned child_unwind_depth = 0;
thread_local void (*active_panic_notifier)(std::int32_t) = nullptr;
thread_local std::int32_t active_panic_attempt = 0;

struct Depth {
    unsigned& count;
    explicit Depth(unsigned& count) : count(count) { ++count; }
    ~Depth() { --count; }
};

bool unwinding() { return child_unwind_depth != 0 || std::uncaught_exceptions() != 0; }

[[noreturn]] void raise(const char* source, std::int32_t line, std::int32_t col, std::string message) {
    if (unwinding()) {
        try { salus::coop::StackTasks::finish_schedule(); }
        catch (const salus::coop::ScheduleMismatch& mismatch) {
            std::cerr << "salus: " << mismatch.what() << '\n';
            std::exit(2);
        }
        // 원래 패닉의 정리가 이미 보인 효과를 낸 뒤의 두 번째 패닉이다. 기록은 이 위치로 한 번만 게시한다.
        salus::native::notify_terminal_panic(source, line, col);
        salus_report_error(source, line, col, ("double panic while unwinding: " + message).c_str());
        salus::native::notify_terminal_note();
        std::exit(1);
    }
    if (active_panic_notifier) {
        auto fn = active_panic_notifier;
        const std::int32_t attempt = active_panic_attempt;
        active_panic_notifier = nullptr;
        fn(attempt);
    }
    throw Panic{source, {line, col}, std::move(message)};
}

} // namespace

extern "C" {

void salus_set_panic_notifier(void (*fn)(std::int32_t), std::int32_t attempt) {
    active_panic_notifier = fn;
    active_panic_attempt = attempt;
}

// Iterative LIFO destructor and child release; avoids C++ stack overflow on deep owned trees.
void salus_owned_drop(Object* ptr, std::int32_t depth) {
    if (!ptr) return;
    std::vector<Object*> work{ptr};
    std::exception_ptr pending_panic;
    std::optional<Depth> unwind_guard;
    while (!work.empty()) {
        Object* cur = work.back();
        work.pop_back();
        if (!cur) continue;
        if (cur->shared_refs.load(std::memory_order_relaxed) != 0 &&
            cur->shared_refs.fetch_sub(1, std::memory_order_acq_rel) != 1) {
            continue;
        }
        std::unique_ptr<Object> object(cur);
        if (object->sync_resource) {
            object->sync_resource->on_drop(unwinding());
            object->sync_resource.reset();
        }
        if (object->destructor && !salus::coop::is_hard_stopping()) {
            try {
                if (object->hit) object->hit(unwinding(), object->created.line, object->created.column);
                Depth cleanup(destructor_depth);
                salus::coop::detail::SyncRegion synchronous;
                object->destructor(depth, object.get());
            } catch (const Panic&) {
                if (!pending_panic) {
                    pending_panic = std::current_exception();
                    unwind_guard.emplace(child_unwind_depth);
                }
            }
        }
        object->release_children([&](Object* child) { work.push_back(child); });
    }
    unwind_guard.reset();
    if (pending_panic) std::rethrow_exception(pending_panic);
}

void salus_owned_assign(Object* dst, Object* src, std::int32_t depth) {
    if (!dst || !src || dst == src) return;
    std::swap(dst->members, src->members);
    std::swap(dst->resource, src->resource);
    std::swap(dst->sync_resource, src->sync_resource);
    std::swap(dst->retain_gap, src->retain_gap);
    std::swap(dst->created, src->created);
    salus_owned_drop(src, depth);
}

void salus_unboxed_dtor(salus::native::Destructor dtor, void* self, std::int32_t depth) {
    if (!dtor || salus::coop::is_hard_stopping()) return;
    Depth cleanup(destructor_depth);
    salus::coop::detail::SyncRegion synchronous;
    dtor(depth, self);
}

void salus_check_call(std::int32_t depth, const char* name, const char* source,
                      std::int32_t line, std::int32_t col) {
    std::string message;
    if (!salus::native::check_call_guard(depth, destructor_depth != 0, name, __builtin_frame_address(0), message)) {
        raise(source, line, col, std::move(message));
    }
}

[[noreturn]] void salus_raise(const char* source, std::int32_t line, std::int32_t col, const char* message) {
    raise(source, line, col, message);
}

// 네이티브 진입 함수 밖으로 나온 Salus 패닉을 종료 상태로 바꿔 CLI와 테스트가 해석할 수 있게 한다.
std::int32_t salus_try_main(std::int32_t (*entry)()) {
    try {
        return entry();
    } catch (const Panic& panic) {
        salus_report_error(panic.source, panic.pos.line, panic.pos.column, panic.message.c_str());
        return 1;
    }
}

} // extern "C"
