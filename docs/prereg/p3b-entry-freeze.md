# Pre-P3b Entry Freeze: M3 Imaging Gateway Risk Controls and M4 Transition Cross-Check (Issues #22, #60)

> **Language**: **English** | [한국어](p3b-entry-freeze.ko.md)

As of 2026-12-07 at commit `75098fd`, this document records the items frozen prior to starting P3b imaging gateway implementation: (1) M2 FHIR `A08`/`A40` integration (`#22`) and (2) the M3/M4 cross-check freeze based on `spec/gateway-transitions.md` and `review/gateway-model/gwmodel.py` (`#60`).

## 1. M2 `A08`/`A40` Integration (`#22`)

- Verified `A08` (patient demographic update + patient version bump `E5`) and `A40` (deprecated MRN deactivation, surviving MRN redirect, duplicate merge idempotency, self-merge rejection, and audit logging) in `tools/m2_adt_a08_a40.py` and `tests/prototype/test_m2_a08_a40.py`.
- Integration into the formal Rust M2 path and end-to-end execution will be completed in the Rust toolchain environment (CI).

## 2. `spec/gateway-transitions.md` ↔ M3/M4 Freeze Cross-Check Table (`#60`)

| Transition Table Event / Rule | M3 Gateway Risk Control | M4 Small Model (`review/gateway-model/gwmodel.py`) | P3b Implementation Link |
|---|---|---|---|
| `E1`~`E4` start / success / failure / uncertain | Record lost response as uncertain rather than failed (`CL-28`, `CL-29`) | `run-9.15`~`run-9.17` model verification complete | `tools/gateway_journal.py` (`#24`) |
| `E5` version bump (`A08`/`A40`/order change) | Automatic re-reconciliation on order change or merge after prior match | `gwmodel.py` version-bump transition frozen | `tools/quarantine_cli.py` (`#62`) |
| `E6` worker start (crash recovery) | Resume from last committed state after stage-boundary crash with 0 duplicate registrations | `run-9.17` restart path cross-checked | `tools/gateway_journal.py` (`#24`) |
| `E7` audit recovery | Preserve received images in quarantine during audit outage; forbid external effects without decision audit | Audit-pending transition frozen | `tools/quarantine_cli.py` (`#63`) |
| `E8`/`E10` human decision / correction task closure | Quarantine assignment, release, correction, disposal RBAC and deadlock-freedom verified (`CL-30`) | `find-9.17` deadlock-freedom search complete | `tools/quarantine_cli.py` (`#26`, `#61`) |

## 3. M4 Independent Reference Implementation and Differential Verification (`#60`, `#24`)

- **Independent reference implementation**: `review/m4-gateway/m4_reference.py` (`M4-S01`~`M4-S08`, `HZ-GW-01`~`HZ-GW-08`, mapped to `spec/gateway-transitions.md` transition IDs `E1`~`E8` and crash recovery `E6`).
- **Differential verifier**: `review/m4-gateway/diff_verify.py` exhaustively compares `GatewayJournal` and `QuarantineController` against the independent reference across all 8 scenarios, and on mismatch reports the transition ID, input sequence, and single-scenario re-run command (`--scenario M4-Sxx`).
- **Execution commands**:
  ```sh
  python3 -IB review/m4-gateway/diff_verify.py
  python3 -IB tests/prototype/test_m4_gateway_differential.py -v
  ```
- **Result**: 8/8 scenarios matched (`0` mismatches), permanently wired into `tools/verify.py` (`m4-gateway-differential`) and `.github/workflows/linux-x86-64-g3b.yml`.
