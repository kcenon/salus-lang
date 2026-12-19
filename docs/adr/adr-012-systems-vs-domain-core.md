# ADR-012: Safety-First Medical Systems Language with C-ABI Core Embeddability

> **Language**: **English** | [한국어](adr-012-systems-vs-domain-core.ko.md)

- **Status**: Accepted (Author Decision; Prototype Scope — solo maintainer `kcenon`, `clinical_regulatory_ready: false`, `v1_release_ready: false`)
- **Date**: 2026-12-19
- **Tracking**: [#479](https://github.com/kcenon/salus-lang/issues/479) · [#487](https://github.com/kcenon/salus-lang/issues/487)

## Context

The conservative pre-alpha re-evaluation (`#479`, `#487`) identified structural bottlenecks in Salus `0.1.6` that prevent both high-throughput native systems execution and low-friction clinical embedding:

1. **Pervasive aggregate heap-boxing**: `mir_llvm.cpp` allocated every `struct`, `enum`, `Option<T>`, `Result<T, E>`, tuple, `Vec<T>`, `Arc<T>`, and fixed-size copy array `[T; N]` on the C++ heap via `salus_owned_new` (`24 B` `Cell`, `32 B` `Member`, two heap allocations per value) and emitted external C ABI calls (`@salus_owned_cell`, `@salus_array_at`) for every field or index read. `Arc<T>` performed two separate allocations and two atomic refcounts (`std::shared_ptr<ArcStorage<Object*>>` wrapped in a shell `Object`). `salus_owned_drop` and `salus_array_release` recurred linearly on deep trees/chains, risking native stack overflow.
2. **Thread-per-task native async**: Native `async` spawned one OS `std::thread` per task synchronized via condition-variable lockstep without an OS `epoll`/`kqueue` reactor (`#488`).
3. **Runtime language accuracy & release optimization**: `libsalus_rt.a` compiles 21 C++20 `.cpp` runtime core files plus Monocypher C99 (while the 5 external I/O/protocol shims in `stdlib/salus/*_shim.c` are C99), whereas `CLAUDE.md` and architecture diagrams previously mislabeled `libsalus_rt.a` as pure C99. Both Debug and `--release` compiled with `-O2`, and native shims/runtime archives lacked `-Wframe-larger-than` guardrails.
4. **Governance & staffing posture**: With a single primary maintainer (`bus factor = 1`), zero independent external human reviewers, and 57/78 `[CL-*]` ledger claims at `Design only`, the v1 roadmap must align implementation effort with sustainable scope.

## Options Evaluated

### Option A: Safety-First Medical Systems Programming Language
Invest in LLVM native SSA/stack value unboxing for non-recursive aggregates, `#[repr(C)]` zero-copy C FFI, intrusive single-atomic `Arc<T>`, iterative drop worklists, two-layer `kcenon::thread_system` + stackless MIR coroutine `poll()` / `LocalSet` executor with `epoll`/`kqueue` (`#488`), deep clinical stdlib support (`#489`), and `--release` `-O3` optimization.

- **Pros**: Preserves Salus's unified 3-engine vision (`AST` / `MIR` / `LLVM`), supports standalone native medical services (e.g., MLLP bridges, DICOM TLS gateways, HL7-to-FHIR routers), and delivers native C-comparable layout and zero-heap hot loops.
- **Cons**: Requires disciplined scoping to avoid over-committing solo maintainer bandwidth before independent human review and bare-metal qualification.

### Option B: Safety-Verified Medical Domain Core / DSL Only
Restrict Salus strictly to compiling safety-checked clinical calculation/rule kernels (UCUM units, `Lps`/`Ras` spatial transforms, `Phi<T>` dataflow, DICOM/HL7 validators) invoked across FFI from host applications written in Rust or C++.

- **Pros**: Smaller runtime surface (could drop native concurrency/networking if hosts own I/O).
- **Cons**: Strands already-verified structured concurrency, deterministic MIR replay, `kcenon` live-link adapters, and standalone clinical gateway/TUI deliverables; still requires unboxed aggregates and `#[repr(C)]` FFI to embed kernels cleanly without C heap churn across host boundaries.

## Decision

Adopt **Option A (Safety-First Medical Systems Programming Language) with first-class C-ABI Core Embeddability**:

1. **Unboxed value representation & zero-copy C FFI (`#487`)**: Lower non-recursive `struct`, `enum`, `Option<T>`, `Result<T, E>`, tuples, and fixed-size arrays `[T; N]` to unboxed LLVM SSA/stack aggregates; add `#[repr(C)]` for C-compatible struct layout with `&T` / `&mut T` pointer passing in `extern "C"`; convert `Arc<T>` to single-atomic intrusive reference counting (`shared_refs`); make `salus_owned_drop` and `salus_array_release` iterative; and enforce `-Wframe-larger-than` stack-frame guardrails across C99 shims, `libsalus_rt.a`, and the compiler prototype.
2. **Release optimization posture (`-O3` enabled, ThinLTO deferred)**: Upgrade `salus build --release` across LLVM IR compilation, linking, and standalone C99 shims from `-O2` to `-O3` while preserving `CL-06` (checked integer arithmetic) and `CL-73` (precise effect ordering across panic points). Defer ThinLTO (`-flto=thin`) to post-alpha until a unified `clang++` + `lld` toolchain and deterministic LTO cache are standardized across Linux/macOS and `pacs_bridge` (which currently requires host `g++` on Ubuntu 24.04 because Clang 18 + `libstdc++-13` lacks C++23 `std::expected`), ensuring `matches_host_release` binary reproducibility remains intact.
3. **Structured native async & O(1) collections (`#488`)**: Replace thread-per-task lockstep with MIR stackless coroutine state machines + `LocalSet` / `kcenon::thread_system` executor and `epoll`/`kqueue` readiness, `Mutex<T>`, and O(1) hash maps/sets.
4. **C-ABI Core Embeddability preserved as a first-class subset**: Because unboxed values + `#[repr(C)]` + flat C ABI headers (`runtime/abi/salus_rt_*.h`) compose directly with C, C++, and Rust hosts, clinical safety kernels authored in Salus can also be embedded cleanly without Python or boxed runtime wrappers (`salus bindgen`).
5. **Conservative scope boundaries**: Keep `#83` (formal precise memory model), `#84` (bare-metal Class C allocation-free execution), `#86` (Cortex-R/M bare-metal qualification), direct C++ header interop, and 3D volume rendering deferred to post-v1 so v0.x alpha hardening remains achievable with `bus factor = 1`.

## Consequences

- **Wave 4A (`#487`)**: Implements strategic ADR-012, accurate C++20/C99 documentation for `libsalus_rt.a`, iterative drop worklists, intrusive `Arc<T>`, `-Wframe-larger-than`, `#[repr(C)]`, LLVM value unboxing, `--release` `-O3`, and `CL-17`/`CL-06`/`CL-73` IR/optimization parity tests.
- **Wave 4B (`#488`)**: Builds stackless MIR coroutines, `typed_thread_pool_t`, and `Mutex<T>` on top of unboxed aggregates and iterative drops.
- **Wave 5A (`#489`) & Wave 5B (`#490`)**: Expands clinical protocol depth and unifies POSIX cross-platform CI (`x86_64-linux-gnu`, `aarch64-linux-gnu`, `arm64-darwin`) toward `v0.2.0-alpha.1` while keeping `clinical_regulatory_ready: false` until independent external human reviews occur (`#32`).
