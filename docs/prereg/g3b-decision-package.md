# G3b Gate Decision Package: Imaging Gateway, HU, Quarantine Reconciliation, and Fault Drills (Issues #25, #26, #61~#64)

> **Language**: **English** | [한국어](g3b-decision-package.ko.md)

As of 2026-12-07 at commit `75098fd`, this document compiles the evidence required to judge P3b imaging gateway completion and G3b gate passage.

## 1. G3b Verification Status

| Issue | Scope | Local Verification (macOS arm64) | Linux x86-64 / External Review Supplement |
|---|---|---|---|
| `#25` | Classic CT HU 42 cases two-path (MIR & native) independent oracle cross-check | `review/m1-hu/oracle.py` `42/42` + `compare_engines.py` MIR `42/42` and native `42/42` passed | **Linux x86-64 CI complete** (run `48532459621`: MIR `42/42`, native `42/42`, `0` mismatches, [hu-two-paths-42.json](../../review/m1-hu/evidence/5fd1439-linux-x86-64/hu-two-paths-42.json)) |
| `#24`, `#60` | Imaging gateway durable processing, crash recovery, and M4 independent reference differential verification | `review/m4-gateway/diff_verify.py` 8/8 matched (`tests/prototype/test_m4_gateway_differential.py`) | Included in CI (`m4-gateway-diff.json` artifact) |
| `#26`, `#61` | Quarantine reconciliation CLI, review export, copy deletion, and task walkthrough | `test_g3b_reconcile_and_hu.py` passed on `tools/quarantine_cli.py` Python controller model | Per the 2026-12-06 decision (#19), formative evaluation with representative users is recorded as **"Not measured"**, and residual use risks (`usability/reconciliation-cli-handoff.json` -> `usability/handoff.json`) are transferred to the safety manual |
| `#62` | Study-level automatic re-reconciliation after order change and `A40` merge | `test_study_auto_rematch_after_a40_merge_and_late_order` passed | Cross-checked against `spec/gateway-transitions.md` transition table |
| `#63`, `#64` | Audit outage hold/recovery, privilege boundary and forged release rejection, DICOM defensive fuzzing | Release blocked during audit outage (`CL-28`), unauthorized roles rejected, DICOM/HU deterministic fuzzing 5/5 passed ([g3b-security-review.md](g3b-security-review.md)) | Included in CI (`g3b-dicom-fuzz.json` artifact); external `pynetdicom` and `DCMTK` interoperability runs in `prototype-units.yml` |

## 2. `kcenon` G3b Final Checklist

- [x] Obtained `.github/workflows/linux-x86-64-g3b.yml` raw execution evidence (`#25` MIR & native 42/42 with 0 mismatches, run `48532459621`; `#24`/`#60` M4 differential 8/8)
- [x] Completed `kcenon` synthetic-environment reconciliation CLI task walkthrough and verified transfer of residual use risks to the safety manual (G3b ⑨ — `python3 -IB tools/g3b_reconcile_walkthrough.py`, `G3B-WALKTHROUGH-2026-001` exercising the `tools/quarantine_cli.py` Python controller model rather than an interactive live CLI build; contract test `tests/prototype/test_g3b_reconcile_and_hu.py`; representative-user formative evaluation remains explicitly `"not measured"` per Decision `#19` with residual use risks documented in `usability/reconciliation-cli-handoff.json` and transferred to [docs/safety-manual.md](../safety-manual.md) and `evidence/usability/handoff.json`)
- [x] Two-implementation external DICOM interoperability confirmed in CI (G3b ⑤ — `pynetdicom` 3.0.4 via `tests/dicom/test_echo.py`, `tests/dicom/test_store.py`, `tests/dicom/test_query_retrieve.py` and `DCMTK` 3.6.9 via `tests/dicom/test_dcmtk.sh` in `.github/workflows/prototype-units.yml`)
- [ ] Domain reviewer and usability reviewer sign-off (G3b ①)
- [ ] G3b passage and P5 (regulatory tooling / v1 release evidence) kickoff sign-off
