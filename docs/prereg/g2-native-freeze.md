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
- The `ANO-004` records in `docs/prereg/g2-coverage.md` and `docs/anomalies.md` have been linked to the raw artifacts above; final `ANO-004` closure and G2 gate sign-off will be confirmed by `kcenon`.
