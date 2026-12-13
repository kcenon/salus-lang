# P4 Design Baseline: PACS Query/Retrieve, DICOMweb, De-identification, and Codec Isolation (Issues #31, #74~#78)

> **Language**: **English** | [한국어](p4-pacs-baseline.ko.md)

This document summarizes the P4 design baseline to be started after v1 release (G4 passage) and the product acceptance gap relative to the `examples/dicom/` loopback exercise (`#31`).

| Area / Issue | Current `examples/dicom/` Exercise | P4 Product Acceptance Requirements | Implementation Ref / Tests |
|---|---|---|---|
| C-FIND/C-MOVE/C-GET SCU/SCP (`#74`, `#75`) | Single loopback C-ECHO/C-STORE | Patient reconciliation, privilege verification, mini-PACS indexing, destination AE verification | `tools/p4_pacs.py`, `tests/prototype/test_p4_pacs.py` |
| DICOMweb (`#76`) | None | QIDO-RS/WADO-RS/STOW-RS + TLS 1.3/mTLS and authentication integration | `tools/p4_pacs.py` |
| PS3.15 De-identification (`#77`) | None | Distinction between pseudonymization (key-based deterministic token) vs anonymization (irreversible) + rejection of burned-in pixel PHI | `deidentify_ps315` (`test_p4_pacs.py`) |
| External Codec Sandbox (`#78`) | None | Isolate external C/C++ codecs (JPEG2000/HTJ2K, etc.) in a separate process to block crashes and memory corruption + penetration testing | `decode_in_sandbox` (`test_p4_pacs.py`) |

- **P4 Completion Gate Requirements (Roadmap §8.3.3)**: Domain review, PS3.15 Annex E profile/option cross-check, pixel-data burned-in PHI review, codec sandbox penetration testing, and patient reconciliation testing for prior-study queries.
