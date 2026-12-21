# Toolchain Quality Metrics Snapshot (2026-12-21, `develop @ c2097b6`)

> **Language**: **English** | [한국어](quality-c2097b6.ko.md)

Clean working-tree snapshot on `develop` at commit `c2097b62461d1ac435694dc3412d01c3924566d3` (`dirty: []`, `outside_repository: 35` ignored/build items outside coverage denominator). Raw machine data lives in [quality-c2097b6.json](quality-c2097b6.json) and [coverage-c2097b6-default.json](coverage-c2097b6-default.json), alongside the full machine-generated Korean table in [quality-c2097b6.ko.md](quality-c2097b6.ko.md). Prior full baseline: [quality-d41e7d1.md](quality-d41e7d1.md).

## Measured Snapshot Summary (`c2097b6`)

| Metric | Observed Result | Source | Status |
|---|---|---|---|
| **Line Coverage (14-Suite Gate)** | **`70.9%` (`41622 / 58721`, JSON `70.88%`)** across `79` measured files (`35` non-measured; `0` excluded tests) | [coverage-c2097b6-default.json](coverage-c2097b6-default.json) | Measured (`c2097b6`) |
| **Branch Coverage (14-Suite Gate)** | **`58.9%` (`27114 / 46050`, JSON `58.88%`)** across the same 14 suites (`unit`, `golden`, `diagnostics`, `cli-contract`, `declarative-sal-runner`, `examples`, `claims`, `g2-engines`, `g2-parity`, `cli-lsp`, `cli-pkg-lock`, `cli-sbom-provenance`, `cli-evidence-coverage`, `cli-seal-diagnostics`) | [coverage-c2097b6-default.json](coverage-c2097b6-default.json) | Measured (`c2097b6`) |
| **Claims Register** | **`78` total**: `19` `Evidenced` (prototype scope), `6` `Tested` (scope stated), `53` `Design only` (`74` Guarantee, `4` Goal) | [spec/claims.md](../../spec/claims.md) | Measured (`c2097b6`) |
| **Doc Examples (`--compiler`)** | **`274` total**: `234` accepted, `17` expected-errors, `15` blocked, `1` diagnostic mismatch, `7` deferred; expectations `20` matched, `3` missing, `1` wrong-code, `6` deferred; guide `50/50` (`41` accepted + `9` expected-errors) | `python3 -B tools/doccheck/check.py --compiler ... --json` | Measured (`c2097b6`) |
| **Acceptance Scenarios** | **`203` passed**, `0` failed, `0` undefined, `0` error, `0` not-run; `42/44` clauses passed (`2` ungrounded: `HZ-P0-04` clause 3, `HZ-P0-20` clause 2), `7` controls without scenarios | `python3 -B tools/acceptance.py --json -` | Measured (`c2097b6`) |
| **Anomaly List** | **`12` total**, **`0` unresolved** (`0` open, `0` pending fix verification, `12` closed, `0` environment limit) | [docs/anomalies.md](../../docs/anomalies.md) | Measured (`c2097b6`) |
| **Test Suite Registry** | **`0` unregistered test files**, `2` exclusions with documented reasons, `0` stale entries | `tests/verify/test_suite_registry.py` | Measured (`c2097b6`) |

## Notes on Stale / Unmeasured Sections

- Full `verify.py --full --json` was not passed to this snapshot (`stages`, `skips_by_stage`, `engine_mismatch_verify`, `sanitizer` are reported as `not_measured` in [quality-c2097b6.json](quality-c2097b6.json)).
- Prior `coverage-d41e7d1-{default,with-cli}.json` baselines (`62.88% / 51.87%` default, `77.03% / 68.80%` with CLI across `75` files) and `a77802f` mutation baselines (`spatial.cpp` `50.0%`, `i32.cpp` `70.1%`, `units.cpp` `90.8%`, `ownership.cpp` `80.5%`, `cli_pkg.cpp` `47.0%`) remain linked as historical references (`stale` relative to `c2097b6`).
