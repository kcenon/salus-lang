# Frequently Asked Questions

> **Language**: **English** | [한국어](faq.ko.md)

Answers to common questions from people encountering Salus for the first time. Supporting details live in [Current Status](status.md) and the [Roadmap](../08-roadmap.md). Unfamiliar terms are defined in the [Glossary](glossary.md).

## Quick Answer Summary

| Question | Short Answer |
|---|---|
| **Production / Patient Data Ready?** | **No.** Prototype in P3 (`G0`–`G2` passed; `G3`, `G3b`, `G4` and external reviews pending); synthetic data & experimentation only (`med.*` libs not yet certified). |
| **What are the default number types (`7 / 2` vs `7.0 / 2.0`)?** | Unconstrained bare integer literals default to `i32` (`7 / 2 == 3`); decimal/exponent literals and integer unit literals (`5[mg]`) default to `f64`. |
| **Why no auto `mg <-> g` conversion?** | Explicit `as f64[mg]` prevents hidden scale mistakes; `cc` is rejected (`E_UNIT`). |
| **Does `Phi<T>` provide security?** | Stops **accidental** explicit output/logging (`E_PHI`); not a guard against memory dumps or malicious exfiltration. |
| **Which engine should I run?** | `salus run` (AST) for speed, `--engine mir` for debugging/replay, `test --engines=both` before commits. |

## About the Project

### What is Salus?

A **design draft and prototype** of a safety-first systems programming language targeting medical systems (HL7 integration, PACS, medical imaging) first. It combines C++ value semantics and RAII with Rust-style ownership and `Result`, aiming to catch medical-domain mistakes — units, coordinate frames, protected health information (PHI) — in the type system. A core design principle is running the same program in an interpreter for debugging and building it to native code with identical results. [Concept](../01-concept.md)

### Can I use it in real work today?

No. Do not use it for medical device software, real patient data, or production environments. The reasons:

- Official stage is P3 (`G0`, `G1`, and `G2` passed; `G3`, `G3b`, and `G4` remain open).
- Of 78 claim statements in `spec/claims.md`, 19 are "Evidenced" in prototype scope, 36 are "Tested" (scope stated), and 23 remain "Design only". Even "Evidenced" applies to prototype-scope verification rather than product-certified binaries.
- Real participant experiments and reviews by medical-domain or regulatory experts stand at 0.
- Certified product medical libraries (`med.hl7`, `med.fhir`, `med.pacs`) do not exist yet (current standalone C99 shims and `kcenon` adapters are prototype runtime layers for synthetic data only).
- There are no syntax or behavioral compatibility guarantees.

It may be used for learning, evaluation, and language experimentation, with synthetic data only.

### When will v1 be released?

There is no fixed release date. Gates G0, G1, and G2 have passed; reaching v1 requires completing P3, P3b, and P5 and passing G3, G3b, and G4 (including external regulatory review, penetration testing, and clinical domain approval). [Roadmap Summary](status.md#roadmap)

### Could the project be discontinued?

Yes — though not for lack of participant observations. Gate G1 passed ("Continue", Decision #21 on 2026-12-17) after evaluating schedule bounds, alternative comparisons, and development process; a participant comparison experiment against Rust (with unit libraries and lints) was removed from G1's criteria on 2026-12-06 because recruiting participants for a solo project is impractical. However, if a participant experiment is run later and fails to meet the hypothesis, or if the project repeatedly fails to pass the same gate, the language track will stop and the medical testing assets (Track M: conformance corpus, oracle, reference implementation) will be wrapped up for use from other languages. Participant observations currently stand at 0, and the claim that the new language's diagnostics are easier to read has not been validated with human subjects. [G1 Decision Rules](../08-roadmap.md#88-alternative-review-must-it-be-a-new-language)

### Why build a new language instead of using Rust or C++?

The roadmap acknowledges that adding libraries and lints to existing languages achieves a large portion of the goal. Three things are proposed as unique value of a new language: handling units, coordinate frames, and PHI at the syntax and diagnostic level; making semantic equivalence between interpreter and native execution a design principle; and having the compiler understand safety classes, traceability, and SBOMs. Whether the first actually helps developers is a **hypothesis**. It was preregistered for a participant experiment, removed as a G1 condition as of 2026-12-06, and remains unverified with human subjects. [Alternative Review](../08-roadmap.md#88-alternative-review-must-it-be-a-new-language) · [Guide for C++ and Rust Developers](from-cpp-rust.md)

### Something is in the docs, but it does not run. Why?

Repository documentation falls into four categories. The imaging gateway example in the root README and examples in design documents [01](../01-concept.md)–[07](../07-regulatory.md) depict the **target product**, and many do not run today. This User Guide (`docs/guide/`) covers only what works right now; treat [Language Tour](language.md) as the baseline for runnable syntax. [Document Categories](README.md#relationship-to-other-documents)

### What are tags like `[CL-01]`?

Identifiers attached to guarantee statements. Every "always holds" claim is tracked in the [Claims Register](../../spec/claims.md) with its conditions, limitations, verification method, and status. A tagged statement is a guarantee the product aims to satisfy; check the status column in the register (Design only → Tested → Evidenced) to see whether it holds today.

### What is the license?

`salus-lang` and the nine `kcenon` C++20/C++23 ecosystem modules are unified under the **Apache License 2.0 with LLVM Exception** (`Apache-2.0 WITH LLVM-exception`). See [LICENSE](../../LICENSE), [NOTICE](../../NOTICE), and [TRADEMARKS.md](../../TRADEMARKS.md) for full license terms, attribution notices, and trademark guidelines. Bundled third-party SOUP components such as Monocypher (`compiler/prototype/third_party/monocypher/LICENCE.md`) and PicoSHA2 retain their upstream licenses; see [spec/soup-inventory.md](../../spec/soup-inventory.md) for the complete inventory.

## Installation and Environment

### What platforms are supported?

Tested POSIX environments are Linux x86-64 (`x86_64-unknown-linux-gnu`), Linux arm64 (`aarch64-unknown-linux-gnu`), and macOS arm64 (`aarch64-apple-darwin`, development host). Native Windows builds are unsupported and fail closed (`ADR-013`; use WSL2 or Linux Docker). [Prerequisites](getting-started.md#prerequisites) · [Container & Platform Tiers](../container.md#platform-support-tiers)

### Is `clang++` strictly required?

Any C++20 compiler (`clang++` or `g++`) can build the `salus` prototype itself. `clang++` is required for `salus build` and the native leg of `salus test --engines=both`. Without it, only the interpreters (`run`, `debug`, `repl`) are available. Point to a compiler at another path with the `SALUS_CLANGXX` environment variable.

### Are there installers or packages?

Release archives (`.tar.gz` with `./install.sh`), multi-architecture container images, and `.vsix` VS Code extension packages are built for POSIX targets, or you can build directly from source with `make -C compiler/prototype`. System package manager repositories (`apt`, `brew`) do not exist yet. [Installing a Prebuilt Release](getting-started.md#installing-a-prebuilt-release) · [Using VS Code and Antigravity](getting-started.md#using-vs-code-and-antigravity)

### How do I verify my installation works?

Run `python3 -IB tools/verify.py` from the repository root. It succeeds when the final summary reports automated verification passing with all 58/58 verification cases passing.

### What about editors other than VS Code?

Only a VS Code extension exists. In other editors, run `salus check --max-errors 50 file.sal` in a terminal for diagnostics and `salus fmt` for formatting. `salus inspect` outputs symbol and type information as JSON, so custom editor integrations can be built on top of it.

## Using the Language

### Why is `7 / 2` equal to `3` while `7.0 / 2.0` is `3.5`?

Unconstrained bare integer literals default to `i32` (and adapt to constrained local integer or float types within a function body). Literals with a decimal point or exponent (`7.0`, `2e3`) default to `f64`. Mixing a dynamic `f64` binding or decimal literal with an `i32` operand produces `E_TYPE` (`operator … needs two i32 operands … got f64 and i32`). [Integers and Floats](language.md#integers-and-floats)

### Why does Salus not convert `mg` and `g` automatically?

So that the conversion direction is explicit in code. Automatic conversion is convenient, but hides the resulting unit and precision from the reader. Write the conversion explicitly on one side, such as `0.75[g] as f64[mg]`. [Unit Quantities](safety.md#quantities-with-units)

### Can the remainder operator `%` be used on floats?

No. `%` applies only to two unitless integer operands of the same type (`i32`, `i64`, `u32`, or `u64`). The sign follows the left operand (`-7 % 3` is `-1`), and dividing by 0 halts with `E_RUNTIME`, just like `/`. Using `%` on `f64`, `f32`, or unit quantities produces `E_TYPE` or `E_UNIT`. Floating-point remainder is not specified by the design, so the prototype rejects it. [Integers and Floats](language.md#integers-and-floats)

### How do I parse a string into a number?

Use `strings::parse_i32` / `strings::parse_i64` from `stdlib/salus/strings.sal` (returning `i32?` / `i64?` or `Result`) or the built-in `text::parse_i32` / `text::parse_i64` functions. For fixed symbolic tokens, `match` remains idiomatic as shown in the [Tutorial](tutorial.md#step-4-reading-input-and-adding-tests).

### Passing a struct triggered `E_MOVE`.

Structs move ownership when passed as arguments or assigned to another binding. For read-only access, declare the parameter as `&T` and borrow with `&value`. Alternatively, have the function take the value and return it back. [Ownership and Moves](safety.md#ownership-and-move)

### I cannot use outer variables inside a closure.

`|x| …` closures and local functions do not capture outer local variables (`E_BORROW`). Pass needed values as parameters, or transfer ownership into the closure with `move |x| …`. [Closures](language.md#capturing-closures-and-pipes)

### `check` passed, but `build` or `run --engine mir` failed with `E_MIR`.

The MIR lowering pass does not yet support that construct. It runs on the AST interpreter (`salus run`, including `run --record` and `replay --engine ast`), while interactive debugging (`salus debug`) and native compilation (`salus build`) use MIR; rewrite that construct into a supported form to use them.

### How do I show error details to the user? When `main` returns `Err`, only one line is printed.

When `main() -> Result<void>` returns `Err`, it prints only the fixed line `salus: [E_MAIN_ERR] main returned Err` and exits with code 1. To report the cause, `match` the error inside `main` and print it yourself. [When main returns Err](diagnostics.md#when-main-returns-err)

### When should I use panics versus `Result`?

Return `Result` for failures the caller can handle (invalid input, out-of-range values). Panic for situations representing program bugs (contract violations, out-of-bounds indices, overflow). Panics cannot be caught to continue execution. [Panics](safety.md#panics-unrecoverable-errors)

## Medical Features

### Can I use HL7, FHIR, or DICOM libraries?

No certified product libraries exist yet. The `med.hl7`, `med.fhir`, and `med.pacs` examples in the README and design docs are design illustrations. For prototyping and synthetic-data testing, the repository provides:

- Standalone C99 runtime shims (`stdlib/salus/*_shim.c`) and optional `kcenon` C++20/C++23 static-link adapters (`runtime/adapters/kcenon_*.cpp`) behind 9 `extern "C"` headers in `runtime/abi/salus_rt_*.h` covering TLS/HTTPS, SQLite WAL, DICOM Part 10 / PS3.15 de-identification, HL7 v2 / MLLP, framing, audit/log observability, and built-in crypto primitives. [kcenon Runtime ABI](../runtime/kcenon-runtime-abi.md)
- An HL7 ADT A01 rehearsal emitting ACK, FHIR Patient, and audit records. [M2 A01](../prereg/m2-a01-equivalence.md)
- DICOM loopback exercises (C-ECHO, uncompressed CT C-STORE, Study Root C-FIND/C-MOVE/C-GET) and 7 DICOM/FHIR/3D acceptance projects. [Examples Index](../../examples/README.md) · [`examples/dicom/`](../../examples/dicom/README.md)

### Does wrapping data in `Phi` keep patient information secure?

No. `Phi` prevents **accidental** explicit flow of protected values into stdout, logs, and string interpolation at compile time. It is not a security boundary against intentional exfiltration, memory dumps, or external observation. Audited `.reveal(reason)` unwrapping is implemented across the prototype compiler engines (disallowed in `Phi::map` closures and checked against direct log output), while clinical `med.phi` hospital audit-store enforcement remains part of P3/P5 product libraries. [Protected Values](safety.md#protected-values-phi)

### If `loinc!("2345-7")` compiles, is it a valid code?

It means the syntax and Mod 10 check digit are valid. It does not check whether the code actually exists in the terminology or is active in the current release. [Code Systems](safety.md#code-systems)

### Should range types use clinical normal ranges?

No. Set the bounds to the **range the device can produce**. Narrowing to clinical normal ranges would reject genuinely critical measurements. [Range Types](safety.md#range-types)

### Does Salus satisfy standards like IEC 62304?

There is no evidence to claim compliance. Pre-qualification CLI commands (`salus sbom`, `salus provenance`, `salus evidence`) and `tools/qualification_kit.py` exist in prototype scope, while formal P5 regulatory validation, external regulatory review, and penetration testing are still pending. Today's requirements traceability (`salus trace`) checks static ID links and prototype coverage matrices. Even the target design only aims to "assist IEC 62304 development" — regulatory compliance must be demonstrated by the organization building the product. [Regulatory](../07-regulatory.md)

### Can I use execution recording (`--record`) with real data?

No. Recording files are encrypted, but `--embed-input` embeds the raw consumed input inside the recording. This feature is for reproducing bugs with synthetic data. [Recording and Replay](debugging.md#recording-and-replay)

## Tools

### There are three execution engines — which one should I use?

`salus run` (AST) is fastest for day-to-day runs and supports `--record` / `replay --engine ast`. The interactive debugger runs on the MIR interpreter, and non-release `salus build` executables also support `--record` (blocked in `--release` per `CL-01`). `salus build` produces a standalone executable that runs without source files. Before committing, run `salus test --engines=both` to verify all three agree. [Choosing an Execution Mode](tools.md#choosing-an-execution-mode)

### I got `E_TEST_DIFF`. Is my code wrong?

Usually not. It means the same test produced different results across the three executors, which is likely a bug in the compiler/runtime. Report the source and all three outputs together. Known issues are listed in the [Anomaly List](../anomalies.md).

### How do I find intermittent concurrency bugs?

`salus run --engine mir --explore-schedules file.sal` varies task scheduling choices to find a failing order. Pass the path from the report to `--schedule-path` to reproduce that exact schedule or open it in the debugger. [Exploring Schedules](concurrency.md#exploring-all-possible-schedules)

### How is the compiler/runtime itself tested?

`python3 tools/verify.py --full` runs the unit, CLI, documentation, and three-engine comparison suites in sequence. In addition, there are line/branch coverage for the implementation source (`tools/coverage.py`), mutation testing (`tools/mutate.py`) that injects faults to check test sensitivity, and acceptance scenarios (`tools/acceptance.py`) that exercise hazard control statements clause by clause and flag clauses lacking execution evidence. `tools/quality.py` collects these results into one table with provenance. [Testing the Implementation](../08-roadmap.md#testing-the-implementation-itself)

### Running mutation tests triggers macOS crash reports.

Those reports are generated by macOS when a deliberately mutated copy of the compiler/runtime crashes with SIGSEGV or SIGABRT under `tools/mutate.py`. That is expected behavior for the mutation tool and does not affect mutation verdicts. Instructions for disabling the crash dialog are in [Usage](../usage.md#running-mutation-testing-on-toolchain-sources). If a crash report appears during tests outside the mutation tool, it may be a bug in the implementation or test suite — report it following "I found a bug or documentation error" below.

### Can I ask an AI to write Salus code?

Yes. Because there is very little training data for Salus, include the module declaration, function signatures (with types and units), and boundary conditions in your prompt. Check the output with `salus check --library` and run boundary tests with `--engines=both`. Attaching the [Quick Reference](cheatsheet.md) to the prompt also helps. [Delegating Code to an AI](tools.md#delegating-code-to-ai)

## Reporting Problems

### I found a bug or documentation error.

Report it to the repository owner with the following information:

1. Commit hash from `git rev-parse --short HEAD`
2. Operating system and compiler version
3. Minimal `.sal` file reproducing the issue (including its `module` declaration) and any input
4. Exact command run, actual output, and expected output
5. If executors disagree, the output of each of `salus run`, `salus run --engine mir`, and the built executable

When committed behavior diverges from the specification, claims register, or documented expectations, it is logged with a numbered entry in the [Anomaly List](../anomalies.md) with severity and status (Open, Pending Verification, Closed, Environment Limited). The workflow is described in [Roadmap: Defects and Change Handling](../08-roadmap.md#handling-defects-and-changes).

### I want to edit the guide.

Every `salus` code block in `docs/guide/` is checked by the doc checker and example test suite in CI (`.github/workflows/`). Before pushing edits, run `python3 -B tools/doccheck/check.py --syntax` and `python3 -IB tests/doc/test_guide_examples.py` locally. [Editing the Guide](README.md#editing-the-guide)
