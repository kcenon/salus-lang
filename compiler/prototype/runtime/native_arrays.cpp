#include "native_cell.hpp"

#include <atomic>
#include <cstddef>
#include <cstring>
#include <vector>

namespace salus::native {

struct Array {
    std::atomic<std::size_t> references{1};
    std::atomic<std::size_t> capture_size{0}; // 공유 중에는 불변이다. 제자리 쓰기 전에 무효화한다.
    ArrayElement element;
    std::vector<Cell> cells;
    Array(std::int32_t count, ArrayElement kind) : element(kind), cells(static_cast<std::size_t>(count)) {}
};

// 배열을 잡에 보낼 때 중첩 참조가 차지하는 공간도 계산한다. 이미 계산한 크기는 공유 배열에서 다시 사용할 수 있다.
std::size_t capture_bytes(Array* array) {
    if (!array) return 0;
    const auto cached = array->capture_size.load(std::memory_order_relaxed);
    if (cached) return cached;
    auto bytes = add_capture_bytes(sizeof(Array), array->cells.size() * sizeof(Cell));
    if (array->element == ArrayElement::NestedArray) {
        for (const auto& cell : array->cells)
            bytes = add_capture_bytes(bytes, capture_bytes(static_cast<Array*>(cell.handle())));
    } else if (array->element == ArrayElement::SharedText) {
        for (const auto& cell : array->cells)
            bytes = add_capture_bytes(bytes, capture_bytes(static_cast<Text*>(cell.handle())));
    }
    array->capture_size.store(bytes, std::memory_order_relaxed);
    return bytes;
}

} // namespace salus::native

using salus::native::Array;
using salus::native::ArrayElement;

extern "C" {

Array* salus_array_new(std::int32_t physical_count, std::int32_t element) {
    return new Array(physical_count, static_cast<ArrayElement>(element));
}

void salus_array_retain(Array* array) {
    if (array) array->references.fetch_add(1, std::memory_order_relaxed);
}

// Iterative release on last reference so deeply nested arrays cannot overflow the native stack.
void salus_array_release(Array* array) {
    if (!array || array->references.fetch_sub(1, std::memory_order_acq_rel) != 1) return;
    if (array->element != ArrayElement::NestedArray) {
        if (array->element == ArrayElement::SharedText) {
            for (const auto& cell : array->cells)
                salus_text_release(static_cast<salus::native::Text*>(cell.handle()));
        }
        delete array;
        return;
    }
    std::vector<Array*> work{array};
    while (!work.empty()) {
        Array* cur = work.back();
        work.pop_back();
        if (cur->element == ArrayElement::NestedArray) {
            for (const auto& cell : cur->cells) {
                auto* child = static_cast<Array*>(cell.handle());
                if (child && child->references.fetch_sub(1, std::memory_order_acq_rel) == 1)
                    work.push_back(child);
            }
        } else if (cur->element == ArrayElement::SharedText) {
            for (const auto& cell : cur->cells)
                salus_text_release(static_cast<salus::native::Text*>(cell.handle()));
        }
        delete cur;
    }
}

void* salus_array_at(Array* array, std::int32_t index) {
    // 생성된 코드는 셀을 요청하기 전에, 반복 값이나 빈 배열이라도
    // 부호 있는 인덱스를 전체 논리적 길이와 비교해 검사한다.
    return &array->cells.at(array->cells.size() == 1 ? 0 : static_cast<std::size_t>(index));
}

Array* salus_array_clone(Array* array, std::int32_t logical_length) {
    if (!array) return nullptr;
    const std::int32_t count = logical_length > 0 ? logical_length : 0;
    auto* copy = new Array(count, array->element);
    const std::size_t src_size = array->cells.size();
    if (src_size > 0) {
        for (std::int32_t i = 0; i < count; ++i) {
            const std::size_t dst_i = static_cast<std::size_t>(i);
            const std::size_t src_i = src_size == 1 ? 0 : dst_i;
            std::memcpy(&copy->cells[dst_i], &array->cells.at(src_i), sizeof(salus::native::Cell));
            if (copy->element == ArrayElement::NestedArray) {
                salus_array_retain(static_cast<Array*>(copy->cells[dst_i].handle()));
            } else if (copy->element == ArrayElement::SharedText) {
                salus_text_retain(static_cast<salus::native::Text*>(copy->cells[dst_i].handle()));
            }
        }
    }
    return copy;
}

Array* salus_array_for_write(Array* array, std::int32_t logical_length, std::int32_t reuse) {
    if (reuse && array && array->references.load(std::memory_order_acquire) == 1 &&
        array->cells.size() == static_cast<std::size_t>(logical_length)) {
        // 텍스트나 내부 배열 교체로 다음 작업의 캡처 크기가 달라질 수 있다.
        array->capture_size.store(0, std::memory_order_relaxed);
        salus_array_retain(array); // 호출자는 반환값을 설치한 뒤 이전 슬롯의 참조를 놓는다.
        return array;
    }
    return salus_array_clone(array, logical_length);
}

void* salus_array_slice_data(Array* array, std::int32_t offset, std::int32_t length) {
    if (!array || length <= 0 || array->cells.empty()) return nullptr;
    const std::size_t idx = array->cells.size() == 1 ? 0 : static_cast<std::size_t>(offset);
    return &array->cells.at(idx);
}

std::int32_t salus_array_slice_stride(Array* array) {
    if (!array || array->cells.size() <= 1) return 0;
    return static_cast<std::int32_t>(sizeof(salus::native::Cell));
}

} // extern "C"
