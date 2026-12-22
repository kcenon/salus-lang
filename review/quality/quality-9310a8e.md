# Toolchain Quality Metrics Snapshot (2026-12-22, `develop @ 9310a8e`)

> **Language**: **English** | [한국어](quality-9310a8e.ko.md)

Clean working-tree snapshot on `develop` at commit `9310a8e2b06fc70e5169c50697a247814545f43e` (`dirty: []`, `35` ignored/non-measured items outside coverage denominator). Raw machine data lives in [quality-9310a8e.json](quality-9310a8e.json) and [coverage-9310a8e-default.json](coverage-9310a8e-default.json), alongside the full machine-generated Korean table in [quality-9310a8e.ko.md](quality-9310a8e.ko.md). Prior baselines: [quality-c2097b6.md](quality-c2097b6.md) and [quality-d41e7d1.md](quality-d41e7d1.md).

## Measured Snapshot Summary (`9310a8e`)

| Metric | Observed Result | Source | Status |
|---|---|---|---|
| **Line Coverage (14-Suite Gate)** | **`72.0%` (`42293 / 58729`, JSON `72.01%`)** across `78` measured files (`35` non-measured; `0` excluded tests) | [coverage-9310a8e-default.json](coverage-9310a8e-default.json) | Measured (`9310a8e`) |
| **Branch Coverage (14-Suite Gate)** | **`59.3%` (`27436 / 46286`, JSON `59.27%`)** across the same 14 suites (`unit`, `golden`, `diagnostics`, `cli-contract`, `examples`, `claims`, `g2-engines`, `g2-parity`, `cli-lsp`, `cli-pkg-lock`, `cli-sbom-provenance`, `cli-evidence-coverage`, `cli-seal-diagnostics`, `declarative-sal-runner`) | [coverage-9310a8e-default.json](coverage-9310a8e-default.json) | Measured (`9310a8e`) |
| **Claims Register** | **`78` total**: `19` `Evidenced` (prototype scope), `6` `Tested` (scope stated), `53` `Design only` (`74` Guarantee, `4` Goal) | [spec/claims.md](../../spec/claims.md) | Measured (`9310a8e`) |
| **Doc Examples (`--compiler`)** | **`274` total**: `234` accepted, `17` expected-errors, `15` blocked, `1` diagnostic mismatch, `7` deferred; expectations `20` matched, `3` missing, `1` wrong-code, `6` deferred; guide `50/50` (`41` accepted + `9` expected-errors) | `python3 -B tools/doccheck/check.py --compiler ... --json` | Measured (`9310a8e`) |
| **Acceptance Scenarios** | **`203` passed**, `0` failed, `0` undefined, `0` error, `0` not-run; `42/44` clauses passed (`2` ungrounded: `HZ-P0-04` clause 3, `HZ-P0-20` clause 2), `7` controls without scenarios | `python3 -B tools/acceptance.py --json -` | Measured (`9310a8e`) |
| **Anomaly List** | **`12` total**, **`0` unresolved** (`0` open, `0` pending fix verification, `12` closed, `0` environment limit) | [docs/anomalies.md](../../docs/anomalies.md) | Measured (`9310a8e`) |
| **Test Suite Registry** | **`0` unregistered test files**, `2` exclusions with documented reasons, `0` stale entries | `tests/verify/test_suite_registry.py` | Measured (`9310a8e`) |

## Notes on Stale / Unmeasured Sections

- Full `verify.py --full --json` was not passed to this snapshot (`stages`, `skips_by_stage`, `engine_mismatch_verify`, `sanitizer` are reported as `not_measured` in [quality-9310a8e.json](quality-9310a8e.json)).
- Prior [quality-c2097b6.md](quality-c2097b6.md) (`70.88% / 58.88%` across `79` files), `coverage-d41e7d1-{default,with-cli}.json` (`62.88% / 51.87%` default, `77.03% / 68.80%` with CLI across `75` files), and `a77802f` mutation baselines (`spatial.cpp` `50.0%`, `i32.cpp` `70.1%`, `units.cpp` `90.8%`, `ownership.cpp` `80.5%`, `cli_pkg.cpp` `47.0%`) remain linked as historical references (`stale` relative to `9310a8e`).
