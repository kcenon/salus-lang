# Batch Re-Evaluation of 18 Post-G4 Long-Term / Conditional Roadmap Items (Stage 9)

> **Language**: **English** | [한국어](post-v1-longterm-reevaluation.ko.md)

As of 2026-12-07 at commit `75098fd`, for the 18 long-term/conditional issues (`#79`~`#91`, `#94`, `#95`, `#97`, `#99`, `#102`) classified for re-evaluation after v1 release (G4 passage), this document organizes (1) prerequisite gate satisfaction, (2) clinical demand and investment efficiency relative to alternatives, and (3) post-v1 roadmap recommendations (**Adoption Candidate / Deferred / Rejected (Delegated Externally)**), and drafts pre-registration (prereg) outlines for the adoption candidates. Final adoption will be decided by `kcenon` at G4 ⑦.

---

## 1. Batch Re-Evaluation Table for the 18 Long-Term / Conditional Items

| Issue | Topic | ① Prerequisite Gate Conditions | ② Clinical Demand · Investment Efficiency vs. Alternatives | ③ Recommendation |
|---|---|---|---|---|
| `#97` | DICOM MWL (Modality Worklist) | G3b·G4 pass + P4 SCU/SCP complete | **Very high** — root prevention of imaging study mis-matching (pre-exam order query from modalities). High efficiency by reusing the existing `med.dicom` core | **Adoption candidate (v1.1 priority 1)** |
| `#102` | DICOM Storage Commitment | G3b·G4 pass + P4 PACS complete | **High** — prevents image loss (persistent storage guarantee before modality deletion). Connects directly to existing `GatewayJournal` | **Adoption candidate (v1.1 priority 1)** |
| `#95` | FHIR IG profile validation | G3·G4 pass + `med.fhir` complete | **High** — mandatory for national FHIR interoperability certifications such as KR Core / US Core. Extends JSON Schema + StructureDefinition validator | **Adoption candidate (v1.1 priority 2)** |
| `#80` | 3D rendering volume reconstruction, display, and measurement | G4 pass + M5 corpus (`#28`) complete | **Medium–high** — radiology/surgical measurement accuracy. Efficient to bridge GPU/VTK over C ABI on top of M5 geometric verification | **Adoption candidate (v1.2, measurement & reconstruction first)** |
| `#89` | Additional native targets (formal Linux arm64, macOS arm64) | G2·G4 pass | **High** — growing adoption of Apple Silicon and ARM64 hospital servers/edge devices. LLVM backend already supports multiple targets | **Adoption candidate (v1.1)** |
| `#99` | DICOM MPPS (Performed Procedure Step) | G3b·G4 + `#97` MWL | **Medium** — exam progress status reporting. Add based on hospital RIS integration demand after MWL adoption ([Re-evaluation & oracle evidence](v1.2-dicom-mpps.md)) | **Deferred (v1.2 conditional)** |
| `#90` | FHIR R5 support | G3·G4 pass | **Low–medium** — R4 (4.0.1) remains dominant in clinical practice. Initiate after confirming R5 adoption rate ([Re-evaluation & oracle evidence](v1.2-fhir-r5-compat.md)) | **Deferred** |
| `#94` | FHIRPath evaluator | G3·G4 + `#95` IG validation | **Medium** — partially needed for evaluating `#95` IG invariants. Review an IG-essential subset rather than the full spec ([Re-evaluation & oracle evidence](v1.2-fhirpath-subset.md)) | **Deferred (conditional on `#95`)** |
| `#84` | Class C allocation-free execution & qualification evidence | G4 pass + static stack / SMT research | **Specialized demand** — Class C embedded devices such as infusion pumps. Qualification cost is prohibitive for a solo developer | **Deferred (pending external partner)** |
| `#86` | Cortex-R/M embedded targets | `#84` Class C + G4 | **Specialized demand** — meaningful only in combination with `#84` | **Deferred (depends on `#84`)** |
| `#85` | Parallel task borrow lifetime rules | G2·G4 + `#20` borrowck-2 | **Low–medium** — `Arc<T>` and value copies satisfy v1/v1.1 requirements | **Deferred** |
| `#83` | Precision execution mode memory model & tracing | G2·G4 | **Low–medium** — ASan/UBSan + MIR VM detect most defects | **Deferred** |
| `#81` | wasm32 web viewer target | G4 + `#80` | **Medium** — existing OHIF/Cornerstone.js ecosystems are strong for web viewers, lowering efficiency of direct implementation | **Deferred** |
| `#87` | Safe Salus image codecs | G4 + `#78` codec sandbox | **Low** — `#78` separate-process sandbox + OpenJPEG/libjpeg-turbo overwhelmingly wins on performance and verification | **Rejected (keep sandbox delegation)** |
| `#82` | Direct C++ header import (`import cpp`) | G4 + `#45` C ABI | **Very low efficiency** — a multi-year problem even for Swift/Rust; C ABI shims (`#45`) suffice | **Rejected (keep C ABI)** |
| `#79` | Native GUI execution model & accessibility | G4 | **Very low efficiency** — separating web/native UI frameworks from the `med.ops` API is better for regulation and maintenance | **Rejected (keep boundary API separation)** |
| `#91` | HL7 CDA support | G3·G4 | **Low** — new integrations center on FHIR R4/KR Core; delegate legacy CDA to external converters | **Rejected (delegate to external converters)** |
| `#88` | Compiler self-hosting | G4 + full language grammar stability | **No clinical value** — retaining the C++20/LLVM toolchain is better for stability and qualification evidence management | **Rejected (out of v1.x scope)** |

---

## 2. Pre-Registration (Prereg) Drafts for the 5 Adoption Candidates

1. **`#97` DICOM MWL + `#102` Storage Commitment (v1.1 Imaging Workflow Expansion)**
   - **Entry gate**: G4 pass and P4 C-FIND/C-STORE SCP acceptance complete.
   - **Goals & verification**: RIS order list → MWL C-FIND SCP responses (including Korean `ISO_IR 192`/`ISO 2022 IR 149`), and `N-ACTION`/`N-EVENT-REPORT` Storage Commitment reporting success only after persistent `fsync` confirmation. Zero discrepancies in interoperability with two external implementations: `DCMTK` (`findscu`/`storescu`) and `pynetdicom`.
   - **Supporting evidence**: For `#97`, synthetic worklist and patient-matching oracle tests and re-evaluation records are frozen in [v1.1-dicom-mwl.md](v1.1-dicom-mwl.md), `examples/dicom_mwl/`, and `tests/dicom/test_mwl_acceptance.py`; for `#102`, Storage Commitment persistent `fsync`, delayed response, partial failure, and restart-recovery oracle tests and re-evaluation records are frozen in [v1.1-dicom-stgcmt.md](v1.1-dicom-stgcmt.md), `examples/dicom_stgcmt/`, and `tests/dicom/test_stgcmt_acceptance.py`.
2. **`#95` FHIR IG Profile Validation (v1.1 Interoperability Hardening)**
   - **Entry gate**: G4 pass and `med.fhir` R4 client complete.
   - **Goals & verification**: Using frozen KR Core / US Core `StructureDefinition` bundles as input, validate required cardinalities, bound code systems (`#47`), and `modifierExtension` (`#51`) statically and at runtime. Cross-check 100% agreement against the official HL7 FHIR Validator output.
   - **Supporting evidence**: For `#95`, oracle tests comparing base R4 passes against KR Core IG profile violations and re-evaluation records are frozen in [v1.1-fhir-ig-validation.md](v1.1-fhir-ig-validation.md), `examples/fhir_ig_validator/`, and `tests/prototype/test_fhir_ig_acceptance.py`.
3. **`#89` Additional Native Target Approval Testing (v1.1 Formal Linux arm64 · macOS arm64)**
   - **Entry gate**: G2 Linux x86-64 pass and G4 pass.
   - **Goals & verification**: Achieve zero discrepancies per target across 16 G2 cases + 16 ASan/UBSan cases + 398 UCUM unit oracle cases + 42 CT HU oracle cases.
   - **Supporting evidence**: For `#89`, the four measured `Darwin-arm64` (`macOS arm64`) evidence sets (`normal.json`, `sanitized.json`, `unit-oracle-398.json`, `hu-two-paths-42.json`), the distinction between prototype execution environments and approved targets, and ABI distribution restrictions are frozen in [v1.1-native-target-approval.md](v1.1-native-target-approval.md), `review/target-approval/macos-arm64/`, and `tests/g2/test_target_approval_contract.py`.
4. **`#80` 3D Volume Reconstruction & Measurement Acceptance Scope (v1.2)**
   - **Entry gate**: G4 pass and M5 synthetic slice corpus (`#28`) reference values finalized.
   - **Goals & verification**: After IPP sorting, spacing correction, and gantry-tilt detection, verify 3D distance/volume measurement error `≤ 0.1 mm` against an independent geometric oracle (with rendering display separated across the C ABI boundary).
   - **Supporting evidence**: For `#80`, 3D volume geometric verification, measurement oracles, viewer hazard analysis, and GPU/C ABI boundary review are frozen in [v1.2-3d-volume-acceptance.md](v1.2-3d-volume-acceptance.md), `examples/volume_3d_measure/`, and `tests/prototype/test_volume_3d_acceptance.py`.
