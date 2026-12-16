# C++·Rust 개발자를 위한 안내

> **언어**: [English](from-cpp-rust.md) | **한국어**

Salus는 실행 모델을 C++에서, 안전 규칙을 Rust에서 가져왔다. 두 언어 가운데 하나를 아는 사람이 **지금의 시제품**에서 무엇이 같고 무엇이 다른지 빠르게 파악하도록 정리했다. 여기 적은 동작은 모두 시제품에서 확인한 것이다. 설계가 목표로 하는 전체 대응표는 [02-syntax](../02-syntax.ko.md)에 있으며, 거기에는 아직 구현하지 않은 문법도 있다.

## 한눈에 보기

| | C++ | Rust | Salus(시제품) |
|---|---|---|---|
| 선언 | `int n = 8;` | `let n: i32 = 8;` | `let n: i32 = 8;` |
| 가변 변수 | 기본이 가변, `const`로 불변 | `let mut n` | `var n` |
| 함수 | `int f(int a)` | `fn f(a: i32) -> i32` | `fn f(a: i32) -> i32` |
| 메서드 | 클래스 본문 안 | `impl` 블록 | 구조체 본문 안. `impl`은 없다 |
| 자원 해제 | 소멸자 `~T()` | `Drop` 트레이트 | 소멸자 `~T()` |
| 값 전달 | 복사가 기본, `std::move`는 선택 | 이동이 기본 | 구조체는 이동이 기본. 이동 뒤 사용은 `E_MOVE` |
| null | `nullptr` | 없음(`Option`) | 없음(`T?`) |
| 실패 | 예외, 오류 코드 | `Result`, `?` | `Result`, `?`. 예외 없음 |
| 무시된 반환값 | `[[nodiscard]]` 경고 | `#[must_use]` 경고 | 무시된 `Result`는 오류(`E_TYPE`) |
| 분기 | `switch`(누락 허용) | `match`(전수) | `match`(전수, `E_MATCH`) |
| 부호 있는 정수 오버플로 | 정의되지 않은 동작 | 디버그는 패닉, 릴리스는 기본으로 순환 | 어느 실행기에서나 패닉(`E_RUNTIME`) |
| 배열 범위 밖 | 정의되지 않은 동작 | 패닉 | 패닉(`E_RUNTIME`) |
| 모듈 | 헤더 또는 C++20 모듈 | `mod`, `use`, `pub` | `module`, `import`, `export` |
| 계약 | C++26 `pre`/`post` | 없음(`assert!`) | `pre`/`post`/`assert` |
| 테스트 | 외부 프레임워크 | `#[test]` | `#[test]`, 같은 파일 |
| 문자열 만들기 | `std::format` | `format!` | `f"… {식}"` |
| 단위 | 라이브러리(`mp-units` 등) | 라이브러리(`uom` 등) | 언어 문법 `5[mg]`, 진단 `E_UNIT` |

## 두 언어의 모양이 만나는 곳

아래 프로그램에는 C++에서 온 것(구조체 안의 메서드, `~T()` 소멸자)과 Rust에서 온 것(`Result`와 `?`, 대여 `&`, 완전 매칭(`match`))이 함께 있다.

```salus
module tour;

struct Lease {
    bed: i32;
    ~Lease() { trace::audit(f"release bed {self.bed}"); }

    fn label(&self) -> str { f"bed {self.bed}" }
}

enum LeaseError { Full }

fn acquire(bed: i32, capacity: i32) -> Result<Lease, LeaseError> {
    if bed > capacity {
        return Err(LeaseError::Full);
    }
    Ok(Lease { bed: bed })
}

fn describe(lease: &Lease) -> str { lease.label() }

fn admit(bed: i32) -> Result<str, LeaseError> {
    let lease = acquire(bed, 2)?;
    let text = describe(&lease);
    Ok(text)
}

fn main() {
    for bed in 1..=3 {
        match admit(bed) {
            Ok(text) => io::println(text),
            Err(LeaseError::Full) => io::println("ward full"),
        }
    }
    let spare: Lease? = None;
    io::println(spare?.bed ?? 0);
}
```

```text
audit:release bed 1
bed 1
audit:release bed 2
bed 2
ward full
0
```

- `admit`이 끝날 때 `lease`의 소멸자가 실행된다(RAII). 그래서 `release bed 1`이 `bed 1`보다 먼저 나온다. `trace::audit`는 감사 스트림(표준 오류)에 쓴다.
- `describe(&lease)`는 빌려주기만 하므로 `lease`는 `admit`에 남는다.
- `spare?.bed ?? 0`은 값이 없으면 필드 접근을 건너뛰고 기본값을 쓴다. Swift·Kotlin·C#의 표기와 같다.

## C++에서 왔다면

익숙한 것부터 적는다. 값 의미론, 수명이 끝날 때의 소멸(만든 역순), 구조체 본문 안의 메서드, 기본 인자, `constexpr`, `module`/`import`/`export`, `pre`/`post` 계약은 C++의 모양을 따른다.

달라서 처음에 걸리는 것은 다음과 같다.

| C++의 습관 | Salus에서는 |
|---|---|
| `T x = y;` 뒤에 `y`를 계속 쓴다 | 구조체는 대입과 인자 전달에서 **이동**한다. 뒤에 `y`를 쓰면 `E_MOVE`. 읽기만 하려면 `&y`로 빌려준다. 숫자·`bool`·`str`·단위 수량은 복사된다 |
| `int n = 3;` | 타입이 이름 뒤에 온다: `let n: i32 = 3;`. 바꿀 변수는 `var` |
| 타입 없는 정수 리터럴은 `int` | 타입이 지정되지 않은 숫자는 **`f64`**다. `-7 / 2`는 `-3.5`. 정수로 쓰려면 `: i32`를 적는다 |
| `int`가 `long`으로 저절로 넓어진다 | 암묵 변환이 없다. `let w: i64 = n;`은 `E_TYPE`. `n as i64`로 적는다. 값을 잃을 수 있는 변환은 `u8::try_from(n)` |
| `if (x) stmt;` | 조건에 괄호가 필요 없고 중괄호는 필수다. `if`는 값을 내는 식이어서 `?:`가 없다 |
| `n++`, `a % b`, `for (;;)` | `n += 1`. `%`는 `i32`에만 있고 부호는 C++과 같이 왼쪽을 따른다. 무한 반복은 `loop { … }` |
| `switch`에서 `case`를 빠뜨려도 컴파일된다 | `match`는 모든 경우를 받아야 한다. 빠뜨리면 `E_MATCH`가 누락된 값을 알려 준다 |
| 예외를 던지고 `try`/`catch`로 받는다 | 예외가 없다. `Result<T, E>`를 돌려주고 `?`나 `match`로 처리한다. 버그성 오류는 패닉이다 |
| 반환값을 무시해도 된다 | `Result`를 버리면 `E_TYPE`. 일부러 버릴 때는 `let _ = f();` |
| `nullptr`, 빈 `optional` 역참조 | null이 없다. `T?`는 `match`·`if let`·`??`로 꺼내야만 쓸 수 있다 |
| `double dose_mg` 같은 이름 관례 | `f64[mg]`. 단위가 다르면 `E_UNIT` |
| 같은 블록에서 이름을 한 번만 선언 | 같다. 같은 범위의 재선언은 `E_NAME`이다 |
| 구조체 `==`를 기본 생성(`= default`) | 구조체 비교는 아직 없다. 필드를 비교한다 |
| 템플릿, 컨셉, 오버로딩 | 다중 타입 매개변수(`struct`/`enum`/`fn`), 연관 타입·교차 모듈 `impl`을 갖춘 `concept`, `Quantity` 제약을 지원한다. 임시 오버로딩은 의도적으로 없다 |
| 원시 포인터, `reinterpret_cast`, 인라인 어셈블리 | 원시 포인터와 인라인 어셈블리는 없다. `extern "C"` FFI는 `#[safety("...")] unsafe { ... }` 블록이 필수다 |

정수 오버플로는 C++에서 정의되지 않은 동작이지만 Salus에서는 그 연산자 위치에서 멈춘다. 아래를 `example.sal`로 저장해 실행하면 종료 코드는 1이다. 세 실행기가 같은 위치를 보고한다.

```salus
module overflow;
// exit: 1

fn next(n: i32) -> i32 { n + 1 }

fn main() {
    io::println(next(41));
    io::println(next(2147483647));
    io::println("unreachable");
}
```

```text
42
example.sal:4:28: [E_RUNTIME] i32 overflow in `+`
```

둘째 줄의 `// exit: 1`은 이 안내서의 자동 시험이 읽는 표지이며 언어 기능이 아니다.

## Rust에서 왔다면

소유권과 이동, 공유 대여, `Result`·`Option`·`?`, 완전 매칭(`match`), `if let`·`while let`·`let … else`, `#[test]`, `Vec`·`String`·`Arc`의 이름과 뜻은 Rust와 같다. 다른 점은 다음과 같다.

| Rust의 습관 | Salus에서는 |
|---|---|
| `let mut x` | `var x`. `mut`는 예약어여서 `let mut`은 `E_SYNTAX`다 |
| `let x = x + 1;`로 가리기(섀도잉) | 같은 범위의 재선언은 `E_NAME`. 새 이름을 쓴다. 안쪽 블록에서 바깥 이름을 가리는 것은 된다 |
| `impl T { … }` | 메서드와 연관 함수를 `struct` 본문 안에 쓴다 |
| `impl Drop for T` | `~T() { … }` |
| 구조체 필드 `a: i32,` | 필드는 세미콜론으로 끝낸다: `a: i32;`. 열거형 변형은 쉼표다 |
| `let n = 8;`은 `i32` | 타입이 지정되지 않은 숫자는 `f64`다. 정수에는 타입을 적는다 |
| `?`가 `From`으로 오류를 변환한다 | `?`는 오류 타입이 같을 때만 쓴다. 다르면 `match`로 옮겨 적는다 |
| `&mut T` 매개변수 | 일반 `&mut T` 매개변수, NLL 기반 지역 `&T`/`&mut T`, 분리 필드 대여, `&T` 참조 반환을 지원한다. 구조체 내부 참조 저장과 명시적 수명 매개변수는 미구현이다 |
| 클로저가 환경을 빌려 캡처한다 | `\|x\| …`는 바깥 변수를 쓸 수 없다(`E_BORROW`). 쓰려면 `move \|x\| …`로 소유권을 넘긴다 |
| 트레이트와 제네릭 함수 | 다중 타입 매개변수 함수·구조체·열거형, 연관 타입 및 교차 모듈 `impl`을 갖춘 `concept`, `F: Fn` 메서드 콜백을 지원한다 |
| `#[derive(PartialEq, Clone, Debug)]` | 구조체에 `#[derive(Clone)]`을 지원한다(`String`, `Arc` 및 파생 구조체에 `.clone()` 제공). 구조체 `==`와 `Debug` 출력은 아직 없다 |
| `loop`, `break 값`, `values[i]`(`Vec`) | 같은 뜻으로 쓴다. `var`/`&mut` `Vec<T>`에서는 `values[i] = x`가 되며(고정 배열 `[T; N]`은 미지원), 이동 전용 원소는 `remove(i)`·`pop()`으로 꺼낸다. `%`는 `i32`/`i64`/`u32`/`u64`를 지원하며 실수 `%`는 없다 |
| 릴리스 빌드의 오버플로는 순환 | 어느 실행기에서나 패닉이다 |
| `Result`를 버리면 경고 | 오류다. 이름에 묶어 두고 읽지 않아도 오류다 |
| `tokio::spawn`으로 떼어 낸 태스크 | 태스크는 `task::scope` 안에서만 시작하고 스코프보다 오래 살 수 없다. 스케줄은 결정적이고 시간은 가상 틱이다 |
| `f(a, b)` 위치 인자만 | 이름 있는 인자와 기본값이 있다: `scale(3, offset: 1)` |
| `unsafe`, `extern "C"` | FFI 호출 시 `#[safety("...")]` 근거 주석과 함께 지원한다 |
| `cargo`와 크레이트 | `salus pkg`가 락파일(`salus.lock`)과 벤더링을 지원한다. 공개 중앙 레지스트리는 아직 없다 |

대여 검사가 1차 범위라는 점이 가장 큰 차이다. Rust에서 참조로 풀던 문제를 지금의 Salus에서는 값을 옮겼다가 돌려받거나, 필요한 필드를 먼저 지역 변수에 읽어 두는 방식으로 푼다. [빌려주기](safety.ko.md#빌려주기)

## 두 언어 어디에도 없는 것

| 기능 | 한 줄 설명 | 안내 |
|---|---|---|
| 단위 수량 | `5[mg]`, `f64[mL/h]`. 차원과 배율을 검사하고 자동 환산하지 않는다 | [단위](safety.ko.md#단위가-있는-수량) |
| 온도의 점과 차이 | `4[Cel] + 3[K]`는 되고 `4[Cel] + 4[Cel]`은 안 된다 | [온도](safety.ko.md#온도-점과-차이) |
| 좌표계 타입 | `Point3<Lps>`와 `Point3<Ras>`를 섞으면 `E_SPACE` | [좌표계](safety.ko.md#좌표계) |
| 범위 타입 | `type HeartRate = u16 in 0..=350;` | [범위](safety.ko.md#범위를-가진-타입) |
| 코드 체계 | `loinc!("2345-7")`의 체크 숫자를 컴파일할 때 검사한다 | [코드 체계](safety.ko.md#코드-체계) |
| 보호 값 | `Phi::new(…)`는 출력·로그에 넣을 수 없다(`E_PHI`) | [보호 값](safety.ko.md#보호-값phi) |
| 세 실행기 대조 | 같은 테스트를 인터프리터 둘과 네이티브에서 돌려 비교한다 | [테스트](tools.ko.md#테스트) |
| 요구사항 추적 | `#[req]`, `#[verifies]`를 컴파일러 도구가 읽는다 | [추적](tools.ko.md#요구사항-추적) |
| 결정적 스케줄과 탐색 | 태스크 순서를 바꿔 가며 실패를 찾고 그대로 재현한다 | [동시성](concurrency.ko.md#가능한-순서를-모두-찾아보기) |
| 실행 기록과 재생 | 빌드한 실행 파일의 실행을 기록해 디버거에서 다시 연다 | [실행 기록](debugging.ko.md#실행-기록과-재생) |
| 파이프 `\|>` | `x \|> f(a)`는 `f(x, a)` | [파이프](language.ko.md#값을-소유하는-클로저와-파이프) |

## 아직 기대하면 안 되는 것

- **표준 라이브러리가 거의 없다.** 컬렉션은 고정 길이 배열과 `Vec`뿐이고, 파일·네트워크·실제 시계가 없다. 입출력은 표준 입력과 표준 출력이다.
- **외부 코드와 연결할 수 없다.** C ABI, `import cpp`, 패키지 관리자가 없다.
- **성능 목표를 검증하지 않았다.** 네이티브 빌드는 인터프리터와 결과가 같은지 확인하는 데 쓰는 개발용 산출물이다. 실측은 CPU 잡 워커 풀 같은 일부 실험에만 있다.
- **호환성 약속이 없다.** 문법과 동작이 판마다 바뀔 수 있다.

전체 목록은 [현재 상태: 아직 없는 것](status.ko.md#아직-없는-것)에 있다. Rust나 C++에 라이브러리와 린트를 더하는 대안과 비교한 논의는 [로드맵 8.8](../08-roadmap.ko.md#88-대안-검토-꼭-새-언어여야-하나)에 있다.
