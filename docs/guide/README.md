# Salus User Guide

> **Language**: **English** | [한국어](README.ko.md)

A guide for anyone looking to write and run programs with the Salus prototype. It covers **only what actually works today**, and all 52 Salus examples included here are automatically verified against the live prototype compiler. All 43 runnable examples produce byte-identical results across the AST, MIR, and LLVM native executors, and all 9 error examples emit the indicated diagnostic on the marked line.

> **Prototype Scope**: Salus is at the design draft and prototype stage and cannot be used for medical device software or real patient data. See [Current Status](status.md) for what works today and [System Architecture](../architecture.md) for the end-to-end design.

![Salus Documentation Architecture & Reading Paths](../images/diagrams/docs-navigation-map.svg)

## Reading Order

### Core Learning Track

| Order | Document | Contents |
|---|---|---|
| 1 | [Getting Started](getting-started.md) | Building the prototype, first program, `check`/`run`/`test`/`build`, reading errors |
| 2 | [Language Tour](language.md) | Bindings, control flow, structs, enums, `match`, functions, pipelines, contracts, I/O, modules |
| 3 | [Types for Safety](safety.md) | UCUM units, coordinate frames, range types, code systems, `Phi<T>`, ownership/NLL, `Result`, panics |
| 4 | [Standard Library (`stdlib/salus`)](stdlib.md) | Reference to the 24 pure-Salus, medical domain, and C ABI runtime modules |
| 5 | [Concurrency](concurrency.md) | Tasks, channels, `for await`, `Arc`, CPU worker pools, virtual clock, schedule exploration |
| 6 | [Using the Tools](tools.md) | CLI workflows, `--engines=both`, traceability, `.salproj`, formatting, REPL |
| 7 | [Debugging and Execution Recording](debugging.md) | Multi-file MIR source debugger, live hot reload, encrypted execution record & replay |
| 8 | [Tutorial: Building an Infusion Rate Checker](tutorial.md) | End-to-end guided build using units, range types, `Result`, tests, traceability, and debugger |

### Reference & Evaluation Guides

| Guide | Contents |
|---|---|
| [Resolving Diagnostics](diagnostics.md) | Causes and fixes organized by `E_*` error code |
| [Quick Reference](cheatsheet.md) | One-page summary of syntax, CLI commands, and diagnostic codes |
| [Guide for C++ and Rust Developers](from-cpp-rust.md) | Shared foundations, key differences, and common transition pitfalls |
| [Frequently Asked Questions](faq.md) | Usable scope, installation, and design vs. prototype distinctions |
| [Glossary](glossary.md) | Language, verification gate, runtime, and medical informatics terminology |
| [Current Status](status.md) | Live prototype capability matrix, gate position, quality scores, and roadmap |

## Where to Start

| Situation | Start here |
|---|---|
| I want to run something in 5 minutes | [Getting Started](getting-started.md) |
| I know C++ or Rust; I just want to see what is different | [Guide for C++ and Rust Developers](from-cpp-rust.md), then [Types for Safety](safety.md) |
| I prefer learning by building rather than reading explanations | [Tutorial: Building an Infusion Rate Checker](tutorial.md) |
| I just want to quickly check syntax or command spelling | [Quick Reference](cheatsheet.md) |
| Terms in the docs (gate, claims register, MIR, etc.) are unfamiliar | [Glossary](glossary.md) |
| I ran into an error message | [Resolving Diagnostics](diagnostics.md) |
| I need to evaluate whether I can trust and use this project | [Current Status](status.md), [Frequently Asked Questions](faq.md#about-the-project) |
| I tried it before and only want to see what is new | [Current Status: Recent Changes](status.md#recent-changes) |
| I want to handle lab/diagnosis codes or measurement ranges as types | [Code Systems](safety.md#code-systems), [Range Types](safety.md#range-types) |
| I want to use it in VS Code | [Extension Guide](../../editors/vscode/README.md) |
| I want an AI to write Salus code for me | [Using the Tools](tools.md#delegating-code-to-ai) |

## Relationship to Other Documents

The documentation in this repository is split into three purposes. Reading them mixed together causes confusion like "it is in the docs, why does it not work?"

| Category | Documents | Nature |
|---|---|---|
| **Architecture & Hub** | [Docs Hub](../README.md), [System Architecture](../architecture.md) | Unified 4-layer stack, 3-engine execution model, and repository navigation map |
| **User Guide** | This folder | Task-oriented documentation of what works right now |
| **Detailed Usage & Examples** | [usage.md](../usage.md), [Examples Index](../../examples/README.md), [Extension Guide](../../editors/vscode/README.md) | Full prototype CLI options, categorized runnable projects, and VS Code / Antigravity extension usage |
| **Runtime & Ecosystem** | [kcenon Runtime ABI](../runtime/kcenon-runtime-abi.md), [TUI Architecture](../tui-architecture.md) | Native C ABI boundary, standalone C99 shims vs. opt-in `kcenon` C++20/C++23 adapters, and Tier-0 TUI design |
| **Design Documents** | [01](../01-concept.md)–[07](../07-regulatory.md), [Grammar](../../spec/grammar.ebnf) | Target design for the product. Many parts are not yet implemented |
| **Plans and Evidence** | [Roadmap](../08-roadmap.md), [Conservative Review](../09-conservative-review.md), [Claims Register](../../spec/claims.md), [Preregistrations](../prereg/) | What is verified, when, and how |

## Finding Examples

| What you want to learn | Example |
|---|---|
| First program | [`examples/hello.sal`](../../examples/hello.sal) |
| A small program end to end (input, error handling, tests, traceability) | Completed version in the [Tutorial](tutorial.md) |
| Units, coordinate frames, and protected values together | [`examples/prototype.sal`](../../examples/prototype.sal) |
| Three syntax exercises (packaging plan, temperature log, input classification) | [`examples/language/`](../../examples/language/README.md) |
| `match`, enums, pattern bindings | [`match.sal`](../../examples/match.sal), [`enum.sal`](../../examples/enum.sal), [`pattern_bindings.sal`](../../examples/pattern_bindings.sal) |
| Ownership and drop order | [`examples/guards.sal`](../../examples/guards.sal) |
| Contracts and arrays | [`contracts.sal`](../../examples/contracts.sal), [`arrays.sal`](../../examples/arrays.sal) |
| Optionals, range types, code systems, tuples, closures | See multi-module medical projects in [Examples Index](../../examples/README.md) (e.g., `vital_monitor`, `lab_pipeline`, `med_coding`) and inline examples in [Types for Safety](safety.md) and [Language Tour](language.md) |
| Channels, CPU jobs, timeouts | [`channel.sal`](../../examples/channel.sal), [`cpu_jobs.sal`](../../examples/cpu_jobs.sal), [`timeout.sal`](../../examples/timeout.sal) |
| Multi-file & medical domain projects | [`examples/modules/`](../../examples/modules/), [`examples/bag_timer/`](../../examples/bag_timer/), and 11 domain `.salproj` projects in [Examples Index](../../examples/README.md) |
| TUI, Hybrid CLI/TUI & architecture archetypes | [`examples/med_ops_tui/`](../../examples/med_ops_tui/README.md), [`examples/icu_dashboard_tui/`](../../examples/icu_dashboard_tui/README.md), [`examples/hybrid_tui/`](../../examples/hybrid_tui/README.md), [`examples/embedded_pid/`](../../examples/embedded_pid/README.md), and more in [Examples Index](../../examples/README.md) |
| DICOM communication (C-ECHO, C-STORE, query/retrieve) | [`examples/dicom/`](../../examples/dicom/README.md). Loopback and synthetic data only |
| Requirements traceability | [`traceability.sal`](../../examples/traceability.sal), [`traceability.salproj`](../../examples/traceability.salproj) |

Each example file has the run command and expected output in a trailing comment. Three files — `infusion_rate.sal`, `radiology_gateway.sal`, and `viewer_4panel.sal` — are product design examples and do not run today.

## Editing the Guide

Every `salus` code block in this folder is checked by the documentation verifier (`.github/workflows/design-docs.yml`). To run the same check locally before pushing, run the following from the repository root after editing examples:

```sh
python3 -B tools/doccheck/check.py --syntax
```

That command checks syntax and markers. To verify that examples behave as documented, build the prototype and run the test suite below. The `guide-examples` step of `python3 tools/verify.py --full` runs the same test.

```sh
make -C compiler/prototype
python3 -IB tests/doc/test_guide_examples.py
```

The rules enforced by this test are summarized below. [Check Rules](../../tools/doccheck/README.md) · [Test Source](../../tests/doc/test_guide_examples.py)

| What you write in an example | What the test checks |
|---|---|
| A complete file starting with a `module` declaration | Required for every example |
| A runnable example with `main` | Exit code and output match the expectation across AST, MIR, and native. If `clang++` is absent, only AST and MIR are compared and the test is reported as skipped |
| A `text` block immediately after the example (separated only by blank lines) | Expected output of a runnable example (combined stdout and stderr). If omitted, output must be empty |
| `// expect-error: CODE` | That diagnostic occurs on that line and nowhere else. If followed immediately by a `text` block, line, column, and message text are also checked |
| `// stdin: ACK\nSTOP\n` | Standard input passed at runtime. Only `\n`, `\r`, `\t`, and `\\` are interpreted |
| `// exit: 1` | Expected exit code. Defaults to 0 if omitted. Use `example.sal` as the source path in expected output |
| Unindented triple-backtick fences | Tildes, four or more backticks, and indented fences are rejected because they would cause the test to miss expected output |
| Example counts in the opening paragraph | Total, runnable, and error example counts must match reality. Update them whenever you add or remove an example |
