# ADR-013: POSIX-Only Supported Targets for v0.x/v1 and Windows Exclusion Boundary

> **Language**: **English** | [한국어](adr-013-posix-v1-platform-policy.ko.md)

- **Status**: Accepted (Author Decision; Prototype & v1 Scope — solo maintainer `kcenon`, `clinical_regulatory_ready: false`, `v1_release_ready: false`)
- **Date**: 2026-12-20
- **Tracking**: [#479](https://github.com/kcenon/salus-lang/issues/479) · [#490](https://github.com/kcenon/salus-lang/issues/490) · [#89](https://github.com/kcenon/salus-lang/issues/89)

## Context

Issue [#490](https://github.com/kcenon/salus-lang/issues/490) audited Salus's cross-platform reality across compiler drivers, native code generation, C99 shims, optional `kcenon` adapters, and GitHub Actions CI:

1. **Unbuildable & unsupported Windows host paths**:
   - `compiler/prototype/native_text.cpp` directly invokes POSIX APIs (`arc4random_buf`, `getrandom`, `/dev/urandom`, `<fcntl.h>`, `<unistd.h>`).
   - `compiler/prototype/native_build.cpp` (`posix_spawnp`, `open`, `pwrite`, `pread`, `lstat`, `chmod`, `fchmod`, `dlopen`), `live_io.cpp`, `io_reactor.cpp` (`kqueue`/`epoll`/`poll`), `recording_file.cpp`, `mir_debug.cpp`, `git_history.cpp`, `cli_pkg.cpp`, all five C99 shims in `stdlib/salus/*_shim.c` (POSIX sockets, pthread mutexes, `umask`/`open`), and all optional `runtime/adapters/` C++20 adapters assume a POSIX execution environment.
   - `compiler/prototype/CMakeLists.txt` lacks Windows system libraries (`bcrypt.lib`, `ws2_32.lib`), and `native_build.cpp` `#ifdef _WIN32` stubs throw on `build`, `run --engine native`, `test --engines=both`, and native REPL.
   - `compiler/prototype/mir_llvm.cpp` emits Itanium C++ exception unwind personality (`@__gxx_personality_v0`) for landing pads rather than MSVC SEH (`__CxxFrameHandler3`) or COFF object semantics.
   - Zero Windows CI runners exist, and maintaining a solo-maintainer (`bus factor = 1`) dual POSIX + Win32/SEH toolchain would dilute safety and runtime verification across the three supported POSIX targets.
2. **Asymmetric POSIX CI coverage**:
   - While Linux x86-64 (`ubuntu-24.04`) ran the full regression and sanitizer suites and `release-multiplatform.yml` built `x86_64-unknown-linux-gnu`, `aarch64-unknown-linux-gnu`, and `aarch64-apple-darwin`, `macos-latest` in `ci-matrix.yml` previously ran only a 2-command smoke check.

## Options Evaluated

### Option A: Port Compiler, Shims, and LLVM EH to Native Windows (Win32 + SEH) Before v1
Rewrite file descriptor/reactor/spawn layers for Win32 HANDLEs, replace C99 POSIX sockets/pthreads across all five shims, emit Windows SEH unwind IR in `mir_llvm.cpp`, maintain `kcenon` MSVC builds, and provision Windows CI runners.

- **Pros**: Native Windows `.exe` builds without virtualization.
- **Cons**: Unacceptable solo-maintainer (`bus factor = 1`) complexity across security-critical unwind, sandbox, CSPRNG, and TLS/DICOM C shims before v0.2.0 alpha stabilization.

### Option B: Explicit POSIX-Only v0.x/v1 Boundary + Fail-Closed Diagnostics (Adopted)
Formalize the three supported POSIX target triples as the sole v0.x/v1 supported targets, expand macOS arm64 CI regression coverage (`safety-pr`, `test_cli.py`, 5-shim C99 ASan/UBSan) alongside `ubuntu-24.04` and target-approval CI while explicitly bounding per-platform scope, fail closed at CMake configure time, C++ preprocessor time, and CLI `--target` validation for Windows hosts/triples, and defer native Windows target qualification to [#89](https://github.com/kcenon/salus-lang/issues/89).

## Decision

Adopt **Option B (Explicit POSIX-Only v0.x/v1 Platform Boundary)**:

1. **Supported v0.x / v1 Native Targets**:
   - `x86_64-unknown-linux-gnu` (Linux x86-64 — primary clinical deployment & full CI gate target)
   - `aarch64-unknown-linux-gnu` (Linux arm64 — 4-suite target-approval, Docker multi-arch, and release archive CI target)
   - `aarch64-apple-darwin` (macOS arm64 — `safety-pr`, `test_cli.py`, 5-shim C99 ASan/UBSan, 4-suite target-approval, and release archive CI target)
2. **Unsupported Targets (Fail-Closed)**:
   - Windows hosts and target triples (`*-windows-*`, MSVC, MinGW, Cygwin) are **explicitly unsupported** in Salus v0.x and v1.0.
   - `compiler/prototype/CMakeLists.txt`, `runtime/adapters/CMakeLists.txt`, and `compiler/prototype/native_text.cpp` fail closed when configuring/compiling on `WIN32`/`_WIN32`.
   - `salus build --target` (`native_build.cpp`) and `salus emit-llvm --target` (`mir_llvm.cpp`) reject Windows/MSVC/MinGW/Cygwin triples with an explicit error citing `ADR-013` and listing the three supported POSIX targets.
   - Non-Windows experimental POSIX cross-triples (such as `riscv64-unknown-linux-gnu`) remain permitted in `emit-llvm` and report missing target runtime in `build` as before, keeping future POSIX expansion unblocked under [#89](https://github.com/kcenon/salus-lang/issues/89).
3. **Developer Guidance for Windows Workstations**:
   - Engineers on Windows hosts run Salus inside **WSL2** or the official Linux **Docker / Dev Container** images (`linux/amd64`, `linux/arm64`).
4. **Explicit Per-Platform CI Scope Matrix (No Overclaimed Parity)**:
   - `ubuntu-24.04` (`Linux-x86_64`): primary full gate (`safety-pr`, `test_cli.py`, `safety-pr-sanitizers` with LSan `detect_leaks=1`, TSan/MSan/quality, `prototype-lint`, G3/G3b workflows, `vscode-vsix` with `editor.cjs`).
   - `Darwin-arm64` runs in three disposable local macOS VMs on reviewed in-repository PRs to `develop` and on `develop` to `main` promotions. The first runs smoke, target approval, `safety-pr`, `test_perf_guarantees.py`, CLI, five C99 shims under ASan/UBSan (`detect_leaks=0`) and native REPL checks. The other two verify live adapters and Darwin packaging. `macos-arm64-target-approval.yml` verifies the owner's status for the current merge candidate and cleanup. Only `v*` tag pushes use hosted macOS for release artifacts.
   - `ubuntu-24.04-arm` (`Linux-aarch64`): runs the 4-suite `linux-arm64-target-approval.yml`, `docker-multiarch.yml`, and `release-multiplatform.yml`; does not run `safety-pr`, `test_cli.py`, compiler sanitizers, or VSIX PR workflows.

## Consequences

- Every CMake configure, compiler build, or `--target` CLI invocation targeting Windows fails closed immediately with actionable guidance instead of cryptic link/header errors or unsound stub behavior.
- Adding native Windows support or bare-metal targets later requires an explicit target qualification milestone under [#89](https://github.com/kcenon/salus-lang/issues/89) and separate unwind/shim testing.
