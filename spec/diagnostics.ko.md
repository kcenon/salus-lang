# 문서 예제의 진단 ID

> **언어**: [English](diagnostics.md) | **한국어**

예제의 `// expect-error:` 뒤에는 아래 ID를 쓴다. G0 검사는 ID와 원본 행을 확인한다. 시제품에서 구현한 진단은 현재 명령줄이 지원하는 문법과 타입에서 실행할 수 있다.

| ID | 의미 | 구현 범위 |
|---|---|---|
| `E_SYNTAX` | 소스를 문법에 따라 읽을 수 없음 | `check --max-errors N`은 파싱을 재개할 수 있는 다음 문장·선언의 진단도 보고한다. [두 오류를 재현하는 예제](../docs/usage.ko.md#여러-진단을-한-번에-확인하기) |
| `E_NAME` | 이름을 해석할 수 없음 | 시제품. 점 경로 import의 끝이 하위 모듈과 공개 항목 양쪽으로 읽히는 모호성도 이 진단이다 |
| `E_MATCH` | 전수 분기 또는 `else` 없는 바인딩의 누락, 도달 불가능한 분기, 빈 정수 범위, 대안의 바인딩 불일치, 계속 진행할 수 있는 `let … else` 실패 블록 | 시제품은 `bool`과 `i32`에서 첫 누락값을, 열거형에서 첫 누락 변형이나 소진성을 확인하지 못한 변형의 페이로드를 보고한다. 문자열은 `_` 분기를 요구하고, `Option`·`Result`는 한정자 없는 `Some`·`None`·`Ok`·`Err` 패턴으로 검사한다. 한정자 없는 다른 이름은 대상 전체를 바인딩하므로 그 뒤의 분기는 도달 불가능으로 보고한다. [정수·불리언](../examples/match.sal) · [열거형](../examples/enum.sal) · [패턴 바인딩](../examples/pattern_bindings.sal) |
| `E_TYPE` | 일반 타입·연산·변환이 맞지 않음 | 시제품은 `if`의 `bool` 조건과 분기 결과 타입, `i32/i64/u8/u16/u32/u64` 리터럴 범위, 지역 `const`의 초기식과 중간 결과, 무손실 `as`, `i64`를 대상으로 하는 `.into()`와 바인딩의 정수 폭을 검사한다. `Result<T, E>`(기본 `Error`와 선언한 오류 구조체·열거형)에서는 처리하지 않고 버린 반환값, 이름에 묶고 읽지 않은 `Result`·소유 퓨처(대안 패턴과 무조건 일치하는 `let … else` 포함, 폐기 표기는 `let _ =` 하나), 읽지 않았을 수 있는 `Result`·소유 퓨처를 담은 지역 `var`에 다시 대입하는 것(모든 경로에서 읽어야 덮어쓸 수 있다)과 마지막으로 대입한 값을 그 `var`의 스코프 끝(`return`·`break`·`continue`로 떠나는 경로 포함)까지 읽지 않는 것, 오류 타입이 다른 `?`, 기다리지 않은 비동기 호출과 버린 소유 퓨처를 거부한다. 수치 `as`는 원본 타입의 모든 값이 대상에 정확히 드는 타입 쌍만 받는다. 범위 타입은 범위 밖 상수(`Type::of`)와 이름이 다른 범위 타입의 혼용을, 코드 체계는 `loinc!`·`snomed!`·`kcd!` 리터럴의 철자·체크 숫자와 `Code<…>` 사이의 혼용을 검사한다. `Option<T>`의 문맥 없는 `None`, 튜플의 원소 수·타입 불일치, `f32`와 `f64` 값의 암묵 혼용, 함수·메서드 매개변수가 아닌 자리(반환 타입·구조체 필드)의 공유 구조체·`&PatientId` 타입, `while`·`for` 안의 값 있는 `break`와 값 있는 `break`·값 없는 `break`를 섞은 `loop`, 참조가 아닌 값의 역참조(`*`는 대여한 원소의 패턴이 묶은 `bool`·`i32`·`i64`·`f32`·`f64`만 받는다), 대여한 바인딩이지만 아직 받지 않는 타입의 역참조와 `*r = v` 대입도 이 진단이다. 동기·비동기 함수 모두 이 매개변수를 받는다. 표시 픽셀과 그 밖의 코드 체계는 해당 기능 구현 뒤 검증 |
| `E_UNIT` | 수량의 차원·단위 또는 환산이 맞지 않음 | 시제품의 단위 집합(정규 단위 33종 및 무차원 `1`, 정수 지수, 닫힌 별칭 `mcg`·`mmHg`·`[hnsf'U]`, 의미 단위 `Gy`/`Sv`/`Bq`/`Hz`/`HU`/`SUV`/`Z_EFF`). `f64`·`f32`·`i32`·`i64` 수량의 차원·배율 불일치, 나머지를 잃을 수 있는 정수 수량의 `as`, ISMP 금지 약어(`cc`/`CC`, `U`/`u`, `IU`/`Iu`/`iu`)를 보고한다 |
| `E_SPACE` | 좌표계 또는 변환 방향이 맞지 않음 | 내장 LPS·RAS 및 모듈이나 블록의 명목 마커가 지정하는 `Point3` 좌표계. `Affine` 변환은 내장 LPS·RAS 사이에서 지원한다. [좌표계 규칙](../docs/usage.ko.md#ras와-lps를-맞춰-거리-계산하기) |
| `E_PHI` | 보호된 값을 평문 출력 경로로 전달함 | 시제품의 보호 타입·로그·보간 |
| `E_MOVE` | 소유권 이동 규칙을 위반함 | 시제품은 사용자 구조체와 그 배열의 이동 후 사용, 조건부·부분 이동, 소멸자가 있는 구조체에서 소유한 필드를 꺼내는 식을 검사한다. 값 수신자 `self` 메서드, 튜플 분해, `Vec`의 `remove`, 구조체 갱신 리터럴, `move` 클로저와 `async move` 블록의 캡처, `Option`·`Result` 페이로드의 이동도 같은 규칙을 따른다. 비동기 함수를 기다리는 동안 공유로 빌려준 인자(수신자, `&Vec<T>`·`&Arc<T>` 포함)를 뒤 인자에서 이동하거나 재대입하거나 `push`로 바꾸는 경우도 `E_MOVE`다. [가드 예제](../examples/guards.sal) |
| `E_MIR` | 공통 타입 검사를 통과한 소스에 현재 MIR 변환기가 지원하지 않는 구문이나 타입이 있음 | `run --engine mir`, `emit-llvm`, `build`에서 위치를 보고한다. [두 엔진 실행 범위](../docs/usage.ko.md#같은-소스를-mir과-네이티브로-실행하기) |
| `E_AST` | 공통 타입 검사를 통과한 소스가 동결된 AST 인터프리터의 기능 집합을 벗어난 신규 기능을 사용함 | `run --engine ast`, `replay --engine ast`, `test --engines=ast`에서는 프로그램 출력 전에, `repl --engine ast`에서는 셀을 커밋하기 전에(이전 바인딩 유지) 위치를 보고하고 사용할 엔진(`--engine mir` / 기본 `salus run`, 기본 `salus repl`, `salus build`, `salus repl --engine native`)을 안내한다. [ADR-017](../docs/adr/adr-017-execution-engine-consolidation.ko.md) |
| `E_LIFETIME` | 참조가 소유자보다 오래 남음 | 시제품은 지역 `String` 대여의 반환 및 소유자의 블록 밖 탈출을 진단한다. |
| `E_BORROW` | 공유 대여와 배타 대여가 충돌하거나, 1차 대여 검사에서 지원하지 않는 스코프 밖 지역값 대여를 사용함 | 시제품은 공유 대여 중인 `String`의 이동·재할당과 참조 보관 제한을 검사한다. 동기 `&mut self`와 직접 기다리는 비동기 `&self` 수신자가 인자 계산과 겹치는 경우, 비동기 함수를 기다리는 동안 공유로 빌려준 인자를 `&mut self` 메서드 호출처럼 가변으로 빌려 쓰는 경우, 공유 구조체 대여를 자식 태스크로 넘기는 `spawn`, 공유 매개변수의 인자가 아닌 자리에서 만든 공유 구조체·`&PatientId` 대여(`let r = &s;`), 공유 순회 중인 `Vec`의 변경, 빌린 `&PatientId`의 값 전달·반환·저장, 대여한 값에서 복사할 수 없는 값(구조체·문자열·열거형)을 `*`로 꺼내는 것, 캡처하지 않는 클로저와 비동기 클로저의 바깥 지역값 사용도 보고한다. `requires borrowck-2` 예제에 붙은 이 기대값은 1차 검사에 한한다. |
| `E_PROFILE` | 선택한 안전 등급의 정적 규칙을 위반함 | 프로토타입 정적 검사(`#![safety_class(A|B|C)]`, `#[init]`, `#[bounded(N)]`, 모듈 import 계층, 제품 코드의 `dev::`/`#[test]` 호출 금지, AST·MIR·LLVM·REPL 전반의 타입 검사 전 안전 프로파일 금지, `typeck`·`mir_llvm.cpp`의 Class C `async`·단독 부동소수점·재귀·정적 박싱 배열/객체·`#[derive(Clone)]` 힙 복제·초기화 후 동적 할당 금지 규칙); Class C의 `unsafe` 블록은 `E_TYPE`, 금지된 평문 네트워크 프리미티브는 `E_PHI`로 진단됩니다. 제품 임상 인증은 로드맵 범위입니다. |

문서 검사 전용 `E_DOC_FRAGMENT`는 `{ ... }`로 선언한 구조체의 필드를 읽거나 초기화하는 위치에서 보고한다. 필드 선언을 보완하거나 문서 블록의 `fragment` 표지에 사유와 검토자를 적는다. [문서 검사](../tools/doccheck/README.ko.md#시제품에서-타입-검사하기)

`main() -> Result<void>`가 `Err`로 반환하면 시제품의 진입점은 정리 작업 뒤 표준 오류에 `salus: [E_MAIN_ERR] main returned Err`를 쓰고 종료 코드 1을 낸다. 문구는 고정되어 있으며 오류의 페이로드와 반환 위치를 출력하지 않는다. 실행 기록은 이를 위치를 가진 패닉과 별개의 반환 결과로 남긴다. [진입점의 결과](../docs/usage.ko.md#진입점의-결과)

시제품의 `E_RUNTIME`은 정적 검사를 통과한 프로그램의 실행 오류에 사용한다. 정수형의 0 나눗셈이나 산술 오버플로는 해당 연산자에서 이 진단을 낸다. 나머지 `%`는 `/`와 같은 조건에서 같은 진단을 낸다. 오른쪽이 0이면 정수 0 나눗셈 오류이고, 부호 있는 정수(`i32`·`i64`)의 `MIN % -1`은 `%` 오버플로를 낸다. `%`는 같은 정수 타입(`i32`·`i64`·`u32`·`u64`)의 단위 없는 피연산자 두 개에 적용하며, 그 밖의 피연산자는 `check`에서 `E_TYPE`(정수 수량은 `E_UNIT`)이다. 대상 정수 범위를 벗어난 정수 리터럴은 정적 진단 `E_TYPE`으로 보고한다. [실행 예제](../docs/usage.ko.md#부호-있는-32비트-정수로-계산하기)

`E_RUNTIME`의 행·열은 다른 진단과 같이 유니코드 스칼라 값으로 센다(VS Code에는 UTF-16 열로 바꿔 보낸다). 빌드한 실행 파일의 실행 기록(`--record`)과 `run --record`는 이 진단의 파일 번호·행·열을 그대로 담고, 재생은 같은 위치를 대조한다. 함수 본문을 바꾼 기록하는 디버그 세션(여러 판 기록)도 같으며, `replay --sources-from`은 기록한 판을 그 정지에서 다시 적용한 뒤 같은 위치를 대조한다(패닉 정지에서 적용한 리로드 포함). [여러 판 기록의 재생](../docs/usage.ko.md#판별-원문을-저장하고-여러-판-기록을-재생하기) 디버그 세션이 패닉 정지(`panic on`)에서 끝나기 전에 멈췄으면 그 패닉은 확정하지 않았으므로 중단 기록에 결과로 담지 않는다. 그 기록의 재생도 같은 패닉 정지(종류·파일·행·열)에서 멈추고, 정리 작업과 이 진단 없이 끝난 자리의 한 줄과 종료 코드 0으로 끝난다. 그 한 줄의 경로에 있는 LF·CR은 공백으로 바꾼다. [중단 기록의 재생](../docs/usage.ko.md#중단한-디버그-세션의-기록을-그-자리까지-재생하기) 네이티브 CPU 워커 풀의 한계(받는 워커가 없는 잡 등급, 잡 256개, 캡처 64 MiB, 풀 시작 실패)와 태스크 스레드를 시작하지 못하는 호스트 실패도 `E_RUNTIME`으로 보고하지만, 재생이 같은 결과를 낸다고 약속할 수 없는 실패(풀의 한계는 기준 실행기 AST·MIR·`--job-workers 0`에 없고, 호스트 실패는 그때의 호스트 자원에 달렸다)이므로 기록하지 않고 진단 뒤에 그 이유를 한 줄 덧붙인다. [빌드한 실행 파일의 기록](../docs/usage.ko.md#빌드한-실행-파일의-실행-기록)

함수의 진입·반환 조건이 거짓이면 각각 `pre`, `post` 위치에서, 본문의 단언이 거짓이면 `assert` 위치에서 `E_RUNTIME`을 보고한다. 조건식에서 출력하거나 `bool` 이외의 일반 값을 쓰면 `check`에서 `E_TYPE`을 보고한다. [함수 계약 예제](../docs/usage.ko.md#함수에-계약-붙이기)

배열 첨자의 일반 타입이 `i32`와 다르면 `check`에서 `E_TYPE`을 보고한다. 첨자가 음수이거나 배열 길이 이상이면 `run`에서 해당 첨자의 여는 대괄호를 가리키는 `E_RUNTIME`을 보고한다. `Vec`의 첨자 읽기 `v[i]`도 같은 위치에서 `Vec index out of bounds`를 보고한다. 이동 전용 원소를 첨자로 꺼내면 `E_MOVE`다. [배열 경계 예제](../docs/usage.ko.md#고정-길이-배열에서-원소-읽기)

`Channel<T>`(`Channel<i32>` 등)에 다른 타입의 값을 보내면 `check`에서 `E_TYPE`을 보고한다. 용량이 0 이하이거나 채널을 기다리는 태스크를 깨울 실행이 남지 않으면 `run`에서 `E_RUNTIME`을 보고한다. [채널 예제](../docs/usage.ko.md#채널의-수신-순서-확인하기)

`time::sleep_until`과 `task::timeout_at`은 절대 틱을 `i32`로 받는다. 타입이 다르면 `check`에서 `E_TYPE`을, 실행 시 값이 음수이면 해당 호출 위치에서 `E_RUNTIME`을 보고한다. 기한이 정상적으로 만료된 스코프는 `false`를 반환한다. [타임아웃 예제](../docs/usage.ko.md#가상-시계로-타임아웃-재현하기)

`AtomicI32`에 `bool`을 저장하거나 계약 조건에서 원자적 읽기·쓰기를 수행하면 `check`에서 `E_TYPE`을 보고한다. 생성자나 `.store()`에 보호된 `Phi<str>`를 넘기면 `E_PHI`를 보고한다. [원자 연산 예제](../docs/usage.ko.md#원자적-읽기의-반환값-확인하기)

`io::read_line()`이 잘못된 UTF-8을 읽거나 입력 스트림에서 오류가 나면 호출 위치의 `E_RUNTIME`을 보고한다. 계약이나 `assert` 조건식에서 직접 또는 간접으로 읽으면 정적 검사에서 `E_TYPE`이 발생한다. 보호된 값을 `text::field` 등 일반 문자열 연산에 전달하면 `E_PHI`가 발생한다. [실행 중 표준 입력 읽기](../docs/usage.ko.md#실행-중-표준-입력에서-읽기)

MIR(`salus run`) 또는 AST(`salus run --engine ast`) 인터프리터에서 `extern "C"` FFI 함수를 호출하면 호출 인자를 왼쪽에서 오른쪽으로 평가한 뒤 호출 위치에서 `E_RUNTIME`(``extern "C" call `<이름>` requires native compilation (salus build); AST/MIR interpreters do not execute C FFI``)으로 fail-closed 중단한다. `salus build`로 빌드한 네이티브 바이너리만 `extern "C"` 대상을 링크·실행한다. [표준 라이브러리 엔진 호환성 매트릭스](../docs/guide/stdlib.ko.md#실행-엔진-호환성-매트릭스-3-엔진-16종-vs-네이티브-ffi-8종)

입력 경계를 담은 기록에 `replay --engine ast`를 지정하면 프로그램 효과 전에 종료 코드 2로 거부한다. 완주 기록의 문구는 `salus: a recording with input boundaries replays only with the MIR engine`이다. 중단·여러 판 기록의 MIR 제한에는 기존 문구를 쓴다. 범위나 순서가 잘못된 경계는 `invalid or unsupported recording`으로 거부하고, 재생 중 필요한 경계에 이르지 못하면 기존 입력 불일치 문구를 쓴다. [입력 경계의 기록과 재생](../docs/usage.ko.md#eof를-본-뒤-입력이-늘어난-세션)

## 프로젝트 파일과 검증 진단

`.salproj`의 지원 지시어(`entry`, `checks`, `requirements`, `runtime_backend`, `kcenon_adapters`, `report`, `report_format`, `data`)에 오타가 있거나, 알 수 없는 키를 적거나, 같은 지시어를 두 번 쓰면 `E_PROJECT`가 선언 위치를 가리킨다. 문자열이나 주석 자체를 읽을 수 없으면 Salus 렉서의 `E_SYNTAX`가 나온다. `salus project --check 파일.salproj`로 선언만 검사하고, `salus check 파일.salproj`로 시작 소스까지 검사한다.

`run`이나 `verify`가 프로젝트 선언 파일을 읽을 수 없으면 `E_PROJECT_IO`와 종료 코드 2가 나온다. `project --check`에서 파일을 열 수 없는 경우에도 종료 코드는 2다. 선언의 문법 오류, 소스의 타입 오류와 테스트 단언 실패는 1이다. `salus verify`에서 `E_TRACE_IMPLEMENTATION`이나 `E_TRACE_TEST`가 나오면 보고한 ID의 구현과 검증 함수 연결을 확인한다. 중복된 `#[test("ID")]`나 외부 증적 `test_id`는 `E_TRACE_DUPLICATE_TEST_ID`, 형식이 잘못된 `--evidence` 보고서는 `E_TRACE_EVIDENCE`, 미등록 ID를 검증하는 외부 증적은 `E_TRACE_EVIDENCE_UNKNOWN_ID`, 실패한 외부 증적 항목은 `E_TRACE_EVIDENCE_FAILED`를 낸다. `E_TEST_NONE`은 검사 대상에 실행할 테스트가 없다는 뜻이다. `test --project`의 선언 파일을 읽을 수 없을 때도 `E_PROJECT_IO`와 종료 코드 2다. 대상이 그 프로젝트의 `entry`나 `checks` 범위 밖이면 진단 코드 없이 사용법 오류(종료 코드 2)로 거부한다. [재현 가능한 예제](../examples/traceability.salproj)

## 로컬 모듈 진단

`import a.b;`, `import a.b as alias;`, `import a.b.{name};`, `import a.b.*;`는 시작 소스(`.salproj`에서는 `entry`)가 있는 디렉터리의 `a/b.sal`을 읽는다. 별칭으로 가져온 모듈을 마지막 성분으로 참조하면 `E_NAME` 진단이 그 파일의 별칭을 안내한다. 아래 진단은 원인이 있는 파일의 행·열을 가리키며, `check`·`run`·`build`·`emit-llvm`·`test`·`trace`에서 같다. 정적 진단이 나면 프로그램 출력 없이 종료 코드 1로 끝난다. [재현 예제와 명령](../docs/usage.ko.md#여러-파일을-모듈로-나누어-호출하기)

| 코드 | 위치 | 원인 |
|---|---|---|
| `E_MODULE_NOT_FOUND` | 가져오는 파일의 `import` 이름 | 모듈 뿌리 아래에 해당 `.sal` 파일이 없거나 읽을 수 없다. 메시지에 찾은 경로가 나온다. |
| `E_MODULE_NAME` | 가져온 파일의 `module` 이름 | 파일이 import 이름과 다른 모듈 이름을 선언했다. 대소문자도 구별한다. |
| `E_MODULE_CYCLE` | 순환을 닫는 `import` | 가져오는 중인 모듈을 다시 가져왔다. 시작 소스의 모듈 이름을 가져오는 경우도 순환이다. 메시지에 순환 경로가 나온다. |
| `E_MODULE_QUALIFIER` | 충돌한 별칭 또는 `import` 이름 | 로컬 모듈의 한정자(별칭 또는 마지막 성분)가 같은 파일의 다른 import와 겹치거나, `io`·`text`·`time` 같은 내장 이름 공간이거나 그 파일의 구조체·열거형 이름 또는 선택해 가져온 이름과 같다. |
| `E_MODULE_PRIVATE` | 재수출할 이름, 호출, 타입 표기, 리터럴, 필드 읽기, 변형 생성·바인딩 위치 | 원래 모듈의 비공개 이름을 가져오거나 재수출하려 했다. 다른 모듈의 `export`하지 않은 함수를 부르거나 `export`하지 않은 구조체·열거형을 `한정자::이름`으로 썼다. 다른 모듈 구조체의 비공개 필드를 읽거나, 비공개 필드가 있는 구조체를 리터럴로 만들었다. 비공개 타입(배열 안 포함)이 공개 함수의 매개변수·결과, 공개 필드, 변형 페이로드를 거쳐 그 모듈 밖의 값이 되는 위치다. 그런 서명·필드의 선언 자체와 쓰지 않는 공개 함수, `_`로 버린 페이로드는 오류가 아니다. |
| `E_MODULE_UNSUPPORTED` | `import`, 호출, 연산 위치 | `std`·`med` 라이브러리에 별칭을 붙이거나 그 이름을 선택해 가져오거나 재수출하려 했다. 디렉터리 없는 이름의 표준 입력 검사(`--stdin editor.sal`), `repl`, `trace --impact`처럼 아직 모듈 파일을 구별하지 못하는 경로다. `debug --editor`(`--record` 포함)는 소스 목록 판을 승인하지 않은 이전 편집기 클라이언트가 `go`를 보낼 때도 프로그램 효과 전에 시작 소스의 첫 로컬 import에서 이 진단으로 끝내며, 기록하는 세션이면 기록 파일과 키를 만들지 않는다. 일반 `debug`(터미널과 승인한 편집기, `--schedule`·`--schedule-path`·`--input`·`--trace-mir` 포함), 연결한 파일 묶음을 v2로 기록하는 디버그 세션 `debug --record`, 디버거 없는 `run --record`와 `replay`(v2 기록), 저장한 v2 기록의 읽기 전용 디버거 재생 `replay --debug`(같은 소스 목록 판 1을 쓰며, 승인하지 않은 편집기 클라이언트는 위와 같이 이 진단으로 끝난다), 여러 판 기록의 편집기 재생 `replay --sources-from DIR --debug --editor`(시작하는 `go`에서 두 단계를 차례로 본다. 소스 목록 판 1을 승인하지 않은 클라이언트는 다른 연결 세션과 같이 이 진단과 종료 코드 1로 끝나며, `sources 1`보다 먼저 보낸 `revisions 1`은 무시하므로 그것만 보낸 클라이언트도 같다. 소스 목록은 승인했지만 리비전별 소스 표 판 1을 협상하지 않은 클라이언트는 진단이 아닌 재생 거부 문구와 종료 코드 2로 끝난다. 어느 쪽도 프로그램 효과 전이다), `--trace-mir` 자체와 가져온 모듈 안의 `async fn`·`.await`·태스크 스코프·`spawn`·CPU 잡·채널·타이머·원자 변수·시계 연산은 이 진단의 대상이 아니다. 연결한 일반 디버그 세션과 기록하는 디버그 세션의 `reload`는 함수 본문을 새 판으로 적용하고(기록하는 세션은 적용한 판마다 교체 지점을 남긴다), 거부할 때도 진단이 아니라 사유 코드(파일 묶음 `modules`, 선언 `interface`, 검사 실패 `compile`의 파일·행·열과 코드 등)로 답한다. 판을 협상하지 않은 편집기 클라이언트는 `linked`, v2 기록의 디버거 재생은 `replay-linked`, 스케줄 경로를 고정한 세션은 `replay` 사유다. |

이름을 선택하는 import에서 없는 이름을 지정하거나, 선택 이름이 다른 선언·가져오기·내장 이름과 겹치면 `E_NAME`이 나온다. 한정자가 그 파일의 import가 아니면 역시 `E_NAME`이다. 함수 호출, 타입 표기(`model::Sample`), 리터럴과 변형 경로(`model::Event::Idle`)에서 같고, `match`·`if let`·`let ... else` 같은 패턴의 변형 경로도 패턴 위치의 `E_NAME`이다. 검사하는 값이 그 모듈의 열거형이어도 패턴 진단은 기대 타입과 정의 모듈을 드러내지 않고 직접 import를 안내한다. 다른 소스가 가져와 연결된 모듈이어도 같은 메시지를 내며, 그 모듈이 있다는 사실을 알리지 않는다. 직접 가져온 모듈에 없는 함수를 부르면 `E_NAME`, 한정자 없이 부른 이름을 직접 가져온 모듈이 공개하면 메시지가 한정자를 붙인 호출을 알려 준다. 한정자 없는 타입·열거형 이름(`Event`, `Event::Idle`)도 같은 방식으로 `model::Event`를 알려 준다. 경로의 첫 이름이 이 파일의 import 한정자이면 그 모듈의 항목으로만 해석하며, 다른 모듈이 같은 이름의 열거형을 공개해도 그 힌트를 내지 않는다. 직접 가져온 모듈에 없는 구조체·열거형은 `E_NAME`, 구조체 이름 뒤에 변형을 붙인 경로(`model::Sample::Idle`)는 `E_TYPE`이다. 이름이 같은 다른 모듈의 타입을 섞어 쓰면 `E_TYPE` 메시지가 두 타입을 정의 모듈 이름으로 구별하고(`clinic.model::Sample`과 `lab.specimen::Sample`), 각 선언의 모듈과 행을 덧붙인다. 가져온 모듈의 실행 오류(`E_RUNTIME`)도 AST·MIR·네이티브에서 그 모듈의 경로로 보고한다. 채널 용량, 음수 tick·기한, 빈 `join_next`, 자식 태스크·CPU 잡의 실패와 교착 상태도 같으며, 교착 상태는 스케줄러가 고른 대기 연산의 파일·행·열이다.

`export import a.b.{item as name};`에서 `item`이 대상 모듈에 없거나 대상이 같은 이름의 공개 함수와 공개 타입을 모두 내보내면 `item` 위치의 `E_NAME`이다. 공개 이름 `name`이 이 파일의 다른 재수출이나 함수·구조체·열거형 선언과 겹치면 그 공개 이름 위치의 `E_NAME`이다. [재수출 사용법](../docs/usage.ko.md#로컬-모듈의-공개-이름-재수출하기)

진단이 아닌 `--trace-mir` 적중 줄도 같은 경로를 쓴다. 로컬 모듈을 연결한 프로그램은 MIR VM과 네이티브 모두 `hit {"point":"mir.call","file":1,"path":"lib/check.sal","line":13,"column":9}`처럼 `hit ` 뒤에 한 줄짜리 JSON 객체를 쓰며, `file` 0이 시작 소스이고 `path`는 그 위치의 `E_RUNTIME` 진단이 쓰는 경로와 같다. UTF-8이 아닌 경로 바이트는 16진 표기와 `"pathEncoding":"hex"`로 쓴다. 파일 하나인 프로그램(내장 모듈만 가져온 경우 포함)은 이전 형식 `hit 지점 행:열`을 그대로 쓴다. [적중 형식과 예](../docs/usage.ko.md#연결한-프로그램의-mir-적중-추적)

## 추가 CLI·경고·내부 진단 코드

위 문서 예제용 `E_*` 카탈로그와 `E_MAIN_ERR` 외에 프로토타입 툴체인은 다음 명령줄·린트 경고·내부 신호 코드를 정의합니다:

- **CLI 테스트·추적·영향 분석 진단(`tests/prototype/test_cli_contract.py`)**: `E_TEST_INPUT`, `E_TEST_NONE`, `E_TEST_RESULT`, `E_TEST_DIFF`, `E_TEST_TOOL`, `E_TRACE_IO`, `E_TRACE_EMPTY`, `E_TRACE_INVENTORY`, `E_TRACE_CONFLICT`, `E_TRACE_PUBLIC`, `E_TRACE_IMPLEMENTATION`, `E_TRACE_TEST`, `E_TRACE_DUPLICATE_TEST_ID`, `E_TRACE_EVIDENCE`, `E_TRACE_EVIDENCE_UNKNOWN_ID`, `E_TRACE_EVIDENCE_FAILED`, `E_IMPACT_GIT`.
- **증거 사용적합성 및 봉인 진단 CLI 오류(`compiler/prototype/cli/cli_sbom.cpp`)**: `E_EVIDENCE_USABILITY`(`salus evidence`가 검사하는 `usability_notes` 필수 항목 누락·형식 오류), `E_SEALED_TTL`(`salus seal`/`unseal`의 `1..=90`일 범위 밖 `--retention` 또는 잘못된 보관 메타데이터), `E_SEALED_EXPIRED`(보관 만료 기간이 지난 봉인 진단 번들).
- **정적 린트 및 런타임 경고**: `W_MED_UNSAFE_BLOCK`, `W_MED_FLOAT_EQ`, `W_MED_PHI_REVEAL_TO_OUTPUT`, `W_MED_PLAINTEXT_NO_REASON`, `W_MED_MIXED_SAFETY_CLASS`(`salus lint`, `compiler/prototype/cli/main.cpp`), `W_FP_ENV`(런타임 FFI 부동소수점 환경 변경 경고, `compiler/prototype/runtime/native_runtime.cpp`).
- **내부 디버거 신호**: `E_DEBUG`(`compiler/prototype/mir/mir_vm.cpp`의 MIR VM 조건식 평가 내부 신호로, 디버거 내부에서만 처리되며 포매팅된 사용자 진단으로 출력되지 않음).
