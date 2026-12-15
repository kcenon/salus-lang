# G1 Gate Investment, Process, and Handoff Decision Package (Issues #17, #36, #101)

> **Language**: **English** | [한국어](g1-decision-package.ko.md)

As of 2026-12-07 at commit `75098fd` (macOS arm64), this document consolidates the three areas required for the G1 gate pass determination: ① remaining schedule estimate and draft alternative comparison (`#17`), ② IEC 62304 development, verification, configuration management, and defect closure procedures for product components (`#36`), and ③ independent reuse verification of Track M assets and the handoff checklist if Track L is halted (`#101`). The final continue/defer/halt determination is made by project owner `kcenon` after fixing the initial data cutoff timestamp (UTC). [Investment Rules](g1-investment.md) · [Comparison Suites](g1-comparison.md) · [Hypothesis A](g1-hypothesis-a.md) · [M1 Readiness](m1-readiness.md) · [Roadmap §8.3.3](../08-roadmap.md#833-gates)

---

## 1. Investment Decision Materials: Schedule Estimate, Alternative Comparison, and Data Cutoff Procedure (`#17`)

### 1.1 Cross-Check Against the 2026-12-06 Decision (§8.15 #19)

| Preregistration Document | Prior Rule | 2026-12-06 Revision Status | Impact on G1 Determination |
|---|---|---|---|
| `docs/prereg/g1-investment.md` | Defer/halt if Hypothesis A participant observations fall short | Revision applied: no observations ("not measured") and recruitment shortfall ("inconclusive") excluded from halt grounds | G1 is determined by **schedule estimate (12-month ceiling)**, **alternative comparison if ceiling exceeded**, and **IEC 62304 development procedure (`#36`)** |
| `docs/prereg/g1-comparison.md` | Freeze Rust comparison build and 4-category defect suites | Technical rehearsal complete (`g1-comparison` 4/4 passed, 0 actual participants) | Technical rehearsal does not count as participant observation; Hypothesis A recorded as **"not measured"** |
| `docs/prereg/g1-hypothesis-a.md` | 8-participant pilot and main study (72-participant floor) CI determination | Revision applied: applies only if the participant study is conducted | If the study is not conducted, the 90-day preparation grace period is not triggered |

- Boundary check re-verified (`75098fd`): `python3 -IB review/g1-hypothesis-a/investment_boundaries.py` → passed `G1/G3 investment proposal boundaries matched`.

### 1.2 Draft Remaining Schedule Estimate for P1b–P3 (vs. 12-Month Acceptance Ceiling)

Actuals baseline: Between 2026-11-18 and 2026-12-07 (~3 weeks), P0 and P1a core implementation (`compiler/prototype/` ~39k LOC C++20, PRs #1–#124, 55 verification cases, `doccheck` 157/157 syntax passes) and all 5 M1 deliverable types were completed. However, because P1b–P3 involve external protocols (TLS/HL7/FHIR), formal Linux x86-64 target verification, regulatory/security reviews, and external wait times, a 1.8–2.2x rework and wait factor is applied to the conservative scenario.

| Phase | Remaining Open Issues | Primary Scope | Baseline Scenario (weeks) | Conservative Scenario (weeks) | Prerequisite / External Wait Factors |
|---|---:|---|---:|---:|---|
| P1b (Debugger & deterministic concurrency) | 5 (`#18`, `#37`, `#38`, `#39`, `#103`) | Supervisor, dev boundary, debugger/replay acceptance suite, LSP/fmt, same-dimension quantity types | 4 wks | 7 wks | Apply G1 development procedure (`#36`) |
| P2·G2 (Native & semantic equivalence) | 6 (`#13`, `#19`, `#40`–`#43`) | LLVM/runtime verification, Linux x86-64 freeze & 16 ASan cases, release hardening & signing | 5 wks | 10 wks | Linux x86-64 runner/CI verification, G2 398-case oracle comparison |
| P3·G3 (Stdlib, medical & MVP) | 21 (`#12`, `#20`, `#21`, `#23`, `#30`, `#44`–`#57`, `#104`, `#105`) | `std.net`/TLS, `med.units`/`phi`/`coding`/`audit`/`alert`/`hl7`/`fhir`/`ops`, M2/M3 comparison, lint & Phase-2 borrow | 14 wks | 26 wks | External usability review (G3 ④), M2 Rust comparison, fuzzing CPU budget |
| **P1b–P3 Total** | **32 issues** | From G1 pass to securing P3 completion evidence | **23 wks (~5.3 mos)** | **43 wks (~9.9 mos)** | **Within 12-month ceiling (52 wks) (~9 wks margin)** |

- **Note**: The figures above are a **draft** assuming a solo developer's (`kcenon`) weekly available hours (e.g., 20–30 hours/week) and AI-assisted implementation pace. `kcenon` must fill in verified weekly available hours and measured P0/P1a person-hours to finalize.
- If the conservative scenario (9.9 months) stays within the 12-month ceiling, continuing Track L is eligible under `g1-investment.md`. If reduced actual available hours push the conservative scenario past 12 months, the alternative comparison table below must be formally completed.

#### Issue status on 2026-12-15

The **43 weeks** above describe the December 7 draft. The [issue and PR snapshot](../../review/quality/g1-issues-2026-12-15.json) shows that 31 of those 32 issues had closed by December 10. Of those listed, only [#105](https://github.com/kcenon/salus-lang/issues/105) remained open. Its comparison baselines and authoring-cost rules need evidence that they were fixed before the work. A later rehearsal cannot supply that history.

The repository had 71 open issues. For 45 of them, a PR merged into `develop` before this review explicitly named the issue for closure. Check the acceptance evidence before assigning time to an open item or treating a closed one as complete. Account for remaining implementation, independent checks, corrections, external review and waiting time by phase. Apply the existing 12-month rule to the updated estimate. The observation date leaves the owner's cutoff and decision below unset.

### 1.3 Draft Alternative Comparison Table if Ceiling Exceeded (Continue Track L vs. Migrate Diagnostics to Rust)

Pre-filled draft for applying the `g1-investment.md` weights (Cost 25 · Risk 35 · Schedule 25 · Effort 15) and conversion formula `weight × (L − Rust) / max(L, Rust)`. Actual cash outlay (KRW) and confirmed 12-month available person-hours must be finalized by `kcenon` before the initial data cutoff.

| Factor | Weight | Continue Track L `[low, high]` (draft) | Migrate Diagnostics to Rust `[low, high]` (draft) | Rationale & Items Requiring Confirmation |
|---|---:|---|---|---|
| Remaining Cost (KRW) | 25 | `[TBD, TBD]` (API, CI, review costs) | `[TBD, TBD]` (crates, lints, review costs) | `kcenon` must enter actuals in KRW on the same pricing date (excluding monetization of own time) |
| Remaining Risk (High×3 + Medium) | 35 | `[9, 18]` (in-house compiler/LLVM runtime, SOUP, stdlib defect risks) | `[6, 12]` (rustc maturity advantage vs. domain-specific unit/PHI/coordinate lint bypass risk) | Apply the same classification rubric across 23 P0 hazards + 6 M3 MVP hazards |
| Remaining Schedule (calendar days) | 25 | `[161, 301]` (23–43 wks) | `[140, 245]` (20–35 wks: leverage existing Rust ecosystem + build custom lints/macros) | Based on common A01 acceptance + M3 control satisfaction |
| Effort Load (remaining person-hours / 12-mo available person-hours) | 15 | `[TBD, TBD]` | `[TBD, TBD]` | Confirmed 12-month available person-hours (denominator) for `kcenon` required |

### 1.4 Initial Data Cutoff Timestamp (UTC) Recording Procedure

1. Before starting the G1 determination, `kcenon` records the **initial data cutoff timestamp (UTC)** in `YYYY-MM-DDTHH:MM:SSZ` format via a commit to this document (or `docs/08-roadmap.md` §8.15).
2. Before the cutoff, fill in weekly available hours in §1.2, any TBD cells in §1.3 (if the ceiling is exceeded), and approval of the development procedure in §2.
3. Because the participant study is not conducted, Hypothesis A is recorded as **"not measured"**, and the 90-day preparation grace period is not triggered.

---

## 2. IEC 62304 Development and Verification Procedure for Product Components (`#36`)

To satisfy G1 ② ("establish an IEC 62304 development procedure for components shipped in products and apply it starting in P1b"), lifecycle procedures for P1b–P5 product components are detailed below. [Regulatory Compliance](../07-regulatory.md) · [Component Allocation](../08-roadmap.md#834-component-allocation-table)

### 2.1 Per-Component IEC 62304 Activity Mapping (Class A/B v1 Baseline)

| Component (Phase) | Requirements Identification (5.2) | Architecture & Detailed Design (5.3·5.4) | Unit Implementation & Verification (5.5) | Integration & System Testing (5.6·5.7) | Configuration & Change Mgmt (Clause 8) | Problem Resolution (Clause 9) |
|---|---|---|---|---|---|---|
| Supervisor & deterministic scheduler (`P1b`) | `#[req("SRS-SUP-*")]`, `docs/03-safety.md` §3.5 | State transition & restart limit specs (`spec/`, ADR) | AST/MIR/native unit tests + virtual-clock replay tests | `verify.py` P1b acceptance suite (`#18`, `#37`) | Linked Git commits, PRs, and issue numbers | `docs/anomalies.md` log → repro → independent re-check → `kcenon` closure |
| Native runtime, allocator & unwind (`P2`) | `#[req("SRS-RT-*")]`, `docs/04-dual-execution.md` | Document LLVM IR codegen, drop order & cancellation contract (`#43`) | ASan/UBSan instrumented unit tests (`#13`, `#43`) | G2 semantic equivalence 398+ cases & Linux x86-64 CI (`#19`) | Commit hash + build flags & hardening record (`#40`) | `docs/anomalies.md` + `release-symbols` crash signatures (`#41`) |
| `std.net`, TLS (SOUP) & C ABI (`P3`) | `#[req("SRS-NET-*")]`, pinned SOUP inventory & versions | Threat model & plaintext blocking (`CL-49`) design | Unit tests + fuzzing seed regressions | MLLP/TLS integration tests + vulnerability audit (`salus audit`) | `salus.lock`, SBOM & SOUP history tracking | Security advisories & CVD procedure link (G4 ②) |
| `med.*` (`units`, `phi`, `coding`, `audit`, `alert`, `hl7`, `fhir`, `dicom`, `workflow`) (`P3`·`P3b`) | `#[req]` + `#[risk_control("RC-*", hazard="HAZ-*")]` | `spec/p0-hazards.md`, `spec/gateway-transitions.md` | Boundary & abnormal-value (`NaN`/`Inf`/out-of-range) `#[verifies]` | M1 oracles, M2/M4 reference comparisons & G3b fault injection | Requirements–code–test trace matrix (`salus trace`) | Change impact analysis (`salus trace --impact`) incl. hazard re-evaluation (ISO 14971) |
| `med.ops` operator boundary API & CLI (`P3`·`P3b`) | `#[req("SRS-OPS-*")]`, use specification (`usability/`) | Authorization, audit & break-glass threat model | Authorization denial & forged-request unit tests | `kcenon` task check (G3b ⑨) & external pentest (G4 ③) | Re-review use-related hazards upon change | Incorporate controls & update safety manual when use errors are observed |

### 2.2 Supplementary Checkpoints for Identified Gaps

Cross-checking existing `docs/07-regulatory.md` and `docs/08-roadmap.md` adds four checkpoints to freeze before P1b entry:
1. **SOUP inventory freeze point**: Before P3 entry, create `spec/soup-inventory.md` recording versions, licenses, and known anomalies (SOUP Annex) for external dependencies (LLVM runtime support libraries, TLS library, SQLite, etc.).
2. **Change approval and impact analysis gate**: Attach `salus trace --impact BASE..TIP` output and retest evidence for affected `#[req]`/`#[risk_control]` items to every product component PR.
3. **Mandatory 4-step defect closure**: Log in `docs/anomalies.md` → add regression test and fix commit → independent re-verification in a separate session → `kcenon` confirms severity and records `종결` (closed) (no ad-hoc closure).
4. **Separate tracking of unexecuted targets**: Linux x86-64 and Rust verifications that could not be executed locally (macOS arm64) must not be marked passed; keep them marked "unexecuted (pending)" until CI/Linux evidence links are attached.

### 2.3 End-to-End Traceability Demonstration for One Sample Change (Issue #36 Exit Criterion)

Example tracing an actually completed change — **Issue #10 (`CL-12` integer range type deserialization, PR #115, commit `c27fb41`)** — through the IEC 62304 procedure:

| IEC 62304 Step | Traceability Artifacts and Repository Locations |
|---|---|
| 1. Requirements & hazard identification | `spec/p0-hazards.md` (`HZ-P0-11` out-of-range value ingress), `spec/claims.md` (`CL-12`), `docs/03-safety.md` §3.6 |
| 2. Architecture & design decision | Enforce the same hard range check as `new`/`of` via `T::from_str(s: str) -> Result<T, ParseError>` |
| 3. Implementation & configuration mgmt | Branch `feat/issue-10-range-deserialize` → PR #115 → `develop` commit `c27fb41` |
| 4. Unit & boundary verification | 5 cases in `tests/claims/CL-12/` (boundary values, struct bypass rejection, constant out-of-bounds rejection, code-system mixing rejection) + `tests/claims/test_claims.py` passed |
| 5. Independent review & change approval | 2026-12-07 cross-review (`docs/prereg/p1a-exit-evidence.md` §4: recorded leading-zero acceptance and lack of float `from_str` support) → awaiting final `kcenon` approval |

- **P1b Adoption Proposal**: The 5-step procedure above can be applied immediately from P1b (`#18`, `#103`) within the current repository structure (`git` + `tests/` + `docs/anomalies.md` + `salus trace`) without additional infrastructure.

---

## 3. Track M Independent Reuse Verification and Track L Halt Handoff Checklist (`#101`)

### 3.1 Track M Asset Reproduction Verification at `75098fd` (macOS arm64)

The table preserves the historical results at `75098fd`. The dependency column reflects a separate check on 2026-12-15 with the compiler tree removed.

| Asset | Path | Command | Execution Result at `75098fd` (macOS arm64) | Salus Compiler Dependency | Scope |
|---|---|---|---|---|---|
| M1 fuzzing seed catalog & hashes | `review/m1-seeds.tsv`, `tests/m1/test_seed_catalog.py` | `python3 -IB -m unittest discover -s tests/m1 -p 'test_seed_catalog.py'` | Passed (17 file paths & SHA-256 matched) | **None** | Fully independent and reusable |
| M1 HL7/FHIR/DICOM/UCUM corpora and dictionaries | `review/m1-hl7/`, `review/m1-fhir/`, `review/m1-dicom/`, `review/m1-units/` | `python3 -IB -m unittest discover -s tests/m1 -p 'test_*.py'` | 60/65 passed in 54.0 s, five external input checks skipped | **Required for the full suite** | DICOM regeneration and engine comparisons need Salus. Reproduction against official sources also uses pinned inputs and third-party readers. |
| M1 independent CT HU oracle | `review/m1-hu/oracle.py`, `tests/m1/test_hu_oracle.py` | `python3 -IB review/m1-hu/oracle.py` | Passed (`42/42 matched: cell=10, affine=6, padding=3, invalid=17, outside-scope=6`) | **None** | Fully independent and reusable |
| M1 UCUM reference | `review/m1-units/oracle.py` | `python3 -IB review/m1-units/oracle.py 1 g mg` | The rational calculation is independent | **None** | `rehearse.py --engines ast` invokes Salus. See the corpus check below. |
| M2 A01 equivalence offline tests | `review/m2-equivalence/`, `tests/m2/test_equivalence.py` | `python3 -IB -m unittest discover -s tests/m2 -p 'test_equivalence.py'` | Passed (17/17, 2.58s) | **None** | Fully independent and reusable |
| M2 Rust reference | `review/m2-equivalence/processor.rs` | `python3 -IB review/m2-equivalence/rehearse.py --engine rust --case training-admission` | Not executed at that time because the Rust toolchain was unavailable | **None** for this command | Compiles the reference with `rustc`. The cross-engine network and restart suites also build Salus. |

**Isolation check on 2026-12-15.** Run `python3 -IB tests/m1/test_track_m_reproducibility.py -v` from the repository. The [test](../../tests/m1/test_track_m_reproducibility.py) copies its declared portable inputs into a temporary directory and clears tool search paths. It runs 40 M1 tests including all 17 seed hashes, 17 offline M2 tests, the 42-case HU oracle, and eight M4 gateway comparisons. The [UCUM check](m1-unit-oracle.md#execution-and-interpretation) validates 398 corpus cases and 39 supplemental pressure pairs independently of engine execution. These synthetic checks exclude optional official data and external protocol peers.

In a separate macOS arm64 tree without the Salus compiler, `rustc 1.100.1` passed 16 live reference tests. Both fixed cases produced `equivalent` with no differences. Reproduce from the repository root with the following commands.

```sh
python3 -IB tests/m2/test_rehearsal.py
python3 -IB review/m2-equivalence/rehearse.py --engine rust --case training-admission
python3 -IB review/m2-equivalence/rehearse.py --engine rust --case retry-and-rejection
```

The seed catalog SHA-256 was `cb134d21ad61a95c3621de331bba6bd23eea5909fd7ca0fb0d594d876e5291ff`. These observations leave the G1 decision and any transfer of ownership with the project owner.

### 3.2 Handoff Checklist for Alternative Path (Rust, etc.) if Track L Is Halted

If a decision is made to halt Track L at G1, complete the checklist below and close out Track M as a standalone medical verification asset repository (or branch).

- [ ] **Freeze inputs and seeds**: Verify intact preservation of `review/m1-seeds.tsv` (SHA-256 `cb134d21...`) and originals in `review/m1-hl7/`, `review/m1-fhir/`, `review/m1-dicom/`
- [ ] **Decouple oracle adapters**: Document standalone interfaces for expected outputs (JSON/CSV) of `review/m1-units/rehearse.py` and `review/m1-hu/oracle.py` callable without the Salus CLI
- [ ] Recheck the Rust reference with the commands in section 3.1 at handoff. Preserve separate cross-engine network and restart results from the last build with both toolchains.
- [ ] **Specify support scope and follow-up ownership**:
  - Retained scope: M1 conformance corpora, seeds, dictionary generators, independent oracles (UCUM/HU), M2 A01 Rust reference implementation, M3 hazard register (`docs/prereg/m3-mvp-hazards.md`), transition table (`spec/gateway-transitions.md`)
  - Halted/archived scope: `compiler/prototype/` prototype and Salus-specific `tests/claims/`, `editors/vscode/` preserved under an archive tag
  - Follow-up owner: `kcenon` (migration to alternative implementation repo or archival determination)

---

## 4. `kcenon` G1 Continue/Halt Final Determination Summary Report

| G1 Pass Criterion (§8.3.3) | Readiness Status (`75098fd`) | Remaining Owner Input / Determination |
|---|---|---|
| Prerequisite: P1a exit approval (`#16`, `#100`) | **Approved (`2026-12-15`, `develop` @ `fbf59ad`)** — technical evidence, 12/12 anomaly closures, 23 `Evidenced` claims, and Phase 1–3 pre-G1 verification (`PR #394`–`#396`) confirmed | Complete (`kcenon` P1a exit sign-off recorded; `#16` and `#100` closed) |
| G1 ① Investment, schedule & alternative comparison (`#17`) | The 9.9-month draft used the December 7 issue list. The boundary checks passed. Hypothesis A remains unmeasured. | `kcenon` records the initial cutoff (UTC), reconciles outstanding evidence against the current implementation and recalculates using actual effort and available hours. Complete the KRW and person-hour comparison if the estimate exceeds 12 months. |
| G1 ② IEC 62304 development procedure (`#36`) | Per-component P1b–P5 procedures, 4 gap checkpoints, sample trace (`#10`) complete | `kcenon` approves procedure and confirms P1b application |
| Track M independence and handoff readiness (`#101`) | Independent Python checks and both Rust cases reproduced on 2026-12-15. The handoff checklist is available. | Confirm the support scope and execute the checklist if halting. |

- **Recommended Determination**: P1a owner sign-off is complete (`2026-12-15`). Once `kcenon` records the initial data cutoff timestamp (UTC), confirms weekly available hours, and approves the `#36` IEC 62304 procedure, if the conservative schedule remains within the 12-month ceiling, **G1 Pass (Continue Track L, enter P1b)** is recommended. If the conservative schedule exceeds 12 months, fill in the TBD cells in §1.3 and re-evaluate under the `g1-investment.md` weighting rules.
- **Final Sign-Off (`kcenon`)**:
  - Initial Data Cutoff Timestamp (UTC): `____________________`
  - G1 Determination: `[ ] Continue (Enter P1b)` / `[ ] Defer` / `[ ] Halt (Handoff Track M)`
  - Determination Date & Notes: `____________________`
