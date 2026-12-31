#pragma once

namespace salus::cli {

// Built-in Debug Adapter Protocol server enforcing loopback-only TCP binding,
// constant-time session token authentication, and explicit confirmation before
// starting against declared production endpoints (CL-65).
int dap_command(int argc, char** argv);

} // namespace salus::cli
