# Toolchain Quality Metrics (2026-12-06)

> **Language**: **English** | [한국어](quality-eb01755.ko.md)

HEAD `eb01755`, 0 uncommitted changes. No threshold judgment is made. Status: measured (source commit is HEAD), stale (source is older than HEAD or target changed), not measured (no source).

Partial measurement: 7 omitted stages (rust, m2-live, m2-salus, m2-network, m2-restart, comparison, pilot). Stages omitted from the verify run due to missing tools; metrics coming from those stages are not measured. Compare with other measurements only when the omitted-stage set is identical.

| Omitted Stage | Reason |
|---|---|
| rust | cargo absent: Rust toolchain (cargo) is not installed on this machine and will not be installed; rustc absent: Rust toolchain (rustc) is not installed on this machine and will not be installed |
| m2-live | rustc absent: Rust toolchain (rustc) is not installed on this machine and will not be installed |
| m2-salus | rustc absent: Rust toolchain (rustc) is not installed on this machine and will not be installed |
| m2-network | rustc absent: Rust toolchain (rustc) is not installed on this machine and will not be installed |
| m2-restart | rustc absent: Rust toolchain (rustc) is not installed on this machine and will not be installed |
| comparison | cargo absent: Rust toolchain (cargo) is not installed on this machine and will not be installed; rustc absent: Rust toolchain (rustc) is not installed on this machine and will not be installed |
| pilot | cargo absent: Rust toolchain (cargo) is not installed on this machine and will not be installed; rustc absent: Rust toolchain (rustc) is not installed on this machine and will not be installed |

| Metric | Value | Source (file/command, commit, date) | Status |
|---|---|---|---|
| Unregistered test files | 0 missing registrations, 5 exclusions (with reason), 0 stale entries | `tests/verify/test_suite_registry.py` check, eb01755, 2026-12-06 | measured |
| Per-suite failures/errors (`verify.py --full`) | 47 passed · 0 failed · 0 errors, 7 omitted (rust, m2-live, m2-salus, m2-network, m2-restart, comparison, pilot), no first failure, 0 unreached stages | `verify-full-eb01755.json`, eb01755, 2026-12-06 | measured |
| Per-stage skips (`verify.py --full`) | Total 29 (cli 11, m1-hl7-dictionary 1, m1-fhir-corpus 2, m1-dicom-corpus 1, m1-dicom-dictionary 1, g2-engines 1, sanitizer-cli 11, sanitizer-engines 1) | `verify-full-eb01755.json`, eb01755, 2026-12-06 | measured |
| Executor parity mismatches (g2 stage of verify.py) | 0 failed tests | `verify-full-eb01755.json`, eb01755, 2026-12-06 | measured |
| Sanitizer findings | sanitizer-build passed, sanitizer-cli passed, sanitizer-diagnostics passed, sanitizer-frontend passed, sanitizer-engines passed, 0 findings | `verify-full-eb01755.json`, eb01755, 2026-12-06 | measured |
| Skips by reason (suites run via suite_runner) | Total 12, 9 reasons: SALUS_BASELINE_SINGLE_SOURCE_REPLAY_COMPILER is not set 3; SALUS_BASELINE_INPUT_BOUNDARIES_COMPILER is not set 2; SALUS_BASELINE_EDITOR_REVISION_REPLAY_COMPILER is not set 1; SALUS_BASELINE_INTERRUPTED_REPLAY_COMPILER is not set 1 … | `review/quality/coverage-8a85a6e-with-cli.json`, 8a85a6e, 2026-11-27, 7 commits behind HEAD | stale |
| Executor parity mismatches (failed tests in g2 suite) | 0 failed tests | `review/quality/coverage-8a85a6e-default.json`, 8a85a6e, 2026-11-27, 7 commits behind HEAD | stale |
| Line/branch coverage (default suite) | Line 71.7%(20977/29273), branch 58.0%(13770/23749), 62 files (27 out of scope) | `review/quality/coverage-8a85a6e-default.json`, 8a85a6e, 2026-11-27, 7 commits behind HEAD | stale |
| Line/branch coverage (default + cli) | Line 95.2%(27856/29273), branch 85.3%(20260/23749), 62 files (27 out of scope) | `review/quality/coverage-8a85a6e-with-cli.json`, 8a85a6e, 2026-11-27, 7 commits behind HEAD | stale |
| Mutation score and survived/untriaged/equivalent (`ownership.cpp`) | Score 97.7%(334/342), survived (untriaged) 8, equivalent 12, timeout 2, build failure 0, runtime error 0, undetermined 0, initial verdict 73.7% | `review/mutation/ownership.json`, 08cacaa, 2026-11-28, 5 commits behind HEAD | stale |
| Mutation score and survived/untriaged/equivalent (`units.cpp`) | Score 97.9%(228/233), survived (untriaged) 5, equivalent 5, timeout 1, build failure 0, runtime error 0, undetermined 0, initial verdict 80.3% | `review/mutation/units.json`, 08cacaa, 2026-11-28, 5 commits behind HEAD | stale |
| Open anomaly count and age | 8 open (1 open, 7 awaiting fix verification; 1 critical, 7 unclassified), oldest open 12 days (estimated), 1 environment limitation, 0 closed | `docs/anomalies.md`, eb01755, 2026-12-06 | measured |
| Claim status distribution | 67 design-only · 11 tested · 0 evidenced (total 78) | `spec/claims.md`, eb01755, 2026-12-06 | measured |
| Doc examples pass/blocked/deferred | 114 passed, 14 expected-diagnostic match, 22 blocked, 7 deferred (total 157 = 47 code blocks in README/design docs + 60 example files in examples/ + 50 examples in guide (`docs/guide`)) | `python3 -B tools/doccheck/check.py --compiler compiler/prototype/build/salus --json`, eb01755, 2026-12-06 | measured |
| Acceptance scenarios | 160 passed · 0 failed · 0 undefined · 0 error · 0 not run, 2 ungrounded of 35 clauses, 10 controls without scenarios | `python3 -B tools/acceptance.py --json -`, eb01755, 2026-12-06 | measured |

## Line and Branch Coverage (Default Suite): By File

| File | Line | Branch |
|---|---|---|
| `analysis.hpp` | 92.9%(39/42) | 60.4%(29/48) |
| `arc_storage.hpp` | 75.0%(3/4) | -(0/0) |
| `cli_file.hpp` | 100.0%(30/30) | 90.0%(27/30) |
| `cli_impact.cpp` | 84.2%(171/203) | 67.8%(118/174) |
| `cli_recording.cpp` | 59.0%(298/505) | 36.8%(128/348) |
| `cli_test.cpp` | 86.9%(251/289) | 74.3%(199/268) |
| `cli_trace.cpp` | 100.0%(189/189) | 88.7%(133/150) |
| `duration.hpp` | 76.5%(26/34) | 45.5%(10/22) |
| `editor_text.hpp` | 100.0%(50/50) | 96.4%(27/28) |
| `engine.cpp` | 76.5%(6770/8849) | 60.9%(4717/7744) |
| `float_bounds.hpp` | 73.3%(11/15) | 78.6%(22/28) |
| `format.cpp` | 100.0%(123/123) | 88.7%(181/204) |
| `git_history.cpp` | 91.6%(131/143) | 62.5%(85/136) |
| `i32.cpp` | 97.3%(109/112) | 90.0%(90/100) |
| `i32.hpp` | 100.0%(7/7) | 100.0%(4/4) |
| `live_io.cpp` | 15.9%(51/321) | 13.9%(40/287) |
| `live_io.hpp` | 100.0%(6/6) | 50.0%(7/14) |
| `main.cpp` | 72.5%(700/965) | 63.9%(733/1148) |
| `mir.hpp` | 81.3%(39/48) | 77.1%(37/48) |
| `mir_breakpoints.cpp` | 31.4%(55/175) | 20.8%(35/168) |
| `mir_debug.cpp` | 28.5%(311/1093) | 17.6%(169/960) |
| `mir_llvm.cpp` | 77.1%(2158/2800) | 67.2%(1168/1738) |
| `mir_lower.cpp` | 88.0%(1548/1759) | 81.5%(1056/1296) |
| `mir_reload.cpp` | 43.2%(137/317) | 25.0%(65/260) |
| `mir_reload.hpp` | 33.3%(4/12) | 0.0%(0/20) |
| `mir_vm.cpp` | 87.5%(1051/1201) | 80.0%(576/720) |
| `modules.cpp` | 63.3%(297/469) | 40.1%(178/444) |
| `native_arrays.cpp` | 0.0%(0/35) | 0.0%(0/28) |
| `native_build.cpp` | 45.1%(124/275) | 37.6%(50/133) |
| `native_cell.hpp` | 0.0%(0/12) | 0.0%(0/4) |
| `native_object.cpp` | 0.0%(0/45) | 0.0%(0/2) |
| `native_object.hpp` | 0.0%(0/9) | 0.0%(0/12) |
| `native_text.cpp` | 0.0%(0/112) | 0.0%(0/66) |
| `navigation.cpp` | 43.6%(283/649) | 29.8%(190/638) |
| `ownership.cpp` | 94.8%(663/699) | 82.2%(494/601) |
| `ownership.hpp` | 0.0%(0/1) | -(0/0) |
| `parse.cpp` | 85.1%(2652/3118) | 69.6%(1618/2324) |
| `pattern_coverage.hpp` | 100.0%(25/25) | 94.4%(17/18) |
| `project.cpp` | 100.0%(30/30) | 83.3%(5/6) |
| `recording.cpp` | 57.4%(216/376) | 27.1%(153/564) |
| `recording.hpp` | 86.4%(19/22) | 36.7%(11/30) |
| `recording_file.cpp` | 45.2%(243/538) | 24.9%(115/462) |
| `reload_interface.cpp` | 70.8%(196/277) | 42.4%(134/316) |
| `repl.cpp` | 12.7%(154/1210) | 12.0%(97/810) |
| `replay_fingerprint.cpp` | 100.0%(36/36) | 91.7%(22/24) |
| `routine.hpp` | 93.8%(75/80) | 66.7%(20/30) |
| `scalar_io.cpp` | 99.3%(146/147) | 91.7%(110/120) |
| `schedule_path.cpp` | 100.0%(96/96) | 98.0%(49/50) |
| `schedule_path.hpp` | 100.0%(1/1) | -(0/0) |
| `schedule_tape.cpp` | 46.5%(33/71) | 50.0%(15/30) |
| `schedule_tape.hpp` | 33.3%(1/3) | 0.0%(0/2) |
| `scheduler.cpp` | 75.3%(562/746) | 62.4%(311/498) |
| `scheduler.hpp` | 100.0%(3/3) | -(0/0) |
| `spatial.cpp` | 100.0%(56/56) | 95.0%(19/20) |
| `syntax.hpp` | 90.5%(67/74) | 82.1%(92/112) |
| `task_runtime.cpp` | 95.8%(206/215) | 82.3%(79/96) |
| `trace_hit.hpp` | 100.0%(63/63) | 100.0%(24/24) |
| `trace_links.hpp` | 100.0%(15/15) | 96.2%(25/26) |
| `trace_site.hpp` | 80.0%(4/5) | -(0/0) |
| `units.cpp` | 97.1%(438/451) | 91.6%(284/310) |
| `units.hpp` | 100.0%(1/1) | -(0/0) |
| `vector_retain.hpp` | 25.0%(4/16) | 33.3%(2/6) |

## Line and Branch Coverage (Default + cli): By File

| File | Line | Branch |
|---|---|---|
| `analysis.hpp` | 100.0%(42/42) | 97.9%(47/48) |
| `arc_storage.hpp` | 100.0%(4/4) | -(0/0) |
| `cli_file.hpp` | 100.0%(30/30) | 93.3%(28/30) |
| `cli_impact.cpp` | 100.0%(203/203) | 92.5%(161/174) |
| `cli_recording.cpp` | 99.6%(503/505) | 92.2%(321/348) |
| `cli_test.cpp` | 99.0%(286/289) | 84.7%(227/268) |
| `cli_trace.cpp` | 100.0%(189/189) | 95.3%(143/150) |
| `duration.hpp` | 100.0%(34/34) | 86.4%(19/22) |
| `editor_text.hpp` | 100.0%(50/50) | 96.4%(27/28) |
| `engine.cpp` | 95.8%(8478/8849) | 86.4%(6694/7744) |
| `float_bounds.hpp` | 93.3%(14/15) | 89.3%(25/28) |
| `format.cpp` | 100.0%(123/123) | 97.1%(198/204) |
| `git_history.cpp` | 96.5%(138/143) | 72.8%(99/136) |
| `i32.cpp` | 98.2%(110/112) | 95.0%(95/100) |
| `i32.hpp` | 100.0%(7/7) | 100.0%(4/4) |
| `live_io.cpp` | 85.4%(274/321) | 53.7%(154/287) |
| `live_io.hpp` | 100.0%(6/6) | 92.9%(13/14) |
| `main.cpp` | 91.7%(885/965) | 85.7%(984/1148) |
| `mir.hpp` | 93.8%(45/48) | 95.8%(46/48) |
| `mir_breakpoints.cpp` | 97.7%(171/175) | 79.8%(134/168) |
| `mir_debug.cpp` | 94.2%(1030/1093) | 80.3%(771/960) |
| `mir_llvm.cpp` | 92.9%(2602/2800) | 85.2%(1480/1738) |
| `mir_lower.cpp` | 99.1%(1744/1759) | 94.4%(1224/1296) |
| `mir_reload.cpp` | 97.8%(310/317) | 91.5%(238/260) |
| `mir_reload.hpp` | 91.7%(11/12) | 95.0%(19/20) |
| `mir_vm.cpp` | 93.5%(1123/1201) | 87.8%(632/720) |
| `modules.cpp` | 93.4%(438/469) | 76.4%(339/444) |
| `native_arrays.cpp` | 57.1%(20/35) | 53.6%(15/28) |
| `native_build.cpp` | 84.7%(233/275) | 61.7%(82/133) |
| `native_cell.hpp` | 41.7%(5/12) | 0.0%(0/4) |
| `native_object.cpp` | 97.8%(44/45) | 50.0%(1/2) |
| `native_object.hpp` | 100.0%(9/9) | 100.0%(12/12) |
| `native_text.cpp` | 71.4%(80/112) | 65.2%(43/66) |
| `navigation.cpp` | 100.0%(649/649) | 91.7%(585/638) |
| `ownership.cpp` | 99.4%(695/699) | 94.0%(565/601) |
| `ownership.hpp` | 100.0%(1/1) | -(0/0) |
| `parse.cpp` | 96.8%(3017/3118) | 86.1%(2001/2324) |
| `pattern_coverage.hpp` | 100.0%(25/25) | 94.4%(17/18) |
| `project.cpp` | 100.0%(30/30) | 83.3%(5/6) |
| `recording.cpp` | 94.4%(355/376) | 79.6%(449/564) |
| `recording.hpp` | 100.0%(22/22) | 90.0%(27/30) |
| `recording_file.cpp` | 95.0%(511/538) | 70.3%(325/462) |
| `reload_interface.cpp` | 97.5%(270/277) | 67.4%(213/316) |
| `repl.cpp` | 96.9%(1172/1210) | 85.1%(689/810) |
| `replay_fingerprint.cpp` | 100.0%(36/36) | 95.8%(23/24) |
| `routine.hpp` | 93.8%(75/80) | 66.7%(20/30) |
| `scalar_io.cpp` | 100.0%(147/147) | 94.2%(113/120) |
| `schedule_path.cpp` | 100.0%(96/96) | 98.0%(49/50) |
| `schedule_path.hpp` | 100.0%(1/1) | -(0/0) |
| `schedule_tape.cpp` | 85.9%(61/71) | 86.7%(26/30) |
| `schedule_tape.hpp` | 100.0%(3/3) | 100.0%(2/2) |
| `scheduler.cpp` | 75.7%(565/746) | 64.7%(322/498) |
| `scheduler.hpp` | 100.0%(3/3) | -(0/0) |
| `spatial.cpp` | 100.0%(56/56) | 95.0%(19/20) |
| `syntax.hpp` | 100.0%(74/74) | 92.0%(103/112) |
| `task_runtime.cpp` | 95.8%(206/215) | 83.3%(80/96) |
| `trace_hit.hpp` | 100.0%(63/63) | 100.0%(24/24) |
| `trace_links.hpp` | 100.0%(15/15) | 96.2%(25/26) |
| `trace_site.hpp` | 80.0%(4/5) | -(0/0) |
| `units.cpp` | 98.9%(446/451) | 95.8%(297/310) |
| `units.hpp` | 100.0%(1/1) | -(0/0) |
| `vector_retain.hpp` | 100.0%(16/16) | 100.0%(6/6) |

## Open Anomalies

| ID | Status | Severity | Logged Date | Age (days) | Basis for Logged Date |
|---|---|---|---|---|---|
| ANO-001 | Awaiting fix verification | Unclassified | 2026-11-24 | 12 | Estimated: date of commit c0e60c2 that first added this row in git |
| ANO-002 | Awaiting fix verification | Unclassified | 2026-11-24 | 12 | Estimated: date of commit c0e60c2 that first added this row in git |
| ANO-003 | Open | Unclassified | 2026-11-24 | 12 | Estimated: date of commit c0e60c2 that first added this row in git |
| ANO-005 | Awaiting fix verification | Unclassified | 2026-11-26 | 10 | Estimated: date of commit 3eb457b that first added this row in git |
| ANO-006 | Awaiting fix verification | Critical | 2026-11-26 | 10 | Estimated: date of commit 3eb457b that first added this row in git |
| ANO-007 | Awaiting fix verification | Unclassified | 2026-11-27 | 9 | Estimated: date of commit f6b13fe that first added this row in git |
| ANO-008 | Awaiting fix verification | Unclassified | 2026-11-27 | 9 | Estimated: date of commit f11ac10 that first added this row in git |
| ANO-009 | Awaiting fix verification | Unclassified | 2026-11-28 | 8 | Estimated: date of commit 08cacaa that first added this row in git |

## Documentation Example Population

| Population | Total | Passed | Expected-Diagnostic Match | Blocked | Deferred |
|---|---|---|---|---|---|
| Code blocks in README and design docs | 47 | 16 | 5 | 21 | 5 |
| Example files in examples/ | 60 | 57 | 0 | 1 | 2 |
| Examples in guide (docs/guide) | 50 | 41 | 9 | 0 | 0 |

## Ungrounded Clauses in Acceptance Scenarios

| Control | Clause | Reason |
|---|---|---|
| HZ-P0-04 | 3. Verify with prototype i32 cases | This sentence defines verification scope rather than compiler behavior. All scenarios in this file use i32, and out-of-range literals and overflow for other integer widths were not verified by scenarios for this control |
| HZ-P0-12 | 2. Caller chooses checked conversion or rounding mode | The prototype lacks checked conversion and rounding conversion (`checked_convert`, `round_convert`). `docs/prereg/p1a-doc-typecheck.md` notes them as follow-up scope. Whether the caller's chosen mechanism executes after rejection cannot be verified with this prototype |
