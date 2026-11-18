#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {

// LLVM stores the checked element type directly at the cell address. The
// union sizes and aligns a cell for every type carried by the target ABI.
struct Text { const char* bytes; std::int64_t size; };
union Cell {
    void* child = nullptr;
    Text text;
    double number;
    std::int32_t integer;
    bool boolean;
};

struct Array {
    std::size_t references = 1;
    bool contains_arrays;
    std::vector<Cell> cells;
    Array(std::int32_t count, bool nested) : contains_arrays(nested), cells(count) {}
};

} // namespace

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
        for (const Cell& cell : array->cells) {
            Array* child;
            std::memcpy(&child, &cell, sizeof(child));
            salus_array_release(child);
        }
    }
    delete array;
}

void* salus_array_at(Array* array, std::int32_t index) {
    // Emitted code checks the signed index against the full logical length,
    // even for a repeated value or an empty array, before requesting a cell.
    return &array->cells.at(array->cells.size() == 1 ? 0 : static_cast<std::size_t>(index));
}

} // extern "C"
