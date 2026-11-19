#pragma once

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <string_view>

namespace salus {

// The same ID travels through a source literal, a line-oriented inventory and an editor tag.
inline bool valid_trace_id(std::string_view id) {
    const auto alnum = [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    };
    return !id.empty() && alnum(id.front()) && std::ranges::all_of(id, [&](char c) {
        return alnum(c) || c == '-' || c == '_' || c == '.';
    });
}

struct TraceLinks {
    std::set<std::string> requirements;
    std::map<std::string, std::string> controls; // Control ID -> hazard ID.
    std::set<std::string> verifies;
    bool operator==(const TraceLinks&) const = default;
};

} // namespace salus
