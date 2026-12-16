# 02. Salus 문법과 안전 정보를 읽는 법

> **언어**: [English](02-syntax.md) | **한국어**

## 2.1 첫 프로그램

```salus
module hello;                 // 소스의 첫 선언은 모듈 이름이다

import std.io;

export fn main() {
    let name = "Salus";       // 시제품은 이 불변 바인딩의 타입을 str로 추론한다
    io::println(f"안녕, {name}!");
}
```

시제품을 빌드한 뒤 저장소 루트에서 `compiler/prototype/build/salus run examples/hello.sal`을 실행하면 `안녕, Salus!`가 출력된다. 같은 예제를 MIR에서 실행하거나 네이티브 실행 파일로 빌드할 수 있다. [첫 프로그램 소스](../examples/hello.sal) · [세 실행기로 실행하기](usage.ko.md#보간한-문자열을-세-실행기에서-출력하기)

이름 규칙은 C++20 모듈의 관습을 따른다.

- 모듈 이름과 `import` 경로는 `.`으로 잇는다.
- 코드 안의 한정 이름은 `::`로 잇는다. 예: `import std.io;` 다음에 `io::println`.

## 2.2 무엇을 어디서 가져왔나

| 출처 | 가져온 것 | Salus 표기 |
|---|---|---|
| C++20/23/26 | 모듈 | `module a.b;` `import x.y;` `export` |
| | 구조체 안의 메서드·연관 함수 | `struct S { fn m(&self) { ... } }` |
| | RAII 소멸자 | `~S() { ... }` |
| | 컨셉(제약), 컴파일 타임 특수화(단형화) 템플릿 | `concept Ord { ... }`, `fn f<T: Ord>(...)` |
| | 컴파일 타임 평가 | `constexpr fn` |
| | 계약(C++26) | `pre(...)`, `post(r: ...)`, `assert(...)`(C++26의 `contract_assert`에 해당) |
| | `std::expected`(C++23) | `Result<T, E>`(`Result<void>` 허용) |
| | 지정 초기화(C++20) | `Patient { id: x, name: y }` |
| Rust | 소유권·이동·대여 | 기본은 이동, `&T`, `&mut T` |
| | 대수적 열거형, 완전 패턴 매칭 | `enum`, `match` |
| | 컨셉의 명시적 구현 | `impl Ord for Dose { ... }` |
| | 오류 전파, `unsafe` 격리, 어트리뷰트 | `?`, `unsafe { }`, `#[derive(...)]` |
| | 스레드 안전 표시 | `Send`, `Sync` |
| Swift·Kotlin·C# | 옵셔널 축약·체이닝·병합, 이름 있는 인자 | `T?`, `a?.b`, `a ?? b`, `bind(addr, ae: "GW")` |
| F# | 측정 단위 | `f64[mg]`, `5.0[mg]` |
| Ada | 범위 타입 | `u16 in 0..=350` |
| Ruby·Streem·F# | 블록 인자(Ruby), 파이프라인 개념(Streem의 `\|`), `\|>` 표기(F#·Elixir) | `\|x\| x * 2`, `\|>` |
| 새로 도입 | PHI·비밀 타입, 좌표계 타입, 안전 등급, 개발 전용 API | `Phi<T>`, `Point3<Lps>`, `#![safety_class(C)]`, `dev::` |

> **"C++ 기반"의 뜻**: Salus가 C++에서 계승하는 것은 주로 **의미론**(RAII, 값 의미론, 컴파일 타임 특수화(단형화) 제네릭, 모듈, 계약)과 **상호운용**이다. 선언 문법은 C++의 "타입 이름" 순서 대신 Carbon·Cpp2처럼 "이름: 타입" 순서를 쓴다. 이렇게 하면 C++의 선언·식 모호성(most vexing parse 등)이 사라진다. 그 결과 겉모습은 Rust에 가깝다. C++ 개발자가 새로 익힐 것도 대여 규칙 하나로 끝나지 않는다. `let`/`var`, 데이터를 품는 `enum`과 `match`, `T?`와 `?`, 명시적 컨셉 구현, 단위 타입도 새로 익혀야 한다.

### C++ 개발자에게 익숙한 문법인가

C++ 개발자는 블록, `::`, 값 전달, `~Guard()`에 익숙하다. 함수 선언과 식의 반환은 Salus의 표기를 익혀 쓴다. 예를 들어 `fn add(a: i32, b: i32) -> i32 { a + b }`가 완전한 함수다. 중간에 함수를 끝내거나 반환 지점을 강조할 때는 `return`도 쓸 수 있다. 두 표기 모두 같은 정수 덧셈 검사를 거친다. 인수가 `2147483647`과 `1`이면 AST·MIR·네이티브 모두 오버플로를 보고한다. [설계 원칙](01-concept.ko.md#14-설계-원칙)

사람이 직접 작성할 때와 AI가 초안을 쓸 때 같은 기준을 쓴다.

| 코드에서 판단할 것 | 권장 표기와 이유 |
|---|---|
| 입력과 결과의 타입 | 함수 경계에는 `이름: 타입`과 `-> 결과`를 쓴다. 지역에서는 `let record = io::read_line();`처럼 반환 타입이 정해진 식에서 추론한다. 시제품에서 타입을 지정하지 않은 `0`은 `f64`이므로 정수 한도에는 `let window: i32 = 8;`을 쓴다. |
| 어느 값이 바뀌고 언제 기다리는가 | 갱신하는 값은 `var outstanding: i32 = 0;`으로 선언해 재대입과 정수 계산을 드러낸다. `io::println(s.join_next().await);`는 대기와 출력이 각각 한 번 수행되는 순서를 그대로 보여 준다. |
| 무엇을 줄이면 판단이 어려워지는가 | 입력의 단위, 자원의 소유권을 넘기는 위치, 오류 처리, 기본값과 다른 잡 등급을 드러낸다. 여러 곳에서 참조하거나 정책을 설명하는 이름은 유지한다. |

스트림 예제에서는 AI가 한 번만 쓰는 결과 변수 두 개를 줄였고, 미회수 잡의 한도 `window`와 현재 개수 `outstanding`은 `i32`로 선언해 소수 대입을 거부한다. 잡 등급을 정하는 세 갈래 `match`도 소스에 드러난다. 기본 `salus fmt` 출력의 전체 UTF-8 소스가 39줄·1,115바이트에서 37줄·1,045바이트가 됐다. 이전 코드와 새 코드에 0·7·8·9·519줄을 넣어 출력과 제출·회수 추적을 대조했다. 이 수치는 예제 하나의 코드량이다. AI 사용성을 평가할 때는 모델·프롬프트와 함께 첫 시도 컴파일 성공, 동작 시험 통과, 검토자의 수정량도 기록한다. [스트림 예제](../examples/windowed_jobs.sal) · [입력 경계와 열린 스트림 시험](../tests/g2/test_engines.py)

영상 타일의 행처럼 위치가 필요하면 `for row in rows`에 `Range<i32>`를 넘긴다. `0..jobs`는 C++에서 흔히 쓰는 `i = 0`, `i < jobs`, `++i`를 한 번에 표현한다. 끝점을 포함하면 `0..=last`다. 이 두 표기를 익히면 AI가 생성한 코드에서도 순회 구간, 잡 우선순위, 대기 위치를 각각 짚을 수 있다. 커밋 `15be51c`의 타일 예제는 같은 입력에서 같은 결과를 내며 기본 서식으로 72줄·1,803바이트에서 66줄·1,661바이트가 됐다. [타일 예제](../review/thread-pool/tile_jobs.sal) · [출력과 잡 등급 확인](../review/thread-pool/measure_salus.py)

같은 과제를 두 가지 Salus 표기로 작성한 Opus 리허설에서는 `for`를 쓴 네 초안이 짝지은 `while` 초안보다 모두 짧았다. 두 표기 모두에 파일 첫 줄 `module study;`를 제시하자 여덟 초안이 첫 시도에 컴파일됐다. 배열과 범위는 순회 표기만 익혀도 AI 초안을 짧게 만들 수 있었고, 잡별 우선순위와 결과 회수는 실행 추적으로 검수했다. [과제별 코드량·토큰·경과시간](prereg/ai-authoring.ko.md#2026-11-20-기술-리허설-결과)

### C++ 개발자를 위한 빠른 대응표

| C++ | Salus |
|---|---|
| `const T&` / `T&` | `&T` / `&mut T` |
| `T&&` + `std::move(x)` | 그냥 `x`(이동이 기본) |
| `std::unique_ptr<T>` / `std::shared_ptr<T>` | `Box<T>` / `Arc<T>`(스레드 공유), `Rc<T>` |
| `std::optional<T>` / `std::expected<T,E>` / `std::variant` | `T?` / `Result<T, E>` / `enum` |
| `std::span<T>` / `std::string_view` | `&[T]` / `&str` |
| `virtual` + 상속 | `dyn Concept` + 합성 |
| `template<typename T> requires C<T>` | `fn f<T: C>(...)` |
| `throw` / `try` / `catch` | `Err(e)` / `?` / `match` |
| `#include` | `import` |

## 2.3 바인딩과 기본 타입

```salus
let a = 10;                    // 불변이 기본이다. 재대입할 수 없다
var b = 0;                     // 가변은 명시한다
const MAX_BED: u32 = 600;      // 컴파일 타임 상수

let x: i32 = 300;
let y: u8 = x as u8;           // ❌ 오류: 값을 잃을 수 있는 변환에는 as를 쓸 수 없다 // expect-error: E_TYPE
let y: u8 = u8::try_from(x)?;  // ✅ 범위를 벗어나면 Err
let z: i64 = x.into();         // ✅ 값을 잃지 않는 확장은 into()
```

시제품 0.26.0의 `var`는 초기값에서 타입을 추론하거나 명시한 타입을 사용한다. 이름 전체에 `=`로 값을 대입할 수 있고, 산술 복합 대입의 결과도 그 타입과 단위를 만족해야 한다. 패턴 선언의 `var`는 해당 선언에서 생긴 각 이름에 적용된다. [가변 바인딩 실행 예제](usage.ko.md#var로-배치의-지연-시간-집계하기)

- 기본 타입:
  - 정수: `i8`~`i128`, `u8`~`u128`, `isize`/`usize`
  - 실수: `f32`, `f64`
  - 그 밖: `bool`, `char`(유니코드 스칼라), `str`(UTF-8 슬라이스), `String`(소유 문자열)
- **묵시적 변환은 없다.** 값을 잃을 수 있는 수치 변환은 `as`로 쓸 수 없다 [CL-32]. `as`는 다음 세 가지에만 쓴다. Rust의 `as`는 값을 조용히 잘라내지만 Salus의 `as`는 그렇지 않다.
  - **값을 잃지 않는 수치 변환**(`i32 as i64`). `i64 as f64`처럼 큰 정수의 정밀도가 깎이는 변환은 `as`로 할 수 없다.
  - **단위 부여**(`raw as f64[mm[Hg]]`).
  - **단위 환산**(`dose as f64[mg/kg/h]`). 계산 방법은 단위의 종류마다 하나로 정해져 있다. 두 엔진이 같은 상수로 같은 연산을 같은 순서로 하므로 결과는 비트까지 같다.
    - **배율 단위**(원점이 같은 단위. 대부분의 UCUM 단위와, 비율 척도의 온도 `K`·`[degR]`가 여기에 든다): 컴파일러가 환산 계수를 유리수 p/q로 정확히 구하고, 그에 가장 가까운 실수 c를 컴파일 타임에 정한다. 실행할 때는 `x × c` 곱셈을 한 번만 한다.
    - **원점이 다른 단위**(`Cel`, `[degF]`로 나타낸 절대 온도): 환산은 `x × c + d`다. 컴파일러가 c와 d를 각각 유리수로 정확히 구한 뒤, 각각에 가장 가까운 실수를 컴파일 타임에 정한다. 실행할 때는 곱셈과 덧셈을 이 순서로 하고 각각 반올림한다. 둘을 FMA로 합치지 않는다([04](04-dual-execution.ko.md) 4.5.1). c가 1이면(`Cel`→`K`) 덧셈만 한다. 예를 들어 `[degF]`→`Cel`은 c = 5/9, d = −160/9이다. 비율 척도의 온도에서 원점이 다른 단위로 바꾸는 환산(`K`→`Cel`)은 `as`로 하지 않는다. 절대 온도와 차이의 타입 규칙은 [03](03-safety.ko.md) 3.5에 있다. [CL-37]
    - 다만 정확한 값은 아니다. 반올림이 일어나므로 mg→ug→mg 같은 왕복 환산은 원래 값으로 돌아오지 않을 수 있다. 그래서 독립 오라클([08](08-roadmap.ko.md) 8.6)은 UCUM 정의에서 c와 d를 따로 구한 뒤 이 계산 방법을 그대로 적용한 결과와 비트 단위로 대조한다. 정확한 값과는 대조하지 않는다.
  - **정수 단위의 환산**: 작은 단위로 바꾸는 곱셈(`30[s]`를 ns로)만 `as`로 할 수 있다. 결과가 넘치면 패닉하고, 상수라면 컴파일 오류다. 큰 단위로 바꾸는 나눗셈(`1500[ms]`를 s로)은 값이 잘리므로 `as`로 할 수 없다. 이때는 `checked_convert`를 쓰거나, 반올림 방식을 정해 `round_convert(mode)`를 쓴다. 원점이 다른 단위의 정수 값은 c나 d가 정수가 아니어서 값이 잘릴 수 있으므로 `as`로 환산할 수 없고, `round_convert(mode)`를 쓴다. [CL-37]
- **포인터 재해석은 `as`로 하지 않는다.** `ptr.cast::<T>()`를 쓰고, unsafe 안에서만 허용한다. C++가 `static_cast`와 `reinterpret_cast`를 나눈 것과 같은 이유다.
- `void`는 값이 하나뿐인 보통 타입이고, 그 값은 `()`로 쓴다(Swift의 `Void`와 같다). C++처럼 `void`만을 위한 템플릿 특수화를 따로 만들 필요가 없다.
- 바인딩의 가변성은 `var`로, 참조의 배타성은 `&mut`로 표기한다. 두 개념이 다르기 때문에 표기도 다르다. `&mut`의 본질은 "고칠 수 있다"보다 "나만 쓴다"에 가깝다.

## 2.4 함수

```salus
fn bmi(weight: f64[kg], height: f64[m]) -> f64[kg/m2] {
    weight / (height * height)              // 마지막 식이 반환값이다(return도 쓸 수 있다)
}

// 이름 있는 인자와 기본값. 같은 타입 인자의 순서를 헷갈리는 실수를 줄인다
fn connect(host: &str, port: u16 = 104, timeout: Duration = 30[s]) -> Result<Conn> { ... }
let c = connect("pacs.local", port: 11112)?;   // 이름 있는 인자는 위치 인자 뒤에 쓴다

// 계약(C++26 표기). 두 실행 모드 모두에서 항상 검사한다 [CL-35]
fn dilute(dose: f64[mg], volume: f64[mL]) -> f64[mg/mL]
    pre(volume > 0.0[mL])
    post(r: r >= 0.0[mg/mL])
{
    dose / volume
}

constexpr fn crc_table() -> [u32; 256] { ... }   // 컴파일 타임에 인터프리터 엔진으로 평가한다
```

시간도 단위다. `Duration`은 `i64[ns]`의 별칭이다. `30[s]`나 `500[ms]`는 ns로 바꿔도 값을 잃지 않으므로 그대로 넣을 수 있다. `0.5[s]` 같은 실수 리터럴은 넣을 수 없다. `Duration::from_secs_f64(0.5, round: Nearest)`처럼 반올림 방식을 정해서 바꾼다.

## 2.5 구조체, 소멸자, 메서드

```salus
export struct Association {
    sock: TlsStream;
    pcs:  Vec<PresentationContext>;

    // 연관 함수: 생성자 역할을 한다
    fn request(addr: SocketAddr, ae: AeTitle, pcs: Vec<PresentationContext>)
        -> Result<Association> { ... }

    fn echo(&mut self) -> Result<void> { ... }    // C-ECHO로 상대 노드가 응답하는지 확인한다.
    fn is_open(&self) -> bool { ... }
    async fn close(self) -> Result<void> { ... }  // 정상 종료: A-RELEASE 왕복(타임아웃 있음)

    ~Association() { self.abort_quietly(); }      // 닫지 않고 스코프를 벗어나면 A-ABORT만 보낸다
}
```

- **생성자 문법은 없다.** 값은 구조체 리터럴과 연관 함수로만 만든다.
  - 구조체 리터럴은 모든 필드의 값을 정해야 한다. 값을 직접 쓰거나, 필드 선언의 기본값(`field: T = expr`)을 쓰거나, `..other`로 다른 값에서 가져온다.
  - 그래서 값이 정해지지 않은 필드, 즉 "반쯤 생성된 객체"는 존재할 수 없다. [CL-36]
- **소멸자**는 C++처럼 `~T()`로 쓴다. 하지만 이동된 값에는 호출되지 않는다. 이를 위해 드롭 플래그를 두는데, 대부분은 컴파일 타임에 정해지고 조건부 이동에만 런타임 플래그가 붙는다. C++의 "moved-from 상태"가 없다. [CL-34]
- 소멸자는 실패를 반환할 수 없다. 해제가 실패하면 로그만 남긴다. 실패를 직접 처리해야 하면 명시적인 `close()`를 먼저 부른다.
- 소멸자에서는 기다리는 일(네트워크 왕복 등)을 하지 않는다. async 문맥에서 실행기를 막기 때문이다. 정상 종료는 `close().await`로 하고, 닫지 않은 채 스코프를 벗어나는 경로가 있으면 린트가 경고한다. [CL-34]
- **부분 이동 금지**: 소멸자가 있는 타입에서는 필드 하나만 꺼내 갈 수 없다. 그러면 소멸자가 이미 이동된 필드를 건드리게 된다. 필드가 필요하면 `self`를 받아 분해하는 메서드(예: `into_parts`)를 둔다. 이 메서드는 소멸자를 실행하지 않는다. [CL-34]
- **부분 초기화**: 구조체 리터럴을 평가하다가 `?`로 빠져나가면, 이미 만든 필드는 만든 순서의 역순으로 해제한다. [CL-36]
- **임시값의 수명**: 문장 안의 임시값은 그 문장이 끝날 때 해제한다. 예를 들어 `orders.lock().await?.get(&k).cloned()`에서 락 가드는 그 문장이 끝나면 풀린다. 블록의 꼬리 식에 있는 임시값은 그 블록의 지역 변수보다 먼저 해제한다(Rust 2024의 규칙과 같다). [CL-36]
- **상속은 없다.** 재사용은 합성과 컨셉으로 한다.

## 2.6 열거형과 패턴 매칭

동기 `for 패턴 in 배열`은 고정 길이 배열 식을 한 번 평가한 뒤 각 원소를 차례로 바인딩한다. 모든 원소에 맞는 패턴을 써야 한다. `for value in tile { total += value; }`에서 `value`는 본문 안에서만 보이며 원소의 타입을 따른다. [배열 순회와 소유권](usage.ko.md#for로-고정-길이-배열-순회하기)

`a..b`와 `a..=b`는 복사 가능한 값이며 타입은 `Range<i32>`다. 첫 표기는 끝점을 제외하고 두 번째 표기는 포함한다. 범위 식은 양 끝점을 왼쪽부터 한 번씩 평가한다. `for i in a..b`의 `i`는 `i32`이며 범위를 배열로 펼치는 비용이 들지 않는다. [범위 사용법](usage.ko.md#정수-범위로-작업-나누기)

시제품은 `while`의 불리언 조건과 `while let`의 패턴 조건을 매회 평가한다. 두 반복문의 본문은 `void`로 끝나거나 제어를 넘겨야 한다. `break`와 `continue`는 같은 함수나 같은 태스크 본문 안의 가장 가까운 반복문에 적용된다. 조건 없는 `loop`는 `break`로만 끝나며, 문법의 `break [expr]`에 따라 값 있는 `break`가 `loop` 식의 값을 정한다. 시제품은 값 있는 `break`를 가장 가까운 반복문이 `loop`일 때만 받고, 한 `loop`의 `break`가 모두 값을 주거나 모두 주지 않게 한다. [반복문과 소유권 실습](usage.ko.md#while로-여러-줄의-입력-처리하기)

시제품은 `bool`, `i32`, `str`, 구체적인 사용자 정의 열거형, 내장 `Option`·`Result`와 튜플을 `match`, `if let`, 패턴 `let`으로 분기하거나 분해한다(열거형까지는 0.25.0, 나머지는 2026-11-26의 `f8a1582`). `let`의 패턴이 일부 값만 받으면 실행을 빠져나가는 `else` 블록이 필요하다. 열거형은 값 없는 변형, 튜플형, 이름 있는 필드형을 지원한다. 페이로드가 열거형이면 `Outer::Wrap(Inner::Item(x))`처럼 중첩 변형 패턴을 쓴다. `Outer::Wrap(Inner::Item(-2..=0))`처럼 타입이 맞는 스칼라 리터럴과 `i32` 범위도 각 필드에 사용할 수 있다. 아래 설계 예제의 가드 `*measured > *limit * 1.5`처럼 공유 대여한 `Vec` 원소의 패턴이 묶은 `bool`·`i32`·`i64`·`f32`·`f64`는 역참조로 읽고, 결과는 단위를 유지한다(2026-12-06). 공유 열거형 매개변수(`a: &Alarm`)를 포함한 일반 대여와 제네릭 열거형은 후속 범위다. [지금 실행되는 범위](guide/language.ko.md#열거형과-match) [정수 패턴](usage.ko.md#match로-대기열-상태-분류하기) · [문자열 패턴](usage.ko.md#문자열-패턴으로-응답-분류하기) · [열거형](usage.ko.md#열거형의-변형과-필드-꺼내기) · [조건부 바인딩](usage.ko.md#패턴이-맞을-때-변수-바인딩하기)

```salus
enum Alarm {
    HighRate { measured: f64[mL/h], limit: f64[mL/h] },
    Occlusion,
    BatteryLow(Percent),
}

// 아래 우선순위 규칙은 문법을 보이기 위한 예시다. 실제 경보 우선순위는 제품의 위험 분석이 정한다
fn priority(a: &Alarm) -> AlarmPriority {
    match a {
        Alarm::HighRate { measured, limit } if *measured > *limit * 1.5 => AlarmPriority::High,
        Alarm::HighRate { .. } => AlarmPriority::Medium,
        Alarm::Occlusion       => AlarmPriority::High,
        Alarm::BatteryLow(p)   => if p.get() < 10 { AlarmPriority::Medium } else { AlarmPriority::Low },
    }   // 경우를 하나라도 빠뜨리면 컴파일 오류(전수 검사)
}

fn order_of(orders: &Map<AccessionNo, Order>, acc: &AccessionNo) -> Order? {
    let Some(order) = orders.get(acc) else { return None; };   // let-else: 값이 없으면 else 블록에서 빠져나간다
    Some(order.clone())
}
```

## 2.7 컨셉과 제네릭

```salus
concept Identified {
    fn id(&self) -> Uid;
}

impl Identified for Instance {
    fn id(&self) -> Uid { self.sop_instance_uid.clone() }
}

fn index<T: Identified>(items: &[T]) -> Map<Uid, &T> { ... }   // 단형화(템플릿처럼 생성)
fn audit_all(items: &[&dyn Identified]) { ... }                 // 필요할 때만 동적 디스패치
```

- C++20 컨셉은 구조적이다. 조건만 맞으면 자동으로 만족된다. Salus 컨셉은 **명시적인 `impl`이 있어야** 만족되므로, 우연히 만족되는 경우가 없다.
- 제네릭 본문은 정의하는 지점에서 검사한다. C++ 템플릿처럼 인스턴스화할 때 오류가 쏟아지지 않는다.

## 2.8 오류와 옵셔널

```salus
fn ward_name(id: &PatientId) -> Result<String?> {
    let p = db::find_patient(id)?;             // Err이면 즉시 반환한다(예외 대신)
    Ok(p?.admission?.ward.name.clone())        // 옵셔널 체이닝: 중간이 None이면 결과도 None
}

let name = ward_name(&id)? ?? "미배정".into();  // ?? : None일 때 쓸 기본값
```

- `T?`는 `Option<T>`의 축약이다. null 포인터라는 개념 자체가 없다.
- **예외는 없다.** 오류는 `Result<T, E>`라는 값이고, `?`로 전파한다.
- `Result<T>`는 `Result<T, Error>`의 축약이다. `Error`는 오류 코드, 정적 메시지, 발생 위치로 이루어진 고정 크기 값이다. 원인 연결(`.context(...)`)처럼 할당이 필요한 기능은 할당이 허용된 구간에서만 쓸 수 있다. Class C 모듈은 오류 타입을 명시해야 한다.
- `?`와 `?.`의 뜻:
  - `a?`: `a`가 `Result`일 때만 쓴다. `Err`이면 함수에서 즉시 반환한다.
  - `a?.b`: `a`가 `Result`면 전파한 뒤 `b`에 접근한다(`o.code()?.to_string()`). `a`가 `T?`면 `None`일 때 식 전체가 `None`이 된다(위의 `p?.admission`, 옵셔널 체이닝).
  - 형 변환 뒤의 `?`와 `?.`는 변환 결과에 적용한다. `x as T?`는 `(x as T)?`로, `x as T?.field`는 `(x as T)?.field`로 읽는다. `x as Vec<T?>`에서 꺾쇠 안의 `T?`는 옵셔널 타입이다. 각 연산에 허용되는 타입은 위의 규칙을 따른다.
  - 옵셔널 체이닝의 단락은 그 뒤에 이어지는 후위 연산 전체에 걸린다(Swift와 같다). 그래서 `p?.admission?.ward.name.clone()`의 결과는 `String?`이다. 이때 `.ward`는 `None`이 아닌 경우의 `Admission`에 접근한다.
  - `T?`에서 값을 꺼낼 때는 `??`, `let-else`, `match`를 쓴다.
  - 기호 하나에 뜻이 둘이지만, 수신자 타입을 보면 언제나 하나로 정해진다.
- `Result<void, E>`를 반환하는 함수나 클로저는 끝에 도달하면 `Ok(())`를 반환한다.
- **결과를 버리면 컴파일 오류다.** `Result`나 퓨처를 쓰지 않고 버리면 모든 등급에서 컴파일 오류가 난다 [CL-08]. 일부러 버릴 때는 `let _ = …;`로 쓴다. 암묵 폐기를 거부하는 규칙이 없으면 바로 위의 규칙(끝에 도달하면 `Ok(())`)과 겹쳐서, `?` 하나를 빠뜨린 `archive.put(&inst).await;`가 저장에 실패해도 조용히 성공으로 끝난다. 시제품은 단독 문장의 버림과, `Result`·소유 퓨처 전체를 이름에 묶고 읽지 않는 선언을 거부한다(분해·필드 안쪽의 값은 아직 보지 않는다). 지역 `var`에 담긴 그 값은 다시 대입하기 전에 모든 경로에서 읽어야 하고, 마지막으로 대입한 값도 그 `var`를 선언한 스코프의 끝까지(`return`·`break`·`continue`로 떠나기 전까지 포함) 읽어야 한다. 선언 하나를 두고 "한 갈래에서라도 읽으면 쓴 것"으로 보는 규칙보다 엄격하다. 덮어쓴 첫 값은 뒤에서 그 이름을 읽어도 다시 볼 수 없기 때문이다. 시제품은 `?` 전파·패닉으로 떠나는 경로(실패를 보고하며 끝난다), 선언에서 넣은 첫 값이 탈출 경로에서 읽히지 않는 것, 튜플·필드 안쪽의 값과 매개변수, REPL 셀 사이의 `var`, `move` 클로저로 옮기고 부르지 않는 것은 아직 보지 않는다. 시제품에서 일반 비동기 함수의 대여 없는 직접 호출을 폐기하면 인자만 평가하고 본문은 실행하지 않는다. [폐기 검수](../spec/p0-hazards.ko.md#검증-id-읽기)
- **오류 코드와 프로토콜 응답**: `Error`의 오류 코드는 프로토콜 상태(DIMSE 상태 코드, HL7 ACK 코드)로 바꾸는 데 쓴다. 그래서 다운캐스트(런타임 타입 정보) 없이도 오류 종류에 맞는 응답을 고를 수 있다.
- `panic`은 프로그램 버그(계약 위반, 불변식 붕괴)에만 쓴다. 처리 방식은 [03](03-safety.ko.md)의 실패 모델을 따른다.

## 2.9 클로저와 파이프라인

```salus
let doubled = values.map(|x| x * 2);
var sender  = move |msg: Message| queue.push(msg);   // queue의 소유권을 가져간다. 캡처한 값을 바꾸므로 FnMut이고, var로 받는다

// x |> f(a, b) 는 f(x, a, b) 와 같다(순수한 문법 설탕)
let report = instances
    |> sort_by_position()
    |> check_spacing(tolerance: 0.1[mm])
    |> summarize();

// 스트림 파이프라인. 단계를 동시에 실행할지는 함수 이름으로 드러난다
hl7_in.messages()
    |> stream::filter(|m| m.event() == Event::ORU_R01)
    |> stream::stage(parse_results, workers: 4, partition_by: |m| m.patient_key())
    |> stream::sink(store);
// 같은 환자의 메시지는 같은 작업자가 받은 순서대로 처리한다
```

Streem에서는 파이프라인 자체가 동시성의 표현이었다. Salus의 `|>`는 문법 설탕일 뿐이고, 동시 실행 비용은 `stream::stage`처럼 **이름에 드러나게** 했다. 단계 사이에는 값의 소유권이 이동하므로 데이터 경쟁이 생길 수 없다. `|>`의 오른쪽에는 호출 식만 올 수 있다(`x |> f(a) + 1`은 오류다).

`stream::stage`는 기본적으로 **입력 순서를 보존**한다. 병렬로 처리하려면 `partition_by`로 순서를 지켜야 하는 단위(예: 환자)를 지정해야 한다. HL7에서는 같은 환자의 A01→A08→A03이나 결과 정정 메시지의 순서가 뒤바뀌면 환자 상태가 망가지기 때문이다. [CL-38]

클로저에는 다음 규칙이 적용된다.

- **호출 컨셉**: 클로저는 캡처한 값을 어떻게 쓰는지에 따라 다음 중 하나 이상을 만족한다. 어느 것을 만족하는지는 컴파일러가 본문을 보고 정한다.
  - `Fn`: 캡처한 값을 읽기만 한다. 여러 번 호출할 수 있고, 동시에 호출해도 된다.
  - `FnMut`: 캡처한 값을 바꾼다. 클로저를 `var`로 받아야 한다(배타 대여).
  - `FnOnce`: 캡처한 값의 소유권을 소비한다. 한 번만 호출할 수 있다.
- **캡처 방식**: `move`가 없으면 필요한 만큼만 대여한다. 공유 대여로 충분하면 공유 대여를, 아니면 배타 대여를, 그래도 안 되면 이동을 고른다. `move`가 있으면 캡처하는 값을 모두 이동한다.
- **동시에 호출되는 핸들러**: 서버의 `on_message`·`on_store` 같은 핸들러는 동시에 여러 번 불리므로 `Fn`이어야 한다. 다른 스레드에서 불린다면 `Sync`도 필요하다. 그래서 핸들러 안에서 상태를 바꾸려면 `Mutex` 같은 내부 가변성 타입을 거쳐야 한다([03](03-safety.ko.md) 3.9).
- **async 클로저**: 호출할 때마다 퓨처를 돌려준다. 이 퓨처는 클로저가 캡처한 값을 대여할 수 있으므로 클로저보다 오래 살 수 없다.

## 2.10 비동기와 구조적 동시성

명령줄 시제품에서 `async fn`, `.await`, `task::scope`, `.spawn(...)`과 유한 용량의 정수 채널, 명목 생산자의 `for await`, `async move { … }` 소유 퓨처, 한 태스크 안의 `Arc<T>`를 실행할 수 있다. [지금 실행되는 범위](guide/concurrency.ko.md) 기한이 있는 스코프는 `task::timeout_at`으로 만들고, 기한이 지나면 취소된 작업의 해제를 확인한 뒤 호출을 마친다. [채널 예제 사용법](usage.ko.md#채널의-수신-순서-확인하기) · [가상 시계와 타임아웃](usage.ko.md#가상-시계로-타임아웃-재현하기)

```salus
// doc: requires borrowck-2
async fn fetch_priors(pacs: &PacsClient, pid: &PatientId) -> Result<Vec<Study>> {
    let studies = pacs.find_studies(pid).await?;    // 후위 .await라서 ?와 자연스럽게 이어진다
    Ok(studies.into_iter().filter(|s| s.modality == Modality::CT).collect())
}

task::scope(async |s| {                // 스코프가 끝나기 전에 모든 자식 태스크가 끝난다
    s.spawn(fetch_priors(&pacs, &pid)); // 스코프 밖의 대여는 2차부터 허용된다 [CL-15] // expect-error: E_BORROW
    s.spawn(load_reports(&ris, &pid)); // expect-error: E_BORROW
}).await?;

for await msg in mllp_stream { ... }   // 비동기 스트림 순회
```

- **고아 태스크가 없다.** 모든 태스크는 어떤 스코프에 속한다. [CL-39]
- 스레드 사이의 이동은 `Send` 타입만, 공유는 `Sync` 타입만 할 수 있다. 데이터 경쟁은 컴파일 오류다 [CL-07].
- **대여와 병렬은 함께 쓰지 않는다.** 동시성, 병렬성, 대여를 셋 다 안전하게 제공하는 스코프 API는 알려져 있지 않다(Scoped Task trilemma). 부모 퓨처가 중간에 버려지거나 누수되면, 대여 기간이 끝난 뒤에도 다른 스레드에 있는 자식이 그 값을 쓰기 때문이다. 그래서 Salus는 다음 규칙을 둔다.
  - 바깥 값을 대여하는 자식 태스크(`s.spawn`, 서버 핸들러)는 부모와 **같은 스레드에서 함께 폴링**한다. 병행은 되지만 병렬은 아니다. 위 예제가 여기에 해당한다.
  - 다른 스레드에서 병렬로 도는 태스크(`s.spawn_parallel`)는 **소유한 값만** 캡처한다(`Arc` 등). [CL-39]
  - CPU를 많이 쓰는 일(코덱, 재구성)은 소유한 데이터를 넘겨 네이티브 작업 풀에서 처리한다.
    현재 참조 실행기는 `s.spawn_parallel(계산(값), task::Priority::High)` 형태로 동기 CPU 잡을 접수하고 `s.join_next().await`에서 제출 순서대로 `i32`를 돌려준다. 우선순위는 잡마다 선택한다. AST·MIR은 잡을 하나씩 실행한다. 일반 네이티브 실행에서는 같은 스케줄러가 우선순위로 잡을 골라 고정 워커 풀에 배정한다. 사용자는 워커나 공유 락을 생성할 필요가 없다. [실행 예제](../examples/cpu_jobs.sal) · [타일 통계 실측과 도입 조건](prereg/thread-pool-jobs.ko.md)
  - **취소와 누수**: 부모 퓨처를 버리면(drop) 함께 폴링되던 자식 퓨처도 그 자리에서 버려진다. 그래서 `select`나 타임아웃으로 스코프가 취소되어도 대여가 남지 않는다. [CL-39]
  - Salus에는 값을 해제하지 않고 잊어버리는 safe API(`forget`)가 없다. 다만 `Rc` 순환으로 누수가 생길 수 있고, 누수된 값의 소멸자는 실행되지 않는다.
  - 그래서 소멸자에 기대는 보장(`Secret` 제로화, 하드웨어 안전 상태)은 누수에 대비해야 한다. `Secret`과 하드웨어 핸들은 `Rc`에 넣을 수 없게 하고, 최종 안전 상태는 언어 밖의 워치독이 보장한다([03](03-safety.ko.md) 3.1).
- **비동기 프레임은 이동하지 않는다.** 프레임이 소유한 값을 빌린 참조가 `.await`를 넘으면 그 참조가 같은 프레임 안을 가리킬 수 있다. Rust는 이 문제를 `Pin`으로 풀었다. Salus는 C++20 코루틴처럼 프레임을 이동할 수 없는 객체로 만들고, `Pin`은 사용자에게 노출하지 않는다.
  - 퓨처 값은 고정된 프레임을 가리키는 핸들이다. 핸들은 실행기 큐로 옮길 수 있지만, 프레임은 처음 만든 자리에서 움직이지 않는다.
  - 프레임을 할당해야 하므로 Class C 모듈에서는 async를 쓸 수 없다.

## 2.11 어트리뷰트와 매크로

```salus
#[derive(Debug, Clone, DicomIod)]
#[req("SRS-IMG-014")]                       // 요구사항 추적([07](07-regulatory.md))
struct CtSlice { ... }

let glucose = loinc!("2345-7");             // 이름!(...) 형태는 컴파일 타임 매크로다
let path    = fhirpath!("Patient.name.where(use='official').family");
```

매크로는 위생적(hygienic)이다. 리터럴 검증과 코드 생성처럼 컴파일 타임에 할 수 있는 일에만 쓴다.

- 매크로와 `derive`는 컴파일러 안의 인터프리터 샌드박스에서 실행한다. 네트워크와 파일에는 접근할 수 없다. 빌드 중에 임의 코드가 실행되는 공급망 위험을 줄이기 위해서다. [CL-40]
- 데이터가 필요한 매크로는 읽을 데이터 파일을 패키지에 미리 선언하고, 그 해시를 잠금 파일에 고정한다. 그래야 빌드가 재현된다. [CL-40]
- `loinc!`는 형식과 체크 숫자만 검사한다. 코드가 실제로 있는지는 용어 체계의 릴리스 버전마다 다르므로, 실행 중에 용어 서비스나 선언한 릴리스 파일로 확인한다.

## 2.12 모듈, 패키지, 가시성

- 언어 설계에서 선언의 가시성은 기본적으로 모듈 비공개다. 다른 모듈에 공개할 선언에는 `export`를 붙인다. [CL-41]
- 시제품에서 `module`은 한 소스의 이름이다. 팀이 함께 실행할 프로그램과 검증 자료는 원하는 이름의 `.salproj` 파일에 적는다. 파일 하나를 실행하는 실험에는 `salus run hello.sal`이면 충분하다.

```salproj
entry "traceability.sal"; // 프로젝트 파일의 폴더를 기준으로 시작 소스를 찾는다.
requirements "traceability.requirements.txt"; // 목록의 ID를 소스의 구현·테스트와 대조한다.
// checks를 생략했으므로 trace와 test는 위 시작 소스를 검사한다.
```

`entry` 한 줄로 프로젝트가 성립한다. `checks`는 테스트·요구사항 추적에 읽을 파일이나 폴더이며 기본값은 시작 파일이다. `requirements`는 구현·테스트와 대조할 요구사항 ID 목록이다. 각 지시어는 최대 한 번 쓴다. 문자열, 세미콜론, 주석은 Salus에서 익힌 표기를 사용한다. 단위, 잡별 우선순위, 대기 위치와 요구사항별 검증 함수는 해당 소스에서 읽는다. [실행과 검증 방법](usage.ko.md#salproj로-프로그램과-검증-자료-공유하기)

프로젝트 선언은 다음 문법을 따른다. `entry`의 경로는 `.sal`로 끝나야 한다. 세 지시어는 프로젝트 문맥에서만 특별한 뜻을 가지므로 일반 소스의 변수 이름으로도 쓸 수 있다. 주석은 첫 선언 앞에도 올 수 있다.

```ebnf
project   = { directive } ;
directive = ("entry" | "checks" | "requirements") string ";" ;
```

시제품은 시작 소스가 가져온 로컬 모듈을 함께 검사하고 실행한다. `import dose.rate;`는 시작 소스가 있는 디렉터리(모듈 뿌리)의 `dose/rate.sal`을 읽으며, 그 파일은 `module dose.rate;`를 선언해야 한다. 가져온 모듈도 같은 뿌리에서 다른 모듈을 가져올 수 있고, 여러 경로로 가져온 모듈은 한 번만 읽는다.

```salus
module dose.rate;
import dose.round; // 이 파일에서 dose.round의 한정자는 마지막 성분인 round다.

export fn ml_per_hour(volume_ml: i32, minutes: i32) -> i32 {
    round::nearest(volume_ml * 60, minutes)
}
```

- 모듈을 통째로 가져오면 해당 함수는 `한정자::함수(...)`로 부른다. 기본 한정자는 그 파일이 직접 쓴 import 이름의 마지막 성분이다. `import dose.round as rounding;`으로 가져오면 이 파일에서는 `rounding::nearest(...)`로 부른다. 별칭은 모듈 경로와 선언을 바꾸지 않는다. 다른 파일의 일반 import는 그 파일 안에서만 보인다.
- 함수는 모듈 비공개가 기본이다. 같은 모듈에서는 비공개 함수도 부를 수 있고, 다른 모듈에서는 `export fn`만 부를 수 있다. 한정자 없는 호출은 그 파일의 함수와 그 파일에서 이름을 선택해 가져온 공개 함수를 찾는다.
- 로컬 모듈의 한정자가 같은 파일의 다른 import와 겹치거나, `io`·`text`·`time` 같은 내장 이름 공간 또는 그 파일의 구조체·열거형 이름과 같으면 오류다.
- `std`·`med`로 시작하는 import는 내장·의료 라이브러리 이름이라 파일에서 찾지 않는다. 시제품의 내장 함수는 지금처럼 import 없이도 쓸 수 있다.
- 진입점은 시작 소스의 `main`이다. 가져온 모듈에는 `main`이 없어도 되며, 있더라도 진입점이 되지 않는다. 순환 import는 순환을 닫는 import에서 보고한다.
- 가져온 모듈도 `async fn`, `.await`, 태스크 스코프(`task::scope`·`task::timeout_at`), `spawn`·`spawn_parallel`·`join_next`, 채널, `AtomicI32`, 가상 시계(`time::now`·`time::sleep_until`)를 시작 소스와 같은 규칙으로 쓴다. 계약·단언·소멸자·동기 함수의 제한과 CPU 잡의 효과 검사는 다른 모듈을 거친 호출에도 적용되며, 실행 오류는 연산이 있는 파일의 위치로 보고한다. 로컬 모듈의 묶음(`.{…}`)과 와일드카드(`.*`) import는 선택한 공개 이름을 현재 파일에서 한정자 없이 쓴다. 로컬 모듈을 가져오는 파일은 선택된 이름을 자동으로 재수출하지 않는다. 내장 라이브러리(`std`·`med`)의 별칭과 이름 선택은 시제품에서 거부한다. [실행 예제](../examples/modules/app.sal) · [사용법과 제한](usage.ko.md#여러-파일을-모듈로-나누어-호출하기) · [진단](../spec/diagnostics.ko.md#로컬-모듈-진단)

모듈 머리의 `export import dose.order.{Order, Verdict as Result};`는 공개 선언을 이름별로 재수출한다. 기재한 이름만 모듈의 공개 API에 들어가고 원래 선언의 타입과 가시성을 유지한다. [재수출 사용법](usage.ko.md#로컬-모듈의-공개-이름-재수출하기)

모듈을 통째로 가져오면 `export struct`·`export enum`도 함수와 같은 한정자로 쓴다. `import dose.order;` 뒤의 `order::Order`는 직접 가져온 `dose.order`가 선언한 공개 타입이고, 한정자 없는 `Order`는 현재 파일의 선언이나 선택해서 가져온 공개 타입을 가리킨다.

```salus
module dose.order;

export struct Order { export volume_ml: i32; export minutes: i32; }
export enum Verdict { Empty, Accepted(i32), TooFast { rate: i32, maximum: i32 } }
export struct Label { export order_id: i32; check: i32; } // check는 이 모듈만 읽고 쓴다.
```

```salus
module app;
import dose.order;
import dose.limit; // limit::judge(o: order::Order) -> order::Verdict

fn report(verdict: order::Verdict) -> str {
    match verdict {
        order::Verdict::Empty => "nothing to infuse",
        order::Verdict::Accepted(per_hour) => f"accepted at {per_hour} mL/h",
        order::Verdict::TooFast { rate, maximum } => f"{rate} mL/h exceeds {maximum} mL/h",
    }
}

fn main() {
    let orders: [order::Order; 1] = [order::Order { volume_ml: 250, minutes: 120 }];
    for o in orders {
        io::println(report(limit::judge(o)));
    }
}
```

- 한정 타입은 매개변수·반환·지역 변수 주석·구조체 필드·열거형 페이로드와 배열 원소(중첩 배열 포함)처럼 타입을 쓰는 모든 자리에 온다. 표기는 `한정자::타입` 한 단계이며, `a::b::Type` 같은 긴 경로는 구문 오류다. 한정자는 `import lib.i32;`의 `i32`나 `Range`·`u32`처럼 내장 타입 철자여도 되며, 타입 자리의 `i32::Data`는 내장 타입이 아니라 그 모듈의 타입이다. 예약어와 내장 이름공간(`task`, `Phi`, `Point3` 등)은 한정자가 될 수 없다.
- 타입의 식별은 그 타입을 선언한 모듈의 선언 하나다. 이름과 필드 배치가 같아도 다른 모듈의 선언이면 다른 타입이며, 다이아몬드로 두 경로에서 가져온 모듈의 타입은 같은 타입이다. 다른 모듈의 공개 함수를 거쳐 받은 값도 정의 모듈의 타입을 유지한다. [CL-41]
- 값을 받고 넘기고 추론하는 데는 그 타입 모듈의 import가 필요 없다. 타입 이름·구조체 리터럴·변형을 직접 쓸 때만 그 모듈을 직접 가져와야 한다.
- 다른 모듈의 구조체 필드는 `export` 필드만 읽을 수 있다. 값의 타입을 적었는지 추론했는지와 무관하다. 다른 모듈에서 구조체 리터럴(`order::Order { ... }`)을 쓰려면 타입과 모든 필드가 공개여야 하며, 비공개 필드가 있는 타입은 그 모듈의 공개 함수가 만든다. 받는 쪽은 그 값을 통째로 보관·전달·해제하고 공개 필드만 읽는다. [CL-41]
- 공개 열거형의 변형은 모두 공개다. `order::Verdict::Empty`와 `order::Verdict::Accepted(r)`는 생성자와 패턴에 같은 모양으로 쓴다. 이름 있는 변형의 생성자는 같은 모듈의 열거형처럼 모든 필드를 채운다(`order::Verdict::TooFast { rate, maximum }`). `..`로 나머지 필드를 생략하는 표기(`order::Verdict::TooFast { rate, .. }`)는 패턴에만 쓴다. 패턴은 `match`·`if let`·`let ... else`·`while let`·`for`에 쓰며, 완전성(exhaustiveness)·바인딩 규칙은 같은 모듈의 열거형과 같다. 중첩 변형 패턴도 직접 가져온 공개 열거형의 한정자를 사용한다.
- 비공개 구조체·열거형은 그 모듈 밖의 식에 값으로 나타날 수 없다. 공개 함수의 매개변수·반환 타입, 공개 필드의 타입, 변형 페이로드에 비공개 타입이 있으면(배열 안이어도) 그 함수를 다른 모듈에서 부르거나, 그 필드를 읽거나, 그 변형을 다른 모듈에서 만들거나 페이로드를 이름에 바인딩하는 위치에서 `E_MODULE_PRIVATE`다. 선언 자체와 모듈 안의 사용, 쓰지 않는 공개 함수는 오류가 아니며, `_`로 버린 페이로드도 값을 드러내지 않는다. [CL-41]

배포용 패키지에는 의존성 버전, 안전 등급, SOUP 메타데이터와 네트워크·파일·FFI·unsafe 권한이 필요하다. 이 항목들의 선언 문법과 검사는 P3에서 정한다. 설계상 컴파일러는 import와 unsafe·FFI 사용을 감사 정보와 대조한다. 포트·경로별 제한과 간접 호출까지 포함한 실행 경계는 배포 설정, OS 샌드박스와 프로세스 분리가 맡는다. [패키지 단계](08-roadmap.ko.md#831-트랙-l의-단계) [CL-63]

## 2.13 unsafe와 C/C++ 상호운용

v1에서는 C 라이브러리를 C ABI로 부른다. 선언은 바인딩 생성기가 C 헤더에서 만들고, 안전 래퍼로 감싼 뒤에 일반 코드에 노출한다.

```salus
struct CodecHandle;                      // C 쪽의 불투명 타입

extern "C" {                             // 바인딩 생성기가 C 헤더에서 만든 선언(호출은 모두 unsafe)
    fn codec_open(path: *const u8, len: usize) -> *mut CodecHandle;
    fn codec_close(h: *mut CodecHandle);
}

#[derive(Debug, Error)]
enum CodecError { OpenFailed }

/// 안전 래퍼: 수명은 RAII로 묶고, 널 반환은 Result로 바꾼다
export struct Codec {
    raw: *mut CodecHandle;

    export fn open(path: &str) -> Result<Codec> {
        #[safety("path는 len 바이트 동안 유효하고, codec_open은 이를 복사만 한다(라이브러리 문서). 널 반환은 실패로 본다")]
        unsafe {
            let raw = codec_open(path.as_ptr(), path.len());
            if raw.is_null() { return Err(CodecError::OpenFailed.into()); }
            Ok(Codec { raw: raw })
        }
    }

    ~Codec() {
        #[safety("raw는 open에서 받은 유효한 포인터이고, 소멸자는 한 번만 불린다")]
        unsafe { codec_close(self.raw); }
    }
}
```

C++ 헤더를 직접 읽는 `import cpp`는 장기 로드맵의 과제다([08](08-roadmap.ko.md) 8.13). 아래는 그 설계를 보여 주는 예다.

```salus
// doc: roadmap(import cpp, C++ 헤더 바인딩을 사용한다, Codex)
import cpp "vtkImageData.h" as vtk;     // Clang으로 헤더를 읽어 바인딩을 생성한다(전부 unsafe)

export fn to_vtk(v: &Volume) -> Result<vtk::Ptr<vtk::ImageData>> {
    let (x, y, z) = (i32::try_from(v.dims.x)?, i32::try_from(v.dims.y)?, i32::try_from(v.dims.z)?);
    #[safety("복사하기 전에 대상 버퍼의 원소 수가 voxels.len()과 같은지 확인한다. vtk 소유 버퍼로 복사하므로 반환 후 v의 수명과 무관하다")]
    unsafe {
        let img = vtk::ImageData::New();
        img.SetDimensions(x, y, z);
        img.AllocateScalars(vtk::VTK_SHORT, 1);
        if usize::try_from(img.GetNumberOfPoints())? != v.voxels.len() {
            return Err(VtkError::SizeMismatch.into());   // 크기가 다르면 복사하지 않는다. 불변식을 믿지 않고 확인한다
        }
        ptr::copy(v.voxels.as_ptr(), img.GetScalarPointer().cast::<i16>(), v.voxels.len());
        Ok(img)
    }
}
```

- `unsafe` 블록에는 `#[safety("근거")]`를 반드시 붙인다. `salus audit unsafe`가 전체 목록을 보고서로 만들고, 이 보고서는 위험 분석의 입력이 된다. [CL-42]
- 근거에는 그 코드가 실제로 기대는 안전 조건을 적는다. 위의 두 예에서는 포인터가 유효하다는 조건과 버퍼 크기가 같다는 조건이다. 안전 래퍼는 이런 크기·수명 조건을 근거 문장에 적는 데서 그치지 않고 **실행 시점에 확인**한다. FFI 너머의 버퍼에는 인터프리터의 검출도 미치지 않기 때문이다. 근거 문장의 질은 컴파일러가 검사할 수 없으므로 리뷰로 보장한다. [CL-42]
- 외부 C/C++ 코드는 모두 unsafe로 들어온다. 안전한 래퍼로 감싼 뒤에야 일반 코드에 노출한다. [CL-42]
- **단계적으로 도입한다.** 헤더 수준의 C++ 상호운용은 Swift도 여러 해에 걸쳐 다듬은 난제다. v1에서는 C ABI(`extern "C"`) 심(shim)과 바인딩 생성기만 제공하고, `import cpp`는 장기 로드맵의 과제로 둔다([08](08-roadmap.ko.md) 8.13).

## 2.14 개발 전용 API(`dev::`)

```salus
#[test]
fn reconstruct_rejects_too_few_slices() {
    let slices = fixtures::ct_slices(2);
    dev::breakpoint_if(slices.len() < 3);   // 테스트·실험 모듈에서만 쓸 수 있다
    dev::trace(f"슬라이스 {slices.len()}장");
    assert(reconstruct(&slices).is_err());  // 3장 미만으로는 볼륨을 만들 수 없다
}
```

- 중단점과 트레이스는 **소스를 고치지 않고 디버거에서 건다**. 대부분은 조건부 중단점과 로그포인트(멈추지 않고 값을 찍는 중단점)로 해결된다.
- `dev::`는 **테스트·실험 모듈**(`#[test]` 함수, `dev` 프로필 전용 모듈)에서만 쓸 수 있다. 제품 모듈에서 쓰면 프로필과 관계없이 컴파일 오류가 난다. [CL-20]
- `dev::` 호출의 인자는 두 엔진 모두에서 평가한다. 인터프리터에서는 디버거에 신호를 보내고, 계측 네이티브(test 프로필)에서는 아무 일도 하지 않는다. 어느 쪽이든 프로그램의 결과에는 영향을 주지 않는다.
- **테스트 전용 항목**: `#[test_only]`를 붙인 항목은 test 프로필에서만 컴파일된다. 테스트용 생성자나 가짜 PHI를 만드는 `PatientId::test` 같은 API가 여기에 해당한다. 제품 코드에서 쓰면 컴파일 오류가 나고, 릴리스 바이너리에는 들어가지 않는다. [CL-20]
- 처음 설계는 "릴리스 빌드에서만 컴파일 오류"였다. 하지만 그러면 배포 전에 소스를 고쳐야 하므로, 디버깅한 소스와 배포한 소스가 달라진다. 조용히 지우는 방식도 있지만, 그러면 인자 식의 부작용까지 사라져 두 엔진의 의미가 갈라진다. 그래서 두 방식 모두 택하지 않았다([09](09-conservative-review.ko.md) B12).
