# G2 MIR 명령과 등록 관측 지점 대조

현재 시제품의 [`mir::Op`](../../compiler/prototype/mir.hpp)를 [로워링](../../compiler/prototype/mir_lower.cpp), [MIR VM](../../compiler/prototype/mir_vm.cpp), [네이티브 LLVM 생성](../../compiler/prototype/mir_llvm.cpp)과 대조했다. 태스크 관측은 두 엔진이 공유하는 [스택 태스크 API](../../compiler/prototype/task_runtime.cpp)와 [스케줄러](../../compiler/prototype/scheduler.cpp)를 함께 대조했다. 등록 범위는 [G2 계획](../../review/g2-coverage/plan.json)의 16개 사례와 24개 지점이다. [측정기](../../review/g2-coverage/measure.py)는 `--trace-mir`와 `--trace-result`로 소스 위치·효과·결과를 확인하고 동시성 사례에는 `--trace-tasks`를 더한다. 릴리스 산출물의 계측 제거는 [별도 기준](../04-dual-execution.md#452-릴리스-바이너리의-관찰-차단-다섯-겹과-각각의-지위)에서 확인한다.

**직접**은 해당 명령의 실행 또는 검사에 연결한 등록 적중이다. 공용 적중은 표에 적은 사례와 변형의 근거다. **간접**은 실행 소스와 로워링을 따라 특정 효과나 결과와 대응시킨 근거다. 그 명령만 바꿔도 시험이 실패한다는 뜻은 아니다. **없음**은 이 계획에서 명령에 대응시킨 관측이 없다는 뜻이다. 별도 회귀 시험의 증거는 아래에 적었다.

## MIR 명령

| MIR 명령 | 분류 | 등록 지점 | 현재 근거와 한계 |
|---|---|---|---|
| `Integer` | 간접 | — | `branch-true`의 반환값 1, 원자 연산의 초기값 0. 배열 길이와 열거형 태그 같은 내부 상수는 구별하지 않는다. |
| `Float` | 간접 | — | `argument-order`에서 f64 매개변수에 넘긴 리터럴 2·3과 `a * 10 + b`의 결과 23. f64 특수값과 반올림 경계는 별도다. |
| `Boolean` | 간접 | — | `unwind-assert`의 리터럴 false에서 단언 실패. 비교 결과는 `Binary`가 낸다. |
| `String` | 간접 | — | `argument-order`의 left·right 출력과 `drop-normal` 감사의 문자열 리터럴. 동적 문자열은 별도다. |
| `Copy` | 없음 | — | 대입·피연산자 스냅숏·이동 경로의 복사를 따로 확인하지 않는다. `mir.bind`는 Bind에서만 난다. |
| `Bind` | 직접 | `mir.bind` | `argument-order`의 결과 바인딩. 소유값·빌린 슬롯·재바인딩의 변형은 구별하지 않는다. |
| `Unary` | 간접 | — | `timeout-cancel`의 `!completed`와 timeout 출력. 정수 부호 반전 오버플로는 등록 사례에 없다. |
| `Binary` | 직접 | `mir.arithmetic`, `panic.integer-div-zero`, `panic.integer-overflow` | f64 덧셈·곱셈, i32 0 나눗셈·덧셈 오버플로. 비교는 산술 적중을 내지 않는다. `ApplyAffine`·`Distance`도 산술 ID를 쓰며, 정수 오버플로 ID는 `Unary`와 공유한다. |
| `ToFloat` | 없음 | — | i32에서 f64로 변환하는 캐스트에 대한 등록 지점이 없다. |
| `Scale` | 없음 | — | 배율과 아핀 오프셋은 등록 산술 적중으로 관측하지 않는다. |
| `Protect` | 없음 | — | PHI 생성·전파 경로는 등록 세트 밖이다. |
| `MakePoint` | 없음 | — | 좌표 생성은 등록 세트 밖이다. |
| `AffineFlip` | 없음 | — | LPS·RAS 변환 생성은 등록 세트 밖이다. |
| `ApplyAffine` | 없음 | — | 실행기는 `mir.arithmetic`을 쓰지만 그 ID의 등록 사례는 f64 스칼라 산술이다. |
| `Distance` | 없음 | — | `mir.arithmetic`을 공유하지만 등록 사례에는 거리 연산이 없다. |
| `MakeArray` | 간접 | — | `out-of-bounds`는 두 원소 리터럴을 넘긴 뒤 길이 2의 경계에서 실패한다. 원소 순서·수명은 이 결과로 검증하지 않는다. |
| `RepeatArray` | 없음 | — | 반복 생성의 초기화·복제 경로는 등록 세트 밖이다. |
| `IndexArray` | 직접 | `panic.index` | `out-of-bounds`의 i32 읽기 실패만 등록했다. 정상 읽기, 음수·빈 배열, `TakeElement`의 같은 검사 ID는 별도다. |
| `TakeElement` | 없음 | — | 소유 원소 이동 성공은 등록되지 않았다. 경계 검사 ID를 `IndexArray`와 공유한다. |
| `MakeStruct` | 간접 | — | `drop-normal`에서 생성한 Guard의 필드값이 소멸 감사에 남는다. 부분 생성과 열거형 레이아웃은 별도다. |
| `Field` | 간접 | — | `drop-normal`·`unwind-assert`의 소멸자가 `self.label`을 읽어 감사한다. |
| `TakeField` | 없음 | — | 소유 필드 이동과 부분 이동은 등록 세트 밖이다. |
| `Drop` | 직접 | `mir.drop.normal`, `mir.drop.unwind` | 등록 사례는 Guard의 사용자 소멸자를 본다. 적중은 객체 생성 위치를 쓰며 암묵적 패닉 언와인드에서도 난다. 모든 Drop 명령이나 참조 해제를 세지 않는다. |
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
| `Call` | 직접 | `mir.call` | `argument-order`·`nested-call`의 동기 함수 호출. 비동기·계약·재귀 호출마다 하한을 충족했다는 근거는 없다. |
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
| `Site` | 없음 | — | 디버그 로워링 전용이다. 일반 네이티브 로워링은 만들지 않으며 생성기는 이 명령의 별도 동작을 내보내지 않는다. |
| `Unreachable` | 없음 | — | `assert(false)` 뒤에 생성되지만 앞선 패닉에서 멈춘다. 명령의 실행을 근거로 세지 않는다. |
| `MakeRange` | 없음 | — | 닫힌 구간과 반열린 구간 생성은 등록 세트 밖이다. |
| `RangeHasNext` | 없음 | — | 반복의 계속·종료 판정은 등록 세트 밖이다. |
| `RangeTake` | 없음 | — | 범위 진행과 정수 경계는 등록 세트 밖이다. |

## 정식 하한을 검토할 때

- 등록 세트 밖의 후보를 고를 때는 [두 엔진 회귀 시험](../../tests/g2/test_engines.py)의 `test_array_units_conversions_and_protected_elements`, `test_starter_program_and_both_coordinate_transforms`, `test_array_for_moves_each_pattern_and_drops_unvisited_suffix`, `test_i32_ranges_keep_their_bounds_and_stop_at_integer_extremes`, `test_utf8_input_preserves_line_terminators_and_exact_field_boundaries`, `test_native_cpu_pool_overlaps_reuses_and_cancels_workers`의 입력과 단언부터 확인한다. 네이티브 전용 시험과 독립 기대값을 대조하는 두 엔진 시험은 증거 범위가 다르다.
- 별도 패닉·스케줄 경로도 검토한다. 예를 들어 스택 한도와 이중 패닉, 정상·음수·빈 배열 접근, 이미 지난 기한과 동시 기한, 채널 송신 대기·재개, CPU 잡의 시작·수거는 등록 ID의 같은 이름이나 적중 수만으로 판정하기 어렵다. [관찰 범위](../04-dual-execution.md#46-의미-일치-보장)와 맞춰 변형마다 독립 기대값 또는 제외 근거를 남긴다.
- [드리프트 시험](../../tests/g2/test_coverage.py)은 enum과 표의 명령을, 계획과 표의 관측 ID를 양방향으로 대조한다. 명령과 관측 ID 이름의 일치 여부를 검사하는 시험이다. 등록 근거의 타당성, 새로운 패닉·스케줄 경로와 변형, 하한과 제외 사유는 독립 검토자가 판단한다. [동결 규칙](g2-coverage.md#정식-시험으로-옮기는-조건) · [G0 검토 기록](g0-review.md)
