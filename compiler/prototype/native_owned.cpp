#include "native_cell.hpp"
#include "native_error.hpp"
#include "native_record.hpp"
#include "schedule_path.hpp"
#include "task_runtime.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

using Destructor = void (*)(std::int32_t, void*);
using DropHit = void (*)(std::int32_t, std::int32_t, std::int32_t);
using salus::native::OwnedChild;

struct Member {
    salus::native::Cell cell;
    OwnedChild kind = OwnedChild::Scalar;
};

struct Object {
    std::vector<Member> members;
    Destructor destructor;
    DropHit hit;
    salus::Position created;
};

using salus::native::Panic;

thread_local unsigned destructor_depth = 0;
thread_local unsigned child_unwind_depth = 0;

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
        salus::native::record_terminal_panic(source, line, col);
        salus_report_error(source, line, col, ("double panic while unwinding: " + message).c_str());
        salus::native::record_terminal_note();
        std::exit(1);
    }
    throw Panic{source, {line, col}, std::move(message)};
}

} // namespace

extern "C" {

Object* salus_owned_new(std::int32_t count, Destructor destructor, DropHit hit,
                        std::int32_t line, std::int32_t col) {
    return new Object{std::vector<Member>(static_cast<std::size_t>(count)), destructor, hit, {line, col}};
}

void* salus_owned_cell(Object* object, std::int32_t i) { return &object->members.at(i).cell; }

void salus_owned_tag(Object* object, std::int32_t i, std::int32_t kind) {
    object->members.at(i).kind = static_cast<OwnedChild>(kind);
}

// 소멸자와 자식 필드의 정리를 수행한다. 정상 종료와 패닉 언와인드에서 같은 객체를 두 번 정리하지 않도록 소유권을 따른다.
void salus_owned_drop(Object* ptr, std::int32_t depth) {
    if (!ptr) return;
    std::unique_ptr<Object> object(ptr);
    std::size_t remaining = object->members.size();
    auto drop_children = [&] {
        while (remaining > 0) {
            const Member& field = object->members[--remaining];
            if (field.kind == OwnedChild::Owned) salus_owned_drop(static_cast<Object*>(field.cell.handle()), depth);
            if (field.kind == OwnedChild::SharedArray)
                salus_array_release(static_cast<salus::native::Array*>(field.cell.handle()));
            if (field.kind == OwnedChild::SharedText)
                salus_text_release(static_cast<salus::native::Text*>(field.cell.handle()));
        }
    };
    try {
        if (object->destructor) {
            if (object->hit) object->hit(unwinding(), object->created.line, object->created.column);
            Depth cleanup(destructor_depth);
            salus::coop::detail::SyncRegion synchronous;
            object->destructor(depth, object.get());
        }
        drop_children();
    } catch (const Panic&) {
        // 커서는 이미 실패한 자식을 지나갔다. 첫 패닉이 전파되는 동안
        // 나머지 필드는 여전히 이 객체에 속한다.
        Depth unwind(child_unwind_depth);
        drop_children();
        throw;
    }
}

void salus_check_call(std::int32_t depth, const char* name, const char* source,
                      std::int32_t line, std::int32_t col) {
    const int limit = salus::call_limit + (destructor_depth ? salus::cleanup_call_reserve : 0);
    if (depth >= limit)
        raise(source, line, col, "recursion limit of " + std::to_string(limit) +
              " nested calls exceeded in `" + name + "`");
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
