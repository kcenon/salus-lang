#pragma once

// Shared with emitted LLVM. Inputs are coordinate differences in millimetres.
extern "C" double salus_hypot3(double dx, double dy, double dz) noexcept;
