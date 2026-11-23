#include "native_object.hpp"

namespace salus::native {

void Object::drop_children(std::size_t& remaining, void (*drop)(Object*, std::int32_t), std::int32_t depth) {
    while (remaining > 0) {
        const Member& field = members[--remaining];
        if (field.kind == OwnedChild::Owned) drop(static_cast<Object*>(field.cell.handle()), depth);
        if (field.kind == OwnedChild::SharedArray) salus_array_release(static_cast<Array*>(field.cell.handle()));
        if (field.kind == OwnedChild::SharedText) salus_text_release(static_cast<Text*>(field.cell.handle()));
    }
}

} // namespace salus::native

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

} // extern "C"
