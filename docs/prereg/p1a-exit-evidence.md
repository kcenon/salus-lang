# P1a Exit Judgment Evidence Package (Issue #16)

> **Language**: **English** | [한국어](p1a-exit-evidence.ko.md)

As of 2026-12-07 at commit `75098fd` (macOS arm64, updated from `143c62e`), this document compiles the frozen UI baseline results required for the P1a exit judgment, the mapping of blocked design-example sources, verification IDs and second-pass analysis updates for the 23 hazard controls, cross-review results for `CL-07` and `CL-12`, remaining unmet criteria, and `kcenon`'s final approval checklist. [P1a Entry Judgment](p1a-entry.md) · [22-Item Exhaustive Cross-Check Table](p1a-doc-typecheck.md#exhaustive-coordinate-phase-and-expected-error-audit-of-the-22-blocked-originals-from-baseline-eb01755-issue-35) · [P0 Hazard Analysis](../../spec/p0-hazards.md)

## 1. Frozen P1a UI Set Results

The four violation cases and four corrected examples for ownership, units, PHI, and coordinate spaces in `tests/ui/p1a-baseline.json`, frozen in `p1a-entry.md`, were re-verified on the current baseline (`75098fd`).

| Domain | Rejected Case | Corrected Example | Result (`75098fd`) |
|---|---|---|---|
| Ownership | Use after move (`E_MOVE`) | Ownership-preserving revision | Pass |
| Units | Dimension mismatch (`E_UNIT`) | Compatible-unit conversion revision | Pass |
| PHI | Interpolated output of protected value (`E_PHI`) | Pseudonymized/allowed output revision | Pass |
| Coordinate space | Mixed LPS/RAS distance (`E_SPACE`) | Explicit `Affine` transform revision | Pass |

Reproduction command: `python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus DiagnosticsCatalog.test_p1a_ui_baseline` (pass, 0.037 s).
Additional reproduction (`75098fd`): `python3 -IB tools/verify.py --fast` passed (all 28 fast steps passed, `55/55` verification cases passed, 95.7 s; 28 extended steps excluded by `--fast`), and `python3 -IB tests/claims/test_claims.py` passed (4/4, 12.7 s).

## 2. Completed P1a Issues and Document Source Mapping (`#8`~`#11`, `#29`, `#33`~`#35`, `#92`, `#100`)

| Issue | PR | Summary | Linked Evidence |
|---|---|---|---|
| `#8`·`#15` | PR #110 | Document context wiring for PACS `Scp.accept`·`Quarantine.put` and FHIR `v251::AdtA01` | README 65:19 `E_BORROW` matched; §6.2 90:10 · §5.2 167:42 advanced |
| `#14` | PR #109 | Reject overwriting unused `Result` or owned future held in `var` (`ANO-010`, `CL-08`) | Added 9 cases in `tests/claims/CL-08/` |
| `#93`·`#96`·`#98` | PR #111 | Input context wiring for §2.9·§2.10·§7.3 (`ANO-012` filed) | `docs/prereg/p1a-doc-typecheck.md` |
| `#92` | PR #112 | Dereference of borrowed scalar field in pattern guard (`*measured`) | §2.6 first diagnostic `185:48` → `192:39` |
| `ANO-011` | PR #113 | Report undeclared member access inside async closure as `E_NAME` | `test_diagnostics_catalog.py`, `test_compiler_examples.py` |
| `#9` | PR #114 | Capture and ownership checking for inline `move` closures passed as method arguments | §5.2 MLLP first diagnostic `136:21` → `144:21` |
| `#10` | PR #115 | External string deserialization for integer range types `T::from_str -> Result<T, ParseError>` | `tests/claims/CL-12/` (`OBSERVED`) |
| `#11` | PR #116 | Static `Send`/`Sync` checking at native worker (`spawn_parallel`) boundaries | `tests/claims/CL-07/` (`OBSERVED`) |
| `#33` | PR #117 | Unit-polymorphic free functions via `Quantity` concept and P1a fallback decision | `docs/08-roadmap.md` §8.10, `test_diagnostics_catalog.py` |
| `#34` | PR #118 | Wired `concept` declarations and `impl Concept for Type` generic constraint checks | §2.7 first diagnostic `201:1` → `209:33` |
| `#29` | PR #119 | Minimal `#[derive(Clone)]` expansion path, source-location error wiring, compile-time isolation | §6.1 first diagnostic `45:3` → `46:3`, `tests/unit/frontend.cpp` |
| `#100` | PR #120 | Closure-evidence cross-check table for 9 anomalies awaiting verification (`ANO-001`·`002`·`005`~`011`) | `docs/anomalies.md` (awaiting `kcenon` closure judgment) |
| `#35` | PR #121 | Exhaustive cross-check of current coordinates, owning phase, and expected errors for all 22 blocked baseline (`eb01755`) sources | `docs/prereg/p1a-doc-typecheck.md` |

Full document audit totals (`python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus`): `design syntax: 157/157 passed`, `accepted=114`, `expected-errors=15`, `blocked=20`, `diagnostic-mismatch=1`, `deferred=7`.

## 3. Verification IDs and Second-Pass Analysis Updates for the 23 Hazard Controls

| Category | Hazard IDs | Status | Verification ID / Evidence | Owning Phase |
|---|---|---|---|---|
| Executable verification passed (13) | `HZ-P0-01`~`HZ-P0-13` | Pass (`verify.py --fast` 55/55, 160 acceptance scenarios) | `CL-03`·`04`·`05`·`06`·`08`·`11`·`12`·`19`, `case:*`, `tests/run/p0-*`, `tests/ui/p0-*` (`tests/claims/CL-12/` deserialization boundary added to `HZ-P0-11`) | P1a (language & prototype controls complete) |
| Unit display & input (1) | `HZ-P0-14` | Design-linked (`design_only`) | `CL-23` (`med.units` display/input policy: reject trailing zeros, leading zeros, and unitless input) | P3 (`med.units`) · G3b usability |
| Audit, network, protocol & workflow (9) | `HZ-P0-15`~`HZ-P0-23` | Design-linked (`design_only`) | `CL-09`·`10`·`21`·`28`·`29`·`30`·`50`·`51`·`53`·`55`·`56`·`78`, `spec/gateway-transitions.md` | P3 (`std.net`, HL7, FHIR, audit) · P3b/G3b (DICOM, gateway) |

In addition, concurrency data-race control (`CL-07`) was linked in issue #11 via static `Send`/`Sync` checking at the `s.spawn_parallel` boundary and 6 tests in `tests/claims/CL-07/`, and range-type deserialization (`CL-12`) was linked in issue #10 via `T::from_str` and 5 tests in `tests/claims/CL-12/`.

## 4. `CL-07` · `CL-12` Cross-Review and `spec/claims.md` Promotion Recommendation (2026-12-07)

Counterexamples, boundary conditions, and mutation sensitivity were cross-reviewed on baseline `75098fd` for the two `OBSERVED` claims. Status updates in `spec/claims.md` will be applied after owner (`kcenon`) approval.

| Claim | Existing Tests (`tests/claims/`) | 2026-12-07 Cross-Review (Counterexamples, Boundaries, Mutation) | Promotion Recommendation and Scope/Limitation Wording |
|---|---|---|---|
| `CL-07` (Static `Send`/`Sync` checks) | `tests/claims/CL-07/` 6 cases (AST/MIR/native pass) | Confirmed rejection of shared borrow of nested struct `&Outer { i: Inner { c: Cell<i32> } }` (`E_TYPE`, non-`Sync`) and send of nested `Holder { a: Arc<Cell<i32>> }` (`E_TYPE`, non-`Send`). Disabling the check immediately fails all 5 `reject-*` cases, confirming mutation detection. | **Recommended for conditional promotion to "Tested (scoped)"**. Limitation wording: covers static `Send`/`Sync` checking at the `spawn_parallel` CPU worker boundary of `task::scope`; `TSan`-instrumented native execution (including Linux x86-64) has not been run, and this is not a soundness proof for `unsafe`, FFI, or the full multithreaded runtime. |
| `CL-12` (Range-type deserialization and code systems) | `tests/claims/CL-12/` 5 cases (AST/MIR/native pass) | Verified `Age = i32 in 0..=120` boundaries: accepts `"0"` and `"120"`, rejects `"121"`, `"-1"`, `""`, `" 10 "`, `"+10"`, `"999999999999999999999"` (overflow), and `"10a"`. **Observed limitations**: (1) leading zeros (`"010"`) are accepted as `10` (leading-zero rejection is in P3 `med.units` / `CL-23` scope), (2) `from_str` on floating-point range types (`f32 in 0..=100`) is unsupported (`E_TYPE: only supported for integer range types`). | **Recommended for conditional promotion to "Tested (scoped)"**. Limitation wording: covers `new`/`of`/`from_str` on integer range types and rejection of mixed nominal code systems; string deserialization of floating-point range types, general external-format (JSON/HL7/DICOM) deserialization, and leading-zero rejection are out of scope. |

## 5. P1a Exit Judgment Status, Unmet Criteria, and `kcenon` Final Approval Checklist

- **Decision Maker**: Project owner `kcenon` (Roadmap §8.3.3 · §8.11).
- **Current Judgment**: **Approved — P1a exit approved by project owner `kcenon` on 2026-12-15 (baseline `develop` @ `fbf59ad`); G1 gate judgment (`#17`, `#36`, `#101`) remains separate.**
- **P1a Exit Approval Record**: Approver `kcenon`, Date `2026-12-15`, Baseline `develop` @ `fbf59ad`, Scope `P1a exit complete; issues #16 and #100 closed; G1 gate adjudication (#17, #36, #101) and P1b entry remain separate.`
- **Status of Prerequisites (updated 2026-12-15)**:
  1. **Anomaly closure records (`#100`)**: Completed on 2026-12-13 — `kcenon` confirmed severities and formally closed all 12 anomalies (`ANO-001`–`ANO-012`), including adopting Option ① for `ANO-012` in `docs/02-syntax.md` §2.9 (`docs/anomalies.md`).
  2. **Claim promotion decision**: Completed — `CL-07` and `CL-12` (along with 21 other prototype-scope claims, **23 `Evidenced` total** out of 78) have been promoted to `status: evidenced` in `spec/claims.md` with dedicated `tests/claims/CL-*/evidence.json` artifacts and CI bindings.
  3. **Target & sanitizer CI verification**: Linux x86-64 ASan/UBSan, TSan (`prototype-tsan.yml`, `kcenon-tsan.yml`), MSan (`prototype-msan.yml`), and G2/G3/G3b equivalence workflows (`linux-x86-64-g2.yml`, `linux-x86-64-g3.yml`, `linux-x86-64-g3b.yml`) are active in CI; any local macOS host omission of the 7 Rust comparison stages remains tracked explicitly in `--full` JSON reports.
  4. **Pre-G1 Technical Verification Summary (Phases 1–3, updated 2026-12-15)**:
     - **Phase 1 (PR #394)**: Removed tracked `default.profraw` coverage output and ignored `*.profraw`/`*.profdata`; resolved remaining Re-Audit #12 Low findings (`N12-L1` IPv6 bracketed `Host` header & IP-literal SNI omission, `N12-L2` SQLite `journal_state` strict integer class enforcement and cross-backend parity); synchronized core EN/KO status documents (`README`, `docs/guide/status`, `docs/prereg/p1a-exit-evidence`, `docs/08-roadmap`, `review/repository-analysis`); mitigated `kcenon-live-link` macOS runner contention and verified local macOS arm64 ASan/UBSan live-linking (7/7 pass).
     - **Phase 2 (PR #395)**: Implemented fixed-size array `[T; N]` indexed assignment (`arr[i] = v`, compound `op=`, `s.arr[i] = v`, nested `mat[i][j] = v`) across AST, MIR VM, LLVM native, and Native REPL with COW/`RepeatArray` expansion, deterministic `Owned` destructors, bounds panics, and ASan/UBSan tests; added `f32` range `T::from_str` support; recovered 5 stale assertions in `tests/doc/test_compiler_examples.py` (`tests/doc` 119/119 pass without editing frozen design documents); updated `docs/guide/status.{md,ko.md}`.
     - **Phase 3 (PR #396, SOUP & G1 readiness)**: Added offline 9-repo `runtime/adapters/kcenon.lock.json` (`salus.kcenon.lock.v1`) SOUP integrity and `--release` `main` resolution tests to `tests/prototype/test_kcenon_live_link.py` (wired into `.github/workflows/prototype-regression.yml`) and confirmed `python3 -IB review/g1-hypothesis-a/investment_boundaries.py` passes; P1a exit approved by `kcenon` on 2026-12-15 and G1 gate judgment (`#17`, `#36`, `#101`) is next.
  5. **Owner Final Approval Checklist**:
     - [x] Confirm severities and record `Closed` for `ANO-001`·`002`·`005`~`011` (`#100`, closed 2026-12-13)
     - [x] Confirm direction for `ANO-012` (Option ① adopted in `docs/02-syntax.md` §2.9, closed 2026-12-13)
     - [x] Approve promoting `CL-07` and `CL-12` in `spec/claims.md` (promoted to `Evidenced`; 23 `Evidenced` total)
     - [x] Verify Linux x86-64 native/sanitizer (`ASan`/`UBSan`/`TSan`/`MSan`) and G2/G3/G3b suites in CI and track host-omitted Rust stages explicitly
     - [x] Sign off on P1a exit approval and initiate the G1 gate judgment (`#17`, `#36`, `#101`) (P1a exit approved by `kcenon` on 2026-12-15 at `fbf59ad`; ready for G1 gate judgment)
