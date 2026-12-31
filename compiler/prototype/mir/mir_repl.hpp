#pragma once

// Persistent MIR VM REPL session engine (ADR-017 Gate 2).

#include "analysis.hpp"
#include "syntax.hpp"

#include <iosfwd>
#include <memory>
#include <string>
#include <vector>

namespace salus::mir {

class MirReplInterpreter {
public:
    MirReplInterpreter(std::istream& in, std::ostream& out, std::ostream& audit);
    ~MirReplInterpreter();
    MirReplInterpreter(const MirReplInterpreter&) = delete;
    MirReplInterpreter& operator=(const MirReplInterpreter&) = delete;

    std::string run_cell(const Program& program, const detail::Analysis& analysis,
                         const Statement& cell, const std::vector<Parameter>& params,
                         const detail::Signature& signature, const detail::Type& result_type);
    void set_trace(bool enabled);
    void clear_values();
    void close_cell_scope();

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace salus::mir
