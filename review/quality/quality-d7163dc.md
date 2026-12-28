# Toolchain Quality Metrics Snapshot (2026-12-28, `develop @ d7163dc`)

> **Language**: **English** | [한국어](quality-d7163dc.ko.md)

Clean working-tree Phase 4 (`#593`) full-TCB snapshot at commit `d7163dcf26364d4e1478d4a6fa7450cb36be6233` (`dirty: []`, `0` omitted `.cpp`/`.c` TCB source files, `25` header-only `.hpp` items with no executable regions outside coverage denominator). Raw machine data lives in [quality-d7163dc.json](quality-d7163dc.json) and [coverage-d7163dc-default.json](coverage-d7163dc-default.json), alongside the full machine-generated Korean table in [quality-d7163dc.ko.md](quality-d7163dc.ko.md). Prior baselines: [quality-bd0cb19.md](quality-bd0cb19.md), [quality-9310a8e.md](quality-9310a8e.md), [quality-c2097b6.md](quality-c2097b6.md), and [quality-d41e7d1.md](quality-d41e7d1.md).

## Measured Snapshot Summary (`d7163dc`)

| Metric | Observed Result | Source | Status |
|---|---|---|---|
| **Full-TCB Line Coverage (34-Suite + 5 C99 Shims Gate)** | **`75.3%` (`74549 / 98954`, JSON `75.34%`)** across `126` measured files (`115` C++20 compiler/runtime TUs including all `23` `RT_SOURCES` via `libsalus_rt_cov.a` + all `11` executable `stdlib/salus/*.c` C99 shim TUs at `46.61%` lines / `29.05%` branches; `0` omitted `.cpp`/`.c` files, `0` excluded tests) | [coverage-d7163dc-default.json](coverage-d7163dc-default.json) | Measured (`d7163dc`) |
| **Full-TCB Branch Coverage (34-Suite + 5 C99 Shims Gate)** | **`59.8%` (`47222 / 79001`, JSON `59.77%`)** across the same 34 suites (`unit`, `golden`, `diagnostics`, `cli-contract`, `examples`, `claims`, `g2-engines`, `g2-parity`, `cli-lsp`, `cli-pkg-lock`, `pkg-lock-imports`, `cli-sbom-provenance`, `cli-evidence-coverage`, `cli-seal-diagnostics`, `cli-lint-safety-class`, `cli-extern-bindgen`, `declarative-sal-runner`, `scoped-async-borrow`, `local-disjoint-borrows`, `mut-borrow-params`, `nll-cross-feature`, `ref-returns`, `build-autolink`, `filesystem-io`, `process-env-time-io`, `ergonomics-text-dx`, `general-net-and-stdlib`, `map-and-json`, `stdlib-crypto-and-doc`, `phase2c-box-vec-ptr-json`, `phase3-secret-phi-dogfooding`, `cli-record-resume`, `stdlib-tui`, `phase4-tcb-coverage`) plus C99 shims | [coverage-d7163dc-default.json](coverage-d7163dc-default.json) | Measured (`d7163dc`) |
| **Claims Register** | **`78` total**: `19` `Evidenced` (prototype scope), `9` `Tested` (scope stated), `50` `Design only` (`74` Guarantee, `4` Goal) | [spec/claims.md](../../spec/claims.md) | Measured (`d7163dc`) |
| **Doc Examples (`--compiler`)** | **`276` total**: `236` accepted, `17` expected-errors, `15` blocked, `1` diagnostic mismatch, `7` deferred; expectations `20` matched, `3` missing, `1` wrong-code, `6` deferred; guide `52/52` (`43` accepted + `9` expected-errors) | `python3 -B tools/doccheck/check.py --compiler ... --json` | Measured (`d7163dc`) |
| **Acceptance Scenarios** | **`203` passed**, `0` failed, `0` undefined, `0` error, `0` not-run; `42/44` clauses passed (`2` ungrounded: `HZ-P0-04` clause 3, `HZ-P0-20` clause 2), `7` controls without scenarios | `python3 -B tools/acceptance.py --json -` | Measured (`d7163dc`) |
| **Anomaly List** | **`12` total**, **`0` unresolved** (`0` open, `0` pending fix verification, `12` closed, `0` environment limit) | [docs/anomalies.md](../../docs/anomalies.md) | Measured (`d7163dc`) |
| **Test Suite Registry** | **`0` unregistered test files**, `2` exclusions with documented reasons, `0` stale entries | `tests/verify/test_suite_registry.py` | Measured (`d7163dc`) |

## Phase 4 Per-File Coverage Gate Verification (`#593`)

All seven security-critical, runtime, and ownership targets clear their pinned `#593` CI quality-gate floors (`--require-full-tcb` + per-file `--min-file-line` / `--min-file-branch`):

| File | Gate Floor | Measured Lines | Measured Branches | Status |
|---|---|---|---|---|
| `cli/cli_pkg.cpp` | `>= 75%` line / `>= 60%` branch | `92.22%` (`2597 / 2816`) | `70.13%` (`1296 / 1848`) | Passed |
| `codegen/native_build.cpp` | `>= 75%` line / `>= 60%` branch | `87.16%` (`1269 / 1456`) | `62.44%` (`655 / 1049`) | Passed |
| `mir/recording_file.cpp` | `>= 75%` line / `>= 60%` branch | `93.12%` (`501 / 538`) | `65.58%` (`303 / 462`) | Passed |
| `runtime/native_text.cpp` | `>= 75%` line / `>= 60%` branch | `88.32%` (`968 / 1096`) | `67.87%` (`452 / 666`) | Passed |
| `runtime/live_io.cpp` | `>= 75%` line / `>= 60%` branch | `85.56%` (`1499 / 1752`) | `63.65%` (`944 / 1483`) | Passed |
| `typeck/ownership.cpp` | `>= 80%` branch | `92.18%` (`1697 / 1841`) | `81.41%` (`1349 / 1657`) | Passed |
| `typeck/ownership_liveness.cpp` | `>= 80%` branch | `96.05%` (`657 / 684`) | `88.48%` (`407 / 460`) | Passed |

## Notes on Stale / Unmeasured Sections

- Full `verify.py --full --json` was not passed to this snapshot (`stages`, `skips_by_stage`, `engine_mismatch_verify`, `sanitizer` are reported as `not_measured` in [quality-d7163dc.json](quality-d7163dc.json)).
- Prior [quality-bd0cb19.md](quality-bd0cb19.md) (`73.02% / 59.68%` across `79` compiler-only files before full-TCB `libsalus_rt_cov.a` + C99 shim inclusion), [quality-9310a8e.md](quality-9310a8e.md) (`72.01% / 59.27%` across `78` files), [quality-c2097b6.md](quality-c2097b6.md) (`70.88% / 58.88%` across `79` files), `coverage-d41e7d1-{default,with-cli}.json` (`62.88% / 51.87%` default, `77.03% / 68.80%` with CLI across `75` files), and `a77802f` mutation baselines (`spatial.cpp` `50.0%`, `i32.cpp` `70.1%`, `units.cpp` `90.8%`, `ownership.cpp` `80.5%`, `cli_pkg.cpp` `47.0%`) remain linked as historical references (`stale` relative to `d7163dc`).
