# G3 Gate Decision Package: Medical MVP, A01 Acceptance, Security, and Fault Drills (Issues #50, #51, #12, #21, #56, #57)

> **Language**: **English** | [한국어](g3-decision-package.ko.md)

As of 2026-12-07 at commit `75098fd`, this document compiles the evidence required to judge P3 implementation completion and G3 gate passage. The final G3 decision is confirmed upon sign-off by `kcenon` and the usability reviewer.

## 1. P3 / G3 Component Verification Status

| Area / Issue | Artifacts | Local Verification (macOS arm64) | Linux x86-64 / Rust Supplement |
|---|---|---|---|
| `salus.hl7` (`#50`) | `stdlib/salus/{framing,hl7}.sal`, `tests/prototype/test_stdlib_medical_modules.py` | MLLP framing, ADT parsing, original/enhanced ACK (`AA`/`CA`/`AR`/`CE`/`CR`) passed | Included in CI (`#531`: [model-sim-retirement.md](../verification/model-sim-retirement.md)) |
| `salus.fhir` (`#51`) | `stdlib/salus/fhir.sal`, `tests/prototype/test_stdlib_medical_modules.py` | `modifierExtension` rejection (`CL-22`) and lost-response re-query recovery passed | Included in CI (`tests/m2/test_network.py`) |
| A01 fault drills & demo restrictions (`#56`) | `tests/m2/test_restart.py`, native `salus provenance` / `salus evidence` (`#42`) | Lost-response recovery and non-release profile refusal passed | `tests/m2/test_restart.py` run in CI |
| Threat model, SOUP, API defense (`#57`) | `stdlib/salus/{tls,http,audit}.sal`, `tests/prototype/test_rt_tls_http_abi.py`, `tests/prototype/test_rt_observability_abi.py`, `tests/prototype/test_g3_product_fuzz.py`, `tools/product_fuzz_evidence.py`, [g3-security-dependency-review.md](g3-security-dependency-review.md) | TLS 1.3/1.2, mTLS, timeouts, audit `[E_PHI]` rejection & hash chain, plaintext PHI policy, and product C99/Salus libFuzzer drivers passed (reference models retired in `#516`/`#531`) | Included in CI (`g3-defensive-fuzz.json` artifact + SOUP/TLS version log) |
| `ANO-003` 250 ms ACK (`#12`) | `review/m2-equivalence/measure_ack.py`, `.github/workflows/linux-x86-64-g3.yml` | Pipeline unit and integration tests passed (`tests/m2/test_ack_measure_summary.py`) | **Linux x86-64 CI complete** (run `48524009900`: 80/80 complete, `0` exceedances out of 360 ACKs, native max `7.645 ms` / `6.791 ms`, [ack-summary.json](../../review/m2-equivalence/evidence/4b3ec05-linux-x86-64/ack-summary.json)) |
| M2 Rust vs Salus A01 cross-check (`#21`) | `.github/workflows/linux-x86-64-g3.yml`, `tests/m2/test_g3_evidence_contract.py` | Local contract tests passed | **Linux x86-64 CI complete** (run `48524009900`: `training-admission` and `retry-and-rejection` 4-engine `equivalent`; `tests/m2/` and all 4 crash-point restart regressions passed) |

## 2. `kcenon` G3 Gate Final Checklist

- [x] Obtained `.github/workflows/linux-x86-64-g3.yml` execution results (`ANO-003` 250 ms: 0 exceedances in 360 ACKs; `#21` Rust vs Salus A01 equivalence and restart regressions confirmed, run `48524009900`)
- [ ] Completed Hypothesis B (authoring person-hours ≤ 120%, review defects ≤ 100%) actuals aggregation (`#105`) — *(Not measured — retrospective boundary recorded on 2026-12-17 in [p3-entry-freeze.md](p3-entry-freeze.md); `#105` closed as Not Measured (Inconclusive — Retrospective Boundary))*
- [ ] External usability reviewer sign-off (G3 ④: `med.units` display/input policy `#30` and `med.ops` operator API `#52`)
- [ ] G3 passage and P3b (imaging gateway) kickoff sign-off
