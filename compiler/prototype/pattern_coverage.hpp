#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>

namespace salus {

// 인접하지 않고 서로소인 닫힌 구간이다. 입력은 i32에 들어맞으며, 확장하면
// 정의역의 양 끝에서도 인접성과 첫 누락 값이 정확하게 유지된다.
// 이미 처리한 정수 구간을 합쳐 다음 패턴에서 빠진 값을 찾는다. 가드가 붙은 패턴은 가드가 거짓일 때 남는 경로도 고려해야 한다.
class PatternCoverage {
public:
    std::optional<std::int64_t> first_missing(std::int64_t lo, std::int64_t hi) const {
        const auto next = intervals_.upper_bound(lo);
        if (next == intervals_.begin()) return lo;
        const auto end = std::prev(next)->second;
        if (end < lo) return lo;
        if (end < hi) return end + 1;
        return std::nullopt;
    }

    void add(std::int64_t lo, std::int64_t hi) {
        auto first = intervals_.upper_bound(lo);
        if (first != intervals_.begin()) {
            const auto prev = std::prev(first);
            if (prev->second >= hi) return;
            if (prev->second + 1 >= lo) {
                lo = prev->first;
                first = prev;
            }
        }
        auto last = first;
        while (last != intervals_.end() && last->first <= hi + 1) {
            hi = std::max(hi, last->second);
            ++last;
        }
        intervals_.emplace_hint(intervals_.erase(first, last), lo, hi);
    }

private:
    std::map<std::int64_t, std::int64_t> intervals_;
};

} // namespace salus
