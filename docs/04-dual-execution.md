# 04. Dual Execution Model: One Semantics, Two Engines

> **Schedule** ([08](08-roadmap.md) 8.3, 8.6, 8.13): Precise mode (UB detection, dynamic PHI tracking, time-travel debugging) is a long-term roadmap item (P6); substitutes in v1 are described in 08 8.6. `med.render` (rendering) and the `wasm32` and Cortex-R/M targets are also on the long-term roadmap—v1 starts with Linux x86-64 only. Codec integration is the phase after v1 (P4). Read the corresponding sections of this document with this schedule in mind.

## 4.1 Overall Architecture

In the current prototype, `salus run` selects the MIR interpreter by default, `salus run --engine ast` selects the AST reference executor, and `salus build -o` produces a native binary via LLVM. All three commands accept `.salproj`'s `entry`. `salus verify` cross-checks per-test output, audits, and return values or panics across all three engines over a specified scope. The diagram below depicts the product-stage debug and release modes. [Project usage](usage.md#sharing-programs-and-verification-materials-with-salproj) · [Observation points pinned by G2](prereg/g2-coverage.md)

![Dual-Execution Pipeline & Differential Equivalence](images/diagrams/dual-execution-pipeline.svg)

| Stage / Mode | Components | Verification & Runtime Role |
|---|---|---|
| Shared Front-End | Lexer → Parser → Sema (ownership, NLL borrows, units, LPS/RAS, PHI) → HIR → Checked MIR | Guarantees both engines start from identical statically verified semantics [CL-62] |
| Interpreter Mode | `salus run`, `salus run --engine ast`, `salus repl`, `salus debug`, `salus replay` | DAP breakpoints, hot body reload, `--explore-schedules`, `constexpr fn`, mixed-mode native FFI |
| Native Compiled Mode | `salus build --release` (MIR opts → LLVM IR → ELF/Mach-O + `libsalus_rt.a`) | Zero DWARF/trace hooks [CL-01], PIE/ASLR/CFI hardening, priority CPU worker pool, signed release |
| Differential Oracle Loop | `salus test --engines=both`, `--record` / `replay`, M1 UCUM & CT HU oracles | Confirms byte-identical stdout, audit logs, exit codes, and panic sites across AST, MIR, and Native |

## 4.2 Why Split at MIR

- Splitting at source or AST would let two engines interpret semantics independently and drift apart. Salus splits at **MIR after all static checks complete**, so both engines start from the exact same program. The native path then runs MIR and LLVM optimizations; differential testing (4.6) verifies that optimizations preserve semantics. [CL-62]
- There is strong precedent: Rust runs borrow checking on MIR and uses the Miri MIR interpreter to catch UB; Swift checks ownership on SIL.
- However, Miri is a verification tool rather than a development runtime because of speed and FFI limitations. Salus's interpreter starts under the same constraints (performance in 4.3, mixed mode in 4.4.2).
- This architecture brings the topics of Chapter 1's "Language Processor Architecture" and "Virtual Machines" sections together inside a single toolchain.

## 4.3 Comparing the Two Modes

Synchronous functions in the CLI prototype—including unit quantities and fixed-length arrays—flow through this path. Both `run --engine mir` and `build` receive array element types, lengths, and index source locations from the same MIR. The interpreter checks bounds before reading an element, and native builds emit the identical check as an LLVM branch. [Runnable examples and supported scope](usage.md#running-the-same-source-on-mir-and-native)

Struct destructor bodies are also lowered to MIR functions. On normal exit, both engines execute the MIR drop instructions. On panic, the interpreter walks call frames backward to drop live owned values, while native code unwinds through LLVM landing pads that clean up the same owned slots before reporting the initial diagnostic. [Guard execution and tracing](usage.md#verifying-struct-ownership-and-drop-order)

Async function call stacks and arguments passed to child tasks also survive across await points. The MIR executor allocates a fresh MIR frame per child, and the LLVM backend emits an entry function matching the child's argument types. Both engines and the AST reference executor share the same cooperative scheduler ready queue and channel FIFO. The prototype preserves each started MIR or native task's stack on a host thread, lets only the single task chosen by the scheduler execute Salus code at a time, and reclaims channel and atomic-cell storage at program exit. [Measured comparison of two channel receive paths](prereg/g2-coverage.md#cross-checking-both-channel-receive-paths-from-the-same-binary)

When a deadline expires, the scheduler wakes the task's waiting operation. Both backends follow the cancellation path recorded in MIR to drop owned values in that scope cleanly. A timed scope returns `false` once child cleanup finishes, while cancellation belonging to an outer scope propagates to the caller. If an assertion fails during cleanup, that failure becomes the primary panic. [CL-39] `AtomicI32` loads and stores run under the same scheduler using C++ `memory_order_seq_cst`. [16-case measurement including virtual time and atomics](prereg/g2-coverage.md#full-16-case-measurement-including-virtual-time-and-atomics)

AST, MIR, and native reference mode run CPU jobs one at a time. The scheduler selects the next pending CPU job by effective priority and submission order alongside ready cooperative tasks, and each scope returns results in submission order.

In the native worker pool, multiple workers execute independent computations concurrently, while each job's result or panic is folded into the program at the point where that job's turn arrives in the reference schedule. For runs where every submitted class has an eligible worker and stays within pool resource limits, changing per-worker preference order preserves parent output, destructor execution, panic location, and virtual clock along the same schedule path as reference execution. Schedule-path replay defaults to 0 workers and accepts a positive count to test the pool. Per-MIR-instruction tracing runs in sequential reference mode. [Worker pool design and measurements](prereg/thread-pool-jobs.md)

| Aspect | Interpreter (`salus run`/`debug`) | Compiled (`salus build --release`) |
|---|---|---|
| Execution engine | MIR interpreter + mixed native-library execution | LLVM machine code (x86-64, AArch64, wasm32) |
| Execution modes | Default (static guarantees + runtime checks) and precise (UB detection, dynamic PHI tracking, time travel); precise mode is on the long-term roadmap [CL-16] | Single mode |
| Static checks | Identical | Identical |
| Runtime checks (bounds, overflow, contracts) | Identical | Identical |
| Debugging | Breakpoints, stepping, watches, time travel (precise mode), hot reload | **Not provided**: no debug info or hooks emitted; does not prevent external tools from inspecting, only raises the cost (4.5.2) |
| Tracing | Calls, borrows/moves/drops, network, PHI flow, GPU | **Not provided**: only code-explicit audit, security events, and diagnostic metrics are emitted (4.5.3) |
| UB in `unsafe` code | In precise mode, detects UB on executed paths in Salus `unsafe` code only; cannot inspect C/C++ code beyond FFI | Not detected |
| PHI protection | Static rules + dynamic taint tracking (precise mode, within Salus code only) | Static rules |
| Performance | Default mode: target within 10–50x of native at the bytecode stage (unverified target). Precise mode: expected to be much slower like Miri-class checkers, so targets will be set after measurement. Hot paths run in native libraries | Native |
| Artifacts | None (source and cache) | Signed binary (OS-supplied components such as GPU driver loaders are still loaded dynamically), SBOM, build provenance attestation |
| Intended use | Development, unit/integration tests, analysis of reproducible field issues | Verification testing (regulatory evidence is generated from this binary), deployment, production operation |

## 4.4 Interpreter

### 4.4.1 Execution Engine and Memory Model

- Values are stored with type metadata intact. In precise mode, every allocation is tracked as `(allocation ID, offset, provenance tag)`.
- This catches out-of-bounds accesses, use-after-free, and aliasing violations inside `unsafe` blocks **on actually executed paths**. UB on unexecuted paths is not detected.
- Aliasing rules draw on Rust Miri's Stacked Borrows and Tree Borrows models, which remain active research areas.
- The engine evolves in two stages:
  1. Direct MIR execution.
  2. Register-based bytecode with inline caching.
- This follows the same path Ruby took from its 1.8 tree-walking interpreter to 1.9's YARV bytecode VM.

### 4.4.2 Mixed Mode

> **Prototype Capability Boundary (Pre-Alpha)**: Dynamic `extern "C"` dispatch from the AST/MIR interpreters (described below as a v1 mixed-mode target) is **not** enabled in the current prototype. Invoking an `extern "C"` function under `salus run` (MIR or `--engine ast`) evaluates arguments and then fails closed cleanly with `[E_RUNTIME] extern "C" call ... requires native compilation (salus build)`; use `salus build` for the 8 FFI-backed `stdlib/salus/` modules (`audit`, `db`, `dicom`, `framing`, `http`, `log`, `pool`, `tls`), while the 16 3-engine modules (9 pure + 7 built-in/`LiveIo` modules including `crypto`, `json`, and `tui`) remain 100% 3-engine compatible across all 24 `stdlib/salus/` modules.

- Heavy parts of the standard library—codecs, cryptography, `med.render`, and linear algebra—ship as precompiled native modules called by the interpreter over FFI.
- As a result, volume rendering and JPEG 2000 decoding run at native speed even inside the interpreter; only **the user code currently being edited** runs slow.
- **Trade-off**: interpreter capabilities—UB detection, dynamic PHI tracking, time travel, and stepping—do not reach inside native modules or `import cpp` code.
- Guards at the native module boundary check **only what is observable at the boundary**: pointer validity, length, and ownership-transfer markers. They cannot detect whether native code secretly retains a pointer.
- Native calls are treated as **external effects**:
  - Recording captures return values and output buffers.
  - Replay substitutes recorded values without invoking the native function. [CL-48]
  - Reverse stepping cannot cross a native call with side effects.
  - Floating-point environment state (rounding mode, FTZ/DAZ) is saved and restored across calls, and any modification during the call is reported. [CL-69]
- **Native modules on deterministic paths**: native modules computing diagnostic measurements such as `measure::*` use the exact same machine code (same hash) in both engines—no LTO recompilation in release builds and no per-CPU dispatch (AVX2, AVX-512, NEON), because changing dispatch alters summation order and flips the last bits of results. [CL-68]

### 4.4.3 Debugger

The prototype's `salus debug FILE` and VS Code extension 0.4.0 stop on actual statements and contracts in checked MIR, supporting line breakpoints, stepping, call stacks, and local variables. Only debug commands attach source locations and bindings to MIR. Program I/O in VS Code routes through the integrated terminal while debug commands and observations use a dedicated pipe to the child process. In variable views and watches, strings and protected identifiers are masked by the executor before serialization. [Usage example](usage.md#inspecting-mir-execution-at-breakpoints) · [Debugger regression tests](../editors/vscode/test/debug.test.cjs) · [Debug Adapter Protocol](https://microsoft.github.io/debug-adapter-protocol/overview)

Extension 0.6.0 and the CLI support scalar conditional expressions together with hit counts. The executor type-checks conditions against the lexical scope and units at the stop site, copies numeric and boolean locals from that frame, and evaluates the condition in a separate MIR function; runtime errors skip that hit and notify the debugger. [Condition and hit-count usage](../editors/vscode/README.md#stopping-on-specific-values-or-hit-counts)

Extension 0.7.0's **Runtime Panic** and CLI `panic on` stop at a failing MIR operation or a deadlocked wait site while the task's call frame and owned values are still alive. The editor displays the cause with a fixed error kind, and upon `continue` the executor proceeds with cleanup and diagnostic output. A second panic during cleanup appears as a separate stop. [Panic reproduction example](usage.md#inspecting-calls-and-variables-right-before-a-panic)

Running `reload` in `salus debug` or **Apply Edited Function Body** in VS Code runs the new MIR body starting from the next call, while existing calls and owned values keep their original code and layout. The debugger inspects queued futures first and rejects body replacement for an async function that has not yet finished. `debug --record` logs replacement points in the encrypted recording, and the replayer rejects replaced recordings before execution. [Two-call verification](usage.md#hot-reloading-function-bodies-while-debugging)

Extension 0.15.0 and CLI data breakpoints watch `AtomicI32` cells, displaying old and new values while the frame of the task that performed the sequentially consistent write is live. Watches remain active when multiple tasks share the cell or after function bodies are reloaded. [Shared cell walkthrough](usage.md#finding-which-task-modified-a-shared-cell)

- **Built-in DAP (Debug Adapter Protocol) server** for immediate use in VS Code and other editors, alongside the `salus debug` CLI debugger.
- **Breakpoints**:
  - Standard: line, condition (`hr > 180`), hit count.
  - Data breakpoints: stop the moment a value changes.
  - Event breakpoints: stop on domain events such as "ORU^R01 received," "PHI reveal," "just before panic," or "just before sending AE ACK."
- **Time travel** (precise mode): periodic checkpoints and an event log allow **stepping backward** to trace when a value became corrupted. Side effects of native calls cannot be undone (4.4.2).
  - Consequently, time travel is observation-only: resuming execution from a rewound point substitutes recorded values for external effects (network sends, file writes, native calls) instead of re-executing them, and stops when reaching the end of the recording. [CL-48]
  - Without this rule, rewinding a TLS session and actually re-sending could cause AEAD nonce reuse.
- **Hot reload**: replaces modified function bodies live. If type layouts or signatures change, replacement is rejected and a restart is recommended. [CL-45]
  - Because editing an async function body changes its state-machine layout, hot reload is disallowed while any future of that function is live.
  - Recording marks hot-reload points and source revisions. Prototype v2 checks recorded source revisions and order to replay on MIR, rejecting before any effect if the recorded source bundle cannot be reproduced or uses an unsupported combination. [Multi-revision replay and scope](usage.md#storing-per-revision-sources-and-replaying-multi-revision-recordings)
- **Ownership visualization**: displays where variables are moved, borrowed, and dropped alongside source code, doubling as a learning aid for borrowing rules.
- **PHI in the debugger**: `Phi` values stay masked in variable views; expanding one logs an audit record identical to `reveal`. In v1, non-`Phi` strings and byte buffers outside the schema allowlist are also masked by default and require entering a reason to expand, which is audited ([08](08-roadmap.md) 8.6). [CL-46]
- **Access protection**: the DAP server binds only to `localhost` and requires a session token. Launching against production endpoints such as live hospital servers requires explicit confirmation at startup. [CL-65]

### 4.4.4 Tracer

```text
$ salus run gateway.sal --trace=calls,net,phi --trace-out=trace.json
```

| Category | Contents |
|---|---|
| `calls` | Function entry/return, arguments and return values (PHI masked) |
| `own` | Moves, borrows, drops |
| `net` | Connections, TLS handshakes, bytes sent/received; **protocol decoding**: HL7 segment trees, DICOM A-ASSOCIATE/P-DATA/DIMSE commands |
| `phi` | PHI creation, `reveal`, and attempts to reach forbidden sinks |
| `task` | Task spawn, await, wake, channel occupancy |
| `gpu` | Frame times, per-pass times, texture upload volume |

Supported output formats include human-readable text, JSON Lines, Chrome Trace/Perfetto, and OpenTelemetry (OTLP).

Because traces can contain PHI, the following rules apply:

- **Allowlist masking**: only fields explicitly marked non-PHI by the schema appear in plaintext. Unclassified values—Z-segments, free text, messages that failed parsing—are masked. Values after `reveal` are masked via dynamic tracking in precise mode (long-term roadmap); in v1 default mode, all strings and byte values outside the allowlist are masked regardless of type ([08](08-roadmap.md) 8.6). [CL-46]
- **Raw byte dumps are off by default**: enabling them requires explicit approval. [CL-66]
- **Trace files are encrypted by default**: following the same rules as `.salrec` (4.4.5). [CL-47]

```text
12:01:07.114 net  ← MLLP 10.0.3.21:50412  412 B
                    MSH|^~\&|HIS|WARD3|SALUS|GW|20261116120107||ADT^A01^ADT_A01|MSG00123|P|2.5.1
                    PID|1||<phi:id>||<phi:name>||<phi:birth>|M
12:01:07.118 phi  reveal PersonName purpose=Treatment  at interface/adt.sal:42
12:01:07.121 net  → MLLP ACK  MSA|AA|MSG00123
```

### 4.4.5 Record and Replay

- `salus run --record session.salrec` records nondeterministic inputs:
  - Network inputs: for TLS, recorded as plaintext above the record layer
  - Clocks, randomness, and task scheduling order
  - Results of native calls
  - File reads (including `mmap`)
  - Runtime environment such as environment variables, arguments, and CPU count
  - External input event stream: reserved slot in the format (P1b); UI inputs (pointer, keyboard, IME composition, focus) populate this slot once the GUI foundation is built ([08](08-roadmap.md) 8.14)
- There are two kinds of replay:
  - **Deterministic reproduction**: `salus replay session.salrec --debug` replays the exact same execution for debugging (applies only to `.salrec`).
  - **Input re-injection**: feeds stored HL7 messages, DICOM file sets, or plaintext-segment pcaps back in as input. Inputs match, but clocks and schedules differ, so identical execution is not guaranteed. TLS pcaps are ciphertext and cannot be used.
- **PHI**: recording files are encrypted and PHI-pseudonymized by default. Pseudonyms preserve format (length, character class, check digit), though value-dependent defects—such as specific character-encoding bugs or length-boundary bugs—may not reproduce under pseudonymization. Displaying recording files follows the same default-masking rules as traces ([08](08-roadmap.md) 8.6). [CL-47]
- **Exporting hospital data**: reproduction should happen inside the hospital's own reproduction environment by default. Taking raw or pseudonymized recordings out to the vendor requires a legal basis for personal-data processing and institutional export procedures, because pseudonymized data is still personal data.
- **Concurrency**: the deterministic scheduler and schedule-exploration mode (`--explore-schedules`) find **a subset** of concurrency bugs. Two limits remain: bounded search depth, and inability to model reorderings that appear only under weak memory models (such as AArch64). For that reason, safe atomic operations are restricted to `SeqCst` (4.6).

The prototype's `run --explore-schedules` performs depth-first exploration of ready-task orderings over the virtual clock and `SeqCst` operations. `--schedule-path` replays a chosen task schedule on the same source and input. Ordinary AST/MIR runs with `--record` write encrypted recordings of actual contention choices, virtual-clock advances, and return values or panic sites; consumed stdin records length and hash by default, with `--embed-input` embedding synthetic inputs. `replay --debug` reopens the same source at breakpoints. Programs importing local modules replay without the debugger using v2 recordings that store per-file hashes. External devices and schema-based pseudonymization are follow-on stages. [Record and replay walkthrough](usage.md#recording-execution-and-reopening-at-breakpoints)

### 4.4.6 REPL

`salus repl [module.sal]` loads a module in the persistent MIR VM (`--engine mir`) by default (or the frozen AST comparison interpreter with `--engine ast`) for function-level experimentation, retaining declared bindings, input position, and virtual clock across the session. The same command works in the VS Code integrated terminal. [REPL usage example](usage.md#testing-functions-in-the-interactive-interpreter-repl)

| Command | Behavior |
|---|---|
| `:load examples/prototype.sal` | Checks the source module and opens it in a fresh scope |
| `:type expr` | Displays the type of an expression |
| `:own x` | Displays the current ownership state of `x` |
| `:trace on` | Displays task-scheduling and virtual-clock events |

Opening DICOM files via `:load study.dcm` is a design item for the DICOM input stage.

## 4.5 Native Compiler

### 4.5.1 Backend

- **MIR optimizations**:
  - Inlining
  - Bounds-check elimination when in-bounds access is provable
  - Erasure of unit, `Phi`, and range-type wrappers (zero cost)
  - Move optimization
- Optimized MIR lowers to LLVM IR and then to machine code.
- **Targets**: x86-64 and AArch64 (Linux, Windows, macOS), plus `wasm32` + WebGPU (web viewer), and long-term Cortex-R/M (embedded devices). v1 starts with Linux x86-64 only; additional targets are added only after passing differential tests on each target. `wasm32` and Cortex-R/M are long-term roadmap items ([08](08-roadmap.md) 8.12, 8.13).
- **Floating-point determinism** (see 4.6):
  - `fast-math` and FMA contraction are forbidden (prototype native builds pass `-ffp-contract=off`, and `extern "C"` calls save/restore rounding and FTZ/DAZ state via `fegetenv`/`fesetenv` with `[W_FP_ENV]` warnings). [CL-69]
  - Instead of platform `libm`, both engines share a single deterministic math implementation. Adopting a correctly rounded open implementation (such as CORE-MATH) as SOUP is safer than writing one from scratch.
  - Because NaN bit patterns vary across platforms, comparisons and serialization canonicalize NaN to a single representation. [CL-69]

### 4.5.2 Blocking Observation in Release Binaries: Five Layers and Their Status

> **Limits first**: machine-code binaries can always be observed using administrator privileges, disassemblers, dynamic instrumentation (Frida, eBPF uprobe, DTrace), hypervisors, or embedded JTAG. The goal of this section is therefore not "unobservability," but **ensuring the language and toolchain embed no observation facilities while raising the cost of external observation**. Strong protection is achieved together with Secure Boot, disk encryption, and OS hardening (defense-in-depth under IEC 81001-5-1).

| Layer | Measure | Status |
|---|---|---|
| 1. Do not emit | Debug info (DWARF/PDB), trace hooks, and instrumentation code are **never generated**. They are absent code rather than disabled flags, so they cannot be toggled back on | Language guarantee [CL-01] |
| 2. Language level | No `eval`, runtime reflection, or dynamic code loading. Product modules cannot use `dev::` or enumerate private fields | Language guarantee [CL-20] |
| 3. Exploit mitigation | Symbol stripping, LTO, CFI (control-flow integrity), stack protection, PIE/ASLR, RELRO/NX, Intel CET / ARM PAC·BTI. Not anti-debugging, but hardening that makes analysis and exploitation harder | Security default |
| 4. Runtime environment | Standard platform controls: `PR_SET_DUMPABLE=0` on Linux, Hardened Runtime (without `get-task-allow`) and notarization on macOS. Detecting a debugger **does not refuse execution**—it only logs a security event, because refusing to run triggers false positives from security products and creates an availability hazard that can halt care | Product choice (threat-model based) |
| 5. Integrity | Code signing enforced by the OS (WDAC, Gatekeeper, IMA/dm-verity). In-binary self-checks can be patched out and serve only as secondary controls. Whether verification failure halts or alerts and continues is **decided by risk analysis**, since halting a therapy device can itself cause harm | Product choice (risk-analysis based) |

- Core dumps are disabled by default because memory dumps contain PHI; sealed diagnostics (4.5.3) may be opted in instead.
- Layers 1 and 2 directly satisfy the requirement "no debugging or tracking after compilation"; layers 3–5 apply when that requirement is broadened into security controls ([09](09-conservative-review.md) A1).
- Detecting a debugger does not halt therapy functions; if needed, only PHI-handling features are locked.
- To prevent hospital endpoint security products from quarantining binaries, code-signing certificates and hashes are provided to security vendors and hospitals for allowlisting.
- Swap locking and dump exclusion supported by the deployment environment can be applied separately to PHI and `Secret` buffers; `mlock` is optional, and dump exclusion and whether locking succeeded are checked separately (03 3.7).
- Unwind tables (`.eh_frame`, etc.) required for panic unwinding retain function boundary information. Building with `panic = abort` reduces this metadata, but forfeits the unwind-based failure model in 3.10.

Guaranteeable scope varies by target:

| Target | Layers 1–2 | Layer 3 | Layers 4–5 | Remaining Observation Paths |
|---|---|---|---|---|
| Desktop / server (Linux, Windows, macOS) | Applied | Applied | Optional | Administrator privileges, swap/hibernation files, VM snapshots, kernel dumps, GPU driver dumps. If the product has a GUI, screen capture/recording, remote support, accessibility APIs, clipboard, print spools, and debug tools embedded by GUI/web-engine SOUP also remain. Operator CLIs leave terminal scrollback and remote-access logs ([08](08-roadmap.md) 8.14) |
| Web (`wasm32`) | Applied | Partial (symbol stripping) | Not applicable | Browser developer tools (wasm breakpoints, linear memory inspection). **Not guaranteed.** Compensate via browser session security (short SMART token lifetimes, cache control) |
| Embedded (Cortex-R/M, long-term goal) | Applied | Partial | Device-dependent | JTAG/SWD; locking debug ports is a hardware responsibility |

### 4.5.3 Solving Field Issues Anyway

IEC 62304 Clause 9 mandates a problem resolution process, and postmarket cybersecurity monitoring is also required (FD&C Act §524B, Event Detection and Logging in FDA's premarket cybersecurity guidance). Instead of live tracing, release binaries rely on the mechanisms below—every one of which emits **only items explicitly written in code**:

1. **Audit logs (`audit`)**
   - Records business events: who did what, when, and to which patient record.
   - Records sent to the hospital audit repository (IHE ATNA) carry real patient identifiers for audit purposes and travel only over secure channels; copies exported to the vendor are pseudonymized ([05](05-network-hl7.md) 5.6).
   - Hash chains detect tampering. Because a hash chain alone cannot detect tail truncation, signed checkpoints are periodically sent externally. [CL-54]
2. **Security events**
   - Records authentication failures, certificate errors, integrity check results, debugger detection, and configuration changes; exportable to the hospital SIEM.
3. **Diagnostic metrics and operational logs (`diag::*`, `log::*`)**
   - Emits two kinds of data: numeric metrics (uptime, per-error-code counts, queue depth, latency distributions) and code-explicit operational messages (e.g., viewer volume-composition warnings).
   - Sent only to sinks that reject PHI at the type level. Active in release builds, with retention set by deployment configuration. [CL-67]
4. **Crash signatures**
   - On panic or fail-safe stop, emits `build ID + error code + call stack as module-relative offsets`—addresses only, never memory contents.
   - Crashes are grouped by hashing this call stack; because hashing is one-way, resolving locations requires the offset list.
   - **Planned / not yet implemented in the prototype toolchain (`#530`)**: Neither the native runtime nor `salus` CLI currently emits `SALUS-CRASH` signatures or symbolication maps (`release-symbols` is deferred post-freeze). Target design: the vendor symbolicates locations in-house using the separately stored symbol map (`release-symbols`, never shipped inside the binary).
5. **Sealed diagnostics** (opt-in, off by default)
   - Enabled only with hospital consent. On crash, writes a minimal dump **encrypted with the vendor's public key**, excluding memory regions containing PHI.
   - Third parties cannot open it; only the vendor can analyze it in-house.
6. **Sealed input capture** (opt-in, off by default)
   - Captures inputs needed for reproduction by encrypting post-TLS-termination plaintext inputs with the vendor's public key in a bounded rolling buffer.
   - Not live observation, but a sealed record. Because it still contains PHI, enabling it requires risk analysis and institutional approval alongside retention, key management, and access-logging rules.
   - Because it is un-pseudonymized, it can reproduce value-dependent defects (encoding, length boundaries).

**Other output paths** (v1, [08](08-roadmap.md) 8.14): the four items below are also outputs produced by release binaries. Together with the six above, they form the allowlist of operational and diagnostic outputs. Business data paths—MLLP/DICOM receive sockets, FHIR server connections, archives, quarantine storage, and workflow DBs (order ledger, job journal, study reflection records, outbox, audit outbox, [05](05-network-hl7.md) 5.8)—are declared in deployment configuration. Because workflow DBs and quarantine storage hold real identifiers and PHI images, deployment configuration enforces storage encryption and access control. MVP Criterion 4 in 08 8.9 verifies that no outputs outside these two sets (debug logs, dumps, trace files, etc.) exist. [CL-67]

7. **Technical alerts (`med.alert`)**: operator notifications. Alert sinks and grouping keys reject `Phi` at the type level [CL-26]. Alerts persist and escalate until acknowledged; the single list of alert-triggering events lives in [05](05-network-hl7.md) 5.7.
8. **Operator boundary API (`med.ops`)**: delivers PHI only to authenticated user sessions, auditing each delivery.
9. **Review export (`med.ops`)**: writes to a declared PHI sink (`phi = "review-export"`) restricted to designated review workstations; export, viewing, and deletion are audited.
10. **Pending audit log (`med.audit`)**: a separate durable local log storing audits for ingestion, quarantine, external-effect results, and emergency action decisions/detail lookups while the primary audit buffer is unavailable ([05](05-network-hl7.md) 5.8). Because it holds real identifiers, it is encrypted and access-controlled, and merged back once auditing recovers.

**Limits of reproduction**: root-cause analysis requires replaying the same inputs in the interpreter (4.4.5), yet release binaries do not record inputs by default. Unless sealed input capture was enabled, inputs must be obtained from hospital-retained data (interface engine message archives, PACS images) under institutional procedures. Native-only defects—compiler bugs, FFI memory corruption, hardware faults, timing bugs—do not reproduce in the interpreter; for those, crash signatures and sealed diagnostics are the only clues.

## 4.6 Guaranteeing Semantic Equivalence

**Scope of the guarantee**: "both engines produce the same result" holds for deterministic, UB-free programs along actually executed paths [CL-02]. The measures below widen that scope and make remaining gaps explicit.

| Risk | Countermeasure |
|---|---|
| Different checks per mode | No debug-only checks; bounds, overflow, and contract checks are identical in both engines [CL-70] |
| Floating-point divergence | No `fast-math` or FMA contraction, shared deterministic math functions, and no x87 yield bit-identical results. NaN bit patterns are canonicalized for comparison. FFI boundaries save and restore the FP environment. Deterministic-path native modules use identical machine code without per-CPU dispatch (4.4.2). Diagnostic measurements (distance, HU, SUV) are computed exclusively on this deterministic path |
| Side effects before panic | Observable side effects prior to a panic (audit records, output, external calls) must occur in the same order and count in both engines; optimizations may not move them across a panic point (precise panics). Normal control flow stops at the panic, and unwinding runs destructors and permitted cleanup effects [CL-73] |
| Target differences | The interpreter emulates the target's `usize` width, stack limit, and memory limit so `wasm32`-only multiplication overflows or native-only stack overflows surface during development |
| Evaluation order | Fixed left-to-right; struct fields initialize in written order |
| Dependence on unspecified ordering | A lint warns when results depend on hash-map iteration order; ordered collections are recommended |
| Concurrency nondeterminism | The interpreter's deterministic scheduler and schedule exploration catch a subset of race conditions early. Because weak memory effects cannot be explored, safe code permits only `SeqCst` atomics [CL-61] |
| Time | Because the interpreter is slower, timeouts and wall-clock-dependent behavior trigger differently. Differential tests compare only under a virtual clock and deterministic I/O harness; real-time-dependent behavior is excluded from comparison. Field tests against real equipment use native builds, since interpreter latency triggers sender ACK timeouts and retransmissions |
| Resource limits | Because the interpreter uses more memory, out-of-memory can occur at different points; tests hitting resource limits are excluded from comparison |
| UB in `unsafe` code | UB can cause the two engines to diverge. In v1, `unsafe` paths are tested and fuzzed with ASan-instrumented native builds to block memory errors in CI. Salus-specific UB is detected on executed paths in precise mode (long-term roadmap). Code beyond FFI is out of scope |
| Compiler bugs | **Differential testing**: `salus test --engines=both` runs each test on both engines and compares output, return values, and panic locations as a mandatory CI gate |
| Common-mode defects | Both engines share the frontend (sema, MIR lowering), so frontend bugs enter both engines identically and pass differential tests as "matching." These are caught by human-specified expected outputs and independent oracles for medical calculations (Track M reference implementations, hand-computed tables). Whether to keep the P0 tree-walking interpreter as a reference engine is decided at Gate G1 ([08](08-roadmap.md) 8.6) |
| GUI | Pixel output and UI input timing are outside comparison scope. v1 has no Salus GUI; once GUI work begins, a deterministic UI model (display list) becomes the comparison target ([08](08-roadmap.md) 8.14) |
| `constexpr` | Compile-time evaluation uses the same interpreter engine; when cross-compiling, it must evaluate under the target platform's data layout (`usize` width, alignment) so compile-time and runtime results agree |

## 4.7 Build Profiles

| Profile | Engine | Purpose |
|---|---|---|
| `dev` | Interpreter | Everyday development, REPL, debugging; `--precise` selects precise mode |
| `test` | Interpreter + instrumented native | Differential testing, coverage measurement (instrumented builds are never deployed) |
| `release` | Native | Deployable binary; embeds no debugging or tracing facilities (4.5.2) |
| `release-symbols` *(planned, not yet implemented in prototype)* | Artifacts only | Symbol map retained internally by the vendor, separated from the binary under access control |

---
> **Language**: **English** | [한국어](04-dual-execution.ko.md)
