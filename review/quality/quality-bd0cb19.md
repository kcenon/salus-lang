# Toolchain Quality Metrics Snapshot (2026-12-23, `develop @ bd0cb19`)

> **Language**: **English** | [한국어](quality-bd0cb19.ko.md)

Clean working-tree snapshot on `develop` at commit `bd0cb193b447c9f5f18b98b15bc83269d0204e75` (`dirty: []`, `36` ignored/non-measured items outside coverage denominator). Raw machine data lives in [quality-bd0cb19.json](quality-bd0cb19.json) and [coverage-bd0cb19-default.json](coverage-bd0cb19-default.json), alongside the full machine-generated Korean table in [quality-bd0cb19.ko.md](quality-bd0cb19.ko.md). Prior baselines: [quality-9310a8e.md](quality-9310a8e.md), [quality-c2097b6.md](quality-c2097b6.md), and [quality-d41e7d1.md](quality-d41e7d1.md).

## Measured Snapshot Summary (`bd0cb19`)

| Metric | Observed Result | Source | Status |
|---|---|---|---|
| **Line Coverage (14-Suite Gate)** | **`73.0%` (`44896 / 61482`, JSON `73.02%`)** across `79` measured files (`36` non-measured; `0` excluded tests) | [coverage-bd0cb19-default.json](coverage-bd0cb19-default.json) | Measured (`bd0cb19`) |
| **Branch Coverage (14-Suite Gate)** | **`59.7%` (`28888 / 48404`, JSON `59.68%`)** across the same 14 suites (`unit`, `golden`, `diagnostics`, `cli-contract`, `examples`, `claims`, `g2-engines`, `g2-parity`, `cli-lsp`, `cli-pkg-lock`, `cli-sbom-provenance`, `cli-evidence-coverage`, `cli-seal-diagnostics`, `declarative-sal-runner`) | [coverage-bd0cb19-default.json](coverage-bd0cb19-default.json) | Measured (`bd0cb19`) |
| **Claims Register** | **`78` total**: `19` `Evidenced` (prototype scope), `6` `Tested` (scope stated), `53` `Design only` (`74` Guarantee, `4` Goal) | [spec/claims.md](../../spec/claims.md) | Measured (`bd0cb19`) |
| **Doc Examples (`--compiler`)** | **`274` total**: `234` accepted, `17` expected-errors, `15` blocked, `1` diagnostic mismatch, `7` deferred; expectations `20` matched, `3` missing, `1` wrong-code, `6` deferred; guide `50/50` (`41` accepted + `9` expected-errors) | `python3 -B tools/doccheck/check.py --compiler ... --json` | Measured (`bd0cb19`) |
| **Acceptance Scenarios** | **`203` passed**, `0` failed, `0` undefined, `0` error, `0` not-run; `42/44` clauses passed (`2` ungrounded: `HZ-P0-04` clause 3, `HZ-P0-20` clause 2), `7` controls without scenarios | `python3 -B tools/acceptance.py --json -` | Measured (`bd0cb19`) |
| **Anomaly List** | **`12` total**, **`0` unresolved** (`0` open, `0` pending fix verification, `12` closed, `0` environment limit) | [docs/anomalies.md](../../docs/anomalies.md) | Measured (`bd0cb19`) |
| **Test Suite Registry** | **`0` unregistered test files**, `2` exclusions with documented reasons, `0` stale entries | `tests/verify/test_suite_registry.py` | Measured (`bd0cb19`) |

## Notes on Stale / Unmeasured Sections

- Full `verify.py --full --json` was not passed to this snapshot (`stages`, `skips_by_stage`, `engine_mismatch_verify`, `sanitizer` are reported as `not_measured` in [quality-bd0cb19.json](quality-bd0cb19.json)).
- Prior [quality-9310a8e.md](quality-9310a8e.md) (`72.01% / 59.27%` across `78` files), [quality-c2097b6.md](quality-c2097b6.md) (`70.88% / 58.88%` across `79` files), `coverage-d41e7d1-{default,with-cli}.json` (`62.88% / 51.87%` default, `77.03% / 68.80%` with CLI across `75` files), and `a77802f` mutation baselines (`spatial.cpp` `50.0%`, `i32.cpp` `70.1%`, `units.cpp` `90.8%`, `ownership.cpp` `80.5%`, `cli_pkg.cpp` `47.0%`) remain linked as historical references (`stale` relative to `bd0cb19`).
