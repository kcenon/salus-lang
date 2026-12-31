# 07. Regulatory Readiness: Artifacts Come from Code

> A programming language cannot replace regulatory clearance. The goal is to **consistently extract the artifacts required by IEC 62304 and related standards directly from code and builds**, reducing manual effort and drift between code and documentation.

## 7.1 Applicable Standards and Salus Touchpoints

The scope verified against publicly available IEC/ISO texts and tables of contents, along with full-text cross-check items, is recorded in [G0 Design Basis](prereg/g0-standards.md).

| Standard / Regulation | Core Requirements | Salus Capabilities |
|---|---|---|
| IEC 62304:2006+A1:2015 | SW safety classification (A/B/C) and class-specific activities, traceability (5.1.1, all classes), SOUP (5.3.3, 5.3.4, 7.1.3, 8.1.2), change risk management (6.2.3, 7.4), configuration management (Clause 8), problem resolution (Clause 9). Edition 2 has not yet been published (7.2) | Safety class profiles, `#[req]`/`#[verifies]`, SOUP metadata, impact analysis, crash signatures |
| ISO 14971:2019, ISO/TR 24971:2020 (guidance) | Risk analysis, risk control, verification of control implementation and effectiveness (7.2) | `#[risk_control("RC-...", hazard = "HAZ-...")]`, mandatory abnormal-value verification, `unsafe` rationale report, plaintext channel report |
| IEC 81001-5-1:2021 | Secure SW lifecycle: threat modeling, secure coding, vulnerability management | Memory safety, TLS by default, SBOM, `salus audit` |
| IEC 82304-1:2016 | Requirements for health software products running on general-purpose platforms. Software embedded in dedicated hardware (e.g., pumps) is out of scope | Release evidence and instructions-for-use materials. Reproducible builds and provenance attestations are supporting means |
| IEC 62443-4-1·4-2 | Secure product development lifecycle, component security requirements (auditable events CR 2.8, etc.). For medical devices, IEC 81001-5-1 and IEC TR 60601-4-5 inherit this content | mTLS node authentication, security event channel, mandatory timeouts |
| IEC 80001-1:2021 | Risk management for IT networks incorporating medical devices (hospital responsibility). Manufacturers provide security information (MDS2, etc.) | Plaintext channel list, SBOM, security event export |
| Digital Medical Products Act Articles 5, 14, 32 (effective 2026-10-08), MFDS notices & guidelines | The Digital Medical Products Act takes precedence for digital medical devices. Manufacturers/importers and software maintenance contractors under Article 26 must follow security guidelines. Article 14 also applies to digital medical devices forming part of digital combination drug-device products. [Statute text](https://www.law.go.kr/LSW/lsInfoR.do?chrClsCd=010202&efYd=20261008&lsiSeq=285333) | `salus sbom` and `salus audit` support component identification and vulnerability checks (7.4). The product organization operates security activities and data protection, and determines applicable submission materials. |
| Medical Service Act | Management and preservation of electronic medical records (Article 23), notification of medical information breach incidents (Article 23-3) | Audit logs, security events |
| FD&C Act §524B(a)–(d) | Applies when submitting a cyber device under §524B(c) via pathways enumerated in §524B(a), with potential exemptions under §524B(d). Sponsors must: (1) submit a plan to monitor, identify, and address postmarket cybersecurity vulnerabilities and exploits in a reasonable time, including Coordinated Vulnerability Disclosure (CVD) and related procedures; (2) design, develop, and maintain processes providing reasonable assurance of cybersecurity for the device and related systems, and make postmarket updates/patches available—on a reasonably justified regular cycle for known unacceptable vulnerabilities, and as soon as possible out of cycle for critical vulnerabilities that could cause uncontrolled risks; (3) submit an SBOM including commercial, open-source, and off-the-shelf software components; and (4) comply with additional regulatory requirements. [21 U.S.C. §360n–2](https://uscode.house.gov/us/usc/119-124/t21/s360n-2/) | `salus sbom` and `salus audit` support product submission materials and checks. The product organization operates CVD, patching, and support processes for the product and related systems. G4 verifies Salus's own CVD, patching, defect notification procedures, and support period. |
| FDA Premarket Cybersecurity Final Guidance (2026-02-03), QMSR (effective 2026-02-02) | The guidance recommends a threat model and cybersecurity risk management documentation (V.A), a machine-readable SBOM with component support status and end-of-support dates (V.A.4.b), and cybersecurity management plan content (VI.B, VII.C). Component support information may be included in the SBOM or submitted separately (e.g., as an appendix). Non-binding recommendations read alongside statutory §524B obligations. [Cybersecurity Guidance](https://www.fda.gov/media/119933/download) · [QMSR](https://www.fda.gov/medical-devices/postmarket-requirements-devices/quality-management-system-regulation-qmsr) | Salus chooses to embed support status and end-of-support dates directly in the SBOM (7.4). The product organization authors product-scoped threat models, management plans, and submission packages. |
| Personal Information Protection Act (PIPA) · HIPAA · GDPR | Protection of sensitive and unique identifying information, encrypted storage of resident registration numbers (Article 24-2), access logs (Security Safeguards Standards), pseudonymized information processing (Article 28-2 et seq.) | `Phi<T>`/`Secret<T>` (enforcing encryption at rest), audit logs, pseudonymized/anonymized types |
| IEC 62366-1:2015+A1:2020 | Usability engineering for medical devices: use specification, use-related risk analysis, formative and summative evaluation | Product UIs are owned by the product's usability engineering file. As an exception, for the reconciliation CLI built by Salus, Salus performs usability engineering (use specification, UI specification, task walkthroughs) and hands off the results to the product via the safety manual and `usability/` in the evidence package. Formative evaluation with representative users is conducted when users can be recruited and is not a gate condition; if not conducted, that fact is handed off as well ([08](08-roadmap.md) 8.15 #19). Use-related hazards of the boundary API are also included in the hazard analysis ([08](08-roadmap.md) 8.14) |
| IEC 60601-1-8:2006+A1:2012+A2:2020 (alarm systems), IEC TR 80001-2-5:2014 (distributed alarm systems) | Alarm prioritization, acknowledgment and latching, delivery confirmation. Because 60601-1-8 targets ME equipment, applicability to standalone software must be confirmed | `med.alert` (technical alerts, v1): latching until acknowledged, escalation, notification-path heartbeat. Clinical alarms are on the long-term roadmap alongside Class C |
| FDA Human Factors (HF) Final Guidance (initial 2016-02-03, revised 2026-08-03) and CDRH Submission Content Guidance (2026-05-29) | Non-binding recommendations. The development guidance covers use-related risk analysis, identification of critical tasks whose incorrect performance or omission could cause serious harm, formative evaluation, and final HF validation and documentation (§§6–9). The submission guidance determines product-specific submission categories based on use-related risk analysis, critical tasks, and device modifications: Category 1 submits evaluation conclusions and overview; Category 2 submits rationale that a new device has no critical tasks, that a modified device introduces no new critical tasks and does not affect existing ones, or that validation test data submission is unnecessary based on risk analysis and supporting materials; Category 3 submits a report including validation testing (§§IV–V). [HF Development Guidance](https://www.fda.gov/media/80481/download) · [HF Submission Guidance](https://www.fda.gov/media/163694/download) | Salus hands off the reconciliation CLI's use specification, use-related hazards, and task walkthrough results to the product via the safety manual and `usability/` (8.14). If formative evaluation with representative users was conducted, its results are included; if not, that fact is explicitly stated. The product organization evaluates critical tasks and residual risk across the full workflow, conducts HF validation matched to final product risk, and submits rationale or validation data per the applicable category. |

**Domestic SBOM and Security Review Materials (verified 2026-11-24)**

- Article 16(1)–(2) of the Security Guidelines (MFDS Notice No. 2025-30, effective 2025-04-29) enables manufacturers and others to use SBOMs for vulnerability discovery and response, and allows healthcare providers to consider reviewing them before purchase or installation. Article 16(3) requires protecting SBOM information and considering data security during generation, storage, and transmission. The Security Guidelines Civil Affairs Guide (Guide-1458-01, registered 2025-11-13) explains standard formats (SPDX, CycloneDX, etc.), keeping SBOMs current, providing them upon healthcare provider request, and example management procedures when maintaining an SBOM (pp. 158–161, 191). [Security Guidelines text](https://www.law.go.kr/LSW/admRulLsInfoR.do?admRulSeq=2100000258410#J16-0:0) · [MFDS Security Guidelines Guide](https://www.mfds.go.kr/brd/m_1060/view.do?seq=15757)
- Enforcement Rules (Prime Ministerial Decree No. 2088, effective 2026-01-24) Article 7(1)(3), Annex 2 Item 1(e) and Item 2, and the Approval and Review Notice (No. 2026-54, effective 2026-07-27) Article 24(1)(5), Article 24(2)(1)(e), Article 26(1)(5), and Article 26(2)(2) govern electronic intrusion protection materials, requiring submission of communication functions and environments under review, protective measures, and test results. For products with communication paths, the Cybersecurity Civil Affairs Guide (Guide-0995-06, revised 2026-10-30) I.2 and IV.1–3 describe checklists, verification data, non-applicability rationale, and documentation requirements upon modification. [Enforcement Rules Annex 2](https://www.law.go.kr/LSW/flDownload.do?flSeq=161140373) · [Approval and Review Notice text](https://www.law.go.kr/LSW/admRulInfoR.do?admRulSeq=2100000283212) · [MFDS Cybersecurity Approval/Review Guide](https://www.mfds.go.kr/brd/m_1060/view.do?seq=15987)
- In the verified approval/review texts, an SBOM is not included among the general mandatory submission materials for domestic digital medical device cybersecurity review. MFDS also stated at its 2026-10-28 briefing (posted 2026-11-04) that SBOM submission does not apply to that review and the timing of regulatory introduction is undecided (p. 18). Exemptions from protection-measure materials are separate: examples under Article 25(1)(1)–(2) of the Notice include an applicant certified for an Excellent Management System applying for approval/certification of an unclassified or Class 2 standalone digital medical device software with that certificate, or omitting previously reviewed materials by submitting a prior-review result notice. Product-specific supplemental requests under Article 37(2) of the Notice are confirmed per application. [MFDS briefing slides](https://www.mfds.go.kr/brd/m_220/down.do?brd_id=data0014&data_tp=A&file_seq=4&seq=32931) · [Approval and Review Notice text](https://www.law.go.kr/LSW/admRulInfoR.do?admRulSeq=2100000283212)

- Device qualification is determined per product based on intended use and functionality: digital medical device status domestically, and device / cyber device status under FDA. FD&C Act §520(o)(1)(D) addresses software functions for transferring, storing, converting formats, or displaying device data; functions intended to interpret or analyze such data fall outside this exclusion. Qualification determinations for gateways and viewers are recorded per product. [21 U.S.C. §360j(o)](https://uscode.house.gov/us/usc/119-124/t21/s360j/)
- FDA's software submission guidance (2023) classifies by Documentation Level (Basic/Enhanced) rather than IEC 62304 safety class. This criterion is therefore included alongside the mapping table in 7.2.

## 7.2 Safety Class Profiles

```salus
// doc: roadmap(Class C 제품 적용, "Declares Class C safety class", Codex)
#![safety_class(C)]
module pump.control; // The class above is a design declaration applied to this module's public boundary and check rules.
```

The table below defines **Salus's target v1 default profiles**. These are not items mandated by the standard itself, but a coding standard established by Salus to support IEC 62304 class-specific activities. Code violating compiler-checked profile rules does not compile [CL-13]. Procedural rules such as dual review or coverage thresholds are verified through reviews and the evidence package rather than the compiler. v1 covers up to Class A/B profiles; Class C profile checks are on the long-term roadmap alongside Class C product adoption ([08](08-roadmap.md) 8.13) [CL-18]. In the current prototype compiler (`engine.cpp`), Class A/B/C static profile enforcement, downward import blocking, mixed-class lint warnings, and plaintext/mTLS network policy checks (`CL-13`, `CL-49`) are `Tested` (scope stated; procedural reviews and SMT proofs remain out of scope).

| Rule | A | B | C |
|---|---|---|---|
| Base language safety rules (ownership, checks, contracts) | ● | ● | ● |
| `unsafe` / FFI | Rationale required | Approved wrapper modules only | Approved HAL (hardware abstraction) modules only; rationale, dual review, and dedicated verification tests required |
| `unwrap`, `expect`, explicit `panic` | Allowed | Forbidden | Forbidden |
| Permitted panic sources | Unrestricted | Sources other than explicit panic | Contract violations and arithmetic/bounds check failures only; all must lead to a safe-state transition. Runtime-panicking types like `RefCell` are forbidden |
| Validation of external input | Unrestricted | Range types recommended | Validated via range types or `Result`. Contracts (`pre`) are used only for internal invariants |
| Potentially panicking indexing `a[i]` | Allowed | Allowed | Proven index types (`Index<N>`) only |
| Plaintext networking (security rule, see below) | Risk control ID required | Risk control ID required | Forbidden |
| Automatic unit-scale conversion | Allowed | Allowed | Explicit `as` only |
| Dynamic allocation after initialization | Allowed | Allowed | Forbidden (allocation only inside `#[init]`; enforced in prototype typeck and LLVM codegen) |
| `async`, `dyn`, function pointers | Allowed | Allowed | Forbidden (to preserve no-allocation and static stack-bound analysis; prototype emits LLVM `"warn-stack-size"="8192"` on non-`#[init]` Class C functions and `@llvm.assume` hints on integer `RangeValue` parameters) |
| Recursion | Allowed | Allowed | Forbidden (static stack-bound analysis) |
| Unbounded loops | Allowed | Allowed | Supervisor loops or `#[bounded(N)]` only (prototype allows fixed-array/constant-range `for` and enforces `#[bounded(N)]` runtime panic limits on `for`/`while`/`loop`, not SMT static termination proofs) |
| Error types | Default `Error` allowed | Default `Error` allowed | Explicit error types only (`#[test]` functions are exempt as non-product code) |
| Per-function traceability (`#[req]`) | Recommended | Required | Required |
| Recommended coverage criterion (adjustable by organizational policy) | Statement | Branch | MC/DC |
| Floating-point values crossing public boundaries (return values, outputs, actuator commands) | Unrestricted | Unrestricted | `Finite` or range types only |

- IEC 62304 does not mandate specific coverage criteria (such as MC/DC) or coding rules. MC/DC is the aviation DO-178C Level A criterion. The table above is Salus's default profile, which organizations tailor to their own standards.
- Traceability among requirements, tests, and risk controls is required for **all classes** (IEC 62304 5.1.1). Per-function `#[req]` in the table is a finer-grained Salus policy.
- The plaintext networking rule is a target v1 security rule independent of safety class, requiring a risk control ID even in Class A once full `std.net` profile enforcement (`CL-49`) is active (in the prototype, `CL-13` and `CL-49` are `Tested` with scope stated for Class B/C plaintext blocking, TLS 1.2+ certificate verification, and PACS mTLS AE binding, while Class A raw-TCP prototyping remains explicitly opt-in). If PHI flows over a plaintext channel, a PHI policy must also be declared separately ([05](05-network-hl7.md) 5.1). [CL-49]
- Banning `unsafe` outright in Class C would prevent accessing motors or sensors; therefore, `unsafe` is permitted only in approved HAL modules.
- **Trusted base and standard library classes**
  - Compiler-intrinsic `core` (allocator, runtime, atomics, math functions) cannot be implemented without `unsafe`. `core` is therefore placed as a trusted base outside the class hierarchy, with its rationale provided in the safety manual.
  - `std` and `med` packages above `core` declare their class per package (e.g., `med.units` in v1 is Class B; using it in Class C requires Class C qualification, which is on the long-term roadmap).
  - Packages using `unsafe` are classified as "certified `unsafe` wrappers." Higher-class modules may import them only when rationale, review, and verification evidence are present. HAL modules fall into this category.
- **Classes are assigned per module.** Dependency direction is also constrained:
  - A higher-class module may import only modules of equal or higher class. For example, a Class C module depending on a Class A module is a compile error. [CL-13]
  - Lower-class modules may freely use higher-class modules.
  - This rule enforces only **the direction of code reuse**. It does not guarantee the inter-item segregation that IEC 62304 5.3.5 requires in Class C when needed for risk control. Lower-class code in the same process can still affect higher-class code through resource exhaustion, deadlock, or `unsafe`/FFI.
  - Therefore, a single process is treated by default as having the highest class of any module inside it. Segregating items of different classes requires process- or hardware-level architecture and rationale, with verified segregation effectiveness. This is Salus's policy for segregation rationale across classes, separate from IEC 62304 5.3.5's Class C requirement.
  - Linking modules of different classes into a single binary triggers a lint warning. [CL-13]
- **Preparing for standard revisions**
  - As of November 2026, IEC 62304 Edition 2 has not been published; publication estimates vary across sources.
  - Edition 2 is expected to replace classes A/B/C with two rigour levels.
  - Accordingly, Salus uses `safety_class(A|B|C)` for now, while defining each profile's rule set separately from the standard's class names and connecting them via a mapping table. When Edition 2 arrives, only the mapping needs to change. The current baseline is IEC 62304:2006+A1:2015.
- **Long-term goal**: Attach SMT-based static proof to a Class C subset to demonstrate absence of runtime errors, following the Ada/SPARK approach.

The five functions below from the infusion-rate example must each be rejected on the marked line. The first two validate quantity and type rules, and the last three serve as inputs to verify the Class C profile. [Valid example](../examples/infusion_rate.sal) · [Diagnostic IDs](../spec/diagnostics.md)

```salus
// doc: roadmap(Class C 제품 적용, "Records expected diagnostics for Class C profile", Codex)
#![safety_class(C)]
module pump.invalid_examples;
import pump.dosing.{Dose, Weight, Concentration, PumpRate, infusion_rate};

fn unchecked_dose(dose_ug: f64[ug/kg/min], w: Weight, c: Concentration) {
    let _ = infusion_rate(dose_ug, w, c);  // Needs Dose type // expect-error: E_TYPE
}
fn dose_with_wrong_unit() {
    let _ = Dose::new(5.0[mg/h]);          // Missing body-weight dimension // expect-error: E_UNIT
}
fn unchecked_weight(raw: f64[kg]) {
    let _ = Weight::new(raw).unwrap();     // Failure must be handled explicitly // expect-error: E_PROFILE
}
fn extend_history(history: &mut Vec<PumpRate>, rate: PumpRate) {
    history.push(rate);                   // Dynamic growth after initialization // expect-error: E_PROFILE
}
export fn raw_rate(rate: PumpRate) -> f64[mL/h] { rate.get() } // Public float return lacks range guarantee // expect-error: E_PROFILE
```

## 7.3 Traceability

In the executable example, `REQ-BATCH-SIZE` links to the implementation function and boundary tests, while risk control `RC-CAPACITY` links to a hazard and two tests. The project's `requirements` entry points to an external requirements list. `salus trace --json` outputs locations and gaps, and `salus verify` checks links and then runs the actual tests. The evidence produced by this output pertains to the selected sources, tests, and that specific run. [Project example](../examples/traceability.salproj) · [Reading the output](usage.md#checking-requirements-and-test-traceability)

In the prototype, functions can be annotated with requirement, risk-control, and verification IDs, and `salus trace` checks cross-file links and omissions. `salus test --verifies ID --engines=both` runs tests for the selected ID across all three execution engines, and `salus trace --impact BASE..TIP` identifies impacted IDs and the target commit's re-run list from changed functions and call graphs. The adequacy of boundary and abnormal-value choices is judged by reviewing test assertions; prototype `salus trace` outputs IDs, locations, PASS/FAIL statuses, and gaps without coverage percentages, so the `MC/DC 100%` column in the illustrative report below represents planned product-level coverage integration rather than current tool output. [Traceability check](usage.md#checking-requirements-and-test-traceability) · [Change impact analysis](usage.md#analyzing-change-impact-between-commits)

```salus
#[req("SRS-PUMP-012")]
#[risk_control("RC-031", hazard = "HAZ-007")]        // Partial over-infusion control: pump mechanical limit
export fn check_rate(r: f64[mL/h]) -> Result<f64[mL/h], RateError>
    post(out: out.map_or(true, |v| v >= 0.0[mL/h] && v <= MAX_RATE))
{
    // Reject instead of clamping. Clamping to the limit hides input errors and infuses at a rate different from the prescription
    if !r.is_finite() || r < 0.0[mL/h] {
        return Err(RateError::Invalid);              // NaN, Inf, or negative
    }
    if r > MAX_RATE {
        return Err(RateError::AboveLimit);           // Caller raises alarm and prompts user confirmation
    }
    Ok(r)
}

#[test]
#[verifies("SRS-PUMP-012", "RC-031")]
fn check_rate_rejects_above_max() {
    assert(check_rate(9999.0[mL/h]) == Err(RateError::AboveLimit));
    assert(check_rate(MAX_RATE) == Ok(MAX_RATE));     // Boundary value passes
}

#[test]
#[verifies("RC-031")]
fn check_rate_rejects_invalid_input() {
    assert(check_rate(f64::NAN as f64[mL/h]).is_err());        // Risk controls are verified with abnormal values too
    assert(check_rate(f64::INFINITY as f64[mL/h]).is_err());
    assert(check_rate(-1.0[mL/h]).is_err());
}
```

Illustrative integrated target output (prototype `salus trace` outputs IDs, locations, tests, and PASS/FAIL gaps without MC/DC percentages):

```text
ID             Implementation                    Verification Tests                  Result (Interp/Native)     Target Coverage
SRS-PUMP-012   pump/control.sal:41 check_rate    check_rate_rejects_above_max        PASS / PASS                MC/DC 100% (planned)
RC-031         "                                 check_rate_rejects_above_max,       PASS / PASS
                                                 check_rate_rejects_invalid_input
SRS-PUMP-013   (no implementation)               -                                   -                          ! MISSING
```

![IEC 62304 Traceability & Release Evidence Pipeline](images/diagrams/regulatory-traceability.svg)

| Artifact Stage | Source / Command | Verified Property |
|---|---|---|
| Requirements & Hazard Tagging | `#[req("...")]`, `#[risk_control("...", hazard = "...")]` | Connects implementation functions and boundary tests directly in source |
| Bidirectional Trace & Impact | `salus trace`, `salus trace --impact <rev>` | Detects unimplemented IDs, untested controls, and re-run targets per commit [CL-60] |
| Evidence & Provenance Archive | `salus evidence`, `salus provenance`, `salus sbom`, `salus audit` | Bundles deterministic hashes, `salus.provenance.v1` JSON metadata, CycloneDX/SPDX SBOM/SOUP metadata, and MIR identity checks [CL-59][CL-64] (CI OIDC attestations run in release workflows) |

- **Verification of risk controls**: Functions annotated with `#[risk_control]` are linked to tests verifying boundary and abnormal values appropriate to the hazard. `salus trace` reports an omission if no verification test is linked [CL-60]. Reviewers inspect the value selection and assertions of the linked tests.
- **Defects in the initial version**: The first version of this example was a one-liner named `clamp_rate` computing `r.min(MAX_RATE)`. It had two defects:
  - Passing `NaN` commanded the maximum rate. Because only normal-value tests existed, it passed both the postcondition and all tests ([09](09-conservative-review.md) D1).
  - Requests above the upper limit were clamped to the limit, hiding input errors and infusing at a rate different from the prescription.
- **Scope of this control**: Mechanical limit checking is only part of over-infusion control. Errors such as a 10x dosing mistake still fall within mechanical limits (`0.1 -> 1.0 mg/kg/h` yields `7 -> 70 mL/h`). Such errors are controlled separately through drug- and care-area-specific soft/hard limits (drug library, DERS) and confirmation procedures.

- **Export (Planned / Roadmap)**: Target export formats are CSV, HTML, and ReqIF for integration with external requirements management tools (prototype `salus trace` currently outputs human-readable text and `--json`).
- **Bidirectional gap analysis**: Imports a list of requirement IDs from an external tool and detects gaps in both directions [CL-60]:
  - Requirements with no implementation
  - Public functions not linked to any requirement
- **Change impact analysis**: `salus trace --impact <rev-range>` extracts requirements, risk controls, and tests to re-run linked to changed functions, serving as input to change-request analysis (IEC 62304 6.2.3), software change risk management (7.4), and configuration management (Clause 8).

## 7.4 SOUP and SBOM

Below is an example of SOUP metadata to be collected in the release package design. Directives currently read by prototype projects are documented in [Project usage](usage.md#sharing-programs-and-verification-materials-with-salproj).

| Item | Example |
|---|---|
| Component · Manufacturer · Unique Version (8.1.2) | `med-codec-j2k` · Example Codec Ltd. · 2.3.1 |
| Intended use | JPEG 2000 decoding |
| Functional & performance requirements (5.3.3) | `docs/soup/j2k-requirements.md` |
| Required system (5.3.4) | x86-64/AArch64, separate-process sandbox |
| Known anomaly list (7.1.3) | `https://example.org/med-codec-j2k/anomalies` |
| Support status & end-of-support date (FDA-recommended submission info) | maintained · 2029-12-31 |
| Verification method | Fuzzing and conformance testing |

The safety class is determined from the dependency graph by checking the class of items that use the SOUP.

- `salus sbom --format cyclonedx|spdx`
  - Emits CycloneDX 1.5 (default) or SPDX 2.3 JSON covering linked Salus packages, compiler binary (`salus`), runtime (`libsalus_rt`), active C99 shims (`stdlib/salus/*_shim.c`), bundled C/C++ SOUP, and pinned `kcenon.lock.json` entries (including transitive `simdutf`). [CL-64]
  - Salus SBOMs embed each component's support level and end-of-support date (`salus:support_status`, `salus:eol_date`). FDA guidance notes this information may be submitted either in the SBOM or as separate documentation such as an appendix (7.1). [CL-64]
  - Domestic product organizations can use the SBOM for supply-chain checks and security evidence. When retaining or sharing an SBOM, protect its contents (7.1). Product-specific security measures and verification materials are authored by the product organization.
- `salus audit`
  - Prototype implementation (`compiler/prototype/cli/main.cpp`) inventories `#[allow(plaintext, ...)]` exceptions, `unsafe` blocks, `extern` functions, non-`unsafe` `LiveIo` capability calls (`network`, `filesystem`, `env`, `terminal`, `json`, `map`, `bytes`, `time`, `io`), and active `runtime_backend` (`standalone` vs `kcenon`).
  - Planned v1 / CI release pipeline scope: cross-checking SBOM components against vulnerability databases (OSV, etc.) and auditing external clinical terminology licenses and editions (SNOMED CT, etc.).
- **The SOUP list document** is generated from this metadata, including anomaly list URLs and verification methods.

## 7.5 Reproducible Builds, Signing, and Provenance

- **Reproducible builds**: The goal is **bit-for-bit identical binaries** from identical sources and hash-pinned compiler, linker, and runtime.
  - Timestamps, build paths, and random seeds are excluded from outputs.
  - Signatures are detached from the binary so they do not break reproducibility.
  - In CI, `.github/workflows/reproducible-build.yml` currently verifies byte-identical compiler/runtime/sample rebuilds across two independent builds on the **same** runner architecture (`ubuntu-24.04` `x86_64`), and `salus provenance` emits `host_release_comparison`; cross-host reproducibility across distinct OS/architecture environments remains future work.
- **Signing and provenance**: Release workflows publish `SHA256SUMS` alongside GitHub OIDC/Sigstore build provenance and SBOM attestations (`actions/attest-build-provenance`, `actions/attest-sbom`, schema `salus.toolchain_release_provenance.v1`; standalone key-file signing was retired in `#530`), while native `salus provenance` emits compiled program JSON provenance (`salus.provenance.v1`, validated fail-closed by `salus verify-binary`).
- **Identity proof**: Proves via hash that "the verified binary and the deployed binary are identical." [CL-59]

## 7.6 Evidence Package

`salus evidence --release v1.4.0` illustrates the **target v1** signed evidence archive layout (the prototype implements `salus evidence --usability-handoff <file> --binary <path>` emitting `evidence/manifest.json` (`salus.evidence.v1`) and `evidence/usability/handoff.json`, alongside sibling `salus` JSON outputs via `tools/qualification_kit.py`):

```text
evidence-v1.4.0/
├── build/      Binary hashes, toolchain version, provenance metadata
├── tests/      Unit & integration test results (interpreter/native), differential test reports
├── coverage/   Class-specific coverage results (statement/branch/MC/DC, instrumented builds — planned)
├── trace/      Traceability matrix, gap reports, change-impact analysis
├── risk/       Implemented/verified risk controls, unsafe rationale report, plaintext channel list
├── soup/       SBOM (CycloneDX/SPDX), SOUP inventory, vulnerability screening results
├── security/   Security event categories, SIEM export settings, log retention policy
├── analysis/   Safety-class profile checks, fuzzing history
└── usability/  Usability engineering file (not auto-generated; product fills product UI, Salus hands off reconciliation CLI and records "not measured" if formative evaluation was omitted)
```

The relationship between coverage measurement and release builds is structured as follows:

- Coverage is measured on instrumented builds and in the interpreter, at the granularity of MIR-level decisions and conditions.
- A hash verifies that the instrumented build and the release build started from the exact same MIR; hence, the measured decision list matches the source-level decisions of the release. [CL-59]
- Machine-code-level branches introduced or altered by optimization are not measured. If object code coverage is required, it must be measured separately.
- Differential testing shows that the uninstrumented release binary passes the same tests and produces identical results as the instrumented build. However, identical results alone do not prove identical coverage, which is why the MIR hash check above is necessary.

## 7.7 Trust in the Compiler Itself

Toolchain components have different regulatory statuses depending on whether they ship inside the product:

- **The compiler and interpreter** are **development tools** that do not ship in the product.
  - IEC 62304 requires identifying development tools in the development plan for Class C (5.1.4).
  - There is no separate tool qualification procedure like DO-330, yet organizations must still document the basis for trusting the tool.
  - Justification for software used in production or the quality management system is evaluated per actual use case against ISO 13485:2016 4.1.6 and the scope of [FDA CSA Guidance](https://www.fda.gov/media/188844/download). Compiler/interpreter versions, usage conditions, and test evidence are recorded as described below.
- **The runtime, standard library, and `med.*` libraries** ship inside the product.
  - They must therefore be treated as SOUP or as software items developed under an IEC 62304 process.
  - Every product built with Salus must evaluate them. Consequently, the Salus project must provide a safety manual containing requirements, anomaly lists, and verification evidence.
  - As a reference precedent, Ferrocene provides a qualification kit for the Rust toolchain.

To support this, Salus maintains:

- **Specification and conformance tests**: Version-pinned language specification (`spec/`) with conformance tests for each clause.
- **Compiler bug detection**:
  - Differential testing comparing interpreter and native execution results.
  - Random-program fuzzing (Csmith-style) alongside differential testing.
- **Public anomaly list**: Publishing a known anomaly list with every toolchain release so adopting organizations can use it directly in SOUP evaluations.
- **Development records from the start**: Specification clause IDs, design decision records, anomaly lists, and review logs are maintained from P0 ([08](08-roadmap.md) 8.11). Retroactively reconstructing tool-trust evidence later is far more costly.
- **A backend with long operational history**: Rather than implementing code generation from scratch, Salus uses LLVM. However, operational history alone does not constitute qualification, and miscompilation bugs continue to be reported in LLVM. Therefore, LLVM versions are pinned, known defects are tracked, and differential testing and fuzzing run continuously.

## 7.8 Security Threats and Language Features

| Threat | Language / Toolchain Countermeasure |
|---|---|
| Remote code execution via memory corruption | Ownership and borrowing, bounds checking, `unsafe` isolation |
| PHI leakage (logs, dumps, plaintext) | `Phi<T>`, core dumps disabled, TLS by default |
| Binary analysis / tampering | Default: symbol stripping, exploit mitigations, mandatory OS code signing. Optional: anti-attach, self-integrity check. Analysis itself cannot be completely prevented |
| Supply chain (malicious packages) | Package signing, lockfile hashes, SBOM, compile-time macro sandbox. Package permission declarations are audit metadata, not a security boundary |
| Denial of service | Mandatory timeouts, size limits, bounded queues |
| Authentication bypass | Built-in mTLS and SMART on FHIR. An AE allowlist is not authentication (AE Titles can be spoofed) and is therefore paired with mTLS |
| Detection failure | Security event channel and diagnostic metrics ([04](04-dual-execution.md) 4.5.3), postmarket vulnerability monitoring (`salus audit`) |
| Patching delay | Signed update packages, rollback protection, SBOM-based impact analysis |
| PHI exposure via screen | v1: PHI display policy in the operator boundary API, auto-lock, access auditing. Unblockable channels such as screen capture, accessibility APIs, and clipboard are documented as residual risk ([08](08-roadmap.md) 8.14) |

---
> **Language**: **English** | [한국어](07-regulatory.ko.md)
