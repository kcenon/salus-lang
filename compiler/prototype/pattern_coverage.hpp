#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>

namespace salus {

// Non-adjacent, disjoint closed intervals. Inputs fit i32; widening keeps
// adjacency and the first missing value exact at both ends of the domain.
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
