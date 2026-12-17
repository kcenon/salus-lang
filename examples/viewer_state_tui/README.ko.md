# 4패널 영상 뷰어 결정적 상태 모델 TUI (`viewer_state_tui`)

> **언어**: [English](README.md) | **한국어**

[ADR-011 (TUI 아키텍처)](../../docs/tui-architecture.ko.md) 기반의 4패널 영상 뷰어(MPR 3면 + 3D) 풀스크린 TUI입니다. 장기 GUI 설계 예제([viewer_4panel.sal](../viewer_4panel.sal))의 **결정적 UI 모델(Display List)**과 고정 4분할 레이아웃 기반 화면 제자리 갱신(`tui_app.sal`)을 구현합니다.

## 실행 화면 (실제 TTY 풀스크린)

![viewer_state_tui 실행 화면](../../docs/images/tui/viewer_state_tui.svg)

## 안전·UI 설계 포인트

- **명시적 LPS/RAS 좌표 변환 (`RC-VWR-FRAME-EXPLICIT`)**: 4패널이 공유하는 크로스헤어(`Point3<Lps>`)를 `Affine::<Lps, Ras>::flip_xy()`로 명시 변환해 좌우 반전 오류를 컴파일 시점에 차단합니다.
- **Window/Level 프리셋**: `lung`(W1500/L-600), `bone`(W2000/L300), `brain`(W80/L40), `soft`(W400/L40) 프리셋 전환 및 축상면 슬라이스 이동(`z+`/`z-`)을 결정적으로 처리합니다.
- **환자 맥락 전환 시 즉시 가림 (`RC-VWR-CONTEXT-BLANK`)**: `switch`로 환자 맥락이 바뀌면 `context_verified = false`가 되어 모든 임상 좌표·프리셋을 가리고 `[BLANKED]` 배너만 출력하며, `verify` 전까지 뷰포트 조작을 차단합니다.

## 구성 파일

- `viewer_state_tui.salproj` / `viewer_state_tui.requirements.txt` — 프로젝트 설정 및 추적 요구사항(`REQ-VWR-001`~`003`)
- `view/viewport.sal` — 공유 크로스헤어, LPS↔RAS 변환, 프리셋 및 환자 맥락 가림 상태 머신
- `view/display_list.sal` — 고정 4분할 풀스크린 2D 표시 목록(Display List) 렌더러
- `tui_app.sal` — `term::*` 기반 실시간 풀스크린 TTY 진입점(`1/2/3/4`, `Up/Down`, `s/v/q`)
- `main.sal` — 비-TTY 자동 검증용 명령 루프 진입점 및 3개 단위 테스트

## 실행 및 검증

```sh
# 1. 실제 터미널에서 풀스크린 인터랙티브 4패널 TUI 실행
compiler/prototype/build/salus run --engine mir examples/viewer_state_tui/tui_app.sal

# 2. 비-TTY 파이프 시뮬레이션 실행
printf 'lung\nz+\nswitch\nverify\nq\n' | compiler/prototype/build/salus run examples/viewer_state_tui/main.sal

# 3. 3엔진 전체 검증 (AST / MIR / LLVM 네이티브)
compiler/prototype/build/salus verify examples/viewer_state_tui/viewer_state_tui.salproj
```
