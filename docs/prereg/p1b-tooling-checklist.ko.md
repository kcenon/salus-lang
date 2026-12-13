# P1b 디버거·기록·재생 인수 묶음 및 편집기(0.39.0) 검수 체크리스트 (이슈 #37, #38)

> **언어**: [English](p1b-tooling-checklist.md) | **한국어**

2026-12-07 기준 커밋 `75098fd`(macOS arm64)에서 P1b 개발 도구 인수 묶음(`#37`)과 VS Code 확장 `0.39.0`·CLI 언어 서비스·포매터 계약(`#38`)을 고정·검증한 결과다.

## 1. P1b 디버거·암호화 기록·재생 공식 인수 묶음 (`#37`)

`tests/prototype/test_p1b_acceptance.py`를 `tools/verify.py`의 `p1b-acceptance` 단계(`FAST_STAGES` 포함)에 고정했다.

| 인수 항목 | 검증 대상 | 기대 계약 | 검증 위치 |
|---|---|---|---|
| 중단점·스텝·지역 변수 | `salus debug` (`b`, `c`, `l`) | 중단점 정지, 지역 변수 표시, 정상 완료 출력 일치 | `test_debugger_breakpoint_step_vars_and_hot_reload` |
| 패닉 정지 (`panic on`) | `salus debug` (`panic on`, `l`, `q`) | 언와인드/종료 전 패닉 지점 정지 및 변수 관측 | `test_debugger_panic_stop_before_termination` |
| 다중 파일 v2 기록·재생 | `salus run --record` + `salus replay` | 가상 시계·로컬 모듈 동시성 출력 및 사건 순서 완전 일치 | `test_encrypted_v1_and_v2_record_replay_and_tamper_detection` |
| 원문 변조 거부 | 기록 후 모듈 파일 수정 → `salus replay` | 원문 다이제스트 불일치 시 종료 코드 2로 거부 | `test_encrypted_v1_and_v2_record_replay_and_tamper_detection` |
| VS Code DAP·핫 리로드·스케줄 탐색 | `editors/vscode/test/debug.test.cjs` | 편집기 어댑터 프로토콜 및 중단·리로드 계약 | `verify.py` `debug-adapter` 단계 |

## 2. 편집기 언어 서비스·포매터 계약 및 `0.39.0` 패키징 체크리스트 (`#38`)

| 기능 영역 | 구현 위치 | 검증 명령 / 계약 | 상태 (`75098fd`, macOS arm64) |
|---|---|---|---|
| 다중 파일 진단·정의 이동 | `compiler/prototype/navigation.cpp`, `editors/vscode/src/` | `salus inspect` JSON 심볼/참조가 실제 가져온 파일·행·열을 가리킴 | 통과 (`test_multifile_inspect_diagnostics_and_definitions`, `editor-modules`) |
| 포매터 멱등성·원문 보존 | `compiler/prototype/format.cpp` | `fmt(fmt(x)) == fmt(x)`, `--check` 종료 0, 주석 보존, 포맷 전후 실행 결과 일치 | 통과 (`test_formatter_idempotence_comment_preservation_and_semantics`) |
| 린트·진단·테스트 탐색기 | `editors/vscode/test/lint.test.cjs`, `testing.test.cjs` | `node --test` 전체 통과 | 통과 |
| 확장 버전 `0.39.0` 패키징 | `editors/vscode/package.json` (`0.39.0`, 기존 검증 설치본 `0.33.0`) | [ ] `darwin-arm64` `.vsix` 빌드·설치 확인 / [ ] `linux-x64` `.vsix` CI 패키징 (로컬 macOS 미실행) | 패키징 검수 대기 (`kcenon`) |
