#pragma once

#include "native_cell.hpp"
#include "live_io.hpp"
#include "sync_storage.hpp"
#include "syntax.hpp"
#include "vector_retain.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace salus::native {

using Destructor = void (*)(std::int32_t, void*);
using DropHit = void (*)(std::int32_t, std::int32_t, std::int32_t);

struct Member {
    Cell cell;
    OwnedChild kind = OwnedChild::Scalar;
};

struct DestructorIdentity {
    std::uint32_t file;
    std::string name;
};

struct Object {
    std::vector<Member> members;
    Destructor destructor;
    DropHit hit;
    Position created;
    std::unique_ptr<live_io::Resource> resource{};
    std::unique_ptr<salus::SyncResource> sync_resource{};

    std::unique_ptr<DestructorIdentity> repl_destructor{};
    VectorRetainGap retain_gap{};
    std::atomic<std::size_t> shared_refs{0}; // 0: unique owner, >=1: intrusive Arc<T> refcount.

    // Enqueues Owned children in forward order so a LIFO worklist destroys them from last field to first.
    template<class PushOwned>
    void release_children(PushOwned push_owned) {
        for (const Member& field : members) {
            if (field.kind == OwnedChild::Owned && field.cell.handle())
                push_owned(static_cast<Object*>(field.cell.handle()));
            else if (field.kind == OwnedChild::SharedArray)
                salus_array_release(static_cast<Array*>(field.cell.handle()));
            else if (field.kind == OwnedChild::SharedText)
                salus_text_release(static_cast<Text*>(field.cell.handle()));
        }
        members.clear();
    }
};

} // namespace salus::native

extern "C" salus::native::Object* salus_owned_new(std::int32_t count, salus::native::Destructor destructor,
                                                 salus::native::DropHit hit, std::int32_t line, std::int32_t col);
extern "C" void* salus_owned_cell(salus::native::Object* object, std::int32_t i);
extern "C" void salus_owned_tag(salus::native::Object* object, std::int32_t i, std::int32_t kind);
extern "C" void salus_owned_assign(salus::native::Object* dst, salus::native::Object* src, std::int32_t depth);
extern "C" salus::native::Object* salus_owned_clone_copy(salus::native::Object* src);
extern "C" salus::native::Object* salus_arc_wrap(salus::native::Object* box);
extern "C" salus::native::Object* salus_arc_clone(salus::native::Object* source);
extern "C" salus::native::Object* salus_arc_borrow(salus::native::Object* source);
extern "C" std::int32_t salus_vector_len(salus::native::Object* object);
extern "C" void* salus_vector_append(salus::native::Object* object, std::int32_t kind);
extern "C" void salus_vector_erase(salus::native::Object* object, std::int32_t index);
extern "C" void salus_vector_swap_erase(salus::native::Object* object, std::int32_t index);
extern "C" void salus_vector_retain_keep(salus::native::Object* object, std::int32_t index);
extern "C" void salus_vector_retain_reject(salus::native::Object* object, std::int32_t index);
extern "C" void salus_vector_retain_finish(salus::native::Object* object);
extern "C" void* salus_object_slice_data(salus::native::Object* object, std::int32_t offset, std::int32_t length);
extern "C" std::int32_t salus_object_slice_stride();
