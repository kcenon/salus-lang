# 중환자실 다중 베드 바이탈 모니터 대시보드 TUI (`icu_dashboard_tui`)

> **언어**: [English](README.md) | **한국어**

[ADR-011 (TUI 아키텍처)](../../docs/tui-architecture.ko.md) 기반의 중환자실(ICU) 다중 베드 바이탈 모니터 풀스크린 TUI입니다. 3개 베드의 활력징후 심각도(`CRITICAL`/`WARN`/`NORMAL`), 경보 확인 후 재발생 리셋, 한글(CJK) 표시 폭 계산, 그리고 고정 레이아웃 기반 화면 제자리 갱신(`tui_app.sal`)을 구현합니다.

## 실행 화면 (실제 TTY 풀스크린)

![icu_dashboard_tui 실행 화면](../../docs/images/tui/icu_dashboard_tui.svg)

## 안전·UI 설계 포인트

- **경보 재발생 보장 (`RC-ICU-REALARM`)**: 이미 확인(`ack`)된 베드라도 새로운 급성 악화(`worsen`)가 발생하면 `acked`를 `false`로 되돌려 미확인 위급 경보로 다시 알립니다.
- **한글(CJK) 표시 폭 계산**: `dash/layout.sal`의 `display_width()`는 UTF-8 바이트 수와 터미널 표시 칸 수(ASCII 1칸, 한글 2칸)를 구분해 계산합니다.
- **색상 + 텍스트 병기**: ANSI 색상 코드와 함께 `[CRIT]`·`[WARN]`·`[OK]` 및 `(NEW)`/`(ACK)` 텍스트 배지(badge)를 항상 출력합니다.

## 구성 파일

- `icu_dashboard_tui.salproj` / `icu_dashboard_tui.requirements.txt` — 프로젝트 설정 및 추적 요구사항(`REQ-ICU-001`~`003`)
- `dash/beds.sal` — 3베드 상태 모델, 심각도 판정, 확인/재경보 전이
- `dash/layout.sal` — UTF-8/CJK 표시 폭 계산, 고정 레이아웃 2D 풀스크린 ANSI 렌더러
- `tui_app.sal` — `term::*` 기반 실시간 풀스크린 TTY 진입점(단일 키 `1/2/3/a/w/q`)
- `main.sal` — 비-TTY 자동 검증용 명령 루프 진입점 및 3개 단위 테스트

## 실행 및 검증

```sh
# 1. 실제 터미널에서 풀스크린 인터랙티브 TUI 실행 (1/2/3, a, w, q)
compiler/prototype/build/salus run --engine mir examples/icu_dashboard_tui/tui_app.sal

# 2. 비-TTY 파이프 시뮬레이션 실행
printf 'ack\nworsen\nq\n' | compiler/prototype/build/salus run examples/icu_dashboard_tui/main.sal

# 3. 3엔진 전체 검증 (AST / MIR / LLVM 네이티브)
compiler/prototype/build/salus verify examples/icu_dashboard_tui/icu_dashboard_tui.salproj
```
