#pragma once

#include "syntax.hpp"

#include <memory>

namespace salus {

// A checked module, its live bindings and a program input stream independent of
// the command console. close() runs the remaining Salus destructors and can diagnose.
class ReplSession {
public:
    ReplSession(Program module, std::istream& input, std::ostream& output, std::ostream& audit);
    ~ReplSession();
    std::string submit(std::string_view cell, bool type_only);
    std::string ownership(std::string_view name) const;
    void set_trace(bool enabled);
    void close();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

int run_repl(int argc, char** argv, std::istream& commands, std::ostream& output,
             std::ostream& diagnostics, bool interactive);

} // namespace salus
