# P4 Design Baseline: PACS Query/Retrieve, DICOMweb, De-identification, and Codec Isolation (Issues #31, #74~#78)

> **Language**: **English** | [한국어](p4-pacs-baseline.ko.md)

This document summarizes the P4 design baseline to be started after v1 release (G4 passage) and the product acceptance gap relative to the `examples/dicom/` loopback exercise (`#31`).

| Area / Issue | Current v1 Product Baseline | P4 Product Acceptance Requirements (Post-v1) | Reference / Product Tests |
|---|---|---|---|
| C-FIND/C-MOVE/C-GET SCU/SCP (`#74`, `#75`) | Loopback C-ECHO/C-STORE & Basic Q/R (`examples/dicom/`, `tests/dicom/test_query_retrieve.py`) | Patient reconciliation, privilege verification, mini-PACS indexing, destination AE verification | Post-v1 planned (`#74`, `#75`; prototype model retired per `#516`/`#531`, see [model-sim-retirement.md](../verification/model-sim-retirement.md)) |
| DICOMweb (`#76`) | None | QIDO-RS/WADO-RS/STOW-RS + TLS 1.3/mTLS and authentication integration | Post-v1 planned (`#76`) |
| PS3.15 De-identification (`#77`) | PS3.15 Basic Profile & burned-in guard (`examples/dicom_deid/`, `tests/prototype/test_rt_pacs_bridge_abi.py`, `tests/prototype/test_examples_e2e.py`) | Distinction between pseudonymization (key-based deterministic token) vs anonymization (irreversible) | `#77` dual-mode extension post-v1; Basic Profile covered in product tests |
| External Codec Sandbox (`#78`) | Uncompressed / checked transfer-syntax limits in v1 | Isolate external C/C++ codecs (JPEG2000/HTJ2K, etc.) in a separate process to block crashes and memory corruption + penetration testing | Post-v1 planned (`#78`) |

- **P4 Completion Gate Requirements (Roadmap §8.3.3)**: Domain review, PS3.15 Annex E profile/option cross-check, pixel-data burned-in PHI review, codec sandbox penetration testing, and patient reconciliation testing for prior-study queries.
