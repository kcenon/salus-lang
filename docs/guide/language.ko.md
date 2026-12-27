# 언어 둘러보기

> **언어**: [English](language.md) | **한국어**

현재 프로토타입에서 실행되는 문법을 차례로 소개합니다. 이 문서의 예제는 모두 3개 실행 엔진(AST·MIR·네이티브)에서 실행해 동일한 출력을 확인했습니다. 설계 문서 [02-syntax](../02-syntax.ko.md)에는 아직 구현되지 않은 문법도 포함되어 있으므로, 현재 사용할 수 있는 기능 범위는 이 문서와 [현재 상태](status.ko.md)를 기준으로 삼아야 합니다.

단위·소유권·PHI 보호 값(`Phi<T>`)·`Result`는 [안전을 위한 타입](safety.ko.md)에서 다룹니다. [동시성](concurrency.ko.md)은 태스크와 채널, [`async move { … }` owned Future](concurrency.ko.md#owned-future)를 소개합니다.

## 프로그램 구조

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

- 첫 번째 선언은 `module 이름;`입니다. 모듈 이름은 점(`.`)으로 구분할 수 있습니다.
- 함수는 `fn 이름(매개변수: 타입) -> 반환타입 { 본문 }` 형식으로 작성합니다. 반환 타입을 생략하면 값을 반환하지 않습니다.
- 블록의 마지막 식에 세미콜론이 없으면 그 값이 블록의 평가 결과가 됩니다. 함수 본문도 하나의 블록이므로 `return` 없이 마지막 식의 값을 반환하며, 중간에 빠져나갈 때는 `return 값;`을 사용합니다.
- 주석은 `//`로 시작합니다.
- `io::println`, `text::field` 같은 내장 이름은 별도의 `import` 없이 사용할 수 있습니다.

프로그램의 진입 함수 `main()`은 매개변수 없이 선언합니다. 동기·비동기 `main` 함수는 `void`, `i32`, 또는 내장 `Error`를 사용하는 `Result<void>`를 반환할 수 있습니다. `Result<void>`를 반환하는 진입점은 끝까지 정상 실행되면 암묵적으로 `Ok()`를 반환합니다. `Err`를 반환하거나 `?`로 오류를 전파하면 정리 작업을 거친 뒤 고정 진단 메시지와 함께 종료 코드 1로 종료됩니다. [실행과 기록의 결과](../usage.ko.md#진입점의-결과)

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

- `let`은 불변 바인딩, `var`는 가변 바인딩입니다. `let`으로 선언한 변수에 값을 다시 대입하면 `E_TYPE`(`declare it with var`) 오류가 발생합니다.
- 타입은 `이름: 타입` 형식으로 표기하며, 지역 변수의 경우 대부분 생략해도 자동으로 추론됩니다. 제약이 없는 맨 정수 리터럴은 기본적으로 `i32`로, 소수점이나 지수가 있는 리터럴은 `f64`로 추론됩니다(아래 [정수와 실수](#정수와-실수) 참고).
- `if`는 값을 산출하는 식(expression)입니다. 두 분기의 결과 타입은 서로 같아야 합니다.

### 상수와 컴파일 시 계산

모듈 수준 `const`는 타입을 명시해야 하며, 값은 컴파일 타임에 계산됩니다. `constexpr fn`으로 선언한 함수는 상수 초기자(initializer)에서 호출할 수 있습니다.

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

- 상수에는 정수·실수와 그 단위 수량, `bool`, `char`, `str`, [코드 값](safety.ko.md#코드-체계), [범위 타입](safety.ko.md#범위를-가진-타입)의 값을 저장할 수 있습니다. 초기자에는 리터럴, 다른 상수, 사칙·논리 연산, 정수 수량의 단위 환산, `constexpr fn` 호출을 사용할 수 있습니다.
- 같은 모듈 뒤쪽에 선언된 상수도 참조할 수 있습니다. 단, 상호 참조 순환이 발생하면 진단 오류를 보고합니다.
- `constexpr fn`에서는 스칼라 인자 및 반환값, 불변 지역 바인딩, 조건 분기, 조기 반환, 다른 `constexpr fn` 호출을 사용할 수 있습니다. 또한 런타임에도 일반 함수처럼 호출할 수 있습니다.
- `export const MAX_RATE: …`로 공개하면 다른 모듈에서 `limits::MAX_RATE`처럼 참조하거나 특정 이름만 선택적으로 `import`할 수 있습니다. 지역 바인딩은 같은 이름의 모듈 상수를 가립니다(shadowing).
- 함수 내부의 지역 `const`는 `i8`·`i16`·`u8`·`u16`·`u32`·`u64`·`usize`·`char`·`i32[단위]`·범위 타입의 상수식을 허용합니다.

[상수 함수의 실행과 제약](../prereg/p1a-doc-typecheck.ko.md#상수-함수)

### 기본 타입

| 타입 | 값 | 비고 |
|---|---|---|
| `i32` | 부호 있는 32비트 정수 | 정수 연산의 기본 타입입니다. 오버플로와 0 나눗셈은 런타임에 `E_RUNTIME`으로 중단됩니다 |
| `i8`, `i16`, `i64`, `u8`, `u16`, `u32`, `u64`, `usize` | 기타 폭의 정수 | 리터럴 범위를 정적으로 검사하며 `i8`·`i16`·`i32`는 범위 타입의 기반 타입으로 쓸 수 있습니다. `usize`는 지원하는 POSIX 대상에서 64비트 부호 없는 정수(`size_t`)로 고정되며 범위 타입 기반이나 암묵적 배열 인덱스로 쓸 수 없습니다. 손실 없는 변환은 `as`를 사용합니다(`i8 as i16`/`i32`/`i64`, `count as i64`, `count as f64`, `small as f32`). 원본 타입의 모든 값이 대상 타입에 정확히 표현될 때만 허용되므로 `f32`로는 `u16`·`i16`까지, `f64`로는 `i32`·`u32`까지만 가능합니다. 손실이 발생할 수 있는 변환에는 `u8::try_from(값)`을 사용합니다 |
| `f32`, `f64` | 단정밀도·배정밀도 실수 | 제약 없는 소수점·지수 리터럴과 정수 단위 리터럴(예: `5[mg]`)의 기본 타입은 `f64`입니다. `let p: f32[%] = 98.0[%];`는 소스 텍스트에서 binary32로 직접 반올림합니다. 두 정밀도의 동적 값은 암묵적으로 섞어 쓸 수 없습니다 |
| `bool` | `true`, `false` | `&&`, `\|\|`는 단락 평가(short-circuit)를 수행합니다 |
| `char` | 유니코드 스칼라 값 (`U+0000..=U+D7FF`, `U+E000..=U+10FFFF`) | 리터럴은 `'a'`와 이스케이프(`\0`, `\n`, `\r`, `\t`, `\'`, `\\`, `\u{...}`)를 쓰며 대리 코드(surrogate)는 거부합니다. `u8 as char`와 `char as u32`/`u64`/`usize`는 손실 없이 확장됩니다. `extern "C"` 시그니처와 `#[repr(C)]` 포인터에서는 제외됩니다 |
| `str` | 문자열 값 | 리터럴은 `"..."`, 문자열 보간은 `f"..."` 형식을 사용합니다 |
| `String` | 소유하는 문자열 | `String::from("...")`이나 기대 타입이 `String`인 자리에서 `"...".into()`로 생성합니다. `.clone()`으로 별도의 소유 복제본을 만들고 `&이름`으로 borrow할 수 있습니다 |

### 정수와 실수

제약이 없는 맨 정수 리터럴의 기본 타입은 `i32`이며, 함수 본문 안에서 문맥이 요구하는 정수나 실수 타입으로 수렴합니다. 소수점이나 지수가 있는 리터럴은 `f64`로 평가됩니다.

```salus
module numbers;

fn half(n: i32) -> i32 { n / 2 }

fn main() {
    io::println(half(-7));      // i32 나눗셈은 0을 향해 버린다
    io::println(-7.0 / 2.0);    // 소수점 리터럴은 f64가 기본이다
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

정수 리터럴 표기법은 10진수, `0x` 16진수, `0b` 2진수를 지원하며, 첫 자릿수 뒤부터 `_`로 자릿수를 구분할 수 있습니다(`1_000_000`, `0xFF_FF`). 실수 리터럴의 가수부에도 `_` 구분자를 사용할 수 있습니다.

- `let n: i32 = 2147483648;`처럼 범위를 벗어난 리터럴은 `check` 단계에서 `E_TYPE`으로 거부됩니다.
- 런타임에 범위를 넘는 연산(`2147483647 + 1`)이 발생하면 해당 연산자 위치에서 `E_RUNTIME`으로 즉시 중단됩니다. 조용히 래핑(wrapping)되어 넘어가는 일은 없습니다.
- 나머지 연산자 `%`는 단위가 없는 같은 정수 타입(`i8`, `i16`, `i32`, `i64`, `u32`, `u64`, `usize`) 두 피연산자에 사용하며, `*`·`/`와 우선순위가 같습니다. 몫을 0 쪽으로 버리는 `/`의 나머지이므로 부호는 왼쪽 피연산자를 따릅니다(`-7 % 3`은 `-1`, `7 % -3`은 `1`). 0으로 나누거나 부호 있는 정수에서 `MIN % -1`을 계산하면 `/`와 마찬가지로 해당 연산자 위치에서 `E_RUNTIME`으로 중단됩니다. `%=`도 지원합니다. `f64`·`f32`의 `%`는 `E_TYPE`, 정수 단위 수량의 `%`는 `E_UNIT` 오류를 발생시킵니다.

`f64`의 특수값은 이름으로만 표기합니다. 단위 없는 `f64`에는 `f64::NAN`과 `f64::INFINITY`가 있으며, 단위를 붙이려면 `f64::NAN as f64[mg]`처럼 명시적으로 캐스팅해야 합니다.

| 메서드 | 결과 |
|---|---|
| `a.is_nan()` | NaN이면 `true`를 반환합니다 |
| `a.is_finite()` | 유한값과 양쪽 부호의 0(`+0.0`, `-0.0`)이면 `true`, NaN과 무한대이면 `false`를 반환합니다. 단위 수량에도 사용할 수 있습니다 |
| `a.min(b)`, `a.max(b)` | 어느 한쪽이라도 NaN이면 NaN을 반환합니다. NaN이 조용히 무시되지 않습니다 |

산술 연산과 단위 환산에는 별도의 유한성(finiteness) 검사가 적용됩니다. 실수를 `0.0`이나 `-0.0`으로 나누면(`0.0 / 0.0` 포함) 무한대나 NaN을 반환하지 않고 해당 연산자 위치에서 `E_RUNTIME`(`division by zero`)으로 중단됩니다. 결과가 무한대나 NaN이 되는 `f64`·`f32`의 `+`·`-`·`*`·`/` 역시 해당 연산자에서 중단됩니다. 모듈 상수 초기식에 적은 `1.0 / 0.0`은 실행 전에 `check`가 `E_TYPE`으로 거부합니다. 반면 유한한 수를 `f64::INFINITY`로 나누어 0이 되는 경우처럼 결과가 유한하면 중단되지 않습니다. [03 §3.3](../03-safety.ko.md#33-c의-ub를-하나씩-없애기) · [NaN 검수](../../spec/p0-hazards.ko.md#검증-id-읽기)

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

`for` 문은 고정 길이 배열, 정수 범위(`a..b`, `a..=b`), 공유 borrow된 `Vec`(`for value in &values`)을 순회합니다. 비동기 스트림 생산자를 순회하는 `for await`는 [동시성](concurrency.ko.md#비동기-순회)에서 다룹니다.

조건 없이 반복하는 `loop`는 `break`로만 종료할 수 있습니다. `break 값` 형태로 쓰면 그 값이 `loop` 식의 평가 결과가 됩니다.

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

- `break`와 `continue`는 가장 안쪽의 반복문에 적용됩니다. 값을 동반하는 `break`는 `loop`에서만 사용할 수 있으며, `while`이나 `for`에서 사용하면 `E_TYPE` 오류가 발생합니다.
- 하나의 `loop` 안에 있는 모든 `break`는 일관되게 값을 반환하거나 모두 값을 생략해야 합니다. `break`가 전달하는 값의 타입이 `loop` 식의 타입이 되며, 값 없는 `break`만 있는 경우 타입은 `void`입니다.
- `break`가 없는 `loop`는 끝나지 않는 식(diverging expression)이므로 `return`이나 패닉으로만 빠져나갈 수 있습니다. 따라서 `i32`를 반환하는 함수의 본문 끝에도 그대로 둘 수 있습니다. `break return 1;`처럼 모든 `break`의 값이 끝나지 않는 식인 `loop`도 마찬가지입니다.
- 값을 반환하는 `loop`를 `loop { break 5; }`처럼 단독 문장으로 사용하면 그 값은 오류 없이 버려집니다. 소유 값인 경우 해당 문장이 끝날 때 해제됩니다.
- 루프 반복마다 같은 값을 이동시키면 `while`과 동일하게 `loop may move … more than once` 오류로 거부됩니다.

## 배열

고정 길이 배열의 타입은 `[원소타입; 길이]`로 표기합니다. 인덱스(index) 타입은 `i32`이며, 범위를 벗어난 인덱스에 접근하면 런타임에 `E_RUNTIME`으로 중단됩니다.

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

`var`로 선언한 배열은 `a[i] = x`나 `a[i] += 1`처럼 원소를 수정할 수 있습니다. Copy 배열을 미리 복사해 둔 경우 사본의 값은 그대로 유지됩니다. 인덱스 식이나 우변(RHS)에서는 배열을 읽거나 서로 다른 필드(disjoint field)를 변경할 수 있습니다. 대입 도중에 배열을 감싼 구조체를 통해 같은 배열을 다시 가변 borrow(`&mut T`)하면 `E_BORROW` 오류로 거부됩니다.

길이가 런타임에 결정되는 동적 컬렉션은 `Vec<T>`입니다. `Vec::<T>::new()`로 생성하고 `push`로 원소를 추가하며 `len()`으로 길이를 확인합니다. 원소는 공유 순회나 인덱스 `values[i]`로 읽고, `var` 또는 `&mut` `Vec<T>`에서는 `values[i] = x`로 덮어쓸 수 있습니다. 또한 `remove(index)`나 `pop()`으로 원소를 꺼내고 `clear()`로 비우며, `retain`, `map`, `filter`, `fold`, `any`, `all` 메서드로 변환 및 집계를 수행할 수 있습니다(`map`/`filter`/`fold`/`any`/`all`은 현재 Copy 원소 타입을 요구합니다). 인덱스 접근은 배열과 마찬가지로 원소를 borrow하여 읽습니다. 복사되는 원소(`i32` 등)는 값으로 읽어 오고, 구조체·`String` 같은 이동 전용 원소는 `values[i].field`, `values[i].read()`, `io::println(values[i])`처럼 제자리에서만 사용할 수 있습니다(원소를 꺼내려면 `remove(i)`를 사용합니다). 범위를 벗어난 인덱스는 `E_RUNTIME`(`Vec index out of bounds`)으로 중단됩니다. 자세한 예제는 [안전을 위한 타입](safety.ko.md#소유하는-컬렉션-vec)에 있습니다.

## 슬라이스 (`&[T]`, `&mut [T]`)

슬라이스(slice)는 새 컨테이너를 할당하지 않고 `[T; N]` 배열, `Vec<T>`, 또는 기존 슬라이스의 일부를 빌려 보는 무복사 뷰(공유 `&[T]`, 가변 `&mut [T]`)입니다.

```salus
module slices;

fn sum(items: &[i32]) -> i32 {
    var acc: i32 = 0;
    for x in items {
        acc += x;
    }
    acc
}

fn zero_first(items: &mut [i32]) {
    if !items.is_empty() {
        items[0] = 0;
    }
}

fn main() {
    var a: [i32; 4] = [10, 20, 30, 40];
    let head = &a[..2];
    let mid = &a[1..=2];
    io::println(sum(head));
    io::println(mid.len());
    io::println(mid.first() ?? -1);
    zero_first(&mut a[2..]);
    io::println(f"{a[2]} {a[3]}");
}
```

```text
30
2
20
0 40
```

- 배열이나 `Vec` 전체를 `&a`·`&mut a`·`&v`·`&mut v`(구조체 배열 필드 `&w.arr` 포함)로 borrow하거나 `&a[lo..hi]`, `&a[lo..=hi]`, `&a[lo..]`, `&a[..hi]`, `&a[..=hi]`, `&a[..]`로 부분 구간을 잘라 봅니다.
- `.len()`, `.is_empty()`, Copy 원소 대상 `.get(i)`·`.first()`·`.last()`(`Option<T>`), `for x in s` 순회, `s[i]` 인덱스 읽기, `&mut [T]`의 제자리 쓰기(`m[i] = x`, `m[i].field = x`)를 지원합니다. 범위를 벗어난 슬라이스 인덱스나 구간은 런타임에 `E_RUNTIME`으로 중단되며, 슬라이스 자체를 직접 출력하거나 포맷할 수 없습니다(`E_TYPE`).
- 반환 슬라이스는 매개변수 borrow 기원을 검사하고(`E_BORROW`), 원소 타입은 불변(invariant)이며, 클로저는 슬라이스를 반환할 수 없고(`E_BORROW`), 구조체·열거형·튜플·배열·`Vec<T>`·`Result<T, E>`·`Phi<T>` 및 `extern "C"` 시그니처에는 저장할 수 없습니다(`E_TYPE`). `Phi<T>`를 슬라이스하면 `E_PHI`가 발생합니다.

## 튜플

별도의 구조체 이름을 붙이기보다 몇 개의 값을 간단히 묶을 때 튜플을 사용합니다. 함수에서 두 개 이상의 값을 반환할 때 자주 쓰입니다.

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

- 튜플 타입은 `(i32, bool)`처럼 원소 타입을 순서대로 나열합니다. 원소의 개수, 순서, 각 타입이 모두 일치해야 같은 타입으로 취급됩니다.
- 원소는 `pair.0`, `pair.1` 형식으로 접근하며, 중첩 튜플은 `nested.0.1`처럼 이어서 접근합니다.
- `let (a, b) = pair;` 형태로 분해(destructuring)할 수 있습니다. 패턴 자리에는 변수 이름, `_`(무시), 중첩 튜플 패턴을 쓸 수 있습니다. `_issues`처럼 밑줄로 시작하는 이름도 읽을 수 있는 일반 바인딩입니다.
- 분해는 튜플의 소유권을 이동시킵니다. 위 예제에서 분해한 뒤에 `nested.0.1`을 읽으면 `E_MOVE` 오류가 발생합니다.
- 원소가 하나인 튜플은 타입을 `(T,)`, 값을 `(value,)`로 표기합니다. `(value)`는 괄호식이고 `()`는 값이 없는 `void`입니다.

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

- 필드는 `이름: 타입;`으로 선언하고, 인스턴스는 `타입 { 필드: 값 }` 형식으로 생성합니다.
- 리시버(`self`)가 없는 함수는 연관 함수이며 `Order::routine(…)`처럼 호출합니다.
- 동기 메서드는 읽기를 위해 `&self`를, 필드 수정을 위해 `&mut self`를 받습니다. `&mut self` 메서드는 `var`로 선언한 바인딩이나 그 필드에서 호출할 수 있습니다.
- 값 리시버(`self`)는 리시버 자체를 메서드 내부로 이동시킵니다. 위 예제에서 `second.finish()`가 끝난 뒤에는 `second`를 다시 사용할 수 없습니다.
- 비동기 `&self` 메서드는 `first.label_after_wait().await`처럼 호출 지점에서 곧바로 `await`합니다. 대기하는 동안에도 `first`의 소유권은 호출자에게 유지되므로 호출이 끝난 뒤 다시 사용할 수 있습니다. 비동기 값 리시버(`self`) 메서드 역시 `item.close().await`처럼 바로 `await`하며, 리시버가 아닌 공유 참조 매개변수를 받는 비동기 함수(`async fn f(o: &Order)`)도 `f(&first).await`처럼 호출 지점에서 `await`합니다.
- 소멸자 `~타입() { … }`에 대한 내용은 [안전을 위한 타입](safety.ko.md#소유권과-이동)에서 다룹니다.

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

**갱신 리터럴** `Alarm { muted: true, ..base }`은 명시한 필드만 새 값으로 지정하고 나머지 필드는 `base`에서 가져옵니다.

- 명시된 필드를 소스 코드 순서대로 먼저 평가한 뒤, 기반 식(base)을 한 번 평가합니다. 기반 식은 같은 구조체 타입이어야 합니다.
- 가져오는 필드가 소유 값이면 기반 식에서 소유권이 이동합니다. borrow된 값이나 소멸자가 있는 구조체에서는 소유 필드를 가져올 수 없습니다.
- 다른 모듈의 구조체를 갱신하려면 기반 식에서 가져오는 필드까지 포함해 모든 필드가 공개(public)여야 합니다. [동작과 원문 대조](../prereg/p1a-doc-typecheck.ko.md#구조체-갱신-리터럴)

구조체·열거형·함수는 하나 이상의 **타입 매개변수**를 선언할 수 있습니다(`Quantity` 또는 `concept` 제약, 모듈 간 `concept`와 연관 타입 포함).

- `Tagged::<i32> { … }`처럼 타입 인자를 명시해 인스턴스를 생성합니다. `Tagged<i32>`와 `Tagged<bool>`은 서로 다른 타입입니다. 필드가 없는 `struct State<T>;` 역시 타입 인자가 다르면 다른 타입이 되므로, 값의 상태를 타입 시스템으로 구분하는 데 활용할 수 있습니다.
- 메서드 내부의 `T`는 리시버의 타입 인자로 결정되며, 본문은 구체 타입마다 검사합니다. 한 번도 호출되지 않은 메서드라도 `let x = undeclared_name;`처럼 `T`와 무관한 문장의 오류는 `check`가 해당 줄에서 바로 보고할 수 있습니다. 다만 이 정의 지점 검사는 범위가 제한적입니다. `T`, `T` 타입의 값, 그리고 이를 언급한 앞선 문장과 동일한 토큰(타입·variant·메서드 이름 포함)을 포함한 문장은 건너뛰며, 메서드당 최대 하나의 오류만 보고합니다. 나머지는 구체 타입으로 호출할 때 검사합니다.
- 일반 구조체의 동기 메서드도 `fn echo<T>(&self, value: T) -> T`처럼 단일 타입 매개변수를 받을 수 있습니다. 호출할 때는 `order.echo::<i32>(7)`처럼 타입 인자를 명시하며, 본문 검사 범위는 위 구조체 메서드와 같습니다.
- `fn apply<F: Fn>(&self, callback: F, value: i32) -> i32 { callback(value) }`는 클로저를 인자로 받는 메서드입니다. `apply(|n: i32| n + 1, 7)`처럼 전달하며, 메서드는 호출 중에 콜백을 여러 번 호출할 수 있습니다. 이러한 메서드의 본문은 실제로 호출될 때만 검사합니다.

[타입 특수화](../prereg/p1a-doc-typecheck.ko.md#단일-타입-인자를-받는-명목-구조체) · [명시 타입 인자](../prereg/p1a-doc-typecheck.ko.md#명시적-타입-인자를-받는-동기-메서드) · [콜백 범위](../prereg/p1a-doc-typecheck.ko.md#동기-메서드의-fn-콜백)

## 열거형과 match

열거형(enum)의 variant는 페이로드가 없는 형태, 위치 기반 필드 형태, 이름 있는 필드 형태로 정의할 수 있습니다. `match`는 모든 분기를 검사하는 exhaustive match여야 하며, 누락된 경우가 있으면 `E_MATCH` 오류가 빠진 값을 알려 줍니다.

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

- 분기(arm)는 위에서 아래로 검사하며 처음 일치하는 항목이 선택됩니다. `if 조건`(가드)이 거짓이면 다음 분기로 넘어갑니다.
- `other => return value`는 해당 분기가 선택되면 바깥 함수에서 즉시 반환합니다. 반환값에는 함수의 반환 타입이 적용되며, 이 분기 자체는 `match` 결과 타입에 값을 기여하지 않습니다. `void` 함수에서는 `other => return`처럼 값을 생략할 수 있습니다.
- `_`는 나머지 값을 무시하고, `other => …`는 남은 값 전체를 `other`에 바인딩합니다. 이 바인딩은 해당 분기의 가드와 본문에서만 유효합니다. 소유 값은 가드에서 읽을 수 있으며, 분기가 선택된 뒤 본문에서 이동시킬 수 있습니다.
- `|`로 연결한 대안 패턴들은 같은 이름들을 같은 타입으로 바인딩해야 합니다. `..`을 사용하면 나머지 필드를 무시할 수 있습니다.
- 공유 borrow된 `Vec`의 원소(`for a in &alarms { match a { … } }`)를 매칭할 때 패턴이 바인딩한 `bool`, `i32`, `i64`, `f32`, `f64`(단위 수량 포함)는 공유 참조로 취급되어 `*measured` 형태로 역참조해 읽을 수 있습니다. 결과는 단위를 그대로 유지한 사본이며 가드와 본문에서 동일하게 동작하지만, 클로저 안에서는 사용할 수 없습니다(`move || *n`은 `E_TYPE`, `|| *n`은 캡처 거부 `E_BORROW`). 별표 없이 변수 이름만 써도 같은 값을 읽습니다. 참조가 아닌 값에 `*`를 적용하면 `E_TYPE`, 구조체·문자열·열거형처럼 Copy가 아닌 borrow 값에 `*`를 적용하면 `E_BORROW`, borrow된 바인딩이지만 아직 지원하지 않는 타입(`u8` 등 기타 정수, 범위 타입, `str`)에 `*`를 적용하면 `E_TYPE` 오류가 발생하며, `*r = v` 형태의 역참조 대입은 아직 지원하지 않습니다.
- 부호 있는 정수(`i8`·`i16`·`i32`)와 `char`는 리터럴과 범위(`1..=3`, `'a'..='z'`)로, 문자열은 리터럴로 매칭할 수 있습니다. `char`의 소진성 검사는 대리 코드 영역(`U+D800..=U+DFFF`)을 제외한 유효 스칼라 범위를 기준으로 합니다.
- 열거형 variant는 `Job::Queued`처럼 열거형 이름을 한정자로 붙여 써야 합니다. 한정자 없이 `Idle =>`라고 쓰면 variant가 아니라 남은 값 전체를 `Idle`이라는 새 변수에 바인딩하는 분기가 되어, 뒤따르는 분기에서 `unreachable match arm` 오류가 발생합니다.
- `Option`의 `None`·`Some(…)`와 `Result`의 `Ok(…)`·`Err(…)`만 타입 한정자를 생략할 수 있습니다. [옵셔널(`T?`)과 Result](safety.ko.md#값이-있을-수도-있을-때)

### 패턴으로 값 꺼내기

`if let`, `while let`, `let … else`는 패턴이 일치할 때만 값을 추출합니다. `let … else`의 `else` 블록은 반드시 `return`, `break`, `continue`를 통해 흐름을 빠져나가야 합니다.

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

- 위치 인자(positional argument)를 먼저 나열하고, 나머지는 `이름: 값` 형태의 이름 지정 인자로 전달할 수 있습니다. 인자 식은 작성된 순서대로 한 번씩 평가됩니다.
- 매개변수에는 `= 식` 형태로 기본값을 지정할 수 있습니다.
- 지역 함수와 일반 클로저(`|x| …`)는 바깥 지역 변수를 캡처할 수 없습니다. 접근하려고 하면 `E_BORROW`(`a non-capturing closure cannot capture …`) 오류가 발생합니다. 필요한 값은 매개변수로 전달하거나, 아래 설명하는 `move` 클로저로 소유권을 넘겨야 합니다.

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

**`move` 클로저**는 본문에서 사용하는 외부 값의 소유권을 직접 가져옵니다. 복사 가능한 값은 복사되고, 구조체나 `Vec` 같은 소유 값은 이동합니다. 위 예제에서 `counter`는 `bump` 안으로 이동했으므로 이후부터는 `bump`를 통해서만 접근할 수 있습니다.

| 클로저가 캡처한 값으로 수행하는 작업 | 바인딩 | 호출 횟수 |
|---|---|---|
| 읽기만 수행합니다 | `let` | 여러 번 |
| 필드를 변경하거나 `&mut self` 메서드를 호출합니다 | `var` | 여러 번 |
| 소유 값을 소비합니다(다른 곳으로 이동) | `let` | 한 번 |

캡처한 바인딩 전체에 새 값을 다시 대입하는 기능은 아직 지원하지 않습니다. [소유권 검증](../prereg/p1a-doc-typecheck.ko.md#동기-소유-클로저의-식-본문과-호출-모드)

**파이프 연산자** `x |> f(a)`는 `f(x, a)`와 같습니다. 왼쪽 식의 값을 오른쪽 호출의 첫 번째 인자로 넘기므로, 여러 단계의 연산을 데이터가 흐르는 순서대로 읽고 쓸 수 있습니다.

- `x |> t.run(a)`는 `t.run(x, a)`와 같습니다. 오른쪽 피연산자는 반드시 함수 또는 메서드 호출로 끝나야 합니다.
- 왼쪽부터 결합합니다(left-associative). 따라서 `5 |> double() |> add(1)`은 `add(double(5), 1)`로 해석됩니다.
- 파이프 호출 결과에 `?`를 적용하려면 `(x |> f(a))?`처럼 괄호로 감싸야 합니다.
- `x |> opt?.run(a)`에서 `opt`가 `None`이면 `x`와 `a`는 평가되지 않습니다.

[파이프 원문 대조](../prereg/p1a-doc-typecheck.ko.md#파이프-연산자와-직접-호출)

### 비동기 클로저

비동기 함수 안에서 `let next = async |n: i32| -> i32 { n + 1 };`를 정의하고 `next(2).await`로 즉시 호출할 수 있습니다. 이 클로저 역시 외부 값을 borrow할 수 없으며(`E_BORROW`), 콜백으로 전달하거나 독립 태스크로 보낼 수 없습니다. 외부 값을 소유한 채 나중에 실행할 작업은 [`async move { … }` owned Future](concurrency.ko.md#owned-future)로 작성합니다. `task::scope(async |scope| { … })`의 본문은 이와 별개인 구조적 태스크 본문입니다.

### 계약

함수의 사전 조건과 사후 조건은 `pre`와 `post`로 명시합니다. 런타임에 검사하며, 조건을 위반하면 해당 계약이 적힌 위치에서 `E_RUNTIME`으로 중단됩니다.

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

`difference(3, 7)`을 호출하면 `pre` 줄에서 `precondition failed in difference` 메시지와 함께 중단됩니다. 계약 조건식은 `bool` 타입이어야 하며, 조건식 내부에서 출력하거나 입력을 읽을 수 없습니다(`E_TYPE`).

## 문자열과 입출력

| 함수 | 동작 |
|---|---|
| `io::println(값)` | 값을 한 줄로 출력합니다. 단위가 있으면 함께 출력합니다 |
| `io::read_line()` | 표준 입력에서 줄 끝 문자를 포함해 한 줄을 읽습니다. EOF에서는 빈 문자열을 반환합니다 |
| `text::field(문자열, 구분자, 번호)` | 구분자로 나눈 필드 하나를 반환합니다. 번호는 0부터 시작하며, 없는 필드는 빈 문자열을 반환합니다 |
| `text::field_count(문자열, 구분자)` | 필드 개수를 반환합니다 |
| `text::byte_len(문자열)` | UTF-8 바이트 길이를 반환합니다 |
| `log::info(문자열)` | 일반 로그를 한 줄 기록합니다. PHI 보호 값(`Phi<T>`)은 전달할 수 없습니다 |
| `trace::audit(문자열)` | 감사 스트림(표준 오류)에 `audit:` 접두사와 함께 기록합니다 |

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

위 출력은 `printf 'ACK\n\nBUSY\nSTOP\nOK\n' | salus run echo.sal`을 실행한 결과입니다. 입력 파일은 `salus run --input 파일 echo.sal` 옵션으로도 전달할 수 있습니다.

## 여러 파일로 나누기

`import a.b;`는 진입 소스가 있는 디렉터리(모듈 루트)에서 `a/b.sal` 파일을 읽어 들입니다. 해당 파일은 `module a.b;`를 선언해야 합니다. 다른 모듈에서는 `export`가 붙은 함수·구조체·열거형만 사용할 수 있으며, 경로의 마지막 성분으로 한정해 호출합니다.

```text
bag_timer/
├── main.sal            module bag_timer;     import pump.settings; import pump.bag;
└── pump/
    ├── settings.sal    module pump.settings; export fn rate(state: str) -> i32 { … }
    └── bag.sal         module pump.bag;      export fn minutes_left(…) -> i32 { … }
```

`main.sal`에서는 `settings::rate("RUN")`, `bag::minutes_left(400, 100)`처럼 호출합니다. 이 디렉터리 구조는 [`examples/bag_timer/`](../../examples/bag_timer/)에 그대로 들어 있습니다.

```sh
printf 'RUN\nFAST\n' | salus run examples/bag_timer/main.sal
```

| `import` 형태 | 사용법 |
|---|---|
| `import dose.rate;` | `rate::ml_per_hour(…)` |
| `import dose.rate as r;` | `r::ml_per_hour(…)` |
| `import dose.rate.ml_per_hour as dose_per_hour;` | `dose_per_hour(…)` |
| `import dose.rate.{ml_per_hour};` | `ml_per_hour(…)` |
| `import dose.rate.*;` | 공개 이름을 모두 한정자 없이 바로 사용합니다 |
| `export import dose.order.{Order};` | import한 이름을 현재 모듈의 공개 항목으로 다시 내보냅니다 |

- 점 경로의 끝이 모듈을 가리키면 모듈 한정자를 만들고, 모듈이 아니면 바로 앞 모듈에서 공개된 항목을 선택합니다. 두 해석이 모두 가능해 모호한 경우 `E_NAME` 오류가 발생하며, `.{이름}` 문법으로 항목을 명확히 지정할 수 있습니다.
- 다른 모듈에서 `export`하지 않은 이름이나 비공개 필드에 접근하면 `E_MODULE_PRIVATE` 오류로 차단됩니다.
- 이름이 같은 구조체라도 정의된 모듈이 다르면 서로 다른 타입입니다.
- **일반 `type` 별칭(alias)**: 모듈 또는 블록 내부에 `type Alias = TargetType;`을 선언해 클로저를 제외한 모든 타입의 투명 별칭을 정의할 수 있습니다. 전방 참조를 허용하고 순환 별칭은 `E_TYPE`으로 차단하며, `export type`은 비공개 대상 타입 노출 시 `E_MODULE_PRIVATE`을 보고합니다. 구조체 리터럴·열거형 변형·연관 함수·범위 생성자·좌표계 마커·`impl`에서도 원래 타입으로 투명하게 풀립니다.
- **테스트 전용 항목(`#[test_only]`)**: `fn`·`struct`·`enum`·`type`·`const`·구조체 메서드에 `#[test_only]`를 붙이면 `#[test]`·다른 `#[test_only]`·`dev.*` 모듈·REPL에서는 사용할 수 있지만 제품 코드에서 참조하면 `E_PROFILE`로 차단되고 `--release` LLVM IR에서 제거됩니다(`salus trace`와 Class B/C `#[req]` 검사에서도 면제됩니다).
- import한 모듈 내부에서 발생한 오류는 해당 모듈 파일의 행·열 위치로 보고됩니다.

더 큰 예제는 [`examples/modules/`](../../examples/modules/)에, 전체 규칙은 [사용법의 모듈 절](../usage.ko.md#여러-파일을-모듈로-나누어-호출하기)에 있습니다.

## 가변성(Variance) 및 서브타이핑 정책

Salus는 타입 시스템 전반에서 **엄격한 nominal 불변성(strict nominal invariance)**을 채택합니다.

- **암시적 서브타이핑 금지**: 서로 다른 nominal 타입(구조체, 열거형, 범위 타입, 기호가 다른 단위 수량 포함) 간에는 암시적 변환이 일어나지 않습니다. 모든 변환은 `.into()`, `as`, 또는 명시적 생성자를 통해서만 이루어집니다.
- **불변 제네릭 타입 매개변수**: 모든 제네릭 컨테이너와 nominal 타입(`struct S<A, B>`, `enum E<L, R>`, `Vec<T>`, `Option<T>`, `Result<T, E>`, `Arc<T>`, `Phi<T>`)은 모든 타입 매개변수에 대해 **불변(invariant)**입니다.
- **불변성(invariance)을 따르는 가변 참조(`&mut T`)와 안전한 공유 borrow(`&T`)**: 가변 참조(`&mut T`)는 `T`에 대해 엄격히 불변이며, 호출 지점 및 스코프 단위 NLL(Non-Lexical Lifetimes) 배타성 검사를 통해 aliasing으로 인한 안전성(soundness) 결함을 방지합니다. 공유 참조(`&T`)는 독립 함수와 borrow된 리시버(`self`) 메서드 모두에서 반환 참조의 borrow 기원 수명(provenance)을 추적하여 지역 변수나 소유 매개변수를 가리키는 참조가 탈출하는 것을 컴파일 타임에 차단합니다.
- **정규 평가 순서와 UTF-8 슬라이싱 의미론**: `Vec` 인덱스 대입 `v[i] = rhs`에서는 3개 실행 엔진(AST, MIR, 네이티브) 모두 경계 검사 전에 `i`와 `rhs`를 평가하며, 복합 대입 `v[i] += rhs`는 `i`를 정확히 한 번 평가하고 원소 읽기 전에 경계를 검사합니다. `text::slice(s, start, end)`는 바이트 오프셋을 범위 내로 고정한 뒤 양 끝을 유효한 UTF-8 코드포인트 경계로 하향 정렬(floor-align)하여 멀티바이트 문자가 절단되지 않도록 합니다.

### 구조체 참조 반환값 사용하기

반환된 `&T`는 함수 안에서 `let item = view(&record);`처럼 일반 `let` 바인딩에 담아 사용합니다. 조건 분기에서 참조를 선택하거나 메서드가 참조를 반환하는 경우에도 같은 규칙이 적용됩니다. `item.id`를 읽거나, 스칼라 값을 `var`로 복사하거나, 공유 메서드를 호출할 수 있습니다. 참조를 마지막으로 사용한 뒤에는 가변 소유자를 다시 변경할 수 있습니다.

프로토타입에서는 반환된 참조를 `var`, 소유권을 가져가는 패턴, 배열, REPL에 남는 영구 바인딩에 저장할 수 없습니다. 반환된 참조에서 소유 필드를 꺼내 이동할 수도 없습니다. 호출의 후행 인자를 평가하는 동안에도 borrow된 리시버에 대한 borrow는 계속 유지됩니다. 공유 메서드가 필드 하나만 선택해 반환하더라도 리시버 전체가 borrow될 수 있으므로, 개별 필드에 독립적으로 접근(disjoint access)하려면 `view(&pair.left)`처럼 필요한 필드만 함수에 전달해야 합니다.

## 아직 쓸 수 없는 문법

설계 문서에는 존재하지만 프로토타입이 아직 지원하지 않는 문법입니다. 사용하면 주로 `E_SYNTAX`, `E_NAME`, `E_TYPE` 오류가 발생합니다.

- 제네릭 비동기 메서드, 배열의 컴파일 타임 계산
- 비동기 `&mut self`, 호출 지점에서 바로 await하지 않는 비동기 구조체 borrow(Future의 저장·반환·태스크 전달), 구조체 내부에 참조 저장
- 실수와 단위 수량의 나머지(`%`) 연산, 스트림 처리 API
- 독립 함수의 클로저 매개변수, 제네릭 `FnMut`·`FnOnce` 제약, 비동기 `async move |…|` 클로저
- `f64` 기반 범위 타입, LOINC·SNOMED CT·KCD 이외의 코드 체계, 일반 매크로
- 프로토타입 런타임 shim과 `kcenon` 어댑터를 넘어서는 제품 인증 의료 라이브러리(`med.hl7`, `med.fhir`, `med.pacs`)

각 기능이 어느 단계에 계획되어 있는지는 [현재 상태](status.ko.md)에서 확인할 수 있습니다.
