# P1a 정적 진단 동결 기준

> **언어**: [English](README.md) | **한국어**

P1a에 들어가기 전에 소유권·단위·PHI·좌표계 위반의 최소 묶음을 고정한다. 2026-11-24에 시제품 `4b227a9b4ae08bdeb69c522213cf9428f965e97f`의 기존 진단 카탈로그에서 네 사례를 선정했다. [동결 매니페스트](p1a-baseline.json)에는 입력 UTF-8 바이트와 경로를 치환하기 전의 정확한 stderr 스냅샷 각각의 SHA-256을 기록했다. 원본 파일과 기대 출력은 카탈로그가 소유한다. [P1a 완료 조건](../../docs/08-roadmap.ko.md#831-트랙-l의-단계) · [시험 세트 고정](../../docs/08-roadmap.ko.md#833-관문) · [진단 카탈로그](../prototype/test_diagnostics_catalog.py)

| 사례 | 소스와 명세에서 구한 진단과 위치 | 검사를 통과하는 수정 예 |
|---|---|---|
| `E_UNIT-different-dimension` | 질량 `mg`와 시간 `s`의 덧셈은 차원이 다르다. 연산자 `+`의 시작 3:17에 `E_UNIT`을 기대한다. | 시간에 해당하는 질량을 더하려는 예에서는 명시한 합성 변화율을 사용해 `1.0[mg] + (2.0[s] * 3.0[mg/s])`로 적는다. 실제 변화율은 문제에서 별도로 정해야 한다. |
| `E_SPACE-distance-frames` | LPS 수신자의 거리 메서드에 RAS 점 `b`를 넘긴다. 다른 좌표계인 인자의 시작 3:134에 `E_SPACE`를 기대한다. | `a.distance(Affine::<Ras,Lps>::flip_xy() * b)`처럼 원본 RAS 점을 LPS로 변환한다. |
| `E_PHI-println` | 합성 식별자를 담은 `Phi<str>`를 평문 출력에 넘긴다. 차단할 인자 `id`의 시작 3:41에 `E_PHI`를 기대한다. | 상태만 알리려면 `io::println("received")`로 출력에서 보호 값을 제외한다. |
| `E_MOVE-use-after-move` | 값을 소비하는 `take(g)`가 두 번 있다. 두 번째 호출 인자 `g`의 시작 4:53에 `E_MOVE`를 기대한다. | 두 번 처리해야 한다면 두 번째 호출에 새로 소유한 `G { label: "b" }`를 넘긴다. 이동한 값을 다시 사용하지 않는다. |

진단 ID는 위반 규칙으로 정했고 위치는 선택한 토큰의 1기준 행·열을 소스에서 셌다. 시제품 CLI는 시작 위치만 출력하므로 끝 위치는 고정하지 않는다. 수정 예는 각각 계산 의도, 좌표 변환 방향, 보호 경계 또는 소유권 규칙에서 도출했다. 시제품의 실제 영문 설명은 기존 카탈로그의 별도 스냅샷과 비교한다. 이동 진단의 현재 메시지는 이동한 변수 이름을 알려 주며, 수정 예는 이 목록이 제공한다. [진단 ID와 구현 범위](../../spec/diagnostics.md)

```sh
python3 -IB tests/prototype/test_diagnostics_catalog.py DiagnosticsCatalog.test_p1a_ui_baseline
shasum -a 256 tests/ui/p1a-baseline.json
```

macOS arm64에서 위 명령으로 원본 네 개의 `salus check` 종료 코드 1, 빈 stdout과 정확한 stderr 및 수정본 네 개의 무출력 종료 0을 대조했다. 기본 시제품 시험도 같은 메서드를 실행한다. 비교기는 임시 파일만 쓰고 스냅샷을 다시 생성하지 않는다. 별도 임시 복사본에서 입력 숫자와 기대 설명을 각각 바꿨을 때 두 해시 불일치를 모두 검출했다. 매니페스트 SHA-256은 `bc265908d82ee29052ffd058882a3bef1c3ceb938d5a3beb1514d0fc0333242d`다.

`E_BORROW`·`E_LIFETIME`, `Phi::map`의 효과, Voxel 좌표계와 문서의 2차 대여 예제는 별도 단계의 기대값이다. 동결 당시 `p0-integer-unit.sal`은 `i32[ms]`에서 구문 오류를 냈다(지금의 진단은 아래 표에 있다). 변환 방향이 어긋났을 때 자기 좌표계 변환을 잘못 제안하는 별도 카탈로그 사례도 있다. 이 관측들을 위 네 통제의 충족으로 집계하지 않는다. [문서 진단 표지](../../tools/doccheck/README.md) · [소형 의미론 모델의 범위](../../review/p1a-semantics/README.md) · [시제품 범위와 기술 이상](../../spec/p0-hazards.ko.md#검증-id-읽기)

`kcenon`은 별도 사전 검토에서 각 기대 규칙, 위치와 수정안을 대조한 뒤 P1a 전 최소 묶음의 판과 해시를 승인 기록에 남긴다. 이후 입력이나 스냅샷을 바꿀 때는 차이와 근거를 확인하고 같은 절차로 새 판을 기록한다. 2026-11-24 위임 판정에서 이 매니페스트와 카탈로그의 판·해시를 동결하고 P1a 착수를 승인했다. [동결과 P1a 착수 판정](../../docs/prereg/p1a-entry.md)

`p0-forbidden-unit.sal`은 HZ-P0-10 실행 검수에 등록되어 있다. **5행 18열**의 `cc`를 `E_UNIT`으로 거부하고 `mL`을 제안한다. 경로와 행·열, 안내를 그대로 대조한다. [위해 통제 시험](../../spec/p0-hazards.ko.md#검증-id-읽기)

## 동결 뒤에 등록한 P0 위해 통제 원본

위 네 사례의 동결 매니페스트와 별개로, P0 위해 통제의 실행 검수(`tools/verify.py --hazard ID`)가 이 폴더의 원본을 읽는다. 2026-11-26 `f8a1582`의 시제품에서 `salus check`가 내는 첫 진단은 다음과 같다. 각 통제의 판정 범위는 [P0 위해 대장](../../spec/p0-hazards.md)이 정한다.

| 원본 | 위해 통제 | 진단 |
|---|---|---|
| `p0-unused-result.sal` | HZ-P0-09 | 6:5 `E_TYPE` 처리하지 않은 `Result` |
| `p0-unused-owned-future.sal` | HZ-P0-09 | 4:5 `E_TYPE` 기다리지 않은 소유 퓨처 |
| `p0-unused-async-call.sal` | HZ-P0-09 | 6:5 `E_TYPE` 기다리지 않은 비동기 호출 |
| `p0-forbidden-unit.sal` | HZ-P0-10 | 5:18 `E_UNIT` 금지 약어 `cc`, `mL` 제안 |
| `p0-range-of.sal` | HZ-P0-11 | 3:46 `E_TYPE` 범위 `0..350` 밖의 상수 |
| `p0-f32-range-of.sal` | HZ-P0-11 | 3:32 `E_TYPE` 범위 `0..=100` 밖의 `f32` 상수 |
| `p0-integer-unit.sal` | HZ-P0-12 | 5:13 `E_UNIT` 나머지를 잃을 수 있는 정수 환산 |
