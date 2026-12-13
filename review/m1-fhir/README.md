# M1 Synthetic FHIR R4 Corpus

> **Language**: **English** | [한국어](README.ko.md)

Cross-checks the structural and representation boundaries of §5.3 against FHIR **R4 4.0.1**. Uses 9 new synthetic JSON resources and 5 final `Patient` representations from the three existing M2 snapshots. The M2 resources are read directly from `patients`; differences in resource IDs assigned by the two implementations are neither erased nor copied from the originals. [New resources](corpus/) · [M2 output representations](../m2-equivalence/examples/) · [FHIR design](../../docs/05-network-hl7.md#53-fhir)

| File | Pinned Expectation |
|---|---|
| `study-available`, `study-entered-in-error` | Places two states, `available` and `entered-in-error`, on the same synthetic Study UID. `subject.reference` is `Patient/p-71` from the existing M2 baseline artifacts. |
| `study-missing-status`, `study-missing-subject`, `study-invalid-status` | Checks simultaneous omission of `status` and `_status`, omission of `subject`, and out-of-allowlist `complete`, respectively. |
| `patient-primitive-extension` | Omits the `birthDate` value and puts `data-absent-reason=unknown` in `_birthDate.extension`. A separate ordinary extension is included as a target to preserve verbatim. |
| `patient-unknown-modifier` | Places a synthetic unrecognized URL in `modifierExtension`. Even if JSON structure passes, it is a modifier extension whose semantics cannot be verified. Included as input to check against future `UnknownModifier` in Salus typed access. |
| `observation-decimal`, `observation-quoted-decimal` | Distinguishes the raw JSON numeric token `1.50` from the quoted string `"1.50"` in a Quantity. The latter does not match the R4 Quantity numeric type. |

The cardinality of R4 `ImagingStudy.status` and `subject` is 1..1 each. `subject` may reference Patient, Device, or Group, and is pinned to Patient in this corpus. A primitive JSON single value may have an extension on its underscore companion object such as `_birthDate` without a value. Primitive decimal is a JSON number, and the trailing zero in `1.50` carries precision information. Token checks in this corpus inspect numeric token spelling rather than numeric equality. [R4 ImagingStudy](https://hl7.org/fhir/R4/imagingstudy.html) · [R4 JSON primitives](https://hl7.org/fhir/R4/json.html#primitive) · [R4 decimal](https://hl7.org/fhir/R4/datatypes.html#decimal) · [Data Absent Reason extension](https://hl7.org/fhir/R4/extension-data-absent-reason.html)

## Two Verification Paths

The offline test checks the pinned fields and tokens above and the resource IDs reused from M2. `study_issue` is a narrow check verifying the three structural rejections in this corpus. External reference resolution, series/instance and procedure/reason, other structural invariants, and extension semantics are separate scopes. `entered-in-error` checks only the body status.

```sh
python3 -IB -m unittest discover -s tests/m1 -p test_fhir_corpus.py
```

The additional test with official artifacts supplied runs the published R4 JSON Schema (draft-06) resource definitions via `jsonschema` 4.23.0. The official `ImagingStudy` StructureDefinition is checked separately for cardinality, target types, and required bindings. Source files are downloaded outside the working directory, and their SHA-256 hashes are pinned in the test source. [Official R4 JSON Schema ZIP](https://hl7.org/fhir/R4/fhir.schema.json.zip) · [Official R4 ImagingStudy StructureDefinition](https://hl7.org/fhir/R4/imagingstudy.profile.json) · [R4 Validation](https://hl7.org/fhir/R4/validation.html)

```sh
fhir_work=$(mktemp -d)
python3 -m venv "$fhir_work/venv"
"$fhir_work/venv/bin/python" -m pip install 'jsonschema==4.23.0'
curl -fsSL https://hl7.org/fhir/R4/fhir.schema.json.zip -o "$fhir_work/schema.zip"
unzip -p "$fhir_work/schema.zip" fhir.schema.json > "$fhir_work/fhir.schema.json"
curl -fsSL https://hl7.org/fhir/R4/imagingstudy.profile.json -o "$fhir_work/imagingstudy.profile.json"
SALUS_FHIR_R4_DIR="$fhir_work" "$fhir_work/venv/bin/python" -IB -m unittest discover -s tests/m1 -p test_fhir_corpus.py
```

As a result of execution, the official JSON Schema accepted 6 of the 9 new resources and all 5 M2 `Patient` resources. Missing `subject`, status `complete`, and string decimal failed with `required`, `enum`, and `type` errors respectively. The case missing both `status` and `_status` passed the published JSON Schema; cross-checked against 1..1 in the official StructureDefinition, this case is rejected by a separate local check. These results represent what is verifiable with the published schema; official Java Validator execution, profiles, references, and terminology conformance remain separate. Preserving and blocking the two extension inputs and Salus round-trip verification of decimal spelling also remain for the P3 implementation. [Tests and pinned hashes](../../tests/m1/test_fhir_corpus.py)

On 2026-11-24 at baseline `a275d61`, running the pinned tests before creating the files confirmed 8 missing-file errors. After adding the files, 4/4 offline tests and 6/6 tests with official artifacts supplied passed.
