# ADR-014: Six-Layer Compiler Modularization and Standardized CMake Install/CPack Packaging

> **Language**: **English** | [한국어](adr-014-compiler-layered-modularization.ko.md)

- **Status**: Accepted (Phase C Architecture Remediation — [#525](https://github.com/kcenon/salus-lang/issues/525))
- **Date**: 2026-12-21
- **Tracking**: [#525](https://github.com/kcenon/salus-lang/issues/525) · [#516](https://github.com/kcenon/salus-lang/issues/516)

## Context

Prior to Phase C remediation (`#525`), all 114 non-`third_party` `.cpp` and `.hpp` sources under `compiler/prototype/` lived in a single flat directory, compiled via a single monolithic `SALUS_COMPILER_LIB_SOURCES` target in `compiler/prototype/CMakeLists.txt` with no `GNUInstallDirs` `install()` or `CPack` packaging rules. At the same time, tooling (`tools/lint.py`, `tools/coverage.py`, `tools/mutate.py`, `tests/unit/test_frontend.py`) assumed top-level flat paths under `compiler/prototype/`.

This flat layout blurred subsystem ownership between parsing/modules, type checking/ownership, MIR/replay, LLVM codegen/native linking, standalone C++ runtime support, and CLI subcommands, and left release packaging dependent on ad-hoc script copies rather than standard CMake install prefixes.

## Decision

Adopt a six-layer directory structure inside `compiler/prototype/` together with layered CMake `OBJECT` targets and standardized `GNUInstallDirs` + `CPack` rules:

1. **Six Architectural Layers (`compiler/prototype/`)**:
   - `frontend/` (22 files): lexer, parser, syntax AST, formatter, project/module loader, units/scalar bounds, spatial types, editor text & navigation, trace links.
   - `typeck/` (13 files): static analyzer, ownership/NLL checker, pattern coverage, AST interpreter, type/declaration/call checkers.
   - `mir/` (22 files): MIR definitions, MIR lowering, MIR VM, breakpoints/debugger/hot-reload interface, deterministic `.salrec` recording/replay/schedule tape.
   - `codegen/` (4 files): LLVM IR lowering (`mir_llvm.cpp`, `mir_llvm_support.*`) and native build/linker driver (`native_build.cpp`).
   - `runtime/` (33 files; originally 34 before `native_rt_exec.cpp` was retired in ADR-016): cooperative scheduler and CPU job pool, stackless executor, I/O reactor, `live_io`, scalar I/O, intrusive reference/sync/record/text primitives, and `native_rt_pool.cpp`.
   - `cli/` (20 files; originally 18 before adding `git_history.{cpp,hpp}`): `main.cpp`, REPL, LSP, test/trace/impact/recording/pkg/SBOM commands, and git history helper.
   - Root retains only `version.hpp`, `CMakeLists.txt`, `Makefile`, and `third_party/`.

2. **Build System and Packaging Parity**:
   - `compiler/prototype/Makefile` introduces `VPATH := frontend:typeck:mir:codegen:runtime:cli` and `INC_FLAGS` while preserving single-line `SOURCES` and `RT_SOURCES` bare filenames required by `tools/coverage.py` and `tests/unit/test_frontend.py`.
   - `compiler/prototype/CMakeLists.txt` compiles the six layers as dedicated `OBJECT` libraries (`salus_frontend_obj`, `salus_typeck_obj`, `salus_mir_obj`, `salus_codegen_obj`, `salus_runtime_support_obj`, `salus_cli_obj`) linked into `salus_compiler_lib` and executable `salus` (`cli/main.cpp`), alongside standalone static runtime `salus_rt`.
   - Added `GNUInstallDirs` `install()` targets matching `salus` runtime discovery (`bin/salus`, `lib[64]/salus/libsalus_rt.a`, `share/salus/stdlib/salus`, `share/salus/runtime/abi`, and license notices) plus `CPack` `TGZ` packaging reading `VERSION`.

3. **Verification and Tooling Compatibility**:
   - Updated `tools/lint.py`, `tools/coverage.py`, `tools/mutate.py`, `tools/verify.py`, `tools/product_fuzz_evidence.py`, fuzz/G2 test harnesses, and CI workflows (`prototype-lint.yml`, `fuzz-nightly.yml`) to traverse all six layers cleanly without breaking existing unit/mock contracts.
   - Added `test_cmake_install_prefix_builds_and_runs_standalone` in `tests/prototype/test_cli_cross_target.py` to verify clean-env standalone builds directly from an installed CMake prefix.

## Consequences

- Subsystem boundaries across compiler phases are enforceable at directory and CMake target granularity without altering user-facing CLI behavior or Makefile workflows.
- Installed toolchains via `cmake --install` / `CPack` share the same self-contained `bin/` + `lib[64]/salus/` + `share/salus/` layout resolved by `native_build.cpp` and `modules.cpp`.
