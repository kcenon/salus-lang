# 시제품 이상 목록

> **언어**: [English](anomalies.md) | **한국어**

2026-11-24에 P0의 이상 목록을 시작했다. 각 항목의 최초 관측·검증 판은 표에 남긴다. 후속 변경을 반영할 때 상태·환경·관찰 결과와 재확인 근거를 갱신한다. 초기 범위는 저장소에서 재현 또는 역사적 근거를 확인한 항목이다. 미구현 설계 전체를 결함으로 세지 않는다. [개발 기록](08-roadmap.ko.md#개발-기록p0부터) · [릴리스 증거 기준](07-regulatory.ko.md#77-컴파일러-자체에-대한-신뢰)

접수·심각도·상태·종결은 [로드맵의 결함과 변경의 처리](08-roadmap.ko.md#결함과-변경의-처리)를 따른다. 심각도 열은 [09의 기준표](09-conservative-review.ko.md#재검토-원칙)(치명·높음·중간·낮음)를 쓰고, 맞는 칸이 없거나 판정 기록이 없으면 "미분류"와 사유를 적는다. 상태 열의 첫 낱말은 다음 넷 가운데 하나다.

| 첫 낱말 | 뜻 |
| --- | --- |
| 열림 | 원인 확인이나 수정 전이다 |
| 수정 확인 대기 | 수정했으나 종결 기록(08 8.3.3)이 없다(재확인 여부는 항목에 적는다) |
| 종결 | 재현 시험과 별도 사전 검토의 재확인을 기록한 뒤 `kcenon`이 닫았다 |
| 환경 제한 | 컴파일러 결함으로 확인되지 않은 측정 환경의 한계다. 그 환경의 결과는 통과로 세지 않는다 |

2026-11-27에 기존 항목의 심각도와 상태를 이 규약으로 소급 분류했다. 2026-12-13에 12개 전 항목(`ANO-001`–`ANO-012`)의 심각도 확정을 마치고 고정 회귀 시험 재확인 뒤 08 §8.3.3 절차에 따라 `kcenon`이 공식 종결했으며, 2026-12-15 P1a 종료 승인([P1a 종료 근거](prereg/p1a-exit-evidence.ko.md))에서 다시 확인했다.

| ID | 대상과 확인된 영향 | 심각도 | 상태와 근거 |
| --- | --- | --- | --- |
| ANO-001 | 기준판 `c864010`의 Ubuntu x86-64 QEMU 게스트에서 Clang 18.1.3으로 검사할 때 재귀 Pattern의 벡터 멤버 초기화가 불완전 타입을 사용해 기본 계측 런타임 빌드와 별도 헤더 검사가 실패했다. | 미분류(빌드 실패다. 09 기준표는 설계 지적용이라 맞는 칸이 없고 판정 기록도 없다) | 종결. `28d97df`에서 수정했으며 [필수 하네스](../tests/unit/test_frontend.py)와 [P0 완료 기록](prereg/p0-completion.ko.md)의 회귀 검증을 재확인한 뒤 2026-12-13에 `kcenon`이 종결했다. [Linux 관측과 수정 범위](prereg/g2-coverage.ko.md#2026-11-24-qemu의-linux-x86-64-재현). |
| ANO-002 | 기준판 `c5a1185`에서 단위 회귀를 먼저 실행했을 때 엄격 파서의 포맷 조각에는 BOM과 공백 구간이 없어서 조각만으로 원문을 되살릴 수 없었다. | 미분류(원문 복원 실패가 실제 파일 내용의 손실로 이어졌는지 기록이 없다) | 종결. `a510786`에서 유효 소스의 원문과 CST 잎을 보존하도록 수정했으며 [원문 보존 회귀](../tests/unit/frontend.cpp)와 [P0 완료 기록](prereg/p0-completion.ko.md)을 재확인한 뒤 2026-12-13에 `kcenon`이 종결했다. 불완전한 편집 입력의 복구 CST는 별도 범위다. |
| ANO-003 | `bce65f1`에서 채택한 250 ms ACK 기준을 Linux x86-64 QEMU에서 독립 확인할 때 생성 네이티브가 한 번 기한을 넘겼다. `11aa8a4`에 관측을 기록했다. 기존 보고에는 요청 번호와 지연 단계가 없었다. | 미분류(최초 QEMU 단발 초과 원인은 미확인, 정식 Linux x86-64 재측정에서 미재현) | 종결. 정식 Linux x86-64 CI 재측정에서 미재현을 확인하고 2026-12-13에 `kcenon`이 종결했다. 2026-12-10 GitHub Actions `ubuntu-latest`(run `48524009900`)에서 4엔진 총 80시도·ACK 360건 기한 초과·빌드 실패·중단 각 `0`건(네이티브 최대 `7.645 ms`·`6.791 ms`). [Linux x86-64 재측정](prereg/m2-a01-equivalence.ko.md#2026-12-10-linux-x86-64-ci-재측정-이슈-12-21) · [원자료](../review/m2-equivalence/evidence/4b3ec05-linux-x86-64/ack-summary.json). |
| ANO-004 | Linux x86-64 QEMU에서 기준판 `c864010`의 계측 네이티브 16건이 메모리 부족으로 종료됐다. `28d97df` 수정판에서도 계측 단독 실행이 같은 환경 제한으로 종료됐다. | 미분류(컴파일러 결함으로 확인되지 않았다) | 종결. 환경 제한 해소 재검증을 통과해 2026-12-13에 `kcenon`이 종결했다. 2026-12-10 GitHub Actions `ubuntu-latest`(run `48285360398`, `e6a359b`)에서 일반 ELF 16/16 및 `--sanitize-native` 16/16 모두 `scalar-match`와 새니타이저 오류 0건으로 통과. [재검증 기록](prereg/g2-coverage.ko.md#2026-12-10-linux-x86-64-ci-재검증-이슈-13-19) · [원자료](../review/g2-coverage/evidence/e6a359b-linux-x86-64/sanitized.json). |
| ANO-005 | `f8a1582`의 컴파일러에서 `u8 as f32`와 `u16 as f32`를 `cannot cast … to f32 without losing values`로 거부했다. 두 타입의 모든 값은 binary32가 정확히 표현하므로 설계 규칙(02 §2.3의 값을 잃지 않는 수치 변환)으로는 허용이다. 상수 초기자에서는 `as f64`의 무손실 변환도 거부했다. 손실 가능 변환을 받아 준 것은 아니었다. | 미분류(설계 규칙보다 더 거부한 동작이며 주장은 깨지지 않았다. 교차 검토 등급은 "주요"이고 09 기준표의 칸 판정 기록은 없다) | 종결. `32f4230`에서 수정했고 [시험](../tests/claims/CL-32/accept-lossless.sal)과 교차 세션 재확인([경과](prereg/claims-p1a-tested.ko.md#드러난-차이))을 거쳐 2026-12-13에 `kcenon`이 종결했다. |
| ANO-006 | 같은 컴파일러에서 실패한 `Result`나 소유 퓨처를 `let pending = store();`처럼 이름에 묶고 쓰지 않으면 검사를 통과했다. `Result<void>` 함수의 끝이 암묵적으로 `Ok(())`가 되므로 저장 실패가 성공으로 끝났다. | 치명(CL-08의 보장 문장이 성립하지 않았고 저장 실패가 성공으로 끝났다. 교차 검토 등급은 "차단". 2026-11-27의 소급 분류에서는 잠정이었고, 소유자가 2026-11-29에 관제의 권고대로 진행을 지시해 2026-11-30에 확정으로 적었다) | 종결. `32f4230`에서 수정했고 [시험](../tests/claims/CL-08)과 교차 세션 재확인([경과](prereg/claims-p1a-tested.ko.md#교차-검토))을 거쳐 2026-12-13에 `kcenon`이 종결했다. 분해·필드 안쪽의 값과 읽은 뒤의 처리 여부는 범위 밖이다. |
| ANO-007 | `474b9a0`의 컴파일러에서 `f64`를 0으로 나누면 AST·MIR·네이티브가 모두 그 나눗셈 위치에서 `[E_RUNTIME] division by zero`로 멈추고 종료 코드 1을 낸다. 당시 [03 §3.3](03-safety.ko.md#33-c의-ub를-하나씩-없애기)의 "정수 0으로 나누기" 행은 "실수는 IEEE 754를 따른다"고 적었으므로 설계대로라면 `1.0 / 0.0`은 무한대를 돌려주고 실행이 이어진다. 세 실행기는 실수 제수 0을 따로 검사하고(`engine.cpp`·`mir_vm.cpp`의 이항 실수 산술과 `mir_llvm.cpp`의 나눗셈 방출), 이항 산술의 비유한 결과를 거부하는 시제품 정책이 [f64의 NaN과 경계 선택](prereg/p1a-doc-typecheck.ko.md#f64의-nan과-경계-선택)에 적혀 있다. 재현과 결과는 아래 "ANO-007 재현"에 있다. CL-70은 실수 나눗셈을 제외하므로 이 주장의 위반은 아니다. 2026-11-27에 CL-70 사례를 쓰다가 관측했다. | 낮음(2026-12-13 확정: fail-stop 시제품 동작이 기존 설계 문구보다 엄격했으며 03 §3.3을 이에 맞추어 정합화함) | 종결. 2026-11-30에 설계 문서를 시제품의 fail-stop 동작에 맞추어 갱신했고, 3개 실행기 교차 재확인(`E_RUNTIME-f64-division-by-zero`, `E_RUNTIME-f64-zero-over-zero`)을 거쳐 2026-12-13에 `kcenon`이 종결했다. [03 §3.3](03-safety.ko.md#33-c의-ub를-하나씩-없애기) · [CL-70](../spec/claims.ko.md) · [경과](prereg/claims-p1a-tested.ko.md#기대값과-실행-결과). |
| ANO-008 | `f6b13fe`의 컴파일러는 명목 구조체의 제네릭 메서드(`fn echo<T>(&self, v: T) -> T`) 본문을 정의 지점이 아니라 특수화(호출) 시점에 검사했다. 한 번도 부르지 않은 제네릭 메서드의 본문에 미선언 이름이나 `T`와 무관한 타입 오류가 있어도 `salus check`가 종료 코드 0으로 통과하고 `run`도 실행됐다. 같은 본문을 `echo::<i32>(7)`로 한 번 부르거나 타입 매개변수를 지운 보통 메서드로 두면 그 행에서 `E_NAME`·`E_TYPE`이 났다. [02 §2.7](02-syntax.ko.md#27-컨셉과-제네릭)의 214행은 "제네릭 본문은 정의하는 지점에서 검사한다"고 적는다. 구현 쪽 서술은 [명시적 타입 인자를 받는 동기 메서드](prereg/p1a-doc-typecheck.ko.md#명시적-타입-인자를-받는-동기-메서드)(840행)의 "사용한 특수화의 서명·기본식·계약·지역 선언과 본문을 검사하고"이며, 그 문단은 이 동작을 적었으나 02 §2.7과의 차이나 알려진 한계로는 적지 않았다. 재현과 결과는 아래 "ANO-008 재현"에 있다. 2026-11-27에 관측했다. | 중간(2026-12-13 확정: 02 §2.7 대비 미호출 제네릭 메서드 본문의 정의 지점 검사 누락) | 종결. 2026-11-29/30에 정의 지점 시험 특수화 검사를 구현했고 [진단 카탈로그 시험](../tests/prototype/test_diagnostics_catalog.py)의 고정 사례를 재확인한 뒤 2026-12-13에 `kcenon`이 종결했다. `T` 의존 식의 완전한 정의 지점 검사는 Phase 2 컨셉 제약 범위로 남는다. |
| ANO-009 | `4306fe4`의 컴파일러는 출발 좌표계가 점과 다른 변환(`Affine::<Ras, Lps>::flip_xy() * lps점`)을 `E_SPACE`로 거부하면서, 고치는 방법으로 ``use `Affine::<Lps,Lps>::flip_xy()` ``를 제시했다(RAS 점에 `Affine::<Lps, Ras>`를 쓰면 `Affine::<Ras,Ras>`). 제시한 변환은 같은 컴파일러가 `would map a frame onto itself`의 `E_SPACE`로 거부한다. [사용법](usage.ko.md#ras와-lps를-맞춰-거리-계산하기)과 [명목 좌표계의 구현 기록](prereg/p1a-doc-typecheck.ko.md#명목-좌표계의-선행-구현)은 `flip_xy()`를 LPS와 RAS 두 표준 좌표계 사이의 변환으로 적고, 좌표계가 둘뿐이라 이 안내는 언제나 자기 자신으로 가는 변환을 가리켰다. 거부 자체(코드·위치)는 HZ-P0-02의 통제대로이고 [수용 시나리오](../tests/acceptance/hz-p0-02-frames.feature)는 진단 설명을 단언하지 않는다. [진단 카탈로그 시험](../tests/prototype/test_diagnostics_catalog.py)의 `E_SPACE-transform-wrong-source` 사례가 이 문구를 "결함 의심"으로 적고 당시 문구를 고정해 두었으나 이 목록에는 없었다. 재현과 결과는 아래 "ANO-009 재현"에 있다. 2026-11-28에 HZ-P0-02의 수용 시나리오를 쓰다가 관측했다. | 낮음(2026-12-13 확정: 좌표계 혼용 거부는 fail-closed 유지되었으나 진단 안내 문구가 거부되는 자기 변환을 가리킴) | 종결. 2026-11-29에 안내 문구를 수정했고 [진단 카탈로그 시험](../tests/prototype/test_diagnostics_catalog.py)의 `E_SPACE-transform-wrong-source`와 `OK-transform-wrong-source-hints` 통과를 재확인한 뒤 2026-12-13에 `kcenon`이 종결했다. |
| ANO-010 | `6540fad`의 컴파일러에서 읽지 않은 `Result`를 담은 지역 `var`에 다시 대입하면 첫 값이 진단 없이 버려졌다. 선언 단위의 사용 검사(ANO-006의 수정)는 그 이름을 어디서든 한 번 읽으면 선언 전체를 읽음으로 보므로, `var pending = store(300); pending = store(7); pending?;`에서 마지막 `pending?`이 첫 값까지 읽은 것으로 쳤다. `check`가 통과하고 AST·MIR 모두 `7`, `success`를 출력해 저장 실패가 성공으로 끝났다. 한 갈래에서만 처리하고 덮어쓰는 것과 마지막으로 대입한 값을 읽지 않는 것도 같았고, 같은 클로저가 만든 소유 퓨처도 기다리지 않고 덮어쓸 수 있었다. [CL-08](../spec/claims.ko.md)은 "`Result`와 퓨처를 쓰지 않고 버리면 컴파일되지 않는다"이고 막으려는 위해는 HZ-P0-09다. 이슈 #14로 관측했고 재현과 결과는 아래 "ANO-010 재현"에 있다. | 치명(2026-12-13 확정: CL-08의 보장 문장이 성립하지 않았고 저장 실패가 성공으로 끝남; ANO-006과 같은 결과의 다른 경로) | 종결. 2026-12-06에 흐름 민감 재대입·스코프 탈출 검사(`ownership.cpp`)를 수정했고 [시험](../tests/claims/CL-08)과 [진단 카탈로그](../tests/prototype/test_diagnostics_catalog.py)의 3개 고정 사례를 재확인한 뒤 2026-12-13에 `kcenon`이 종결했다. [경과](prereg/claims-p1a-tested.ko.md#드러난-차이). |
| ANO-011 | `3f45ee8`의 컴파일러는 비동기 클로저(`async \|…\| { … }`) 안에서 캡처한 지역 값에 선언되지 않은 메서드를 부르거나 없는 필드를 읽으면 ``[E_NAME] … has no method `.put()` `` 같은 이름 진단이 아니라 클로저 머리에서 ``[E_TYPE] capturing owned value `store` in an async closure is not supported``를 낸다. 프로그램은 거부되지만 진단 코드와 위치가 실제 원인(멤버 없음)을 가리키지 않는다. 같은 메서드를 `async fn put(&self, …)`로 선언하면 같은 자리에서 ``[E_BORROW] an async closure cannot capture a borrow of `store` ``가 나고, 클로저 밖에서 부르면 호출 위치에서 `E_NAME`이 난다. 있는 필드(`store.id`)를 읽으면 `E_BORROW`가 나고, 캡처와 무관한 미선언 함수 호출은 그 위치의 `E_NAME`이다. 원인은 `compiler/prototype/engine.cpp`의 `closure_free_names`가 비동기 클로저 본문의 `Field`·`Method`를 훑을 때 없는 멤버의 `borrow_arg`를 `false`로 떨어뜨려 수신자를 소유 캡처로 분류하고, `place_type`이 클로저 매개변수·지역 가림을 확인하지 않았던 것이다. 커밋된 `3f45ee8`의 감사에서 README 영상 게이트웨이 블록은 64:10 `Scp.accept`에서 차단되어 이 동작이 드러나지 않았다. 이슈 #8 작업 중 문서용 `accept`만 선언한 상태(2026-12-06)에서 65행의 `E_BORROW` 표지가 이 `E_TYPE` 때문에 "진단 불일치"로 보였고, 문서와 언어의 어긋남처럼 읽혔다. 재현과 결과는 아래 "ANO-011 재현"에 있다. | 낮음(2026-12-13 확정: 거부되는 프로그램에서 진단 코드·위치만 부정확하며 오수용 없음) | 종결. 2026-12-06에 `closure_free_names`·`check_async_captures`를 수정했고 [진단 카탈로그](../tests/prototype/test_diagnostics_catalog.py)와 [원문 위치 대조 시험](../tests/doc/test_compiler_examples.py)을 재확인한 뒤 2026-12-13에 `kcenon`이 종결했다. [문서 타입 검사 기록](prereg/p1a-doc-typecheck.ko.md#pacs-서버의-sop-수락과-fhir-변환-입력의-문서-문맥). |
| ANO-012 | `4c66154`의 컴파일러는 캡처한 값을 바꾸는 `move` 클로저(`FnMut`)를 `let`으로 받으면 호출하지 않아도 바인딩 위치에서 ``[E_TYPE] a FnMut closure must be bound with var``로 거부한다. [02 §2.9](02-syntax.ko.md#29-클로저와-파이프라인)는 246행 주석("호출하려면 var로 받는다")과 270행 규칙("호출하려면 클로저를 `var`로 받아야 한다")에서 `var`를 호출의 조건으로 적는다. 그 서술대로라면 호출하지 않는 `let` 바인딩은 허용이다. 시제품이 설계 문서의 서술보다 더 거부하는 차이이며, 받아들이면 안 되는 것을 받아들인 것은 아니다. 거부 위치는 `compiler/prototype/engine.cpp`의 클로저 바인딩 검사(`closure.access == CaptureAccess::Mutate && !st.is_mutable`)다. 다른 문서는 이 규칙을 호출 조건 없이 바인딩의 규칙으로 적는다. [안내서의 클로저 표](guide/language.ko.md#값을-소유하는-클로저와-파이프)는 캡처한 값을 바꾸는 클로저의 바인딩을 `var`로 적고, [동기 소유 클로저 기록](prereg/p1a-doc-typecheck.ko.md#동기-소유-클로저의-식-본문과-호출-모드)은 "`FnMut`는 새 클로저를 `var`로 받고"라고 적는다. 컴파일러 시험 두 곳(`tests/unit/frontend.cpp`의 `move-closure-field-assignment-is-mutation`·`move-closure-vec-push-is-mutation`, `tests/prototype/test_cli.py`의 `test_owned_move_closure_rejects_move_reentrancy_and_unimplemented_rebinding`)은 호출 없는 `let` 바인딩의 거부를 현재 동작으로 고정한다. `spec/diagnostics.md`에는 이 진단의 서술이 없다. 문서끼리도 02 §2.9와 안내서·기록의 서술이 다르다. 이슈 #93 작업 중 §2.9 246행을 대조하며 드러났다. 재현과 결과는 아래 "ANO-012 재현"에 있다. | 낮음(2026-12-13 확정: 02 §2.9 기존 문구보다 엄격한 보수적 거부이며 보장 위반 없음; 선택지 ①로 정합화) | 종결. 2026-12-13에 `kcenon`이 선택지 1로 확정 종결: [02 §2.9](02-syntax.ko.md#29-클로저와-파이프라인)의 서술을 바인딩 규칙(`FnMut` 클로저는 `var`로 받는다)으로 고쳐 시제품·[언어 안내서](guide/language.ko.md#값을-소유하는-클로저와-파이프)·`tests/unit/frontend.cpp`·`tests/prototype/test_cli.py`·[원문 위치 대조 시험](../tests/doc/test_compiler_examples.py)과 일치시켰다. |

### ANO-007 재현

문서 예제 집계(doccheck)에 들어가지 않도록 소스를 `text` 블록으로 적는다.

```text
module ano_float_divide;

fn ratio(value: f64, divisor: f64) -> f64 {
    value / divisor
}

fn main() {
    io::println(ratio(1.0, 4.0) == 0.25);
    io::println(ratio(1.0, 0.0) > 1.0);
    io::println("after");
}
```

이 소스를 `float-divide.sal`로 저장하고 `salus check`, `salus run --engine ast`, `salus run --engine mir`, `salus build -o …` 뒤의 실행 파일로 돌렸다(macOS arm64, `474b9a0`의 컴파일러). `check`는 출력 없이 통과한다. 세 실행기는 모두 `true` 한 줄을 낸 뒤 표준 오류에 `float-divide.sal:4:11: [E_RUNTIME] division by zero`를 남기고 종료 코드 1로 끝난다. 당시의 03 §3.3대로라면 출력은 `true`, `true`, `after` 세 줄이다.

2026-11-30에 설계 문서를 고치면서 `a07a6d1`의 컴파일러(macOS arm64)로 다음 변형을 돌렸다. 실행 사례는 값을 함수 매개변수로 받아 계산하고, 계산 앞뒤에 `before`와 `after`를 출력한다. 세 실행기(`run --engine ast`, `run --engine mir`, `build` 뒤의 실행 파일)는 모든 변형에서 같은 표준 출력, 같은 진단(행·열 포함), 같은 종료 코드를 냈다. 멈춘 변형은 모두 `before`만 출력하고 `after`를 출력하지 않았다.

| 변형 | `check` | 세 실행기 |
|---|---|---|
| `f64`의 `1.0 / 0.0`, `-1.0 / 0.0`, `1.0 / -0.0`, `0.0 / 0.0` | 통과 | 나눗셈 위치에서 `[E_RUNTIME] division by zero`, 종료 코드 1 |
| `f64`·`f32`·`f64[mL]`·`f32[%]`의 `x /= 0.0` | 통과 | `/=` 위치에서 같은 진단 |
| `f32`의 `1.0 / 0.0`, `0.0 / -0.0`, `f32[%]`끼리와 `f32[%]`를 단위 없는 0으로 나눈 것 | 통과 | 같은 진단 |
| `f64[mL] / f64[h]`의 `500.0[mL] / 0.0[h]`, `f64[mL]`을 단위 없는 `0.0`으로 나눈 것 | 통과 | 같은 진단 |
| `main`에 직접 쓴 `let r = 1.0 / 0.0;`과 `500.0[mL] / 0.0` | 통과(상수로 접지 않는다) | 같은 진단 |
| 모듈 상수 `const R: f64 = 1.0 / 0.0;` | `[E_TYPE] division by zero in const initializer`, 종료 코드 1 | 같은 정적 진단, `build`는 실행 파일을 만들지 않는다 |
| `f64`의 `1.0e308 * 10.0`, `1.0e308 + 1.0e308`, `-1.0e308 - 1.0e308`, `1.0e300 / 1.0e-300`, `x += 1.0e308`(`x`는 `1.0e308`) | 통과 | 그 연산자에서 ``[E_RUNTIME] numeric overflow: the result of `…` is not a finite f64`` |
| `f64::INFINITY + 1.0`, `f64::NAN + 1.0`, `1.0 / f64::NAN` | 통과 | 같은 넘침 진단 |
| `f32`의 `3.0e38 * 10.0`, `3.0e38 + 3.0e38`, `-3.0e38 - 3.0e38`, `3.0e38 / 0.001`, `x += 3.0e38`(`x`는 `3.0e38`) | 통과 | ``… the result of `…` is not a finite f32`` |
| `1.0 / f64::INFINITY == 0.0`, `1.0e-300 / 1.0e300 == 0.0` | 통과 | `true`를 내고 이어서 실행한다, 종료 코드 0 |
| `f64`의 `a % b` | ``[E_TYPE] operator `%` needs two i32 operands, got f64 and f64; …`` | 같은 정적 진단 |

### ANO-008 재현

ANO-007과 같이 소스를 `text` 블록으로 적는다.

```text
module unused;

struct Probe {
    fn echo<T>(&self, v: T) -> T {
        let x = undeclared_name;
        v
    }
}

fn main() {
    let probe = Probe {};
    io::println(1);
}
```

이 소스를 `unused.sal`로 저장하고 `f6b13fe`의 컴파일러(macOS arm64)로 돌렸다. 결과는 다음과 같다.

| 변형 | `salus check` | `salus run` |
|---|---|---|
| 위 소스 그대로(`echo`를 부르지 않는다) | 출력 없음, 종료 코드 0 | `1`, 종료 코드 0 |
| `io::println(1);`을 `io::println(probe.echo::<i32>(7));`로 바꾼다 | ``unused.sal:5:17: [E_NAME] unknown name `undeclared_name`; …``, 종료 코드 1 | 같은 진단, 종료 코드 1 |
| `fn echo<T>(&self, v: T) -> T`를 `fn echo(&self, v: i32) -> i32`로 바꾼다(부르지 않는다) | 같은 `5:17` `E_NAME`, 종료 코드 1 | 같은 진단, 종료 코드 1 |
| 5행을 `let x: i32 = true;`로 바꾼다(부르지 않는다) | 출력 없음, 종료 코드 0 | `1`, 종료 코드 0 |
| 위 변형의 `io::println(1);`을 둘째 행처럼 바꾼다 | `unused.sal:5:22: [E_TYPE] let x expects i32 but receives bool`, 종료 코드 1 | 같은 진단, 종료 코드 1 |

02 §2.7대로라면 첫 행과 넷째 행도 정의 지점(5행)에서 진단이 나와야 한다.

2026-11-29에 수정한 컴파일러(macOS arm64)로 같은 다섯 변형을 다시 돌렸다. `run --engine mir`와 `build`도 `check`와 같은 진단과 종료 코드 1이다.

| 변형 | `salus check` | `salus run` |
|---|---|---|
| 위 소스 그대로 | ``unused.sal:5:17: [E_NAME] unknown name `undeclared_name`; …``, 종료 코드 1 | 같은 진단, 종료 코드 1 |
| `echo::<i32>(7)`을 부른다 | 같은 `5:17` `E_NAME`, 종료 코드 1 | 같은 진단, 종료 코드 1 |
| 타입 매개변수를 지운다 | 같은 `5:17` `E_NAME`, 종료 코드 1 | 같은 진단, 종료 코드 1 |
| 5행을 `let x: i32 = true;`로 바꾼다 | `unused.sal:5:22: [E_TYPE] let x expects i32 but receives bool`, 종료 코드 1 | 같은 진단, 종료 코드 1 |
| 위 변형에서 `echo::<i32>(7)`을 부른다 | 같은 `5:22` `E_TYPE`, 종료 코드 1 | 같은 진단, 종료 코드 1 |

부른 경우에 `check --max-errors 5`를 돌려도 `5:17`의 진단은 한 번만 나온다.

### ANO-009 재현

ANO-007과 같이 소스를 `text` 블록으로 적는다.

```text
module ano;

fn main() {
    let p = Point3::<Lps>::new(1.0[mm], 2.0[mm], 3.0[mm]);
    let q = Affine::<Ras, Lps>::flip_xy() * p;
    io::println(q.distance(q));
}
```

이 소스를 `ano.sal`로 저장하고 `4306fe4`의 컴파일러(macOS arm64)로 `salus check`를 돌렸다. `run --engine ast`·`run --engine mir`·`build`도 같은 진단과 종료 코드 1이다.

| 변형 | `salus check` |
|---|---|
| 위 소스 그대로 | ``ano.sal:5:43: [E_SPACE] Affine<Ras,Lps> transforms points in Ras but the point is Point3<Lps>; use `Affine::<Lps,Lps>::flip_xy()` or transform the point into Ras first``, 종료 코드 1 |
| 4행의 `Lps`를 `Ras`로, 5행의 `Affine::<Ras, Lps>`를 `Affine::<Lps, Ras>`로 바꾼다 | 같은 위치에 ``… but the point is Point3<Ras>; use `Affine::<Ras,Ras>::flip_xy()` or transform the point into Lps first``, 종료 코드 1 |
| 5행을 안내대로 `let q = Affine::<Lps, Lps>::flip_xy() * p;`로 바꾼다 | ``ano.sal:5:13: [E_SPACE] `Affine::<Lps,Lps>::flip_xy` would map a frame onto itself; flip_xy converts between different frames, e.g. Affine::<Ras,Lps>::flip_xy() or Affine::<Lps,Ras>::flip_xy()``, 종료 코드 1 |

셋째 행의 진단이 말하듯 `flip_xy`는 서로 다른 두 좌표계 사이의 변환이므로, 첫째·둘째 행의 안내는 쓸 수 있는 변환을 가리키지 않는다.

2026-11-29에 수정한 컴파일러(macOS arm64)의 결과는 다음과 같다. 진단의 위치와 코드는 그대로다.

| 변형 | 결과 |
|---|---|
| 위 소스 그대로 | ``ano.sal:5:43: [E_SPACE] Affine<Ras,Lps> transforms points in Ras but the point is Point3<Lps>; the point is already in Lps, so drop the transform, or use `Affine::<Lps,Ras>::flip_xy()` to convert it into Ras``, 종료 코드 1 |
| 둘째 행의 변형 | 같은 위치에 ``… but the point is Point3<Ras>; the point is already in Ras, so drop the transform, or use `Affine::<Ras,Lps>::flip_xy()` to convert it into Lps``, 종료 코드 1 |
| 첫 안내대로 5행을 `let q = p;`로 바꾼다 | `check` 통과, `run --engine ast`·`run --engine mir`가 `0 mm`, 종료 코드 0 |
| 둘째 안내대로 5행을 `let q = Affine::<Lps, Ras>::flip_xy() * p;`로 바꾼다 | `check` 통과, `run --engine ast`·`run --engine mir`·`build` 뒤의 실행 파일이 `0 mm`, 종료 코드 0 |

### ANO-010 재현

ANO-007과 같이 소스를 `text` 블록으로 적는다.

```text
module ano;

fn store(raw: i32) -> Result<void> {
    let byte = u8::try_from(raw)?;
    io::println(byte);
}

fn outer() -> Result<void> {
    var pending = store(300);
    pending = store(7);
    pending?;
}

fn main() {
    match outer() {
        Ok(()) => io::println("success"),
        Err(_) => io::println("failed"),
    }
}
```

이 소스를 `ano.sal`로 저장하고 `6540fad`의 컴파일러(macOS arm64)로 `salus check`, `run --engine ast`, `run --engine mir`를 돌렸다.

| 변형 | `6540fad`의 결과 |
|---|---|
| 위 소스 그대로 | `check` 통과, AST·MIR 모두 `7`, `success`, 종료 코드 0 |
| 9행 뒤에 `if false {`, `pending?;`, `}` 세 줄을 넣는다(한 갈래에서만 처리) | `check` 통과, AST·MIR 모두 `7`, `success`, 종료 코드 0 |
| 9~11행을 `var pending = store(7);`, `pending?;`, `pending = store(300);`으로 바꾼다(마지막 값을 읽지 않음) | `check` 통과, AST·MIR 모두 `7`, `success`, 종료 코드 0 |
| 셋째 행의 변형 끝에 `pending?;`을 더한다(대조) | `check` 통과, AST·MIR 모두 `7`, `failed`, 종료 코드 0 |
| 셋째 행의 변형 끝에 `return Ok(());`를 더한다(명시적 탈출) | `check` 통과, AST·MIR 모두 `7`, `success`, 종료 코드 0 |

2026-12-06에 수정한 컴파일러(macOS arm64)의 결과는 다음과 같다. `check`·`run --engine ast`·`run --engine mir`가 같은 진단과 종료 코드 1을 내고 출력은 없다.

| 변형 | 결과 |
|---|---|
| 위 소스 그대로 | ``ano.sal:10:5: [E_TYPE] unused Result in `pending` is overwritten; handle it or discard it with `let _ = pending;` on every path before assigning`` |
| 둘째 행의 변형 | ``ano.sal:13:5: [E_TYPE] unused Result in `pending` is overwritten; …``(덮어쓰는 대입) |
| 셋째 행의 변형 | ``ano.sal:11:5: [E_TYPE] unused Result assigned to `pending`; handle it or discard it with `let _ = pending;` `` |
| 넷째 행의 변형(대조) | `check` 통과, AST·MIR 모두 `7`, `failed`, 종료 코드 0 |
| 다섯째 행의 변형 | 셋째 행과 같은 ``ano.sal:11:5: [E_TYPE] unused Result assigned to `pending`; …`` |

### ANO-011 재현

ANO-007과 같이 소스를 `text` 블록으로 적는다. 기본 소스(`noput.sal`)는 다음과 같다.

```text
module probe_noput;

struct Store {
    id: i32;
}

fn main() {
    let store = Store { id: 1 };
    let handler = async |req: i32| {
        store.put(req).await;
    };
    io::println("done");
}
```

`3f45ee8`의 컴파일러(macOS arm64)로 `salus check`를 돌렸다. 모든 변형이 종료 코드 1이다.

| 변형 | 결과 |
|---|---|
| 위 소스 그대로 | ``noput.sal:9:19: [E_TYPE] capturing owned value `store` in an async closure is not supported`` |
| `Store`에 `async fn put(&self, req: i32) { io::println(req); }`를 더한다 | ``withput.sal:10:19: [E_BORROW] an async closure cannot capture a borrow of `store` ``(표지할 만한 대여 진단) |
| 클로저 본문을 `let n = store.nofield;`로 바꾼다(없는 필드) | ``nofield.sal:9:19: [E_TYPE] capturing owned value `store` in an async closure is not supported``(같은 소유 캡처 진단) |
| 클로저 본문을 `let n = store.id;`로 바꾼다(있는 필드) | ``field.sal:9:19: [E_BORROW] an async closure cannot capture a borrow of `store` `` |
| 클로저 본문을 `nofn(req);`로 바꾼다(캡처와 무관한 미선언 함수) | ``freefn.sal:10:9: [E_NAME] unknown function `nofn`; …``(올바른 진단) |
| 클로저 없이 `main`에서 `store.put(1);`을 부른다 | ``direct.sal:9:11: [E_NAME] Store has no method `.put()` ``(올바른 진단) |
| 클로저를 동기 `\|req: i32\| { store.put(req); }`로 바꾼다 | ``sync.sal:10:9: [E_BORROW] a non-capturing closure cannot capture `store`; pass it as a parameter``. `put`을 선언해도 같은 진단이다. 동기 일반 클로저는 캡처 자체가 금지라 거부의 이유는 맞지만 `E_NAME`은 보고되지 않는다 |
| 클로저를 `move \|req: i32\| { store.put(req); }`로 바꾼다 | ``move.sal:10:15: [E_NAME] Store has no method `.put()` ``(올바른 진단) |
| 클로저를 `async move \|req: i32\|`로 바꾼다 | ``amove.sal:9:19: [E_SYNTAX] keyword 'async' cannot start an expression; …``(이 형태는 지원하지 않아 비교할 수 없다) |

한 비동기 클로저에서 두 지역 값을 캡처할 때, 하나는 공유 수신자 메서드로 쓰고 다른 하나는 선언되지 않은 메서드로 쓰면 사용 순서와 선언 순서에 관계없이 공유 대여의 `E_BORROW` 하나만 보고됐다. 두 값 모두 메서드가 없으면 먼저 쓴 값의 `E_TYPE` 하나다. README 65행의 대조에서 같은 클로저의 `journal.receive(…)`가 선언되지 않았는데도 `quarantine`의 `E_BORROW`가 나는 것은 이 우선순위 때문이다.

### ANO-012 재현

ANO-007과 같이 소스를 `text` 블록으로 적는다. 기본 소스의 10행만 바꿔 가며 검사했다.

```text
module fm;
struct Message { number: i32; }
struct Queue {
    sum: i32;
    fn push(&mut self, msg: Message) { self.sum += msg.number; }
    fn peek(&self, msg: Message) -> i32 { self.sum + msg.number }
}
fn main() {
    var queue = Queue { sum: 0 };
    let sender = move |msg: Message| queue.push(msg);
}
```

`4c66154`의 컴파일러(macOS arm64)로 `salus check`와 `salus run --engine ast`를 돌렸다. 두 명령의 종료 코드와 진단이 같았다.

| 10행(과 11행) | 결과 |
|---|---|
| `let sender = move \|msg: Message\| queue.push(msg);`(호출 없음) | 종료 1. ``10:5: [E_TYPE] a FnMut closure must be bound with var`` |
| `var sender = move \|msg: Message\| queue.push(msg);`(호출 없음) | 종료 0 |
| `let reader = move \|msg: Message\| queue.peek(msg);`(캡처한 값을 바꾸지 않음) | 종료 0 |
| `let`으로 받고 11행에서 `sender(Message { number: 3 });`를 호출 | 종료 1. 호출하지 않을 때와 같은 10행 5열(바인딩 위치)의 진단이다. 02 §2.9의 서술로도 거부인 경우다 |
| `var`로 받고 11행에서 호출 | 종료 0 |
| `move` 없이 `let sender = \|msg: Message\| queue.push(msg);` | 종료 1. ``10:33: [E_BORROW] a non-capturing closure cannot capture `queue`; pass it as a parameter``(일반 클로저는 캡처 자체가 지원 범위 밖이다) |
| `move` 없이 `var`로 받는다 | 종료 1. ``10:5: [E_TYPE] a closure requires an unannotated local let binding in a function`` |

호출이 있든 없든 진단은 호출 위치가 아니라 바인딩 위치에서 난다.

### 과거 스냅샷 (2026-12-06/07, 이슈 #100 — 2026-12-13 공식 종결로 대체됨)

2026-12-06에 기준 커밋 `e8904c9`(macOS arm64)에서 당시 수정 확인 대기 중이던 9건(`ANO-001`·`002`·`005`~`011`)의 수정 커밋, 회귀 명령, 재실행 결과와 남은 종결 요건을 대조했다. 당시 미분리 항목이던 `ANO-003`(#12), `ANO-004`(#13), `ANO-012`를 포함한 12건 전 항목(`ANO-001`–`ANO-012`)은 `2026-12-13`에 공식 종결되었고 `2026-12-15` P1a 종료 승인에서 재확인되었다.

| 항목 | 수정 커밋 | 재현·회귀 명령 | `e8904c9` 재실행 결과 | 독립 재확인 | 남은 종결 요건 (`kcenon` 판정) |
|---|---|---|---|---|---|
| `ANO-001` | `28d97df` | `python3 -IB tests/unit/test_frontend.py` (`test_pattern_header_with_native_compiler`) | 통과 (3/3) | P0 완료 기록 확인 | `kcenon` 심각도 확정·종결 기록 (Linux Clang 재확인은 CI/Linux 환경 필요) |
| `ANO-002` | `a510786` | `python3 -IB tests/unit/test_frontend.py` (`format_pieces: 4 passed`) | 통과 (3/3) | P0 완료 기록 확인 | `kcenon` 심각도 확정·종결 기록 |
| `ANO-005` | `32f4230` | `python3 -IB tests/claims/test_claims.py` (`CL-32/accept-lossless.sal`) | 통과 (4/4, AST/MIR/네이티브) | 별도 세션 좁은 재확인 해소 | `kcenon` 심각도 확정·종결 기록 |
| `ANO-006` | `32f4230` | `python3 -IB tests/claims/test_claims.py` (`tests/claims/CL-08/`) | 통과 (4/4, AST/MIR/네이티브) | 별도 세션 좁은 재확인 해소 | `kcenon` 종결 기록 (심각도 "치명"은 2026-11-30 확정) |
| `ANO-007` | `eb01755` (문서 정합화) | `python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus -k test_runtime` | 통과 (`f64-division-by-zero`, `f64-zero-over-zero`) | 2026-11-30 별도 세션 전 행 재실행 | `kcenon` 심각도 확정·종결 기록·03 §3.3 실수 규칙 주장 등록 여부 |
| `ANO-008` | `a07a6d1` | `python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus -k test_types -k test_names` | 통과 (정의 지점 거부·수용·단일 진단 사례 전체) | 2026-12-07 별도 세션 재확인 완료 (`75098fd`, check/AST/MIR/네이티브 일치) | `kcenon` 심각도 확정·종결 기록 |
| `ANO-009` | `a07a6d1` | `python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus -k test_match_unit_space_phi_move` | 통과 (`E_SPACE-transform-wrong-source`, `OK-transform-wrong-source-hints`) | 2026-12-07 별도 세션 재확인 완료 (`75098fd`, check/AST/MIR/네이티브 일치) | `kcenon` 심각도 확정·종결 기록 |
| `ANO-010` | `3f45ee8` | `python3 -IB tests/claims/test_claims.py` (`CL-08`), `test_diagnostics_catalog.py -k test_types` | 통과 (CL-08 9건 + 카탈로그 3건) | 2026-12-07 별도 세션 재확인 완료 (`75098fd`, check/AST/MIR/네이티브 일치) | `kcenon` 심각도 확정("치명" 잠정)·종결 기록 |
| `ANO-011` | `f2a6480` | `test_diagnostics_catalog.py -k test_names`, `tests/doc/test_compiler_examples.py` | 통과 (카탈로그 2건 + 원문 대조 81/81) | 2026-12-07 별도 세션 재확인 완료 (`75098fd`, check/AST/MIR/네이티브 일치) | `kcenon` 심각도 확정·종결 기록 |

2026-12-07 기준판(`75098fd`, macOS arm64) 시점에서 9건 모두 회귀 시험을 통과했다. 2026-12-07 별도 세션에서 `ANO-008`~`ANO-011`의 재현·대조 사례 12건을 `salus check`, `run --engine ast`, `run --engine mir`, `build`(및 정상 대조 사례의 네이티브 바이너리 실행) 4경로로 직접 실행해 동일한 진단(행·열·코드)·출력·종료 코드를 확인했다. 당시에는 종결 절차(08 §8.3.3·§8.11)상 `kcenon`의 심각도 확정 및 종결 기록이 대기 중이었으며, 이후 `2026-12-13`에 `kcenon`이 모든 항목의 심각도 확정과 공식 종결을 완료했다.

#### `ANO-008`~`ANO-011` 독립 재확인 결과 (2026-12-07, 기준판 `75098fd`, macOS arm64)

| 항목 | 재확인 사례 | `check` | `run --engine ast` | `run --engine mir` | `build` / 네이티브 실행 | 일치 여부 |
|---|---|---|---|---|---|---|
| `ANO-008` | 미호출 제네릭 메서드 미선언 이름 (`unused.sal`) | 종료 1, `5:17 [E_NAME]` | 동일 | 동일 | 빌드 거부, 동일 진단 | 일치 |
| `ANO-008` | 미호출 제네릭 메서드 타입 오류 (`unused_type.sal`) | 종료 1, `5:22 [E_TYPE]` | 동일 | 동일 | 빌드 거부, 동일 진단 | 일치 |
| `ANO-008` | 호출한 제네릭 메서드 (`called.sal`) | 종료 1, `5:17 [E_NAME]` | 동일 | 동일 | 빌드 거부, 동일 진단 | 일치 |
| `ANO-009` | 출발 좌표계 불일치 (`ano.sal`) | 종료 1, `5:43 [E_SPACE]` (수정 안내 문구) | 동일 | 동일 | 빌드 거부, 동일 진단 | 일치 |
| `ANO-009` | 안내 1 적용: 변환 제거 (`ano_h1.sal`) | 종료 0 | 종료 0, `0 mm` | 종료 0, `0 mm` | 빌드 성공, 실행 `0 mm` (종료 0) | 일치 |
| `ANO-009` | 안내 2 적용: `Affine::<Lps, Ras>` (`ano_h2.sal`) | 종료 0 | 종료 0, `0 mm` | 종료 0, `0 mm` | 빌드 성공, 실행 `0 mm` (종료 0) | 일치 |
| `ANO-010` | 미사용 `Result` 덮어쓰기 (`ano10.sal`) | 종료 1, `10:5 [E_TYPE]` | 동일 | 동일 | 빌드 거부, 동일 진단 | 일치 |
| `ANO-010` | 마지막 대입 `Result` 미사용 (`ano10_last.sal`) | 종료 1, `11:5 [E_TYPE]` | 동일 | 동일 | 빌드 거부, 동일 진단 | 일치 |
| `ANO-010` | 정상 처리 대조 (`ano10_ok.sal`) | 종료 0 | 종료 0, `7` / `failed` | 종료 0, `7` / `failed` | 빌드 성공, 실행 `7` / `failed` (종료 0) | 일치 |
| `ANO-011` | 비동기 클로저 미선언 메서드 (`noput.sal`) | 종료 1, `10:15 [E_NAME]` | 동일 | 동일 | 빌드 거부, 동일 진단 | 일치 |
| `ANO-011` | 비동기 클로저 없는 필드 (`nofield.sal`) | 종료 1, `10:23 [E_NAME]` | 동일 | 동일 | 빌드 거부, 동일 진단 | 일치 |
| `ANO-011` | 선언된 `put(&self)` 대조 (`withput.sal`) | 종료 1, `12:19 [E_BORROW]` | 동일 | 동일 | 빌드 거부, 동일 진단 | 일치 |

#### `ANO-012` 방향 선택지 비교 및 권장안 (`FnMut` `let` 바인딩 규칙)

| 비교 항목 | 선택지 ① (권장): 문서를 바인딩 규칙으로 정합화 | 선택지 ②: 컴파일러를 호출 시점 거부로 변경 |
|---|---|---|
| 변경 대상 | `docs/02-syntax.md` §2.9 (246행·270행) 문구를 "`FnMut` 클로저는 `var`로 받는다"로 수정, `spec/diagnostics.md` 진단 서술 보완 | `compiler/prototype/engine.cpp:4176` 바인딩 거부 완화 + 호출 지점 `FnMut` 불변 바인딩 거부 추가, `docs/guide/language.md`·`docs/prereg/p1a-doc-typecheck.md` 서술 수정 |
| 시험 영향 | 기존 시험 3곳(`tests/unit/frontend.cpp:1641,1645`, `tests/prototype/test_cli.py:4799`, `tests/doc/test_compiler_examples.py:505-510`) 변경 불필요 (회귀 위험 0) | 기존 시험 3곳 기대값 수정 + 호출 시점 거부 회귀 시험 신규 작성 필요 |
| 안전성·일관성 | 선언 시점에 가변 상태를 명시(`var`)하게 강제해 불변 바인딩에 숨은 가변 클로저 혼동을 예방. 안내서·기록과도 일치 | Rust의 `let f = ...` 미호출 허용과 유사하나 Salus 안내서와 어긋나며, 호출하지 않는 `FnMut` 허용의 실익이 작음 |

- **권장안**: **선택지 ①** — 시제품과 안내서의 바인딩 규칙이 더 보수적이고 안전하며, 문서 두 줄과 진단 명세 보완만으로 일관성을 확보할 수 있다. 최종 방향은 `kcenon` 결정 후 반영한다.

#### 과거 소유자(`kcenon`) 판정표 기록 (이슈 #100, 2026-12-13 공식 종결)

| 항목 | 2026-12-07 당시 상태 | 독립 재확인 | 최종 판정 (2026-12-13) | 미실행 환경 한계 | `kcenon` 판정 기록 |
|---|---|---|---|---|---|
| `ANO-001` | 수정 확인 대기 | P0 완료 기록 + Linux Clang CI 확인 | 미분류 (`종결`) | 없음 (Linux x86-64 Clang CI 통과) | [x] 종결 (`2026-12-13`) / [ ] 보류 |
| `ANO-002` | 수정 확인 대기 | P0 완료 기록 확인 | 미분류 (`종결`) | 없음 | [x] 종결 (`2026-12-13`) / [ ] 보류 |
| `ANO-005` | 수정 확인 대기 | 별도 세션 해소 확인 | 미분류 (`종결`) | 없음 | [x] 종결 (`2026-12-13`) / [ ] 보류 |
| `ANO-006` | 수정 확인 대기 | 별도 세션 해소 확인 | 치명 (`종결`) | 없음 | [x] 종결 (`2026-12-13`) / [ ] 보류 |
| `ANO-007` | 수정 확인 대기 | 2026-11-30 전 행 재확인 | 낮음 (`종결`, 03 §3.3 정합화) | 없음 | [x] 종결 (`2026-12-13`) / [ ] 보류 |
| `ANO-008` | 수정 확인 대기 | 2026-12-07 3-엔진 재확인 | 중간 (`종결`) | 없음 | [x] 종결 (`2026-12-13`) / [ ] 보류 |
| `ANO-009` | 수정 확인 대기 | 2026-12-07 3-엔진 재확인 | 낮음 (`종결`) | 없음 | [x] 종결 (`2026-12-13`) / [ ] 보류 |
| `ANO-010` | 수정 확인 대기 | 2026-12-07 3-엔진 재확인 | 치명 (`종결`) | 없음 | [x] 종결 (`2026-12-13`) / [ ] 보류 |
| `ANO-011` | 수정 확인 대기 | 2026-12-07 3-엔진 재확인 | 낮음 (`종결`) | 없음 | [x] 종결 (`2026-12-13`) / [ ] 보류 |
| `ANO-012` | 열림 | 2026-12-07 영향 분석 완료 | 낮음 (`종결`, 선택지 ①) | 없음 | [x] ① (`2026-12-13`) / [ ] ② |

과거 설계 지적과 근거판은 [보수적 재검토](09-conservative-review.ko.md)에 있다. 이 목록의 항목과 그 시점의 상태만으로 현재 제품 위험이나 검증 게이트 통과를 판정할 수 없다.
