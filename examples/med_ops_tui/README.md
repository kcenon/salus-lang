# `med.ops` 격리 영상·경보 조정 대시보드 TUI (`med_ops_tui`)

[ADR-011 (TUI 아키텍처)](../../docs/tui-architecture.md) Phase 1(Tier 0)의 첫 번째 예제로, 컴파일러 수정 없이 **순수 Salus 결정적 UI 상태 머신**과 **ANSI 프레임 렌더러**를 분리해 구성한 라인-드리븐 TUI입니다.

## 실행 화면

![med_ops_tui 실행 화면](../../docs/images/tui/med_ops_tui.svg)

## 안전·UI 설계 포인트

- **PHI 경계**: 환자 원문은 `Phi<str>`에 격리되고 화면·감사 로그에는 대리 식별자(`IMG-ACC-101`, `ORD-ACC-101`)만 표시합니다.
- **위해 과업 확인 게이트**: `a`(배정) 입력 시 즉시 반영하지 않고 `CONFIRM_ASSIGN` 단계에서 좌우 식별자를 나란히 보여 준 뒤 `y`/`n` 확인을 받습니다.
- **와일드카드 금지**: `a *`, `release *` 같은 일괄 처리는 즉시 `WILDCARD_FORBIDDEN`으로 거부합니다.
- **유휴 세션 잠금**: `idle` 입력 시 즉시 `LOCKED` 모드로 전환해 모든 영상·오더 식별자를 숨깁니다.
- **색상 단독 의존 금지**: ANSI SGR 색상 코드와 함께 `[OK ASSIGNED]`·`[WARN QUARANTINE]`·`[CONFIRM y/n]`·`[LOCKED]` 텍스트 표지를 항상 병기합니다.

## 구성 파일

- `med_ops_tui.salproj` / `med_ops_tui.requirements.txt` — 프로젝트 및 추적 요구사항(`REQ-MOPS-001`~`003`)
- `tui/model.sal` — 결정적 UI 상태 머신, `Phi<str>` 마스킹, 확인 게이트, 유휴 잠금
- `tui/render.sal` — 선형 `Bytes` 기반 ANSI SGR + 텍스트 배지 프레임 렌더러
- `main.sal` — `io::read_line()` 대화형 명령 루프 진입점 및 4개 단위 테스트

## 실행 및 검증

```sh
# 1. 대화형 명령 스트림으로 TUI 실행
printf 'a\ny\nidle\nunlock\nq\n' | compiler/prototype/build/salus run examples/med_ops_tui/main.sal

# 2. 3엔진 전체 검증 (AST / MIR / LLVM 네이티브)
compiler/prototype/build/salus verify examples/med_ops_tui/med_ops_tui.salproj
```
