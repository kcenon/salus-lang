# P1b Debugger / Record / Replay Acceptance Bundle and Editor (0.39.0) Inspection Checklist (Issues #37, #38)

> **Language**: **English** | [한국어](p1b-tooling-checklist.ko.md)

These are the frozen and verified results as of 2026-12-07 at commit `75098fd` (macOS arm64) for the P1b developer tooling acceptance bundle (`#37`) and the VS Code extension `0.39.0`, CLI language service, and formatter contracts (`#38`).

## 1. P1b Debugger and Encrypted Record/Replay Official Acceptance Bundle (`#37`)

`tests/prototype/test_p1b_acceptance.py` is pinned to the `p1b-acceptance` stage (included in `FAST_STAGES`) of `tools/verify.py`.

| Acceptance Item | Target | Expected Contract | Verification Location |
|---|---|---|---|
| Breakpoints, stepping, local variables | `salus debug` (`b`, `c`, `l`) | Breakpoint halt, local variable inspection, and matching normal completion output | `test_debugger_breakpoint_step_vars_and_hot_reload` |
| Panic stop (`panic on`) | `salus debug` (`panic on`, `l`, `q`) | Halt at panic site prior to unwind/termination and inspect variables | `test_debugger_panic_stop_before_termination` |
| Multi-file v2 record & replay | `salus run --record` + `salus replay` | Exact match of virtual clock, local-module concurrency output, and event ordering | `test_encrypted_v1_and_v2_record_replay_and_tamper_detection` |
| Source tampering rejection | Modify module file after recording → `salus replay` | Reject with exit code 2 on source digest mismatch | `test_encrypted_v1_and_v2_record_replay_and_tamper_detection` |
| VS Code DAP, hot reload, schedule exploration | `editors/vscode/test/debug.test.cjs` | Editor adapter protocol and break/reload contracts | `verify.py` `debug-adapter` stage |

## 2. Editor Language Service, Formatter Contracts, and `0.39.0` Packaging Checklist (`#38`)

| Feature Area | Implementation | Verification Command / Contract | Status (`75098fd`, macOS arm64) |
|---|---|---|---|
| Multi-file diagnostics & go-to-definition | `compiler/prototype/navigation.cpp`, `editors/vscode/src/` | `salus inspect` JSON symbols/references point to the actual imported file, line, and column | Passed (`test_multifile_inspect_diagnostics_and_definitions`, `editor-modules`) |
| Formatter idempotence & source preservation | `compiler/prototype/format.cpp` | `fmt(fmt(x)) == fmt(x)`, `--check` exits 0, comments preserved, runtime output unchanged before/after formatting | Passed (`test_formatter_idempotence_comment_preservation_and_semantics`) |
| Lint, diagnostics, test explorer | `editors/vscode/test/lint.test.cjs`, `testing.test.cjs` | All `node --test` suites pass | Passed |
| Extension version `0.39.0` packaging | `editors/vscode/package.json` (`0.39.0`, updated from `0.33.0`) | [x] `darwin-arm64` `.vsix` build & install check (`salus-darwin-arm64-0.39.0.vsix` SHA-256 `12ae16ad...`, installed `salus-lang.salus@0.39.0` in VS Code `1.150.0`) / [x] `linux-x64` `.vsix` CI packaging (`.github/workflows/vscode-vsix.yml`, PR `#450`, run `50030951438`, SHA-256 `7594753c...`) | **Verified (`kcenon`, 2026-12-17)** |

## 3. P1b Exit Owner Sign-Off (2026-12-17, Decision #22)

- **Owner**: `kcenon` (retrospective phase-exit approval after G1 Continue Decision `#21`)
- **Timestamp (UTC) & Baseline**: `2026-12-17T10:36:48Z`, `develop` @ `8cb8c74`
- **Verified P1b Scope**:
  - Debugger, multi-file DAP, v2 encrypted record/replay, multi-file hot reload, schedule exploration, and native execution recording (`#37`, `tests/prototype/test_p1b_acceptance.py` `p1b-acceptance`).
  - Language service (`salus inspect`), formatter idempotence (`test_formatter_idempotence_comment_preservation_and_semantics`), `node --test` suite (`258` passed, `0` failed, `5` skipped), `darwin-arm64` `0.39.0` `.vsix` local build/install (`salus-lang.salus@0.39.0`), and `linux-x64` `0.39.0` `.vsix` CI packaging & ELF64 verification (`.github/workflows/vscode-vsix.yml`, PR `#450`, run `50030951438`) (`#38`).
  - 3-engine supervisor (`task::supervise`), `dev::` boundary (`#39`), `Gy`/`Sv`/`HU` semantic unit kind tags (`#103`), and priority CPU worker pool (`#18`).
- **Final Verdict (`kcenon`)**: `[x] P1b Exit Approved` — recorded jointly with P2/G2 Sign-Off as Decision `#22` in [docs/08-roadmap.md](../08-roadmap.md#815-decision-log).
