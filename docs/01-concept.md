# 01. Concept: Why We Build Salus

> Salus's answer to the question posed by Chapter 1 of the book, "So, What Kind of Language Should We Build?" (「さあ、どんな言語を作ろう」).

## 1.1 Starting Point: Recurring Incidents in Medical Software

| Recurring Problem | Typical Examples | Conventional Approaches | Salus's Approach |
|---|---|---|---|
| Memory errors | Buffer overflows, use-after-free. Microsoft (2019) reported that roughly 70% of annual CVEs, and Chromium (2020) reported that roughly 70% of high-severity and above security bugs, stem from memory safety issues | Relying on coding guidelines (MISRA, etc.) and static analysis | Prevented at compile time through ownership and borrowing rules |
| Unit and scale confusion | 1000x overdose from confusing mg and mcg; confusing mL/h and mL/min | Variable naming conventions such as `dose_mg` | Units are part of the type. Type checking cannot reach confusion in on-screen display and user input, so display and input policies in `med.units` mitigate those ([08](08-roadmap.md) 8.14) |
| Coordinate and orientation confusion | Left-right flip, mixing LPS and RAS, slice ordering errors | Code review and manual testing | Coordinate systems are part of the type |
| PHI leakage | Patient data left in logs, crash dumps, or debug output | Post-hoc masking and log review | Make `Phi<T>` a type that cannot be printed |
| Repeated standards implementations | Rewriting HL7 and DICOM parsers per project and repeating the same bugs | Thin wrappers over large C++ libraries | Verified standard libraries; types generated from schemas |
| Observability vs. security conflict | Debug logging and symbols left in release builds | Developers manually managing build flags | Structural separation via dual interpreter/compiled execution modes |
| Regulatory artifact burden | Manually maintaining traceability matrices and SOUP lists | Spreadsheets | Automatically generated from code attributes and builds |

## 1.2 One-Sentence Concept

> **A language for safely describing the flow of medical data: completely inspectable during development, with no inspection window built into the release artifact in the first place.**

A release artifact cannot be made "impossible for anyone to inspect." With administrator privileges and analysis tools, even machine code can be observed. What Salus guarantees is that the language and toolchain do not embed observation facilities into the release binary ([04](04-dual-execution.md) 4.5.2). [CL-01]

![Salus Design Pillars for Clinical Software](images/diagrams/concept-pillars.svg)

## 1.3 What We Took from the Book

| Book Topic | Application in Salus |
|---|---|
| Ch. 1: The value of building your own language | The problem list in 1.1 serves as the rationale for every subsequent design decision |
| Ch. 1: Language processor architecture, virtual machines | An interpreter, compiler, and VM coexist in a single toolchain, sharing the same frontend and the same MIR ([04](04-dual-execution.md)) |
| Ch. 1: Introduction to language design | Lock down the concept, principles, and priority order among principles first; derive syntax from them (1.4) |
| Ch. 2: Design and implementation of Streem, abstract concurrent programming | Treat medical data (image ingestion, HL7 messages, vital signs) as **streams**. Abstract concurrency with `\|>` pipelines and per-stage tasks ([02](02-syntax.md)) |
| Streem: shell-like model and influence from functional languages such as Erlang | Pass messages instead of sharing mutable state. In Salus, the compiler enforces this through **ownership transfer**. The supervision-tree failure model comes from the same lineage ([03](03-safety.md)) |
| Streem repository implementation style: lex/yacc grammar to syntax tree to interpreter | Experiment rapidly in P0 with a parser generator and grow upward from a tree-walking interpreter ([08](08-roadmap.md)) |

The scope of these sources is as follows:

- For the book's table of contents, only the section titles of Chapters 1 and 2 were verified (Nikkei BP and honto bibliographic records).
- Contents from Chapter 3 onward and the Korean edition's bibliographic details were not verified.
- The two Streem-related rows in the table were drawn from the Streem repository and public materials rather than the book itself.

## 1.4 Design Principles

1. **Safe by default.** Dangerous operations remain possible, but they must be written visibly using `unsafe`, `reveal`, `#[allow(plaintext, …)]`, and similar markers. Changing a default requires both a keyword and a rationale.
2. **Enable C++ developers to read concise Salus code and review AI-authored code.** Salus builds on braces, modules, RAII, templates/concepts, and `constexpr`. Developers learn `fn`, `let`/`var`, `match`, and borrowing rules, while reducing boilerplate through type inference and expression return values. When expressing the same behavior and safety guarantees, Salus favors notation whose default-formatted full source is short and makes ownership, units, and errors easy to read. C libraries interoperate through the C ABI (C++ header interop is on the long-term roadmap). [Authoring criteria and verification cases](02-syntax.md#is-the-syntax-familiar-to-c-developers)
3. **One semantics executed by two engines.** A program that passes in the interpreter produces the same result after compilation, provided it is deterministic, free of UB, and evaluated along actually executed paths ([04](04-dual-execution.md) 4.6) [CL-02]. No feature that breaks this property is admitted.
4. **Express domain concepts as types.** Many medical errors come from "same number, different meaning." Therefore units, coordinate systems, PHI, and code systems are distinguished by type. However, no medical-specific keywords are added to the core syntax; domain knowledge belongs to libraries and types.
5. **Design for failure.** A recoverable panic in a task linked to a supervisor first notifies the supervisor and then unwinds that task [CL-76]. The product defines the safe-state action. Because double panics, stack overflow, or out-of-memory conditions can terminate the handler path, the last resort lives in a watchdog outside the language. [Failure model](03-safety.md#310-failure-model-from-panic-to-safe-state)
6. **Obtain part of the regulatory deliverables as a byproduct.** Traceability matrices, SOUP/SBOM, and audit logs emerge automatically from code and builds. However, they do not replace artifacts that require human judgment, such as risk management files, architecture documents, and requirements specifications.
7. **Preserve the joy of concise code.** Apply Ruby's "programmer happiness" to medical standards work as well. HL7, DICOM, and FHIR tasks should take only a few lines, with libraries and derives handling the boilerplate.

### Priority When Principles Conflict

`Safety (preventing patient harm) > Semantic Equivalence (both engines) > Explicitness > Performance > Conciseness`

| Conflict Scenario | Winning Principle | Concrete Rule |
|---|---|---|
| Integer overflow in release binaries | **Safety > Performance** | Overflow checks remain enabled in release builds even at runtime cost. [CL-06] |
| Convenience vs. unit precision/safety | **Explicitness > Conciseness** | Class C modules forbid implicit unit-scale conversion; require explicit `as`. |
| Stripping `dev::` APIs only in release | **Equivalence > Conciseness** | `dev::` APIs are forbidden in product modules across all build modes ([02](02-syntax.md) 2.14). [CL-20] |

- Overflow checks remain enabled in release builds even at the cost of performance (Safety > Performance). [CL-06]
- Automatic unit conversion is convenient, yet Class C modules require explicit conversion (Explicitness > Conciseness).
- `dev::` debug APIs cannot be used in product modules at all. Silently stripping them in release builds would diverge the semantics of the two engines, and rejecting them only in release builds would make the debugged source differ from the deployed source (Semantic equivalence > Conciseness, [02](02-syntax.md) 2.14). [CL-20]

Salus usability is compared across complete source files performing the same task. In an AI-generated draft, the first points a human reviewer checks are the types and units at function boundaries, where resources change ownership, and where job classes and results are awaited. Loop indices and intermediate variables are used only when needed for those judgments. In a rehearsal comparing two tasks twice each, the total default-formatted source across four `for` implementations was 25.0% shorter than the four corresponding `while` implementations. [Conditions and raw data](prereg/ai-authoring.md)

## 1.5 Name

- **Salus** is the Roman goddess of health and well-being, and the Latin word for health, safety, and deliverance. The two core requirements—"medicine" and "safety"—are captured in one word.
- The source file extension is `.sal` and the CLI is `salus`. Team-shared entry files and verification scopes are declared in an optional `.salproj` file. [Project example](../examples/traceability.salproj)

## 1.6 Target Scenarios

| Scenario | Example | Primary Features Used |
|---|---|---|
| Image viewer (long-term roadmap) | Desktop/web (wasm) 4-panel MPR/3D viewer | `med.render`, `med.image`, DICOMweb |
| PACS gateway | Receive from modalities, archive, and register in FHIR | `med.pacs`, `med.fhir`, pipelines |
| Interface engine | Transform and route between HL7 v2 and FHIR | `med.hl7`, `med.fhir`, supervisors |
| Medical device control (long-term roadmap) | Infusion pump / patient monitor control logic (IEC 62304 Class C). Kept strictly as design demonstrations and research until the toolchain is qualified | Unit/range types, contracts, Class C profile |

v1 is a toolchain targeting interface engines and PACS gateways (IEC 62304 Class A/B) first. Image viewers and medical device control are long-term roadmap items ([08](08-roadmap.md) 8.12, 8.13).

## 1.7 Non-Goals

- **Not a garbage-collected language.** Deterministic RAII deallocation prevents GC pauses from interrupting rendering frames or device control loops, though bulk deallocation of large data structures or allocator latency can still occur. [CL-34]
- **Not a dynamically typed scripting language.** The interpreter executes only programs that have passed all static checks. [CL-62]
- **Not aiming for C++ source compatibility.** Interoperability starts with the C ABI. C++ header-level interoperability follows the Carbon/Swift path, which is a major challenge in its own right and is deferred to the long-term roadmap ([08](08-roadmap.md) 8.13).
- **No runtime `eval` or dynamic code loading.** This minimizes the attack surface of compiled artifacts. [CL-20]
- **The language does not replace regulatory approval.** It only automates artifact generation and makes it consistent.

---
> **Language**: **English** | [한국어](01-concept.ko.md)
