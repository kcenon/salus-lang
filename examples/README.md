# Salus Examples

> **Language**: **English** | [한국어](README.ko.md)

This directory contains runnable single-file exercises, multi-module `.salproj` domain projects, architecture archetypes, Tier-0 deterministic TUI apps, DICOM/FHIR acceptance examples, and target-product design illustrations. See the [System Architecture Guide](../docs/architecture.md) for how each tier exercises the language core, safety types, and runtime C ABI.

Build, execute, and verify all examples from the repository root:

```sh
make -C compiler/prototype -j
compiler/prototype/build/salus test --engines=both examples/logic.sal       # 3-engine parity check
compiler/prototype/build/salus verify examples/vital_monitor/vital_monitor.salproj
python3 -IB tests/prototype/test_examples_e2e.py                             # Build, execute & verify all 85 runnable examples
make -C compiler/prototype test                                              # Full compiler, example & E2E verification target
python3 -IB tools/verify.py --full                                           # Full repository verification (includes examples & examples-e2e)
```

`tests/prototype/test_examples.py` checks 3-engine parity, formatting, library modules, and `.salproj` verification, and `tests/prototype/test_examples_e2e.py` automatically builds (`--release` by default for `58` `run` examples, with traced cases built non-release; both Debug and `--release` for `27` `network` examples), executes, and verifies outputs across all **85 runnable examples** (`58` `run` + `27` loopback MLLP/DICOM/hospital gateway, real `.dcm` de-identification CLI, `salus.db` StgCmt journal CLI, filesystem vault, PTY TUI, and freestanding `--no-salus-runtime`).

| Tier | Verification Command | What It Demonstrates |
|---|---|---|
| **1. Single-file exercises** | `salus test --engines=both <file.sal>` | Syntax, contracts, RAII drop ordering, async channels, CPU jobs, traceability |
| **2. Medical `.salproj` projects (11)** | `salus verify <dir/proj.salproj>` | Multi-module UCUM units, `Lps`/`Ras` frames, `Phi<T>`, coding validators, `task::supervise`, `stdlib/salus/` |
| **3. Architecture archetypes (6)** | `salus verify` / `emit-llvm --no-salus-runtime` | Embedded kernel, pure library, replayable CLI, MLLP bridge, atomic vault, batch workers |
| **4. TUI & Hybrid CLI/TUI apps (4)** | `salus verify <tui.salproj>` | Deterministic framebuffer UI (`ADR-011`) and pure-Salus [`salus.tui`](../stdlib/salus/tui.sal) cell-diff / hybrid CLI+TUI |
| **5. DICOM & v1.1/v1.2 suites** | `salus verify` / `tests/dicom/` | Loopback DIMSE C-ECHO/C-STORE/Q-R plus MWL, StgCmt, MPPS, FHIR IG/R5 & 3D volume |
| **6. Design illustrations (3)** | `python3 -B tools/doccheck/check.py --syntax` | Future target product syntax (non-runnable) |

## 1. Single-File Language Exercises

Run any file with `compiler/prototype/build/salus run <file>` or compare AST, MIR, and native with `salus test --engines=both <file>`:

| Example | Topic |
|---|---|
| [hello.sal](hello.sal), [prototype.sal](prototype.sal) | First program; unit quantities, RAS/LPS coordinate transform, and `Phi` basics |
| [integers.sal](integers.sal), [branches.sal](branches.sal), [logic.sal](logic.sal), [fibonacci.sal](fibonacci.sal) | Integer arithmetic, branching, short-circuit logic, recursion, structs |
| [match.sal](match.sal), [enum.sal](enum.sal), [pattern_bindings.sal](pattern_bindings.sal), [string_patterns.sal](string_patterns.sal) | Exhaustive `match`, enum destructuring, `if let` / `let ... else`, string patterns |
| [loops.sal](loops.sal), [batch_latency.sal](batch_latency.sal), [arrays.sal](arrays.sal) | `while let`, `for` ranges/arrays, `var` accumulation |
| [contracts.sal](contracts.sal), [guards.sal](guards.sal), [cleanup_panic.sal](cleanup_panic.sal), [reply_balance.sal](reply_balance.sal) | `pre`/`post` contracts, RAII drop ordering on normal return and panic, and `--trace-result` / `--record` replay |
| [temperature.sal](temperature.sal) | Temperature scale points (`Cel`, `[degF]`) vs. signed intervals (`K`) and explicit `Cel::from_absolute` |
| [channel.sal](channel.sal), [cpu_jobs.sal](cpu_jobs.sal), [windowed_jobs.sal](windowed_jobs.sal), [timeout.sal](timeout.sal), [atomic.sal](atomic.sal), [lost_update.sal](lost_update.sal) | Async tasks, channels, prioritized CPU jobs, virtual clock timeouts, atomics, schedule exploration |
| [traceability.sal](traceability.sal) / [traceability.salproj](traceability.salproj) | Requirement/risk-control traceability (`salus trace`, `salus verify`) |
| [language/](language/README.md) | Three introductory syntax and unit exercises (packaging plan, cold storage, inspection log) |
| [modules/](modules/), [bag_timer/](bag_timer/) | Multi-file local module imports, visibility, and verification |

## 2. Medical Domain Projects (`.salproj`)

All eleven multi-module domain projects verify across AST, MIR, and native via `compiler/prototype/build/salus verify <project.salproj>`:

| Project | Highlights |
|---|---|
| [vital_monitor/](vital_monitor/README.md) | Range types, temperature, blood pressure, LOINC/SNOMED/KCD-9 codes, `Phi` auditing |
| [lab_pipeline/](lab_pipeline/README.md) | Generic structs, `Vec` filtering, pipes (`\|>`), tuples, `Option<T>`, dilution units |
| [ct_registration/](ct_registration/README.md) | Explicit `Point3<Lps>` / `Point3<Ras>` transforms, slice ranges, landmark QC |
| [hl7_triage/](hl7_triage/README.md) | HL7 pipe-delimited parsing, `Phi` isolation, parallel CPU jobs, `timeout_at` |
| [device_supervisor/](device_supervisor/README.md) | `task::supervise` restart budgets, `Arc<T>`, `AtomicI32`, RAII interlocks |
| [med_coding/](med_coding/README.md) | `loinc::parse` / `snomed::parse` / `kcd8::parse` / `kcd9::parse`, `concept`/`impl`, `#[derive(Clone)]` |
| [telemetry_frame/](telemetry_frame/README.md) | Owned `Bytes` buffers, big-endian codecs, checksum verification, waveform stats |
| [infusion_pump/](infusion_pump/README.md) | Composite UCUM units (`mg/kg`, `mg/mL`, `mL/h`), DERS guardrails, RAII valve clamps |
| [dicom_deid/](dicom_deid/README.md) | PS3.15 `Phi` de-identification, UID/SOP/Transfer Syntax allow-lists, Part 10 preamble checks |
| [pacs_router/](pacs_router/README.md) | AE Title validation, `Phi`-isolated MWL matching, `task::supervise` C-STORE retry & fanout |
| [hospital_gateway/](hospital_gateway/README.md) | `stdlib/salus/` (`hl7`, `fhir`, `json`, `workflow`) + live TLS 1.3 mTLS, SQLite WAL & hash-chained audit |

## 3. Architecture Archetypes

| Project | Archetype |
|---|---|
| [embedded_pid/](embedded_pid/README.md) | Runtime-free embedded PID kernel (`salus emit-llvm --no-salus-runtime`) |
| [clinical_math_lib/](clinical_math_lib/README.md) | Library package without `main()` (`salus check --library`, `salus repl`) |
| [audit_stream_cli/](audit_stream_cli/README.md) | Stdin pipe CLI with deterministic `--record --embed-input` / `salus replay` |
| [mllp_bridge/](mllp_bridge/README.md) | HL7 v2 MLLP loopback TCP bridge |
| [report_vault/](report_vault/README.md) | Atomic non-overwriting file vault (`file::publish_new`, `file::read`) |
| [signal_batch/](signal_batch/README.md) | Parallel CPU worker-pool biosignal batch engine (`--job-workers auto`, `--explore-schedules`) |

## 4. Tier-0 Deterministic TUI Apps ([ADR-011](../docs/tui-architecture.md))

| Project | Highlights |
|---|---|
| [med_ops_tui/](med_ops_tui/README.md) | Quarantine reconciliation TUI with `Phi<str>` surrogates, side-by-side gates, idle lock, and `salus.tui` live cell-diff UI |
| [icu_dashboard_tui/](icu_dashboard_tui/README.md) | Multi-bed ICU vital monitor with alarm priorities, CJK width calculation, paired badges, and `salus.tui` live UI |
| [viewer_state_tui/](viewer_state_tui/README.md) | 4-panel image viewer state model with `Lps`/`Ras` transforms, W/L presets, patient-switch masking, and `salus.tui` live UI |
| [hybrid_tui/](hybrid_tui/README.md) | Pure-Salus hybrid CLI + TUI deploy picker (`salus.tui` + `salus.cli`) switching cleanly between scripted CLI and interactive cell-diff TUI |

## 5. DICOM Loopback & v1.1/v1.2 Acceptance Examples

- [dicom/](dicom/README.md): Loopback C-ECHO, uncompressed CT C-STORE, and Study Root C-FIND/C-MOVE/C-GET verified against `pynetdicom` and `DCMTK` (synthetic data, plaintext loopback only).
- Acceptance projects: [dicom_mwl/](dicom_mwl/README.md), [dicom_stgcmt/](dicom_stgcmt/README.md), [dicom_mpps/](dicom_mpps/README.md), [fhir_ig_validator/](fhir_ig_validator/README.md), [fhirpath_subset/](fhirpath_subset/README.md), [fhir_r5_compat/](fhir_r5_compat/README.md), [volume_3d_measure/](volume_3d_measure/README.md).

## 6. Target-Product Design Illustrations (Non-Runnable)

Three files illustrate target v1/long-term product syntax and are syntax-checked by `python3 -B tools/doccheck/check.py --syntax` rather than executed on the prototype:

- [infusion_rate.sal](infusion_rate.sal)
- [radiology_gateway.sal](radiology_gateway.sal)
- [viewer_4panel.sal](viewer_4panel.sal)
