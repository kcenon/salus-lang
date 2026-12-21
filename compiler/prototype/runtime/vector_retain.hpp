#pragma once

#include <cstddef>
#include <utility>
#include <vector>

namespace salus {

// 순회 중 슬롯은 보존한 접두부, 비운 한 구간, 아직 검사하지 않은 접미부 순서다.
// 콜백이나 소멸자가 패닉해도 남은 슬롯의 순서와 소유권을 유지한다.
class VectorRetainGap {
public:
    template<class T>
    void keep(std::vector<T>& entries, std::size_t index) {
        if (first_ == past_) return;
        entries[first_++] = std::exchange(entries[index], T{});
        past_ = index + 1;
    }

    template<class T>
    T reject(std::vector<T>& entries, std::size_t index) {
        if (first_ == past_) first_ = index;
        past_ = index + 1;
        return std::exchange(entries[index], T{});
    }

    template<class T>
    void finish(std::vector<T>& entries) {
        if (first_ == past_) return;
        entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(first_),
                      entries.begin() + static_cast<std::ptrdiff_t>(past_));
        first_ = past_ = 0;
    }

    bool is_gap(std::size_t index) const noexcept {
        return first_ < past_ && index >= first_ && index < past_;
    }

private:
    std::size_t first_ = 0;
    std::size_t past_ = 0;
};

} // namespace salus
