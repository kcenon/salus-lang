# G2 MIR 명령과 등록 관측 지점 대조

> **언어**: [English](g2-mir-inventory.md) | **한국어**

현재 시제품의 [`mir::Op`](../../compiler/prototype/mir.hpp)를 [로워링](../../compiler/prototype/mir_lower.cpp), [MIR VM](../../compiler/prototype/mir_vm.cpp), [네이티브 LLVM 생성](../../compiler/prototype/mir_llvm.cpp)과 대조했다. 태스크 관측은 두 엔진이 공유하는 [스택 태스크 API](../../compiler/prototype/task_runtime.cpp)와 [스케줄러](../../compiler/prototype/scheduler.cpp)를 함께 대조했다. 등록 범위는 [G2 계획](../../review/g2-coverage/plan.json)의 16개 사례와 24개 지점이다. [측정기](../../review/g2-coverage/measure.py)는 `--trace-mir`와 `--trace-result`로 소스 위치·효과·결과를 확인하고 동시성 사례에는 `--trace-tasks`를 더한다. 릴리스 산출물의 계측 제거는 [별도 기준](../04-dual-execution.ko.md#452-릴리스-바이너리의-관찰-차단-다섯-겹과-각각의-지위)에서 확인한다.

**직접**은 해당 명령의 실행 또는 검사에 연결한 등록 적중이다. 공용 적중은 표에 적은 사례와 변형의 근거다. **간접**은 실행 소스와 로워링을 따라 특정 효과나 결과와 대응시킨 근거다. 그 명령만 바꿔도 시험이 실패한다는 뜻은 아니다. **없음**은 이 계획에서 명령에 대응시킨 관측이 없다는 뜻이다. 별도 회귀 시험의 증거는 아래에 적었다.

## MIR 명령

| MIR 명령 | 분류 | 등록 지점 | 현재 근거와 한계 |
|---|---|---|---|
| `Integer` | 간접 | — | `branch-true`의 반환값 1, 원자 연산의 초기값 0. 배열 길이와 열거형 태그 같은 내부 상수는 구별하지 않는다. |
| `Float` | 간접 | — | `argument-order`에서 f64 매개변수에 넘긴 리터럴 2·3과 `a * 10 + b`의 결과 23. f64 특수값과 반올림 경계는 별도다. |
| `ExplicitNonfinite` | 없음 | — | `f64::NAN`·무한대 같은 명시 특수값과 그 단위 표기의 비트를 검사 없이 그대로 싣는다. `Float`의 비유한 리터럴 패닉을 거치지 않는 유일한 상수 경로이며 등록 세트 밖이다. `test_f64_is_finite_observes_explicit_values_and_units`가 세 엔진에서 대조한다. |
| `FloatMin` | 없음 | — | `f64`의 `min`. NaN 피연산자의 결과와 두 인자의 1회 평가는 `test_f64_nan_min_max_compare_observe_and_evaluate_operands_once` 등 별도 세 엔진 회귀에 있다. 등록 산술 적중은 내지 않는다. |
| `FloatMax` | 없음 | — | `f64`의 `max`. `FloatMin`과 같은 실행 경로와 별도 회귀를 공유하며 등록 세트 밖이다. |
| `FloatIsNan` | 없음 | — | NaN 판정. 결과는 `Bool`이고 적중을 내지 않는다. `test_f64_nan_min_max_preserve_type_and_finite_check_boundaries`가 경계값을 대조한다. |
| `FloatIsFinite` | 없음 | — | 유한 판정. 명시 특수값·단위·폭 경계는 `test_f64_is_finite_preserves_width_unit_and_qualifier_boundaries`가 대조한다. 등록 세트 밖이다. |
| `Boolean` | 간접 | — | `unwind-assert`의 리터럴 false에서 단언 실패. 비교 결과는 `Binary`가 낸다. |
| `String` | 간접 | — | `argument-order`의 left·right 출력과 `drop-normal` 감사의 문자열 리터럴. 동적 문자열은 별도다. |
| `Copy` | 없음 | — | 대입·피연산자 스냅숏·이동 경로의 복사를 따로 확인하지 않는다. `Copy`는 `mir.bind`를 내지 않는다. |
| `Bind` | 직접 | `mir.bind` | `argument-order`의 결과 바인딩. 소유값·빌린 슬롯·재바인딩의 변형은 구별하지 않는다. 클로저 캡처용 슬롯 초기화는 별도 회귀다. |
| `Unary` | 간접 | — | `timeout-cancel`의 `!completed`와 timeout 출력. 정수 부호 반전 오버플로는 등록 사례에 없다. |
| `Binary` | 직접 | `mir.arithmetic`, `panic.integer-div-zero`, `panic.integer-overflow` | f64 덧셈·곱셈, i32 0 나눗셈·덧셈 오버플로. 비교는 산술 적중을 내지 않는다. `ApplyAffine`·`Distance`도 산술 ID를 쓰며, 정수 오버플로 ID는 `Unary`와 공유한다. i32 `%`도 같은 0 나눗셈·넘침 ID를 내지만 등록 사례에는 없고, `test_remainder_truncates_toward_zero_and_panics_like_division_in_every_engine`이 따로 대조한다. |
| `ToFloat` | 없음 | — | i32에서 f64로 변환하는 캐스트에 대한 등록 지점이 없다. |
| `Scale` | 없음 | — | 배율과 아핀 오프셋은 등록 산술 적중으로 관측하지 않는다. |
| `ScaleI32` | 없음 | — | 정수 수량의 정확한 배율 환산. 넘치면 `panic.integer-overflow` ID를 내지만 등록 사례는 `Binary`의 덧셈이다. `test_i32_unit_conversion_reports_static_and_dynamic_overflow`가 상수식과 실행 시점의 넘침을 구별한다. |
| `ScaleI64` | 없음 | — | `i64` 수량의 배율 환산. `ScaleI32`와 같은 넘침 ID를 쓰며 `test_i64_quantity_distinguishes_compile_and_runtime_overflow_and_unit_errors`가 컴파일 시점과 실행 시점의 넘침을 구별한다. |
| `DurationFromSeconds` | 없음 | — | 초 단위 `f64`를 가장 가까운 정수 `Duration`으로 반올림한다. 비유한 입력은 미등록 `panic.float-overflow`, 범위 초과는 `panic.integer-overflow` ID를 낸다. `test_duration_explicit_nearest_rounds_exact_binary64_and_diagnoses_errors`가 반올림과 두 오류를 대조한다. |
| `Protect` | 없음 | — | PHI 생성·전파 경로는 등록 세트 밖이다. |
| `Reveal` | 없음 | — | `Phi<T>::reveal` 감사 열람 경로는 `test_phi_generic.py`에서 3-엔진으로 검증한다(#46). |
| `MakePoint` | 없음 | — | 좌표 생성은 등록 세트 밖이다. |
| `AffineFlip` | 없음 | — | LPS·RAS 변환 생성은 등록 세트 밖이다. |
| `ApplyAffine` | 없음 | — | 실행기는 `mir.arithmetic`을 쓰지만 그 ID의 등록 사례는 f64 스칼라 산술이다. |
| `Distance` | 없음 | — | `mir.arithmetic`을 공유하지만 등록 사례에는 거리 연산이 없다. |
| `MakeArray` | 간접 | — | `out-of-bounds`는 두 원소 리터럴을 넘긴 뒤 길이 2의 경계에서 실패한다. 원소 순서·수명은 이 결과로 검증하지 않는다. |
| `RepeatArray` | 없음 | — | 반복 생성의 초기화·복제 경로는 등록 세트 밖이다. |
| `IndexArray` | 직접 | `panic.index` | `out-of-bounds`의 i32 읽기 실패만 등록했다. 정상 읽기, 음수·빈 배열, `TakeElement`의 같은 검사 ID는 별도다. |
| `TakeElement` | 없음 | — | 소유 원소 이동 성공은 등록되지 않았다. 경계 검사 ID를 `IndexArray`와 공유한다. |
| `ArraySet` | 없음 | — | 등록된 `panic.index`와 `mir.bind`는 배열 읽기와 지역 바인딩에서 나온다. 같은 ID를 쓰는 Copy 배열과 소유 배열의 첨자 쓰기는 [배열 대입 테스트](../../tests/prototype/test_array_assign_and_float_range.py)에서 별도로 검사한다. |
| `ArrayDetach` | 없음 | — | 가변 슬라이스(`&mut a[..]`) 생성 전에 Copy 배열의 공유 저장소를 분리해 고유 저장소를 보장한다. 등록 세트 밖이며 `test_stage7_slices.py`에서 확인한다. |
| `MakeSlice` | 없음 | — | 배열·`Vec<T>`·슬라이스에서 경계 검사 후 복사 없이 슬라이스를 생성하며, 범위 밖이면 `panic.index`를 낸다. 등록 세트 밖이며 `test_stage7_slices.py`와 `test_diagnostics_catalog.py`에서 확인한다. |
| `SliceLen` | 없음 | — | `&[T]` 또는 `&mut [T]` 슬라이스의 원소 길이를 반환한다. 등록 세트 밖이며 `test_stage7_slices.py`와 `test_diagnostics_catalog.py`에서 확인한다. |
| `SliceIndex` | 없음 | — | 경계 검사 후 슬라이스 원소를 읽으며(`s[i]`), 범위 밖이면 `panic.index`를 낸다. 등록 세트 밖이며 `test_stage7_slices.py`와 `test_diagnostics_catalog.py`에서 확인한다. |
| `SliceSet` | 없음 | — | 경계 검사 후 가변 슬라이스 원소에 대입하며(`s[i] = v`), 범위 밖이면 `panic.index`, 대입 시 `mir.bind`를 내고 기존 소유 원소를 해제한다. 등록 세트 밖이며 `test_stage7_slices.py`와 `test_diagnostics_catalog.py`에서 확인한다. |
| `MakeStruct` | 간접 | — | `drop-normal`에서 생성한 Guard의 필드값이 소멸 감사에 남는다. 부분 생성과 열거형 레이아웃은 별도다. |
| `Field` | 간접 | — | `drop-normal`·`unwind-assert`의 소멸자가 `self.label`을 읽어 감사한다. |
| `TakeField` | 없음 | — | 소유 필드 이동과 부분 이동은 등록 세트 밖이다. |
| `StoreField` | 없음 | — | 필드 대입은 새 값을 설치한 뒤 이전 소유 필드를 해제하며 `mir.bind` ID를 낸다. 등록 사례 `argument-order`의 `mir.bind`는 지역 바인딩에서 나므로 이 명령의 근거가 아니다. 설치·해제 순서는 `test_mutable_receiver_replacement_installs_new_field_before_a_panicking_drop`이 대조한다. |
| `Drop` | 직접 | `mir.drop.normal`, `mir.drop.unwind` | 등록 사례는 Guard의 사용자 소멸자를 본다. 적중은 객체 생성 위치를 쓰며 암묵적 패닉 언와인드에서도 난다. 모든 Drop 명령이나 참조 해제를 세지 않는다. |
| `ArcWrap` | 없음 | — | `Arc::new`가 만든 구조체를 공유 핸들로 옮긴다. 마지막 소유자에서 한 번 해제되는지는 `test_arc_handles_share_one_payload_and_release_it_at_last_owner`가 대조한다. 등록 세트 밖이다. |
| `ArcClone` | 없음 | — | 참조 수를 늘린 새 핸들. `ArcWrap`과 같은 별도 회귀가 핸들별 해제 순서를 본다. |
| `ArcBorrow` | 없음 | — | 메서드 수신자를 위해 핸들 안의 상자를 빌린다. 소유권과 참조 수를 바꾸지 않으며 적중을 내지 않는다. |
| `ChannelNew` | 간접 | — | 두 채널 사례의 용량 1 버퍼와 수신 결과 7. 잘못된 용량과 생성 실패는 별도다. |
| `Send` | 직접 | `task.send`, `task.await-ready` | 두 채널 사례의 즉시 송신만 등록했다. 수신에 따른 대기 송신자 재개도 같은 송신 ID를 쓸 수 있다. |
| `Receive` | 직접 | `task.receive`, `task.await-ready`, `task.await-suspend` | 같은 수신 위치에서 즉시 수신과 대기 뒤 재개를 각각 확인한다. |
| `ScopeOpen` | 간접 | — | 두 채널 사례에서 생성한 자식과 부모가 합류한다. `task.scope-join`은 스코프 열기를 직접 표시하지 않는다. |
| `TimedOpen` | 직접 | `task.timer`, `task.cancel` | `timeout-cancel`의 3틱 기한 등록과 스케줄러의 만료 취소. 타이머 ID는 잠들기와 공유하며 이미 지난 기한과 음수 기한은 별도다. |
| `ScopeJoin` | 직접 | `task.scope-join`, `task.await-ready` | 하한은 두 채널 사례의 즉시 합류에서 채운다. 만료한 스코프를 닫으며 다시 합류할 때도 스케줄러가 같은 ID를 낼 수 있다. |
| `ScopeClose` | 간접 | — | `timeout-cancel`에서 자식 정리가 끝나고 false 결과로 부모가 timeout을 출력한다. 합류 ID가 닫기 명령을 식별하지 않는다. |
| `Spawn` | 직접 | `task.spawn` | 두 채널 스케줄의 일반 태스크 생성. CPU 잡의 생성·실행·수거는 별도다. |
| `SpawnJob` | 없음 | — | CPU 잡의 `task.spawn-job`은 등록 ID가 아니다. |
| `NextJob` | 없음 | — | CPU 잡의 수거와 대기는 등록 세트 밖이다. 공용 대기 ID가 CPU 잡까지 입증하지 않는다. |
| `ClockNow` | 없음 | — | `clock tick=…`은 가상 시계 진행 기록이다. 시계를 읽는 명령의 결과는 등록 세트에 없다. |
| `SleepUntil` | 직접 | `task.timer` | `timeout-cancel`의 대기 타이머 등록과 별도의 기상·취소 기록. 타이머 적중 자체는 기상이나 즉시 완료를 뜻하지 않는다. |
| `AtomicNew` | 간접 | — | `atomic-after`에서 첫 저장 전에 초기값 0을 읽는다. 적중은 읽기·쓰기에 붙는다. |
| `AtomicLoad` | 직접 | `task.seqcst-load` | 두 순서에서 실제 읽기와 반환값 1·0을 확인한다. |
| `AtomicStore` | 직접 | `task.seqcst-store` | 두 순서에서 실제 저장의 위치와 실행 순서를 확인한다. |
| `JumpExpired` | 없음 | — | 3틱 기한은 열 때 아직 지나지 않았다. 이미 지난 기한에서 본문을 건너뛰는 간선은 등록되지 않았다. |
| `JumpCancelled` | 간접 | — | `timeout-cancel`의 자식이 잠들기 뒤 정상 흐름을 건너뛰어 Guard를 해제한다. 스케줄러 취소 기록이 개별 분기를 표시하지 않는다. |
| `CancelReturn` | 간접 | — | `timeout-cancel`에서 자식이 취소로 끝나고 합류한다. `mir.return`은 정상 Return에만 붙는다. |
| `DevBreakpointIf` | 없음 | — | 개발 전용 중단점 훅이다(`#103`). `tests/prototype/test_supervisor_and_dev.py`가 세 엔진 인자 평가 일치를 대조한다. |
| `DevTrace` | 없음 | — | 개발 전용 추적 훅이다(`#103`). 네이티브는 인자만 평가하고 훅을 방출하지 않는다. |
| `Supervise` | 없음 | — | 감독자 자식 태스크 실패 통지·재시작 한도 연산이다(`#18`). `tests/prototype/test_supervisor_and_dev.py`가 세 엔진·기록 재생을 대조한다. |
| `Call` | 직접 | `mir.call` | `argument-order`·`nested-call`의 동기 함수 호출. 비동기·계약·재귀 호출마다 하한을 충족했다는 근거는 없다. 소유 캡처를 전달하는 지역 클로저 호출은 별도 회귀다. |
| `Print` | 간접 | — | 등록 `stdout`의 내용·순서·중복을 대조한다. 로깅 형식과 단위 출력의 변형은 별도다. |
| `Format` | 없음 | — | 문자열 보간은 등록 세트 밖이다. 분기 사례의 합성 진입점에는 원본 예제의 보간이 없다. |
| `Audit` | 간접 | — | 등록 정리 사례에서 `trace::audit`의 내용·순서를 대조한다. |
| `Guard` | 직접 | `panic.pre`, `panic.post`, `panic.assert` | 진입·반환 조건과 단언의 실패 위치를 각각 등록했다. 성공과 중첩 패닉의 통과 조건은 별도다. |
| `Branch` | 직접 | `mir.branch.true`, `mir.branch.false` | 같은 조건식의 참·거짓 간선을 등록했다. 단락 평가·패턴·반복에서 생성된 분기까지 센 값은 아니다. |
| `Jump` | 없음 | — | 무조건 분기를 따로 식별하지 않는다. `mir.branch.*`는 조건 분기다. |
| `Return` | 직접 | `mir.return` | 두 호출 사례에서 정상 반환을 대조한다. 취소 반환과 소유값 이동의 변형은 별도다. |
| `LiveIo` | 없음 | — | 실제 소켓·저널의 외부 효과는 등록 세트의 스크립트 I/O 범위 밖이다. |
| `ReadLine` | 없음 | — | 등록 실행의 표준 입력은 닫혀 있고 입력 소비를 대조하는 사례가 없다. |
| `TextField` | 없음 | — | 구분자로 필드 읽기는 등록 세트 밖이다. |
| `TextFieldCount` | 없음 | — | 구분자로 필드 수 세기는 등록 세트 밖이다. |
| `TextByteLen` | 없음 | — | UTF-8 바이트 길이는 등록 세트 밖이다. |
| `TextContainsOnly` | 없음 | — | 허용 문자 검사와 거부 경로는 등록 세트 밖이다. |
| `TextParseIntOk` | 없음 | — | 정수 범위 타입 역직렬화(`from_str`)의 10진 스칼라 형식·기반 범위 검사는 등록 세트 밖이다. `tests/claims/CL-12/`가 세 엔진을 대조한다. |
| `TextParseIntValue` | 없음 | — | 정수 범위 타입 역직렬화(`from_str`)의 스칼라 추출은 등록 세트 밖이다. `tests/claims/CL-12/`가 세 엔진을 대조한다. |
| `CodeValid` | 없음 | — | `loinc::parse`/`snomed::parse`/`kcd8::parse`/`kcd9::parse` 외부 입력 검증은 `tests/prototype/test_coding_parse.py`가 세 엔진을 대조한다(#47). |
| `IntUnitConvertOk` | 없음 | — | 정수 단위 환산(`checked_convert`·`round_convert`)의 정확한 약분 가능성과 부호 있는 범위 유효성 검사다. 등록 세트 밖이며 `test_integer_unit_convert.py`·`hz-p0-12-integer-units.feature`·`test_diagnostics_catalog.py`에서 확인한다. |
| `IntUnitConvertValue` | 없음 | — | 유효한 정수 단위 환산(`checked_convert`·`round_convert`)의 128비트 유리수 배율 계산이다. 등록 세트 밖이며 `test_integer_unit_convert.py`·`hz-p0-12-integer-units.feature`·`test_diagnostics_catalog.py`에서 확인한다. |
| `Site` | 없음 | — | 디버그 로워링 전용이다. 일반 네이티브 로워링은 만들지 않으며 생성기는 이 명령의 별도 동작을 내보내지 않는다. |
| `Unreachable` | 없음 | — | `assert(false)` 뒤에 생성되지만 앞선 패닉에서 멈춘다. 명령의 실행을 근거로 세지 않는다. |
| `MakeRange` | 없음 | — | 닫힌 구간과 반열린 구간 생성은 등록 세트 밖이다. |
| `RangeHasNext` | 없음 | — | 반복의 계속·종료 판정은 등록 세트 밖이다. |
| `RangeTake` | 없음 | — | 범위 진행과 정수 경계는 등록 세트 밖이다. |
| `CellAddress` | 없음 | — | 지역 공유 대여로 실제 소유 슬롯을 가리키는 경로는 등록 세트 밖이다. 별도 MIR과 세 엔진 회귀가 있다. |
| `CellRead` | 없음 | — | 별칭을 읽으면 다른 별칭이 같은 소유 슬롯에 저장한 정수가 보인다. 별도 세 엔진 회귀가 있다. |
| `CellWrite` | 없음 | — | 공유 참조를 통한 쓰기와 수신자의 계속 사용은 등록 세트 밖이다. 별도 세 엔진 회귀가 있다. |
| `WidenUnsigned` | 없음 | — | 좁은 부호 없는 값의 폭 확장은 등록 세트 밖이다. 별도 세 엔진 회귀에서 최댓값을 보존하는지 대조한다. |
| `WidenSigned` | 없음 | — | `i32 → i64` 부호 확장은 등록 세트 밖이다. 별도 세 엔진 회귀에서 음수와 경계값을 대조한다. |
| `NarrowI32U8` | 없음 | — | 검사한 `i32 → u8`의 성공 경로에서만 실행한다. 별도 세 엔진 회귀에서 경계값과 실패 시 조기 반환을 대조한다. |
| `VecLen` | 없음 | — | `len()`과 공유 순회·`retain`의 종료 경계. 남은 `retain` 빈 구간을 먼저 정리한다. 동적 길이는 `test_vector_owns_pushed_elements_and_observes_dynamic_length`가 대조한다. |
| `VecPush` | 없음 | — | 확장이 성공한 뒤에만 원래 슬롯을 비운다. 길이 상한과 할당 실패는 미등록 `panic.vector` ID다. 인자 평가 실패의 정리는 `test_vector_push_argument_failure_cleans_up_once`가 대조한다. |
| `VecElement` | 없음 | — | 순회와 `retain`이 이미 검사한 첨자의 원소를 빌린다. 이 명령 자체는 경계를 검사하지 않는다. 공유 순회의 대여 해제는 `test_vector_shared_iteration_preserves_elements_and_releases_the_loan`이 대조한다. |
| `VecIndex` | 없음 | — | 소스의 `v[i]`. 범위를 검사한 뒤 원소를 빌리며, 범위 밖이면 `panic.index` ID를 낸다. 등록 사례 `out-of-bounds`는 배열 읽기라 이 명령의 근거가 아니다. 길이와 같은 첨자·음수·최솟값·빈 Vec과 원소를 옮기지 않는 읽기는 `test_vec_index_borrows_elements_and_panics_at_the_bracket_in_every_engine`이 세 엔진에서 대조한다. |
| `VecRemove` | 없음 | — | 경계를 검사하고 원소를 꺼낸다. 범위 밖이면 `panic.index` ID를 내지만 등록 사례 `out-of-bounds`는 배열 읽기다. 실패 시 원소를 남기고 언와인드하는지는 `test_vector_remove_bounds_unwind_without_removing_elements`가 대조한다. |
| `VecRetainKeep` | 없음 | — | `retain`에서 남길 원소를 빈 구간 앞으로 옮긴다. 순서 보존은 `test_vector_retain_borrows_each_element_and_keeps_encounter_order`가 대조한다. |
| `VecRetainReject` | 없음 | — | 버릴 원소의 소유권을 꺼내 해제 경로로 넘긴다. 술어가 패닉할 때 남은 원소가 언와인드되는지는 `test_vector_retain_panic_preserves_the_remaining_elements_for_unwind`가 대조한다. |
| `VecRetainFinish` | 없음 | — | `retain`이 끝나면 남은 빈 구간을 없앤다. `VecLen`·`VecPush`·`VecRemove`도 먼저 같은 정리를 한다. 등록 세트 밖이다. |
| `VecSet` | 없음 | — | 경계 검사 후 벡터 원소를 갱신한다. 등록 세트 밖이며 별도 세 엔진 회귀에서 확인한다. |
| `ExternCall` | 없음 | — | `#[safety("...")] unsafe` 블록 안의 네이티브 `extern "C"` FFI 호출이다. 등록 세트 밖이며 `test_native_extern_c.py`·`test_rt_*_abi.py`·`test_kcenon_live_link.py`에서 확인한다. |
| `TextTrim` | 없음 | — | 확장 `text::trim` 연산이다. 등록 세트 밖이며 `test_ergonomics_text_dx.py`와 `test_diagnostics_catalog.py`에서 확인한다. |
| `TextStartsWith` | 없음 | — | 확장 `text::starts_with` 연산이다. 등록 세트 밖이며 `test_ergonomics_text_dx.py`와 `test_diagnostics_catalog.py`에서 확인한다. |
| `TextEndsWith` | 없음 | — | 확장 `text::ends_with` 연산이다. 등록 세트 밖이며 `test_ergonomics_text_dx.py`와 `test_diagnostics_catalog.py`에서 확인한다. |
| `TextContains` | 없음 | — | 확장 `text::contains` 연산이다. 등록 세트 밖이며 `test_ergonomics_text_dx.py`와 `test_diagnostics_catalog.py`에서 확인한다. |
| `TextIndexOf` | 없음 | — | 확장 `text::index_of` 연산이다. 등록 세트 밖이며 `test_ergonomics_text_dx.py`와 `test_diagnostics_catalog.py`에서 확인한다. |
| `TextByteAt` | 없음 | — | 확장 `text::byte_at` 연산이다. 등록 세트 밖이며 `test_ergonomics_text_dx.py`와 `test_diagnostics_catalog.py`에서 확인한다. |
| `TextSlice` | 없음 | — | 확장 `text::slice` 연산이다. 등록 세트 밖이며 `test_ergonomics_text_dx.py`와 `test_diagnostics_catalog.py`에서 확인한다. |
| `TextReplace` | 없음 | — | 확장 `text::replace` 연산이다. 등록 세트 밖이며 `test_ergonomics_text_dx.py`와 `test_diagnostics_catalog.py`에서 확인한다. |
| `CellSwap` | 없음 | — | `Cell<T>`에서 값 교체(`.replace`)와 소유 추출(`.into_inner`)을 수행한다. 등록 세트 밖이며 `test_sync_and_collections.py`와 `test_diagnostics_catalog.py`에서 확인한다. |
| `VecSwapRemove` | 없음 | — | 검증된 첨자에서 O(1) 맞바꾸기 삭제(`swap_remove`)를 수행한다. 등록 세트 밖이며 `test_sync_and_collections.py`와 `test_diagnostics_catalog.py`에서 확인한다. |
| `MutexNew` | 없음 | — | 페이로드를 보호하는 `Mutex<T>`를 생성한다. 등록 세트 밖이며 `tests/claims/CL-44/`와 `test_sync_and_collections.py`에서 확인한다. |
| `MutexLock` | 없음 | — | `Result<MutexGuard<T>, LockError>`를 반환하는 블로킹 잠금 획득이다. 등록 세트 밖이며 `tests/claims/CL-44/`와 `test_sync_and_collections.py`에서 확인한다. |
| `MutexTryLock` | 없음 | — | 경합이나 오염 시 `WouldBlock`·`Poisoned`를 반환하는 비블로킹 잠금 시도다. 등록 세트 밖이며 `tests/claims/CL-44/`와 `test_sync_and_collections.py`에서 확인한다. |
| `MutexIsPoisoned` | 없음 | — | 잠금을 잡지 않고 뮤텍스의 오염 여부를 조회한다. 등록 세트 밖이며 `tests/claims/CL-44/`와 `test_sync_and_collections.py`에서 확인한다. |
| `MutexClearPoison` | 없음 | — | 명시적 복구를 위해 뮤텍스의 오염 상태를 초기화한다. 등록 세트 밖이며 `tests/claims/CL-44/`와 `test_sync_and_collections.py`에서 확인한다. |
| `MutexIntoInner` | 없음 | — | 소유한 `Mutex<T>`를 소비해 오염되지 않은 페이로드 `T`를 꺼낸다. 등록 세트 밖이며 `tests/claims/CL-44/`와 `test_sync_and_collections.py`에서 확인한다. |
| `RwLockNew` | 없음 | — | 페이로드를 보호하는 `RwLock<T>`를 생성한다. 등록 세트 밖이며 `tests/claims/CL-44/`와 `test_sync_and_collections.py`에서 확인한다. |
| `RwLockRead` | 없음 | — | `Result<RwLockReadGuard<T>, LockError>`를 반환하는 블로킹 공유 읽기 잠금이다. 등록 세트 밖이며 `tests/claims/CL-44/`와 `test_sync_and_collections.py`에서 확인한다. |
| `RwLockTryRead` | 없음 | — | 비블로킹 공유 읽기 잠금 시도다. 등록 세트 밖이며 `tests/claims/CL-44/`와 `test_sync_and_collections.py`에서 확인한다. |
| `RwLockWrite` | 없음 | — | `Result<RwLockWriteGuard<T>, LockError>`를 반환하는 블로킹 배타 쓰기 잠금이다. 등록 세트 밖이며 `tests/claims/CL-44/`와 `test_sync_and_collections.py`에서 확인한다. |
| `RwLockTryWrite` | 없음 | — | 비블로킹 배타 쓰기 잠금 시도다. 등록 세트 밖이며 `tests/claims/CL-44/`와 `test_sync_and_collections.py`에서 확인한다. |
| `RwLockIsPoisoned` | 없음 | — | 읽기-쓰기 락의 오염 여부를 조회한다. 등록 세트 밖이며 `tests/claims/CL-44/`와 `test_sync_and_collections.py`에서 확인한다. |
| `RwLockClearPoison` | 없음 | — | 명시적 복구를 위해 읽기-쓰기 락의 오염 상태를 초기화한다. 등록 세트 밖이며 `tests/claims/CL-44/`와 `test_sync_and_collections.py`에서 확인한다. |
| `RwLockIntoInner` | 없음 | — | 소유한 `RwLock<T>`를 소비해 오염되지 않은 페이로드 `T`를 꺼낸다. 등록 세트 밖이며 `tests/claims/CL-44/`와 `test_sync_and_collections.py`에서 확인한다. |
| `GuardGet` | 없음 | — | `MutexGuard<T>`·`RwLockReadGuard<T>`·`RwLockWriteGuard<T>`를 통해 Copy 페이로드를 복사해 읽는다. 등록 세트 밖이며 `tests/claims/CL-44/`와 `test_sync_and_collections.py`에서 확인한다. |
| `GuardSet` | 없음 | — | 쓰기 가능한 락 가드를 통해 보호된 페이로드를 덮어쓰고 이전 값을 해제한다. 등록 세트 밖이며 `tests/claims/CL-44/`와 `test_sync_and_collections.py`에서 확인한다. |
| `GuardReplace` | 없음 | — | 쓰기 가능한 락 가드를 통해 보호된 페이로드를 교체하고 이전 값을 반환한다. 등록 세트 밖이며 `tests/claims/CL-44/`와 `test_sync_and_collections.py`에서 확인한다. |
| `RefAddress` | 없음 | — | 지역 값 슬롯에 대한 `&T` 또는 `&mut T` 참조를 만든다. 등록 세트 밖이며 `phase2b_refs_fn_async_mut.sal`과 `test_diagnostics_catalog.py`에서 확인한다. |
| `RefField` | 없음 | — | 대여된 값이나 참조를 통해 구조체 필드의 `&T` 또는 `&mut T` 참조를 투영한다. 등록 세트 밖이며 `phase2b_refs_fn_async_mut.sal`과 `test_diagnostics_catalog.py`에서 확인한다. |
| `RefIndex` | 없음 | — | 배열·`Vec<T>`·슬라이스에서 경계 검사 후 `&T` 또는 `&mut T` 원소 참조를 투영하며(가변 Copy 배열은 CoW 분리 수행), 범위 밖이면 `panic.index`를 낸다. 등록 세트 밖이며 `phase2b_refs_fn_async_mut.sal`과 `test_diagnostics_catalog.py`에서 확인한다. |
| `RefRead` | 없음 | — | `&T` 또는 `&mut T` 참조를 통해 `Copy` 값을 읽는다(`*r`). 등록 세트 밖이며 `phase2b_refs_fn_async_mut.sal`과 `test_diagnostics_catalog.py`에서 확인한다. |
| `RefWrite` | 없음 | — | `&mut T` 참조를 통해 대상 슬롯에 값을 덮어쓰며(`*r = v`), 이전 소유 값을 해제한다. 등록 세트 밖이며 `phase2b_refs_fn_async_mut.sal`과 `test_diagnostics_catalog.py`에서 확인한다. |
| `FnRef` | 없음 | — | 직접 함수나 비캡처 클로저에서 1급 비캡처 `fn(...)` 함수 포인터 값을 생성한다. 등록 세트 밖이며 `phase2b_refs_fn_async_mut.sal`과 `test_diagnostics_catalog.py`에서 확인한다. |
| `CallIndirect` | 없음 | — | 검사된 인자와 반환 처리를 거쳐 1급 `fn(...)` 함수 포인터를 간접 호출한다. 등록 세트 밖이며 `phase2b_refs_fn_async_mut.sal`과 `test_diagnostics_catalog.py`에서 확인한다. |
| `RawPtrFromRef` | 없음 | — | `&T` 또는 `&mut T` 참조를 대여 수명을 연장하지 않고 형식화된 원시 포인터 `*const T`·`*mut T`로 변환한다. 등록 세트 밖이며 `test_phase2c_box_vec_ptr_json.py`와 `test_diagnostics_catalog.py`에서 확인한다. |
| `RawPtrNull` | 없음 | — | 형식화된 null 원시 포인터(`ptr::null`·`ptr::null_mut`)를 생성한다. 등록 세트 밖이며 `test_phase2c_box_vec_ptr_json.py`와 `test_diagnostics_catalog.py`에서 확인한다. |
| `RawPtrIsNull` | 없음 | — | 역참조 없이 원시 포인터가 null인지 판정한다. 등록 세트 밖이며 `test_phase2c_box_vec_ptr_json.py`와 `test_diagnostics_catalog.py`에서 확인한다. |
| `RawPtrRead` | 없음 | — | `unsafe` 블록 안에서 null 검사 후 원시 포인터의 단일 `Copy` 원소를 읽으며(`*p`), null이면 `panic.null`을 낸다. 등록 세트 밖이며 `test_phase2c_box_vec_ptr_json.py`와 `test_diagnostics_catalog.py`에서 확인한다. |
| `RawPtrWrite` | 없음 | — | `unsafe` 블록 안에서 null 검사 후 가변 원시 포인터에 단일 원소를 쓰며(`*p = v`), null이면 `panic.null`, 대입 시 `mir.bind`를 낸다. 등록 세트 밖이며 `test_phase2c_box_vec_ptr_json.py`와 `test_diagnostics_catalog.py`에서 확인한다. |
| `SliceFromRawParts` | 없음 | — | `unsafe` 블록 안에서 검증된 비-null 원시 포인터와 `usize` 길이로 `&[T]`·`&mut [T]` 슬라이스를 생성하며, 잘못된 포인터나 범위에는 `panic.null`·`panic.index`를 낸다. 등록 세트 밖이며 `test_phase2c_box_vec_ptr_json.py`와 `test_diagnostics_catalog.py`에서 확인한다. |
| `SecretNew` | 없음 | — | `str`·`Bytes`·정수 스칼라·`[u8; N]`으로부터 힙 고정 `Secret<T>` 핸들을 생성하고 이동된 원본 버퍼를 즉시 소거한다(`CL-43`). 등록 세트 밖이며 `tests/claims/CL-43/`·`test_phase3_secret_phi_dogfooding.py`·`test_diagnostics_catalog.py`에서 확인한다. |
| `SecretCtEq` | 없음 | — | 두 `Secret<T>` 값을 `salus_rt_crypto_ct_eq_n`으로 상수 시간 비교한다. 등록 세트 밖이며 `tests/claims/CL-43/`·`test_phase3_secret_phi_dogfooding.py`·`test_diagnostics_catalog.py`에서 확인한다. |
| `SecretByteLen` | 없음 | — | 평문 바이트를 노출하지 않고 `Secret<T>` 페이로드의 바이트 길이를 반환한다. 등록 세트 밖이며 `test_phase3_secret_phi_dogfooding.py`와 `test_diagnostics_catalog.py`에서 확인한다. |
| `SecretTryMlock` | 없음 | — | 고정 `Secret<T>` 버퍼에 최선형 POSIX `mlock`을 시도하며 OS 한도가 거부해도 패닉 없이 `false`를 반환한다. 등록 세트 밖이며 `test_phase3_secret_phi_dogfooding.py`와 `test_diagnostics_catalog.py`에서 확인한다. |
| `PatientIdNew` | 없음 | — | `str` 또는 `Phi<str>`의 ASCII 공백을 정규화해 불투명 `PatientId` 핸들을 생성한다(`CL-04`). 등록 세트 밖이며 `tests/claims/CL-04/`·`test_phase3_secret_phi_dogfooding.py`·`test_diagnostics_catalog.py`에서 확인한다. |
| `PatientIdEq` | 없음 | — | 두 `PatientId` 값을 상수 시간 비교하며 빈 식별자는 안전 차단(`false`)한다. 등록 세트 밖이며 `tests/claims/CL-04/`·`test_phase3_secret_phi_dogfooding.py`·`test_diagnostics_catalog.py`에서 확인한다. |
| `PatientIdIsEmpty` | 없음 | — | 내용을 노출하지 않고 정규화된 `PatientId`가 비어 있는지 확인한다. 등록 세트 밖이며 `test_phase3_secret_phi_dogfooding.py`와 `test_diagnostics_catalog.py`에서 확인한다. |

## 패닉 종류와 가드 변형

등록 패닉은 아래 여섯 개다. 측정기는 적중 이름과 소스 위치, 패닉 전 효과, 허용된 정리, 마지막 진단과 종료 상태 1을 각각 대조한다. VM의 `fail`·디버거 패닉 분류와 네이티브의 검사·오류 보고 경로에는 적중을 내지 않는 경우도 있다. 같은 `E_RUNTIME`이나 적중 이름을 쓰는 변형은 개별 증거로 읽는다. [계획과 측정기](../../review/g2-coverage/measure.py) · [VM](../../compiler/prototype/mir_vm.cpp) · [LLVM 생성기](../../compiler/prototype/mir_llvm.cpp) · [네이티브 오류·정리](../../compiler/prototype/native_owned.cpp)

| 패닉 또는 가드 | 등록 직접 관측 | 별도 회귀와 남은 범위 |
|---|---|---|
| i32 0으로 나누기 | `panic.integer-div-zero` · `div-zero`에서 피연산자 출력 두 줄 뒤 나눗셈 위치와 진단 | `test_i32_oracle_grid_in_every_engine`은 여러 분자와 실패 뒤 실행 금지까지 대조한다. f64 0 나눗셈은 별도다. |
| i32 넘침 | `panic.integer-overflow` · `overflow-add`의 덧셈 | 같은 ID를 쓰는 빼기·곱하기·최솟값을 −1로 나누기·최솟값 부정은 `test_numeric_comparisons_checked_boundaries_and_recursion`과 정수 오라클의 별도 사례다. |
| 배열 첨자 | `panic.index` · `out-of-bounds`에서 길이와 같은 첨자로 읽기 실패 | `test_array_bounds_stop_at_the_bracket_for_signed_and_empty_indices`는 음수·최솟값·빈 배열·최대 길이, 단위 `mir_guards`는 마지막 유효 첨자도 대조한다. `TakeElement`는 검사 ID를 공유하고, 단위 `mir_projections`는 유효한 `for` 이동과 해제를 검증한다. 일반 소스 인덱싱과 내부 이동을 따로 센다. |
| 진입 조건 | `panic.pre` · `precondition`의 거짓 진입 조건, 본문 출력 없음 | `test_drop_order_contracts_units_and_coordinates`의 성공·실패 계약 사례와 `test_recursion_depth_boundaries`의 계약 안 호출 한도는 별도다. |
| 반환 조건 | `panic.post` · `postcondition`의 본문 출력 뒤 거짓 반환 조건 | `test_timeout_cleans_partial_construction_and_skips_cancelled_postconditions`는 취소된 호출이 반환 조건과 정상 흐름을 건너뛰는지를 본다. |
| 단언 | `panic.assert` · `unwind-assert`의 거짓 단언과 가드 두 개의 정리 | `test_panicking_destructor_finishes_children_and_a_second_panic_stops_cleanup`은 정상 소멸 중 첫 패닉에서 남은 정리를 수행하고, 언와인드 중 두 번째 패닉에서 추가 정리를 멈추고 두 번째 패닉 위치·진단으로 끝나는지를 대조한다. |
| f64와 환산·거리 | 등록 패닉 ID 없음. `mir.arithmetic`은 연산 도달 적중이다. | 런타임 진단 표가 +0 나눗셈·비유한 리터럴·비유한 산술·단위 환산·거리를 세 실행 경로에서 검사한다. `test_numeric_comparisons_checked_boundaries_and_recursion`은 −0과 산술도, `test_array_units_conversions_and_protected_elements`와 `test_distance_preserves_extreme_magnitudes_and_reports_overflow_before_cleanup`은 각각 환산 위치와 거리 패닉 전후 효과를 대조한다. |
| 입력·바이너리 I/O | 등록 패닉 ID 없음 | `test_invalid_utf8_input_panics_at_read_and_unwinds_live_resources`는 잘리거나 잘못된 UTF-8과 해제 순서를 본다. 필수 `mir_input`은 VM의 입력 스트림에, `test_native_input_stream_failure_is_distinct_from_eof`는 생성한 네이티브 진입점의 표준 입력에 상태를 주입한다. `badbit`, EOF 없는 `failbit`, `badbit\|eofbit`는 읽기 위치의 패닉·이전 출력·정리와 대조한다. `failbit\|eofbit`에 새 바이트가 없으면 빈 문자열, 개행 없는 유효한 마지막 줄은 그대로, 다음 EOF에서는 빈 문자열인지 확인한다. 범위 밖 `TextField`도 빈 문자열을 반환한다. 상태 주입과 실제 OS 파일·장비 오류, `LiveIo` 오류·할당 실패의 검증은 범위가 다르다. |
| 호출 한도·태스크 오류 | 등록 패닉 ID 없음 | `test_recursion_depth_boundaries`는 일반·비동기·태스크·잡·계약의 256 한도와 소멸 경로의 288 한도를 대조한다. 채널 비양수 용량, 음수 수면·기한, 교착, 빈 잡 수거와 미수거 잡 상한은 별도 런타임 진단·엔진 시험에 있다. 교착에서는 가장 이른 채널 대기를 우선하고, 없으면 다른 대기의 위치를 고른다. |
| 호스트 자원·내부 실패 | 등록 패닉 ID 없음 | `Scheduler::fail_host`는 풀의 실행 대기·캡처 한도와 워커 등급 불일치를 호스트 한도로 표시한 뒤 `fail`을 통해 `E_RUNTIME`을 낸다. 스코프당 미수거 결과 상한은 호스트 표시 없이 `fail`을 호출한다. 워커 시작 실패는 호스트 한도를 표시하고, 외부 OOM·시그널은 프로세스를 종료시킬 수 있다. 잘못된 MIR에서 `Unreachable`에 진입하면 VM은 내부 오류, 네이티브 IR은 `unreachable` 경로다. 이들 호스트·내부 실패와 비교 경계는 정식 검토에서 판단한다. |

[차등 엔진 시험](../../tests/g2/test_engines.py) · [패리티 표](../../tests/g2/test_engine_parity.py) · [런타임 진단 표](../../tests/prototype/test_diagnostics_catalog.py) · [필수 MIR 단위 시험](../../tests/unit/frontend.cpp) · [텍스트 읽기](../../compiler/prototype/scalar_io.cpp) · [바이너리 I/O 런타임](../../compiler/prototype/native_live_io.cpp)

## 스케줄러 연산과 결과 변형

VM과 네이티브는 스택 태스크 API를 거쳐 스케줄러를 공유한다. `Scheduler::emit`은 지점 ID가 있을 때 적중을 내고 별도로 사건 스트림을 쓴다. 두 엔진의 기록과 사전 기대 순서가 모두 맞아야 통과하며, 공용 스케줄러 결함은 엔진끼리 비교하는 것만으로 드러나지 않는다. [스택 태스크 경로](../../compiler/prototype/task_runtime.cpp) · [네이티브 태스크 래퍼](../../compiler/prototype/native_tasks.cpp) · [스케줄러](../../compiler/prototype/scheduler.cpp) · [등록 결과 대조](../../review/g2-coverage/measure.py)

| 등록 지점 | 직접 적중과 등록 기대 결과 | 별도 회귀 또는 미등록 변형 |
|---|---|---|
| `task.spawn` | 두 채널 실행의 자식 생성 위치와 뒤따르는 송수신 순서 | 여러 자식과 중첩 스코프는 패리티 표의 `nested-scope-join-order`에 있다. CPU 잡 제출은 별도 ID다. |
| `task.scope-join` | 두 채널에서 자식이 끝난 뒤 즉시 합류 | 원자 연산의 대기·정상 깨움과 타임아웃에서 만료 스코프를 다시 합류하는 사건은 등록 사례의 보조 순서로 본다. `ScopeClose`도 합류 위치를 낼 수 있어 합류 적중만으로 닫기 결과를 판정할 수 없다. |
| `task.send` | 두 채널 실행에서 즉시 송신. 수신보다 앞서 버퍼에 넣는 경우와 이미 잠든 수신자에게 넘기는 경우 | 꽉 찬 채널의 송신 대기와 대기 송신자의 FIFO 재개는 `test_channel_backpressure_fifo_and_nested_await_preserve_owners` 사례를 따른다. |
| `task.receive` | 즉시 수신과 송신에 의해 깨워진 뒤 수신, 둘 다 값 7 | 여러 수신 대기자의 FIFO와 여러 채널의 결과는 패리티 표와 별도 회귀에서 본다. 취소된 수신자가 나중에 도착한 값을 가져가지 않는지는 패리티 표 `cancelled-waiters-leave-the-channel`이 확인한다. |
| `task.await-ready` · `task.await-suspend` | 두 채널 사례의 송수신·합류 첫 폴링. 수신은 즉시와 중단으로 갈린다. | 적중은 폴링 상태다. 정상·취소·전역 중단 깨움과 뒤이은 재개는 사건·효과로 구별한다. 하한은 지점마다 등록된 서로 다른 스케줄을 센다. 기존 096c95b 리허설은 송신 대기·합류 대기·잡 수거·수면의 폴링 상태별 하한을 두지 않았다. |
| `task.timer` | `timeout-cancel`에서 기한 3틱과 대기 수면 5틱을 등록하고 시계 3·5틱과 남은 수면의 정상 깨움을 대조한다. | 같은 적중 이름으로 기한·수면의 등록을 표시한다. 이미 지난 수면·기한, 성공해 해제된 기한, 동일 틱의 경합은 패리티 표 `clock-monotonic-and-expired-scope`, `deadline-equal-to-now`, `wake-before-deadline-and-tie`에 있다. |
| `task.cancel` | `timeout-cancel`에서 3틱 기한 만료, 합류·수면의 취소 깨움, 자식의 정리·취소 종료, 부모의 재합류 | 취소 적중은 스코프 사건이다. 개별 `JumpCancelled`·`CancelReturn` 적중은 없다. 별도 시험은 이미 만료한 기한, 중첩·형제 격리, 대기열에서 취소된 송수신자 제거, 취소 정리 중 첫·두 번째 패닉을 대조한다. 자식 패닉의 전역 중단은 별도 경로다. |
| `task.seqcst-store` · `task.seqcst-load` | 한 셀의 저장 우선과 읽기 우선, 소스 위치·순서 및 읽은 값 1·0 | 생성과 `time::now`는 직접 등록 지점이 없다. 채널을 사이에 둔 여러 셀의 효과는 별도 패리티 표, 취소와 정리 중 원자 핸들은 `test_clock_and_atomic_handles_survive_cancelled_cleanup`에서 확인한다. |

`wake`, `finish`, `clock tick`은 사건 스트림으로 관측한다. 취소 깨움(`reason=cancel`)과 전역 중단 깨움(`reason=abort`)은 다르며, 아직 시작하지 않은 작업은 중단 때 실행 없이 폐기할 수 있다. [엔진 시험과 패리티 표](../../tests/g2/test_engines.py) · [독립 기대 결과](../../tests/g2/test_engine_parity.py)

CPU 잡의 `task.spawn-job`, `task.job-start`, `task.collect`는 등록 ID가 없다. 스코프 안 제출·논리 시작·가장 오래된 결과 수거와 빈 수거·미수거 상한·미수거 패닉은 별도 회귀에 있다. 가상 스케줄과 별도로 네이티브 워커 풀의 병렬 실행·클레임·자원 한도는 네이티브 전용 시험에서 본다. 가상 시계에서 같은 효과를 얻는 범위와 실제 워커 수·경합·성능까지 재는 범위를 구분한다. [CPU 잡 회귀 시험](../../tests/g2/test_engines.py)

## 정식 하한을 검토할 때

- 명령 대조표와 위 두 표는 현재 코드에서 보이는 변형의 목록과 근거다. `read_line` 상태 주입은 두 실행 경로에서 확인했다. f64·입력 오류·이중 패닉·취소 깨움·잡 제출/시작/수거에는 별도 회귀가 있고, 정식 사례 등록과 관측 위치 지정은 남아 있다. 실제 OS 입력 오류를 유발하는 환경은 별도로 검토한다. 관측 ID가 없거나 별도 시험에 있다는 이유만으로 정식 비교 범위에서 빠지지 않는다.
- 기술 작업은 비교 후보마다 실제 소스·계측 위치, 독립 기대 효과·결과, 기존 시험의 엔진·스케줄 범위와 누락 변형을 연결하는 것이다. 현 측정기는 미등록 적중을 오류로 보고하므로 등록안을 바꿀 때 수집과 판정도 대조한다. 변형별 최소 관측 수는 [G2 하한 규칙](g2-coverage.ko.md#정식-시험으로-옮기는-조건)을 적용한다. 호스트 경계와 개별 제외는 `kcenon`이 별도 사전 검토와 재현 근거를 확인하고 [의미 비교 범위](../04-dual-execution.ko.md#46-실행-결과-일치-보장)와 대조해 결정한다. 제외마다 근거, 사전 검토 결과와 판정을 남긴다. `kcenon`이 P2 시작 전에 시험 세트를 고정한다.
- [드리프트 시험](../../tests/g2/test_coverage.py)은 enum과 명령 표의 이름, 계획과 명령 표의 관측 ID를 양방향으로 검사한다. 변형이나 기대 결과에 대한 판단은 별도로 기록한다. [동결 규칙](g2-coverage.ko.md#정식-시험으로-옮기는-조건) · [G0 검토 기록](g0-review.md)
