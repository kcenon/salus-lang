# Clinical Terminology Code Validation and Concept-Polymorphic Evaluator (`med_coding`)

> **Language**: **English** | [한국어](README.ko.md)

A multi-module example project that validates LOINC, SNOMED CT, KCD-8, and KCD-9 clinical terminology codes received from external EMR/FHIR messages at runtime, and evaluates laboratory, diagnosis, and procedure records through a unified interface using Salus `concept`/`impl` generic constraints and `#[derive(Clone)]`.

## Salus Language Features Demonstrated

- **Runtime clinical terminology code validation (`loinc::parse`, `snomed::parse`, `kcd8::parse`, `kcd9::parse`)**: Unlike compile-time literals (`loinc!`), validates external strings against checksum and format rules and returns `Result<Code<...>, ...>`.
- **Character-set validation (`text::contains_only`)**: Verifies that hospital Order IDs contain only allowed characters (`0-9`, `A-Z`, `-`).
- **Concept-based polymorphism (`concept`, `impl`, `<T: ClinicalRecord>`)**: Distinct clinical record structs (`LabOrder`, `DiagnosisClaim`, `ProcedureClaim`) implement the same `ClinicalRecord` concept and are safely invoked through generic constrained functions via compile-time monomorphization.
- **Deterministic cloning (`#[derive(Clone)]`)**: Clones audit snapshots without mutating the original clinical records.
- **Audit logging & traceability (`trace::audit`, `#[req]`, `#[risk_control]`, `#[verifies]`)**: Records validation approvals and rejections to the audit stream.

## File Structure

| File | Role |
| --- | --- |
| `med_coding.salproj` | Defines the project entry point, check directories, and requirement list |
| `med_coding.requirements.txt` | 4 requirement IDs (`REQ-COD-PARSE`, `REQ-COD-CONCEPT`, `REQ-COD-CLONE`, `REQ-COD-AUDIT`) |
| `coding/validator.sal` | Runtime LOINC/SNOMED/KCD-8/KCD-9 parsing and Order ID character-set checks |
| `coding/protocol.sal` | `ClinicalRecord` concept, 3 structs (`#[derive(Clone)]`), `impl` blocks, and generic evaluator functions |
| `coding/registry.sal` | Batch evaluation of clinical records, cloned snapshot comparison, and `trace::audit` logging |
| `main.sal` | Valid/invalid code verification, concept polymorphism output, and `#[verifies]` unit tests |

## Running and Verification

```sh
# 1. Run the program (AST / MIR / LLVM native)
compiler/prototype/build/salus run examples/med_coding/main.sal
compiler/prototype/build/salus run --engine mir examples/med_coding/main.sal

# 2. Cross-check unit tests across all three engines
compiler/prototype/build/salus test --engines=both examples/med_coding

# 3. Verify project structure and requirement traceability
compiler/prototype/build/salus verify examples/med_coding/med_coding.salproj
```
