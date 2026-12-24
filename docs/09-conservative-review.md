# 09. Conservative Review

> **Language**: **English** | [한국어](09-conservative-review.ko.md)

> This document contains records of plans and reviews prior to 2026-11-24. Current development, verification, and gate evaluation practices for this solo project follow [8.3.3](08-roadmap.md#833-gates) and [8.11](08-roadmap.md#811-roles-development-records-and-primary-source-verification).
> 2026-11-17 · Scope: entire v0.1 draft (README, docs/01~08, spec/grammar.ebnf, examples/)

The execution evidence and follow-up work for the 2026-11-20 prototype are in the roadmap handoff section. Versions, hashes, and model results in each section below refer to the revision as of that review. The subsequent technical test baseline approved by the senior reviewer is `3ed62fa`, and the gateway product/domain review serves as the basis for later stages. [Current implementation](08-roadmap.md#where-to-resume-in-the-next-session) · [Original technical verification approval](../review/prototype-pilot/technical-review-3ed62fa.json)

## 9.0 Conclusion

**Method**: Reviewed along three independent tracks.

1. The author re-read the entire draft directly.
2. Two independent reviews were run separately: one language/implementation red-team review (40 findings) and one medical standards/regulatory fact-check (35 findings). Neither reviewer was given the author's conclusions—only the raw draft.
3. Uncertain external facts were verified on the web (9.11).

After deduplicating overlapping points, there are **125** unique findings. By severity: 5 Critical, 50 High, 54 Medium, and 16 Low. Where reviewers disagreed on severity, the higher severity was adopted.

**One-line conclusion**: Keep the core architecture, strip out guarantees that do not hold, fix defaults that could lead to patient harm, and narrow the scope to a size that can be proven once end-to-end.

**What we keep**

- The architecture splitting from a shared MIR into two engines, plus differential testing
- Unit, PHI, coordinate-system, and range types; separation of measurement and display; volume-composition validation
- Traceability attributes, SOUP/SBOM, and evidence packages

**What we changed (ten core decisions)**

1. **Lowered "unobservable after deployment" to "does not ship observation facilities."** Anti-attach and self-verification were moved to opt-in features enabled after risk analysis (A1·A2·B10·B11·B20).
2. **Defined field-response channels.** Three channels are provided: audit, security events, and diagnostic metrics/operational logs, plus offset-based crash signatures and optional sealed diagnostics and sealed input capture (B7~B9).
3. **Restricted async borrowing to a sound subset.** Tasks that capture borrows run only on the same thread, and async frames do not move (C1·C2).
4. **Unified the semantics of `?`/`?.`, `as`, and unit conversion.** Conversion computes `x × c` once, and integer conversion permits only the multiplication direction. Discarding a result is a compile error (C3~C5·C23~C25).
5. **Fixed defects where NaN and abnormal values bypassed risk controls.** The example `clamp_rate` commanded maximum infusion rate on NaN input. Abnormal-value tests are now mandatory for risk controls, and external inputs are validated with range types (D1·D12·D14).
6. **Made Class C rules satisfiable.** Approved HALs and certified unsafe wrappers are allowed, and `core` is placed in the trusted computing base. We also clarified that dependency rules do not substitute for runtime segregation (D2·D5·D15).
7. **Quarantine rather than reject images.** Patient identifiers are compared including assigning authority. The order ledger is persisted and handles ORC-1. FHIR registration is decoupled via an outbox (E1~E4).
8. **Corrected medical data model errors.** Addressed Rescale Type (multi-energy CT), Pixel Spacing value order, `modifierExtension`, character sets (KS X 1001 limitations), de-identification options, and pseudonymization vs. anonymization (E5·E6·E11~E13).
9. **Aligned regulatory descriptions with specific editions and clauses.** Separated Salus coding rules from standard requirements. Reflected IEC 62304 Edition 2, FDA 2026-02 guidance, QMSR, the four requirements of 524B, and domestic law (Medical Service Act, Personal Information Protection Act) (F1~F7).
10. **Trimmed the roadmap.** Build language-independent assets first, add measurable investment gates and stop criteria, and focus on a single MVP. Deferred Class C, precision mode, and C++ header interoperability; replaced the four GPU backends and safe codecs with SOUP (A3·A4·G1~G6).

**Remaining work** is collected in 9.10. These revisions are document-level decisions. Since there is no implementation yet, judgments such as "compiles" or "parses" are made by applying the documented rules literally.

## Review Principles

1. **Assume the worst case.** Judge toward scenarios where patient harm, data loss, or security incidents occur.
2. **Do not claim what has not been verified.** Cite sources for external facts, and mark unverified items as "unverified."
3. **Remove mechanisms that introduce new hazards from defaults.** If needed, keep them opt-in behind risk analysis.
4. **Separate what the language decides from what risk analysis and organizational policy decide.**

| Severity | Criterion |
|---|---|
| Critical | A core claim does not hold, or following it as written can lead to patient harm or data loss |
| High | Contradictions between documents, misunderstandings of standards, or an unrealistically implementable scope |
| Medium | Specification omissions, example errors, or overstated claims |
| Low | Precision of notation and citations |

Locations are written by section (§) rather than line numbers, because line numbers shift with this revision.

## 9.1 Requirements Interpretation and Scope

| ID | Severity | Location | Issue | Decision |
|---|---|---|---|---|
| A1 | High | README §1, 04 §4.5.2 | The requirement "after compilation … debugging and tracking are impossible" was read solely as a security requirement ("prevent third-party observation"), causing anti-attach and self-verification to be enabled by default. The sentence can also be read as stating that compiled machine code lacks interpreter-style observation | Assign distinct statuses per layer. Layers 1–2 (no observation code generated, language-level blocking) are **language guarantees**. Layer 3 (hardening) is a **security default**. Layers 4–5 (anti-attach, self-verification) are **product-specific opt-ins**, enabled based on threat modeling and risk analysis (B9~B11) |
| A2 | Critical | 01 §1.2, README, 04 §4.3 | "No one can inspect it after deployment" and "debugging/tracing impossible" are technically false. Observation remains possible via admin privileges, disassemblers, dynamic instrumentation (Frida, eBPF uprobe, DTrace), hypervisors, and JTAG on embedded devices | Revise the guarantee statement to "the language and toolchain do not ship observation facilities and raise the cost of external observation." Place honest limitations before the table rather than after it |
| A3 | High | 08 (all) | Too much scope packed into one project: a new language, borrow checker, MIR interpreter/debugger/time-travel, LLVM backend, HL7/FHIR/CDA/DICOM/DICOMweb, codecs, four GPU backends, and regulatory tooling—and the entire compiler must be finished before the first medical MVP (P3). For reference, Rust took ~9 years from its personal start in 2006 to 1.0 (2015) | Build language-independent assets first: conformance test corpus, fuzzing seeds, UCUM/DICOM dictionary generators, and diagnostic catalogs. Replace investment gates (8.8) with measurable criteria and stop criteria, and reduce scope (Section E) |
| A4 | High | 01 §1.6, examples/infusion_rate.sal | Included IEC 62304 Class C device control as a target scenario, despite a new compiler and runtime having neither operational history nor tool qualification. By comparison, in Rust, Ferrocene announced IEC 62304 Class C qualification in January 2025 (vendor announcement) | Exclude Class C from v1 product deployment targets. Mark the infusion-rate example as "design demonstration only." Defer Class C deployment until a toolchain qualification kit is in place |
| A5 | Medium | 01 §1.4, 02 | Claiming "the only new thing to learn is borrowing rules" understates the learning curve. Surface syntax (`let`/`var`, `fn`, `match`, data-carrying `enum`, `T?`, `?`) is closer to Rust and Carbon than to C++ | State explicitly in the docs: what is inherited from C++ is semantics (RAII, value semantics, monomorphization, modules, contracts) and interoperability. Declaration syntax uses "name: type" like Carbon and Cpp2. List all new concepts to learn without hiding them |

## 9.2 Dual Execution

| ID | Severity | Location | Issue | Decision |
|---|---|---|---|---|
| B1 | High | 04 §4.4.2 | In mixed execution, some interpreter features do not operate. Native modules (codecs, crypto, `med.render`) and `import cpp` code are outside the scope of UB detection, dynamic PHI tracking, time-travel, and record/replay. Claiming "boundary guards verify ownership and lifetimes" is overstated—the boundary cannot tell whether native code retains a pointer | Define native calls as "external effects." During recording, capture return values and output buffers; during replay, substitute recorded values. Reverse stepping does not cross side-effecting native calls. State explicitly that detection and tracking apply only to Salus code. Safe wrappers check size/lifetime conditions at runtime and require a policy object when passing PHI to native code |
| B2 | High | 04 §4.3 | The performance target "within 10–50× at the bytecode stage" is incompatible with having provenance-based UB detection (Miri-style), dynamic taint tracking, and checkpoints all enabled. Speed and FFI are precisely why Miri is not used as a daily dev execution environment | Split execution into two modes. Default mode runs only static guarantees and runtime checks. Precision mode runs UB detection, taint tracking, and time-travel. Apply the performance target only to default mode; set precision mode targets after measurement, and defer precision mode itself to P6 |
| B3 | High | 04 §4.6, 05 §5.1 | When the interpreter is slower, mandatory timeouts trigger differently than in native execution, causing the two engines to diverge. The mitigation table in 4.6 lacks a time entry | Run differential tests only under a virtual clock and deterministic I/O harness. Exclude behaviors dependent on wall-clock time from comparison and state the exclusion explicitly |
| B4 | High | 01 §1.4, 04 §4.6 | "A program that passes in the interpreter produces the same result after compilation" holds only under conditions: no UB, deterministic execution, and paths actually executed. Even under these conditions, divergence points remain: ① NaN bit patterns are nondeterministic across platforms and wasm; ② FFI can alter floating-point state (FTZ/DAZ); ③ AArch64's weak memory model changes atomic operation ordering | Add conditions to the guarantee statement and mitigate each divergence point: ① canonicalize NaN or exclude it from comparison; ② save, restore, and verify floating-point state across FFI boundaries; ③ allow only SeqCst for atomic operations in safe code |
| B5 | Medium | 04 §4.6 | "constexpr results match runtime results" is conditional under cross-compilation: it holds only if the interpreter evaluates using the target platform's data layout (`usize` width, alignment) | Specify that constexpr is evaluated using the target layout |
| B6 | High | 04 §4.4.5, 05 §5.5 | Record/replay was overstated: ① TLS is default, so pcaps are mostly ciphertext and cannot be replayed directly; ② HL7 archives and DICOM files provide the same input, not the same execution with identical clocks and scheduling; ③ pseudonymized logs may fail to reproduce defects caused by the values themselves (encoding, length, specific syllables); ④ exporting hospital data to an office requires a legal basis for personal data processing | Restrict deterministic reproduction to `.salrec`. Call other inputs "input re-injection." Default to reproducing inside the hospital; if export is required, apply format-preserving pseudonymization and follow formal export procedures |
| B7 | High | 04 §4.5.3 | Crash signatures contain only "build ID + error code + stack hash." Because a hash is one-way, even with a symbol map the crash location cannot be recovered from the hash | Record a list of module-relative offsets (addresses only, no values). Use the hash solely to group identical crashes |
| B8 | Critical | 04 §4.5.3 | Gaps in field response make IEC 62304 Clause 9 problem resolution impossible as written: ① release binaries do not record inputs, so replay requires hospital-side data; ② native-only defects (compiler bugs, FFI memory corruption, hardware, timing) cannot be reproduced in the interpreter—the most severe defects are the hardest to reproduce | Add vendor-only "sealed diagnostics" as an opt-in feature (off by default, enabled with hospital consent). When enabled, emit a minimal dump encrypted with the vendor's public key, excluding PHI regions, preserving the principle that third parties cannot observe it. If inputs are needed for reproduction, enable sealed input capture (opt-in, requires institutional approval) |
| B9 | High | 04 §4.1·§4.5.3, 05 §5.6 | Audit logs were called the "only operational record." However, the FDA premarket cybersecurity guidance (2026-02 revision) includes Event Detection and Logging among security control categories, and FD&C Act 524B also requires postmarket vulnerability monitoring | Define three operational record channels: ① Audit (business records, ATNA), ② Security events, ③ PHI-free diagnostic metrics. All three record only items explicitly written in code and are not live tracing. `log::*` belongs to ③ (persists in release builds and does not accept PHI) |
| B10 | Medium | 04 §4.5.2 (Layers 3–4) | Layer 3 (CFI, CET, etc.) is exploit mitigation, not anti-debugging. On macOS, the standard platform mechanism is Hardened Runtime (without `get-task-allow`) and notarization, not `PT_DENY_ATTACH`. On Windows, "refusing to run when a debugger is detected" triggers security-product false positives and creates availability hazards | Rename Layer 3 to "Exploit Mitigation." Replace Layer 4 with standard platform mechanisms and remove execution refusal. On debugger detection, emit only a security event and optionally lock PHI features. Share signing metadata with security vendors and hospitals for allowlisting |
| B11 | High | 04 §4.5.2 (Layer 5) | In-binary self-verification is trivially patched out. Moreover, "safely halting" on failure can itself cause harm in therapeutic devices | Delegate integrity primarily to OS code-signing enforcement (WDAC, Gatekeeper, IMA/dm-verity). Keep self-verification opt-in, with failure behavior determined by risk analysis |
| B12 | Medium | 02 §2.14, 01 §1.4 | Because `dev::` is a compile error in release builds, source code must be modified before deployment—causing debugged source and deployed source to differ | Prohibit `dev::` in product modules and allow it only in test/experiment modules. Observe product code solely via non-intrusive debugger features (conditional breakpoints, logpoints) |
| B13 | Medium | 04 §4.4 | Interpreter mode becomes a PHI exposure path: variable inspection, REPL, and recording files expose real values. Leaving the DAP server open on the network is itself an attack surface | Mask `Phi` by default even in the debugger, and log an audit entry when expanded. Bind DAP to localhost and require a token. Require explicit user confirmation before connecting to production endpoints |
| B14 | Medium | 04 §4.4.5·§4.6 | "Systematically finds concurrency bugs via schedule exploration" is overstated. Exploration is bounded in depth and does not explore weak memory effects | Change to "finds a subset of concurrency bugs" and state the exploration limits (depth, memory model) explicitly |
| B15 | High | 04 §4.4.2·§4.6 | The interpreter uses prebuilt native modules, while release recompiles the same modules with LTO, producing different machine code. Furthermore, linear algebra and codecs use per-CPU dispatch (AVX2/AVX-512/NEON) that changes summation order, causing measurement LSBs to differ across PCs | Pin native modules on deterministic paths to identical machine code (same hash) and disable CPU dispatch |
| B16 | High | 04 §4.6, 03 §3.3 | Resource and target differences cause semantic divergence: native cannot unwind stack overflow, OOM occurs at different points in the interpreter, and `usize` is 32-bit on wasm32. For example, a crafted DICOM with deeply nested SQs crashes only the release binary (DoS) | Have the interpreter emulate target `usize`, stack, and memory limits. Parsers handling untrusted input must enforce nesting-depth limits regardless of safety class |
| B17 | High | 04 §4.4.3·§4.4.5 | Time-travel checkpoints roll back only the Salus heap. Rewinding a TLS session and retransmitting reuses AEAD nonces; freeing a VTK object again causes double-free. `mmap`, environment variables, and CPU count were also omitted from recorded inputs | Make time-travel read-only (observation-only). After rewinding, substitute recorded values for external effects. Enumerate recorded inputs explicitly and record TLS above the record layer |
| B18 | High | 04 §4.4.4 | Trace PHI masking relied solely on static types, leaving the following in plaintext in `trace.json`: strings after `reveal`, Z-segments (`St` type), free text, unparsed messages, and raw byte dumps. There was also no requirement to encrypt trace files | Switch masking to an allowlist approach. Disable raw byte dumps by default and encrypt trace files by default. Treat Z-segment fields as `Phi` by default |
| B19 | Medium | 06 §6.10, 04 §4.4.3 | Hot reload breaks performance and reproducibility. Hot-reloading transfer functions as code would invoke the interpreter per raycasting sample, making real-time rendering impossible. Changing an `async` function body alters its state-machine layout. Hot-reloaded sessions cannot be replayed | Hot-reload transfer functions only as data (LUT). Do not swap bodies of suspended `async` functions. Exclude hot-reloaded sessions from deterministic reproduction |
| B20 | High | 04 §4.5.2 | Layers 4–5 cannot be applied on web (wasm) targets: browser DevTools can inspect linear memory directly. Native targets also have observation paths beyond admin privileges: swap/hibernation files, VM snapshots, kernel dumps, GPU driver dumps, and JTAG. Unwind tables (`.eh_frame`) retain function boundaries. "Single binary" is also overstated | Add a per-target guarantee coverage table, marking web as "no guarantee." `mlock` PHI/Secret buffers and exclude them from dumps. Correct overstated wording |
| B21 | Medium | 04 §4.6 | If LLVM hoists or merges overflow checks, side effects occurring before a panic (such as audit log counts) can differ between engines | Establish precise panic rules: observable side effects must not be moved across panic points |

## 9.3 Language Semantics and Grammar

| ID | Severity | Location | Issue | Decision |
|---|---|---|---|---|
| C1 | Critical | 02 §2.10, README preview, 05·06 examples | Structured concurrency is unsound. Child tasks in `task::scope` and server handlers can run on another thread while borrowing outer local values. If the parent future is dropped or leaked, the child accesses the value after the borrow ends (use-after-free). This is the known "Scoped Task trilemma": you can have at most two of concurrency, parallelism, and borrowing | Child tasks that capture borrows are polled on the same thread as the parent (concurrent, not parallel). Tasks sent to other threads may capture only owned values (`Arc`, etc.). Parallel borrowing is deferred as a research topic. Dropping a parent future also drops its children, making cancellation (`select`, timeout) safe. Do not expose `forget` as a safe API. Prevent `Secret` and hardware handles from being placed in `Rc` to guard against `Rc` cycle leaks |
| C2 | High | 02 §2.10 | Borrows across `.await` make futures self-referential; moving such a future corrupts it (Rust solves this with `Pin`). The design did not address this | Make async frames immovable objects like C++20 coroutines, allocated on the heap or in the parent frame, without exposing `Pin` to users. Prohibit `async` in Class C, since frame allocation conflicts with the no-allocation-after-init rule |
| C3 | High | 02 §2.8, grammar §6, gateway example | `?.` was used with two meanings: optional chaining (`p?.admission` in 02) and `Result` propagation followed by method call (`o.procedure_code()?.to_string()` in gateway). The lexer reads both as the same `?.` token | Determine meaning from receiver type: if the receiver is `Result`, propagate then access member; if `T?`, short-circuit within the expression. Use standalone `?` only for `Result` |
| C4 | High | 02 §2.3·§2.13 | `as` performed three roles: lossless conversion, unit conversion (introduces floating-point rounding), and pointer reinterpretation (`unsafe`), contradicting why C++ separates `static_cast` and `reinterpret_cast` | Separate pointer reinterpretation into `ptr.cast::<T>()` (allowed only in `unsafe`). Restrict `as` to lossless numeric conversion, unit attachment, and unit conversion. Specify that unit conversion performs a single rounding |
| C5 | High | 03 §3.5 | Claimed units are "converted accurately," yet floating-point conversion introduces rounding and integer conversion to a larger unit (ns→s) truncates | Fix the wording and fix a single evaluation rule: choose the float `c` closest to the rational factor at compile time and compute `x × c` once at runtime. Independent review measurements showed that without fixing operation order, 96,543 of 200,000 random inputs produced different results. Integer conversion follows C25 |
| C6 | High | 03 §3.5 | Dimensional analysis alone cannot distinguish certain quantities: ① `mg/kg/h` and `1/h` have the same dimension (`mg/kg` cancels to dimensionless); ② insulin `[iU]` and heparin `[iU]` become the same unit; ③ converting between `mg/dL` and `mmol/L` requires substance-specific molar mass | Do not auto-cancel units with different symbols even when dimensions match (kind preservation). Defer substance tags on `[iU]`/`[arb'U]` to a P1 research topic. Molar conversions are performed only via explicit substance-specific functions. Wrap distinct quantities of the same dimension (Gy vs. Sv, Bq vs. Hz) in newtypes until kind tags exist |
| C7 | High | 03 §3.5 (aliases) | UCUM `U` is the enzyme unit (µmol/min), distinct from clinical "U" for insulin units. Allowing open aliases lets this confusion compile without error. ISMP designates U and IU as do-not-use abbreviations | Restrict aliases to a closed list. Reject prohibited abbreviations as errors and suggest the proper UCUM code. Emit a warning when `U` appears in source |
| C8 | Medium | grammar §4 | The unit sub-lexer was triggered on `[` immediately following a numeric type. Since `f64` is not a keyword, the lexer cannot decide this, and it breaks with type aliases and generics. UCUM `10*3`, `{annotation}` (e.g., `mL/min/{1.73_m2}` for eGFR), and negative exponents were also missing | Let the parser drive mode switching: enter the sub-lexer on `[` after a type in type position, and on `[` immediately after a numeric literal in expression position. Reserve primitive numeric type names as keywords. Extend UCUM grammar |
| C9 | High | grammar | Examples fail to parse under the grammar: ① no attributes before statements, breaking `#[safety] unsafe {}` and `#[allow] let`; ② cannot continue a path after turbofish (`Cursor3D::<Lps>::new`); ③ no exponent-only float literals (`1e-9`); ④ no fieldless rest pattern (`{ .. }`); ⑤ trailing comma mandatory on final `match` arm; ⑥ `|` in closure parameter patterns collides with parameter list delimiter; ⑦ no rule to split `>>` closing generics | Fix the grammar (included in this revision) |
| C10 | Medium | 02 §2.8, gateway test | Default error type for `Result<T>` was undefined. Downcasts like `err_as::<GwError>()` assume type erasure and RTTI, requiring allocation and conflicting with Class C's no-allocation rule | Define `Result<T>` as `Result<T, Error>`. Make `Error` fixed-size (code, static message, location), allowing cause chaining only where allocation is permitted. Require explicit error types in Class C. Map error codes to protocol statuses (DIMSE, ACK) so downcasting is unnecessary |
| C11 | Medium | 02 §2.1·§2.4 | Code taking strings by value (`host: str`) contradicted `&str` in the mapping table | Standardize on `&str` |
| C12 | Medium | 02 §2.5, 06 §6.2 | Destructors performed network round-trips (`A-RELEASE`), blocking executors in async contexts and requiring timeouts | Destructors either send `A-ABORT` immediately or only schedule cleanup. Perform graceful shutdown via `close().await`, enforced by a lint |
| C13 | Medium | 02 §2.9 | `stream::stage(workers: 4)` did not guarantee output ordering. In HL7, reordering A01→A08→A03 or result corrections for the same patient corrupts state, and differential testing becomes nondeterministic | Make input-order preservation the default. Allow parallelism only when partitioned by key (patient) |
| C14 | Medium | 03 §3.4, 02 §2.2 | Did not specify whether contract expressions may have side effects. Also, C++26's assertion keyword is `contract_assert` (not `assert`), and evaluation semantics include `quick_enforce` | Require contract expressions to be pure, checked by the compiler. Correct C++26 terminology |
| C15 | Low | grammar §6 | `??` had lower precedence than `||`, grouping `x ?? 0 > 5` as `x ?? (0 > 5)` | Place `??` above comparison operators, as in Swift |
| C16 | Medium | 02 §2.12 | Package permissions were static declarations based on imports, not a security boundary—bypassable via callbacks, transitive dependencies, or `unsafe` | Downgrade permissions to "audit information." Build execution boundaries with process sandboxes |
| C17 | Medium | 02 §2.11 | Compile-time macros (`derive`, `loinc!`) execute code and read data, creating supply-chain risk | Execute macros inside an interpreter sandbox with no I/O. Pre-declare data files to read and pin them by hash |
| C18 | Medium | 03 §3.7 | Zeroizing `Secret<T>` on drop still leaves copies at prior locations because moves are byte copies | Make `Secret` an immovable pinned-address value. Provide `mlock` (to prevent swapping) as an option |
| C19 | Low | 02 §2.2·§2.5, grammar | Several notation inaccuracies: ① Streem's pipe is `|`, whereas `|>` is from F#/Elixir; ② drop flags were called "static," but conditional moves need runtime flags; ③ `static` and `union` declarations listed under `unsafe` capabilities in 03 were missing from the grammar; ④ the gateway example uses `Restart` twice, requiring `Restart: Copy` | Correct each item |
| C20 | High | viewer example, 03 §3.9 | Applying documented rules literally, the viewer example does not compile: while `layout` holds `&cursor`, `on_change` registers a callback (mutating state), yet there are no interior mutability (`Cell`/`RefCell`) rules. Also, if `app.run` stores `layout` internally, a borrow cycle occurs | Add interior mutability types and their `Sync` rules to 03 (prohibit `RefCell` in Class C). Specify signatures like `on_change(&self)` and `run(&self, layout)` in the example |
| C21 | High | 02 §2.9 | Missing closure call concepts (`Fn`/`FnMut`/`FnOnce`) and capture rules, making it undecidable whether `sender(m)` compiles or what concurrently invoked handlers must satisfy | Define the three concepts and capture inference rules. Require `Fn + Sync` for concurrently invoked handlers, and specify lifetime rules for futures returned by async closures |
| C22 | High | 02 §2.5 | Three omissions in drop rules: ① partial moves of fields from types with destructors; ② drop order of already-initialized fields when exiting via `?`; ③ when temporaries are dropped | ① Prohibit partial moves on types with destructors and provide destructuring methods; ② drop already-initialized fields in reverse order; ③ drop temporaries at statement end, and drop tail-expression temporaries before local variables |
| C23 | High | 02 §2.8, README | No rule for discarded `Result`s. Combined with implicit `Ok(())` at function end, omitting one `?` causes a failed store to return Success (0000); if the modality then deletes the image, the image is lost | Make discarding `Result` or futures a compile error in all safety classes. Require `let _ =` when intentionally discarding |
| C24 | High | 03 §3.5·§3.6 | No scaling rule for dimensionless results, leaving `250.0[mL] / 1.0[L]` ambiguous between 0.25 and 250 (`%` is 10^-2) | Preserve scale factors when different unit symbols cancel. Require `as` to normalize when assigning to dimensionless types or `%`. Range bounds follow the base type's unit |
| C25 | High | 02 §2.3·§2.4 | No truncation/overflow rules for integer unit conversions: converting `1500[ms]` to `s` loses 0.5 s, and converting `100[ms]` to `u16[us]` overflows. Whether `0.5[s]` can construct a `Duration` was also unspecified | Restrict `as` to multiplication toward smaller units (panic on overflow; compile error for constants). Use `checked_convert` or `round_convert(mode)` otherwise. Require explicit rounding mode when converting floats to `Duration` |
| C26 | Medium | grammar §6 | Restrictions on where struct literals are disallowed appeared only in comments and omitted `for`, causing `for await msg in mllp_stream {` to parse as a struct literal | Introduce a `cond_expr` nonterminal and apply it to `if`/`while`/`match`/`for` headers and the RHS of `let-else` |
| C27 | Medium | grammar §7 | Lexical symbols (`UNIT_SYM`, `FORMAT_SPEC`, `TOKEN`, `DIGIT`, `ESCAPE`, etc.) were undefined, as were token-splitting rules (e.g., `&&x`, `[` after tuple index). Parser-driven lexer mode switching is also hard to implement with plain lex/yacc | Define lexical and token-splitting rules. Choose a P0 parser generator that supports external scanners or lexer-state feedback |
| C28 | Medium | grammar §6, 02 §2.8 | `x as T?` was ambiguous between `(x as T?)` and `(x as T)?`, and the short-circuit extent of optional chaining was unspecified | Disallow `?` on the type after `as`. Optional chaining short-circuits across the entire following postfix chain (as in Swift) |
| C29 | Medium | grammar §2, gateway test | No inherent `impl` blocks to define methods outside structs, and no conditional compilation for test-only code—allowing fake-PHI helper APIs into release binaries | Add inherent `impl` blocks and introduce `#[test_only]`. Using `#[test_only]` items in product code is an error, and they are excluded from release binaries |
| C30 | Medium | 03 §3.2 | No specification of which types can be `Copy`, leaving it unclear whether `Restart`, unit/range types, or `Phi<T>` are `Copy` | Specify `Copy` eligibility. `Phi` and `#[phi]` newtypes are not `Copy` (copies must be visible via `.clone()`). `Secret` is not even `Clone` |
| C31 | Medium | 06 §6.1, gateway example | Unspecified whether dictionary getters return `Phi<VR type>` or `#[phi]` newtypes | Identifying attributes return `Phi<…>`. Identifiers used for comparison and hashing have dedicated accessors returning newtypes (`PatientId`, `AccessionNo`). The generator produces the per-tag return type table |
| C32 | Medium | 03 §3.5 | No syntax to write signatures for unit-polymorphic functions (`approx_eq`, `min`) | Express via the `Quantity` concept. Polymorphic functions that compute result units are deferred as a P1 research topic |
| C33 | Low | 03 §3.6, 02 §2.5 | `const MAX_HR: HeartRate = 300;` contradicts the "no implicit conversions" rule, and field defaults / `..expr` contradict "all fields must be filled" | Construct range-type constants via constexpr constructors (`HeartRate::of(300)`). Revise the struct literal rule to "every field's value must be determined" |
| C34 | Low | grammar, 02 §2.9, README | Four grammar gaps: ① no constraint that pipe RHS is a call expression; ② no `async move {}` block; ③ no import path resolution rule; ④ README inline range type is only valid in `type` declarations | Add the respective rules or fix notation |

## 9.4 Safety and Failure Model

| ID | Severity | Location | Issue | Decision |
|---|---|---|---|---|
| D1 | Critical | 07 §7.3 | The traceability example `clamp_rate` used `r.min(MAX_RATE)`. With Rust `f64::min` or C `fmin` semantics, NaN input produces `MAX_RATE`: a risk control meant to prevent over-infusion commands maximum rate on NaN and passes negative inputs untouched—yet postcondition `out <= MAX_RATE` still passes verification tests | Reject invalid inputs via `pre(r.is_finite() && r >= 0.0[mL/h])` or return `Result`. Add NaN/negative/Inf tests. Specify `min`/`max` NaN semantics to propagate NaN (IEEE 754-2019 `minimum`). Make boundary and abnormal-value tests mandatory for risk control verification |
| D2 | Critical | 07 §7.2 | Class C banned `unsafe` and FFI outright and restricted imports to same-or-higher class modules. Together, these rules eliminate any way to access hardware (motors, sensors), making Class C products impossible to build | Allow `unsafe` strictly inside approved HAL (Hardware Abstraction Layer) modules, with mandatory rationale documentation, dual review, and dedicated verification tests |
| D3 | High | README §3 | "Prohibit panic paths in Class C (IEC 62304)" is wrong on two counts: ① overflow and bounds checks are always enabled (panicking on violation), so panic paths cannot be eliminated—07 and 03 themselves say "prohibit explicit panics" and "reduce"; ② IEC 62304 does not mandate such coding rules | Revise to "prohibit explicit panics (`unwrap`, etc.) and replace potentially panicking operations with checked APIs or proven types." Remove attribution to the standard |
| D4 | High | 01 §1.4, 03 §3.10 | An in-process supervisor alone cannot guarantee safe state: stack overflow, OOM, aborts in FFI, deadlocks, and hardware faults bypass the supervisor. Data guarded by locks held during unwinding may also have broken invariants | Place an external watchdog (hardware or separate process) as the final backstop. Transition to safe state in hardware-handle destructors (RAII). Define lock-poisoning rules |
| D5 | High | 07 §7.2 | Claimed dependency-direction rules "enforce IEC 62304 software item segregation logic." Dependency graphs enforce only code-reuse direction, not runtime segregation (5.3.5). Lower-class code in the same process can affect higher-class code—especially Class A code where `unsafe`/FFI is allowed | Treat a single process by default as having the highest safety class within it. Recognize segregation only with process- or hardware-level design and rationale |
| D6 | High | 07 §7.2, 05 §5.1, 03 §3.7 | Two issues: ① safety class and security policy were conflated—plaintext rules varied by class (only a warning in Class A), yet sending PHI in plaintext is a security/privacy risk independent of safety class; ② 03 stated "plaintext sockets reject `Phi` at the type level," while 05 allowed plaintext MLLP with legacy devices—contradictory since HL7 messages contain PHI | Require a risk-control ID for plaintext communication in all classes. Require a separate PHI policy declaration for plaintext channels carrying PHI. Keep Class C plaintext prohibition |
| D7 | Medium | 03 §3.3, 07 §7.2 | The Class C rule "floating-point operations that may produce NaN/Inf must be checked" is not decidable by a compiler | Replace with a decidable rule: "floats crossing a Class C module's public boundary (return values, outputs, actuator commands) must be `Finite` or a range type" |
| D8 | High | 03 §3.6, infusion example | Range types were used like clinical normal ranges. `HeartRate = u16 in 20..=300` cannot represent cardiac arrest (0), discarding the most critical value. The comment "neonate to adult" on `Weight` was also wrong, excluding extremely low birth weight infants under 300 g | Use range types only for device-measurable ranges or ranges justified by intended use. Handle clinical normal ranges in alarm configuration, not types. Fix the examples |
| D9 | Medium | 07 §7.2 | Class C's no-allocation rule conflicts with async frames, type-erased errors (`Result<void>`), f-strings, `Vec`, and `Map`. Prohibiting recursion relies on static stack-bound analysis, which breaks in the presence of `dyn` calls and function pointers | Define a no-allocation standard library subset usable in Class C. Restrict `dyn` and function pointers in Class C |
| D10 | Medium | 03 §3.4 | Always enforcing contracts means a single miscoded contract can halt therapy | Keep `enforce` as default, but include contract-violation handling in risk analysis and route violations into §3.10 safe-state transitions |
| D11 | Low | 07 §7.2 | Calling `a[i]` "unchecked indexing" was inaccurate—Salus `a[i]` always bounds-checks and panics out of range | Change to "potentially panicking indexing" |
| D12 | High | infusion example, 07 §7.3 | Over-infusion risk controls (RC-030, RC-031) checked only the pump's mechanical upper limit, allowing a 10× prescription error (0.1→1.0 mg/kg/h, i.e., 7→70 mL/h) to pass. Worse, the 07 example clamped over-limit requests to the upper bound, masking input errors | Narrow control scope wording to "mechanical limit protection." Reject over-limit requests and raise an alarm. Define over-infusion controls separately via drug-library soft/hard limits (DERS). Link unit conversion to a risk control (RC-032) |
| D13 | High | 03 §3.10 | On panic, destructors ran before the supervisor was notified. If a destructor waited on `A-RELEASE` (up to 30 s), safe-state transition (`StopInfusion`) was delayed. Double-panic handling was also unspecified | Notify the supervisor first, then unwind. Prevent destructors during unwinding from blocking/waiting. On double panic, abort the process and hand off to the watchdog |
| D14 | High | 07 §7.2, infusion example | Permitted panic sources in Class C were unspecified. Validating external inputs with contracts (`pre`) caused invalid prescriptions to panic instead of returning an error response | Limit Class C panic sources to contract violations and arithmetic/bounds checks. Validate external inputs with range types or `Result`; reserve contracts for internal invariants. Update the infusion example to use a `Dose` range type |
| D15 | High | 07 §7.2 | The runtime, allocator, math functions, and `med.units` cannot be implemented without `unsafe`, yet standard library and runtime safety classes were undefined—causing immediate rule conflicts when a Class C module imports `med.units` | Place compiler built-in `core` outside the class hierarchy as a trusted computing base, backed by a safety manual. Assign explicit classes per `std`/`med` package, and classify packages using `unsafe` as "certified unsafe wrappers" |

## 9.5 Medical Domain

| ID | Severity | Location | Issue | Decision |
|---|---|---|---|---|
| E1 | High | gateway example | Rejected images that did not match an order with C-STORE failure. Accession Number is Type 2 (may be empty and still conformant), so emergency/unscheduled studies, late orders, and post-merge (A40) changed IDs were all rejected. Rejection risks modalities giving up retries or deleting originals, causing image loss, and manual re-entry introduces new identification errors | Accept into a quarantine store and reply Success. Block main archive and FHIR registration, and raise a reconciliation queue entry and alert (IHE PIR). Update the test to verify "main archive empty, 1 item in quarantine" |
| E2 | High | gateway example | Weak patient matching key: compared ID without assigning authority, no rule for selecting among PID-3 repetitions, did not normalize leading/trailing space padding of DICOM LO values, and ignored Issuer of Accession Number (0008,0051) | Make `PatientId` a `(value, assigning authority)` pair and normalize before comparison. Configure repetition selection per interface. Document secondary identifier matching policy in RC-012 |
| E3 | High | gateway example | Three issues with the order ledger: ① ignored ORC-1 (NW/CA/XO/DC); ② in-memory only, lost on restart; ③ `?` mid-loop could apply partial updates | Persist the ledger and transition states per ORC-1. Apply per-message transactions so destructors roll back on failure. Add expiration policy and alert when restart limits are exceeded |
| E4 | High | gateway example, README | Four issues with FHIR `ImagingStudy` handling: ① put a procedure-code string into `basedOn` (`Reference` type)—in R4, procedure codes belong in `procedureCode`; ② upserted per instance, overwriting each other's updates; ③ returned DIMSE failure when FHIR registration failed after archiving, causing retransmissions and duplicates; ④ did not confirm `subject` (1..1) | Decouple via an outbox, batch by study, and update with `If-Match`. Populate `procedure_code`, `ACSN` identifier, and `subject`. Separate transient and permanent error handling |
| E5 | High | 06 §6.1, viewer example | CT mapping ignored three things: Rescale Type (e.g., `MGML`, `Z_EFF` in multi-energy CT), unsigned pixels, and `Pixel Spacing` value order `(row, col)`—attaching HU even to non-HU values | Use `RescaledValue` and determine the unit from Rescale Type. Determine stored pixel type from Pixel Representation and Bits Stored. Represent spacing as `PixelSpacing { row, col }` |
| E6 | High | 05 §5.3 | Claimed unknown `modifierExtension`s are "safe because they are preserved." FHIR requires (`SHALL`) checking modifiers | Have accessors return `Err(UnknownModifier)` or `Unverified<T>`. Preserve decimal precision and primitive extensions as well |
| E7 | High | viewer example | Volume warnings went only to logs. The screen lacked patient identification and orientation markers, and the loaded series' patient was not matched against the execution-context patient | Add warning banners, patient banner (viewing logged to audit), orientation markers, and context matching |
| E8 | High | viewer example | Classified a diagnostic viewer as Class A, even though measurement or display errors can lead to misdiagnosis. For reference, FDA classifies medical image processing systems as Class II (21 CFR 892.2050) | Raise to Class B and add a comment noting "safety class is determined by risk analysis" |
| E9 | Medium | 05 §5.2 | Three issues: ① replied `AE` to all handler errors (in original mode, transient failures are `AR`); ② deduplication key used only `MSH-10`; ③ ADT example rejected `A08`/`A40` with `AR` | Map error categories to ACK codes. Use `(MSH-3, MSH-4, MSH-10)` as the deduplication key. Document the risks of unhandled events |
| E10 | Medium | 05 §5.2 | Stated "missing fields are not treated as errors," causing `AA` to be returned even when identification or order fields are missing | Make strict mode the default: reply `AE` with `ERR` (0357-101) when required fields are missing. Allow lenient handling only where stated in a conformance profile |
| E11 | Medium | 05 §5.2, 06 §6.1 | Three gaps in character-set handling: ① empty `MSH-18` defaults to ASCII per standard, yet some systems send CP949 unlabeled; ② KS X 1001 covers only 2,350 precomposed Hangul syllables; ③ character-set switching escapes were incomplete—so "solved in one place" is overstated | Configure default character set per interface/AE. Fail on decoding errors. Use UTF-8 for new integrations. Complete the escape list |
| E12 | Medium | 06 §6.4 | Four issues in de-identification: ① did not distinguish Full Dates vs. Modified Dates options; ② no face-handling option; ③ retaining a re-identification key yields pseudonymized data, yet the type name read as "de-identification complete"; ④ `Burned In Annotation` is Type 3 and often absent | Separate date options and add face-handling options. Split types into `Pseudonymized` and `Anonymized`. Treat absent values as "unknown" and block. Require human review for US and SC |
| E13 | Medium | 06 §6.1 | Cases the dictionary cannot express: multi-VR (`OB`/`OW`, `US`/`SS`), private tags (private creators), actual VR differing from dictionary, extensible CS defined terms, and Type 2 "empty" vs. "absent" | Handle respectively with `OneOf<…>`, `get_private`, open enums, and `attr()` (`Absent`/`Empty`/`Value`) |
| E14 | Medium | viewer example, 06 §6.3 | The viewer (a user app) read SMART credentials from environment variables (Backend Services), losing per-user authorization and access logs—and a wasm public client has nowhere to keep a private key | Use SMART App Launch (PKCE) for viewers; use Backend Services only on servers |
| E15 | Medium | infusion example | Lower weight bound of 0.3 kg blocks surviving extremely low birth weight infants (in Korea in 2024, an infant born at 260 g was discharged healthy) | Separate hard bounds (physically impossible) from soft bounds (proceed after confirmation) |
| E16 | Medium | 05 §5.0, 03 §3.6 | Did not manage terminology licenses or editions. SNOMED CT requires usage registration even in member countries (Korea joined in 2020), and KCD-9 took effect on 2026-01-01 | Encode edition in the type (`Code<Kcd<9>>`). Users supply terminology content. Check licenses in `salus audit` |
| E17 | Medium | 03 §3.5, 06 §6.1 | In UCUM, HU (`[hnsf'U]`) is a dimensionless unit of value 1, so mixing it with other dimensionless values like `%` or `Z_EFF` does not trigger a dimensional error | Attach kind tags to clinical dimensionless quantities |
| E18 | Medium | 05 §5.6 | Sent pseudonymized audit logs to the hospital audit repository. Fulfilling audit's purpose ("who viewed which patient") requires real identifiers. Access-origin fields were also missing, and a hash chain alone cannot detect tail truncation | Send real IDs to the hospital audit repository over a secure channel; pseudonymize only exported copies. Include required access-log fields and maintain external checkpoints |
| E19 | Medium | 03 §3.7 | Recommended masked names (`"홍*동"`) <!-- doccheck-allow: hangul --> in logs. Partial masking is not de-identification. Claimed pseudonymization and aggregation strip `Phi`, yet pseudonymized data is still personal data and small-group aggregates can be re-identified | Use pseudonym IDs in logs. Keep pseudonymized results as `Pseudonym<T>`. Require minimum group sizes for aggregation |
| E20 | Medium | 06 §6.2 | Rejected non-conformant images via `validate()?` on the archive path. Standard violations are common in real images, risking image loss | Preserve originals on ingest and reject only unparseable inputs; apply strict validation at point of use |
| E21 | Medium | 06 §6.9 | Implementing four GPU backends in-house is excessive scope. "The same code becomes a web viewer" cannot guarantee diagnostic quality (GSDF, high bit depth) | Unify on WebGPU as the single graphics API using Dawn or wgpu as SOUP. Designate the web viewer as reference/review-only |
| E22 | Medium | 06 §6.5 | Set re-implementing codecs in safe Salus as the default policy | Use proven SOUP codecs inside a separate-process sandbox; defer re-implementation to long-term work |
| E23 | Medium | 05 §5.1 | Defaulting strictly to TLS 1.3 can block interoperability with hospital systems supporting only up to 1.2. Setting a read timeout on long-lived idle MLLP connections drops healthy connections | Prefer TLS 1.3 while allowing 1.2, using a proven TLS implementation. Separate idle timeout from keepalive |
| E24 | Medium | 05 §5.2 | Free-text fields (`OBX-5` of TX/FT type, `NTE`) and `NK1`/`GT1`/`IN1` were omitted from the PHI field list | Treat them as `Phi` by default |
| E25 | Medium | 06 §6.1 | Even in mm, reference planes differ: `Imager Pixel Spacing` on projection images is measured at the detector plane | Have measurement APIs also accept calibration/reference metadata such as `Pixel Spacing Calibration Type` |
| E26 | Medium | 06 §6.2, 07 §7.8, gateway example | Described AE allowlists as if they were authentication. AE Titles are trivially spoofable | Redefine as routing filters. Bind AE Titles to mTLS certificate subjects. On plaintext segments, document alongside network segmentation as a risk control |
| E27 | Low | 06 §6.2 | Used `Modality` (a series-level key) at the STUDY level in C-FIND. `Modalities in Study` is an optional key that may be ignored, and response order is undefined | Query with `modalities_in_study`, then post-filter and sort by date after receiving responses |
| E28 | Low | 05 §5.2, gateway example | `ORM^O01` is a v2.3.1-era convention; IHE SWF.b (v2.5.1) uses `OMI^O23`. The `PATIENT` group in `ORM^O01` is optional | Clarify via comments and generate `orm.patient` as `T?` |
| E29 | Low | 05 §5.2·§5.3 | The "HAPI Terser style" claim could not be verified. Conditional update was written as `If-None-Exist` | Generalize to "path notation." Write conditional update as `PUT [type]?[search]` |

## 9.6 Regulatory

| ID | Severity | Location | Issue | Decision |
|---|---|---|---|---|
| F1 | High | README, 07 §7.2 | Presented Salus coding rules (no `unsafe`/panic/allocation, MC/DC) as if required by IEC 62304. Conversely, requirements-level traceability (5.1.1) is needed even in Class A, yet read as "recommended" (related to D3) | Label explicitly as "Salus default profile." State that traceability is mandatory in all safety classes |
| F2 | Medium | 07 §7.1 | FDA row was incomplete: listed only part of 524B(b)'s four requirements, and omitted cyber device scope, possible device exclusion under 520(o)(1)(D), the 2026-02 guidance edition, QMSR (effective 2026-02-02), and Basic/Enhanced documentation levels in the software submission guidance | List all four requirements and Salus's gaps (CVD process, patching regime). Add a step to determine device applicability |
| F3 | Medium | 07 §7.4 | SOUP metadata omitted required items: manufacturer (8.1.2), functional/performance requirements (5.3.3), required HW/SW (5.3.4), and FDA SBOM support level and end-of-support date. `safety_class` is not an intrinsic property of SOUP | Add the missing fields. Compute safety class from the dependency graph |
| F4 | Medium | 07 §7.1, 03 §3.7 | Omitted requirements of the Personal Information Protection Act and Medical Service Act: encrypted storage of resident registration numbers (Article 24-2), Medical Service Act (Articles 23, 23-3), access-log items and retention periods, and the distinction between legal pseudonymized data and technical pseudonymization | Add a Medical Service Act row to the table. Enforce encryption when storing `Secret`. Add access-origin fields to the audit schema |
| F5 | Medium | 07 §7.1 | MFDS row was vague: omitted the lex specialis priority of the Digital Medical Products Act (effective 2025-01-24) and specific editions of notifications/guidelines. Found no statutory basis for a domestic SBOM submission mandate | Verify editions and revision dates per product. Mark SBOM as "mandatory for FDA; verify domestically" |
| F6 | Medium | 07 §7.2 | IEC 62304 Edition 2 is not yet published, though it trends toward replacing A/B/C with two rigor levels; publication dates vary by source | Decouple profile rules from standard classes via a mapping table, and state the baseline edition |
| F7 | Low | 07 §7.1 | Standards table had overstatements and omissions: 82304-1 scope (general-purpose platforms, excluding embedded SW), TR 24971 being guidance, 62443 specifically being 4-1/4-2; omitted 80001-1, MDS2, TR 60601-4-5. Change impact is covered by 6.2.3 and 7.4 | Rewrite the table grounded in specific editions and clauses |
| F8 | Low | 07 §7.7 | Classified the compiler as SOUP and called LLVM a "verified" backend | Ground tool rationale in 5.1.4, ISO 13485 4.1.6, and CSA guidance. Revise LLVM to "backend with long operational history" |
| F9 | Low | 07 §7.5 | Stated reproducible builds as a guarantee | Rewrite as a goal; separate signing and verify via dual builds in CI |
| F10 | Low | 07 §7.1 | `#[hazard]` attribute appeared only in a table and was defined nowhere | Replace with `#[risk_control(…, hazard = …)]` |
| F11 | Medium | 07 §7.6, 02 §2.14 | Verified artifact and deployed artifact differ: instrumented builds differ from release in inlining and bounds-check elimination, so branches measured by MC/DC differ. Equal results between the two builds do not prove equal coverage | Measure coverage at MIR-level decisions. Prove via hash that instrumented and release builds start from the same MIR. Measure machine-code coverage separately when required. Define `dev::` as a no-op in native tests |

## 9.7 Roadmap

| ID | Severity | Location | Issue | Decision |
|---|---|---|---|---|
| G1 | High | 08 §8.3 | Reaching MVP (P3) required building the entire compiler first, with no staffing or schedule estimates | Build language-independent assets in P0 (now handled by Track M's M1 in 08). Split P1 into P1a and P1b with Gate G1 between them. Demonstrate the MVP first in the interpreter (now during P3 in 08). Set schedules after measuring actual velocity at Gate G1 |
| G2 | High | 08 §8.8 | Investment decision criterion ("evidence of being clearly better") was unmeasurable | Compare via defect-suite experiments and dual implementation of the MVP, paired with explicit stop criteria |
| G3 | Medium | 08 §8.7 | Risk table omitted async borrowing soundness, regulatory acceptance, and standards revisions | Add all three items |
| G4 | Medium | 08 §8.8 | Alternatives comparison omitted Ferrocene (announced IEC 62304 Class C qualification) and C++26 (contracts, standard library hardening) | Add a comparison table |
| G5 | Low | 08 §8.9 | MVP item 3 ("verify debugger attach refusal") conflicted with the new policy | Change to verify "no debug info or hooks present, and operational records emit only the three channels" |
| G6 | High | 08 §8.3·§8.5·§8.7 | MVP was defined differently in three places. Stage-1 borrow checker prohibits structs containing references, which also blocks closures capturing borrows—so the MVP example fails Stage-1. Multi-year efforts like precision mode (Miri-grade memory model) were placed in early phases | Unify MVP definition in 8.9 and move mini-PACS ingest to P3b. Write MVP code using `Arc` and `move` captures, and introduce the Stage-2 checker before P3b. Move precision mode to P6 |

## 9.8 Sources and Citations

| ID | Severity | Location | Issue | Decision |
|---|---|---|---|---|
| H1 | Medium | README | Could not confirm that *Yukihiro Matsumoto's Making a Programming Language* is the Korean translation of *まつもとゆきひろ 言語のしくみ* | Mark as "unverified" in the document |
| H2 | Low | README, 01, 04, 08 | What was verified in the book is only up to section titles of Chapters 1–2: Chapter 1 is 「さあ、どんな言語を作ろう」 (sections: 自ら言語を作る価値, 言語処理系の仕組み, バーチャルマシン, 言語デザイン入門(前·後編)), and Chapter 2 is 「新言語『Streem』の設計と実装」. Yet unverified claims ("4-stage flow," "lex/yacc → tree-walking interpreter," "three forms of implementations") were attributed to the book | Cite the Streem repository and public materials instead and adjust wording |
| H3 | Low | 01 §1.1 | The two sources for the 70% memory-safety statistic have different scopes: Microsoft (2019) counts all CVEs, while Chromium (2020) counts only high-severity and above | Separate the two sources |
| H4 | Low | 01 §1.4 | `insecure_plaintext` notation differed from 05 | Align on `#[allow(plaintext, …)]` |

## 9.9 Revisions Applied in This Pass

| File | Key Changes |
|---|---|
| README | Guarantee statements, safety mechanism explanations, medical feature table, preview code (outbox), book bibliographic notice, status |
| 01 | One-sentence concept, Principles 2·3·5·6, `dev::` principle, target scenarios (Class C outside v1), source scopes |
| 02 | Meaning of C++-based, `as` and conversion algorithm, integer conversion, `?`/`?.`, default `Error`, no discarded results, drop rules, closure concepts, async borrowing/cancellation/leaks/frames, stream ordering, macro sandbox, permission status, C ABI first, `dev::`·`#[test_only]` |
| 03 | Fifth layer (outside the language), `Copy` conditions, UB table (NaN and `min`, atomics, stack, memory), contract rules, units table (cancellation, scale factors, kinds, molar conversion, aliases, HU), range-type rationale, code-system editions, PHI (pseudonyms, aggregation, native, limits), `Secret`, interior mutability, supervisor limits |
| 04 | Execution modes (default/precision), mixed-execution limits, deterministic native modules, time-travel/hot-reload/trace/recording rules, five-layer status and target table, field-response channels, scope of semantic-equivalence guarantee |
| 05 | TLS/timeouts/nesting limits, plaintext rules, escapes and charsets, PHI fields, strict ingest, ACK selection, `modifierExtension`, SMART flows, audit logs (real IDs, access logs, external checkpoints) |
| 06 | Dictionary exceptions (multi-VR, private tags, CS, Type 2), reference planes, charsets, CT mapping (Rescale Type, `PixelSpacing`, stored value type), archive policy, AE lists, C-FIND, de-identification, codecs, unified on WebGPU, intended use of web viewer |
| 07 | Standards table (editions and clauses, 80001-1, Medical Service Act, FDA 524B), default profile table (HAL, panic sources, external inputs, `async`), segregation and TCB, Edition 2 readiness, `check_rate` example, SOUP fields, coverage measurement, distinction between tools and SOUP |
| 08 | Language-independent assets in P0, P1a/P1b, Gate G1 and stop criteria, P3b·P6, borrow checker stages, risks, alternatives comparison table, unified MVP |
| grammar | Statement attributes, path turbofish, exponent floats, rest patterns, match commas, closure parameters, `?.` semantics, `??` precedence, unit sub-lexer (parser-driven, extended UCUM), primitive type keywords, `static`·`union`·inherent `impl`, `cond_expr`, `cast_type`, `pipe_target`, `async move`, lexical definitions |
| examples | Gateway (quarantine, assigning authority, persistent order ledger and ORC-1, outbox, `#[test_only]`), Viewer (Class B, SMART App Launch, patient context check, banners, borrow signatures, `RescaledValue`), Infusion (`Dose` range type, mechanical-limit control scope, RC-032, weight hard bounds) |

## 9.10 Remaining Work

During the 2026-11-17 replanning, the "Timing" column below was updated to match 08. Subsequent scheduling is managed in 08 (9.12).

| Item | Description | Timing |
|---|---|---|
| Kind tags | Distinguish Gy/Sv, Bq/Hz, mg/kg; substance distinction on `[iU]`; distinguish HU·SUV·Z_EFF | By end of P1b; fall back to newtypes if unsuccessful (08 8.10) |
| Parallel borrowing | Borrowing in tasks sent to other threads (currently prohibited) | Long-term roadmap (08 8.13) |
| Unit-polymorphic functions | Generics that compute result units | By end of P1a; fall back to same-unit signatures only if unsuccessful (08 8.10) |
| Class C no-alloc std | Define standard library subset usable in no-allocation environments | Before starting Class C (08 8.10, long-term roadmap) |
| Safety manual & qualification kit | Requirements, anomaly lists, verification evidence for `core`/`std`/`med` | P5 (finalized), external review at Gate G4 (08 8.3) |
| Standards mapping table | IEC 62304 Edition 1 & 2, FDA documentation levels | Update after Edition 2 publication |
| Primary-source verification | Full text of IEC/ISO standards (paid), domestic statutes and MFDS guidelines. Domestic SBOM mandate and LOINC terms of use remain unverified | Follow timing in 08 8.11 table (before G0 or G3); remainder when planning regulatory clearance |
| Gate G1 experiment design | Defect suite, participants, measurement method | Preregister at Gate G0 (08 8.8) |
| HL7 enhanced mode, ADT A08·A40 | Example and library design | P3 |
| Name | "Salus" trademark review | Before public release |

## 9.11 Sources

**Book and Streem**
- [Nikkei BP: まつもとゆきひろ 言語のしくみ](https://bookplus.nikkei.com/atcl/catalog/16/258860/)
- [honto Table of Contents](https://honto.jp/ebook/pd_28257559.html)
- [National Diet Library Search](https://ndlsearch.ndl.go.jp/en/books/R100000002-I027785768)
- [Maruzen Junkudo Bibliography](https://www.maruzenjunkudo.co.jp/products/9784822239176)

**Languages and Toolchains**
- [The Register: C++26 approved](https://theregister.com/2026/03/31/cplusplus26_approved/)
- [cppreference: contract_assert](https://cppreference.net/cpp/language/contract_assert.html)
- [P3471R4 Standard library hardening](https://www.open-std.org/JTC1/sc22/wg21/docs/papers/2025/p3471r4.html)
- [Ferrocene IEC 62304 qualification announcement](https://ferrous-systems.com/blog/ferrocene-achieves-iec-62304-qualification/)
- [The Scoped Task trilemma](https://without.boats/blog/the-scoped-task-trilemma/)
- [Microsoft MSRC (2019)](https://www.microsoft.com/en-us/msrc/blog/2019/07/we-need-a-safer-systems-programming-language)
- [Chromium Memory Safety](https://www.chromium.org/Home/chromium-security/memory-safety/)
- [RFC 9413](https://www.rfc-editor.org/rfc/rfc9413)

**HL7·FHIR**
- [HL7 v2.5.1 Chapter 2](https://www.hl7.eu/HL7v2x/v251/std251/ch02.html)
- [Table 0119](https://terminology.hl7.org/CodeSystem-v2-0119.html)
- [Table 0357](https://terminology.hl7.org/CodeSystem-v2-0357.html)
- [FHIR R4 Extensibility](https://hl7.org/fhir/R4/extensibility.html)
- [FHIR R4 ImagingStudy](https://hl7.org/fhir/R4/imagingstudy-definitions.html)
- [FHIR R5 ImagingStudy](https://hl7.org/fhir/R5/imagingstudy.html)
- [FHIR R4 Conditional Update](https://hl7.org/fhir/R4/http.html#cond-update)
- [SMART Backend Services](https://hl7.org/fhir/smart-app-launch/backend-services.html)

**DICOM**
- [PS3.3 C.7.2](https://dicom.nema.org/medical/dicom/current/output/chtml/part03/sect_C.7.2.html)
- [PS3.3 C.8.2](https://dicom.nema.org/medical/dicom/current/output/chtml/part03/sect_C.8.2.html)
- [PS3.3 C.11](https://dicom.nema.org/medical/dicom/current/output/chtml/part03/sect_C.11.html)
- [PS3.3 10.7](https://dicom.nema.org/medical/dicom/current/output/chtml/part03/sect_10.7.html)
- [PS3.4 C.6.2](https://dicom.nema.org/medical/dicom/current/output/chtml/part04/sect_C.6.2.html)
- [PS3.5 6.2](https://dicom.nema.org/medical/dicom/current/output/chtml/part05/sect_6.2.html)
- [PS3.5 Chapter 8](https://dicom.nema.org/medical/dicom/current/output/chtml/part05/chapter_8.html)
- [PS3.7 D.3.3.7](https://dicom.nema.org/medical/dicom/current/output/chtml/part07/sect_D.3.3.7.html)
- [PS3.15 E.3.6](https://dicom.nema.org/medical/dicom/current/output/chtml/part15/sect_E.3.6.html)
- [MIDI Report](https://arxiv.org/pdf/2303.10473)
- [UCUM essence](https://raw.githubusercontent.com/ucum-org/ucum/main/ucum-essence.xml)

**Regulatory**
- [IEC 62304 Edition 2 (VDE)](https://www.vde.com/topics-en/health/expertise/iec-62304-edition-2-changes)
- [IEC 62304 Edition 2 (Johner)](https://blog.johner-institute.com/iec-62304-medical-software/iec-62304-2nd-edition-all-areas-of-application-and-changes/)
- [Segregation (Johner)](https://blog.johner-institute.com/iec-62304-medical-software/segregation-from-software-components/)
- [FDA Cybersecurity Guidance](https://www.fda.gov/regulatory-information/search-fda-guidance-documents/cybersecurity-medical-devices-quality-management-system-considerations-and-content-premarket)
- [21 U.S.C. 360n-2 (524B)](https://www.law.cornell.edu/uscode/text/21/360n-2)
- [FDA 520(o)(1)(D)](https://www.fda.gov/medical-devices/digital-health-center-excellence/step-5-software-function-intended-transferring-storing-converting-formats-or-displaying-data-and)
- [FDA Infusion Pumps TPLC](https://www.fda.gov/regulatory-information/search-fda-guidance-documents/infusion-pumps-total-product-life-cycle)
- [FDA CSA Guidance (NSF summary)](https://www.nsf.org/life-science-regulatory-news/fda-final-guidance-computer-software-assurance-csa)
- [Medical Service Act (National Law Information Center)](https://www.law.go.kr/LSW/nwRvsLsInfoR.do?lsiSeq=210282)
- [SNOMED International: Republic of Korea](https://www.snomed.org/member/republic-of-korea)
- [KCD 9th Revision (MediGate News)](https://medigatenews.com/news/679541991)
- [Samsung Medical Center: 260 g newborn discharged](https://www.samsunghospital.com/en/about-smc/news/17/yerang-who-was-born-as-the-smallest-baby-in-korea-was-discharged-healthy.do)

Full texts of IEC/ISO standards and domestic statutes were not consulted directly; those items were assessed from secondary sources.

## 9.12 Follow-up Re-verification: The Rebuilt Plan (2026-11-17)

**Background**: Based on the review in 9.1~9.11, a plan improvement proposal was drafted and incorporated into [08](08-roadmap.md) and [spec/claims.md](../spec/claims.md) to rebuild the plan. The proposal document was discarded after verifying incorporation ("Disposal of the improvement proposal" below). During replanning, two changes were made at the decision-maker's direction: 3D rendering was moved to the long-term roadmap (08 8.13), and a new GUI support plan was established (08 8.14).

**Method and Nature**

- Reviews were performed by three AI review agents launched by the author in the same working session: Plan Red Team (RT), Document Consistency (CC), and GUI Support (GU).
- Reviewers were given neither the author's conclusions nor the improvement proposal, to test whether the plan stands on its own. When verifying revisions, they were told which files changed and which issues to inspect (heavily modified sections, mechanisms to examine), but not the exact rewritten sentences.
- Severity criteria match those of this document. The verdict format borrowed from 08 8.3.3: all Critical and High findings were fixed and re-checked by the reviewers.
- **This re-verification is a pre-review.** The three reviewers are from the same model family and may share blind spots, and they are not the human independent reviewer specified in 08 8.11. Therefore, this record does not serve as grounds for gate verdicts or formally closing findings. Per 08 8.3.3, a human independent reviewer will review again before Gate G0, re-checking findings marked "resolved" here as well.

**Revisions reviewed**: File hashes of the revisions reviewed in Rounds 1 and 2 were not recorded, because the revision-recording rule (08 8.3.3) was established mid-way through this re-verification. Recording starts from Round 3 (below).

**Verdicts by Round**

Plan Red Team (RT)

| Round | Target | Resolved | Partially Resolved | Unresolved | New Findings |
|---|---|---|---|---|---|
| Round 1 | Initial draft | — | — | — | Critical RT-01, High RT-02~16, Medium RT-17~25 |
| Round 2 | Round 1 revision | RT-01·02·06·07·08·09·11·12·14·16·18·19·20·23·24 | RT-03·04·05·10·13·15·17·21·22·25 | None | High RT-N01~N04, Medium RT-N05~N08, Low RT-N09 |
| Round 3 | Round 2 revision | RT-03·04·05·10·15·21·22, RT-N01~N09 | RT-13·17·25 | None | High RT-M01. 5 Medium, 1 Low reported by count only |

Document Consistency (CC)

| Round | Target | Resolved | Partially Resolved | Unresolved | New Findings |
|---|---|---|---|---|---|
| Round 1 | Initial draft | — | — | — | High CC-01~07, Medium CC-08~25, Low CC-26~30 |
| Round 2 | Round 1 revision | CC-01~06·08·10~20·22~25·28~30 | CC-07·09·21·26·27 | None | High CC-N01~N03, Medium CC-N04~N08, Low CC-N09~N15 |
| Round 3 | Round 2 revision | CC-07·09·21·26·27, CC-N01~N07·N09~N15 | CC-N08 | None | High CC-M01. 3 Medium, 4 Low reported by count only |

GUI Support (GU)

| Round | Target | Resolved | Partially Resolved | Unresolved | New Findings |
|---|---|---|---|---|---|
| Round 1 | Initial draft | — | — | — | Critical GU-01, High GU-02~12, Medium GU-13~19, Low GU-20 |
| Round 2 | Round 1 revision | GU-04~08·10~20 | GU-01·02·03·09 | None | High GU-N01~N05, Medium GU-N06~N08, Low GU-N09 |
| Round 3 | Round 2 revision | GU-01·02·03·09, GU-N01~N07 | GU-N08·N09 | None | High GU-M01~M03. 6 Medium, 4 Low reported by count only |

**Key Changes from Round 1**

- **RT-01 (Critical)**: Medical features in v1 outside the MVP (image ingest, ORM, A40 merge) had no medical-accuracy gate. Added Gate G3b (08 8.3.3).
- **GU-01 (Critical)**: No mechanism existed for humans to reconcile quarantined images. Added reconciliation API/CLI, automatic re-matching, and quarantine dwell alerts to P3b (08 8.14).
- **Independence of verdicts (RT-02, RT-10)**: Added independent agreement and upper limits for waivers; required an independent reviewer to confirm closure of findings and pre-freeze test sets.
- **Unassigned components (RT-11)**: Added a component-assignment table (08 8.3.4).
- **Unphased features (CC-24)**: Added an "outside v1 (phase TBD)" list (08 8.12), and noted the v1 boundary on the HL7 row in README.
- **Mitigations relying on precision mode (RT-05)**: Defined v1 substitutes (08 8.6).
- **G1 experiment (RT-08, RT-09)**: Added non-inferiority margins and confidence-interval verdicts, prevented carryover effects with distinct defect suites, and moved Hypothesis B to G3.
- **GUI**: Defined division of responsibility—v1 product UIs are built outside Salus, while Salus owns the boundaries. Added usability and alarm standards to 07 7.1.
- **Claims registry (RT-15, RT-16, RT-21)**: Separated guarantees from goals and registered missing guarantees.
- **MVP code (CC-02, CC-03)**: Updated the example in 05 5.2 to use `Arc` and `move` captures; added async-frame rules to the Stage-1 borrow checker in 08 8.5.

**Root Causes Revealed in Round 2**: Three causes emerged, with different weights per review track.

- **RT**: Mainly from moving or generalizing rules without updating related prose, plus boundary mechanisms (RT-N01, RT-N05). Moved Hypothesis B to G3 without moving its verdict criteria (RT-N03); wrote cap-rule targets as an ID list (RT-N04); widened masking rules into conflict with reproduction (RT-N02).
- **CC**: Gate criteria appeared earlier than the phase producing their artifact—an inverted verdict timeline. Placed HU comparison in G2 (CC-N03) and evidence checks in G3 (CC-N02).
- **GU**: Existing rules (PHI sinks, threat model, channel list, usability) were not applied to boundary mechanisms newly added to v1 (operator API, reconciliation CLI, review export, alerts) (GU-N01~N04).
- All three causes are recurrences during editing of defect root cause CA-2 (failing to apply rules jointly).

**Key Changes from Round 2**

- **Applied existing rules to boundary mechanisms (RT-N01, GU-N01~N04)**
  - Added operator API/CLI to the threat model and G3/G3b security criteria.
  - Added alerts, operator API, and review export to 04 4.5.3.
  - Registered PHI blocking on the alert sink as a guarantee (CL-26).
  - Classified the CLI as a product component and applied display rules.
  - Defined review export as a declared PHI sink.
- **Documented operator boundary API and alerts (GU-N06)**: Wrote 05 5.7.
- **Separated recording from display (RT-N02, CC-N01, RT-05)**: Separated `.salrec` storage (encryption, format-preserving pseudonymization) from display (masked by default).
- **Hypothesis B criteria (RT-N03, CC-N04, CC-N05)**: Defined metrics, thresholds, authors, and re-evaluation options; moved M2 deadline to before P3 starts.
- **Cap rules (RT-N04, RT-15)**: Specified targets by property rather than ID list. Split CL-05 into memory-access errors (guarantee) and Salus-specific UB (goal, CL-25).
- **Scope of display rules (GU-N05)**: Restricted trailing-zero prohibition to medication doses; measurements preserve source precision.
- **Verdict timing (RT-03, RT-04, CC-N02, CC-N03)**: Moved HU comparison to G3b, and moved evidence profile checks and drills with sealed diagnostics enabled to G4.
- **IEC 62304 procedures (RT-13, CC-N08)**: Pulled forward to G1 ②. Leftover old references in 8.7 and 8.11 were fixed in Round 3.
- **Remaining RT items**
  - Added a coverage floor to the G2 test suite (RT-10).
  - Kept the minimal scope of M5 active during v1 (RT-17).
  - Documented the `unsafe` exception in CL-12 (RT-21).
  - Added rationale/reviewer/usage-check rules to the roadmap header (RT-22).
  - Rewrote this section (RT-25).
  - Added alert testing and drills (RT-N05).
  - Disallowed waiving High findings at G4 (RT-N06).
  - Added audit-buffer failure to alerts and hazard analysis (RT-N07).
  - Added A08·A40·OMI to M1·M2 (RT-N08).
  - Added the bytecode stage to the assignment table (RT-N09).
- **Remaining CC items**
  - Filled omissions in the assignment table (CC-N07).
  - Placed C-MOVE/C-GET SCP in P4 (CC-07).
  - Noted codec phase in the header of 04 (CC-09).
  - Added notes to the record column of 09 (CC-21, CC-26, CC-27).
- **Remaining GU items**
  - Defined alert grouping and failure handling (GU-02, GU-N07).
  - Blocked actions on audit failure (GU-N08).

**Key Changes from Round 3**

- **Alert state transitions (GU-M01)**
  - Acknowledgement applies only to occurrences up to that point; new occurrences after acknowledgement re-alert.
  - Safety-related alerts track each item via a PHI-free surrogate key and close only when all underlying items are resolved.
  - Applied in: 08 8.14, 05 5.7, CL-24, G3b ⑧.
- **Emergency action path and audit failure (GU-M02)**
  - Added an emergency action path in 05 5.7.
  - Made `audit::record` failure block both human actions and automated processing (03 3.7, CL-10, gateway example). The conflict this rule created with image ingest was fixed in Round 4.
- **Nature of this record (GU-M03)**: Corrected to state it is a pre-review; documented the status of AI reviews in 08 8.3.3.
- **Usability of reconciliation CLI (RT-M01)**: Assigned ownership to Salus and added formative evaluation with representative users to G3b (08 8.14, G3b ⑨).
- **Output allowlist (CC-M01)**: Split into operational/diagnostic outputs and product-declared business data paths (04 4.5.3, criterion 4 of 08 8.9).
- **Previously partially resolved items**
  - RT-13·CC-N08: Fixed old references in 8.7 and 8.11, and included RA/QA in G1.
  - RT-17: Fixed the M5 row in 8.13.
  - GU-N08: Fixed display rules on the long-term roadmap.
  - RT-25·GU-N09: Formalized this section and recorded revision hashes.
- **New Medium/Low findings from Round 3 (RT 6, CC 7, GU 10)**: Received by count only. Because gate rules do not make them blocking, they will be re-identified and addressed during the human review before G0.

**Revision Reviewed in Round 3 (SHA-256)**

```text
2c32f1f553d9b4dfa25e14a069012ce033c8b9923a73fc3c81b7ff147a42404c README.md
27bf0b3ab9616b3246b9f8f8f228efb0be436b8b3cc5053feea6c209970b14b7 docs/01-concept.md
9f549706a049a37dacb47582e1b1f4042f26c5fe3751bbc6ea40f74be42132ac docs/02-syntax.md
ea4410b1fa944385ac9d5fe88ae0370648f3a5f6d9dce7928188caf2854f3d7b docs/03-safety.md
26c6415b0da9d11e80e79d6ec446f85128a769fdd56359e626cd349ffd0578b7 docs/04-dual-execution.md
9010bbabd086a99bb8774e16807be7ab6de04a4e40bd5fc18916c95f996ef861 docs/05-network-hl7.md
644a92a5ab04b80420df28037e6b0eab9d93ca64711e1a029924e964db03e79a docs/06-pacs-3d.md
0d7fb06a393143fef431eb9577cf899ff3fd915a22b476c4b3f33c372c9a4472 docs/07-regulatory.md
6a141354fb3d979a47f600b335df91d6cc444b54e0d84e4593f3c2b2bcd7bba8 docs/08-roadmap.md
61b4d1d4f2b865881870857ec9da67f125cbcdec3219f502ddf5b97e5b5ff457 docs/09-conservative-review.md
c9de86f09fd46fdafd0b472676f4e39790d1f8716fe1672c4867f293d714393d spec/claims.md
2067f530fff9523a29554a05a7dfbcb1d30582e8415a651ab6508cd98c987adf spec/grammar.ebnf
99785d1cfbf0671407a14c3d9073e14003ff4a21aad3966c3fe933108d4557e7 examples/infusion_rate.sal
11b696d0fb3cd790097237b6fac583acdc7cb40c2855eccd32e94db342caa402 examples/radiology_gateway.sal
76f8868d4d27345287d5591e6fe4bf98187e4856c86695accc85c101476878c4 examples/viewer_4panel.sal
```

**Round 4 Check** (Round 3 revision; final round of AI pre-verification)

| Review | Verdict Targets | Resolved | Partially Resolved | Unresolved | New Critical/High | Factual Errors in This Section |
|---|---|---|---|---|---|---|
| Plan Red Team | RT-M01·13·17·25 | 4 | 0 | 0 | High RT-P01 | 2 |
| Document Consistency | CC-M01·N08 | 2 | 0 | 0 | High CC-L01·L02 | 1 |
| GUI Support | GU-M01·M02·M03·N08·N09 | 5 | 0 | 0 | High GU-L01~L03 | 1 |

In Round 4, Medium and Low findings were not counted.

**Round 4 Revisions (unverified before human review)**: The edits below were not checked by the AI reviewers and will be verified during the human review before G0.

- **Ingest exception (RT-P01, GU-L02)**
  - Issue: The Round 3 rule ("do not act if audit fails") blocked image ingest as well, reopening the image-loss path that 09 E1 was designed to close.
  - Fix: Exempted ingest. Images received during an audit outage are preserved in quarantine (not sent to main archive or FHIR), with audit written to a pending-audit record; once recovered, re-matching runs.
  - Applied in: 03 3.7, CL-10, item 10 of 04 4.5.3, gateway example.
- **Audit first (CC-L01)**: Ingest and auto-re-matching in the example logged audit after archiving/FHIR registration; moved audit ahead of actions that alter patient linkage.
- **Emergency action path (GU-L01)**
  - Opened detail lookup alongside it and required two-identifier matching on assignment.
  - Listed the pending-audit record as an encrypted output in 04 4.5.3.
  - Added to threat model, usability scope, and G3b tests (05 5.7, 08 8.3.3·8.6·8.11).
- **Study-level surrogate key (GU-L03)**: Changed alerts and dwell evaluation to study granularity (05 5.7, 08 8.14, G3b ⑧, example).
- **Usability responsibility in 07 (CC-L02)**: Noted the reconciliation CLI exception in two rows of 07 7.1 and in 7.6.
- **Factual errors in this section**: Corrected the description of what was disclosed to reviewers and the Round 2 root causes.

**Revision Reviewed in Round 4 (SHA-256)**

```text
3b2523d2d4ce55044cf8ac299d0ddc1eb4ad8fcf2602203da5a646554ff77651 README.md
27bf0b3ab9616b3246b9f8f8f228efb0be436b8b3cc5053feea6c209970b14b7 docs/01-concept.md
9f549706a049a37dacb47582e1b1f4042f26c5fe3751bbc6ea40f74be42132ac docs/02-syntax.md
96604b95dee450d8194d6e520766cd336e7ea9b1a54ef6d45a23d583cce5b049 docs/03-safety.md
9f96a358dbd5d16ce8625f45847808cc0ebf500da55218394ecc003abcc733b8 docs/04-dual-execution.md
971dac0c94c8909f4e8f2cfa0d58d381c9bf737624b9e18812870bb4dd6260eb docs/05-network-hl7.md
644a92a5ab04b80420df28037e6b0eab9d93ca64711e1a029924e964db03e79a docs/06-pacs-3d.md
0d7fb06a393143fef431eb9577cf899ff3fd915a22b476c4b3f33c372c9a4472 docs/07-regulatory.md
d5c2367d349612862078d1b652253f3a54b49728015beb5e100fe1b1f00a76d9 docs/08-roadmap.md
f90555136872f49c05d02cce2e1b684578221f7c0793921a80a85a205eeeb1c0 docs/09-conservative-review.md
c95d285d62fca82f6625ea2227936b8bb3782697e631775d7957aeb6a6c715a0 spec/claims.md
2067f530fff9523a29554a05a7dfbcb1d30582e8415a651ab6508cd98c987adf spec/grammar.ebnf
99785d1cfbf0671407a14c3d9073e14003ff4a21aad3966c3fe933108d4557e7 examples/infusion_rate.sal
3cd20a7ee595ac013ef397a8570cfbc36634dddea9d38fd660e57ec0fb2bd816 examples/radiology_gateway.sal
76f8868d4d27345287d5591e6fe4bf98187e4856c86695accc85c101476878c4 examples/viewer_4panel.sal
```

**Pre-verification Conclusion**

- AI pre-verification ends at Round 4.
  - All Critical and High findings from Rounds 1–3 were fixed and verified as resolved by the AI reviewers in subsequent rounds.
  - The 6 High findings from Round 4 (5 after merging duplicates) were fixed, but have not been re-checked by AI.
- Every round uncovered new High findings, mostly right where the previous round made edits.
  - Introducing new mechanisms or rules during fixes created new defects where they collided with existing rules (CA-2).
  - Therefore, further AI review rounds offer no guarantee of converging to zero.
- This plan is not yet ready to open G0.
  - Per 08 8.3.3, a human independent reviewer must re-review the entire plan before G0, checking both Round 4 edits and the Medium/Low items reported only by count in Round 3.

**Disposition of the Improvement Proposal**: Contents of the improvement proposal were moved into the plan and registry as follows:

| Improvement Proposal Content | Moved To |
|---|---|
| 8 defect root causes and principles | 08 8.0 |
| Two tracks, gates, duration caps | 08 8.3 |
| G1 preregistration | 08 8.8 |
| Research deadlines and fallbacks | 08 8.10 |
| Claims registry, executable docs, verification hardening | spec/claims.md, 08 8.5·8.6 |
| Roles, development logs, primary-source verification | 08 8.11 |
| v1 definition and scope | 08 8.12 |
| MVP completion criteria | 08 8.9 |
| Open decisions | 08 8.15 |

**Disposal of the Improvement Proposal**: On 2026-11-17, every section of the improvement proposal was checked against 08 to verify all core concepts were present (defect root causes, two tracks, gates, preregistration, research deadlines, claims registry, executable docs, hazard analysis, common-mode failures, field-failure drills, roles, primary-source verification, v1 definition, MVP criteria, limitations, and decisions). After verification, `docs/10-plan-improvement.md` was deleted. Because the repository was not yet under version control, that file is not retained; its contents reside in the locations listed above.

**Final Revision (SHA-256)**: The revision after applying Round 4 edits and updating this section. Excludes 09 itself, which holds this list. Changes after this revision and their hashes are in 9.13.

```text
3b2523d2d4ce55044cf8ac299d0ddc1eb4ad8fcf2602203da5a646554ff77651 README.md
27bf0b3ab9616b3246b9f8f8f228efb0be436b8b3cc5053feea6c209970b14b7 docs/01-concept.md
9f549706a049a37dacb47582e1b1f4042f26c5fe3751bbc6ea40f74be42132ac docs/02-syntax.md
6f187cd29b51ca52cc0172e72ef4fbdf3e0c4697fd6db027d0f99c48765e1236 docs/03-safety.md
784e79ed3f26022a56b3fbf59774ae4e3ac731983fe2a918e66553b65cba3f58 docs/04-dual-execution.md
68fdfc989614b86ea7fd9cd2848eb325f060c08e01b59443032d3516fa231473 docs/05-network-hl7.md
644a92a5ab04b80420df28037e6b0eab9d93ca64711e1a029924e964db03e79a docs/06-pacs-3d.md
ba4be3bc216b10b1c5f211930f0c715ef8dc3d123db3ee7c05dcb50b35e3ee90 docs/07-regulatory.md
b2d2b2ce10ed4a0325cd909ce8d12619e5c0910f8862b728cb07aef4e4feab8e docs/08-roadmap.md
0e9472a1db4c35f9bc573a983740f694352f5a83ac0ff346d74b5359a96fbdc4 spec/claims.md
2067f530fff9523a29554a05a7dfbcb1d30582e8415a651ab6508cd98c987adf spec/grammar.ebnf
99785d1cfbf0671407a14c3d9073e14003ff4a21aad3966c3fe933108d4557e7 examples/infusion_rate.sal
f291ee81dfeb1ea84a658ccf3b8c96d3bea75d36e19c7753dd15614b5b698b26 examples/radiology_gateway.sal
76f8868d4d27345287d5591e6fe4bf98187e4856c86695accc85c101476878c4 examples/viewer_4panel.sal
```

**Note on notation**: Location and phase references in 9.1~9.10 (e.g., "P1 research topic," "P6") reflect the time of that review. Current mappings follow 08: "P1 research topic" follows the deadlines in 08 8.10 (end of P1a, end of P1b), and "P6" refers to precision mode (P6) in 08 8.13.
## 9.13 External Review Incorporation (2026-11-17)

**Background**: An external reviewer analyzed the final revision from 9.12. The reviewer did not modify any files, and since no implementation exists yet, no compilation or execution tests were performed. Neither whether the reviewer is human or AI nor the engagement procedure is recorded; therefore, this review does not count as a pre-gate re-review under 08 8.3.3. Every finding was verified against the actual files before incorporation. (Addendum 2026-11-18: This reviewer is an external AI, as is "the same external reviewer" referenced in 9.14~9.17. The engagement procedure remains unrecorded. Because AI reviews are used only as pre-reviews (08 8.3.3), neither this review nor subsequent ones count as pre-gate re-reviews regardless of engagement procedure.)

**Revision reviewed**: Identical to the "Final Revision (SHA-256)" in 9.12.

**Findings and Incorporation**

| ID | Summary of Finding | Reviewer's Severity | Verification Result | Where Incorporated |
|---|---|---|---|---|
| X1 | Order changes, cancellations, or merges occurring after matching are not re-checked immediately before registration. There is no policy for invalidating pending jobs or correcting already-registered results | High | Confirmed. The outbox registered using the order snapshot from matching time, and automatic re-matching applied only to quarantined images | 05 5.8 (order version, re-decision, pre-external-effect check, needs-correction), example, [CL-30], 08 (P3b, M3·M4, G3b ③, 8.7, 8.14, Decision 13) |
| X2 | Archiving and outbox insertion are separate; crashing between them leaves an archived image with no registration job | High | Confirmed. The README preview and auto-re-matching path shared this structure, as did the mini-PACS (archive and index) in 06 | 05 5.8 (workflow DB, staged commits, restart recovery), example and README, 06 6.2, 04 4.5.3, [CL-29], 08 (G3b ⑪, fault list for field-failure drills) |
| X3 | Unclear whether audit at ingest authorizes subsequent registration. No contract links audit records, job IDs, and execution outcomes | Unspecified | Confirmed. The registration worker had no audit. Because [CL-10]'s scope was ambiguous, this is High under our criteria | 03 3.7, 05 5.8 (`DecisionRef` and decision authorization scope; decision/commit/start/result audits; audit outbox), [CL-10]·[CL-28], 08 G3b ⑧ |
| X4 | Unit conversion was defined as a single multiplication, yet units with different origins require an offset | Medium | Confirmed. The scale row in 03 3.5 and [CL-17] also stated only a single multiplication. Nor was the bit-exact oracle criterion defined (exact value vs. result of the specified algorithm) | 02 2.3, 03 3.5, [CL-17]·[CL-27], 08 8.11 (UCUM primary-source check) |
| X5 | Example and EBNF diverge (tuple structs). Only 2 of 38 code blocks have labels | Medium | Confirmed. Labels are a G0 condition (08 8.6) and had not yet been applied | Grammar (tuple structs), 08 8.6 (record of current state; G0 labels are a human-labeled first pass) |
| X6 | Found during verification: 33 of 38 blocks lack a `module` declaration, 20 have top-level statements, and 9 use ellipsis `{ ... }` not in the grammar. As written, most blocks fail to parse, making it impossible to satisfy both the fragment cap (20%) and G0 ⑧ / P0 exit criteria | — | High (the plan cannot pass its own gate) | 08 8.6 (block wrapping, ellipsis notation, doc header), P0 in 08 8.3.4 |

**Priorities Suggested by the Reviewer and Their Place in the Plan**

| Suggestion | Place in the Plan |
|---|---|
| Finalize open G0 decisions | Decisions to finalize or reconfirm at G0 in 08 8.15 (2, 4, 5, 6, 7, 9, 10, 12). Decision 13 is confirmed by the domain reviewer before P3b starts |
| Automate parsing of documentation code | First deliverable of P0 (item 2 of 08 8.4, 8.6). Defined how blocks are read in this pass (X6) |
| Minimal semantics verification (borrowing/cancellation/drop, purity of PHI transforms, unit conversion) | Small semantics model before P1a starts (08 8.5). Added purity check for `Phi::map` to the model. Unit conversion is checked against M1's independent oracle rather than the model (G2) |
| Medical workflow fault testing (order changes, mid-crash, audit outage) | M3 scenarios, M4 reference implementation, G3b ③·⑧·⑪ |

**Post-incorporation AI Pre-review**: A single review agent was given only the summary of external findings and the diff, without the author's judgments. Per 08 8.3.3, this is a pre-review and does not close findings.

- **Round 1**: Rated all 5 findings "partially resolved" and raised 5 new High, 9 Medium (V-14 estimated), and 2 Low findings. Most arose where new mechanisms met existing rules (ingest exception, expiration, emergency path, alert list, state table)—another recurrence of CA-2 from 9.12.

| ID | Severity | Summary | Incorporation |
|---|---|---|---|
| V-01 | High | Decision reference is consumed and cannot be reused for registration/retry, and regular audit emits the same type | Introduced dedicated `audit::decide` and `DecisionRef`. Archiving/registration follow the decision ID recorded on the job, and pre-external-effect checks verify the version |
| V-02 | High | No version check immediately before archiving or on post-restart retries | Added pre-archive check (archiving state). Workers roll back in-progress states on startup so every external effect re-runs the pre-check. Expanded G3b ③ to six points and added "restart after crashing mid-send" |
| V-03 | High | `K` represents both absolute temperature and temperature difference, making `as Cel` ambiguous | Defined `K` and `[degR]` as ratio scales. Disallowed `as` from a ratio scale to a unit with a different origin; require an explicit function stating absolute temperature |
| V-04 | High | Jobs re-decided during an audit outage moved to needs-correction and remained there after recovery | Added a dedicated awaiting-audit state; re-decide once audit recovers |
| V-05 | High | Lifetime of quarantined originals was undefined | Record matching keys on the job at ingest so re-decision does not need the original; delete the original only after archiving commits |
| V-06 | Medium | Expiration conflicts with version bumps | Apply expiration only to new matches, without excluding orders from re-decision or version bumps; retention period is set by the product |
| V-07 | Medium | Archiving/registration after an emergency decision was undefined | Added deferred decision reference (`DeferredDecisionRef`); archiving and registration follow that decision |
| V-08 | Medium | No result audit for linkage, and pre-commit audits could diverge from reality | Record result audit for each external effect; write non-decision audits to an audit outbox and dispatch after commit |
| V-09 | Medium | Missing post-restart recovery, worker error handling, prolonged-outage alerts, and dead-letter transitions | Added worker startup recovery, per-study error handling, registration-delay alerts, and dead-letter state |
| V-10 | Medium | Needs-correction was missing from safety-related alerts | Added to 05 5.7 and 08 8.14; pointed 04 to the list in 05 5.7 |
| V-11 | Medium | Correction path lacked external-effect safeguards | Correction begins with a decision audit and goes through the same stages (pre-check, restart recovery, result audit) |
| V-12 | Medium | Gaps in block-wrapping rules and inaccurate counts | Hoisted `import` to module level and defined wrapper function as `async fn` returning `Result<T>`. Fixed counts (21 top-level statements, 7 ellipses; after converting 02's `let-else` example into a function, 20 top-level statements) |
| V-13 | Medium | A08 caused re-decision storms; equivalence criteria and cap list were incomplete | Bump version only on A08s that alter matching fields. Added audit deduplication and state boundaries to equivalence rules, and added [CL-29]·[CL-30] to the cap list |
| V-14 | Medium (est.) | Jobs within one study could be registered to different patients | Allow only one decision per study |
| V-15 | Low | 9.13 did not exist yet | This section |
| V-16 | Low | Notation and cross-reference mismatches | Fixed [CL-17], 04, 05 5.0, terminology, example comments/test targets, and harness assignment in 8.3.4 |

- **Round 2 (verification)**: Rated V-01~V-16 as 11 resolved, 4 partially resolved (V-05, V-08, V-11, V-16), and 1 unresolved (V-15, as this section was not yet written). No new Critical; raised 4 new High, 4 Medium (N-06·N-08 estimated), and 5 Low. All new High findings arose where new mechanisms (original deletion, one-decision-per-study, result audit, matching keys) met existing paths.

| ID | Severity | Summary | Incorporation |
|---|---|---|---|
| N-01 | High | Deleting originals after archiving caused re-archiving during auto-correction or reassignment to fail on read | Jobs that already completed archiving only verify presence in main archive and skip re-archiving. Added an A40 auto-correction test to the example |
| N-02 | High | "One decision per study" did not specify which jobs participate in comparison | Hold if any job has a decision in progress; compare among decided jobs (including registered ones) and exclude undecided jobs |
| N-03 | High | Crashing after an external effect but before commit could leave its result audit permanently missing, and [CL-28] lacked a cap | Added start audit and commit audit, recording "outcome uncertain" on recovery. Added a cap to [CL-28] and added "order change after crash before worker recovery" to G3b ③ |
| N-04 | High | Extracting matching keys before saving the original turned key errors into ingest rejection | Write the original first. Key extraction never fails; malformed keys become a quarantine reason |
| N-05 | Medium | Missing failure handling for external effects and dwell alerts for in-progress states | On failure, revert to the prior state and audit the failure. Added in-progress dwell alert to the list in 5.7 |
| N-06 | Medium (est.) | Recovery running concurrently with ingest could skip content-conflict checks | Apply the same ingest rules when promoting orphaned originals, serialized by SOP Instance UID and content hash |
| N-07 | Medium | Workflow DB's audit outbox contains real identifiers without protection requirements | Required the same protections as pending-audit records (encryption at rest, access control, integrity) (05 5.8, 04 4.5.3) |
| N-08 | Medium (est.) | Grouped cases (one study fulfilling multiple orders) always went to needs-correction | Excluded grouped cases from v1 auto-matching; quarantine for human assignment recorded as a single decision (same patient, multiple orders) |
| N-09 | Low | 03 named the unused `audit::record_or_defer` | Updated to state that the audit outbox routes to pending-audit records |
| N-10 | Low | 02's `let-else` example failed type-checking under the block-wrapping rule | Rewrote the example as a function |
| N-11 | Low | README preview comment conflicted with original-deletion rules | Fixed the comment and wrote the original first |
| N-12 | Low | "Regardless of match result" was ambiguous | Changed to "matched, but unable to record decision audit," noting mismatches do not require a decision audit |
| N-13 | Low | Did not specify where audit deduplication occurs | Deduplicate on insertion into the audit buffer and include the record ID when sending to the hospital audit repository |

- **Round 2 revisions were not re-checked**: Incorporation of N-01~N-13 was not checked by the AI reviewer and will be verified during human review before G0. The reason for not running Round 3 is the same as in 9.12: each round surfaced new High findings right at the prior edit sites, so further AI rounds offer no guarantee of converging to zero.

**Priority Areas for Human Review**: Where newly introduced mechanisms interact with each other and with existing rules.

- Imaging gateway state table (05 5.8) and transitions: whether re-decide flags, external-effect-started markers, archive-complete markers, worker recovery, and failure rollbacks mesh across all states
- Decision/commit/start/result audits (05 5.8) alongside the ingest exception (03 3.7) and emergency action path (05 5.7)
- "One decision per study" alongside grouped cases, human study-level correction, and study-level alert grouping (05 5.7)
- Expiration/retention periods and re-decision (05 5.8, [CL-30])
- Temperature unit rules (02 2.3, 03 3.5, [CL-27]) and `med.units` display/input policy ([CL-23])
- Actual fragment ratio when wrapping all 38 doc code blocks under the block-reading rules (08 8.6)

**Remaining work**: The G0 condition in 08 8.6 (labeling existing blocks) has not yet been performed; labels will be applied against this revision now that block-reading rules are set.

**This Revision (SHA-256)**: The revision after incorporating the above changes and recording this section. Excludes 09 itself. Subsequent changes and hashes are in 9.14.

```text
8d8d91021a8d1d708fd4c699e1d4e568fb1f9040d39ab91430895d8312f1c621 README.md
27bf0b3ab9616b3246b9f8f8f228efb0be436b8b3cc5053feea6c209970b14b7 docs/01-concept.md
17db3aea2572d7430bf41139f42d6847f3b100c61d3d31bc3c48fc3e270d38e2 docs/02-syntax.md
d724b6c362969153e60ccbfe6eb4a73b5ecdd5c3e84b967c0912c1b22d8625a6 docs/03-safety.md
8706f1b84b68159b3edcee3f49e4b4285140d3412c08962dc8c0e9974e00b0d2 docs/04-dual-execution.md
577b0aad71f578ff27c8476461719fcd08f0f815884b694a8b7824a71c68e567 docs/05-network-hl7.md
d11759a21b055acd46189a5d52d3de02db4279aefbc21b45b120233f4a4298a4 docs/06-pacs-3d.md
ba4be3bc216b10b1c5f211930f0c715ef8dc3d123db3ee7c05dcb50b35e3ee90 docs/07-regulatory.md
b23f57c75fe68197711aa9604de0400c783cd7ced4419d5b952d56a7ac1d260d docs/08-roadmap.md
f323667dec8c235282fdce98468b86e368c21061b0dc2d31362e7aabc3b5a355 spec/claims.md
2930c7b028fad86caf4ac51310ea13690243ee2ca24c6c1c3865689746442823 spec/grammar.ebnf
99785d1cfbf0671407a14c3d9073e14003ff4a21aad3966c3fe933108d4557e7 examples/infusion_rate.sal
83543e08a1bfc5cefda89a52d3eb113a8bad359a4152ff00365dc22ad4637884 examples/radiology_gateway.sal
76f8868d4d27345287d5591e6fe4bf98187e4856c86695accc85c101476878c4 examples/viewer_4panel.sal
```

## 9.14 External Review Round 2 Incorporation (2026-11-17)

**Background**: The same external reviewer re-analyzed the 9.13 revision (v0.1.2). The reviewer confirmed all 14 SHA-256 hashes listed in 9.13 matched the current files and made no changes to files or Git state. X4 (conversion formula) and X5 (tuple structs) were considered resolved; for X6, reading rules were added while the checker and labels remained (still 2 of 38 blocks labeled). Four new findings are counterexamples derived from the specification and examples, not defects reproduced in an implementation. For the same reasons as in 9.13, this review does not count as a pre-gate re-review. All findings were verified against actual files before incorporation.

**Revision reviewed**: Identical to "This Revision (SHA-256)" in 9.13. The author also re-verified the same hashes before editing; all 14 matched.

**Findings and Incorporation**

| ID | Summary of Finding | Reviewer's Severity | Verification Result | Where Incorporated |
|---|---|---|---|---|
| Y1 | Jobs moved to needs-correction are excluded from study-level comparison, so before a human corrects them, another patient's image for the same study can be registered and overwrite `ImagingStudy.subject` | High | Confirmed. Comparison inspected only decided jobs (awaiting-registration, sending, registered), missing external links left by jobs moved to dead-letter or quarantine. Archiving had no study-level comparison at all, allowing another patient's image to enter main archive first. The author's small model (below) reproduced both paths | 05 5.8 (study reflection record, study-level comparison in all three transactions: decision/archive/registration, correction task and its lock, retracted studies), 05 5.7, transition table, example (matching and tests), [CL-30], 08 |
| Y2 | Lost responses were recorded as failures, assigning uncertainty only to restart recovery | High | Confirmed. The example retried transient errors and recorded other errors as failures. "Registered?" on correction items was derived from job state, potentially displaying a registration that may have succeeded as "not registered" | 05 5.3 (three-way write outcomes), 05 5.8 (three-way outcomes, uncertainty resolution and conditional versions, conditional writes, decision ID), example (result API, tests), 03 3.7, [CL-28], 08 8.11 (FHIR R4 primary source) |
| Y3 | "Start" timing in [CL-30] is ambiguous: claim commit, order-change commit, and actual request can occur in that order | Medium | Confirmed. "Will not start anew" did not specify whether "start" meant claim commit or request dispatch | 05 5.8 (definition of start, start deadline, post-start order changes), claim and limits of [CL-30], transition table R-03 |
| Y4 | Audit records that have not yet arrived are treated as not executed | Medium | Confirmed | 05 5.8 (job version and transition log, three-way execution judgment), 03 3.7, [CL-28], transition table R-04, 08 G3b ⑧ |

**Reviewer's G0 Recommendations**: Because the reviewer explicitly noted these were not finalized decisions in files, statuses in 8.15 were left unchanged. Recommendations and 8.15 status map as follows:

| Decision (8.15) | Reviewer's Recommendation | Current Status in 8.15 |
|---|---|---|
| 2·4 | Keep Rust reference implementation and single Linux x86-64 target | Matches recommendation; reconfirm at G0 |
| 9 | Adopt Git and continuously retain current revision and prior backups | Open. Two backups kept in a temporary working location (9.12 final, 9.13 revision) were wiped during this session; those two revisions remain only as hash lists in 9.12·9.13 |
| 10·12 | Keep split between external UI and Salus boundary API, and treat reconciliation CLI as a product component | Matches recommendation |
| 5 | Set duration/cost caps based on actual staffing and available budget | Format finalized only |
| 6 | Set verdict thresholds from pilot and analysis rationale | Open |
| 7 | Secure reviewer real names, roles, independence, and availability | Open (G0 condition) |

**Transition Table**: As suggested by the reviewer, counterexamples were pinned into a state × event transition table with expected outcomes ([spec/gateway-transitions.md](../spec/gateway-transitions.md)). The table covers:

- Combinations of 10 events and 11 states
- Transitions of the study reflection record
- Evaluation order
- 19 pinned counterexamples (R-01~R-19)
- 8 properties for the small model to check (P-1~P-8)

Any divergence between 05 5.8 and this table is treated as a defect. This table serves as the baseline for G3b ③·⑧·⑪, equivalence comparison with M4, and the transition-table small model newly added in 08 8.6.

**Author's Small Model (Pre-check)**: Because the reviewer reported translating comparison rules into a small model to confirm counterexamples, the author checked the revised rules the same way.

- Translated 05 5.8 rules into a Python model and exhaustively explored the state space via BFS over a small scope: one study, two jobs (header patients 1 and 2), and one order. External effect responses branch over success, failure, and uncertain (applied, not applied, delayed arrival).
- Because the author translated the document, the model can share the document's blind spots. Indeed, 4 of the 5 High findings in the AI pre-review below stemmed from rules omitted or translated differently from the document. Accordingly, 08 8.6 requires someone other than the M4 implementer to rebuild the model before P3b, translating every rule of 05 5.8 without omission. This check is not a formal test and neither closes findings nor upgrades claim statuses.
- **Retention of model files**: The model and run logs were kept in a temporary working location outside the repository, which was actually wiped once during this session. The final version was reconstructed by combining the original and edits preserved in the session transcript, verifying that it reproduces three prior results (old rules: 6,563 states and 17-step violation; small scope: 659,683 states, no violations; variant without lookup rule: 836,891 states and 9-step violation). The reconstructed model file's SHA-256 is `c223dfcb803a4ad24ec6b7be013c534b7a61909120d84a1e216bbe3f047641a3`. Intermediate revisions do not survive, so only results re-run on the final model are reported below.
- **Old rules (v0.1.2)**: Reproduced the reviewer's Y1 counterexample—another patient's image entered the same study in 17 steps at registration and 9 steps at archiving.
- **Defects found and fixed in the first revision of the new rules**: Two defects.
  - M-1: If an order changed while a job was in the dead-letter queue, reprocessing returned to linkage carrying the old-version decision. Although the next start check verified versions so it would not start with the old version, invariant P-5 broke and left a hole in the transition table. Fixed by having the reprocess transaction check the version and return to awaiting-ingest if changed (R-05).
  - M-2: Combining "skip write if content is identical" with a server skipping no-op updates left the version unchanged, allowing a delayed request from an earlier decision to pass the version condition. If an order changed between two human corrections, the first correction (retraction) overwrote the second. Fixed by embedding the decision ID in FHIR writes so writes from different decisions always create a new version (R-06). Initially found via an A40 auto-correction path, which was harmless because both referred to the same person.
- **Fixes on the model side**: Three fixes without changing the design.
  - Exempted delayed arrival during a correction task of a request started before the task opened from P-1, since the correction item displays that request as "may have been applied" for the human to decide. Requests started during the task are not exempt, so the old-rule counterexample is still caught.
  - Evaluated P-2 at linkage (state and surviving patient) granularity rather than decision ID.
  - Allowed accepting instances on task close for retraction decisions as well; the document already stated this, but the model had omitted it.
- **Second check after incorporating AI pre-review**: Added rules incorporating the Z findings below—attribute coercion, preserving human-assigned linkage, task close conditions, main-archive lookup, FHIR lookup using conditional versions, and not sending flagged jobs to dead-letter. This uncovered one more defect:
  - M-3: Sending the same decision twice with the same conditional version made the two attempts indistinguishable by content alone. If the second attempt was confirmed failed and cleared the record of the first attempt (which could still arrive late), subsequent lookup wrongly finalized the FHIR record. Fixed by tracking each attempt separately and clearing only the attempt confirmed failed (05 5.8, R-17). No variant reproducing this defect was kept in the final model.
  - Adding attempt records made the model unbounded, so the count of uncertain FHIR responses was bounded (corresponding to the real system's retry limit): 1 for large scopes, 2 for small scopes. All paths that caught violations (M-2, M-3, Z-08) required only a single uncertain response.
- **Re-verifying the role of decision ID (P-8)**: Removing decision ID from the final model produced no P-1~P-5 violations, because the attempt and conditional-version records added later (Z-08) caught the delayed prior correction as "may have been applied."
  - However, once that prior correction (retraction) landed late and was queried, the record finalized as retracted and closed the correction task—contradicting the human's final decision (keep as P1) in 24 steps.
  - P-1~P-5 cannot catch this defect. Added P-8 (when a correction task closes, the FHIR record matches the correction decision's outcome) to the transition table and to the close condition in 05 5.8. With decision IDs present, this holds unconditionally (table below).
  - P-8 was checked without altering the model file, via a separate wrapper script adding only the check (SHA-256: `965b1e07ac100f78a2f281459417c00ade8dd435787c3a3c4640019a97eabce4`).
  - The initial P-8 wrongly flagged retraction when nothing existed externally (job simply ends, FHIR confirmed absent). Fixed to accept that case; the model already behaved this way, and the missing rule was added to 05 5.8 and transition table ⑪.
- **Final Results**

Every scope includes two jobs (header patients 1 and 2) and one study. "Human correction" means a decision made by a human in a correction task (change target, retract). P-1~P-5 were run via the model file and P-8 via the separate check script over the same scopes. Capped scopes explored only up to that state count. Durations are single-run timings on this machine.

| Scope | States | P-1~P-5 | P-8 | Time |
|---|---|---|---|---|
| Old rules (v0.1.2), 1 order change | 6,143 | P-1 violation (archive 9 steps, register 17 steps) | N/A | Not timed |
| 1 order change, 1 human correction, 1 delayed request, 2 uncertain FHIR | 659,683 | No violations | No violations | Not timed |
| 1 order change, 1 restart, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 9,000,001 (hit cap) | No violations | No violations | 262 s |
| 2 order changes, 1 restart, 1 human correction, 1 delayed request, 1 uncertain FHIR | 5,868,183 | No violations | No violations | 164 s |
| 1 order change, 1 human correction, 2 delayed requests, 2 uncertain FHIR | 1,444,924 | No violations | No violations | 41 s |
| 1 order change, 1 A40, 1 restart, 1 human correction, 1 delayed request, 1 uncertain FHIR | 9,000,000 (hit cap) | No violations | No violations | 258 s |
| 2 order changes, 2 human corrections, 1 delayed request, 1 uncertain FHIR | 6,358,606 | No violations | No violations | 172 s |

- **Capped scopes**: Two scopes in the table (combining restart + dead-letter, and including A40) stopped at the 9,000,000-state cap and are not exhaustive. Because BFS explores shortest paths first, all shorter paths up to that state count were checked, but longer paths cannot be guaranteed violation-free. The person rebuilding the model (08 8.6) will run these two scopes uncapped.
- **Ablation variants (removing one rule at a time)**: Re-ran with each rule removed to verify the model was not vacuous.

| Removed Rule | Scope | States | Result | Matching Counterexample |
|---|---|---|---|---|
| Correction task lock | 1 order change, 1 restart, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 5,729,903 | P-4 (10 steps) | — |
| Comparison with study reflection record | 1 order change, 1 restart, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 9,000,000 (hit cap) | P-1 (10 steps) | Y1, R-01 |
| Distinction between uncertain and failure | 1 order change, 1 restart, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 1,983,589 | P-2 (5 steps); P-2 (5 steps); P-2 (8 steps); P-2 (8 steps) | Y2, R-02 |
| Version condition on FHIR writes | 1 order change, 1 restart, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 9,000,000 (hit cap) | P-1 (15 steps); P-2 (15 steps); P-1 (18 steps) | — |
| Version check on reprocessing | 1 order change, 1 restart, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 9,000,001 (hit cap) | P-5 (7 steps) | M-1, R-05 |
| Conditional version on lookup | 1 order change, 1 restart, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 9,000,000 (hit cap) | P-2 (9 steps) | Z-08, R-16 |
| Decision ID on FHIR writes | 2 order changes, 2 human corrections, 1 delayed request, 1 uncertain FHIR | 6,014,831 | P-1~P-5: no violations. P-8 violation (24 steps) | M-2, R-06 |

**Post-incorporation AI Pre-review**: A single review agent was given only the summary of external findings, modified files, and a copy of the pre-edit revision, without the author's judgments or model results. Per 08 8.3.3, this is a pre-review and does not close findings.

- **Verdict on external findings**: Y1·Y3·Y4 resolved; Y2 partially resolved. Y2 had two issues: resolving uncertainty via lookup pruned too many possible states (Z-08), and "accept" on task close was omitted from uncertainty-resolution methods (Z-03). For Y4, the reviewer noted that uncertainty resolved by a correction's conditional write cannot tell from audit whether it had once been applied; accordingly, "whether executed" in 05 5.8 was narrowed to whether the decision was reflected, with that limitation stated.
- **New findings**: 15 findings (5 High, 9 Medium, 1 Low). Most arose where newly introduced mechanisms met existing rules (correction tasks vs. comparison rules/original lifetime/FHIR records, retry after version conflict, emergency path)—the third recurrence of CA-2 from 9.12. Incorporated 14 of 15 (all except Z-13).

| ID | Severity | Summary | Incorporation |
|---|---|---|---|
| Z-01 | High | If jobs following a correction decision also pass through comparison Stage 2 (study reflection record), target reassignment deadlocks against the old link. The model checks only safety properties and misses this | Specified that jobs following a correction decision skip Stage 2 (05 5.8, transition table §4). Added liveness property P-6 to the transition table and 08 8.6 (R-11) |
| Z-02 | High | Because main-archive linkage used header patient, images reassigned by a human to a different patient entered PACS under the header patient | Added attribute coercion on archive (`Original Attributes Sequence`). If a method cannot be settled, v1 does not archive and routes to review export instead; confirmed by domain reviewer (05 5.8, 08 8.11, Decision 13, R-19) |
| Z-03 | High | Closing a task could accept "may have been applied" instances without verification and delete originals, losing acknowledged images | Delete originals only after main-archive reflection is confirmed or a human discards them. Resolve main-archive uncertainty before closing via re-archive, lookup, or human PACS check (05 5.8, [CL-29], transition table P-7, R-12) |
| Z-04 | High (partly est.) | If a client re-reads and merges after a version conflict, blocking delayed requests breaks down. Also lacked a single-process precondition | On version conflict, do not rewrite; end in failure and restart from the start check. Result API applies only if the job version from start time is unchanged. Documented the single-process-per-workflow-DB precondition (05 5.8, [CL-29]·[CL-30], R-13) |
| Z-05 | High | "Done" in close conditions was undefined, and closing was specified to overwrite the FHIR record with the correction decision's value (differing from the model) | Defined "done" strictly as success or discard. The closing transaction does not alter the FHIR record, and discard does not erase external linkage records (05 5.8, R-14) |
| Z-06 | Medium | Unspecified what retraction and keep write when the initial registration is uncertain, or when conditional create returns an existing resource | Retraction conditionally creates an `entered-in-error` resource to claim the slot. Conditional create returning an existing resource is treated as a version conflict (05 5.8, 08 8.11, R-15) |
| Z-07 | Medium | No post-decision state defined for "keep" | Keep is a correction re-linking to the current linkage (new decision ID, same stages, ends in registered; 05 5.8, transition table ⑪) |
| Z-08 | Medium | Resolving uncertainty via lookup collapsed possible states to "only what was sent," missing another attempt sent with the same conditional version | Record conditional version per attempt, and after lookup retain attempts whose conditional version matches the current version (05 5.8, transition table §3, R-16). Removing this rule in the model produces a violation (table above) |
| Z-09 | Medium | Re-decision always matched by header, so human-corrected studies re-entered correction tasks on every version bump | Store human-assigned linkage on the job and use it as the basis for re-decision (05 5.8, example, R-18). The proposal to use study reflection records instead of start markers to trigger needs-correction, and A08 policy for secondary-identifier changes, are left to the domain reviewer in Decision 13 |
| Z-10 | Medium | During an audit outage, emergency images for a study with an open correction task could not be handled | Allowed the emergency action path to perform study-level correction via deferred decision references (when enabled by product); if disabled, surface immediately and escalate alert. Emergency assignment also passes study-level comparison (05 5.7·5.8, transition table) |
| Z-11 | Medium | No way to handle images arriving again with the same Study Instance UID after retraction, leaving originals indefinitely | Handled via human study-level correction; whether to revive or create a new resource will be decided from FHIR R4/IHE primary sources before P3b (05 5.8, 08 8.11, Decision 13). Originals are surfaced by dwell alerts |
| Z-12 | Medium | Blank cells and mismatches in the transition table (needs-correction × task close, retraction batch success, pre-registration wait, flagged jobs vs. dead-letter, opening correction, keep path) | Filled all cells and aligned with 05. Flagged jobs are not sent to dead-letter (transition table ⑩·⑪·⑭·⑮, 05 5.8) |
| Z-13 | Medium | 08 8.6 points to 9.14, which did not exist yet | This section |
| Z-14 | Medium | Definition of linkage varied by location (main-archive linkage, grouped assignment version, unlinking order, batch decision ID, record retention) | Defined main-archive linkage as the archiving decision's linkage, grouped assignment as recording version per order, unlinking as `(no order, patient)`, and batch decision ID as the latest. Study reflection records share the order ledger's retention period, and orders are not expired while jobs tied to a task are waiting (05 5.8) |
| Z-15 | Low | Timing for finalizing failure lists, authorization scope in 03, wording of R-02, alert granularity, and post-write read errors varied across docs | Aligned timing to P3 for FHIR and P3b for main archive. Added job version to 03 and fixed R-02. Additional images for the same study after acknowledgement re-alert. Any error after sending a write—even a read error—is uncertain (05 5.3·5.7, 03 3.7, 08 8.11) |

**Unverified Items**

- Incorporation of the Z findings above was not re-checked by the AI reviewer. The reason for skipping Round 3 is the same as in 9.12·9.13: each round surfaced new High findings at the prior edit sites, offering no guarantee of converging to zero—indeed, editing the model itself turned up one more defect (M-3).
- Not covered by the small model: liveness (P-6), original lifetime (P-7), multiple processes, audit repository judgment (R-04), start-deadline timing, audit outages and emergency paths, grouped assignment, expiration, and real FHIR server conditional-write behavior. The model assumed conditional-write and decision-ID semantics, which must be verified against the FHIR R4 primary source and a real server (08 8.11).
- Attribute coercion, preserving human-assigned linkage, and emergency-path correction are newly introduced rules whose fit with clinical workflows must be confirmed by the domain reviewer (Decision 13).

**Priority Areas for Human Review**

- Correction tasks (05 5.8): Stage 1 comparison, close conditions (including P-8 check), accepted instances, invalidation cases, retracted studies, retracting jobs that left nothing externally, emergency-path correction
- Three-way outcomes and uncertainty resolution (05 5.3·5.8): which responses count as failures, recording attempts and conditional versions, lookup, placement of decision ID
- Attribute coercion on archive and original lifetime (05 5.8, [CL-29])
- Start deadline and single-process precondition (05 5.8, [CL-30])
- Execution-status judgment (05 5.8): argument for confirming "not applied" via job versions and transition logs, and its limits
- Cell-by-cell alignment of the transition table with 05 5.8 prose and absence of blank cells

**Remaining Work**

- The remaining item from 9.13 (labeling existing blocks) stays open.
- Added to Decision 13 verification items: attribute coercion, preserving human-assigned linkage, re-decision after A08 altering secondary identifiers, re-registration of retracted studies, and needs-correction criteria (08 8.15).
- Because prior revision backups were wiped, from now on pre-edit revisions can only be recovered via version control. Introduce version control (Decision 9, G0 condition ⑥) before the next edit.

**This Revision (SHA-256)**: The revision after incorporating the above changes and recording this section. Excludes 09 itself. This revision is the initial Git commit (`0a49604`). Subsequent changes are in 9.15. Model results in this section were obtained under the check omission discovered in 9.15.

```text
143cf8752d2449f05b80283d14b395fae197d10b31d01eaf57c210cb5551a912 README.md
27bf0b3ab9616b3246b9f8f8f228efb0be436b8b3cc5053feea6c209970b14b7 docs/01-concept.md
17db3aea2572d7430bf41139f42d6847f3b100c61d3d31bc3c48fc3e270d38e2 docs/02-syntax.md
caf1053670cfe7cd28186964753636388093aa01c15613b8d8302f2e3cd51797 docs/03-safety.md
73ab7004c87874cf6b5ca9cddbce77a090a9ef5765fa5055b615926b99175f80 docs/04-dual-execution.md
5bb97ff308c4ceefb5d590c36e92a4f4dcf1a4ea2252fb04ea685f0c9786f7a6 docs/05-network-hl7.md
d11759a21b055acd46189a5d52d3de02db4279aefbc21b45b120233f4a4298a4 docs/06-pacs-3d.md
ba4be3bc216b10b1c5f211930f0c715ef8dc3d123db3ee7c05dcb50b35e3ee90 docs/07-regulatory.md
19eb7e0486b213210c090c9a99f36fa055dda44f42ef29ec5a1bf42ab9bfb519 docs/08-roadmap.md
de7a2964a76a85c550d36c01aa53a88603a832d6bc0286a3cc2b4f0a741e85ed spec/claims.md
5aa68b73e7f53f3138af2390debcccfaab1c3b058c6345c938880c79b4e31106 spec/gateway-transitions.md
2930c7b028fad86caf4ac51310ea13690243ee2ca24c6c1c3865689746442823 spec/grammar.ebnf
99785d1cfbf0671407a14c3d9073e14003ff4a21aad3966c3fe933108d4557e7 examples/infusion_rate.sal
e13a91091829122b5c843c5520976f70754d932ab5b366fb6ec81ffa9c66ba93 examples/radiology_gateway.sal
76f8868d4d27345287d5591e6fe4bf98187e4856c86695accc85c101476878c4 examples/viewer_4panel.sal
```

## 9.15 External Review Round 3 Incorporation (2026-11-17)

**Background**: The same external reviewer re-analyzed the 9.14 revision and the pre-check model running at that time. When the reviewer inspected it, 9.14 was not yet written to disk and Git was not yet initialized. The reviewer modified neither repository files nor running jobs. All three findings are omissions in the verification model and examples, not defects reproduced in an implementation. For the same reasons as in 9.13, this review does not count as a pre-gate re-review. All findings were verified against actual files and the model before incorporation.

**Revision reviewed**: Identical to "This Revision (SHA-256)" in 9.14. Before editing, all 15 hashes were re-verified against the current files. That revision, together with the model and raw outputs, was recorded as the initial Git commit (`0a49604`) before making edits (below).

**Introduced version control first**: The reviewer advised persistently archiving the model, run scripts, and raw outputs before the next edit—matching "Remaining Work" in 9.14. Accordingly, the repository was initialized as a local Git repository, committing the 9.14 revision along with its model and raw outputs in `review/gateway-model/` as the first commit. No remote repository was created; remote hosting, protection rules, and commit signing will be decided at G0 (08 8.11, Decision 9 in 8.15). The model, run scripts, and raw outputs for this section live in the same directory.

**Findings and Incorporation**

| ID | Summary of Finding | Reviewer's Severity | Verification Result | Where Incorporated |
|---|---|---|---|---|
| W1 | The model misses main-archive patient-linkage mismatches. After 12 steps (`arrive0-h1 → decide-link → claimA → sendA-U-inflight → resA-U → order->2 → decide-mismatch → human-Y2 → claimA → landA → sendA-S → resA-S`), the record says "confirmed archived as P2" while the actual archive holds P1, yet the check reports no violation. Three causes: a new start overwrites the recorded patient; archiving ignores content differences when the same instance exists; P-2 checks only presence | High | Confirmed. Reproduced the exact 12 steps on the 9.14 model (commit `0a49604`) via `replay.py`. All three causes are valid, plus a fourth: **a gap in the document itself.** Because of attribute coercion introduced in 9.14, archiving the same instance under a human-assigned patient differs byte-for-byte from earlier auto-archiving, yet 05 5.8 did not specify what happens when the same SOP Instance UID already exists in main archive with different content (only ingest had a rule). The model's omission masked this gap | 05 5.8 (non-overwriting main-archive writes and archive content conflict, content-level study reflection record, confirmed-present jobs check presence only, conditions for confirming "absent," original lifetime), transition table (E3, ⑤, ⑯, §3, R-20, P-2), conditions of [CL-29]·[CL-30], example (archiving), model |
| W2 | Human-assigned grouped cases trip over the original header upon re-decision: `reconcile()` in the example rejects via `multiple_requests()` before checking human-assigned linkage, and later restores only the patient | Medium | Confirmed. Incorporating Z-09 in 9.14 restored only the patient. For the same reason, images handled by a human due to malformed matching keys, missing accession numbers, or missing patient IDs would re-trigger the same quarantine reason after a version bump | 05 5.8 (human-assigned linkage records both order set and patient; re-decision ignores header matching keys), transition table §4, example (`reconcile_human`, order set, test `group_assignment_survives_order_change`), R-21 |
| W3 | Run results must distinguish exhaustive completion from cap termination. The prior four results were under W1's check omission; P-6 and P-7 are not checked by the model; reproducing prior numbers on a reconstructed model does not prove it is the same model | Unspecified | Confirmed. Although 9.14's table marked the two capped scopes, all "no violations" entries were under W1's check. The point about the reconstructed model is also valid | Result table in this section (distinguishing exhaustive vs. capped, remaining queue, exhaustive search of sub-scopes split from capped scopes), 08 8.6 (result reporting, check-weakening variants, artifact retention), model (P-7, P-6 deadlock check), `review/gateway-model/README.md` |

**Additional Findings Discovered by the Author During Verification**

| ID | Description | Incorporation |
|---|---|---|
| A-1 | The path added for Z-03 in 9.14 ("human checks institutional PACS to confirm absence") does not stop a delayed archive write from arriving later. DICOM C-STORE has no conditional write like FHIR's version condition. If a delayed write fills the empty slot after confirmation, the record says "absent" while main archive holds an image—possibly under the pre-correction patient. Treated as High severity | Confirm "absent" only when no write can still land late. In-process local writes satisfy this once the call returns; for remote archives, neither lookup nor human confirmation confirms absence, so the task stays open and surfaces via dwell alerts. Whether v1's main archive is local or remote is decided in Decision 13 (05 5.8, transition table §3, 08 8.15). In the model, "absent" is confirmed only when no delayed requests remain in flight |
| A-2 | Retracting a job that left nothing externally ends the job (9.14), but the document did not state what happens to its original; the 9.14 model did not model originals | Record that instance as discarded in the retraction decision record and delete the original. Before decision, the correction UI displays such jobs as "discarded" (05 5.8, transition table ⑪). Policy confirmed by domain reviewer in Decision 13 |
| A-3 | Images with malformed Study Instance UIDs cannot be grouped by study, yet it was unspecified whether humans may assign them | Disallowed for assignment in v1; only review export and discard are permitted (05 5.8) |
| A-5 | The first run of the fixed model (below) found a deadlock at 15 steps in the 2-human-corrections scope: a retraction FHIR write becomes uncertain, an order change invalidates that decision, and the human retracts again; because the job has nothing in main archive, it terminates as "left nothing externally," leaving no job to carry a FHIR write to resolve the uncertainty and preventing the task from closing. 9.14's "left nothing externally" checked only main archive and ignored FHIR. The 9.14 model had the same rule, hidden because it did not check deadlocks. Does not violate safety properties, but prevents correction from finishing; rated Medium | Added "and the study's FHIR record is confirmed absent" to "left nothing externally." Otherwise, even jobs with nothing in main archive join the retraction batch to carry the FHIR retraction and end in discard on success (05 5.8, transition table ⑪·sending, R-22). Added the rule to the model and verified that removing it (`noa5`) reproduces the deadlock |
| A-4 | The first version of the `overwrite` variant (meant to reproduce 9.14 behavior) also erased "absent" from the record, differing from the 9.14 revision | Fixed to preserve "may be absent" and overwrite only the patient, matching 9.14. Model-side bug only; design unchanged |

**Changes Made to the Model**: Only changes relative to the 9.14 revision (commit `0a49604`) are listed. FHIR rules are unchanged.

- Changed main-archive study reflection records to a set of possible states (like FHIR), distinguished by content (patient embedded in header). The document already said "record all possible states," whereas the 9.14 model collapsed it to a single value. Starting an archive only adds to the set.
- Main archive does not overwrite an existing instance: if different content exists, it returns an archive content conflict (whose response can also be lost). On receiving a conflict, the record is confirmed to the existing content and the job is held; if the job followed a correction decision, that decision is invalidated.
- Jobs confirmed present in main archive only check presence.
- Lookup confirms existing content if present, and confirms "absent" only when no delayed requests remain in flight (A-1).
- Strengthened P-2 to "actual external state and outcomes of any requests that may still land late are always among the record's possible states," checking both presence and content for main archive (9.14's P-2 was the special case of confirmed-presence only).
- Merged P-8 into the main model (it was a separate check script in 9.14).
- Added checks for P-7 (original lifetime) and P-6a (deadlock where a correction decision remains valid, the system has no further actions, yet the task is not closed). P-6a is a subset of P-6 and does not detect infinite loops.
- Unless the study's FHIR record is confirmed absent, retraction decisions include even jobs with nothing in main archive in the retraction batch (A-5); such jobs end in discard on retraction success.
- Recorded remaining queue size whenever stopping at the state cap.
- Added `replay.py` to reproduce the external review's trace.

**Reproduction of the W1 Trace**

| Model | Result |
|---|---|
| 9.14 revision (commit `0a49604`) | No violations across all 12 steps. Final state: record says confirmed archived with P2 content; actual archive holds P1 content |
| This section's model | Step 11 (`sendA-S`) is not permitted: because the same instance already exists with P1 content, it transitions to archive content conflict (`sendA-conflict`). The record is confirmed to P1 content, the correction decision is invalidated, and the task waits for a human again. No violations |
| Variant of this section's model restoring 9.14 behavior (start overwrites, ignores conflict, ignores confirmed-present) | P-2 violation at step 9 (start of correction decision), the exact step where the delayed P1 content is erased from the record |

**Two Runs Were Performed**: First ran the model without A-5 (commit `307f8f6`, raw outputs in `review/gateway-model/run-9.15-pre/`), which surfaced the A-5 deadlock in the 2-human-corrections scope; all other scopes and variants matched the results below. Re-ran everything with A-5 fixed; the tables below report the re-run (`run-9.15/`).

**Run Results**: Scope names match 9.14. "Capped" means stopped at 9,000,000 states: "No violations" there reflects BFS up to that state count without checking longer paths. Therefore, the two capped scopes (restart + dead-letter, and A40 + restart) were split into sub-scopes dropping one event each and run exhaustively. (Correction in 9.16: exhaustive search of sub-scopes covers only those sub-scopes, not event combinations omitted from the parent scope—such as restart and dead-letter occurring together.)

| Scope | States | Search | Result | Time |
|---|---|---|---|---|
| Old rules (v0.1.2), 1 order change | 6,143 | Exhaustive | P-1 (9 steps); P-1 (17 steps) | 1 s |
| 1 order change, 1 human correction, 1 delayed request, 2 uncertain FHIR | 654,545 | Exhaustive | No violations | 18 s |
| 1 order change, 1 restart, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 9,000,004 | Capped (393,983 left in queue) | No violations | 398 s |
| 1 order change, 1 restart, 1 human correction, 1 delayed request, 1 uncertain FHIR | 1,166,353 | Exhaustive | No violations | 39 s |
| 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 2,921,089 | Exhaustive | No violations | 90 s |
| 2 order changes, 1 restart, 1 human correction, 1 delayed request, 1 uncertain FHIR | 5,823,523 | Exhaustive | No violations | 208 s |
| 1 order change, 1 human correction, 2 delayed requests, 2 uncertain FHIR | 1,383,297 | Exhaustive | No violations | 47 s |
| 1 order change, 1 A40, 1 restart, 1 human correction, 1 delayed request, 1 uncertain FHIR | 9,000,002 | Capped (222,621 left in queue) | No violations | 621 s |
| 1 order change, 1 A40, 1 human correction, 1 delayed request, 1 uncertain FHIR | 3,098,844 | Exhaustive | No violations | 109 s |
| 2 order changes, 2 human corrections, 1 delayed request, 1 uncertain FHIR | 6,961,417 | Exhaustive | No violations | 243 s |

**Ablation Variants (Removing One Rule or Check at a Time)**: Run to verify the model and checks are not vacuous. Scope: "1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR," except for decision ID and A-5, which were run on "2 order changes, 2 human corrections, 1 delayed request, 1 uncertain FHIR."

| Removed Rule | States | Search | Result | Matching Counterexample |
|---|---|---|---|---|
| Correction task lock | 1,790,650 | Exhaustive | P-4 (10 steps); P-6a (10 steps) | — |
| Comparison with study reflection record | 3,551,436 | Exhaustive | P-1 (10 steps) | Y1, R-01 |
| Distinction between uncertain and failure | 96,926 | Exhaustive | P-2 (5 steps); P-2 (5 steps); P-2 (8 steps); P-2 (8 steps) | Y2, R-02 |
| Version condition on FHIR writes | 2,945,591 | Exhaustive | P-1 (15 steps); P-2 (15 steps); P-1 (18 steps) | — |
| Version check on reprocessing | 2,905,141 | Exhaustive | P-5 (7 steps) | M-1, R-05 |
| Conditional version on lookup | 3,253,798 | Exhaustive | P-2 (9 steps) | Z-08, R-16 |
| Main-archive content conflict (ignoring content as in 9.14) | 2,892,701 | Exhaustive | P-2 (11 steps) | W1, R-20 |
| Start does not overwrite record (overwriting as in 9.14) | 2,328,317 | Exhaustive | P-2 (9 steps); P-2 (9 steps) | W1, R-20 |
| Comparison exemption for correction decisions | 1,790,191 | Exhaustive | P-6a (10 steps) | Z-01, R-11 |
| Decision ID on FHIR writes | 6,613,704 | Exhaustive | P-6a (23 steps); P-8 (24 steps) | M-2, R-06 |
| Retraction carries FHIR uncertainty | 7,008,971 | Exhaustive | P-6a (15 steps) | A-5, R-22 |

**No AI Pre-review Was Run**: Unlike 9.12~9.14, no AI review agent pre-review was run after incorporation.

- Those pre-reviews surfaced new High findings at prior edit sites every round and did not converge to zero.
- The same external reviewer is already playing that role across rounds.
- What remains is human review (08 8.3.3).

Accordingly, no one other than the author and the model has verified this section's edits; in particular, W2's incorporation (re-decision of human-assigned linkage) was not checked by the model because the model has only a single order.

**Unverified Items**

- Remainder of P-6: absence of infinite loops (e.g., whether a cycle of archive content conflict → human re-decision → decision invalidation terminates)
- Grouped assignment, unlinking, and multiple orders (W2); the model has only one order
- How late a delayed write to a remote archive can actually arrive, and whether v1's main archive is local or remote (A-1, Decision 13)
- Whether the main archive actually guarantees non-overwriting writes (to be determined in P3b)
- Items listed under "Unverified Items" in 9.14 (audit repository judgment, start-deadline timing, audit outages and emergency paths, expiration, real FHIR server behavior)

**Priority Areas for Human Review**

- Handling of archive content conflicts (05 5.8, transition table ⑯): whether invalidating the correction decision and waiting for a human again fits clinical workflows, and whether such loops terminate
- Conditions for confirming "absent" and remote archives (A-1, Decision 13)
- Re-decision of human-assigned linkage (05 5.8, transition table §4, example `reconcile_human`)
- Treating retraction of jobs that left nothing externally as discard, and jobs that only carry FHIR retraction (A-2, A-5)
- "Priority Areas for Human Review" from 9.14

**Remaining Work**

- The remaining item from 9.13 (labeling existing blocks) stays open.
- Added to Decision 13 verification items: location of v1 main archive (local vs. remote) and treating retraction of jobs that left nothing externally as discard (08 8.15).
- Remote repository and protection rules (Decision 9)

**This Revision (SHA-256)**: The revision after incorporating the above changes and recording this section. Excludes 09 itself. This revision is the commit containing this section (`ce023fc`), also verifiable in Git history. Subsequent changes are in 9.16.

```text
62be8767f48968d117942f412ba4097885a2d6ca309dfe28b94336f9cbe432ac README.md
27bf0b3ab9616b3246b9f8f8f228efb0be436b8b3cc5053feea6c209970b14b7 docs/01-concept.md
17db3aea2572d7430bf41139f42d6847f3b100c61d3d31bc3c48fc3e270d38e2 docs/02-syntax.md
caf1053670cfe7cd28186964753636388093aa01c15613b8d8302f2e3cd51797 docs/03-safety.md
73ab7004c87874cf6b5ca9cddbce77a090a9ef5765fa5055b615926b99175f80 docs/04-dual-execution.md
545bb958199cf22ba3a5a677555ddd31b4f4a050fad87cdae92929e0017c4a56 docs/05-network-hl7.md
d11759a21b055acd46189a5d52d3de02db4279aefbc21b45b120233f4a4298a4 docs/06-pacs-3d.md
ba4be3bc216b10b1c5f211930f0c715ef8dc3d123db3ee7c05dcb50b35e3ee90 docs/07-regulatory.md
0991f50b7bd4e5accc74b905a4b6d2f53bc5d45ab17d8ae65909cb365b222a52 docs/08-roadmap.md
fa58890f91048b536239a674a4c72337553b37fda5ee20b65e60bb3320662e3d spec/claims.md
2f4b46f8b0ce6de358f806d5ef0f9d51b78935ac47abcc9386da36bb83e1e6c9 spec/gateway-transitions.md
2930c7b028fad86caf4ac51310ea13690243ee2ca24c6c1c3865689746442823 spec/grammar.ebnf
99785d1cfbf0671407a14c3d9073e14003ff4a21aad3966c3fe933108d4557e7 examples/infusion_rate.sal
cdfba55f916821e54567cf144d92718f7b73b43b3a89eebff01040b1471a74fd examples/radiology_gateway.sal
76f8868d4d27345287d5591e6fe4bf98187e4856c86695accc85c101476878c4 examples/viewer_4panel.sal
4cbaaedf09beeb0c827e852d5da9b1d00b289035b80e0dd9efd30cc0f4c0704a review/gateway-model/gwmodel.py
16d434dc4d0848387b0d51e21d0c53278eb4707d688816d3e846805ba08aba9c review/gateway-model/replay.py
8bfa8a22ad6ef5fa15af8465ca067366f7f95c24f02baa7a5fa109ce80ce62c9 review/gateway-model/run-9.15.sh
```

## 9.16 External Review Round 4 Incorporation (2026-11-17)

**Background**: The same external reviewer re-analyzed the 9.15 revision (commit `ce023fc`). The reviewer verified:

- Three commits, all 18 hashes from 9.15, and a clean working tree
- W1 handled as a content conflict at step 11
- A-5 path closing the task after retry
- Re-running one small scope exhaustively matched the record (654,545 states, no violations)

Two new findings are counterexamples derived from the specification and examples, not defects reproduced in an implementation. The reviewer also requested correcting the summary aggregation wording. No files were modified. For the same reasons as in 9.13, this review does not count as a pre-gate re-review. All findings were verified against actual files and the model before incorporation.

**Revision reviewed**: Commit `ce023fc`, matching "This Revision (SHA-256)" in 9.15.

**Findings and Incorporation**

| ID | Summary of Finding | Reviewer's Severity | Verification Result | Where Incorporated |
|---|---|---|---|---|
| V1 | An unknown archived object can stand in for a received original: even when the main archive's hash matches nothing the gateway ever sent, it is marked "confirmed present." Thus, if another image with the same UID exists, content conflict → human reassignment → presence check succeeds → received original is deleted, causing a linkage decision to discard the received image. P-7 only checks whether *something* is in the archive | High | Confirmed. The 9.15 model did not include the case where content the gateway never sent exists in main archive. Added an event for another system writing an object with the same UID, plus strengthened P-7 to require content derived from the original. Running with existing rules produced a P-7 violation at step 10 (below)—and on that path the job even reached awaiting-registration, risking **FHIR registration pointing to a different object** in addition to the harm noted by the reviewer | 05 5.8 (unknown archived content, "unarchivable" state, original lifetime, presence check comparing hash, lookup), transition table (⑤, ⑪, ⑯, §3, §4, unarchivable row, R-23, P-7·P-8), [CL-29], example (`ensure_same`, test `unknown_archived_object_keeps_original`), model |
| V2 | Registration paths for grouped assignment and unlinking assume a single order: `register()` uses `batch.order()`, a single accession number, and a single procedure code. The grouped test checks only the first accession number's patient | Medium | Confirmed. 9.15 updated matching to an order set but left registration unchanged | 05 5.8 (registration payload: 0, 1, or multiple orders), example (order set and retraction branch in `register`, checking both orders in grouped test, unlink test `release_registers_without_accession`), transition table (strengthened R-21, R-24) |
| V3 | Summary counts must be corrected: raw outputs contain 9 new-rule runs (7 exhaustive, 2 capped) and 1 old-rule run with counterexamples. Exhaustive completion of sub-scopes does not verify event combinations omitted from parent scopes | Unspecified | Confirmed. The author's report after 9.15 said "all 10 base scopes had no violations, 8 exhaustive," when actually it was 1 old-rule run (counterexample) and 9 new-rule runs (7 exhaustive, 2 capped). Saying "split into sub-scopes and ran exhaustively" also read as if parent combinations were verified | Added correction note to the sentence in 9.15, 08 8.6 (sub-scopes cover only themselves; count old and new rules separately), aggregation in this section (computed by script from raw outputs) |

**Additional Findings Discovered by the Author During Verification**

| ID | Description | Incorporation |
|---|---|---|
| A-6 | `register()` in the example lacked a retraction-batch branch; the outbox routes all batches to `register()`, so retraction batches were written as registration payloads | Added a retraction branch (`withdraw_versioned`) to `register()`. Documented retraction batches under registration payloads in 05 5.8 |
| A-7 | P-8 in 9.14 accepted only "reflected under that patient for target-change/keep." When all jobs following a decision end as unarchivable, there is nothing to register, so FHIR being confirmed absent is correct—triggering P-8 under the new rules | Added "or confirmed absent if no job was registered under that decision" to P-8 (05 5.8, transition table P-8, model). Does not excuse stale prior registrations remaining in FHIR |
| A-8 | "Check presence only" in 9.15 did not check the hash, allowing anything in the same slot after confirmed presence to pass | Check both presence and that the hash matches the record's confirmed content (05 5.8, `ensure_same` in example) |
| A-9 | The first run of the fixed model (below) found a deadlock at 15 steps in the scope combining foreign writes and dead-letter: a correction task opens and a human reassigns; a job fails archiving and enters dead-letter; an order changes; reprocessing sees the version bump and holds the job in needs-correction, yet the correction decision remains valid—so the task neither closes nor waits for a human. 05 5.8 stated "a version bump before effects finish invalidates the correction decision" and dead-letter is not finished, yet the model's version bump omitted dead-letter jobs and the doc did not mention dead-letter explicitly. Unrelated to foreign writes (foreign conflict merely opened the task without consuming the single order change). Does not violate safety properties, but prevents correction from finishing; rated Medium | Added "including when a job following that decision is in the dead-letter queue" to 05 5.8 and transition table (R-25). Included dead-letter in the model's version bump. Added a scope combining 2 order changes + dead-letter without foreign writes, and ran the ablation (`nodlbump`) in both that scope and the foreign-write scope |

**Changes Made to the Model**: Only changes relative to the 9.15 revision (commit `ce023fc`) are listed. Done in two stages; after Stage 1, V1's trace was reproduced before changing any rules.

- Stage 1 (events and checks)
  - Added an event (`--foreign`) for another system writing an object with the same UID (content never sent by the gateway) into an empty main-archive slot.
  - Strengthened P-7 to "either the original exists in quarantine, or main archive holds content derived from that original."
  - Foreign objects are not gateway-created linkages and are excluded from P-1; in P-2 they are always treated as a possible state (records track only gateway writes).
- Stage 2 (rules)
  - "Confirmed present" applies only when the content is derived from that original.
  - Jobs colliding with unknown content do not start and are held. Human decisions end such jobs as unarchivable. If retraction needs a job to carry FHIR retraction, it may carry it without deleting the original.
  - Originals are deleted only by an explicit human discard event.
  - Until handled by a human, unknown content is treated in study-level comparison as a linkage distinct from every decision.
  - Incorporated A-7 into P-8.
  - Added a variant (`noknown`) reverting this rule.
- Stage 3 (after first run): When checking whether a version bump invalidates a correction decision, treat jobs in the dead-letter queue as unfinished effects (A-9). Added a variant (`nodlbump`) reverting this fix.
- All 10 scopes shared with 9.15 (no foreign writes: 1 old-rule, 9 new-rule) had state counts identical to 9.15 raw outputs. Paths altered by Stages 1–2 are reachable only with a foreign object; paths altered by Stage 3 without foreign writes require 2 order changes + dead-letter, which was not among 9.15's scopes. Still, identical state counts do not prove identical models (W3).

**Reproduction of the V1 Trace**: Trace is `arrive0-h1 → decide-link → claimA → foreign0 → sendA-conflict → resA-conflict → human-Y1 → claimA → sendA-ensure-S → resA-S`, matching the reviewer's sequence (foreign object present → content conflict → human reassignment → presence check succeeds → original deleted).

| Model | Result |
|---|---|
| Stage 1 only (9.15 rules unchanged) | P-7 violation at step 10: original deleted while main archive holds only the foreign object; job moved to awaiting-registration |
| This section's model | At step 7 (human reassignment), job ends as unarchivable; original remains, no FHIR registration occurs, task closes. Only an explicit discard (`discard0`) deletes the original. No violations |
| Variant restoring 9.15 behavior (`noknown`) | P-7 violation at step 10 |

**Two Runs Were Performed**: First ran the Stage-2 model (commit `aa546dd`, raw outputs in `review/gateway-model/run-9.16-pre/`), where one new-rule run (foreign write + dead-letter) hit the A-9 deadlock. Re-ran everything after fixing A-9; the tables below report the re-run (`run-9.16/`). In the fixed model, that scope finished in 7,638,955 states. Reverting only that fix (`nodlbump`) produced the exact same 7,674,399 states and deadlock as the first run, and also hit a 15-step deadlock in the no-foreign-write scope (2 order changes, 1 dead-letter), confirming via the model that A-9 is independent of foreign writes. However, that scope hit the state cap, so the fixed model's "no violations" holds up to 9,000,000 states.

**Run Results**: Because the model changed, all 9.15 scopes were re-run. "Capped" means stopped at 9,000,000 states; "No violations" reflects BFS up to that state count. Exhaustive completion of sub-scopes covers only those sub-scopes, not omitted parent event combinations (V3).

Without foreign writes (9.15 scopes plus one scope combining 2 order changes and dead-letter for A-9):

| Scope | States | Search | Result | Time |
|---|---|---|---|---|
| Old rules (v0.1.2), 1 order change | 6,143 | Exhaustive | P-1 (9 steps); P-1 (17 steps) | 1 s |
| 1 order change, 1 human correction, 1 delayed request, 2 uncertain FHIR | 654,545 | Exhaustive | No violations | 18 s |
| 1 order change, 1 restart, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 9,000,004 | Capped (393,983 left in queue) | No violations | 413 s |
| 1 order change, 1 restart, 1 human correction, 1 delayed request, 1 uncertain FHIR | 1,166,353 | Exhaustive | No violations | 36 s |
| 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 2,921,089 | Exhaustive | No violations | 95 s |
| 2 order changes, 1 restart, 1 human correction, 1 delayed request, 1 uncertain FHIR | 5,823,523 | Exhaustive | No violations | 217 s |
| 1 order change, 1 human correction, 2 delayed requests, 2 uncertain FHIR | 1,383,297 | Exhaustive | No violations | 50 s |
| 1 order change, 1 A40, 1 restart, 1 human correction, 1 delayed request, 1 uncertain FHIR | 9,000,002 | Capped (222,621 left in queue) | No violations | 775 s |
| 1 order change, 1 A40, 1 human correction, 1 delayed request, 1 uncertain FHIR | 3,098,844 | Exhaustive | No violations | 92 s |
| 2 order changes, 2 human corrections, 1 delayed request, 1 uncertain FHIR | 6,961,417 | Exhaustive | No violations | 253 s |
| 2 order changes, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 9,000,000 | Capped (1,198,987 left in queue) | No violations | 314 s |

With foreign writes:

| Scope | States | Search | Result | Time |
|---|---|---|---|---|
| 1 order change, 1 human correction, 1 delayed request, 1 foreign write, 2 uncertain FHIR | 1,928,425 | Exhaustive | No violations | 55 s |
| 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 foreign write, 1 uncertain FHIR | 7,638,955 | Exhaustive | No violations | 363 s |
| 1 order change, 1 restart, 1 human correction, 1 delayed request, 1 foreign write, 1 uncertain FHIR | 3,510,109 | Exhaustive | No violations | 122 s |
| 1 order change, 2 human corrections, 1 delayed request, 1 foreign write, 1 uncertain FHIR | 5,149,529 | Exhaustive | No violations | 181 s |
| 1 order change, 1 A40, 1 human correction, 1 delayed request, 1 foreign write, 1 uncertain FHIR | 9,000,001 | Capped (297,142 left in queue) | No violations | 828 s |

Summary: 15 new-rule runs (10 without foreign writes, 5 with), of which 11 completed exhaustively, 4 stopped at the cap, and 0 produced violations. The 1 old-rule run produced counterexamples as expected. All 14 ablation variants produced violations. (Addendum 9.17: of the 14 variants, 13 completed exhaustively and 1 stopped at the cap; the "12 exhaustive, 2 capped" reported in the author's follow-up summary table was wrong.)

**Ablation Variants (Removing One Rule or Check at a Time)**: Run to verify the model and checks are not vacuous.

| Removed Rule | Scope | States | Search | Result | Matching Counterexample |
|---|---|---|---|---|---|
| Correction task lock | 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 1,790,650 | Exhaustive | P-4 (10 steps); P-6a (10 steps) | — |
| Comparison with study reflection record | 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 3,551,436 | Exhaustive | P-1 (10 steps) | Y1, R-01 |
| Distinction between uncertain and failure | 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 96,926 | Exhaustive | P-2 (5 steps); P-2 (5 steps); P-2 (8 steps); P-2 (8 steps) | Y2, R-02 |
| Version condition on FHIR writes | 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 2,945,591 | Exhaustive | P-1 (15 steps); P-2 (15 steps); P-1 (18 steps) | — |
| Version check on reprocessing | 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 2,905,141 | Exhaustive | P-5 (7 steps) | M-1, R-05 |
| Conditional version on lookup | 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 3,253,798 | Exhaustive | P-2 (9 steps) | Z-08, R-16 |
| Main-archive content conflict (ignoring content as in 9.14) | 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 2,892,701 | Exhaustive | P-2 (11 steps) | W1, R-20 |
| Start does not overwrite record (overwriting as in 9.14) | 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 2,328,317 | Exhaustive | P-2 (9 steps); P-2 (9 steps) | W1, R-20 |
| Comparison exemption for correction decisions | 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 1,790,191 | Exhaustive | P-6a (10 steps) | Z-01, R-11 |
| Decision ID on FHIR writes | 2 order changes, 2 human corrections, 1 delayed request, 1 uncertain FHIR | 6,613,704 | Exhaustive | P-6a (23 steps); P-8 (24 steps) | M-2, R-06 |
| Retraction carries FHIR uncertainty | 2 order changes, 2 human corrections, 1 delayed request, 1 uncertain FHIR | 7,008,971 | Exhaustive | P-6a (15 steps) | A-5, R-22 |
| Do not treat unknown archived content as archived copy (treating it as archived as in 9.15) | 1 order change, 1 human correction, 1 delayed request, 1 foreign write, 2 uncertain FHIR | 1,452,997 | Exhaustive | P-7 (10 steps) | V1, R-23 |
| Treat dead-letter jobs as unfinished effects on version bump | 2 order changes, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 9,000,000 | Capped (1,211,596 left in queue) | P-6a (15 steps) | A-9, R-25 |
| Treat dead-letter jobs as unfinished effects on version bump | 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 foreign write, 1 uncertain FHIR | 7,674,399 | Exhaustive | P-6a (15 steps) | A-9, R-25 |

**No AI Pre-review Was Run**: Same reason as in 9.15. No one other than the author and the model has verified this section's edits. V2 (registration with 0 or multiple orders) was not checked by the model since the model has only one order; expected values are recorded only in example tests.

**Unverified Items**

- Registration with 0 or multiple orders (V2) and re-decision of grouped assignment (W2); the model has only one order
- Whether storing multiple accession numbers in `ImagingStudy.identifier` is accepted by FHIR R4 and institutional systems (added to FHIR R4 primary-source verification in 08 8.11)
- Real-world paths and frequency of a different object with the same UID entering main archive; the model allows at most one such event
- Remainder of P-6 (absence of infinite loops) and "Unverified Items" from 9.14·9.15

**Priority Areas for Human Review**

- Unarchivable state (05 5.8, transition table ⑪·⑯): separating linkage decision from original discard, handing off that object to institutional PACS procedures, and display in alerts/reconciliation UI
- Registration payloads (05 5.8): 0, 1, or multiple orders; updating accession numbers and procedure codes on update; retraction batches
- Whether relaxing P-8 (A-7) masks other defects
- Conditions invalidating correction decisions (A-9): whether any other state besides dead-letter is missing from "jobs with unfinished effects"
- "Priority Areas for Human Review" from 9.14·9.15

**Remaining Work**

- The remaining item from 9.13 (labeling existing blocks) stays open.
- Added to Decision 13 verification items: unarchivable handling and PACS procedures when an unknown object with the same UID exists in main archive (08 8.15).
- Remote repository and protection rules (Decision 9)

**This Revision (SHA-256)**: The revision after incorporating the above changes and recording this section. Excludes 09 itself. This revision is the commit containing this section (`3571b15`), also verifiable in Git history. Subsequent changes are in 9.17.

```text
43ff20da8612e93d03a449e6981b2a6feaf26fd8ebd062add7c810c55026223d README.md
27bf0b3ab9616b3246b9f8f8f228efb0be436b8b3cc5053feea6c209970b14b7 docs/01-concept.md
17db3aea2572d7430bf41139f42d6847f3b100c61d3d31bc3c48fc3e270d38e2 docs/02-syntax.md
caf1053670cfe7cd28186964753636388093aa01c15613b8d8302f2e3cd51797 docs/03-safety.md
73ab7004c87874cf6b5ca9cddbce77a090a9ef5765fa5055b615926b99175f80 docs/04-dual-execution.md
57201b6761c720184c4f2d5a73f5ad6ce501d1e5eecde4afe3daf6886394c3ea docs/05-network-hl7.md
d11759a21b055acd46189a5d52d3de02db4279aefbc21b45b120233f4a4298a4 docs/06-pacs-3d.md
ba4be3bc216b10b1c5f211930f0c715ef8dc3d123db3ee7c05dcb50b35e3ee90 docs/07-regulatory.md
d9033d7cab78172487cfb83716c68617940f62cd9d3806e8707e99f8f6a3a42c docs/08-roadmap.md
40d882ef1fbf216cef505dc622102cb6ab4fb676002024cebcace3a0b30e1c49 spec/claims.md
aa65bffd17b6efb42079e1174ee35772941a8dd6c56a143bcf50a3f920558a45 spec/gateway-transitions.md
2930c7b028fad86caf4ac51310ea13690243ee2ca24c6c1c3865689746442823 spec/grammar.ebnf
99785d1cfbf0671407a14c3d9073e14003ff4a21aad3966c3fe933108d4557e7 examples/infusion_rate.sal
faa5b99f624a68edb3549c0e28b03d33ac8415a87d04c9922c18b280f06d5b1e examples/radiology_gateway.sal
76f8868d4d27345287d5591e6fe4bf98187e4856c86695accc85c101476878c4 examples/viewer_4panel.sal
fde6ee3634ed04c289ebd3ba814f6396584a27a5642f9b920a08b735494d651c review/gateway-model/gwmodel.py
16d434dc4d0848387b0d51e21d0c53278eb4707d688816d3e846805ba08aba9c review/gateway-model/replay.py
8f653fec6e1da2b191a536d01ce31b84a61eb1eacebecfd88afdaf24e4d6274e review/gateway-model/run-9.16.sh
```

## 9.17 External Review Round 5 Incorporation (2026-11-17)

**Background**: The same external reviewer re-analyzed the 9.16 revision (commit `3571b15`). The reviewer verified:

- Commit `3571b15`, clean working tree, all 18 hashes from 9.16
- Re-running one foreign-write scope exhaustively matched the record (1,928,425 states, no violations)
- The 9.16 V1 path is blocked, and A-9 decision invalidation works

Three new findings were raised: two (U1, U2) are traces reproduced by the reviewer on the 9.16 model; one (U3) is a gap between specification and test expectations rather than an execution defect. The reviewer also requested correcting the variant summary count in the author's report (U4). No files were modified. For the same reasons as in 9.13, this review does not count as a pre-gate re-review. All findings were verified against actual files and the model before incorporation.

**Revision reviewed**: Commit `3571b15`, matching "This Revision (SHA-256)" in 9.16.

**Findings and Incorporation**

| ID | Summary of Finding | Reviewer's Severity | Verification Result | Where Incorporated |
|---|---|---|---|---|
| U1 | Foreign objects discovered via lookup do not receive the conflict marker. Model lookup confirms the record as a foreign object without setting the marker, so "lost conflict response → lookup confirms foreign object → correction task → human retraction" ends in retracted with the original remaining but un-discardable; choosing reassignment hits the already-confirmed conflict again and demands another human decision. Lookup must follow the same classification and state transitions as conflict responses | Medium | Confirmed. 05 5.8 stated lookup also treats it as unknown archived content, but the model failed to carry over the classification, and the doc omitted post-lookup state transitions (when to hold, whether correction decisions are invalidated). Following the reviewer's trace in the 9.16 model ended at step 12 in retracted with original present, no marker, and no discard transition; reassignment re-started archiving at step 10 (below) | 05 5.8 (lookup classification, hold at next pre-archive check, invalidating decision at that point), transition table (⑤, ⑯, §3, R-26, P-9), example (comments), model |
| U2 | Model and transition table differ on discarding originals remaining in retracted state. When a normally registered image and an unarchivable image share a study, retraction ends the unarchivable image in retracted with its original still present (18 steps). The model allows explicit discard, yet the transition table forbids retracted × human decision, and the example's discard function selects only `archive_blocked_in()` | Medium | Confirmed. Reproduced the 18-step trace in the 9.16 model and found two more instances of the same pattern during verification (A-10) | 05 5.8 (retracted with original remaining, state table, correction retraction), 05 5.7 (reconciliation API), transition table (E8, retracted row, ⑪, ⑰, R-27, P-10), example (`discardable_in`, `withdraw_for_test`, test `withdrawn_blocked_image_can_be_discarded`), 08 (P3b, Decision 13), model |
| U3 | Unlinking without an order lacks a trigger for A40 re-decision. The new test expects P1 registered without an order to update to P9 after A40, yet invalidation bumps the order's version and reverts jobs tied to that order—which never fires without an order. Even if re-decision recomputes the surviving patient, a rule is needed to send that job back to re-decision first. This is a spec-vs.-test gap rather than an execution defect | Medium | Confirmed. 9.16 handled unlinking only inside re-decision matching (`reconcile_human`), with no trigger to send the job to re-decision. Found a parallel gap during verification: in auto-matching, when header patient ID and order patient ID differ yet resolve to the same surviving patient via merge records, the doc did not specify which patient's A08 bumps which order's version | 05 5.8 (patient version, decision version, jobs handled by version-bump transactions, start check), transition table (E5, ⑫, P-5, R-24), [CL-30], example (`PatientRef`, start-check and ADT comments, trigger and expectations in unlink test), 08 (P3b, Decision 13) |
| U4 | Variant summary in the report must be corrected: raw outputs have 13 exhaustive and 1 capped among 14 variants (all 14 producing violations is correct) | Unspecified | Confirmed. The author's report table after 9.16 wrote "14 variants, 12 exhaustive, 2 capped," whereas the variant table in 09 §9.16 matched raw outputs (the single capped run is `nodlbump` without foreign writes). The summary sentence did not count exhaustive/capped for variants, and the report table was copied manually rather than computed by script—repeating the same error class as V3 in 9.16 | Addendum to 9.16 summary sentence, 08 8.6 (count exhaustive/capped for variants too; report only script-computed numbers), summary in this section (including variants). Also updated the search-scope lower bound in 08 8.6 from 9.15's pre-check to this section's |

**Additional Findings Discovered by the Author During Verification**

| ID | Description | Incorporation |
|---|---|---|
| A-10 | While verifying U2, found two more instances of the same pattern using a script (`tools-9.17/find.py`) attached to the unmodified 9.16 model to find the first matching state: ① archive becomes uncertain (actually applied) → lookup confirms original's content → order changes → needs-correction → human retracts (12 steps); ② same trace, actually not applied, and lookup confirms absent after retraction finishes (12 steps). In both cases main-archive record was not confirmed absent when retraction succeeded, so the job ended in retracted with original remaining and no discard transition. Independent of foreign objects; does not violate safety properties (original is kept), so P-1~P-8 missed it | Widened discard targets to "unarchivable and retracted with original remaining" (same fix as U2; 05 5.8, transition table ⑰, R-28). Added property P-10 checking that ended jobs retaining an original have a discard transition. Added variant (`nowddiscard`) reverting only this fix |
| A-11 | Fixing U1 (lookup classifies) opens a new path discovered while designing the U1 fix: archiving for a job following a correction decision (reassignment) becomes uncertain, then lookup confirms a foreign object; the job is held at the next pre-archive check, yet the correction decision remains valid. Archive content conflict responses invalidated the decision, but holding at the start check lacked that rule. Removing only this rule produced a deadlock (12 steps) | Added "holding a job following a correction decision due to unknown archived content invalidates that decision" to 05 5.8 and transition table ⑤ (R-29). Added to model with reverting variant (`nofxlose`) |

**Changes Made to the Model**: Only changes relative to the 9.16 revision (commit `3571b15`) are listed.

- When lookup confirms unknown content, set the unarchivable-candidate marker on that job (U1). Reverting variant: `noqfx`.
- When a job following a correction decision is held at the pre-archive check due to unknown content, invalidate that decision (A-11). Reverting variant: `nofxlose`.
- Widened discard targets to unarchivable and retracted with original remaining (U2, A-10). Variant reverting to 9.16 conditions: `nowddiscard`.
- Added two properties:
  - P-9: No job whose main-archive record contains unknown content starts archiving (checked per state).
  - P-10: Any job ended in retracted or unarchivable that still has an original has a discard transition (checked via outgoing transitions).
- Updated `replay.py` to display each job's original, marker, and discard transition in the final state.
- U3 was not added to the model: the model has a single order and single version standing in for the entire decision version.
- P-10 checks whether a discard path is missing in the two terminal states retracted and unarchivable. Because those are currently the only terminal states that can retain an original, the check is nearly equivalent to the discard rule; if a new terminal state retaining an original is added later, it must be added to P-10 manually. Reverting to 9.16's discard condition triggered P-10, confirming the check is not vacuous for these two states.

**Traces Reproduced on the 9.16 Model**: Shortest traces found on the 9.16 model and their outputs are in `review/gateway-model/find-9.17/` (with model hash recorded). Replayed the same traces on this section's model via `replay.py`.

| Trace | 9.16 Model | This Section's Model |
|---|---|---|
| U1 retraction (reviewer's order): `arrive0-h1 → foreign0 → decide-link → claimA → sendA-conflict-lost → resA-U → queryA → claimA-study-conf → human-W0 → claimF → sendF-S → resF-S` | Ends at step 12: retracted, original present, no marker, no discard transition | Ends at step 9 (human retraction) as unarchivable and closes task. Nothing in FHIR, so no retraction carried. Discard transition (`discard0`) available |
| U1 reassignment: `arrive0-h1 → decide-link → claimA → sendA-U-lost → resA-U → foreign0 → queryA → claimA-study-conf → human-Y1 → claimA` | Re-starts archiving for that job at step 10 (violates P-9 once added) | Ends at step 9 (human reassignment) as unarchivable; step 10 start cannot occur |
| U2 (18 steps): `arrive0-h1 → decide-link → claimA → sendA-S → resA-S → claimF → arrive1-h1 → decide-link → claimA → sendF-S → resF-S → foreign1 → sendA-conflict → resA-conflict → human-W0 → claimF → sendF-S → resF-S` | Both jobs retracted; conflicting job has original and marker. Model allowed discard (`discard1`), while transition table and example did not | Same; transition table and example now allow discard as well |
| A-10 ①: `arrive0-h1 → decide-link → claimA → sendA-U-applied → resA-U → queryA → order->2 → decide-mismatch → human-W0 → claimF → sendF-S → resF-S` | Ends at step 12: retracted, original present, no discard transition | Same final state, now with discard transition (`discard0`) |
| A-10 ②: `arrive0-h1 → decide-link → claimA → sendA-U-lost → resA-U → order->2 → decide-mismatch → human-W0 → claimF → sendF-S → resF-S → queryA-none` | Ends at step 12: retracted, original present, main archive confirmed absent, no discard transition | Same final state, now with discard transition (`discard0`) |

**Run Results**: Because the model changed, all 9.16 scopes and variants were re-run, plus three new variants. "Capped" means stopped at 9,000,000 states; "No violations" reflects BFS up to that state count. Exhaustive completion of sub-scopes covers only those sub-scopes (V3 in 9.16). "9.16 States" is taken from raw outputs (`run-9.16/`) of the 9.16 model on the same scopes.

Without foreign writes:

| Scope | States | Search | 9.16 States | Result | Time |
|---|---|---|---|---|---|
| Old rules (v0.1.2), 1 order change | 6,143 | Exhaustive | 6,143 | P-1 (9 steps); P-1 (17 steps) | 0 s |
| 1 order change, 1 human correction, 1 delayed request, 2 uncertain FHIR | 662,495 | Exhaustive | 654,545 | No violations | 20 s |
| 1 order change, 1 restart, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 9,000,000 | Capped (416,437 left in queue) | 9,000,004 (capped) | No violations | 394 s |
| 1 order change, 1 restart, 1 human correction, 1 delayed request, 1 uncertain FHIR | 1,176,253 | Exhaustive | 1,166,353 | No violations | 40 s |
| 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 2,952,175 | Exhaustive | 2,921,089 | No violations | 95 s |
| 2 order changes, 1 restart, 1 human correction, 1 delayed request, 1 uncertain FHIR | 5,864,363 | Exhaustive | 5,823,523 | No violations | 261 s |
| 1 order change, 1 human correction, 2 delayed requests, 2 uncertain FHIR | 1,398,295 | Exhaustive | 1,383,297 | No violations | 52 s |
| 1 order change, 1 A40, 1 restart, 1 human correction, 1 delayed request, 1 uncertain FHIR | 9,000,000 | Capped (247,496 left in queue) | 9,000,002 (capped) | No violations | 416 s |
| 1 order change, 1 A40, 1 human correction, 1 delayed request, 1 uncertain FHIR | 3,125,072 | Exhaustive | 3,098,844 | No violations | 101 s |
| 2 order changes, 2 human corrections, 1 delayed request, 1 uncertain FHIR | 7,223,144 | Exhaustive | 6,961,417 | No violations | 275 s |
| 2 order changes, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 9,000,001 | Capped (1,211,626 left in queue) | 9,000,000 (capped) | No violations | 420 s |

With foreign writes:

| Scope | States | Search | 9.16 States | Result | Time |
|---|---|---|---|---|---|
| 1 order change, 1 human correction, 1 delayed request, 1 foreign write, 2 uncertain FHIR | 1,559,896 | Exhaustive | 1,928,425 | No violations | 48 s |
| 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 foreign write, 1 uncertain FHIR | 5,828,305 | Exhaustive | 7,638,955 | No violations | 259 s |
| 1 order change, 1 restart, 1 human correction, 1 delayed request, 1 foreign write, 1 uncertain FHIR | 2,799,563 | Exhaustive | 3,510,109 | No violations | 115 s |
| 1 order change, 2 human corrections, 1 delayed request, 1 foreign write, 1 uncertain FHIR | 2,897,711 | Exhaustive | 5,149,529 | No violations | 90 s |
| 1 order change, 1 A40, 1 human correction, 1 delayed request, 1 foreign write, 1 uncertain FHIR | 7,515,634 | Exhaustive | 9,000,001 (capped) | No violations | 313 s |

Summary: 15 new-rule runs (10 without foreign writes, 5 with), of which 12 completed exhaustively, 3 stopped at the cap, and 0 produced violations. The 1 old-rule run produced counterexamples as expected. 17 ablation variant runs (14 from up to 9.16, 3 added here), of which 16 completed exhaustively, 1 stopped at the cap, and all 17 produced violations.

The scope combining A40 and foreign writes stopped at the cap in 9.16 and finished exhaustively in this section (no violations). Because 9.16's result explored only up to 9,000,000 states, the two state counts are not compared.

30 scopes (including variants) are shared with 9.16. Among the 25 that completed exhaustively in both revisions, 2 had identical state counts to 9.16 and 23 differed. The 5 that hit the cap in at least one revision were not compared on state count. The causes are broken down below.

**Attribution of State-Count Differences**: Re-counted states with models reverting this section's fixes by bundle using `tools-9.17/attrib.py`, with outputs in `review/gateway-model/attrib-9.17/`.

- Bundle A: lookup classification and decision invalidation (U1, A-11; variants `noqfx` and `nofxlose`).
- Bundle B: widening discard targets (U2, A-10; variant `nowddiscard`).
- This attribution imports the model without modifying it and does not prune P-9 violations, letting the reverted model expand as in 9.16. Because P-9 runs last in state checking, it does not mask other violations.
- Scopes that hit the cap in 9.16 were excluded since state counts cannot be compared.
- Both fixes in Bundle A take effect only when a foreign object exists; hence only Bundle B was reverted for scopes without foreign writes.

Without foreign writes:

| Scope | 9.16 | 9.17 | Revert B (widened discard) only | Matches 9.16? |
|---|---|---|---|---|
| 1 order change, 1 human correction, 1 delayed request, 2 uncertain FHIR | 654,545 | 662,495 | 654,545 | Yes |
| 1 order change, 1 restart, 1 human correction, 1 delayed request, 1 uncertain FHIR | 1,166,353 | 1,176,253 | 1,166,353 | Yes |
| 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 2,921,089 | 2,952,175 | 2,921,089 | Yes |
| 2 order changes, 1 restart, 1 human correction, 1 delayed request, 1 uncertain FHIR | 5,823,523 | 5,864,363 | 5,823,523 | Yes |
| 1 order change, 1 human correction, 2 delayed requests, 2 uncertain FHIR | 1,383,297 | 1,398,295 | 1,383,297 | Yes |
| 1 order change, 1 A40, 1 human correction, 1 delayed request, 1 uncertain FHIR | 3,098,844 | 3,125,072 | 3,098,844 | Yes |
| 2 order changes, 2 human corrections, 1 delayed request, 1 uncertain FHIR | 6,961,417 | 7,223,144 | 6,961,417 | Yes |

With foreign writes:

| Scope | 9.16 | 9.17 | Revert A only | Revert B only | Revert both | Revert both matches 9.16? | Violations passed when both reverted |
|---|---|---|---|---|---|---|---|
| 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 foreign write, 1 uncertain FHIR | 7,638,955 | 5,828,305 | 7,746,309 | 5,757,327 | 7,638,955 | Yes | P-9 |
| 1 order change, 1 human correction, 1 delayed request, 1 foreign write, 2 uncertain FHIR | 1,928,425 | 1,559,896 | 1,957,935 | 1,539,106 | 1,928,425 | Yes | P-9 |
| 1 order change, 1 restart, 1 human correction, 1 delayed request, 1 foreign write, 1 uncertain FHIR | 3,510,109 | 2,799,563 | 3,547,041 | 2,773,527 | 3,510,109 | Yes | P-9 |
| 1 order change, 2 human corrections, 1 delayed request, 1 foreign write, 1 uncertain FHIR | 5,149,529 | 2,897,711 | 5,330,001 | 2,818,685 | 5,149,529 | Yes | P-9 |

Scopes matching 9.16 when reverted: 7 of 7 without foreign writes, 4 of 4 with foreign writes. Interpretation:

- All differences in scopes without foreign writes come from widened discard (Bundle B): reverting B alone matches 9.16 on all 7 scopes. Adding discard transitions from retracted-with-original increases the state count.
- In scopes with foreign writes, the two bundles move in opposite directions:
  - Reverting A alone gives more states than 9.17, so A reduces the state count. By code inspection, jobs confirmed as unknown content via lookup immediately terminate as unarchivable upon human decision, eliminating branches that re-start archiving and hit conflicts again (not separately verified by counting).
  - Reverting B alone gives fewer states than 9.17, so B increases the state count (same reason as above).
  - Because A's reduction outweighs B's increase, 9.17 has fewer states than 9.16; reverting both matches 9.16 on all 4 scopes.
- Therefore, no cause other than these two bundles explains the state-count differences across compared scopes. Still, equal state counts do not prove identical models (W3 in 9.15).
- Passing P-9 when both are reverted is expected, as it restores 9.16's U1 reassignment trace.
- The A40 + foreign-write scope completing exhaustively in this section also appears due to A's reduction (unverified by attribution since 9.16 hit the cap).
- Most ablation variants also differ in state count from 9.16 because each keeps this section's fixes while removing another rule, inheriting the same causes (not attributed per variant).

**Ablation Variants (Removing One Rule or Check at a Time)**: Run to verify the model and checks are not vacuous. The last three were added in this section.

| Removed Rule | Scope | States | Search | 9.16 States | Result | Matching Counterexample |
|---|---|---|---|---|---|---|
| Correction task lock | 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 1,821,736 | Exhaustive | 1,790,650 | P-4 (10 steps); P-6a (10 steps) | — |
| Comparison with study reflection record | 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 3,607,909 | Exhaustive | 3,551,436 | P-1 (10 steps) | Y1, R-01 |
| Distinction between uncertain and failure | 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 96,926 | Exhaustive | 96,926 | P-2 (5 steps); P-2 (5 steps); P-2 (8 steps); P-2 (8 steps) | Y2, R-02 |
| Version condition on FHIR writes | 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 2,976,677 | Exhaustive | 2,945,591 | P-1 (15 steps); P-2 (15 steps); P-1 (18 steps) | — |
| Version check on reprocessing | 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 2,936,227 | Exhaustive | 2,905,141 | P-5 (7 steps) | M-1, R-05 |
| Conditional version on lookup | 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 3,284,884 | Exhaustive | 3,253,798 | P-2 (9 steps) | Z-08, R-16 |
| Main-archive content conflict (ignoring content as in 9.14) | 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 2,923,787 | Exhaustive | 2,892,701 | P-2 (11 steps) | W1, R-20 |
| Start does not overwrite record (overwriting as in 9.14) | 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 2,359,403 | Exhaustive | 2,328,317 | P-2 (9 steps); P-2 (9 steps) | W1, R-20 |
| Comparison exemption for correction decisions | 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 1,821,277 | Exhaustive | 1,790,191 | P-6a (10 steps) | Z-01, R-11 |
| Decision ID on FHIR writes | 2 order changes, 2 human corrections, 1 delayed request, 1 uncertain FHIR | 6,868,549 | Exhaustive | 6,613,704 | P-6a (23 steps); P-8 (24 steps) | M-2, R-06 |
| Retraction carries FHIR uncertainty | 2 order changes, 2 human corrections, 1 delayed request, 1 uncertain FHIR | 7,271,095 | Exhaustive | 7,008,971 | P-6a (15 steps) | A-5, R-22 |
| Do not treat unknown archived content as archived copy (treating it as archived as in 9.15) | 1 order change, 1 human correction, 1 delayed request, 1 foreign write, 2 uncertain FHIR | 1,377,683 | Exhaustive | 1,452,997 | P-9 (8 steps) | V1, R-23 |
| Treat dead-letter jobs as unfinished effects on version bump | 2 order changes, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 9,000,000 | Capped (1,224,611 left in queue) | 9,000,000 (capped) | P-6a (15 steps) | A-9, R-25 |
| Treat dead-letter jobs as unfinished effects on version bump | 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 foreign write, 1 uncertain FHIR | 5,851,497 | Exhaustive | 7,674,399 | P-6a (15 steps) | A-9, R-25 |
| Lookup classifies unknown content (not classifying as in 9.16) | 1 order change, 1 human correction, 1 delayed request, 1 foreign write, 2 uncertain FHIR | 1,606,687 | Exhaustive | — | P-9 (10 steps) | U1, R-26 |
| Holding for unknown content invalidates correction decision | 1 order change, 1 human correction, 1 delayed request, 1 foreign write, 2 uncertain FHIR | 1,676,832 | Exhaustive | — | P-6a (12 steps) | A-11, R-29 |
| Discard of retracted-with-original (reverted to 9.16 conditions) | 1 order change, 1 human correction, 1 dead-letter, 1 delayed request, 1 uncertain FHIR | 2,921,089 | Exhaustive | — | P-10 (12 steps) | U2·A-10, R-27·R-28 |

`noknown` triggered P-7 (10 steps) in 9.16 and P-9 (8 steps) here—the first 8 steps of the same V1 trace (`… → resA-conflict → human-Y1 → claimA`). Because starting archive over unknown content hits P-9 and stops expanding that state, it never reaches the subsequent original deletion (P-7). That P-7 catches this trace was confirmed in 9.16.

**No AI Pre-review Was Run**: Same reason as in 9.15. Up to the writing of this section, no one other than the author and the model had verified these edits. Subsequently an external AI re-checked them (follow-up check at the end of this section); independent human review has not yet occurred. U3 (patient version) was not checked by the model since the model has only one order and one version; expected values are recorded only in example tests.

**Unverified Items**

- Patient version (U3), order sets, and unlinking; the model has only one order and one version
- Whether the scope of patients whose versions are bumped by A40 (merged patient and patients already merged into it) fits institutional ADT operations; chained merges and unmerges were also not checked
- Whether allowing discard of retracted-with-original and unarchivable jobs while a correction task is still open fits reconciliation procedures (allowed by the model; discard does not alter task-close conditions)
- "Unverified Items" from 9.14~9.16

**Priority Areas for Human Review**

- Retracted with original remaining (05 5.8, transition table ⑰): which jobs fall here, leaving discard to humans rather than auto-discarding, and reconciliation UI display
- Patient version (05 5.8): scope of patient identifiers relied upon by a decision, scope of patients bumped by A40/A08, and auto-matching when header and order patient IDs differ
- Lookup classification (05 5.8, transition table ⑯): holding at the next pre-archive check rather than immediately on lookup, and letting jobs carrying FHIR retraction finish retraction
- That P-10 checks only retracted and unarchivable, making it nearly equivalent to the discard rule in the current model
- "Priority Areas for Human Review" from 9.14~9.16

**Remaining Work**

- The remaining item from 9.13 (labeling existing blocks) stays open.
- Added to Decision 13 verification items: discard procedure for retracted-with-original and patient version (08 8.15).
- Remote repository and protection rules (Decision 9)

**This Revision (SHA-256)**: The revision after incorporating the above changes and recording this section. Excludes 09 itself. This revision is the commit containing this section, also verifiable in Git history.

```text
aa2ccebc9721d049374d6b7a6ac6ededd5bcaedaa335d29612f50e7e7c2d8095 README.md
27bf0b3ab9616b3246b9f8f8f228efb0be436b8b3cc5053feea6c209970b14b7 docs/01-concept.md
17db3aea2572d7430bf41139f42d6847f3b100c61d3d31bc3c48fc3e270d38e2 docs/02-syntax.md
caf1053670cfe7cd28186964753636388093aa01c15613b8d8302f2e3cd51797 docs/03-safety.md
73ab7004c87874cf6b5ca9cddbce77a090a9ef5765fa5055b615926b99175f80 docs/04-dual-execution.md
353a39b395684b131bb1c4334b2d4715bab8a96b0e19b8d09bccd065932c4852 docs/05-network-hl7.md
d11759a21b055acd46189a5d52d3de02db4279aefbc21b45b120233f4a4298a4 docs/06-pacs-3d.md
ba4be3bc216b10b1c5f211930f0c715ef8dc3d123db3ee7c05dcb50b35e3ee90 docs/07-regulatory.md
e9eb937209dbfde6dd2ec714cc124ea7ee395357e538dd17713870614bd75a0e docs/08-roadmap.md
0da5720a81a06970a58f7b0e7a8dfca752efb9538462b5bfc6624c087c34b3a2 spec/claims.md
c4880363219aace8c25988c90ce89dd88821ddcb4d040242176b78d928452e59 spec/gateway-transitions.md
2930c7b028fad86caf4ac51310ea13690243ee2ca24c6c1c3865689746442823 spec/grammar.ebnf
99785d1cfbf0671407a14c3d9073e14003ff4a21aad3966c3fe933108d4557e7 examples/infusion_rate.sal
50a513dc749d1753e156ca0051b9ebcbef525ce4cd837503a9f412b589386f00 examples/radiology_gateway.sal
76f8868d4d27345287d5591e6fe4bf98187e4856c86695accc85c101476878c4 examples/viewer_4panel.sal
ec204420ffd05dbca2df8d5d9725c851f3b95d12b92a0c9a3dcb89f0b95e1cf2 review/gateway-model/gwmodel.py
02a014d8f5f22e5d7d22ad899aa7e71cad83a7d9a98da17c802f61ae4c205a6d review/gateway-model/replay.py
636caadf46c968d59c8fb0121679a8c488c930d39130c994bc3841e1f7a5071a review/gateway-model/run-9.17.sh
```

**Follow-up Check (2026-11-18)**: An external AI re-checked commit `3df2563` in a continuation of the same conversation as the Round 5 review reflected here. No further High or Medium findings were raised within the checked scope. Verified items:

- All 18 SHA-256 hashes above and run summary counts match
- Reproduced exhaustive run for 1 order change, 1 human correction, 1 delayed request, 2 uncertain FHIR (662,495 states) and the same scope reverting widened discard (Bundle B) (654,545 states)
- §9.17 regenerated from raw outputs matches the committed version

Not covered by this check (remaining as separate verification targets):

- All 33 runs of this section (15 new-rule, 1 old-rule, 17 variants)—not all were re-run
- Features outside the model (patient version, order sets, unlinking)
- Full liveness properties (the model checks only deadlock P-6a of P-6)
- Real server behavior (FHIR conditional writes, non-overwriting main-archive writes, confirming "absent" on remote archives)

Because AI reviews serve only as pre-reviews (08 8.3.3), this check does not count as a pre-gate re-review; independent human review and formal closure of findings remain open. Updates to this paragraph and the "No AI Pre-review" paragraph above were also applied to this section's draft (`review/gateway-model/tools-9.17/s917.md`), so §9.17 regenerated from raw outputs matches the current 09 as well.

## 9.18 Re-verification of Findings Against the G0 Baseline (2026-11-24)

The compared revision is `eff3b340b835706e00c1c0d0000204eee88c216e` on local `main`. Retaining severities from past reviews, **current plan incorporation** of each finding was verified as below. These are document/plan-level cross-checks; actual product, clinical, and regulatory verification and exit criteria of later gates apply as written. [G0 results and verification commands](prereg/g0-review.md)

| Past Finding | Current Basis in Baseline and Remaining Verification |
| --- | --- |
| A1·A2, B11·B20 | 01 §1.2 and 04 §4.5.2 specify removal of toolchain observation facilities, optional protections, and deployment-environment limits (admin, web, etc.). Web is outside v1 in 08 §8.12. Product-specific protection tests come later. |
| A3·A4, B2, G1·G6 | 08 §8.3·§8.9·§8.12 separate Track M assets, P1a/1b, single A01 MVP, and deferral of viewer/Class C/precision mode. The A01 handler in 05 §5.2 captures owned state. |
| B1·B15·B16 | 04 §4.4.2·§4.6 state native boundaries, identical modules for deterministic measurements, and environment/resource exceptions. Formal comparison of product modules and platforms is separate. |
| B3·B4 | 04 §4.6 draws the boundary between wall-clock time and deterministic comparison, and G2 compares virtual-clock cases. Observed reproduction failure for MLLP 250 ms remains in G3 evidence. |
| B6·B17·B18 | 04 §4.4.3–5 separate input re-injection from identical-execution replay, external-effect replay, allowlist masking, and record protection. |
| B7·B8·B9 | 04 §4.5.3 separates offsets and build IDs, three operational record channels, and optional sealed input/diagnostics. 08 §8.6 requires fault drills at G3 and G3b, and §8.3.3 requires a product drill with sealed diagnostics enabled at G4. |
| C1·C2·C20·C21 | 02 §2.9–10 specify per-capture callability, same-thread borrowed children, cross-thread owned captures, and immovable frames. Viewer is separated to long-term marker; pre-P1a borrow model and designated counterexamples remain. |
| C3·C4·C5·C6·C7·C24·C25, V-03·X4 | 02 §2.3·§2.8·§2.13 and 03 §3.5 define optional chaining vs. error propagation, casts and unit conversion, integer loss, dimensionless quantities/prohibited aliases, and origin differences. G2's 398 UCUM cases and integer conversion scope are distinguished. |
| C9, X5·X6 | Parsed 98 docs and files with the design EBNF; confirmed 0/47 fragments and 21 expected diagnostics on source lines. Product type checking is in P1a. |
| C22·C23, D4·D13 | 02 §2.5·§2.8 and 03 §3.1·§3.10 separate move/cleanup, rejecting discarded results, and supervisor notification/unwind/double panic/watchdog. Basic inspection of cleanup does not substitute for product testing of supervisory systems. |
| D1·D2·D3·D5·D6·D8·D12·D14·D15, F1 | 03 §3.6 and 05 §5.1 cover physical ranges and plaintext approval; 07 §7.2–3 and the infusion example separate Salus profiles, HAL, item-segregation limits, external input checks, device vs. institutional dosing boundaries, and traceability duties. Infusion is a long-term design and not approved for clinical use. |
| E1·E2·E3·E4, X1·X2·X3 | Cross-checked quarantine, assigning authority, merge/order ledger, `ImagingStudy`, durable journal, start checks, and decision/result audits across 05 §5.8, gateway example, and CL-28~30. External-system and fault testing in P3b remain. |
| E5·E6·E7·E8 | Cross-checked stored values / Rescale Type / row·col in 06 §6.1·§6.7–8, `modifierExtension` in 05 §5.3, and orientation/interpretation/intended-use boundaries of the long-term viewer. HU conversion is P3b; real UI is long-term. |
| G2, RT-08·RT-09·RT-N03, CC-N04·CC-N05 | Hypothesis A registers paired participants and 95% CIs; Hypothesis B separately registers common A01, authoring effort, and defect comparison. Actual participants, starting baseline, and measurements are not yet prepared. |
| RT-01·GU-01, RT-03·RT-04·CC-N02·CC-N03·RT-11·CC-N07 | Placed G3b and reconciliation CLI, assigned HU to P3b→G3b, and assigned evidence and sealed-diagnostics drills to P5→G4. |
| RT-02·RT-10·RT-13·RT-15·RT-16·RT-21·RT-22·RT-25·RT-N04·CC-N08·GU-M03 | Cross-checked separate pre-reviews, revision/severity, waivers, G1 condition for IEC procedures, claim caps, and labeling/freezing in 08 §8.3.3·§8.6·§8.11. This G0 records user delegation. |
| RT-05·RT-N02·CC-N01, RT-N01·GU-N01~N04, GU-N05·GU-N06·GU-N08 | Cross-checked display/storage separation in 04 §4.4.4–5, and operator/export/alert controls plus dosing vs. measurement display differences in 05 §5.7 and 08 §8.6·§8.14. Product-level qualification remains. |
| RT-M01·CC-L02 | Confirmed reconciliation CLI usability, formative evaluation, and product-material handoff in G3b ⑨, 07 §7.1 and §7.6, and 08 §8.14. |
| CC-M01·CC-L01, RT-P01·GU-L02 | Cross-checked output boundaries in 04 §4.5.3 and 08 §8.9, and ingest exception, pre-decision audit, and emergency procedures in 03 §3.7 and 05 §5.7–8. |
| GU-M01·GU-M02·GU-L01·GU-L03 | Cross-checked alert acknowledgement/re-alert/escalation, authorized boundaries, re-authentication, emergency actions, and remaining observation paths in 05 §5.7 and 08 §8.14. Real control testing is at G3·G3b. |
| V-01·V-02·V-04·V-05, N-01·N-02·N-03·N-04 | Cross-checked decision authority and version checks, awaiting-audit recovery, original lifetime/ingest order, uncertain outcomes, study-level comparison, and archived-copy hash checks in 05 §5.8, CL-28~30, and transition table R-03~R-10. |
| Y1·Y2, Z-01·Z-02·Z-03·Z-04·Z-05 | Cross-checked uncertainty, task closing, attribute coercion and fallback, conditional versions, and single-workflow-DB-process policy in transition table R-01·02·11~14·19 and 05 §5.8. Real FHIR/PACS behavior is verified in P3/P3b. |
| W1·W2, A-1~A-5 | Cross-checked possible content, delayed writes, human-assigned linkage, discard, and confirmation policies in transition table R-20~R-22 and 05 §5.8. W2 cannot be proven by the existing single-order model; P3b grouped assignment is separate evidence. |
| V1·V2·V3, A-6~A-9 | Cross-checked archived-copy provenance, 0/1/multiple orders, retraction/conditional retry, and delayed writes in transition table R-21·23·25 and 05 §5.8. Capped stops are not counted as exhaustive. |
| U1·U2·U3·U4, A-10·A-11 | Cross-checked lookup classification, retracted-with-original, patient version for unlinking without order, correction invalidation, and §9.17 raw summary in transition table R-24·26~29 and 05 §5.8. Replayed all 27 stored traces on the current model; patient version, order sets, unlinking, full liveness, and real servers are verified in P3b. |

For early rounds of §9.12, some items classified as resolved in later rounds retain only IDs and counts; we do not claim verbatim reproduction of those rounds. Current scope, boundaries, and commits were cross-checked directly, and past items without individual verification evidence in prose and tables were not counted as new execution tests. Past requirements for human independent review are records of the plan at that time; subsequent solo-project verdicts and this G0's delegation scope follow the current roadmap and G0 records.


## 9.19 Post-v12 Prototype-Scope 5.0 Engineering Bar (v13, 2026-12-13)

Following the v12 unconditional sign-off (`686a92d`, Critical 0 / High 0 / Medium 0 / Low 0), the prototype completed four engineering tracks (**Y1–Y4**, issues `#311`, `#314`, `#316`, `#319`) targeting the conservative **5.0 / 5.0** engineering bar within prototype scope:

- **Explicit Axis Separation**: **Production medical device readiness (`1.5 / 5.0`)** is a strictly separate clinical and regulatory axis requiring Phase 2 borrow checking, certified `med.*` product libraries, full P5 regulatory lifecycle artifacts, and independent clinical/regulatory review. Prototype-scope quality scores never substitute for clinical or regulatory clearance; Salus remains unsuitable for real patient data or clinical deployment.
- **Standalone C99 Backend + Compiler Prototype**: CMake presets (`default`/`asan`/`fuzz`/`tsan`/`msan`/`coverage`), 12 libFuzzer harnesses + seed corpora + nightly continuous fuzzing (`fuzz-nightly.yml`), ThreadSanitizer (`prototype-tsan.yml`) and MemorySanitizer (`prototype-msan.yml`) CI, 3 differential parity oracles (`tests/fuzz/differential/`), LLVM source coverage + `tools/quality.py --gate` (`prototype-quality.yml`), and formal closure of all 12 prototype anomalies (`ANO-001`–`ANO-012`).
- **`kcenon` C++20 Live-Link Backend**: 6 adapter libFuzzer harnesses + nightly fuzzing (`kcenon-fuzz-nightly.yml`), `GenSlotTable` 1M concurrent ABA/wrap-around stress + `kcenon` TSan CI (`kcenon-tsan.yml`), ASan `detect_leaks=1` + Valgrind soak CI (`kcenon-soak.yml`), cross-backend C99 vs `kcenon` differential parity (`tests/backends/test_c99_vs_kcenon_parity.py`) wired into Linux & macOS CI, build stamp schema v2 (`salus.build_stamp.v2`) with unlink-on-failure, `inputs.ref` validation, 40-hex SHA action pinning (`tools/audit_action_pins.py`), and dual `commit_sha` + `tree_sha`/`tree_sha256` verification in `runtime/adapters/kcenon.lock.json`.
- **Cross-Cutting Prototype-Scope Quality**: Byte-identical dual-build reproducibility CI (`reproducible-build.yml`), release artifacts with GitHub OIDC/Sigstore attestations + CycloneDX 1.5 SBOM + provenance (`release-multiplatform.yml`; replaces earlier ECDSA P-256 draft text), multi-compiler/Python CI matrix (`ci-matrix.yml`), lint/typecheck gate (`prototype-lint.yml`), and claims evidence (`tests/claims/CL-XX/evidence.json`) within prototype scope.


## 9.20 Conservative Re-Evaluation Superseding v13 (2026-12-19)

A direct conservative engineering re-evaluation of `develop` @ `fa01656a` / `main` @ `11cb1e0b` (`M15`, `0.1.6`) supersedes the §9.19 (`v13`) `4.9 / 5.0` (`5.0 / 5.0` runtime, `0 open findings`, `1.5 / 5.0` readiness) self-assessment, which is retained above solely as a historical snapshot:

- **Revised Scorecard (`#479`, [Current Status](guide/status.md#conservative-quality-assessment))**: **Pre-Alpha Research Prototype `2.5 / 5.0` (TRL 3–4)** — Language/Types/Safety (`2.8`), Native Compiler/Runtime (`2.0`), Stdlib/Medical Depth (`2.2`), Test/CI/Fuzzing (`2.9`), Tooling/Cross-Platform (`2.0`), and **Production & Clinical Readiness `0.8 / 5.0` (unusable)** with **0 independent external human reviewers** and bus factor = 1.
- **Claims & Audit Corrections (`#480`)**: Enforced the `spec/claims.md:14` sampling ceiling (`CL-02`, `CL-05`, `CL-07` moved to `Tested (scope stated)`), downgraded `CL-29` and `CL-54` to `Design only`, triaged P1b/P2 deadlines (`CL-14`, `CL-17`, `CL-34`, `CL-36`, `CL-37`, `CL-45`, `CL-61`, `CL-73`, `CL-76`) yielding **18 `Evidenced` / 3 `Tested` / 57 `Design only`**, reopened `PT-F15` and `PT-F16` in `review/g4-llm-proxy/pentest-73.json` (`personal_milestone_ready: false` fail-closed pending `#482`), and surfaced preview-PDF G0 standards constraints ([g0-standards.md](prereg/g0-standards.md)).
- **Technical Remediation Plan (`#481`–`#490`)**: Active Waves 1–5 address `0/23` Class B stdlib annotations & `CL-13` mixed-class lint (`#481`), C++/Python SBOM/provenance/Argon2id unification (`#482`), compiler soundness (`#483`), formatter/LSP fixes (`#484`), CI separation of 15 pure-Python suites (`#485`), hollow fuzzers/`kcenon-soak.yml` linking (`#486`), Strategic ADR & LLVM unboxing (`#487`), cooperative async/`thread_system` executor (`#488`), clinical protocol depth (`#489`), and cross-platform/release readiness (`#490`).
