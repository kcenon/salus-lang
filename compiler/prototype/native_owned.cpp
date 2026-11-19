#include "native_cell.hpp"
#include "native_error.hpp"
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
        salus_report_error(source, line, col, ("double panic while unwinding: " + message).c_str());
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
        // The cursor already passed the failed child. The remaining fields
        // still belong to this object while the first panic propagates.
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

std::int32_t salus_try_main(std::int32_t (*entry)()) {
    try {
        return entry();
    } catch (const Panic& panic) {
        salus_report_error(panic.source, panic.pos.line, panic.pos.column, panic.message.c_str());
        return 1;
    }
}

} // extern "C"
