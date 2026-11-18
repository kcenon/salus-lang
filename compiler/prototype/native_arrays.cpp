#include "native_cell.hpp"

#include <cstddef>
#include <vector>

namespace salus::native {

struct Array {
    std::size_t references = 1;
    ArrayElement element;
    std::vector<Cell> cells;
    Array(std::int32_t count, ArrayElement kind) : element(kind), cells(static_cast<std::size_t>(count)) {}
};

} // namespace salus::native

using salus::native::Array;
using salus::native::ArrayElement;

extern "C" {

Array* salus_array_new(std::int32_t physical_count, std::int32_t element) {
    return new Array(physical_count, static_cast<ArrayElement>(element));
}

void salus_array_retain(Array* array) {
    if (array) ++array->references;
}

void salus_array_release(Array* array) {
    if (!array || --array->references != 0) return;
    // LLVM retains on insertion, so each stored physical cell owns one reference.
    if (array->element == ArrayElement::NestedArray) {
        for (const auto& cell : array->cells) salus_array_release(static_cast<Array*>(cell.handle()));
    } else if (array->element == ArrayElement::SharedText) {
        for (const auto& cell : array->cells)
            salus_text_release(static_cast<salus::native::Text*>(cell.handle()));
    }
    delete array;
}

void* salus_array_at(Array* array, std::int32_t index) {
    // Emitted code checks the signed index against the full logical length,
    // even for a repeated value or an empty array, before requesting a cell.
    return &array->cells.at(array->cells.size() == 1 ? 0 : static_cast<std::size_t>(index));
}

} // extern "C"
