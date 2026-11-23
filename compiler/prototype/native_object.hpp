#pragma once

#include "native_cell.hpp"
#include "live_io.hpp"
#include "syntax.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace salus::native {

using Destructor = void (*)(std::int32_t, void*);
using DropHit = void (*)(std::int32_t, std::int32_t, std::int32_t);

struct Member {
    Cell cell;
    OwnedChild kind = OwnedChild::Scalar;
};

struct Object {
    std::vector<Member> members;
    Destructor destructor;
    DropHit hit;
    Position created;
    std::unique_ptr<live_io::Resource> resource{};

    void drop_children(std::size_t& remaining, void (*drop)(Object*, std::int32_t), std::int32_t depth);
};

// The native REPL only constructs objects without destructor or tracing callbacks.
void drop_repl_object(Object* ptr, std::int32_t depth) noexcept;

} // namespace salus::native

extern "C" salus::native::Object* salus_owned_new(std::int32_t count, salus::native::Destructor destructor,
                                                 salus::native::DropHit hit, std::int32_t line, std::int32_t col);
extern "C" void* salus_owned_cell(salus::native::Object* object, std::int32_t i);
extern "C" void salus_owned_tag(salus::native::Object* object, std::int32_t i, std::int32_t kind);
