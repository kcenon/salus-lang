# `med.ops` 격리 영상·경보 조정 대시보드 TUI (`med_ops_tui`)

> **언어**: [English](README.md) | **한국어**

[ADR-011 (TUI 아키텍처)](../../docs/tui-architecture.ko.md) 기반의 `med.ops` 격리 영상·경보 조정 풀스크린 TUI입니다. **순수 Salus 결정적 UI 상태 머신**과 **고정 레이아웃 2D ANSI 프레임 렌더러**를 분리해, 대화형 TTY(`tui_app.sal`)에서는 대체 화면과 단일 키 입력으로 화면을 제자리에서 갱신하고, 비-TTY(`main.sal`)에서는 3개 실행 엔진 간 실행 결과 일치(equivalence)를 검증합니다.

## 실행 화면 (실제 TTY 풀스크린)

![med_ops_tui 실행 화면](../../docs/images/tui/med_ops_tui.svg)

## 안전·UI 설계 포인트

- **PHI 경계**: 환자 원문은 PHI 보호 값(`Phi<str>`)에 격리되며, 화면과 감사 로그에는 대체 식별자(`IMG-ACC-101`, `ORD-ACC-101`)만 표시합니다.
- **좌우 대조 확인 단계(확인 게이트)**: `a`(배정) 입력 시 즉시 반영하지 않고 `CONFIRM_ASSIGN` 단계에서 좌우 식별자를 나란히 보여 준 뒤 `y`/`n`으로 명시적 확인을 받습니다.
- **와일드카드 금지**: `a *`, `release *` 같은 일괄 처리는 즉시 `WILDCARD_FORBIDDEN`으로 거부합니다.
- **유휴 세션 잠금**: `idle` 입력 시 즉시 `LOCKED` 모드로 전환해 모든 영상·오더 식별자를 숨깁니다.
- **색상 단독 의존 금지**: ANSI SGR 색상 코드와 함께 `[OK ASSIGNED]`·`[WARN QUARANTINE]`·`[CONFIRM y/n]`·`[LOCKED]` 텍스트 배지(badge)를 항상 병기합니다.

## 구성 파일

- `med_ops_tui.salproj` / `med_ops_tui.requirements.txt` — 프로젝트 설정 및 추적 요구사항(`REQ-MOPS-001`~`003`)
- `tui/model.sal` — 결정적 UI 상태 머신, `Phi<str>` 마스킹, 확인 게이트, 유휴 잠금
- `tui/render.sal` — 선형 `Bytes` 기반 고정 레이아웃 2D 풀스크린 ANSI 프레임 렌더러
- `tui_app.sal` — `term::*` 기반 실시간 풀스크린 TTY 진입점(대체 화면, 단일 키 입력, 제자리 갱신)
- `main.sal` — 비-TTY 자동 검증용 명령 루프 진입점 및 4개 단위 테스트

## 실행 및 검증

```sh
# 1. 실제 터미널에서 풀스크린 인터랙티브 TUI 실행 (Up/Down/j/k/a/y/n/l/u/q)
compiler/prototype/build/salus run --engine mir examples/med_ops_tui/tui_app.sal

# 2. 비-TTY 파이프 명령 스트림 실행
printf 'a\ny\nidle\nunlock\nq\n' | compiler/prototype/build/salus run examples/med_ops_tui/main.sal

# 3. 3엔진 전체 검증 (AST / MIR / LLVM 네이티브)
compiler/prototype/build/salus verify examples/med_ops_tui/med_ops_tui.salproj
```
