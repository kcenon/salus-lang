# 진단 해결하기

> **언어**: [English](diagnostics.md) | **한국어**

진단은 `파일:행:열: [코드] 설명` 한 줄이다. 행과 열은 1부터 세고, 열은 유니코드 문자 단위다. 이 문서는 코드별로 흔한 원인과 고치는 방법을 정리한다. 코드의 공식 정의는 [spec/diagnostics.md](../../spec/diagnostics.ko.md)에 있다.

```text
dose.sal:4:27: [E_UNIT] cannot add f64[mg] and f64[g]; both measure the same dimension at a different scale and Salus never converts implicitly; convert explicitly with `as f64[mg]`
```

- `check`는 기본으로 첫 오류 하나만 보고한다. `--max-errors N`을 주면 독립된 오류를 최대 N개 보고한다. 서명이 확정된 지역 함수의 본문에 오류가 있으면 그 뒤 문장도 검사한다.
- 정적 진단(아래 "검사 단계")이 있으면 프로그램은 실행되지 않는다. 종료 코드는 1이다.
- `E_RUNTIME`만 실행 중에 난다. 그 전까지의 출력은 그대로 남고 종료 코드는 1이다.

## 검사 단계의 진단

### E_SYNTAX — 문법에 맞지 않는다

| 흔한 원인 | 고치는 법 |
|---|---|
| 파일 첫 줄에 `module 이름;`이 없다 | 첫 선언으로 모듈 이름을 적는다 |
| 식이나 세미콜론이 빠졌다(`total += ;`) | 가리킨 열에서 빠진 것을 채운다 |
| 구조체 리터럴을 `if`·`for` 머리에 바로 썼다 | `(Feed { … })`처럼 괄호로 감싼다 |
| 아직 구현하지 않은 문법을 썼다 | [아직 쓸 수 없는 문법](language.ko.md#아직-쓸-수-없는-문법)을 확인한다 |

### E_NAME — 이름을 찾을 수 없다

철자, 대소문자, `import` 여부를 확인한다. 다른 모듈의 함수는 `모듈마지막이름::함수`로 부른다. 별칭으로 가져왔다면(`import a.b as x;`) 별칭을 써야 한다. `task::Priority`에 없는 등급을 쓴 경우에도 난다.

### E_TYPE — 타입이 맞지 않는다

| 메시지 | 원인과 해결 |
|---|---|
| `cannot assign to immutable binding … declare it with var` | `let`으로 만든 이름에 대입했다. `var`로 선언한다 |
| `operator … needs two i32 operands … got f64 and i32` | 타입을 적지 않은 숫자는 `f64`다. `let n: i32 = 8;`처럼 타입을 적는다 |
| `unused Result; handle it or bind it with let _ =` | `Result`를 받고 버렸다. `match`나 `?`로 처리하거나 `let _ = …;`으로 적는다 |
| ``unused Result bound to `saved` `` · `unused owned future bound to …` | 이름에 묶어 두고 한 번도 읽지 않았다. 그 이름을 `match`·`?`·`.await`로 처리한다. 일부러 버리는 것이면 이름 대신 `let _ = …;`으로 적는다 |
| ``unused Result in `pending` is overwritten`` · ``unused Result assigned to `pending` `` | `var`에 담긴 `Result`를 어떤 경로에서 읽지 않은 채 다시 대입했거나(앞 줄), 마지막으로 대입한 값을 그 `var`를 선언한 스코프의 끝까지, 또는 `return`·`break`·`continue`로 떠나기 전까지 읽지 않았다(뒷 줄). 대입하기 전에 모든 갈래에서 `match`·`?`로 처리하거나 `let _ = pending;`으로 버린다. 반복문에서는 다음 바퀴의 대입 전에 읽어야 한다. 소유 퓨처는 `unused owned future in …`으로 나오고 `.await`로 처리한다 |
| ``discard with `let _ =` `` | `var _ = …;`, `let _ \| _ = …;`처럼 다른 철자로 `Result`나 퓨처를 버렸다. `let _ = …;`으로 적는다 |
| `cannot cast … without losing values` | 원본 타입에 대상이 담지 못하는 값이 있다(`i32 as f32`, `i64 as f64`, `u32 as i32`). 지금 값이 작아도 타입으로 판정한다. 더 넓은 대상(`f64`)을 쓰거나 `try_from`으로 검사한다 |
| `array index expects i32` | 첨자가 `i32`가 아니다 |
| `contract predicate expects bool` | `pre`/`post`/`assert`의 조건이 `bool`이 아니다 |
| 범위 밖 정수 리터럴 | `i32`에 `2147483648`, `u8`에 `256` 같은 값을 줬다 |
| ``constant is outside `HeartRate` range 0..=350`` | 범위 타입의 상수(`HeartRate::of(400)`)가 범위 밖이다. 값을 고치거나, 실행 중에 정해지는 값이면 `HeartRate::new(…)`로 `Result`를 받는다 |
| `expects Code<Loinc> but receives Code<Snomed>` | 코드 체계를 섞었다. 그 자리가 요구하는 체계의 코드를 넘긴다 |
| `a LOINC literal has an invalid Mod 10 check digit` | 코드 철자가 틀렸다. 옮겨 적다 생긴 오타일 가능성이 크니 원본 용어집에서 다시 확인한다 |
| `… is an async function; await the call directly …` | 비동기 함수를 부르고 기다리지 않았다. `.await`를 붙이거나 태스크 스코프에서 `spawn`한다 |
| `expects F but receives G`(범위가 같은 두 범위 타입) | 범위 타입은 이름이 다르면 다른 타입이다. 받는 쪽의 타입으로 다시 만든다 |
| 계약·CPU 잡에서의 출력·입력 | 계약 조건과 `spawn_parallel`로 제출한 함수는 외부 효과를 쓸 수 없다 |

### E_UNIT — 단위가 맞지 않는다

| 상황 | 해결 |
|---|---|
| 차원이 같고 배율이 다르다(`mg`와 `g`) | 한쪽을 `as f64[mg]`로 환산한다. 자동 환산은 없다 |
| 차원이 다르다(`mg`와 `mL`) | 식이 틀렸다. 농도나 밀도처럼 두 차원을 잇는 값을 곱하거나 나눠야 한다 |
| 반환 타입의 단위와 다르다 | 본문의 결과를 반환 단위로 `as` 환산하거나 시그니처를 고친다 |
| 온도점 두 개를 더했다 | 점에는 차이(`K`)를 더한다. 두 점의 차이는 뺄셈으로 구한다 |
| 배열 원소의 단위가 서로 다르다 | 원소를 같은 단위로 맞춘다 |
| `integer unit conversion would divide and could lose a remainder` | 정수 수량을 큰 단위로 환산했다(`i32[ms]` → `i32[s]`). 작은 단위에 맞춰 계산하거나, 반올림을 받아들일 수 있으면 `f64` 수량을 쓴다 |
| `forbidden unit abbreviation 'cc' …; use 'mL' instead` | 금지 약어다. 제안한 UCUM 단위로 바꾼다 |

### E_SPACE — 좌표계가 맞지 않는다

`Point3<Lps>`와 `Point3<Ras>`를 함께 썼다. 메시지가 제안하는 것처럼 한쪽을 먼저 변환한다: `Affine::<Ras, Lps>::flip_xy() * point`.

### E_PHI — 보호 값이 평문으로 나간다

`Phi::new(…)`로 감싼 값을 `io::println`, `log::info`, `f"…"` 보간, 일반 문자열 함수, 문자열 패턴에 넘겼다. 메시지에서 보호 값을 빼고, 처리 상태나 건수처럼 식별 정보가 없는 내용만 남긴다.

### E_MOVE — 이동한 값을 다시 썼다

| 메시지 | 해결 |
|---|---|
| `use of moved value 'x'` | `x`를 함수에 넘기거나, 다른 이름에 대입하거나, `self`를 받는 메서드를 부르거나, 튜플을 분해하거나, `move` 클로저가 가져간 뒤 다시 썼다. 읽기만 필요하면 `&x`로 빌려주고, 함수가 값을 돌려주게 하거나, 이동 전에 필요한 필드를 꺼내 둔다 |
| `loop may move 'x' more than once` | 반복문 안에서 같은 값을 매번 넘긴다. 회차마다 새 값을 만들거나 빌려준다 |

### E_BORROW · E_LIFETIME — 빌린 참조의 규칙을 어겼다

| 진단 | 원인 | 해결 |
|---|---|---|
| `E_LIFETIME` | 지역 값의 참조를 함수 밖으로 돌려주거나 소유자의 블록 밖으로 내보냈다 | 참조 대신 소유하는 값(`String`)을 돌려준다 |
| `E_BORROW` `cannot change … while a shared … reference is live` | 빌려준 동안 소유자를 옮기거나 다시 대입했다 | 참조를 다 쓴 뒤에 옮긴다 |
| `E_BORROW` `a non-capturing closure cannot capture …` | 클로저나 지역 함수가 바깥 지역 변수를 썼다 | 필요한 값을 매개변수로 넘기거나, `move \|…\| …` 클로저로 값을 넘겨준다 |
| `E_BORROW`(메서드 인자) | `&mut self` 메서드의 인자를 계산하면서 같은 수신자의 필드를 읽거나 바꿨다 | 필요한 값을 먼저 지역 변수에 읽어 둔 뒤 호출한다 |
| `E_BORROW` `cannot change a Vec while it is borrowed for iteration` | `for x in &values` 안에서 같은 `Vec`를 `push`·`remove`했다 | 순회가 끝난 뒤에 바꾸거나 `retain`을 쓴다 |
| `E_BORROW` ``cannot move … out of a shared borrow with `*` `` | 대여한 원소를 맞춘 패턴이 묶은 구조체·문자열이나 빌린 열거형 자체를 `*`로 꺼내려 했다 | 필드를 읽거나 공유 매개변수로 넘긴다. `*`는 `bool`·`i32`·`i64`·`f32`·`f64` 바인딩에만 쓴다. 참조가 아닌 값의 `*`는 `E_TYPE` ``cannot dereference … that is not a reference``, 대여한 바인딩이지만 아직 받지 않는 타입(`u8`, 범위 타입, `str` 등)의 `*`는 `E_TYPE` ``dereferencing borrowed … is not supported yet``이다 |
| `E_BORROW`(그 밖) | 참조를 구조체에 보관하거나 태스크에 넘기는 등 1차 대여 검사가 아직 받지 않는 형태다 | 값을 넘기거나 소유권을 이동한다 |

### E_MATCH — 패턴이 모든 경우를 다루지 않는다

| 메시지 | 해결 |
|---|---|
| `non-exhaustive match: missing 5` · `missing Job::Held` | 알려 준 값이나 변형을 처리하는 분기를 더한다. 가드(`if`)가 붙은 분기는 가드가 거짓일 때를 따로 받아야 한다 |
| `missing other strings` | 문자열 `match`에는 `_ =>` 분기가 필요하다 |
| `unreachable match arm` | 앞 분기가 이미 다 받는다. 순서를 바꾸거나 지운다. 앞 분기에 `Idle =>`처럼 열거형 이름 없는 변형을 썼다면 그것이 모든 값을 받는 이름 바인딩이 된 것이다. `Job::Idle`로 고친다(`Some`·`None`·`Ok`·`Err`만 이름을 생략할 수 있다) |
| `the else block of a pattern binding must exit` | `let … else { }`의 블록이 `return`·`break`·`continue`로 끝나야 한다 |

### E_MIR — MIR 변환기가 아직 지원하지 않는다

`check`와 AST 실행은 되지만 `run --engine mir`, `build`, `debug`가 그 구문을 아직 MIR로 변환하지 못한다. AST 실행(`salus run`)을 쓰거나, 가리킨 위치의 구문을 지원하는 형태로 바꾼다.

## 모듈과 프로젝트의 진단

| 코드 | 원인 | 해결 |
|---|---|---|
| `E_MODULE_NOT_FOUND` | `import a.b;`에 해당하는 `a/b.sal`이 모듈 뿌리 아래에 없다 | 메시지에 나온 경로에 파일이 있는지, 시작 소스의 위치가 맞는지 확인한다 |
| `E_MODULE_NAME` | 파일의 `module` 선언이 import한 이름과 다르다(대소문자 구별) | 둘을 같게 맞춘다 |
| `E_MODULE_CYCLE` | 모듈이 서로를 가져온다 | 공통 부분을 세 번째 모듈로 뺀다 |
| `E_MODULE_PRIVATE` | 다른 모듈의 `export`하지 않은 이름이나 비공개 필드를 썼다 | 정의에 `export`를 붙이거나 공개 함수를 거친다 |
| `E_MODULE_QUALIFIER` | 한정자(별칭이나 마지막 이름)가 다른 import나 내장 이름(`io`, `text` 등)과 겹친다 | `import … as 다른이름;`으로 별칭을 준다 |
| `E_PROJECT` | `.salproj`의 지시어 철자가 틀렸거나 두 번 썼다 | `entry`, `checks`, `requirements`를 한 번씩 쓴다 |
| `E_PROJECT_IO` | `.salproj` 파일을 읽을 수 없다(종료 코드 2) | 경로를 확인한다 |

## 테스트와 추적의 진단

| 코드 | 원인 | 해결 |
|---|---|---|
| `E_TEST_DIFF` | 같은 테스트의 결과가 AST·MIR·네이티브에서 다르다 | 컴파일러의 결함일 가능성이 크다. 소스와 세 출력을 함께 보고한다 |
| `E_TEST_NONE` | 선택한 범위에 `#[test]`가 없다 | 테스트를 더하거나 경로·`--filter`를 확인한다 |
| `E_TRACE_IMPLEMENTATION` | 목록의 요구사항 ID에 `#[req]`·`#[risk_control]` 구현이 없다 | 구현 함수에 속성을 붙인다 |
| `E_TRACE_TEST` | 그 ID를 `#[verifies]`하는 테스트가 없다 | 테스트에 속성을 붙인다 |
| `E_TRACE_PUBLIC` | 공개 구현 함수에 `#[req]`가 없다 | 요구사항을 연결한다 |
| `E_TRACE_CONFLICT` | 같은 ID를 서로 다른 종류나 위해로 선언했다 | 한 가지로 통일한다 |

## 실행 중의 진단: E_RUNTIME

프로그램이 계속할 수 없는 상태를 만나 멈췄다(패닉). 살아 있는 값의 소멸자를 실행한 뒤 종료 코드 1로 끝난다.

| 메시지 | 원인 | 해결 |
|---|---|---|
| `i32 overflow in +` | 정수 계산이 범위를 넘었다 | 더 넓은 타입(`i64`)을 쓰거나 입력 범위를 `pre`로 제한한다 |
| `i32 division by zero` | 0으로 나눴다. `%`의 오른쪽이 0일 때도 같다 | 나누기 전에 검사한다. `x > 0 && total / x >= 3`처럼 `&&`의 단락 평가를 쓸 수 있다 |
| `i32 overflow in %` | `-2147483648 % -1`처럼 몫이 `i32`를 넘는 나머지다 | `/`와 같이 최솟값을 −1로 나누는 경우를 피한다 |
| `division by zero` | 실수(`f64`·`f32`, 단위 수량 포함)를 `0.0`이나 `-0.0`으로 나눴다(`/=` 포함). `0.0 / 0.0`도 같다. 무한대나 NaN을 돌려주지 않는다. 모듈 상수 초기식의 `1.0 / 0.0`은 실행 전에 `check`가 `E_TYPE`(`division by zero in const initializer`)으로 거부한다 | 정수와 같이 나누기 전에 제수를 검사한다 |
| `numeric overflow: the result of * is not a finite f64` | 실수 사칙연산(`+=` 포함)의 결과가 무한대나 NaN이다(넘침, `f64::NAN`을 더한 것 등). `*` 자리에는 그 연산자가, `f64` 자리에는 `f32`가 올 수 있다 | 입력 범위를 `pre`로 제한한다. 특수값은 계산 전에 `is_finite()`로 거른다 |
| `array index out of bounds`·`Vec index out of bounds`(여는 대괄호 위치) | 배열이나 `Vec`의 첨자가 음수이거나 길이 이상이다 | `pre(index >= 0)`, `pre(index < items.len())`로 호출자에게 책임을 드러낸다 |
| `assertion failed` | `assert`의 조건이 거짓이다 | 가정이 틀렸다. 디버거에서 `panic on` 후 값을 본다 |
| `precondition failed in f` | `f`를 부른 쪽이 전제를 어겼다 | 호출하는 쪽을 고친다 |
| `postcondition failed in f` | 함수 본문의 결과가 약속과 다르다 | 함수 본문을 고친다 |
| `task deadlock: task 0 blocked on receive` | 모든 태스크가 서로를 기다린다 | 채널의 송신·수신 짝과 용량을 확인한다. `--trace-tasks`로 순서를 본다 |
| `double panic while unwinding` | 패닉 정리 중에 소멸자가 다시 패닉을 냈다 | 소멸자에서 실패할 수 있는 연산을 뺀다 |

패닉의 원인을 찾을 때는 `salus debug`에서 `panic on`, `c`를 입력하면 정리가 시작되기 전의 상태에서 멈춘다. [디버깅과 실행 기록](debugging.ko.md)

## main이 Err를 돌려줬을 때

`main() -> Result<void>`가 `Err`로 끝나거나 `?`가 오류를 `main` 밖으로 넘기면, 정리 작업 뒤 표준 오류에 다음 한 줄을 쓰고 종료 코드 1로 끝난다.

```text
salus: [E_MAIN_ERR] main returned Err
```

문구는 고정이고 오류의 내용과 위치는 나오지 않는다. 원인을 알리려면 `main` 안에서 `match`로 받아 직접 출력한다.

## 도구가 내는 메시지

`salus: …`로 시작하고 `[코드]`가 없는 줄은 소스의 문제가 아니라 도구 사용의 문제다(종료 코드 2). 옵션 철자, 파일 경로, 네이티브 빌드에 필요한 `clang++` 설치를 확인한다. 재생에서 `cannot read a valid recording`이 나오면 기록을 만든 것과 같은 키(`record.key`)가 있는지 확인한다.
