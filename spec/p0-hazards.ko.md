# P0 언어·라이브러리 위해 분석 1차

> **언어**: [English](p0-hazards.md) | **한국어**

이 표는 문법 동결 전에 검토한 오용과 통제의 기술 기록이다. 위해는 해당 오용이 사용자나 후속 시스템에 미칠 수 있는 결과다. 시제품에서 관찰한 범위와 다음 단계에서 확인할 동작을 검증 ID로 추적한다. [분석 범위와 검토자 역할](../docs/08-roadmap.ko.md#언어라이브러리-위해-분석)

| ID | 기능 | 오용·오해 | 가능한 위해 | 통제 | 검증 ID |
|---|---|---|---|---|---|
| HZ-P0-01 | 단위가 붙은 산술 | 질량과 시간을 더해 비율을 얻으려 한다. | 차원이 틀린 값이 후속 계산에 전달된다. | 다른 차원의 덧셈·복합 대입을 거부하고 질량을 시간으로 나눈 결과의 단위를 보존한다. | `CL-03`, `case:unit`, `case:mutable-unit`, `case:unit-fixed` |
| HZ-P0-02 | 공간 좌표계 | RAS와 LPS 좌표의 숫자를 같은 축에서 읽는다. | 같은 지점의 거리가 다르게 계산되거나 표시 위치가 뒤바뀐다. | 서로 다른 좌표계의 직접 연산을 거부한다. 예제의 축 변환 뒤에는 같은 지점 간 거리가 0 mm가 되어야 한다. | `CL-11`, `case:frame`, `case:frame-fixed` |
| HZ-P0-03 | 보호 값의 보간·로그 | 문자열 보간을 거치면 보호된 식별자를 일반 로그에 쓸 수 있다고 생각한다. | 식별자가 로그나 오류 출력에 노출된다. | 보호 값이 로그로 흐르는 식을 거부한다. 오류와 수정 후 출력에서 합성 식별자의 노출도 검사한다. | `CL-04`, `case:phi`, `case:phi-fixed` |
| HZ-P0-04 | 부호 있는 정수 | 범위를 벗어난 상수나 덧셈 결과가 작은 값으로 돌아간다고 가정한다. | 누적량이나 카운터가 정상 범위처럼 읽힌다. | 지원하는 부호 있는·없는 정수 폭 전반에서 범위 밖 리터럴을 거부하고 실행 중 덧셈 오버플로에서 멈춘다. | `CL-06`, `case:literal-range`, `case:overflow-add`, `case:integer-context` |
| HZ-P0-05 | `match`의 전수 분기 | 빠진 정수 구간, 열거형 변형이나 문자열을 기존 분기가 모두 처리한다고 여긴다. | 보류해야 할 상태를 처리하거나 후속 작업을 누락한다. | 가드와 기본 분기를 고려해 미처리 값을 진단한다. 완전한 분기의 실행 결과도 대조한다. | `CL-19`, `case:match-gap`, `case:enum-gap`, `case:string-pattern-gap`, `case:match-queue` |
| HZ-P0-06 | 패닉과 소멸 | 실패한 호출에서 가드가 남거나 호출자 자원이 먼저 해제된다고 가정한다. | 후속 처리가 잠금을 기다리거나 자원을 두 번 반납한다. | 중첩된 가드를 역순으로 한 번씩 해제한다. 피호출 함수 패닉 뒤에는 호출자의 다음 문장을 건너뛴다. | `tests/run/p0-panic-cleanup.sal`, `case:drop-normal`, `case:unwind-assert`, `case:panic-cleanup` |
| HZ-P0-07 | 배열 첨자 | 길이와 같은 첨자를 마지막 원소로 사용한다. | 다른 샘플을 읽거나 범위 밖의 값을 후속 단계에 넘긴다. | 유효한 양 끝 원소를 읽고, 범위 밖 접근은 그 지점에서 중단한다. | `CL-05`, `case:array-read`, `case:out-of-bounds` |
| HZ-P0-08 | 실수 `min`·`max` | NaN을 한계값으로 잘라 정상 수치로 쓴다. | 유효하지 않은 입력이 상한이나 하한으로 표시된다. | 어느 피연산자가 NaN이든 NaN을 전파한다. 유한한 두 값도 함께 비교한다. | `case:nan-min-max`, `tests/run/p0-nan-min-max.sal` |
| HZ-P0-09 | `Result`와 퓨처 | 함수 호출문만 쓰면 반환된 오류나 미완료 작업도 처리된다고 생각한다. | 실패가 처리된 것처럼 다음 단계가 진행된다. | 사용하지 않은 결과를 정적으로 거부하고 의도적인 버림에는 명시적 표기를 요구한다. | `CL-08`, `case:explicit-discard`, `case:unused-result`, `case:unused-owned-future`, `case:unused-async-call`, `tests/run/p0-explicit-discard.sal`, `tests/ui/p0-unused-result.sal`, `tests/ui/p0-unused-owned-future.sal`, `tests/ui/p0-unused-async-call.sal` |
| HZ-P0-10 | 단위 별칭 | 임의의 약어를 정규 단위와 바꿔 쓸 수 있다고 생각한다. | 입력 의도와 다른 단위의 양이 저장된다. | 허용한 `mcg`는 `ug`와 같은 값으로 읽고, 금지한 부피 약어 `cc`는 거부하며 `mL`를 제시한다. | `case:unit-alias`, `case:forbidden-unit`, `tests/run/p0-unit-alias.sal`, `tests/ui/p0-forbidden-unit.sal` |
| HZ-P0-11 | 범위 타입 | 기본 숫자 타입에 들어가는 값이면 도메인의 경계 밖에서도 생성될 것으로 예상한다. | 허용 범위 밖의 값이 유효한 값으로 전달된다. | 범위 타입 생성 시 선언한 경계로 값을 검사한다. 정수와 binary32의 포함 상한·제외 상한 및 상수 생성 거부를 대조한다. | `CL-12`, `case:range-boundaries`, `case:range-constant`, `case:f32-range-boundaries`, `case:f32-range-constant`, `tests/run/p0-range-boundaries.sal`, `tests/ui/p0-range-of.sal`, `tests/run/p0-f32-range-boundaries.sal`, `tests/ui/p0-f32-range-of.sal` |
| HZ-P0-12 | 정수 단위 환산 | 1500 ms를 정수 초로 바꿀 때 나머지가 그대로 보존된다고 생각한다. | 정수 나눗셈이 시간을 조용히 줄인다. | 큰 단위로 나누는 정수 `as`를 거부한다. 호출자가 검사 환산이나 반올림 방식을 선택한다. | `case:integer-unit-loss`, `tests/ui/p0-integer-unit.sal` |
| HZ-P0-13 | 옵셔널 체인 `?.` | 중간 값이 없어도 뒤에 붙은 첨자의 인자는 평가될 것으로 생각한다. | 건너뛰어야 할 부작용이 실행되거나 필요한 처리가 생략된다. | `None`에서는 이어지는 후위 연산 전체를 건너뛴다. `Some`에서는 같은 경로에서 실제 값을 읽는다. | `tests/run/p0-optional-chain.sal`, `case:optional-chain` |
| HZ-P0-14 | 단위 표시와 입력 | 단위 없는 숫자나 자릿수가 달라진 표시를 그대로 받아들인다. | 사용자가 값의 크기나 측정 정밀도를 다르게 읽는다. | 표시·입력 API의 단위·정밀도 정책과 입력 거부를 검증한다. 실제 화면은 사용적합성 검토에서 확인한다. | `CL-23`, `case:units-display-entry`, `tests/run/p0-units-display-entry.sal` |
| HZ-P0-15 | `reveal`과 감사 | 감사 쓰기 실패를 일반 처리 성공으로 보거나 모든 수신을 버린다. | 미기록 열람·조치가 일어나거나 영상 원본이 사라진다. | 일반 열람과 환자 연결 변경을 차단한다. 이때 영상은 격리에 보존하고 보류 감사와 경보를 남긴다. 응급 경로는 제품이 켠 경우에 한해 별도의 역할·사유·보류 감사·시간 제한을 적용한다. | `CL-10`, `CL-28`, `CL-55`, `case:audit-fail-closed`, `tests/run/p0-audit-fail-closed.sal` |
| HZ-P0-16 | 네트워크 대기 | 메시지 일부만 받은 연결을 기한 없이 기다린다. | 수신 자원이 점유되어 뒤의 메시지 처리가 늦어진다. | 연결·쓰기·수신 도중 읽기·유휴 연결 각각에 대해 기한과 상한을 검증한다. | `CL-09`, `case:net-bounded-timeouts`, `tests/run/p0-net-bounded-timeouts.sal` |
| HZ-P0-17 | 수신 파싱과 ACK | 식별 필드가 빠진 메시지에 성공 ACK를 반환한다. | 발신자가 전송을 끝내고 수신 측에는 사용할 기록이 남지 않는다. | 필수 식별·오더 필드 누락에 AE를 반환하는지 프로토콜 경계에서 확인한다. | `CL-21`, `case:hl7-required-fields-ack`, `tests/run/p0-hl7-required-fields-ack.sal` |
| HZ-P0-18 | 보관 저널과 재시작 | 보관 완료 직후 중단된 등록 작업이 재시작에서 저절로 복원된다고 여긴다. | 수신한 영상이 후속 등록에서 누락된다. | 승인한 인스턴스와 후속 작업을 내구성 있는 상태에 연결하고, 커밋 단계 사이에서 재시작해 복구한다. | `CL-29`, `case:journal-restart`, `tests/run/p0-journal-restart.sal` |
| HZ-P0-19 | 오더 변경과 외부 효과 | 오더·환자 변경 뒤 옛 결정으로 착수하거나, 송신 뒤의 응답 유실을 반영 실패로 기록한다. | 같은 검사가 두 연결에 반영되거나 이전 오더에 계속 연결된다. | 착수 때 의존한 판을 확인한다. 성공·실패·불확실을 나눠 기록한다. 이미 반영됐거나 반영됐을 수 있는 상충 연결은 정정 과업에 남긴다. 자동 정정은 환자가 같거나 A40이 같은 사람임을 확정한 경우에 한한다. | `CL-28`, `CL-30`, `CL-53`, `case:order-version-effects`, `tests/run/p0-order-version-effects.sal` |
| HZ-P0-20 | 관대한 파싱 | HL7의 비표준 입력을 설정 없이 받고, 경고를 남긴 DICOM을 즉시 표시·측정에 사용한다. | 식별이나 측정에 불충분한 값으로 대조 또는 판독한다. | HL7은 인터페이스가 허용한 편차만 경고와 함께 받는다. DICOM은 데이터세트를 해석할 수 없으면 거부하고, 해석 가능한 편차를 기록해 보존한 뒤 사용 시에는 엄격하게 검증한다. 두 경로에서 디코딩 오류를 조용히 대체하지 않는다. | `CL-50`, `CL-51`, `CL-56`, `case:hl7-lenient-profile`, `tests/run/p0-hl7-lenient-profile.sal` |
| HZ-P0-21 | 멱등 보관과 원본 식별 | 같은 SOP Instance UID만으로 기존 객체를 이번 보관본으로 간주한다. | 다른 영상이 덮이거나 격리 원본이 삭제되고 FHIR이 다른 객체를 가리킨다. | 수신에서 내용이 다르면 따로 격리한다. 본 보관소는 같은 UID에서 내용 해시도 같을 때만 성공으로 보며 내용이 다르면 기존 객체를 보존한다. 다른 객체의 보관은 원본을 지우거나 그 객체로 등록할 근거가 되지 않는다. | `CL-29`, `CL-30`, `case:idempotent-archive`, `tests/run/p0-idempotent-archive.sal` |
| HZ-P0-22 | 검사 반영 기록과 정정 과업 잠금 | 이전 쓰기가 반영됐을 수 있다는 기록을 새 시도로 덮거나, 열린 정정과 별개로 같은 검사의 새 연결을 착수한다. | 뒤늦은 요청을 놓치고 다른 환자에 연결하거나 정정을 잘못 닫는다. | 착수는 가능한 상태를 더하고 기존 상태를 보존한다. 정정 중에는 그 과업의 결정에 따르는 새 착수만 허용한다. 열린 과업의 검사 반영 기록은 지우지 않으며, 묶인 작업이 기다리는 동안 검사 오더의 만료를 적용하지 않는다. | `CL-28`, `CL-30`, `case:correction-task-lock`, `tests/run/p0-correction-task-lock.sal` |
| HZ-P0-23 | 보관 속성 강제 | 권한 있는 사람이 헤더의 환자와 다른 환자로 배정해도 원래 환자·오더 속성으로 저장하거나 강제 전 내용의 해시를 사용한다. | 영상 헤더와 결정이 어긋나고 재시도나 정정에서 잘못된 보관본을 확인한다. | 본 보관소에 처음 쓸 때 속성을 결정에 맞추고 원래 값은 Original Attributes Sequence에 남긴다. 강제 뒤의 해시를 비교한다. 방법이 정해지지 않았으면 검토용 내보내기로 보내고 이미 보관한 영상은 다시 강제하지 않는다. | `CL-78`, `case:archive-coercion`, `tests/run/p0-archive-coercion.sal` |

## 2026-11-24 P0 범위 대조

기준판 `c0e60c2`의 분석표를 §8.6의 언어와 라이브러리 항목에 대조했다. 단위·공간·PHI는 HZ-P0-01~03, 나머지 언어 기능은 04~13, 단위 표시·입력은 14, 감사 장애는 15, 기한과 ACK는 16~17, 저널·재시작은 18, 다시 결정과 외부 효과 결과는 19에 연결했다. 관대한 파싱·멱등 보관·정정 잠금·보관 속성 강제를 별도 행 20~23으로 추가했다. [로드맵의 분석 범위](../docs/08-roadmap.ko.md#언어라이브러리-위해-분석)

| 통제 | 근거와 후속 대조 |
|---|---|
| 20 | HL7은 같은 편차를 프로파일 허용/미허용으로 나눠 경고/거부를 비교한다. DICOM은 지원 파일의 VR 불일치가 기록에 남는지, 파싱할 수 없는 데이터세트는 거부되는지, 보존된 파일도 엄격한 사용 조건을 통과해야 하는지 대조한다. 전송·UID·저장 실패의 거부 조건은 별개다. [HL7 적합성](../docs/05-network-hl7.ko.md#52-hl7-v2) · [DICOM 보관과 사용](../docs/06-pacs-3d.ko.md#미니-pacsscp) |
| 21 | 기존 C-STORE 회귀를 다시 실행했다. AST·MIR·네이티브에서 두 전송 구문을 사용해 같은 UID·내용을 성공으로, 픽셀만 바꾼 같은 UID를 상태 `0xC211`로 처리하고 기존 파일 바이트가 보존되는지 검사한다. 이 시험은 로컬 시제품 보관에 한한다. G3b에서는 별도 수신 격리, 본 보관소의 덮어쓰기 금지, 원본 계보와 FHIR 조치를 대조한다. [C-STORE 재전송 시험](../tests/dicom/test_store.py) · [전이표 R-20·R-23·R-26·R-29](gateway-transitions.ko.md#5-고정한-반례와-기대-결과) |
| 22 | 전이 모델에 기록된 여러 가능한 상태, 같은 검사에서 새 작업이 기다리는 규칙 및 외부 객체 충돌을 검토했다. G3b에서는 이전 요청이 늦게 도착해도 기존 가능성이 기록에 남는지, 열린 과업에서 다른 결정이 착수하지 않는지, 과업에 묶인 오더가 만료되지 않고 검사 반영 기록이 삭제되지 않는지 대조한다. 과업이 닫힌 뒤에는 제품 보존 조건에 따라 삭제 가능 여부를 확인한다. 모델은 실제 DB의 격리와 경과 시간에 따른 보존 규칙을 입증하지 않는다. [워크플로 설계](../docs/05-network-hl7.ko.md#58-영상-게이트웨이의-작업-저널과-오더-변경v1) · [전이표 R-01·P-2·P-4](gateway-transitions.ko.md) |
| 23 | R-19는 수신 헤더와 배정 대상이 다른 시험과 변환 정책 미정 경로의 기대값을 준다. R-20의 모델은 다른 내용과 늦은 요청의 충돌을 추상 비교한다. G3b ③·⑤에서는 실제 보관본의 환자·오더 속성, 원래 속성, 강제 후 해시, 검토용 내보내기와 기존 보관본을 다시 쓰지 않는 동작을 확인한다. 변환 필드와 PACS 상호운용은 P3b 원문·기관 설정 확인 뒤에 검증한다. [전이표 R-19·R-20](gateway-transitions.ko.md#5-고정한-반례와-기대-결과) · [원문 확인 시점](../docs/08-roadmap.ko.md#원문-확인) |

같은 기준판의 시제품으로 `kcenon/dcmtk-docker`의 고정 리비전 `3ff75935d622039c0317ffb44fdd7df96c10cfbd`를 사용해 공유 루프백 통신도 재실행했다. macOS arm64의 Colima VZ에서 두 Linux arm64 이미지를 사용했다. DCMTK 3.6.9와 AST·MIR·네이티브의 양방향 C-ECHO 6건, 두 VR 전송 구문의 양방향 C-STORE 12건이 모두 통과했다. DCMTK로 합성 보관본의 UID·전송 구문·위치·방향·치수·픽셀을 대조했다. 이 시험은 21의 재전송 충돌이나 23의 환자·오더 속성 강제를 실행하지 않는다. [고정 피어와 CI의 빌드 절차](../.github/workflows/prototype-units.yml) · [양방향 루프백 시험](../tests/dicom/test_dcmtk.sh) · [DICOM 시제품 범위](../docs/prereg/dicom-network.ko.md)

## 검증 ID 읽기

2026-11-20 기술 리허설에서 19개 통제 중 7개에 연결된 시제품 사례 19개가 통과했다. 나머지 12개는 이 표에서 설계 근거나 후속 시험에 연결되어 있다. 시험 소스 6개는 설계 문법으로 파싱했다.

2026-11-24 범위 대조 뒤 `python3 -IB tools/verify.py --json`에서 기본 사례 42/42, 위해 예제 구문 6/6을 재현했다. 통제 23개 중 HZ-P0-01~07은 연결된 사례가 통과했고, HZ-P0-08~23은 `design_only`다. 전이 모델 재생 시험 3/3과 C-STORE의 `StoreInterop.test_pynetdicom_as_scu_and_retries`도 재실행했다. 두 시험을 새 통제 전체의 구현 통과로 집계하지 않았다.

`case:` 뒤의 이름은 기본 검증 스크립트가 실제로 실행하는 사례다. `CL-`로 시작하는 ID는 설계의 적용 조건과 한계가 있는 주장 대장을 가리킨다. `tests/run` 파일은 실행할 동작, `tests/ui` 파일은 컴파일러가 거부할 소스를 담는다. 연결된 실행 사례가 없는 행은 보고서에 `design_only`로 남는다. [주장 대장](claims.ko.md) · [숫자·단위 설계](../docs/03-safety.ko.md) · [옵셔널 체인과 정수 환산 규칙](../docs/02-syntax.ko.md)

HZ-P0-10은 금지 약어에 대한 교정과 허용 별칭의 성공을 함께 요구한다. 0.27.0 시제품은 `cc`를 알 수 없는 단위로 처리하고 `mcg`도 거부해 당시 이 통제는 설계 연결 상태였다. 현재 `python3 -IB tools/verify.py --hazard HZ-P0-10`은 `mcg` 값의 정규 단위 대조와 **5:18** `cc`의 `E_UNIT` 및 `mL` 안내를 원래 두 시험에서 확인한다. 이 통제를 등록했을 때 기본 검수 45/45와 위해 소스 문법 6/6을 통과했다. 당시 통제 23건 중 9건이 실행 검수를 통과했고 14건은 `design_only`였다. [허용 별칭 시험](../tests/run/p0-unit-alias.sal) · [금지 약어 시험](../tests/ui/p0-forbidden-unit.sal)

HZ-P0-09의 `python3 -IB tools/verify.py --hazard HZ-P0-09`는 명시 폐기 한 건과 암묵 폐기 거부 세 건을 확인한다. 명시 폐기에서는 동기 `Result` 호출이 실행되고 대여 없는 비동기 호출과 소유 퓨처는 본문을 실행하지 않은 채 소유값을 정리한다. 이 통제를 등록했을 때 기본 검수 49/49와 위해 소스 문법 10/10을 통과했다. 당시 통제 23건 중 10건이 실행 검수를 통과했고 13건은 `design_only`였다. [명시 폐기 사례](../tests/run/p0-explicit-discard.sal) · [범위와 실행 순서](../docs/prereg/p1a-doc-typecheck.ko.md#result와-퓨처의-명시-폐기)

HZ-P0-08은 동결된 원본을 변경하지 않고 실행한다. 두 피연산자 위치의 NaN 전파 네 경우와 유한값 선택 두 경우를 AST·MIR·네이티브에서 대조했다. `python3 -IB tools/verify.py --hazard HZ-P0-08`은 연결 사례를 통과했다. 이 통제를 등록했을 때 기본 검수 50/50와 위해 소스 문법 10/10을 통과했다. 당시 통제 23건 중 11건이 실행 검수를 통과했고 12건은 `design_only`였다. [동결 시험](../tests/run/p0-nan-min-max.sal) · [실행 범위](../docs/prereg/p1a-doc-typecheck.ko.md#f64의-nan과-경계-선택)

HZ-P0-12는 `python3 -IB tools/verify.py --hazard HZ-P0-12`에서 동결 원본의 **5:13** `E_UNIT`과 나머지 손실 가능 진단을 확인한다. 같은 차원과 원점의 정수 배율과 오버플로는 세 실행기에서 별도로 대조했다. 이 통제를 등록했을 때 기본 검수 51/51, 위해 소스 문법 10/10을 통과했다. 당시 통제 23건 중 12건이 실행 검수를 통과했고 11건은 `design_only`였다. [동결 원본](../tests/ui/p0-integer-unit.sal) · [정수 환산 근거](../docs/prereg/p1a-doc-typecheck.ko.md#손실-없는-i32-단위-환산)

HZ-P0-11은 정수 범위의 동적 생성과 상수 거부를 처음 등록했을 때 기본 검수 53/53, 위해 소스 문법 12/12를 통과했다. 현재 `python3 -IB tools/verify.py --hazard HZ-P0-11`은 정수와 binary32의 동적 경계·상수 거부 네 사례를 통과한다. 상수 `of`는 정수 사례의 **3:46**, binary32 사례의 **3:32**에서 `E_TYPE`을 낸다. 기본 검수는 55/55, 위해 소스 문법은 14/14다. 통제 23건 중 13건이 실행 검수를 통과했고 10건은 `design_only`다. [정수 실행](../tests/run/p0-range-boundaries.sal) · [binary32 실행](../tests/run/p0-f32-range-boundaries.sal) · [binary32 상수 거부](../tests/ui/p0-f32-range-of.sal) · [원문 대조](../docs/prereg/p1a-doc-typecheck.ko.md#binary32-기반-명목-범위-타입)

HZ-P0-16의 대상은 설계된 `std.net` API다. 시제품 태스크 타이머의 취소 관찰은 해당 API의 기한 검증과 별도로 기록한다.

HZ-P0-13은 `None`에서 첨자 인자의 단언이 실행되지 않고, `Some`에서 읽은 값이 7인지 실제 실행으로 확인한다. 이전 시험 소스는 두 번째 `read(Some(packet), true)`를 단언 안에서 호출해 **18행 22열**의 `packet` 이동이 `E_MOVE`였다. 등록한 시험은 그 호출만 단언 바로 앞 바인딩에서 평가한다. 체인, 입력과 기대값은 그대로다. [옵셔널 체인 시험](../tests/run/p0-optional-chain.sal#L11)

HZ-P0-17·HZ-P0-19와 HZ-P0-20의 HL7 인터페이스 프로파일 항목은 순수 Salus 픽스처(`stdlib/salus/hl7.sal`, `stdlib/salus/workflow.sal`)에 연결해 `python3 -IB tools/verify.py --hazard <ID>`로 AST·MIR·네이티브 세 실행기를 대조한다. HZ-P0-17은 `MSH-10`·`PID-3` 누락과 `ORM^O01`의 `ORC-2` 누락에 대한 `AE` 응답을, HZ-P0-19는 착수 시 의존 판 검사·`Delivered`/`Failed`/`Uncertain` 전이 분리·상충 보류 및 동일 환자/A40 자동 정정 제한을, HZ-P0-20은 설정된 HL7 편차 경고 대 엄격 거부 및 디코딩 오류의 조용한 대체 차단을 확인한다(DICOM Part 10 바이너리 파싱은 `tests/dicom/`에서 별도로 검증한다). 이 등록으로 기본 검수는 58/58, 위해 소스 문법은 17/17이며, 통제 23건 중 16건이 실행 검수를 통과하고 7건은 `design_only`다. [HL7 필수 필드 ACK](../tests/run/p0-hl7-required-fields-ack.sal) · [오더 판·외부 효과](../tests/run/p0-order-version-effects.sal) · [HL7 관대한 프로파일](../tests/run/p0-hl7-lenient-profile.sal)

`kcenon`이 프로젝트에서 누락된 오용, 위해에 이르는 경로와 통제의 충분성을 재현 자료 및 별도 사전 검토와 대조한다. 단위 표시·입력과 운영자 경계의 제품별 사용적합성은 실제 사용 맥락에서 평가한다. Sol의 별도 기술 사전 검토는 이 범위와 근거의 대조에 한한다. `kcenon`의 위임에 따라 프로젝트 위해 1차를 자동 검토하고 문법을 동결했다. [P0 완료 기록](../docs/prereg/p0-completion.ko.md) API가 구체화되는 P1a·P3·P3b에서 표를 다시 검토하고 제품 시나리오는 트랙 M3에서 다룬다. [단계와 관문](../docs/08-roadmap.ko.md#83-두-트랙-단계-관문)

저장소의 통제 하나를 검토하려면 `python3 -IB tools/verify.py --hazard HZ-P0-06 --json`으로 회귀 사례와 관련 파일을 확인한다. 개별 프로젝트에서는 `.salproj`의 `requirements`에 요구사항 목록 파일의 경로를 적는다. 소스의 `#[req]`는 요구사항 ID를 구현에, `#[risk_control]`은 위험 통제를 위해 ID에 연결한다. `salus verify`는 목록을 지정한 프로젝트에서 이 연결과 검증 함수를 확인한 뒤 테스트를 실행한다. [통제별 보고서 읽기](../docs/usage.ko.md#위해-통제-하나를-검증하기) · [배치 크기 예제](../examples/traceability.sal)

통제 문장을 구절로 나눠 실행하는 수용 시나리오는 `tests/acceptance/`에 있고, `python3 -B tools/acceptance.py`가 구절별 실행 근거와 "근거 없음"의 사유, 시나리오가 없는 통제를 보고한다. 구절과 시나리오의 대응은 각 `.feature` 파일의 기능 설명에 두고 이 표에는 옮기지 않는다. 표의 검증 ID 열은 `verify.py --hazard`가 읽는 연결이고, 시나리오는 그 집계에 들지 않는다. [수용 시나리오의 형식과 첫 시나리오](../docs/prereg/toolchain-quality.ko.md#수용-시나리오)
