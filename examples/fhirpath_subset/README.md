# FHIRPath IG Invariant Subset Evaluator Example (`#94`)

> **Language**: **English** | [한국어](README.ko.md)

This example models the three-valued logic and empty-collection propagation semantics of the FHIRPath 2.0 subset required by FHIR R4 / KR Core IG invariants (`obs-6`, `obs-7`, `kr-bp-2comp`, `vital-positive`), along with fail-closed diagnostics for unsupported operations (`resolve()`, `memberOf()`, `repeat()`, `matches()`, etc.) in Salus, cross-verified across all three execution engines (AST, MIR, and LLVM native) and an independent Python oracle (`tests/prototype/test_fhirpath_acceptance.py`).

## Files

- `fhirpath_subset.salproj`: Project entry point, test, and requirements traceability configuration
- `fhirpath_subset.requirements.txt`: 4 requirements (`REQ-FP-01`..`04`) and 4 risk controls (`RC-FP-*`)
- `fp/diagnostics.sal`: Supported/unsupported operator classification and evaluation depth limit (`<= 16`) checks
- `fp/evaluator.sal`: FHIRPath three-valued logic (`or`, `and`, `implies`), empty-collection comparison propagation, and representative IG invariant evaluation
- `main.sal`: Runner for 10 synthetic scenarios and a 4-case `#[test]` verification suite

## Running and Verification

```bash
compiler/prototype/build/salus run examples/fhirpath_subset/main.sal
compiler/prototype/build/salus verify examples/fhirpath_subset/fhirpath_subset.salproj
compiler/prototype/build/salus test examples/fhirpath_subset/fhirpath_subset.salproj
python3 tests/prototype/test_fhirpath_acceptance.py
```

Detailed re-evaluation records are documented in [`docs/prereg/v1.2-fhirpath-subset.md`](../../docs/prereg/v1.2-fhirpath-subset.md).
