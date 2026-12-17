# P2·G2 Native Lifecycle Contract Audit and Linux x86-64 Semantic-Equivalence Freeze Specification (Issues #43, #19, #13)

> **Language**: **English** | [한국어](g2-native-freeze.ko.md)

As of 2026-12-07 at commit `75098fd`, this document summarizes the native LLVM backend and runtime lifecycle contract audit (`#43`), the Linux x86-64 official-target G2 semantic-equivalence freeze specification and CI pipeline (`#19`), and the `ANO-004` (`#13`) 16-case sanitized native rerun procedure.

## 1. LLVM Backend & Native Runtime Lifecycle and Unwind Audit (`#43`)

Audit findings across `compiler/prototype/mir_llvm.cpp`, `native_owned.cpp`, `native_tasks.cpp`, and `native_object.cpp`:
- **Reverse-order destruction and single free**: `salus_owned_drop` takes ownership via `std::unique_ptr<Object>`, ensuring each object's destructor runs exactly once along both normal return and panic unwind paths.
- **Immediate abort on double panic**: At `native_owned.cpp:33`, a secondary panic during `unwinding()` logs `double panic while unwinding` and terminates immediately (`CL-34`).
- **Async timeout cancellation cleanup**: `tests/g2/test_native_lifecycle_asan.py` pins that when `task::timeout_at` expires, the cancelled child task's `Handle` destructor runs exactly once with 0 ASan/UBSan errors.

## 2. G2 MIR–Native Semantic-Equivalence Freeze Specification (`#19`)

| Criterion Item | Frozen Target | Comparison Method & Raw-Bit Observation | Exclusion Rationale |
|---|---|---|---|
| 16 fixed cases · 24 observation points | `review/g2-coverage/plan.json`, `review/g2-coverage/sources/` | `measure.py` compares stdout, stderr, diagnostic locations, and exit codes between MIR VM and native execution | None (all included) |
| 398 unit conversions & static rejections | `review/m1-units/rehearse.py --engines both` | 88 `f64` conversions + 310 static rejections against independent rational UCUM oracle (raw binary64 rounding cross-check) | Integer conversions & HU (G3b) in separate scope |
| 108 differential engine tests | `tests/g2/test_engines.py` | Cross-checks MIR vs. native outputs, exit codes, diagnostics, and execution logs | Host-dependent items explicitly skipped |

## 3. Linux x86-64 Official-Target Execution and `ANO-004` (`#13`) Results

- **Linux x86-64 CI official run completed (2026-12-10, run `48285360398`)**: In `.github/workflows/linux-x86-64-g2.yml` (`ubuntu-latest` x86-64, Linux `7.0.0-1020-azure`, `16366632 KiB` RAM, `Ubuntu clang version 21.1.8`, `Python 3.14.4`), the normal build, sanitized build, and unit oracle were run in full on baseline commit `e6a359b73f98406d8c603bf03cc99f4c38480786`.
  - **Normal ELF (`#19`)**: `16/16` cases `scalar-match`, `24/24` observation-point floors met, `unmeasured=[]`, `floor_failures=[]` ([normal.json](../../review/g2-coverage/evidence/e6a359b-linux-x86-64/normal.json)).
  - **Sanitized ELF (`#13`, `ANO-004`)**: With LLVM ASan + runtime ASan/UBSan, `16/16` cases `scalar-match`, `24/24` observation-point floors met, 0 sanitizer errors ([sanitized.json](../../review/g2-coverage/evidence/e6a359b-linux-x86-64/sanitized.json)).
  - **Independent UCUM oracle (`#19`)**: `398/398` (`convert=88`, `dimension=302`, `precision=3`, `absolute-required=5`), `mir=398`, `native=398`, `failures=[]` ([unit-oracle-398.json](../../review/g2-coverage/evidence/e6a359b-linux-x86-64/unit-oracle-398.json)).
  - **Lifecycle & differential engine tests (`#43`, `#19`)**: `tests/g2/test_native_lifecycle_asan.py` and `tests/g2/test_engines.py` passed on Linux x86-64 CI.
- **Automated contract verification**: `tests/g2/test_g2_evidence_contract.py` automatically verifies `16/16`, `24/24`, and `398/398` satisfaction against both the stored Linux x86-64 raw artifacts and each CI run's output (`--check-dir artifacts/g2-linux-x86-64`).
- **Reproduction commands (Linux x86-64 runner)**:
  ```sh
  make -C compiler/prototype -j$(nproc) CXX=clang++
  make -C compiler/prototype sanitized-runtime -j$(nproc) CXX=clang++
  python3 -IB review/g2-coverage/measure.py --salus compiler/prototype/build/salus --sanitize-native
  python3 -IB review/m1-units/rehearse.py --engines both
  python3 -IB tests/g2/test_g2_evidence_contract.py -v
  ```
- The `ANO-004` records in `docs/prereg/g2-coverage.md` and `docs/anomalies.md` have been linked to the raw artifacts above; formal `ANO-004` closure (`2026-12-13`) and G2 gate sign-off (`2026-12-17`) are recorded in §4 below.

## 4. G2 Gate Owner Sign-Off and P1b/P2 Exit Approval (2026-12-17, Decision #22)

- **Owner**: `kcenon` (retrospective phase-exit and gate approval following G1 Continue Decision `#21`)
- **Timestamp (UTC) & Baseline**: `2026-12-17T10:36:48Z`, `develop` @ `8cb8c74`

| G2 Pass Criterion (§8.3.3) | Verified Evidence Summary | Status (`kcenon`) |
|---|---|---|
| G2 ① 0 discrepancies across frozen suite & coverage floor | Linux x86-64 CI `normal.json`: `16/16` `scalar-match`, `24/24` observation-point floors met (run `48285360398`, `tests/g2/test_g2_evidence_contract.py`), plus `108` differential engine tests (`tests/g2/test_engines.py`) | **Pass** |
| G2 ② Common-mode mitigation: independent UCUM oracle (`>= 398` `f64` cases) | `unit-oracle-398.json`: `398/398` (`88` valid conversions + `310` static rejections) with `0` mismatches on both `mir` and `native` | **Pass** |
| G2 ③ 0 errors on ASan-instrumented native unsafe paths | Linux x86-64 CI `sanitized.json`: `16/16` `scalar-match`, `24/24` floors met, `0` sanitizer errors (LLVM `-fsanitize=address` + runtime ASan/UBSan); `ANO-004` formally closed by `kcenon` on `2026-12-13` (`docs/anomalies.md`) | **Pass** |
| G2 ④ Comparison-scope exclusion review & decision records | Explicit exclusion rationales frozen in §2 above (integer conversions and CT HU isolated to separate/G3b scope; host-dependent items explicitly skipped); MIR instruction coverage mapped in [g2-mir-inventory.md](g2-mir-inventory.md) | **Pass** |

- **Additional P1b/P2 Infrastructure Notes**:
  - P1b tooling & VS Code `0.39.0` VSIX packaging verified for both `darwin-arm64` and `linux-x64` ([p1b-tooling-checklist.md](p1b-tooling-checklist.md)).
  - Zero-Python compiler core boundary ratified (`PR #420`, `tools/check_boundary.py`), and non-v1 `Linux-aarch64` native target approval evidence archived as v1.1 candidate material (`PR #447`, outside v1 Linux x86-64 G2 baseline).
- **Final Verdict (`kcenon`)**: `[x] P1b Exit, P2 Exit, and G2 Pass (Enter P3)` — recorded as **Decision #22** in [docs/08-roadmap.md](../08-roadmap.md#815-decision-log).
