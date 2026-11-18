#include "native_cell.hpp"

#include <cstddef>
#include <vector>

namespace salus::native {

struct Array {
    std::size_t references = 1;
    bool contains_arrays;
    std::vector<Cell> cells;
    Array(std::int32_t count, bool nested) : contains_arrays(nested), cells(count) {}
};

} // namespace salus::native

using salus::native::Array;

extern "C" {

Array* salus_array_new(std::int32_t physical_count, std::int32_t nested) {
    return new Array(physical_count, nested != 0);
}

void salus_array_retain(Array* array) {
    if (array) ++array->references;
}

void salus_array_release(Array* array) {
    if (!array || --array->references != 0) return;
    if (array->contains_arrays) {
        for (const auto& cell : array->cells) salus_array_release(static_cast<Array*>(cell.handle()));
    }
    delete array;
}

void* salus_array_at(Array* array, std::int32_t index) {
    // Emitted code checks the signed index against the full logical length,
    // even for a repeated value or an empty array, before requesting a cell.
    return &array->cells.at(array->cells.size() == 1 ? 0 : static_cast<std::size_t>(index));
}

} // extern "C"
