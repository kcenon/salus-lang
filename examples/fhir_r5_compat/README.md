# FHIR R4 vs R5 Resource Differences and Version Negotiation Boundary Example (`#90`)

> **Language**: **English** | [한국어](README.ko.md)

This example models explicit version negotiation between FHIR R4 (`4.0.1`) and R5 (`5.0.0`), schema differences across representative resources (`MedicationRequest`, `DiagnosticReport`, `Observation`, `Patient`), preservation of existing R4 acceptance invariants (no silent conversion), and fail-closed blocking of `modifierExtension` in Salus, cross-verified across all three execution engines (AST, MIR, and LLVM native) and an independent Python oracle (`tests/prototype/test_fhir_r5_acceptance.py`).

## Files

- `fhir_r5_compat.salproj`: Project entry point, test, and requirements traceability configuration
- `fhir_r5_compat.requirements.txt`: 4 requirements (`REQ-R5-01`..`04`) and 4 risk controls (`RC-R5-*`)
- `r5/negotiate.sal`: Explicit `fhirVersion` negotiation and rejection of unsupported or mismatched versions
- `r5/version_diff.sal`: R4 vs R5 compatibility/incompatibility classification for representative resources and `modifierExtension` blocking
- `main.sal`: Runner for 9 synthetic scenarios and a 4-case `#[test]` verification suite

## Running and Verification

```bash
compiler/prototype/build/salus run examples/fhir_r5_compat/main.sal
compiler/prototype/build/salus verify examples/fhir_r5_compat/fhir_r5_compat.salproj
compiler/prototype/build/salus test examples/fhir_r5_compat/fhir_r5_compat.salproj
python3 tests/prototype/test_fhir_r5_acceptance.py
```

Detailed re-evaluation records are documented in [`docs/prereg/v1.2-fhir-r5-compat.md`](../../docs/prereg/v1.2-fhir-r5-compat.md).
