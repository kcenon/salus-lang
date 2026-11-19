#pragma once

#include "mir.hpp"

#include <map>

namespace salus::mir {

// A separately checked, pure scalar function. Each input names a slot of the paused frame.
struct DebugPredicate {
    Module code;
    std::vector<Index> inputs;
};

struct BreakpointMatches {
    std::vector<int> hits;
    std::vector<int> errors; // Report a run-time condition error once per rule.
};

class BreakpointRules {
public:
    explicit BreakpointRules(const Module& module);
    std::vector<int> lines() const;
    // On failure return a stable reason code and preserve the previous rule.
    std::string_view set(int id, int line, std::string_view condition, std::string_view hit);
    void erase(int id);
    BreakpointMatches match(const DebugSite& at, const DebugEvaluate& evaluate);

private:
    enum class Hit { Exactly, From, Multiple };
    struct Rule {
        std::string condition, hit;
        Hit mode = Hit::From;
        unsigned threshold = 1;
        std::uint64_t count = 0;
        bool warned = false;
        std::map<const Instruction*, DebugPredicate> predicates;
    };
    std::map<int, std::vector<std::pair<const Function*, const Instruction*>>> sites_;
    std::map<int, std::map<int, Rule>> by_line_;
};

} // namespace salus::mir
