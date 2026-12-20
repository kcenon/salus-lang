# G3b Imaging Gateway Authorization Boundaries and DICOM Input Defense Review (Issue #64)

> **Language**: **English** | [한국어](g3b-security-review.ko.md)

As of `#531` (superseding the 2026-12-10 draft), this document summarizes the trust boundaries, rejection policies, and product libFuzzer/E2E defensive verification for the imaging gateway's UL and DICOM input parsers (`runtime/abi/salus_rt_ksx1001.h`, `stdlib/salus/pacs_bridge_shim.c`), storage (`examples/dicom/dicom/storage.sal`), coordinate-space type safety (`tests/ui/declarative/space_frame_mismatch.sal`), and `#101` Track M reference models (`review/m1-hu/oracle.py`, `tools/quarantine_cli.py`).

## 1. Trust Boundaries and Rejection Policies

| Boundary / Component | Trust Level | Rejection Policy and Applied Controls |
|---|---|---|
| DICOM character-set decoder (`runtime/abi/salus_rt_ksx1001.h`, `stdlib/salus/pacs_bridge_shim.c`) | Untrusted external input | Immediate rejection outside the allowed set (`""`, `ISO_IR 6`, `ISO_IR 192`, `ISO 2022 IR 149`) (`tests/prototype/test_rt_pacs_bridge_abi.py`); strict fail-closed rejection of malformed UTF-8 / JIS escape sequences and unsupported charsets (`ISO 2022 IR 87`, `SHIFT_JIS`, `UTF-16`) |
| C-STORE SCP store (`examples/dicom/dicom/storage.sal`) | Untrusted DICOM sender | Immediate rejection of path traversal (`/`·`\`·`..`) and empty/invalid SOP UID; prohibit overwrite on same-UID hash collision and return `0xC211` conflict status (`tests/prototype/test_examples_e2e.py`); `0o600` atomic store permissions |
| Coordinate-space operations (`tests/ui/declarative/space_frame_mismatch.sal`) | Internal/external coordinate input | Compile-time rejection of implicit mixing of `Lps` and `Ras` across AST/MIR/native; explicit `to_ras()`/`to_lps()` conversions |
| Track M reconciliation reference model (`tools/quarantine_cli.py`, `#101` non-product reference) | Authenticated operator reference model | Model check for release/export/deletion role allowlist (`radiology_ops`, `admin`) (`E_OPS_FORGED`) |
| Audit-outage hold & emergency paths (`CL-28`) | Fault-isolation boundary | Block all releases and automatic re-matching during audit outage (`audit_outage=True`) (`E_AUDIT_OUTAGE`); enqueue to hold queue (`pending_audit_hold`) and replay upon audit recovery (`recover_audit_hold`) |
| Classic CT HU metadata & pixel input (`review/m1-hu/oracle.py`) | Untrusted DICOM tags & pixels | Exhaustive rejection of all 6 `outside-scope` and 17 `invalid` classes; prohibit partial HU emission |

## 2. Defensive Tests and Product Fuzzing Results

- **Execution command**:
  ```sh
  python3 -IB tests/prototype/test_g3b_product_fuzz.py -v --report-json artifacts/g3b-linux-x86-64/g3b-dicom-fuzz.json
  ```
- **Test scope**: Runs the real C99/Salus product libFuzzer/driver targets (`pacs_bridge`, `framing`) via `tools/product_fuzz_evidence.py`, together with product negative charset/permissions checks (`tests/prototype/test_rt_pacs_bridge_abi.py`), `examples/dicom/store_scp.sal` E2E conflict/traversal checks (`tests/prototype/test_examples_e2e.py`), LPS/RAS type rejection (`space_frame_mismatch.sal`), and Classic CT HU oracle fuzz checks (`tests/m1/test_hu_oracle.py`).
- **Result**: Product fuzz targets passed with `0` crashes, hangs, or sanitizer defects. Permanently wired into `tools/verify.py` (`g3b-product-fuzz`) and `.github/workflows/linux-x86-64-g3b.yml` (legacy `med_dicom.py` simulation retired in `#531`: [model-sim-retirement.md](../verification/model-sim-retirement.md)).

## 3. G3b Domain & Usability Reviewer Sign-Off Form

| Review Item | Submitted Evidence | Verdict |
|---|---|---|
| Domain reviewer (DICOM input, rejection, and quarantine boundaries) | This document, `g3b-dicom-fuzz.json`, `review/m4-gateway/diff_verify.py` | [ ] Approve / [ ] Remediate |
| Usability reviewer (reconciliation CLI, review export, residual use risk) | `test_g3b_reconcile_and_hu.py`, `g3b-decision-package.md` | [ ] Approve / [ ] Remediate |
