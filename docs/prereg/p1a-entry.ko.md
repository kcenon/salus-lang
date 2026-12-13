# P1a 착수 판정

> **언어**: [English](p1a-entry.md) | **한국어**

2026-11-24에 `kcenon`이 위임한 자동 판정으로 최소 UI 진단 세트를 먼저 동결한 뒤 **P1a 착수를 승인한다.** 로컬 `main`의 P0 완료판 `3c3e3046ca6053e00d0406f1315c3a2f949939eb`과 이 변경의 선행 연구·모델 조합 시험을 함께 검토했다. 별도 Sol 사전 검토에서 모델 범위·원문·동결할 진단을 확인했다. 승인 범위는 §8.3.1의 P1a 착수다. [P0 완료 판정](p0-completion.md) · [P1a 내용](../08-roadmap.ko.md#85-p1a의-핵심-난제-대여-검사기)

| 착수 전에 확인할 항목 | 판정과 실행 근거 |
|---|---|
| P0 완료 | 위임된 1차 위해 검토, EBNF 동결과 P0 완료를 `3c3e304`에 기록했다. [P0 순서와 해시](p0-completion.md) |
| §8.5 지정 모델과 반례 | MVP의 소유 캡처·즉시 await, 게이트웨이 지역 대여, 뷰어 콜백과 내부 가변성, 병렬 대여의 부모 폐기·누수, `Phi::map`의 외부 변경·동적 싱크 항을 대조했다. 모델 회귀 20/20, 초기 소유·인자 합성 32건과 추가 지역 대여·await·종료 48건, 순수성 호출 후보 32건이 통과했다. 실제 시제품이 지원하는 공통 항 5/5의 판정과 관측도 일치했다. [모델과 재현](../../review/p1a-semantics/README.md) |
| 결정별 선행 연구와 UCUM | 02·03의 소유·대여, 비동기 프레임, 지역/병렬 태스크, 해제·취소, `Phi::map` 효과 제한을 지정 원문에 대조했다. §8.11의 UCUM은 M1이 사용하는 고정 2.2 원문과 확인했다. [의미론 결정별 근거](../../review/p1a-semantics/prior-work.md) · [UCUM 원문과 Salus 선택](m1-unit-oracle.ko.md#p1a-전-ucum-원문-대조) |
| 최소 진단 세트 | 단위·좌표계·PHI·소유권 네 위반과 수정 예를 실제 `salus check`로 다시 확인했다. 네 거부의 ID·시작 위치·stderr와 네 수정본 성공이 모두 일치했다. 아래의 매니페스트와 카탈로그 원본을 P1a 기준으로 동결한다. [시험과 수정 예](../../tests/ui/README.md) |

`tests/ui/p1a-baseline.json`과 동결한 카탈로그 원본의 판은 `ab6d94834abebaf11eb3e78dcdc78a9df151aef9`다. 실행 시점의 두 파일을 다음 SHA-256으로 고정한다.

| 파일 | SHA-256 |
|---|---|
| `tests/ui/p1a-baseline.json` | `bc265908d82ee29052ffd058882a3bef1c3ceb938d5a3beb1514d0fc0333242d` |
| `tests/prototype/test_diagnostics_catalog.py` | `71c5635051bbb80529a4bc77163e33abd0b7bc76809e69b6abea52ad3148335e` |

매니페스트는 선택된 네 원문의 바이트와 stderr 기대값을 각각 고정한다. 수정 예와 매니페스트는 §8.3.3에 따라 근거를 남겨 새 판으로 바꿀 수 있다. 현재 체크의 시작 위치와 현 진단 문자열은 최소 기준이며 범위 밖의 시험의 기대값으로 확장하지 않는다.

렌더러 없는 뷰어 소스는 설계 구문을 통과했다. 기준 시제품의 `&Cell<i32>` 위치 4:20에는 `E_SYNTAX`가 남아 있다. §8.5의 표시 없는 실제 타입 검사와 새 대여·캡처·순수성 규칙의 공통 입력 대조는 **P1a부터** 수행한다. P1a 종료에는 동결된 UI 세트, 지원 단계의 문서 타입 검사 결과와 위해 2차 분석을 확인한다. 이 착수 범위에서 미해결 치명·높음 0건과 면제 0건이다. G1 발동·통과, P1a 구현·완료, 실제 참가자·제품 평가와 사람의 별도 판정은 포함하지 않는다. [시제품의 현재 경계](../../review/p1a-semantics/README.md) · [후속 관문](../08-roadmap.ko.md#833-관문)

## 재현

```sh
python3 -IB -m unittest discover -s review/p1a-semantics
python3 -IB review/p1a-semantics/compare.py --salus compiler/prototype/build/salus
python3 -IB tests/prototype/test_diagnostics_catalog.py DiagnosticsCatalog.test_p1a_ui_baseline
```

동결 판의 파일을 별도로 꺼내 위의 두 해시를 확인하고 현재 컴파일러로 동일한 네 거부와 네 수정을 재현할 수 있다. 현재 카탈로그는 새 MIR 대표 사례도 검사한다.

```sh
(
    set -e
    freeze_dir=$(mktemp -d)
    trap 'rm -r "$freeze_dir"' EXIT
    git archive ab6d94834abebaf11eb3e78dcdc78a9df151aef9 \
        tests/ui/p1a-baseline.json tests/prototype/test_diagnostics_catalog.py |
        tar -x -C "$freeze_dir"
    shasum -a 256 "$freeze_dir/tests/ui/p1a-baseline.json" \
        "$freeze_dir/tests/prototype/test_diagnostics_catalog.py"
    python3 -IB "$freeze_dir/tests/prototype/test_diagnostics_catalog.py" \
        "$PWD/compiler/prototype/build/salus" DiagnosticsCatalog.test_p1a_ui_baseline
)
```
