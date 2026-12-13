# FHIR R4 Base vs IG Profile Validation Acceptance Example

> **Language**: **English** | [한국어](README.ko.md)

Issue `#95` (`v1.1` candidate) evaluation project demonstrating the clear
responsibility boundary between base FHIR R4 structural validation and
KR Core / US Core Implementation Guide (IG) profile validation.

## Modules

- `ig/r4_base.sal`: Base FHIR R4 structural checks (`resourceType`, required
  Observation `status`/`code`, administrative gender value set) and fail-closed
  rejection of unsupported `modifierExtension` (`RC-FHIR-MODIFIER-EXT`).
- `ig/profile.sal`: KR Core Patient (`1..*` identifier/name, `1..1` gender,
  KR identifier system binding) and KR Core Vital Signs (`observation-category`
  + `http://loinc.org` binding, `1..1` subject and `effectiveDateTime`) checks
  that explicitly distinguish `BASE_PASS_PROFILE_FAIL` from `BASE_FAIL` and
  `MODEXT_REJECTED`.
- `main.sal`: Deterministic harness covering 6 paired cases identically across
  AST, MIR, and LLVM native engines.

## Commands

```sh
compiler/prototype/build/salus run examples/fhir_ig_validator/main.sal
compiler/prototype/build/salus verify examples/fhir_ig_validator/fhir_ig_validator.salproj
python3 -IB tests/prototype/test_fhir_ig_acceptance.py
```
