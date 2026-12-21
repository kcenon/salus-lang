# 순수 Salus 하이브리드 CLI + TUI 예제 (`hybrid_tui`)

> **언어**: [English](README.md) | **한국어**

외부 터미널 라이브러리 없이 [`salus.tui`](../../stdlib/salus/tui.sal)와 [`salus.cli`](../../stdlib/salus/cli.sal)만으로 **100% 순수 Salus**로 구현한 하이브리드 CLI + TUI 예제입니다.

- **CLI 모드 (`UiMode::Cli`)**: 위치 인자(`production`), `--no-tui` / `--cli` 플래그, 또는 파이프·CI 같은 비대화형 환경(`term::is_tty() == 0`)에서는 대체 화면을 열지 않고 단발성 결과를 한 줄 출력한 뒤 즉시 종료합니다.
- **TUI 모드 (`UiMode::Tui`)**: 대화형 TTY에서 인자 없이 실행하면 `tui::detect_caps()`로 터미널 기능(`NO_COLOR`, `TERM=dumb` ASCII 대체, `DECSET 2026` 동기 출력)을 탐지한 뒤 선형 `Terminal` 리소스로 대체 화면(`\x1b[?1049h`)과 raw 모드로 진입합니다. `tui::split_responsive` 기반 반응형 분할 패널(`tui::border_for_caps`로 `BorderStyle::Round`/`BorderStyle::Ascii` 자동 전환, 환경 선택기 `ListState`, 텍스트 입력 `TextInputState`, `draw_gauge`, `draw_sparkline`, 화면 하단 단축키 안내 `KeyHint`)을 이중 버퍼 **셀 차이(cell-diff) 렌더러**(`tui::Screen`)로 제자리 갱신하고, `SIGWINCH` 창 크기 변경 시 레이아웃을 재배치한 뒤 `term::close`로 터미널을 복원하고 최종 배포 결과를 일반 `stdout`으로 출력합니다.
- **헤드리스 3-엔진 테스트 (`tui::TestInput`)**: 실제 TTY 없이도 모드 분기, `Tab` 포커스 전환, 텍스트 입력, 창 크기 변경 재배치, 좁은 화면 수직 스택 및 `NO_COLOR`/`TERM=dumb` ASCII 대체(`run_headless_with_caps`), 증분 셀 변경 수 상한, `Esc`/`Ctrl-C` 취소를 3개 실행 엔진(`AST`, `MIR`, `LLVM 네이티브`)에서 동일하게 검증합니다.

## 실행 화면 (실제 TTY 풀스크린)

![hybrid_tui 실행 화면](../../docs/images/tui/hybrid_tui.svg)

### 터미널 기능 탐지 · 위젯 · 좁은 화면 ASCII 대체

![salus.tui 터미널 기능 탐지 및 TERM=dumb NO_COLOR 대체 화면](../../docs/images/tui/salus_tui_capabilities.svg)

## 구성 파일

- `hybrid_tui.salproj` / `hybrid_tui.requirements.txt` — 프로젝트 설정 및 추적 요구사항(`REQ-HYBRID-TUI-001`~`003`)
- `app/deploy.sal` — UI 상태 전이, 기능 탐지 기반 `tui::Screen` 레이아웃·렌더러(`split_responsive`, `draw_gauge`, `draw_sparkline`), `step_deploy`, 헤드리스 `run_headless` / `run_headless_with_caps` 드라이버
- `main.sal` — 하이브리드 CLI/TUI 진입점(`tui::resolve_mode`, `tui::detect_caps`) 및 단위 테스트 4종
- [`stdlib/salus/tui.sal`](../../stdlib/salus/tui.sal) — 순수 Salus TUI 표준 라이브러리(`Buffer`, `Screen`, `Rect`, `Event`, 위젯, `TestInput`)

## 실행 및 검증

```sh
# 1. 실제 터미널에서 풀스크린 TUI 실행 (Up/Down/Tab/입력/Enter/Esc/q)
compiler/prototype/build/salus run --engine mir examples/hybrid_tui/main.sal

# 2. 단발성 CLI 및 스크립트 모드 실행
compiler/prototype/build/salus run examples/hybrid_tui/main.sal -- production --note=rel1
compiler/prototype/build/salus run examples/hybrid_tui/main.sal -- --no-tui

# 3. 3-엔진 전체 검증 (AST / MIR / LLVM 네이티브)
compiler/prototype/build/salus verify examples/hybrid_tui/hybrid_tui.salproj
```
