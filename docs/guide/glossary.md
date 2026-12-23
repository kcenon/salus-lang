# Glossary

> **Language**: **English** | [한국어](glossary.ko.md)

This glossary collects terms used across the repository's documentation, ordered by language terms, toolchain and implementation terms, project progress terms, and medical informatics terms. Definitions reflect how each term is used in this project.

## Language

| Term | Meaning |
|---|---|
| Ownership | The rule that a value has only one owning binding at a time. When the owner leaves scope, the value is released |
| Move | Transferring ownership of a value to another binding or function. Using the original binding afterward produces `E_MOVE` |
| Borrow | Granting access via `&` without transferring ownership. A shared borrow allows reading; an exclusive borrow (`&mut self`) allows writing |
| Borrow checking Phase 1 / Phase 2 | Phase 1 covers CFG NLL local `&T`/`&mut T` borrows, general & forwarded `&mut T` parameters, disjoint field borrows, `[T; N]` / `&mut Vec` indexing, and `&T` returns. Phase 2 covers storing references inside structs and task-spanning borrows (planned) |
| Destructor | `~Type() { ... }`. Runs once when the owner's lifetime ends. Multiple values are released in reverse creation order |
| RAII | The C++ idiom of tying resource acquisition and release to value lifetimes. Salus destructors follow this model |
| Receiver | The `self` parameter of a method: `&self` (read), `&mut self` (write), or `self` (takes ownership) |
| Associated function | A function inside a struct without a receiver, called as `Order::routine(7)` |
| Nominal type | A type distinguished by its name (and defining module) rather than structure alone. Range types and code systems follow this rule |
| Quantity with unit | A number carrying a unit, such as `5[mg]`, with type `f64[mg]` |
| Dimension and scale | Dimension is the kind of physical quantity (such as mass or time); scale is the difference between `mg` and `g`. Different dimensions cannot be mixed, and different scales require explicit conversion |
| Temperature point vs. difference | `Cel` and `[degF]` represent points on a scale, while `K` here represents a difference. Two temperature points cannot be added |
| Range type | A type encoding a value range, such as `type HeartRate = u16 in 0..=350;` |
| Code system type | `Code<Loinc>`, `Code<Snomed>`, `Code<Kcd<9>>`. Different code systems are distinct types |
| Protected value | A value wrapped with `Phi::new(...)`. Passing it to output, logs, or string interpolation produces `E_PHI` |
| Coordinate frame type | `Point3<Lps>`, `Point3<Ras>`. Distinguishes patient-based coordinate axis orientations at the type level |
| Optional value | A value that may be absent, written `T?` or `Option<T>` |
| Exhaustive `match` | A branch expression that compiles only when all cases are handled. Missing cases produce `E_MATCH` |
| Guard | An `if condition` attached to a `match` arm |
| Contract | Function precondition `pre(...)`, postcondition `post(...)`, and inline assertion `assert(...)`, checked at runtime |
| Panic | Halting execution on an unrecoverable error. Destructors of live values run, then the process exits with code 1 and diagnostic `E_RUNTIME` |
| Unwinding | Walking back up the call stack during a panic to run destructors |
| Task scope | `task::scope(...)`. A scope that does not finish until all tasks spawned inside it complete; tasks cannot outlive the scope |
| CPU job | Pure computation submitted with `s.spawn_parallel(...)`. Runs on worker threads in native builds |
| Owned future | `async move { ... }`. Deferred work that owns captured outer values |
| Virtual tick | The prototype's unit of time. Not a wall clock; advances to the next deadline only when no task is ready to run |
| `unsafe` | Block isolating `extern "C"` FFI or unchecked operations not guaranteed by the safe checker; requires `#[safety("...")] unsafe { ... }` rationale attribute |
| UB (Undefined Behavior) | Behavior whose result is unspecified by the language. Eliminating UB in safe code is a design goal |

## Implementation and Tools

| Term | Meaning |
|---|---|
| Prototype | The `salus` executable in `compiler/prototype`. An experimental implementation for testing language design, not a production release |
| Implementation (toolchain) | The complete system that checks and executes source code (checker, interpreters, compiler) |
| AST | Abstract Syntax Tree representing the syntactic structure of source code |
| MIR | Mid-level Intermediate Representation. A simplified form lowered from checked programs, used by the debugger, execution recorder, and native builds |
| Three engines | The AST interpreter, MIR interpreter, and LLVM native build |
| Semantic equivalence | The property that interpreters and native builds produce the same results for the same program. Both a design principle and the target of gate G2 |
| Differential testing | Running the same input across multiple engines and comparing results, performed by `salus test --engines=both` |
| Diagnostic | A single error line emitted by the toolchain: `file:line:column: [CODE] description` |
| Schedule | The order in which tasks are selected to run. Deterministic in the prototype |
| Schedule exploration | Executing a program across alternative task orderings to find failing schedules (`--explore-schedules`) |
| Schedule path | A string identifying a specific execution ordering (`v1.0/2.0/...`), replayed with `--schedule-path` |
| Execution recording | An encrypted file (`.salrec`) capturing a single execution, replayed with `salus replay` |
| Source store | A directory storing source revisions so sessions that edited function bodies during execution can be replayed |
| Hot reload | Replacing a function body during debugging (`reload`) |
| REPL | Interactive interpreter that evaluates expressions line by line (`salus repl`) |
| DAP | Debug Adapter Protocol, used by VS Code to communicate with the debugger |
| VSIX | Package file for a VS Code extension |
| `.salproj` | Project file specifying the entry source (`entry`), check scope (`checks`), and requirements list (`requirements`) |
| Requirements traceability | Finding which functions implement and which tests verify each requirement or risk-control ID (`salus trace`) |
| Change impact analysis | Finding functions changed between two commits and the tests to rerun (`trace --impact`) |
| doccheck | Tool (`tools/doccheck`) that checks claim tags and examples in documentation |
| Verification script | `tools/verify.py`. Runs the prototype's baseline verification cases in one command |
| Sanitizers | Runtime instrumentation for detecting memory errors and undefined behavior (ASan, UBSan) |
| Hardening | Build settings (`salus build --release`) enabling `-O3`, PIE, stack-protector, symbol stripping, and release trace/record guards (`CL-01`); binary signing is a separate release step |

## Project Progress

| Term | Meaning |
|---|---|
| Track L | The workstream building the language, implementation, and standard/medical libraries |
| Track M | The workstream building language-agnostic medical test assets (corpora, oracles, reference implementations). Remains useful even if Track L stops |
| Phases P0–P5 | Sequence of Track L phases: P0 syntax experiment, P1a types and simple borrows, P1b debugger, P2 native, P3 medical phase 1 (MVP), P3b PACS receive, P5 regulatory tooling. P4 (PACS query/retrieve) is post-v1 |
| Gate | A decision point determining whether to advance to the next phase, with predefined pass criteria and fallback actions |
| G0 | Kickoff gate. Passed |
| G1 | Investment decision gate. Decides whether to continue Track L based on remaining schedule estimates, alternative comparison, and development process. Participant comparison experiments against Rust are no longer a condition as of 2026-12-06 |
| G2 | Semantic equivalence gate. Checks that there are no discrepancies between interpreters and native builds |
| G3 / G3b | Gates for medical correctness (MVP) and the imaging gateway |
| G4 | Regulatory readiness gate. Passing it delivers v1 |
| v1 | The first toolchain capable of building Class A/B medical software (interface engine, PACS gateway) |
| MVP | First milestone: an interface receiving HL7 v2 ADT^A01, registering a FHIR Patient, and returning an ACK |
| Claims register | Table (`spec/claims.md`) indexing guarantee statements (`CL-01`...) with conditions, limits, verification means, and status |
| Guarantee statement | A statement asserting that the language or tooling always satisfies a given property |
| Design-only / Tested / Evidenced | Claim statuses: Design-only exists only in docs; Tested passes tests with independent expectations; Evidenced has recorded promotion after separate review |
| Preregistration | Recording and locking experiment or decision criteria before seeing results (`docs/prereg/`) |
| Hypotheses A / B | Hypothesis A: "fixing defects takes less time in Salus" (G1); Hypothesis B: "MVP implementation cost is comparable to or lower than alternatives" (G3) |
| Cross-review | Independent review conducted by a separate session from the one that authored the work |
| Technical rehearsal | Running procedures and tools beforehand without participants. Not counted as experimental results |
| Anomaly list | List of observed prototype defects and unresolved observations (`docs/anomalies.md`, `ANO-001`...) |
| Hazard analysis | Table documenting potential sources of harm and their controls (`spec/p0-hazards.md`, `HZ-...`) |
| Acceptance scenarios | Tests (`tests/acceptance`, `tools/acceptance.py`) written as user-facing Gherkin (`.feature`) scenarios checking how the toolchain rejects or handles each clause of a hazard control statement. Clauses without executable evidence are recorded as "no evidence" with a reason |
| Layer 1 coverage | Fraction of toolchain C++ source lines and branches executed by tests (`tools/coverage.py`). Distinct from Salus program coverage (Layer 2) |
| Quality metrics (Layer 1) | Automatically collected results of toolchain testing activities (suite failures, coverage, mutation score, open anomalies, etc., `tools/quality.py`). Does not include raw test counts |
| Mutation testing | Introducing small mutations one by one into toolchain source code to see whether tests catch them (`tools/mutate.py`). Surviving mutations indicate gaps in test coverage |
| Blocked | A state where the prototype cannot check a design-document example through to completion. Reducing the count is one of P1a's exit criteria |
| Design illustration | An example showing what the finished product aims to support. May not run today |
| Long-term roadmap | Post-v1 items (3D rendering, GUI, `import cpp`, Class C applicability, etc.) with no schedule |

## Medical Informatics and Regulation

| Term | Meaning |
|---|---|
| PHI | Protected Health Information: health-related information that can identify a patient |
| Synthetic data | Test data created without reference to real patients. Examples and tests in this repository use synthetic data exclusively |
| UCUM | Unified Code for Units of Measure. Spellings like `mg`, `mL/h`, `mm[Hg]`, and `[degF]` come from UCUM |
| LOINC | Code system for laboratory tests and clinical observations |
| SNOMED CT | Code system for clinical terminology |
| KCD | Korean Standard Classification of Diseases. Codes vary by edition |
| ISMP error-prone abbreviations | Abbreviations recommended against due to misreading risk. The prototype blocks `cc` |
| HL7 v2 | Format for exchanging patient and order messages between hospital systems, including ADT (admission/discharge/transfer) and ORM (orders) |
| MLLP | Framing protocol for sending HL7 v2 messages over TCP |
| ACK | Response acknowledging an HL7 message: AA (accept), AE (error), AR (reject) |
| FHIR | HL7's resource-based standard exchanging resources such as `Patient` and `ImagingStudy` over REST |
| DICOM | Standard for storing and transmitting medical imaging |
| PACS | Picture Archiving and Communication System |
| SCU / SCP | Service Class User (requester) and Service Class Provider (responder) in DICOM communication |
| C-ECHO / C-STORE / C-FIND / C-MOVE / C-GET | DICOM operations for connectivity check, storage, query, push-retrieve, and same-connection retrieve |
| AE | Application Entity: identifier for a participant in DICOM communication |
| LPS / RAS | Patient-based coordinate systems whose positive axes point Left-Posterior-Superior and Right-Anterior-Superior, respectively |
| Loopback | Communication restricted to the same machine. DICOM exercises in this repository use plaintext loopback only |
| IEC 62304 | Software lifecycle standard for medical devices, classifying software into safety classes A, B, and C |
| Safety class profile | Compiler-checked profile annotation (`#![safety_class(A\|B\|C)]`) enforcing Class A/B/C static rules across `typeck`, `modules`, and LLVM codegen (`#[init]`, `#[bounded(N)]`, `#[req]`) |
| Hazard / Risk control | A hazard is a potential source of harm; a risk control reduces that risk. Linked in source code via `#[risk_control("RC-...", hazard = "HZ-...")]` |
| SOUP | Software of Unknown Provenance: off-the-shelf software not developed for medical use, requiring evaluation before adoption |
| SBOM | Software Bill of Materials |
| Audit log | Record of who accessed or modified what. In the prototype, `trace::audit` writes to standard error |

## Where to Look Next

- Meanings of diagnostic codes: [Resolving Diagnostics](diagnostics.md)
- Phase and gate pass criteria: [Roadmap 8.3](../08-roadmap.md#83-dual-tracks-phases-and-gates)
- Claim status rules: [Claims Register](../../spec/claims.md)
- Korean terminology standard & linter: [Korean Terminology Guide](../korean-terminology.md)
