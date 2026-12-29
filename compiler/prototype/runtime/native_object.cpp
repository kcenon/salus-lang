#include "native_object.hpp"

#include <cstddef>
#include <limits>
#include <new>

using salus::native::Destructor;
using salus::native::DropHit;
using salus::native::Member;
using salus::native::Object;
using salus::native::OwnedChild;

extern "C" {

Object* salus_owned_new(std::int32_t count, Destructor destructor, DropHit hit, std::int32_t line, std::int32_t col) {
    return new Object{std::vector<Member>(static_cast<std::size_t>(count)), destructor, hit, {line, col}};
}

void* salus_owned_cell(Object* object, std::int32_t i) { return &object->members.at(i).cell; }

void salus_owned_tag(Object* object, std::int32_t i, std::int32_t kind) {
    object->members.at(i).kind = static_cast<OwnedChild>(kind);
}

Object* salus_owned_clone_copy(Object* src) {
    if (!src) return nullptr;
    std::unique_ptr<Object> copy(new Object{src->members, src->destructor, src->hit, src->created});
    for (Member& m : copy->members) {
        void* handle = m.cell.handle();
        if (m.kind == OwnedChild::Owned && handle) {
            m.cell.child = salus_owned_clone_copy(static_cast<Object*>(handle));
        } else if (m.kind == OwnedChild::SharedArray && handle) {
            salus_array_retain(static_cast<salus::native::Array*>(handle));
        } else if (m.kind == OwnedChild::SharedText && handle) {
            salus_text_retain(static_cast<salus::native::Text*>(handle));
        }
    }
    return copy.release();
}

Object* salus_arc_wrap(Object* box) {
    if (!box) return nullptr;
    box->shared_refs.store(1, std::memory_order_relaxed);
    return box;
}

Object* salus_arc_clone(Object* source) {
    if (!source) return nullptr;
    source->shared_refs.fetch_add(1, std::memory_order_relaxed);
    return source;
}

Object* salus_arc_borrow(Object* source) { return source; }

std::int32_t salus_vector_len(Object* object) {
    object->retain_gap.finish(object->members);
    return static_cast<std::int32_t>(object->members.size());
}

void* salus_vector_append(Object* object, std::int32_t kind) {
    object->retain_gap.finish(object->members);
    if (object->members.size() >= static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()))
        return nullptr;
    try { object->members.emplace_back(); }
    catch (const std::bad_alloc&) { return nullptr; }
    Member& entry = object->members.back();
    entry.kind = static_cast<OwnedChild>(kind);
    return &entry.cell;
}

// 호출자가 범위를 검사하고 셀의 값을 가져간 뒤에만 호출한다.
void salus_vector_erase(Object* object, std::int32_t index) {
    object->members.erase(object->members.begin() + index);
}

void salus_vector_swap_erase(Object* object, std::int32_t index) {
    const auto i = static_cast<std::size_t>(index);
    if (i + 1 < object->members.size()) object->members[i] = object->members.back();
    object->members.pop_back();
}

void salus_vector_retain_keep(Object* object, std::int32_t index) {
    object->retain_gap.keep(object->members, static_cast<std::size_t>(index));
}

// LLVM은 셀에서 값을 읽어 호출한 프레임에 먼저 가져온다.
void salus_vector_retain_reject(Object* object, std::int32_t index) {
    object->retain_gap.reject(object->members, static_cast<std::size_t>(index));
}

void salus_vector_retain_finish(Object* object) {
    object->retain_gap.finish(object->members);
}

static_assert(offsetof(salus::native::Member, cell) == 0,
              "Member::cell must be at offset 0 for slice striding");

void* salus_object_slice_data(Object* object, std::int32_t offset, std::int32_t length) {
    if (!object || length <= 0) return nullptr;
    object->retain_gap.finish(object->members);
    return &object->members.at(static_cast<std::size_t>(offset)).cell;
}

std::int32_t salus_object_slice_stride() {
    return static_cast<std::int32_t>(sizeof(salus::native::Member));
}

} // extern "C"
