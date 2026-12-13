# G3b Imaging Gateway Authorization Boundaries and DICOM Input Defense Review (Issue #64)

> **Language**: **English** | [한국어](g3b-security-review.ko.md)

As of 2026-12-10 on `develop`, this document summarizes the trust boundaries, rejection policies, and deterministic defensive fuzzing results for the imaging gateway's UL and DICOM input parsers (`tools/med_dicom.py`, `review/m1-hu/oracle.py`), quarantine reconciliation API/CLI (`tools/quarantine_cli.py`), and audit-outage hold and emergency paths.

## 1. Trust Boundaries and Rejection Policies

| Boundary / Component | Trust Level | Rejection Policy and Applied Controls |
|---|---|---|
| DICOM character-set decoder (`med_dicom.decode_dicom_text`) | Untrusted external input | Immediate rejection outside the allowed set (`""`, `ISO_IR 6`, `ISO_IR 192`, `ISO 2022 IR 149`) (`E_DICOM_CHARSET`); strict rejection of malformed byte sequences (`E_DICOM_DECODE`) |
| C-STORE SCP quarantine store (`med_dicom.QuarantineScp`) | Untrusted DICOM sender | Immediate rejection of path traversal (`/`·`\`·`..`) and empty SOP UID (`E_DICOM_UID`); prohibit overwrite on same-UID hash collision and return `0xC000` failure; `0o600` permissions + `fsync` + atomic `os.replace` |
| Coordinate-space operations (`med_dicom.Point3`) | Internal/external coordinate input | Reject implicit mixing of `Lps` and `Ras` (`E_SPACE`); permit only explicit `to_ras()`/`to_lps()` conversions |
| Quarantine reconciliation API/CLI (`quarantine_cli.QuarantineController`) | Authenticated operator boundary | Reject all release, review-export, and copy-deletion requests from roles outside the allowed set (`radiology_ops`, `admin`) (`E_OPS_FORGED`) |
| Audit-outage hold & emergency paths (`CL-28`) | Fault-isolation boundary | Block all releases and automatic re-matching during audit outage (`audit_outage=True`) (`E_AUDIT_OUTAGE`); enqueue to hold queue (`pending_audit_hold`) and replay upon audit recovery (`recover_audit_hold`) |
| Classic CT HU metadata & pixel input (`review/m1-hu/oracle.py`) | Untrusted DICOM tags & pixels | Exhaustive rejection of all 6 `outside-scope` and 17 `invalid` classes; prohibit partial HU emission |

## 2. Defensive Tests and Deterministic Fuzzing Results

- **Execution command**:
  ```sh
  python3 -IB tests/prototype/test_g3b_dicom_defensive_fuzz.py -v --report-json artifacts/g3b-linux-x86-64/g3b-dicom-fuzz.json
  ```
- **Test scope**: Seed `20261210` with 400 random-byte character-set fuzzing iterations + 300 Classic CT HU metadata/pixel mutation fuzzing iterations + path traversal, SOP UID hash collision, `0o600` permissions, LPS/RAS mixing, 5 unauthorized roles, and audit-outage hold and recovery.
- **Result**: 5/5 test suites passed, `0` unresolved defects. Permanently wired into `tools/verify.py` (`g3b-dicom-defensive-fuzz`) and `.github/workflows/linux-x86-64-g3b.yml`.

## 3. G3b Domain & Usability Reviewer Sign-Off Form

| Review Item | Submitted Evidence | Verdict |
|---|---|---|
| Domain reviewer (DICOM input, rejection, and quarantine boundaries) | This document, `g3b-dicom-fuzz.json`, `review/m4-gateway/diff_verify.py` | [ ] Approve / [ ] Remediate |
| Usability reviewer (reconciliation CLI, review export, residual use risk) | `test_g3b_reconcile_and_hu.py`, `g3b-decision-package.md` | [ ] Approve / [ ] Remediate |
