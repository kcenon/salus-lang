# M1 Deliverables and Valid Input Seeds

> **Language**: **English** | [한국어](m1-readiness.ko.md)

Cross-checked the §8.3.2 M1 deliverables on baseline commit `85aeb9d` (2026-11-24). M1 materials are prepared before G1 and remain reusable even if Track L halts. The technical observations below are separate from G1, G2, G3, and G3b gate determinations. This cross-check does not cover new product behavior. [Track M Phases](../08-roadmap.md#832-track-m-phases) · [G0 Delegated Determination and Subsequent Boundaries](g0-review.md)

| M1 Requirement | Current Deliverables and Observations | Remaining Scope |
|---|---|---|
| Conformance corpora | Cross-checks 11 raw HL7 messages, 9 new FHIR R4 resources plus 5 existing M2 Patients, and 4 synthetic DICOM Part 10 CT files with existing readers. | End-to-end HL7 A08/A40/order/enhanced ACK behavior, FHIR profile/reference/terminology semantics and serialization, and full DICOM IOD and interoperability product determinations are separate. [HL7](../../review/m1-hl7/README.md#synthetic-raw-hl7-corpus) · [FHIR](../../review/m1-fhir/README.md) · [DICOM](dicom-network.md#m1-synthetic-part-10-corpus) |
| Valid fuzzing seeds | Recorded paths, SHA-256 hashes, formats, and expected observations for 17 files in the [TSV catalog](../../review/m1-seeds.tsv) referencing the originals. Default tests below read the originals. | This reproduction is limited to valid inputs and expected behavior within the designated scope. Per-gate fuzzing targets, cumulative CPU hours, and unresolved crash determinations are separate. [CPU Accounting and Scope](verification-cpu-budget.md) |
| Dictionary generators | Generates 19 supported UCUM notations, 5,310 DICOM PS3.6 element rows, and 35 selected HL7 THO terms from pinned official sources. Usage scope and source rights are documented in each record. | Applicability scope and versions of actual product dictionaries and consumer code will be frozen during implementation. [UCUM](m1-unit-oracle.md#ucum-supported-unit-dictionary-generation) · [DICOM](dicom-network.md#m1-ps36-tag-dictionary-generation) · [HL7](../../review/m1-hl7/README.md) |
| Simulators | Uses an MLLP sender, modality SCU, and FHIR mock server. The mock server reproduces post-save HTTP response loss and conditional PUT checks held before save after a competing commit. In the 2026-11-25 cross-check, the modality SCU sent all four M1 CT files to an independent Storage SCP. | G3 field fault drills, imaging gateway event boundaries, and M4 comparisons are separate. [Send, Loss, and Delay Reproduction](m2-a01-equivalence.md#m1-simulator-cross-check) · [CT Transmission Reproduction](#2026-11-25-pre-g1-deliverable-reproduction) |
| Independent oracles | Includes a rational UCUM conversion oracle with 398-case comparator and a 42-case oracle reconstructing pixels from synthetic stored values to compute HU. Expected values do not use generator or Salus numeric computation. | Formal G2 per-target raw bit observation and pre-P2 freeze, plus G3b comparison against the live HU path, remain. [Units](m1-unit-oracle.md#g2-minimum-cases-and-adoption-criteria) · [CT HU](g3b-ct-hu.md) |

## Catalog and Reader Evidence

The catalog points to repository-root-relative paths without copying or re-serializing cases. HL7 has 5 requests and 4 success/accept ACKs. FHIR has 4 JSON files accepted by the public R4 schema. DICOM has 4 CT files combining two transfer syntaxes and two person-name character sets. Patients from M2 snapshots are read from container JSON by existing FHIR tests and are not counted as standalone resource-file seeds. Error, missing-field, and unrecognized modifierExtension cases are also preserved in the existing corpora. The TSV SHA-256 is `cb134d21ad61a95c3621de331bba6bd23eea5909fd7ca0fb0d594d876e5291ff`. [Catalog Check](../../tests/m1/test_seed_catalog.py)

| File Suite | Live Valid Reading and Expected Values |
|---|---|
| HL7 ER7 | Reads CR boundaries, character set, event/structure, ACK stage, and original control ID from raw bytes. The valid A01 file is byte-identical to the message used in live Rust and Salus AST/MIR/native registration rehearsals, expecting correlated AA, 1 Patient, and 1 registration audit across all executions. Other HL7 raw reads are localized checks on fixed fields. [Raw Reading](../../tests/m1/test_hl7_corpus.py) · [Live A01 Expected Values](../../review/m2-equivalence/examples/reference.json) |
| FHIR R4 | Cross-checks two ImagingStudy statuses, Patient references, companion primitive extensions, and decimal token `1.50` in JSON. Also validates the structure of the four selected resources against the pinned official JSON Schema. [FHIR Reading and Schema](../../review/m1-fhir/README.md#two-verification-paths) |
| DICOM Part 10 | Cross-checks transfer syntax, SOP UID, PN groups, geometry, and pixels in both byte reading and independent pydicom reading. Expected pixels are 0, 127, 128, and 65535. [DICOM Reading and Regeneration](dicom-network.md#m1-synthetic-part-10-corpus) |

Default CI cross-checks the valid-case list of existing readers against all paths in the TSV and verifies per-file SHA-256. It also separately verifies that a valid hash of a rejection example cannot substitute for a valid example slot. Formats and expected values are cross-checked in the existing reader tests. Inputs and environment variables for extended runs using official FHIR/DICOM/HL7 sources and independent decoders are in the reproduction sections of each source document above. Raw HL7 files are CR-delimited ER7; when fed into the sender for A01, the existing MLLP path applies framing. The commands below require Python, prototype build tools, and `rustc` on `PATH` for A01 comparison.

```sh
python3 -IB -m unittest discover -s tests/m1 -p 'test_*.py'
python3 -IB review/m2-equivalence/rehearse.py --engine all --case training-admission
python3 -IB review/m1-units/rehearse.py --engines ast
python3 -IB review/m1-units/rehearse.py --engines both
python3 -IB review/m1-units/rehearse.py --engines both --pressure-pairs
python3 -IB review/m1-hu/oracle.py
```

On macOS arm64, 62 M1 tests including official sources and independent readers passed. Registered A01 matched 4 per-execution fixed expected values and 3 Rust-baseline comparisons (Rust 1.90.0). Unit comparisons matched expected values on all 88 numeric cases and 310 static rejections on both MIR and native paths. The HU oracle matched expected values across all 42 synthetic inputs. This record reflects prototype and offline tool observations on the current host.

## 2026-11-25 Pre-G1 Deliverable Reproduction

Reproduced all five M1 deliverable types defined in §8.3.2 on Salus baseline `e93f89634520043a6be2c2e3c69f0e71fa26bfc8`, using macOS arm64, Python 3.13.18, rustc 1.90.0, pydicom 3.0.2, pynetdicom 3.0.4, and jsonschema 4.23.0.

| M1 Deliverable | Observations from New Run |
|---|---|
| Conformance corpora | Read A01/A08/A40/ORM/OMI, original/enhanced ACKs, and UTF-8/EUC-KR from 11 fixed-byte HL7 ER7 files. Cross-checked resource definitions and value boundaries across 9 FHIR R4 fixtures and 5 M2 Patients. Regenerated bytes for the four DICOM Part 10 files matched originals, and raw reading plus pydicom agreed on both name charsets, both transfer syntaxes, geometry, and pixels. [HL7 Reader Tests](../../tests/m1/test_hl7_corpus.py) · [FHIR Reader Tests](../../tests/m1/test_fhir_corpus.py) · [DICOM Reader Tests](../../tests/m1/test_dicom_corpus.py) |
| Valid fuzzing seeds | Verified paths and SHA-256 hashes for 9 HL7, 4 FHIR, and 4 DICOM files. The TSV hash matches the November 24 record above. Reuses each reader's valid input set. [Seed Catalog](../../review/m1-seeds.tsv) · [Catalog Check](../../tests/m1/test_seed_catalog.py) |
| Dictionary generators | Generated 19 notations from UCUM 2.2 XML, 5,310 rows from DICOM PS3.6 2026d DocBook XML (5,268 data elements, 22 file meta, 19 directory, 1 RTP), and 35 entries from 9 pinned CodeSystem JSON files in HL7 THO 7.5.0. Regenerating each twice produced byte-identical files whose hashes below match prior records. [UCUM Source and Generator](m1-unit-oracle.md#ucum-supported-unit-dictionary-generation) · [DICOM Source and Generator](dicom-network.md#m1-ps36-tag-dictionary-generation) · [HL7 Source and Generator](../../review/m1-hl7/README.md) |
| Simulators | Piped A01 across Rust, AST, MIR, and native matched each expected value and the Rust baseline. 13 MLLP TCP and FHIR HTTP loopback tests covered correlated ACK, post-save response loss and redelivery, and pre-save delay with competing commits. New Storage SCU tests sent all 4 synthetic M1 files from each of the three engines to an independent pynetdicom Storage SCP (12 transfers); received command ID/SOP, negotiated syntax, charset and PN groups, Study/Series UIDs, geometry/pixel format/pixel bytes, success status, and clean release matched. Three-engine C-ECHO Verification SCU checks also passed. [A01 Runner](../../review/m2-equivalence/rehearse.py) · [FHIR Mock Server Tests](../../tests/m2/test_network.py) · [Modality SCU Tests](../../tests/dicom/test_store.py) · [C-ECHO Tests](../../tests/dicom/test_echo.py) |
| Independent oracles | Independent rational UCUM conversion checks matched 88 numeric cases and 310 static rejections on AST, MIR, and native each; 39 additional pressure candidates matched on MIR and native. HU computed stored values and HU directly from synthetic cell bytes and matched fixed expected values on 42 cases (10 stored cell, 6 affine, 3 padding, 17 invalid, 6 outside-scope). HU checks are also wired into the existing M1 CI suite. [Unit Comparator](../../review/m1-units/rehearse.py) · [Independent HU Calculation](../../review/m1-hu/oracle.py) · [HU Regression](../../tests/m1/test_hu_oracle.py) |

The official R4 4.0.1 JSON Schema SHA-256 is `2230406893b4cf002a4ee1e5e2bbeca22ac5d2d4931b3e9ef7b9594bbc376a01`, and ImagingStudy StructureDefinition is `c95aa595a5e78e33d7f7915eb01ea3915e5acfdca4dafee24ebd6af72ec0eb52`. Issues not reported by JSON Schema (such as missing status) were verified via pinned StructureDefinition cardinalities and local reading. [R4 Sources and Verification Scope](../../review/m1-fhir/README.md#two-verification-paths)

| Generated Output | Local Output SHA-256 |
|---|---|
| UCUM | `d2b27e1256b7aaa19e23cf46d6bf08d50fb135a9459b6e6bb97f2a224337d854` |
| DICOM PS3.6 | `29fdf21aaac8674746cb41be6fb8c7f19583bcce8e71ffb4cbb6d30fd29055d1` |
| HL7 THO | `998f91ccc54d82ead99639b7be1805fce9091863a2cb4f0c7e397530383fbcee` |

With `SALUS_DICOM_PS36_XML`, `SALUS_FHIR_R4_DIR`, and `SALUS_HL7_THO_DIR` pointed to the pinned sources and `SALUS_DICOM_CORPUS_DECODE=1` enabled, all 65 M1 regression tests passed with 0 skips. Use the commands below together with the M1/A01 commands from the previous section. Install the Python package versions above in the virtual environment and ensure `rustc` is on `PATH` for Rust comparisons. Generator sources and invocation instructions are in the table links.

```sh
python3 -IB tests/m2/test_network.py -v
python3 -IB -m unittest discover -s tests/dicom -p test_store.py -k test_modality_scu_sends_the_committed_m1_ct_corpus
python3 -IB -m unittest discover -s tests/dicom -p test_echo.py -k test_pynetdicom_as_scp
```

All five reusable pre-G1 M1 deliverable types met the technical scope of §8.3.2. G1 in §8.3.3 is judged by project decision owner `kcenon`, including participant and investment criteria (per the 2026-12-06 decision, participant observations were removed from G1 criteria). Product-path FHIR conformance, DICOM interoperability with two external implementations and formal HU comparison, per-gate fuzzing, clinical/usability approvals, and gate determinations are recorded separately with their respective criteria and actual results. [Phases and Gates](../08-roadmap.md#832-track-m-phases) · [Roles and Reviews](../08-roadmap.md#811-roles-development-records-and-primary-source-verification)

## M2, M3, and Next Steps

- **M2 MVP, before P3** · Current Rust and Salus prototypes cross-checked A01 ACK, final Patient, audit, redelivery, rejection, crash-kill, and FHIR failure in local rehearsals, sharing TCP, SQLite, and FHIR boundaries. What remains for the formal reference is the path actually satisfying common acceptance and M3 controls, reuse scope, and a frozen starting baseline and work log for authoring cost. The M2 author's G1 comparison setup, defect suites, and real-participant pilot/main study procedures and resource checks also follow their adopted criteria. [Common Acceptance](b-a01-acceptance.md) · [Hypothesis B](mvp-authoring-cost.md) · [G1 Design](g1-hypothesis-a.md)
- **M3 MVP, before P3** · The plan addresses wrong-patient merge, duplicate registration, charset corruption, ACK loss, audit buffer failure, and operational use of demo artifacts. Links between these six hazards and existing A01 tests, plus remaining implementation, are documented in the review draft. Per-scenario product implementation locations and `#[verifies]` traceability, field fault-drill protocols to freeze before P3, and product-specific reviews remain outside this document's observation scope. [M3 MVP Test Links](m3-mvp-hazards.md) · [P0 Hazard Register](../../spec/p0-hazards.md) · [MVP Exit Criteria](../08-roadmap.md#89-definition-of-the-first-milestone-mvp)
- **Before P3b** · Live FHIR updates for M2 A08/A40, the M3 imaging gateway portion, and the M4 reference and transition model will be cross-checked separately. M1's A08/A40 raw messages and FHIR delayed-write harness are reusable inputs and observation points. [Track M Dependencies](../08-roadmap.md#832-track-m-phases) · [G3b Criteria](../08-roadmap.md#833-gates)

Next preparation steps can strengthen M2 reference materials and M3 MVP hazard/verification links. Entry to the P3 product path is gated on prior gates, M2/M3 MVP, fault-drill protocols, and §8.11 FHIR primary-source verification. [Component Allocation](../08-roadmap.md#834-component-allocation-table) · [Post-G0 Prerequisites](g0-review.md)
