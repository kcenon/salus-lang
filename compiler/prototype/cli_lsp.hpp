#pragma once

#include <iosfwd>

namespace salus::cli {

// Run the built-in stdio JSON-RPC 2.0 Language Server Protocol (LSP) server.
int run_lsp(std::istream& in, std::ostream& out);

} // namespace salus::cli
