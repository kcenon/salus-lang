#pragma once

// Pimpl wrapper around the AST Interpreter (defined in engine_interpreter.cpp)
// so ReplSession (engine.cpp) can drive interactive evaluation without pulling
// the 2,500-line Interpreter implementation into engine.cpp.

#include "analysis.hpp"
#include "scheduler.hpp"
#include "syntax.hpp"

#include <iosfwd>
#include <memory>
#include <string>

namespace salus::engine_detail {

class ReplInterpreter {
public:
    ReplInterpreter(const detail::Analysis& analysis, std::istream& in, std::ostream& out,
                    std::ostream& audit, coop::Scheduler& scheduler, bool mask_output);
    ~ReplInterpreter();

    coop::Routine<int> run_cell(const Statement& cell, std::string& result);
    void abandon_after_panic();
    void clear_values();
    bool has_registrations() const;
    coop::Routine<int> close_cell_scope();

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace salus::engine_detail
