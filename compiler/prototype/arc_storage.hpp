#pragma once

#include <atomic>
#include <cstddef>
#include <utility>

namespace salus {

// 대여와 실행기의 임시 참조는 언어의 소유 핸들 수에 포함하지 않는다.
// 마지막 소유자는 자신이 실행 중인 정리 경로에서 페이로드를 소멸시킨다.
template<class Box>
struct ArcStorage {
    explicit ArcStorage(Box value) : box(std::move(value)) {}

    void retain() noexcept { handles.fetch_add(1, std::memory_order_relaxed); }
    bool release() noexcept { return handles.fetch_sub(1, std::memory_order_acq_rel) == 1; }

    Box box;

private:
    std::atomic_size_t handles{1};
};

} // namespace salus
