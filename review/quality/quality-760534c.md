# Toolchain Quality Metrics Snapshot (2027-01-01, `develop @ 760534c`)

> **Language**: **English** | [한국어](quality-760534c.ko.md)

Clean working-tree full-TCB snapshot at commit `760534c0a1ed0ff977b0fe418786d1a872246c90` (`dirty: []`, `clean: true`, `0` omitted `.cpp`/`.c` TCB source files, `27` header-only `.hpp` items with no executable regions outside the coverage denominator) after landing post-M23 deliverables (`#628`–`#636`): protected PACS v2 client, ADR-017 Gate 2 default persistent MIR REPL, C99 shim and TCB coverage remediation, 78/78 claim verification (`0 Design only`), 23/23 P0 hazard completion (`240/240` acceptance scenarios), MIR Precision Mode (`--precise`), Wave 2 claim sub-scope closures, and Wave 3 verification depth expansion. Raw machine data lives in [quality-760534c.json](quality-760534c.json) and [coverage-760534c-default.json](coverage-760534c-default.json), alongside the full machine-generated Korean table in [quality-760534c.ko.md](quality-760534c.ko.md). Prior baselines: [quality-8390517.md](quality-8390517.md), [quality-d7163dc.md](quality-d7163dc.md), [quality-bd0cb19.md](quality-bd0cb19.md), [quality-9310a8e.md](quality-9310a8e.md), [quality-c2097b6.md](quality-c2097b6.md), and [quality-d41e7d1.md](quality-d41e7d1.md).

## Measured Snapshot Summary (`760534c`)

| Metric | Observed Result | Source | Status |
|---|---|---|---|
| **Full-TCB Line Coverage (36-Suite + 5 C99 Shims Gate)** | **`83.3%` (`85735 / 102929`, JSON `83.30%`)** across `130` measured files (`119` C++20 compiler/runtime TUs — `77` `.cpp` and `42` `.hpp`, including all `23` `RT_SOURCES` via `libsalus_rt_cov.a` at `83.23%` lines `8550 / 10273` / `64.39%` branches `4349 / 6754` — plus all `11` executable `stdlib/salus/*.c` C99 shim TUs at `77.92%` lines `9952 / 12772` / `61.06%` branches `6782 / 11108`; `0` omitted `.cpp`/`.c` files, `0` excluded tests) | [coverage-760534c-default.json](coverage-760534c-default.json) | Measured (`760534c`) |
| **Full-TCB Branch Coverage (36-Suite + 5 C99 Shims Gate)** | **`67.0%` (`54970 / 82084`, JSON `66.97%`)** across the 36 suites (`unit`, `golden`, `diagnostics`, `cli-contract`, `examples`, `claims`, `g2-engines`, `g2-parity`, `cli-lsp`, `cli-pkg-lock`, `pkg-lock-imports`, `cli-sbom-provenance`, `cli-evidence-coverage`, `cli-seal-diagnostics`, `cli-lint-safety-class`, `cli-extern-bindgen`, `declarative-sal-runner`, `scoped-async-borrow`, `local-disjoint-borrows`, `mut-borrow-params`, `nll-cross-feature`, `ref-returns`, `build-autolink`, `filesystem-io`, `process-env-time-io`, `ergonomics-text-dx`, `general-net-and-stdlib`, `map-and-json`, `stdlib-crypto-and-doc`, `phase2c-box-vec-ptr-json`, `phase3-secret-phi-dogfooding`, `cli-record-resume`, `stdlib-tui`, `phase4-tcb-coverage`, `mir-precision-mode`, `wave2-claim-subscopes`) plus C99 shims | [coverage-760534c-default.json](coverage-760534c-default.json) | Measured (`760534c`) |
| **Claims Register** | **`78` total**: `19` `Evidenced` (prototype scope), `59` `Tested` (scope stated), `0` `Design only` (`74` Guarantee, `4` Goal) | [spec/claims.md](../../spec/claims.md) | Measured (`760534c`) |
| **Doc Examples (`--compiler`)** | **`276` total**: `239` accepted, `17` expected-errors, `13` blocked, `0` diagnostic-mismatch, `7` deferred; guide `52/52` (`43` accepted + `9` expected-errors) | `python3 -B tools/doccheck/check.py --compiler compiler/prototype/build/salus --json` | Measured (`760534c`) |
| **Acceptance Scenarios** | **`240` passed**, `0` failed, `0` undefined, `0` error, `0` not-run; `62/64` clauses passed (`2` ungrounded: `HZ-P0-14` clause 2, `HZ-P0-20` clause 2), `0` controls without scenarios (`23/23` P0 hazards covered) | `python3 -B tools/acceptance.py --json -` | Measured (`760534c`) |
| **Anomaly List** | **`12` total**, **`0` unresolved** (`0` open, `0` pending fix verification, `12` closed, `0` environment limit) | [docs/anomalies.md](../../docs/anomalies.md) | Measured (`760534c`) |
| **Test Suite Registry** | **`0` unregistered test files**, `2` exclusions with documented reasons, `0` stale entries | `tests/verify/test_suite_registry.py` | Measured (`760534c`) |

## Full-TCB and Per-File Coverage Gate Verification (19 Files)

All 19 security-critical, runtime, REPL, precision-mode, ownership, and C99 shim targets clear their pinned CI quality-gate floors (`--require-full-tcb --min-line-coverage 78 --min-branch-coverage 62` plus per-file `--min-file-line` / `--min-file-branch` in [prototype-quality.yml](../../.github/workflows/prototype-quality.yml)):

| File | Gate Floor | Measured Lines | Measured Branches | Status |
|---|---|---|---|---|
| `cli/cli_pkg.cpp` | `>= 75%` line / `>= 60%` branch | `92.22%` (`2597 / 2816`) | `70.13%` (`1296 / 1848`) | Passed |
| `codegen/native_build.cpp` | `>= 75%` line / `>= 60%` branch | `87.16%` (`1269 / 1456`) | `64.06%` (`672 / 1049`) | Passed |
| `mir/recording_file.cpp` | `>= 75%` line / `>= 60%` branch | `93.96%` (`591 / 629`) | `68.25%` (`359 / 526`) | Passed |
| `runtime/native_text.cpp` | `>= 75%` line / `>= 60%` branch | `88.96%` (`975 / 1096`) | `68.47%` (`456 / 666`) | Passed |
| `runtime/live_io.cpp` | `>= 75%` line / `>= 60%` branch | `85.02%` (`1527 / 1796`) | `63.35%` (`961 / 1517`) | Passed |
| `mir/mir_repl.cpp` | `>= 75%` line / `>= 60%` branch | `87.77%` (`165 / 188`) | `74.47%` (`70 / 94`) | Passed |
| `runtime/native_rt_pool.cpp` | `>= 75%` line / `>= 60%` branch | `83.29%` (`324 / 389`) | `72.29%` (`120 / 166`) | Passed |
| `runtime/cpu_job_pool.cpp` | `>= 75%` line / `>= 60%` branch | `87.06%` (`1406 / 1615`) | `64.80%` (`626 / 966`) | Passed |
| `mir/mir_breakpoints.cpp` | `>= 75%` line / `>= 60%` branch | `100.00%` (`180 / 180`) | `95.45%` (`168 / 176`) | Passed |
| `mir/mir_debug.cpp` | `>= 75%` line / `>= 60%` branch | `81.06%` (`1023 / 1262`) | `64.78%` (`697 / 1076`) | Passed |
| `mir/mir_precision.cpp` | `>= 75%` line / `>= 60%` branch | `93.02%` (`293 / 315`) | `69.15%` (`130 / 188`) | Passed |
| `cli/lsp_index.cpp` | `>= 75%` line / `>= 60%` branch | `89.51%` (`2433 / 2718`) | `62.26%` (`1275 / 2048`) | Passed |
| `cli/repl.cpp` | `>= 75%` line / `>= 60%` branch | `82.47%` (`1181 / 1432`) | `61.37%` (`583 / 950`) | Passed |
| `stdlib/salus/obs_redaction.c` | `>= 75%` line / `>= 60%` branch | `89.10%` (`1226 / 1376`) | `76.16%` (`1118 / 1468`) | Passed |
| `stdlib/salus/obs_redaction_rules.c` | `>= 75%` line / `>= 60%` branch | `96.00%` (`1248 / 1300`) | `71.80%` (`1479 / 2060`) | Passed |
| `stdlib/salus/tls_http_http.c` | `>= 75%` line / `>= 60%` branch | `78.94%` (`1383 / 1752`) | `66.46%` (`860 / 1294`) | Passed |
| `stdlib/salus/tls_http_tls.c` | `>= 75%` line / `>= 60%` branch | `80.40%` (`1132 / 1408`) | `61.81%` (`628 / 1016`) | Passed |
| `typeck/ownership.cpp` | `>= 80%` branch | `92.06%` (`1785 / 1939`) | `81.04%` (`1406 / 1735`) | Passed |
| `typeck/ownership_liveness.cpp` | `>= 80%` branch | `96.05%` (`657 / 684`) | `88.70%` (`408 / 460`) | Passed |

## Notes on Measurement Scope and Environment Warnings

- **Remediated TCB and C99 shim coverage (`#631`)**: Compared against [quality-8390517.md](quality-8390517.md) (`75.38%` line / `59.81%` branch across `126` files), overall full-TCB coverage rose by **`+7.92` pp lines** and **`+7.16` pp branches** (`83.30% / 66.97%` across `130` files), driven by C99 shim harness expansion (`46.61% / 29.05%` -> `77.92% / 61.06%`) and Phase 4 TCB runtime/debugger/LSP/REPL tests (`runtime/native_rt_pool.cpp`, `runtime/cpu_job_pool.cpp`, `cli/lsp_index.cpp`, `cli/repl.cpp`, `mir/mir_repl.cpp`, `mir/mir_precision.cpp`).
- **Explicit third-party and frozen-engine exclusions**: `third_party/monocypher/monocypher.c` is excluded from compiler/runtime TCB coverage as vendored third-party code in [coverage.py](../../tools/coverage.py). Under the [ADR-017](../../docs/adr/adr-017-execution-engine-consolidation.md) Keep-Frozen verdict, `typeck/engine_interpreter.cpp` is the sole exemption to the `<= 2,500` LOC TCB monolith ceiling enforced by [check_boundary.py](../../tools/check_boundary.py).
- **LLVM profile warnings by toolchain**: On Darwin arm64 (Apple LLVM `21.0.0`), `llvm-cov export` with `-object cov-rt-*.o` emits `37` `warning: ... functions have mismatched data` lines in [coverage-760534c-default.json](coverage-760534c-default.json) (`0` C99 shim warnings).
- **Unmeasured `verify.py --full` sections and historical baselines**: `verify.py --full --json` was not passed to this snapshot (`stages`, `skips_by_stage`, `engine_mismatch_verify`, and `sanitizer` remain `not_measured` in [quality-760534c.json](quality-760534c.json)). Mutation baselines (`review/mutation/*.json`, recorded at `a77802f`) remain marked `stale` pending mutation baseline refresh.
