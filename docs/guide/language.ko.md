# 언어 둘러보기

> **언어**: [English](language.md) | **한국어**

현재 시제품에서 실행되는 문법을 차례로 소개한다. 이 문서의 예제는 모두 세 실행기(AST·MIR·네이티브)에서 실행해 같은 출력을 확인했다. 설계 문서 [02-syntax](../02-syntax.ko.md)에는 아직 구현하지 않은 문법도 있으므로, 지금 쓸 수 있는 범위는 이 문서와 [현재 상태](status.ko.md)를 기준으로 삼는다.

단위·소유권·보호 값·`Result`는 [안전을 위한 타입](safety.ko.md)에서 다룬다. [동시성](concurrency.ko.md)은 태스크와 채널, [`async move { … }` 소유 퓨처](concurrency.ko.md#소유-퓨처)를 소개한다.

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

프로그램의 시작 함수 `main()`은 매개변수 없이 선언한다. 동기·비동기 시작 함수는 `void`, `i32`, 또는 내장 `Error`를 쓰는 `Result<void>`를 반환할 수 있다. `Result<void>`는 끝까지 실행하면 암묵적으로 `Ok()`를 반환한다. `Err`로 반환하거나 `?`로 오류를 전파하면 정리 작업 뒤 고정 진단과 함께 종료 코드 1을 낸다. [실행과 기록의 결과](../usage.ko.md#진입점의-결과)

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

### 상수와 컴파일 시 계산

모듈의 `const`는 타입을 적고, 값은 컴파일할 때 정해진다. `constexpr fn`으로 선언한 함수는 상수 초기자에서 부를 수 있다.

```salus
module constants;

constexpr fn twice(n: i32) -> i32 { n * 2 }

const BEDS_PER_WARD: i32 = 8;
const CAPACITY: i32 = twice(BEDS_PER_WARD);     // 컴파일할 때 16으로 계산한다
const MAX_RATE: f64[mL/h] = 999.9[mL/h];

fn main() {
    io::println(CAPACITY);
    io::println(MAX_RATE);
    io::println(twice(21));                     // 같은 함수를 실행 중에도 부를 수 있다
}
```

```text
16
999.9 mL/h
42
```

- 상수에는 정수·실수와 그 단위 수량, `bool`, `str`, [코드 값](safety.ko.md#코드-체계), [범위 타입](safety.ko.md#범위를-가진-타입)의 값을 둘 수 있다. 초기자에는 리터럴, 다른 상수, 사칙 연산과 논리 연산, 정수 수량의 단위 환산, `constexpr fn` 호출을 쓴다.
- 같은 모듈의 뒤쪽 상수를 참조할 수 있다. 서로를 참조하는 순환은 진단한다.
- `constexpr fn`은 스칼라 인자와 결과, 불변 지역 바인딩, 조건 분기, 조기 반환, 다른 `constexpr fn` 호출을 쓸 수 있다. 실행 중에도 보통 함수처럼 부른다.
- `export const MAX_RATE: …`로 공개하면 다른 모듈에서 `limits::MAX_RATE`처럼 읽거나 이름을 골라 가져온다. 지역 바인딩은 같은 이름의 모듈 상수를 가린다.
- 함수 안의 지역 `const`는 작은 부호 없는 정수와 `i32[단위]`의 상수식을 받는다.

[상수 함수의 실행과 제약](../prereg/p1a-doc-typecheck.ko.md#상수-함수)

### 기본 타입

| 타입 | 값 | 비고 |
|---|---|---|
| `i32` | 부호 있는 32비트 정수 | 정수 계산의 기본. 오버플로와 0 나눗셈은 실행 중 `E_RUNTIME`으로 멈춘다 |
| `i64`, `u8`, `u16`, `u32` | 다른 폭의 정수 | 리터럴 범위를 검사한다. 값을 잃지 않는 변환은 `as`로 적는다(`count as i64`, `count as f64`, `small as f32`). 원본 타입의 모든 값이 대상에 정확히 들 때만 되므로 `f32`로는 `u8`·`u16`까지, `f64`로는 `i32`·`u32`까지다. 값을 잃을 수 있는 변환은 `u8::try_from(값)`으로 한다 |
| `f32`, `f64` | 단정밀도·배정밀도 실수 | 타입이 지정되지 않은 리터럴은 `f64`다. `let p: f32[%] = 98.0[%];`는 원문에서 binary32로 직접 반올림한다. 두 폭의 동적 값은 암묵적으로 섞지 않는다 |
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

정수 철자는 10진수와 `0x` 16진수, `0b` 2진수를 지원하고, 첫 자릿수 뒤에 `_`로 자리를 구분할 수 있다(`1_000_000`, `0xFF_FF`). 실수의 가수에도 구분자를 쓸 수 있다.

- `let n: i32 = 2147483648;`처럼 범위를 벗어난 리터럴은 `check`가 `E_TYPE`으로 거부한다.
- 실행 중에 범위를 넘는 계산(`2147483647 + 1`)은 그 연산자 위치에서 `E_RUNTIME`으로 멈춘다. 조용히 넘쳐 돌아가는 일은 없다.
- 나머지 연산자 `%`는 단위 없는 같은 정수 타입(`i32`, `i64`, `u32`, `u64`) 두 개에 쓰고, `*`·`/`와 우선순위가 같다. 몫을 0 쪽으로 버리는 `/`의 나머지라 부호가 왼쪽 피연산자를 따른다(`-7 % 3`은 `-1`, `7 % -3`은 `1`). 0으로 나누거나 부호 있는 정수에서 `MIN % -1`을 계산하면 `/`와 같이 그 연산자에서 `E_RUNTIME`으로 멈춘다. `%=`도 쓸 수 있다. `f64`·`f32`의 `%`는 `E_TYPE`, 정수 단위 수량의 `%`는 `E_UNIT`이다.

`f64`의 특수값은 이름으로만 쓴다. 단위 없는 `f64`에는 `f64::NAN`과 `f64::INFINITY`가 있고, 단위를 붙이려면 `f64::NAN as f64[mg]`처럼 명시한다.

| 메서드 | 결과 |
|---|---|
| `a.is_nan()` | NaN이면 참 |
| `a.is_finite()` | 유한값과 두 부호의 0에 참, NaN과 무한에 거짓. 단위 수량에도 쓸 수 있다 |
| `a.min(b)`, `a.max(b)` | 어느 한쪽이 NaN이면 NaN을 돌려준다. NaN이 조용히 사라지지 않는다 |

산술과 단위 환산에는 따로 유한성 검사가 적용된다. 실수를 `0.0`이나 `-0.0`으로 나누면(`0.0 / 0.0` 포함) 무한대나 NaN을 돌려주지 않고 그 연산자에서 `E_RUNTIME`의 `division by zero`로 멈춘다. 결과가 무한대나 NaN이 되는 `f64`·`f32`의 `+`·`-`·`*`·`/`도 그 연산자에서 멈춘다. 모듈 상수 초기식에 쓴 `1.0 / 0.0`은 실행하기 전에 `check`가 `E_TYPE`으로 거부한다. 유한한 수를 `f64::INFINITY`로 나눈 0처럼 결과가 유한하면 멈추지 않는다. [03 §3.3](../03-safety.ko.md#33-c의-ub를-하나씩-없애기) · [NaN 검수](../../spec/p0-hazards.ko.md#검증-id-읽기)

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

`for`는 고정 길이 배열, 정수 범위(`a..b`, `a..=b`), 공유 대여한 `Vec`(`for value in &values`)를 순회한다. 비동기 스트림 생산자를 순회하는 `for await`는 [동시성](concurrency.ko.md#비동기-순회)에서 다룬다.

조건 없이 반복하는 `loop`는 `break`로만 끝난다. `break 값`을 쓰면 그 값이 `loop` 식의 값이 된다.

```salus
module search;

fn main() {
    var readings = Vec::<i32>::new();
    readings.push(118);
    readings.push(95);
    readings.push(140);
    var i: i32 = 0;
    let first_odd = loop {
        if readings[i] % 2 == 1 {
            break readings[i];      // 이 값이 loop의 값이다
        }
        i += 1;
    };
    io::println(first_odd);
    io::println(i);
    io::println(-7 % 3);            // 부호는 왼쪽 피연산자를 따른다
}
```

```text
95
1
-1
```

- `break`와 `continue`는 가장 가까운 반복문에 적용된다. 값 있는 `break`는 그 반복문이 `loop`일 때만 쓸 수 있고, `while`·`for`에서는 `E_TYPE`이다.
- 한 `loop`의 `break`는 모두 값을 주거나 모두 주지 않는다. 값의 타입이 `loop` 식의 타입이고, 값 없는 `break`만 있으면 `void`다.
- `break`가 없는 `loop`는 끝나지 않는 식이라 `return`이나 패닉으로만 빠져나간다. 그래서 `i32`를 반환하는 함수의 본문 끝에 둘 수 있다. `break return 1;`처럼 모든 `break`의 값이 끝나지 않는 식인 `loop`도 같다.
- 값 있는 `loop`를 `loop { break 5; }`처럼 문장으로 쓰면 값은 오류 없이 버려진다. 소유 값이면 그 문장이 끝날 때 해제된다.
- 반복마다 같은 값을 옮기면 `while`과 같이 `loop may move … more than once`로 거부한다.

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

`var`로 선언한 배열은 `a[i] = x`나 `a[i] += 1`처럼 고칠 수 있다. Copy 배열을 미리 복사해 두면 사본의 값은 그대로다. 첨자나 오른쪽 식에서 배열을 읽거나 별개 필드를 변경할 수 있다. 대입 도중 배열을 담은 구조체를 통해 같은 배열을 다시 가변 대여하면 `E_BORROW`로 거부한다.

길이가 실행 중에 정해지는 컬렉션은 `Vec<T>`다. `Vec::<T>::new()`로 만들고 `push`로 추가하고 `len()`으로 길이를 읽는다. 원소는 공유 순회나 첨자 `values[i]`로 읽으며, `var` 또는 `&mut` `Vec<T>`에서는 `values[i] = x`로 덮어쓸 수 있다. `remove(index)`나 `pop()`으로 원소를 꺼내고 `clear()`로 비우며 `retain`, `map`, `filter`, `fold`, `any`, `all`로 변환·집계할 수 있다(`map`/`filter`/`fold`/`any`/`all`은 현재 Copy 원소 타입을 요구한다). 첨자는 배열처럼 원소를 빌려 읽는다. 복사되는 원소(`i32` 등)는 값으로 꺼내고, 구조체·`String` 같은 이동 전용 원소는 `values[i].field`, `values[i].read()`, `io::println(values[i])`처럼 그 자리에서만 쓴다. 꺼내려면 `remove(i)`를 쓴다. 범위 밖 첨자는 `E_RUNTIME`(`Vec index out of bounds`)이다. 예제는 [안전을 위한 타입](safety.ko.md#소유하는-컬렉션-vec)에 있다.

## 튜플

이름을 붙일 만큼은 아닌 값 몇 개를 묶을 때 튜플을 쓴다. 함수가 값 두 개를 돌려줄 때 흔히 쓴다.

```salus
module pairs;

fn split(total: i32, size: i32) -> (i32, i32) {
    (total / size, total % size)
}

fn main() {
    let (full, rest) = split(17, 5);
    io::println(f"{full} full, {rest} left");
    let reading = (36.5[Cel], true);
    io::println(reading.0);
    let nested = ((1, 2), "tag");
    io::println(nested.0.1);
    let ((x, _), label) = nested;
    io::println(f"{label} {x}");
}
```

```text
3 full, 2 left
36.5 Cel
2
tag 1
```

- 타입은 `(i32, bool)`처럼 원소 타입을 차례로 적는다. 원소의 순서와 개수, 각 타입이 모두 맞아야 같은 타입이다.
- 원소는 `pair.0`, `pair.1`로 고르고, 중첩 튜플은 `nested.0.1`처럼 이어 쓴다.
- `let (a, b) = pair;`로 분해한다. 자리에는 이름, `_`(버림), 중첩 튜플 패턴을 쓴다. `_issues`처럼 밑줄로 시작하는 이름은 읽을 수 있는 보통 이름이다.
- 분해는 튜플의 소유권을 옮긴다. 위 예제에서 `nested.0.1`을 분해 뒤에 읽으면 `E_MOVE`다.
- 원소가 하나인 튜플은 타입 `(T,)`, 값 `(value,)`로 적는다. `(value)`는 괄호식이고 `()`는 값 없는 `void`다.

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

- 필드는 `이름: 타입;`으로 선언하고 `타입 { 필드: 값 }`으로 만든다.
- 수신자가 없는 함수는 연관 함수이고 `Order::routine(…)`으로 부른다.
- 동기 메서드는 `&self`로 읽거나 `&mut self`로 필드를 바꾼다. `&mut self` 메서드는 `var`로 만든 이름이나 그 필드에서 부른다.
- `self`(값 수신자)는 수신자를 메서드로 옮긴다. 예제의 `second.finish()`가 끝난 뒤에는 `second`를 쓸 수 없다.
- 비동기 `&self` 메서드는 `first.label_after_wait().await`처럼 부른 자리에서 바로 기다린다. 기다리는 동안에도 `first`는 호출자가 소유하고, 끝난 뒤 다시 쓸 수 있다. 비동기 값 수신자 메서드도 `item.close().await`처럼 바로 기다린다. 수신자가 아닌 공유 매개변수를 받는 비동기 함수(`async fn f(o: &Order)`)도 `f(&first).await`처럼 부른 자리에서 기다린다.
- 소멸자 `~타입() { … }`는 [안전을 위한 타입](safety.ko.md#소유권과-이동)에서 다룬다.

### 갱신 리터럴과 타입 매개변수

```salus
module settings;

struct Alarm {
    low: i32;
    high: i32;
    muted: bool;
}

struct Tagged<T> {
    value: T;
    source: str;

    fn get(&self) -> T { self.value }
}

fn main() {
    let base = Alarm { low: 40, high: 120, muted: false };
    let night = Alarm { muted: true, ..base };
    io::println(f"{night.low}..{night.high} muted={night.muted}");

    let count = Tagged::<i32> { value: 7, source: "manual" };
    let flag = Tagged::<bool> { value: true, source: "sensor" };
    io::println(f"{count.get()} from {count.source}");
    io::println(f"{flag.get()} from {flag.source}");
}
```

```text
40..120 muted=true
7 from manual
true from sensor
```

**갱신 리터럴** `Alarm { muted: true, ..base }`는 적은 필드만 새 값으로 하고 나머지를 `base`에서 가져온다.

- 적은 필드를 소스 순서대로 먼저 평가하고, 그 뒤에 기반 식을 한 번 평가한다. 기반은 같은 타입이어야 한다.
- 가져오는 필드가 소유 값이면 기반에서 이동한다. 대여한 값이나 소멸자가 있는 구조체에서는 소유 필드를 가져올 수 없다.
- 다른 모듈의 구조체를 갱신하려면 기반에서 가져오는 필드까지 모두 공개여야 한다. [동작과 원문 대조](../prereg/p1a-doc-typecheck.ko.md#구조체-갱신-리터럴)

구조체·열거형·함수는 하나 이상의 **타입 매개변수**를 선언할 수 있다(`Quantity` 또는 `concept` 제약, 교차 모듈 `concept`와 연관 타입 포함).

- `Tagged::<i32> { … }`처럼 타입 인자를 적어 만든다. `Tagged<i32>`와 `Tagged<bool>`은 다른 타입이다. 필드가 없는 `struct State<T>;`도 인자가 다르면 다른 타입이어서, 값의 상태를 타입으로 구분하는 데 쓸 수 있다.
- 메서드 안의 `T`는 수신자의 타입 인자로 정해진다. 본문은 구체 타입마다 검사한다. 한 번도 쓰지 않은 메서드라도 `let x = undeclared_name;`처럼 `T`와 전혀 얽히지 않은 문장의 오류는 `check`가 그 행에서 알려 줄 수 있다. 다만 이 검사는 좁다. `T`, `T` 타입의 값, 그리고 그런 것을 적은 앞 문장과 같은 낱말(타입·변형·메서드 이름까지)을 적은 문장은 보지 않고, 메서드마다 오류 하나만 알려 준다. 나머지는 그 타입으로 부를 때 검사한다.
- 보통 구조체의 동기 메서드도 `fn echo<T>(&self, value: T) -> T`처럼 타입 매개변수 하나를 받을 수 있다. 부를 때 `order.echo::<i32>(7)`로 타입을 적는다. 본문의 검사 범위는 위의 구조체 메서드와 같다.
- `fn apply<F: Fn>(&self, callback: F, value: i32) -> i32 { callback(value) }`는 클로저를 인자로 받는 메서드다. `apply(|n: i32| n + 1, 7)`처럼 넘기고, 메서드는 호출 중에 콜백을 여러 번 부를 수 있다. 이런 메서드의 본문은 부를 때만 검사한다.

[타입 특수화](../prereg/p1a-doc-typecheck.ko.md#단일-타입-인자를-받는-명목-구조체) · [명시 타입 인자](../prereg/p1a-doc-typecheck.ko.md#명시적-타입-인자를-받는-동기-메서드) · [콜백 범위](../prereg/p1a-doc-typecheck.ko.md#동기-메서드의-fn-콜백)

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
- 공유 대여한 `Vec`의 원소(`for a in &alarms { match a { … } }`)를 맞추면 패턴이 묶은 `bool`·`i32`·`i64`·`f32`·`f64`(단위 수량 포함)는 공유 참조로 보고 `*measured`로 읽을 수 있다. 결과는 단위를 그대로 가진 사본이고, 가드와 본문 어디서나 같지만 클로저 안에서는 쓸 수 없다(`move || *n`은 `E_TYPE`, `|| *n`은 캡처 거부 `E_BORROW`). 이름만 써도 같은 값을 읽는다. 참조가 아닌 값의 `*`는 `E_TYPE`, 구조체·문자열·열거형처럼 복사할 수 없는 대여 값의 `*`는 `E_BORROW`, 대여한 바인딩이지만 아직 받지 않는 타입(`u8` 등 다른 정수, 범위 타입, `str`)의 `*`는 `E_TYPE`이며, `*r = v`는 아직 지원하지 않는다.
- 정수는 리터럴과 범위(`1..=3`), 문자열은 리터럴로 맞춘다.
- 변형은 `Job::Queued`처럼 열거형 이름을 붙여 쓴다. 이름 없이 `Idle =>`이라고 쓰면 변형이 아니라 남은 값 전체를 `Idle`이라는 이름에 바인딩하는 분기가 되어, 뒤 분기에 `unreachable match arm`이 난다.
- `Option`의 `None`·`Some(…)`와 `Result`의 `Ok(…)`·`Err(…)`만 한정자를 생략할 수 있다. [선택 값과 Result](safety.ko.md#값이-있을-수도-있을-때)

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
- 지역 함수와 `|x| …` 클로저는 바깥 지역 변수를 쓰지 않는다. 쓰면 `E_BORROW`(`a non-capturing closure cannot capture …`)다. 필요한 값은 매개변수로 넘기거나, 아래의 `move` 클로저로 소유권을 넘긴다.

### 값을 소유하는 클로저와 파이프

```salus
module tally;

struct Counter {
    total: i32;

    fn add(&mut self, amount: i32) { self.total += amount; }
    fn value(&self) -> i32 { self.total }
}

fn double(n: i32) -> i32 { n * 2 }
fn add(n: i32, amount: i32) -> i32 { n + amount }

fn main() {
    let counter = Counter { total: 0 };
    var bump = move |amount: i32| -> i32 {
        counter.add(amount);
        counter.value()
    };
    io::println(bump(3));
    io::println(bump(4));

    io::println(5 |> double() |> add(1));
}
```

```text
3
7
11
```

**`move` 클로저**는 본문이 쓰는 바깥 값을 자기 것으로 가져간다. 복사되는 값은 복사하고, 구조체나 `Vec` 같은 소유 값은 이동한다. 위 예제에서 `counter`는 `bump` 안으로 옮겨져 그 뒤로는 `bump`를 통해서만 쓸 수 있다.

| 클로저가 캡처한 값으로 하는 일 | 바인딩 | 호출 |
|---|---|---|
| 읽기만 한다 | `let` | 여러 번 |
| 필드를 바꾸거나 `&mut self` 메서드를 부른다 | `var` | 여러 번 |
| 소유 값을 소비한다(다른 곳으로 옮긴다) | `let` | 한 번 |

캡처한 바인딩 전체를 다시 대입하는 것은 아직 지원하지 않는다. [소유권 검증](../prereg/p1a-doc-typecheck.ko.md#동기-소유-클로저의-식-본문과-호출-모드)

**파이프 연산자** `x |> f(a)`는 `f(x, a)`와 같다. 왼쪽 값을 오른쪽 호출의 첫 인자로 넣으므로, 여러 단계를 읽는 순서대로 적을 수 있다.

- `x |> t.run(a)`는 `t.run(x, a)`다. 오른쪽은 반드시 호출로 끝나야 한다.
- 왼쪽부터 묶인다. `5 |> double() |> add(1)`은 `add(double(5), 1)`이다.
- 호출 결과에 `?`를 쓰려면 `(x |> f(a))?`처럼 괄호로 묶는다.
- `x |> opt?.run(a)`에서 `opt`가 `None`이면 `x`와 `a`를 평가하지 않는다.

[파이프 원문 대조](../prereg/p1a-doc-typecheck.ko.md#파이프-연산자와-직접-호출)

### 비동기 클로저

비동기 함수 안에서 `let next = async |n: i32| -> i32 { n + 1 };`를 정의하고 `next(2).await`로 바로 부를 수 있다. 이 클로저도 바깥 값을 빌려 쓸 수 없고(`E_BORROW`), 콜백으로 넘기거나 독립 태스크로 보낼 수 없다. 바깥 값을 가지고 나중에 실행할 일은 [`async move { … }` 소유 퓨처](concurrency.ko.md#소유-퓨처)로 만든다. `task::scope(async |scope| { … })`의 본문은 이와 별개인 구조적 태스크 본문이다.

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

더 큰 예제는 [`examples/modules/`](../../examples/modules/)에, 전체 규칙은 [사용법의 모듈 절](../usage.ko.md#여러-파일을-모듈로-나누어-호출하기)에 있다.

## 가변성(Variance) 및 서브타이핑 정책

Salus는 타입 시스템 전반에서 **엄격한 명목 불변성(strict nominal invariance)**을 채택한다.

- **암시적 서브타이핑 금지**: 서로 다른 명목 타입(구조체, 열거형, 범위 타입, 기호가 다른 단위 수량 포함) 간에는 암시적 변환이 일어나지 않는다. 모든 변환은 `.into()`, `as`, 또는 명시적 생성자를 통해 이루어진다.
- **불변 제네릭 타입 매개변수**: 모든 제네릭 컨테이너와 명목 타입(`struct S<A, B>`, `enum E<L, R>`, `Vec<T>`, `Option<T>`, `Result<T, E>`, `Arc<T>`, `Phi<T>`)은 모든 타입 매개변수에 대해 **불변(invariant)**이다.
- **불변성(invariance)을 따르는 가변 참조(`&mut T`)와 안전한 공유 대여(`&T`)**: 가변 참조(`&mut T`)는 `T`에 대해 엄격히 불변이며, 호출 지점 및 스코프 단위 비어휘적 수명(NLL) 배타성 검사를 통해 별칭으로 인한 안전성(soundness) 결함을 방지한다. 공유 참조(`&T`)는 독립 함수와 대여 수신자 메서드 모두에서 반환 참조의 대여 기원 수명을 추적하여 지역 변수나 소유 매개변수 참조의 탈출을 컴파일 타임에 차단한다.
- **정규 평가 순서와 UTF-8 슬라이싱 의미론**: `Vec` 첨자 대입 `v[i] = rhs`에서는 세 실행기(AST, MIR, 네이티브) 모두 경계 검사 전에 `i`와 `rhs`를 평가하며, 복합 대입 `v[i] += rhs`는 `i`를 정확히 한 번 평가하고 원소 읽기 전에 경계를 검사한다. `text::slice(s, start, end)`는 바이트 오프셋을 범위 내로 고정한 뒤 양 끝을 유효한 UTF-8 코드포인트 경계로 하향 정렬(floor-align)하여 멀티바이트 문자를 절단하지 않는다.

### 구조체 참조 반환값 사용하기

반환된 `&T`는 함수 안에서 `let item = view(&record);`처럼 일반 `let`에 묶는다. 분기에서 참조를 고르거나 메서드가 반환해도 같은 규칙이 적용된다. `item.id`를 읽거나, 스칼라 값을 `var`에 복사하거나, 공유 메서드를 호출할 수 있다. 참조를 마지막으로 쓴 뒤에는 가변 소유자를 다시 바꿀 수 있다.

시제품에서는 반환된 참조를 `var`, 소유권을 받는 패턴, 배열, REPL에 남는 바인딩에 저장할 수 없다. 반환 참조에서 소유 필드를 꺼내 이동할 수도 없다. 호출의 뒤 인자를 계산하는 동안에도 수신자의 대여는 유지된다. 공유 메서드가 한 필드만 골라 반환해도 수신자 전체가 대여될 수 있다. 다른 필드를 독립적으로 바꾸려면 `view(&pair.left)`처럼 필요한 필드만 함수에 전달한다.

## 아직 쓸 수 없는 문법

설계 문서에는 있지만 시제품이 아직 받지 못하는 것들이다. 쓰면 대개 `E_SYNTAX`나 `E_NAME`, `E_TYPE`이 난다.

- 제네릭 비동기 메서드, 배열의 컴파일 시 계산
- 비동기 `&mut self`, 부른 자리에서 바로 기다리지 않는 비동기 구조체 대여(퓨처의 보관·반환·태스크 전달), 참조를 구조체에 보관하기
- 실수와 단위 수량의 나머지, 스트림 처리 API
- 독립 함수의 클로저 매개변수, 제네릭 `FnMut`·`FnOnce` 제약, 비동기 `async move |…|` 클로저
- `f64` 기반 범위 타입, LOINC·SNOMED CT·KCD 밖의 코드 체계, 일반 매크로
- 시제품 런타임 심과 `kcenon` 어댑터를 넘어서는 제품 인증 의료 라이브러리(`med.hl7`, `med.fhir`, `med.pacs`)

무엇이 어느 단계에 계획되어 있는지는 [현재 상태](status.ko.md)에서 볼 수 있다.
