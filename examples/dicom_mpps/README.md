# DICOM MPPS (Modality Performed Procedure Step) Example (`#99`)

> **Language**: **English** | [한국어](README.ko.md)

An example modeling DICOM PS3.4 Appendix F (SOP Class `1.2.840.10008.3.1.2.3.3`) `N-CREATE` / `N-SET` performed procedure step state transitions, duplicate/out-of-order error handling, terminal-state immutability, and completion/discontinuation gates in Salus, cross-checked across all three execution engines (AST, MIR, LLVM native) and an independent Python oracle (`tests/dicom/test_mpps_acceptance.py`).

## Project Files

- `dicom_mpps.salproj`: Project entry point, test, and requirements traceability configuration
- `dicom_mpps.requirements.txt`: 4 requirements (`REQ-MPPS-01`..`04`) and 4 risk controls (`RC-MPPS-*`)
- `mpps/state_machine.sal`: Pure functions for `N-CREATE` / `N-SET` transition evaluation and state updates
- `mpps/audit.sal`: Audit recorder preserving the `Phi<str>` non-disclosure boundary
- `main.sal`: Runner for 9 synthetic scenarios and 4 `#[test]` verification suites

## Run and Verify

```bash
compiler/prototype/build/salus run examples/dicom_mpps/main.sal
compiler/prototype/build/salus verify examples/dicom_mpps/dicom_mpps.salproj
compiler/prototype/build/salus test examples/dicom_mpps/dicom_mpps.salproj
python3 tests/dicom/test_mpps_acceptance.py
```

Detailed re-evaluation records are documented in [`docs/prereg/v1.2-dicom-mpps.md`](../../docs/prereg/v1.2-dicom-mpps.md).
