# 언어 둘러보기

현재 시제품에서 실행되는 문법을 차례로 소개한다. 이 문서의 예제는 모두 세 실행기(AST·MIR·네이티브)에서 실행해 같은 출력을 확인했다. 설계 문서 [02-syntax](../02-syntax.md)에는 아직 구현하지 않은 문법도 있으므로, 지금 쓸 수 있는 범위는 이 문서와 [현재 상태](status.md)를 기준으로 삼는다.

단위·소유권·보호 값·`Result`는 [안전을 위한 타입](safety.md)에서 다룬다. [동시성](concurrency.md)은 태스크와 채널, [`async move { … }` 소유 퓨처](concurrency.md#소유-퓨처)를 소개한다.

## 프로그램의 모양

```salus
module clinic.queue;

fn waiting(total: i32, served: i32) -> i32 {
    total - served
}

fn main() {
    io::println(waiting(12, 5));
}
```

```text
7
```

- 첫 선언은 `module 이름;`이다. 이름은 점으로 구분할 수 있다.
- 함수는 `fn 이름(매개변수: 타입) -> 반환타입 { 본문 }`으로 쓴다. 반환 타입을 생략하면 값을 돌려주지 않는다.
- 블록의 마지막 식에 세미콜론이 없으면 그 값이 블록의 결과다. 함수 본문도 블록이므로 `return` 없이 값을 돌려준다. 중간에서 빠져나갈 때는 `return 값;`을 쓴다.
- 주석은 `//`로 시작한다.
- `io::println`, `text::field` 같은 내장 이름은 `import` 없이 쓸 수 있다.

프로그램의 시작 함수 `main()`은 매개변수 없이 선언한다. 동기·비동기 시작 함수는 `void`, `i32`, 또는 내장 `Error`를 쓰는 `Result<void>`를 반환할 수 있다. `Result<void>`는 끝까지 실행하면 암묵적으로 `Ok()`를 반환한다. `Err`로 반환하거나 `?`로 오류를 전파하면 정리 작업 뒤 고정 진단과 함께 종료 코드 1을 낸다. [실행과 기록의 결과](../usage.md#진입점의-결과)

## 값과 변수

```salus
module bindings;

fn main() {
    let limit: i32 = 8;         // 다시 대입할 수 없다
    var used: i32 = 0;          // var는 다시 대입할 수 있다
    used += 3;
    used = used + 1;
    let free: i32 = limit - used;
    let label = if free > 0 { "open" } else { "full" };
    io::println(f"{label}: {free} of {limit}");
}
```

```text
open: 4 of 8
```

- `let`은 불변, `var`는 가변이다. `let`으로 만든 이름에 대입하면 `E_TYPE`(`declare it with var`)이다.
- 타입은 `이름: 타입`으로 적고, 지역에서는 대부분 생략해도 추론한다. 다만 타입을 적지 않은 숫자 리터럴은 `f64`가 되므로, 정수로 쓸 값에는 `: i32`를 적는다(아래 [정수와 실수](#정수와-실수)).
- `if`는 값을 내는 식이다. 두 갈래의 타입이 같아야 한다.

모듈의 `const`는 타입을 명시하고 컴파일할 때 값을 정한다. 예를 들어 `export const MAX_RATE: f64[mL/h] = 999.9[mL/h];`로 공개하면 다른 소스에서 모듈을 직접 가져와 `limits::MAX_RATE`처럼 읽거나 이름을 선택해서 가져올 수 있다. 지역 바인딩은 같은 이름의 모듈 상수를 가릴 수 있다.

시제품 모듈 상수는 `i32`·`i64`·`f32`·`f64`의 단위 없는 형태와 수량형, `u8`, `u16`, `u32`, `bool`, `str`, `Code<Loinc>`, `Code<Snomed>`, `Code<Kcd<8>>`·`Code<Kcd<9>>`의 리터럴과 이미 선언된 타입의 상수 참조를 받는다. `f32`·`f64`와 무단위 `i32`의 사칙 연산과 단항 부호, 작은 부호 없는 정수의 `+`·`-`·`*`, `bool`의 `!`·`&&`·`||`도 평가한다. `i32[단위]`와 `i64[단위]` 상수의 환산도 컴파일 시점에 평가한다. `type HeartRate = u16 in 0..=350;`은 범위가 지정된 별도의 타입이다. `HeartRate::new(350)`은 `Result<HeartRate>`를 돌려주고, `HeartRate::of(300)`은 상수에서 값이 범위 안에 드는지 검사한다. `0..350`은 350을 제외한다. `type SpO2 = f32[%] in 0.0..=100.0;`의 경계는 기반 단위 `%`를 따른다. `SpO2::new(99.0[%])`처럼 입력에는 기반 타입과 단위가 필요하다. 같은 모듈 뒤쪽 선언을 참조할 수 있으며 순환 참조는 진단한다. 지역 `const`는 작은 부호 없는 정수와 `i32[단위]`의 상수식을 받는다. `constexpr fn twice(n: i32) -> i32 { n * 2 }`를 선언하면 `const WIDTH: i32 = twice(8);`을 컴파일할 때 16으로 평가한다. 같은 함수는 런타임에도 호출할 수 있다. 스칼라 인자·결과와 불변 지역 바인딩, 조건 분기, 조기 반환, 순수 스칼라 연산 및 다른 `constexpr fn` 호출이 가능하다. 모듈 상수 선언이나 모듈의 `constexpr fn` 본문을 수정하려면 다시 컴파일한다. [상수 함수의 실행과 제약](../prereg/p1a-doc-typecheck.md#상수-함수)

### 기본 타입

| 타입 | 값 | 비고 |
|---|---|---|
| `i32` | 부호 있는 32비트 정수 | 정수 계산의 기본. 오버플로와 0 나눗셈은 실행 중 `E_RUNTIME`으로 멈춘다 |
| `i64`, `u8`, `u16`, `u32` | 다른 폭의 정수 | 리터럴 범위를 검사한다. 넓히는 변환은 `.into()`, 좁히는 변환은 `u8::try_from(값)` |
| `f32`, `f64` | 단정밀도·배정밀도 실수 | 무문맥 리터럴은 `f64`다. `let p: f32[%] = 98.0[%];`는 원문에서 binary32로 직접 반올림한다. 두 폭의 동적 값은 암묵적으로 섞지 않는다 |
| `bool` | `true`, `false` | `&&`, `\|\|`는 단락 평가한다 |
| `str` | 문자열 값 | 리터럴은 `"..."`, 보간은 `f"..."` |
| `String` | 소유하는 문자열 | `String::from("...")`이나 기대 타입이 `String`인 `"...".into()`로 만든다. `.clone()`으로 별도 소유 값을 얻고 `&이름`으로 빌려준다 |

### 정수와 실수

타입을 적지 않은 숫자식은 `f64`로 계산한다. 정수 나눗셈이 필요하면 `i32` 문맥을 만든다.

```salus
module numbers;

fn half(n: i32) -> i32 { n / 2 }

fn main() {
    io::println(half(-7));      // i32 나눗셈은 0을 향해 버린다
    io::println(-7 / 2);        // 문맥이 없으면 f64다
    let n: i32 = 10;
    io::println((7 / 2) + n);   // 오른쪽의 i32가 왼쪽 항에도 적용된다
    let wide: i64 = 3000000000;
    io::println(wide);
}
```

```text
-3
-3.5
13
3000000000
```

정수 철자는 10진수와 `0x` 16진수, `0b` 2진수를 지원한다. 첫 자릿수 뒤에 `_`를 쓸 수 있다. 10진 실수의 가수에도 구분자를 쓸 수 있으며 지수의 선택적 부호 뒤에는 10진 숫자만 적는다. `let n: i32 = 2147483648;`처럼 범위를 벗어난 리터럴은 `check`가 `E_TYPE`으로 거부한다. 실행 중에 범위를 넘는 계산(`2147483647 + 1`)은 그 연산자 위치에서 `E_RUNTIME`으로 멈춘다. 조용히 넘쳐 돌아가는 일은 없다. 단위 없는 `f64`는 `f64::NAN`과 `f64::INFINITY`를 명시할 수 있다. `a.min(b)`와 `a.max(b)`는 어느 쪽이 NaN이어도 NaN을 돌려주며, `a.is_nan()`으로 확인한다. 단위가 있거나 없는 `f64`의 `a.is_finite()`는 두 부호의 0과 유한값에 참, NaN과 두 부호의 무한에 거짓을 돌려준다. `f64::NAN as f64[mg]`처럼 직접 쓴 특수값에는 명시적으로 단위를 붙일 수 있다. 산술과 단위 환산은 기존 유한성 검사를 적용한다. [NaN 검수](../../spec/p0-hazards.md#검증-id-읽기)

## 제어 흐름

```salus
module loops;

fn main() {
    var total: i32 = 0;
    for i in 1..=4 {            // 1, 2, 3, 4. 끝을 빼려면 1..4
        total += i;
    }
    io::println(total);

    let samples: [i32; 3] = [120, 250, 90];
    var slow: i32 = 0;
    for value in samples {      // 고정 길이 배열을 순회한다
        if value >= 200 {
            slow += 1;
        }
    }
    io::println(slow);

    var countdown: i32 = 3;
    while countdown > 0 {
        countdown -= 1;
        if countdown == 1 {
            break;              // continue도 쓸 수 있다
        }
    }
    io::println(countdown);
}
```

```text
10
1
1
```

`for`는 고정 길이 배열, 정수 범위(`a..b`, `a..=b`), 공유 대여한 `Vec`를 순회한다. `Vec`는 `for value in &values`로 빌린다. `for await item in producer { … }`는 비동기 함수에서 소유 생산자 식을 한 번 평가한다. 생산자의 `async fn next(&self) -> Option<T>`를 차례로 직접 기다려 `Some`의 항목으로 본문을 실행하고 `None`에서 끝난다. 항목이 `Result`면 본문에서 `?`나 패턴으로 처리한다.

## 배열

고정 길이 배열의 타입은 `[원소타입; 길이]`다. 첨자는 `i32`이고, 범위 밖 첨자는 실행 중 `E_RUNTIME`으로 멈춘다.

```salus
module arrays;

fn last(samples: [i32; 3]) -> i32 {
    samples[samples.len() - 1]
}

fn main() {
    let samples: [i32; 3] = [5, 9, 12];
    let zeros: [i32; 3] = [0; 3];   // 같은 값을 세 번 반복한다
    io::println(last(samples));
    io::println(last(zeros));
}
```

```text
12
0
```

길이가 실행 중에 정해지는 컬렉션은 `Vec<T>`다. `Vec::<T>::new()`로 만들고 `push`로 추가하고 `len()`으로 길이를 읽는다. 원소는 공유 순회로 읽으며, `remove(index)`로 원소 하나를 꺼내거나 `retain(|value| …)`으로 조건을 만족하는 원소만 남길 수 있다. 첨자 읽기는 후속 범위다. 예제는 [안전을 위한 타입](safety.md#소유하는-컬렉션-vec)에 있다.

## 튜플

`(i32, bool)`은 첫 원소가 `i32`이고 둘째가 `bool`인 튜플 타입이다. `(count, ready)`로 값을 만들고 `pair.0`, `pair.1`로 원소를 고르거나 `let (count, ready) = pair;`로 분해한다. 원소 순서와 개수, 각 타입이 모두 일치해야 한다. 중첩 튜플은 `nested.0.1`로 접근하고 `let ((x, y), _) = nested;`처럼 분해한다. `_`는 남기지 않는 자리이고 `_issues`는 읽을 수 있는 이름이다. 한 원소 타입은 `(T)` 또는 `(T,)`, 값은 `(value,)`, 패턴은 `(value)`로 적는다. `(value)` 식은 괄호식이며, `()`는 값 없는 `void`다. 현재 튜플 패턴의 슬롯은 이름, `_`, 중첩 튜플을 받는다.

## 구조체

```salus
module order;

struct Order {
    id: i32;
    urgent: bool;

    fn routine(id: i32) -> Order {          // 수신자가 없는 연관 함수. Order::routine(…)으로 부른다
        Order { id: id, urgent: false }
    }

    fn label(&self) -> str {                // &self를 받는 메서드. order.label()로 부른다
        if self.urgent { "urgent" } else { "routine" }
    }

    async fn label_after_wait(&self) -> str {
        time::sleep_until(1).await;
        self.label()
    }

    fn expedite(&mut self) {
        self.urgent = true;
    }

    fn finish(self) -> str {
        f"{self.id} {self.label()}"
    }
}

async fn main() {
    let first = Order::routine(7);
    var second = Order::routine(8);
    second.expedite();
    let label = first.label_after_wait().await;
    io::println(f"{first.id} {label}");
    io::println(second.finish());
}
```

```text
7 routine
8 urgent
```

- 필드는 `이름: 타입;`으로 선언하고 `타입 { 필드: 값 }`으로 만든다. 모듈에서 `struct Box<T> { value: T; }`처럼 타입 매개변수 하나를 선언하면 `Box::<i32> { value: 7 }`로 구체 값 `Box<i32>`를 만든다. `struct State<T>;`에서처럼 필드가 없어도 인자가 다르면 별개 타입이다. 구체 필드는 일반 구조체의 공개성, 이동과 정리 규칙을 따른다. [타입 특수화와 검증](../prereg/p1a-doc-typecheck.md#단일-타입-인자를-받는-명목-구조체)
- `Order { urgent: true, ..first }`는 명시한 필드의 값을 소스 순서대로 평가한 뒤 같은 명목 타입의 기반 식을 한 번 평가한다. 생략한 필드는 선언 순서대로 복사하거나 이동한다. 명시로 덮어쓴 자리의 옛 값은 이름이나 필드 경로로 준 원본에 남는다. 기반이 임시값이면 남은 필드는 일반 임시값 수명에 따라 해제된다. 값이 있는 명시 필드 뒤에는 쉼표를 쓰며 `field: a..b`는 범위 필드로 해석한다.
- 공유 대여나 배열 첨자의 값, 소멸자가 있는 구조체에서 소유 필드를 이동할 수 없다. 다른 모듈의 구조체를 갱신할 때는 기반에서 가져오는 필드까지 모두 공개여야 한다. [동작과 원문 대조](../prereg/p1a-doc-typecheck.md#구조체-갱신-리터럴)
- 동기 메서드는 `&self`로 읽거나 `&mut self`로 필드를 바꾼다. `&mut self` 메서드는 `var`로 만든 이름이나 그 필드에서 부른다. 메서드 안에서 다시 `self`나 그 필드를 수신자로 쓸 수 있다.
- 일반 구조체의 동기 수신자 메서드는 `fn echo<T>(&self, value: T) -> T { value }`처럼 타입 매개변수 하나를 선언하고 `order.echo::<i32>(7)`처럼 호출한다. `Box<T>`의 동기 수신자 메서드는 `T`를 수신자가 이미 가진 타입 인자로 결정한다. 두 경우 모두 본문은 구체 타입마다 검사하며, 별칭은 원래 선언과 같은 타입이다. 수신자와 인자의 이동·대여 규칙은 일반 메서드와 같다. [명시 타입 인자](../prereg/p1a-doc-typecheck.md#명시적-타입-인자를-받는-동기-메서드) · [제네릭 수신자](../prereg/p1a-doc-typecheck.md#제네릭-수신자와-비식별화-타입-상태)
- `fn apply<F: Fn>(&self, callback: F, value: i32) -> i32 { callback(value) }`는 동기 클로저의 타입을 인자에서 얻는다. `apply(|n: i32| n + 1, 7)`처럼 직접 넘기거나 지역 이름으로 전달한다. 메서드는 호출 중에 콜백을 빌려 여러 번 부를 수 있다. [콜백 범위와 소유 퓨처](../prereg/p1a-doc-typecheck.md#동기-메서드의-fn-콜백)
- 비동기 `&self` 메서드는 `first.label_after_wait().await`처럼 부른 자리에서 직접 기다린다. 대기 중에도 `first`는 호출자가 소유하며 그 뒤에 다시 쓸 수 있다.
- `self`는 수신자를 메서드에 옮긴다. 예제의 `second.finish()`가 끝난 뒤에는 `second`를 쓸 수 없다. 비동기 값 수신자 메서드는 `item.close().await`처럼 직접 기다린다.
- 소멸자 `~타입() { … }`는 [안전을 위한 타입](safety.md#소유권과-이동)에서 다룬다.

## 열거형과 match

열거형의 변형은 값이 없는 형태, 위치 필드 형태, 이름 있는 필드 형태를 쓸 수 있다. `match`는 모든 경우를 처리해야 하며, 빠뜨리면 `E_MATCH`가 누락된 값을 알려 준다.

```salus
module triage;

enum Job {
    Idle,
    Queued(i32),
    Held { count: i32, retry: bool },
}

fn describe(job: Job) -> str {
    match job {
        Job::Idle => "idle",
        Job::Queued(count) | Job::Held { count, .. } if count < 0 => "invalid",
        Job::Queued(count) => f"queued {count}",
        Job::Held { retry: again, .. } if again => "retry",
        Job::Held { count, .. } => f"held {count}",
    }
}

fn level(score: i32) -> str {
    match score {
        0 => "none",
        1..=3 => "low",
        4 | 5 => "mid",
        _ => "high",
    }
}

fn main() {
    io::println(describe(Job::Queued(3)));
    io::println(describe(Job::Held { count: 7, retry: true }));
    io::println(describe(Job::Held { count: 7, retry: false }));
    io::println(level(2));
    io::println(level(9));
}
```

```text
queued 3
retry
held 7
low
high
```

- 분기는 위에서 아래로 처음 맞는 것을 고른다. `if 조건`(가드)이 거짓이면 다음 분기를 본다.
- `other => return value`는 선택한 분기에서 현재 함수를 바로 끝낸다. 반환값에는 함수의 반환 타입이 적용되고, 이 분기 자체에는 `match`에 합칠 값이 없다. `void` 함수에서는 `other => return`으로 값을 생략할 수 있다.
- `_`는 남은 값을 무시하고, `other => …`는 남은 값 전체를 `other`에 바인딩한다. 이 이름은 해당 분기의 가드와 본문에서만 보인다. 소유 값은 가드에서 읽고 분기가 선택되면 본문에서 옮길 수 있다.
- `|`의 각 대안은 같은 이름을 같은 타입으로 바인딩한다. `..`으로 나머지 필드를 무시한다.
- 정수는 리터럴과 범위(`1..=3`), 문자열은 리터럴로 맞춘다.
- 변형은 `Job::Queued`처럼 열거형 이름을 붙여 쓴다.
- `Option`의 `None`·`Some(…)`와 `Result`의 `Ok(…)`·`Err(…)`는 한정자를 생략할 수 있다.

### 패턴으로 값 꺼내기

`if let`, `while let`, `let … else`는 패턴이 맞을 때만 값을 꺼낸다. `let … else`의 `else` 블록은 반드시 `return`·`break`·`continue`로 빠져나가야 한다.

```salus
module records;

enum Record {
    End,
    Line(str),
}

fn code_of(record: Record) -> str {
    let Record::Line(line) = record else {
        return "end";
    };
    let "REPLY" = text::field(line, "|", 0) else {
        return "skipped";
    };
    let code = text::field(line, "|", 1);
    if let "" = code {
        return "empty";
    }
    code
}

fn main() {
    io::println(code_of(Record::Line("REPLY|ACK")));
    io::println(code_of(Record::Line("EVENT|ACK")));
    io::println(code_of(Record::Line("REPLY|")));
    io::println(code_of(Record::End));
}
```

```text
ACK
skipped
empty
end
```

## 함수 더 보기

```salus
module calls;

fn scale(value: i32, factor: i32 = 2, offset: i32 = 0) -> i32 {
    value * factor + offset
}

fn main() {
    io::println(scale(3));                      // 기본값을 쓴다
    io::println(scale(3, offset: 1));           // 중간 인자를 건너뛰고 이름으로 준다
    io::println(scale(3, offset: 1, factor: 10));

    fn twice(n: i32) -> i32 { n * 2 }           // 블록 안의 지역 함수
    let add = |x: i32, y: i32| x + y;           // 클로저
    io::println(add(twice(2), 1));
}
```

```text
6
7
31
5
```

- 위치 인자를 먼저 쓰고 나머지를 `이름: 값`으로 줄 수 있다. 인자 식은 적은 순서대로 한 번씩 평가한다.
- 매개변수에 `= 식`으로 기본값을 둔다.
- 지역 함수와 일반 클로저는 바깥 지역을 캡처하지 않는다. 일반 비동기 클로저의 대여 캡처는 `async` 위치에서 `E_BORROW`로 거부한다.
- 비동기 함수에서 `let next = async |n: i32| -> i32 { n + 1 };`를 정의하고 `next(2).await`로 직접 부를 수 있다. 식 본문도 쓸 수 있다. `(async |n| n + 1)(input).await`와 같은 즉시 호출은 인자에서 타입을 얻는다. 일반 비동기 클로저를 콜백으로 전달·등록하거나 독립 태스크로 보낼 수 없으며, 기존 `task::scope(async |scope| { … })`는 별도의 구조적 태스크 본문이다.

### 계약

함수의 전제와 결과를 `pre`, `post`로 적는다. 실행 중에 검사하고, 어기면 그 계약의 위치에서 `E_RUNTIME`으로 멈춘다.

```salus
module contracts;

fn difference(upper: i32, lower: i32) -> i32
    pre(upper >= lower)
    post(result: result >= 0)
{
    upper - lower
}

fn main() {
    let gap = difference(7, 3);
    assert(gap == 4);
    io::println(gap);
}
```

```text
4
```

`difference(3, 7)`을 부르면 `pre` 줄에서 `precondition failed in difference`로 멈춘다. 계약 조건은 `bool`이어야 하고, 조건식 안에서 출력하거나 입력을 읽을 수 없다(`E_TYPE`).

## 문자열과 입출력

| 함수 | 하는 일 |
|---|---|
| `io::println(값)` | 값을 한 줄로 출력한다. 단위가 있으면 함께 출력한다 |
| `io::read_line()` | 표준 입력에서 한 줄을 줄 끝 문자와 함께 읽는다. EOF에서는 빈 문자열을 돌려준다 |
| `text::field(문자열, 구분자, 번호)` | 구분자로 나눈 필드 하나를 돌려준다. 번호는 0부터, 없는 필드는 빈 문자열이다 |
| `text::field_count(문자열, 구분자)` | 필드 수를 돌려준다 |
| `text::byte_len(문자열)` | UTF-8 바이트 수를 돌려준다 |
| `log::info(문자열)` | 일반 로그를 한 줄 남긴다. 보호 값은 넣을 수 없다 |
| `trace::audit(문자열)` | 감사 스트림(표준 오류)에 `audit:` 접두사와 함께 남긴다 |

```salus
module echo;
// stdin: ACK\n\nBUSY\nSTOP\nOK\n

fn main() {
    var seen: i32 = 0;
    while true {
        let raw = io::read_line();
        if raw == "" {                                  // EOF
            break;
        }
        let line = text::field(text::field(raw, "\r\n", 0), "\n", 0);  // 줄 끝을 뗀다
        if line == "" {
            continue;                                   // 빈 줄은 건너뛴다
        }
        if line == "STOP" {
            break;
        }
        seen += 1;
        io::println(match line {
            "OK" | "ACK" => "accepted",
            "BUSY" => "retry",
            _ => "unknown",
        });
    }
    io::println(f"{seen} replies");
}
```

```text
accepted
retry
2 replies
```

위 출력은 `printf 'ACK\n\nBUSY\nSTOP\nOK\n' | salus run echo.sal`의 결과다. 입력 파일은 `salus run --input 파일 echo.sal`로도 줄 수 있다.

## 여러 파일로 나누기

`import a.b;`는 시작 소스가 있는 디렉터리(모듈 뿌리)의 `a/b.sal`을 읽는다. 그 파일은 `module a.b;`를 선언해야 한다. 다른 모듈에서는 `export`를 붙인 함수·구조체·열거형만 쓸 수 있고, 마지막 이름 성분을 붙여 부른다.

```text
bag_timer/
├── main.sal            module bag_timer;     import pump.settings; import pump.bag;
└── pump/
    ├── settings.sal    module pump.settings; export fn rate(state: str) -> i32 { … }
    └── bag.sal         module pump.bag;      export fn minutes_left(…) -> i32 { … }
```

`main.sal`에서는 `settings::rate("RUN")`, `bag::minutes_left(400, 100)`처럼 부른다. 이 구조는 [`examples/bag_timer/`](../../examples/bag_timer/)에 그대로 있다.

```sh
printf 'RUN\nFAST\n' | salus run examples/bag_timer/main.sal
```

| import 형태 | 쓰는 법 |
|---|---|
| `import dose.rate;` | `rate::ml_per_hour(…)` |
| `import dose.rate as r;` | `r::ml_per_hour(…)` |
| `import dose.rate.ml_per_hour as dose_per_hour;` | `dose_per_hour(…)` |
| `import dose.rate.{ml_per_hour};` | `ml_per_hour(…)` |
| `import dose.rate.*;` | 공개 이름을 모두 바로 쓴다 |
| `export import dose.order.{Order};` | 가져온 이름을 이 모듈의 공개 이름으로 다시 내보낸다 |

- 점 경로 끝이 모듈이면 모듈 한정자를 만들고, 모듈이 없으면 바로 앞 모듈의 공개 이름을 고른다. 두 가지가 모두 가능하면 `E_NAME`이다. `.{이름}`으로 항목을 명시할 수 있다.
- 다른 모듈의 `export`하지 않은 이름과 비공개 필드는 `E_MODULE_PRIVATE`로 막는다.
- 이름이 같은 구조체라도 정의한 모듈이 다르면 다른 타입이다.
- 가져온 모듈 안에서 난 오류는 그 모듈 파일의 행·열로 보고한다.

더 큰 예제는 [`examples/modules/`](../../examples/modules/)에, 전체 규칙은 [사용법의 모듈 절](../usage.md#여러-파일을-모듈로-나누어-호출하기)에 있다.

## 아직 쓸 수 없는 문법

설계 문서에는 있지만 시제품이 아직 받지 못하는 것들이다. 쓰면 대개 `E_SYNTAX`나 `E_NAME`, `E_TYPE`이 난다.

- 제네릭 독립 함수·비동기 메서드, 제네릭 구조체의 다중 타입 인자, `concept`, 배열의 컴파일 시 계산
- 일반 구조체 `&mut` 참조, 비동기 `&mut self`와 일반 비동기 구조체 대여 매개변수, 참조를 구조체에 보관하기
- `loop`, 스트림 처리 API, 독립 함수의 클로저 매개변수, 제네릭 `FnMut`·`FnOnce` 제약 및 비동기 `async move |…|` 클로저
- `f64` 기반 범위 타입, 추가 코드 체계와 일반 매크로
- `std.net`·`med.hl7`·`med.pacs` 같은 표준·의료 라이브러리(일부 실험용 모듈만 있다)
- 안전 등급 프로파일(`#![safety_class(B)]`)

무엇이 어느 단계에 계획되어 있는지는 [현재 상태](status.md)에서 볼 수 있다.

### LOINC 리터럴

`loinc!("2345-7")`는 문자열 리터럴의 ASCII 숫자 본체, 하이픈, 한 자리 Mod 10 체크 숫자를 컴파일할 때 검사한다. 결과는 코드 철자를 보존하는 `Code<Loinc>`다. 이 타입은 복사, 같은 타입끼리의 `==`·`!=` 비교, 상수와 함수 인자·반환에 쓸 수 있다. 일반 문자열이나 별개 명목 타입은 코드 인자에 전달할 수 없다. 체크 숫자 검사는 용어집 등재 여부를 확인하는 별도 절차를 대신하지 않는다. [공식 Mod 10 규칙](https://loinc.org/kb/users-guide/calculating-mod-10-check-digits) · [원문 시험](../prereg/p1a-doc-typecheck.md#loinc-리터럴과-명목-코드)

### SNOMED CT 리터럴

`snomed!("22298006")`는 선행 0이 없는 6–18자리 ASCII 숫자와 Verhoeff 체크 숫자를 컴파일할 때 검사한다. `Code<Snomed>`에는 국제 개념 식별자(partition `00`)와 확장 개념 식별자(partition `10`)를 쓸 수 있다. 확장 식별자는 항목 뒤에 7자리 네임스페이스를 포함한다. 두 코드 체계와 일반 문자열은 타입이 다르다. 네임스페이스의 배정 여부, 릴리스에 실제로 포함되는지, 그 릴리스에서 활성인지 여부는 별도로 확인한다. [SNOMED CT 식별자 명세](https://docs.snomed.org/snomed-ct-specifications/snomed-ct-release-file-specification/snomed-ct-identifiers) · [원문 시험](../prereg/p1a-doc-typecheck.md#snomed-ct-개념-리터럴)

### 한국표준질병·사인분류 리터럴

`kcd!("I21.9", edition: 9)`는 `Code<Kcd<9>>`를 만든다. `edition: 8`의 결과인 `Code<Kcd<8>>`에는 별도의 타입이 적용된다. 두 판 모두 ASCII 대문자 한 자와 숫자 두 자리로 시작하며, 점을 쓰면 뒤에 숫자 1–3자리가 필요하다. `H26.0`, `H26.00`, `H26.000`의 후행 0은 각각 보존한다. 본분류의 단일 코드 철자를 검사하며 특정 판의 분류표 등재는 별도다. [통계청 제9차 개정 자료 붙임 1](https://kostat.go.kr/boardDownload.es?bid=246&list_no=437418&seq=1#page=4) · [원문 시험](../prereg/p1a-doc-typecheck.md#kcd-판-구분과-원문-타입-검사)

### 동기 소유 클로저

`var sender = move |msg: Message| queue.push(msg);`처럼 동기 `move` 클로저는 식이나 블록을 본문으로 쓴다. 소유한 구조체나 `Vec`는 클로저로 이동한다. 원래 `queue`가 `let`이어도 새 클로저의 소유 상태는 제자리에서 바꿀 수 있다. 필드를 바꾸거나 배타 메서드를 부르는 `FnMut`는 `var`로 바인딩하고 여러 번 호출한다. 읽기만 하는 `Fn`은 `let`에서 반복 호출할 수 있고, 소유 캡처를 소비하는 `FnOnce`는 한 번만 호출할 수 있다. 전체 캡처 바인딩을 다시 대입하는 연산은 아직 지원하지 않는다. [원문과 소유권 검증](../prereg/p1a-doc-typecheck.md#동기-소유-클로저의-식-본문과-호출-모드)

### 파이프 연산자

`x |> f(a)`는 `f(x, a)`로, `x |> t.run(a)`는 `t.run(x, a)`로 검사하고 실행한다. 수신자 식과 각 인자의 실행 순서는 직접 호출과 같다. `x |> opt?.run(a)`는 `opt`가 `None`일 때 `x`와 `a`를 평가하지 않는다. 파이프는 왼쪽부터 묶이며 범위 연산보다 느슨하고 대입보다 강하게 결합한다. 오른쪽은 호출로 끝나야 한다. 전체 호출 결과에 `?`를 쓰려면 `(x |> f(a))?`처럼 괄호로 묶는다. `(deadline |> task::timeout_at(async |s| { … })).await`와 `(async |s| { … } |> task::scope()).await`도 기존 구조적 태스크를 실행한다. [파이프 원문 대조](../prereg/p1a-doc-typecheck.md#파이프-연산자와-직접-호출)
