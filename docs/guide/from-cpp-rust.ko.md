# C++·Rust 개발자를 위한 안내

> **언어**: [English](from-cpp-rust.md) | **한국어**

Salus는 실행 모델을 C++에서, 안전 규칙을 Rust에서 차용했습니다. 두 언어 중 하나에 익숙한 개발자가 **현재 프로토타입**에서 무엇이 같고 무엇이 다른지 빠르게 파악할 수 있도록 정리한 안내서입니다. 여기에 기술된 모든 동작은 현재 프로토타입에서 직접 확인한 내용입니다. 설계가 목표로 하는 전체 비교표는 [02-syntax](../02-syntax.ko.md)에 있으며, 그 문서에는 아직 구현되지 않은 문법도 포함되어 있습니다.

## 한눈에 보기

| | C++ | Rust | Salus(프로토타입) |
|---|---|---|---|
| 선언 | `int n = 8;` | `let n: i32 = 8;` | `let n: i32 = 8;` |
| 가변 변수 | 기본이 가변, `const`로 불변 지정 | `let mut n` | `var n` |
| 함수 | `int f(int a)` | `fn f(a: i32) -> i32` | `fn f(a: i32) -> i32` |
| 메서드 | 클래스 본문 내부 | `impl` 블록 | 구조체 본문 또는 `impl` 블록 내부 |
| 자원 해제 | 소멸자 `~T()` | `Drop` 트레이트 | 소멸자 `~T()` |
| 값 전달 | 복사가 기본, `std::move`는 선택 | 이동(move)이 기본 | 구조체는 이동이 기본, 이동 후 사용 시 `E_MOVE` |
| null | `nullptr` | 없음(`Option`) | 없음(`T?`) |
| 오류 처리 | 예외, 오류 코드 | `Result`, `?` | `Result`, `?` (예외 없음) |
| 무시된 반환값 | `[[nodiscard]]` 경고 | `#[must_use]` 경고 | `Result`를 버리면 오류(`E_TYPE`) |
| 분기 | `switch` (누락 허용) | `match` (exhaustive) | `match` (exhaustive, `E_MATCH`) |
| 부호 있는 정수 오버플로 | 정의되지 않은 동작(UB) | 디버그에서는 패닉, 릴리스에서는 기본으로 래핑(wrap) | 모든 실행 엔진에서 패닉(`E_RUNTIME`) |
| 배열 범위 밖 접근 | 정의되지 않은 동작(UB) | 패닉 | 패닉(`E_RUNTIME`) |
| 모듈 | 헤더 또는 C++20 모듈 | `mod`, `use`, `pub` | `module`, `import`, `export` |
| 계약 | C++26 `pre`/`post` | 없음(`assert!`) | `pre`/`post`/`assert` |
| 테스트 | 외부 프레임워크 | `#[test]` | `#[test]`, 같은 파일에 작성 |
| 문자열 포매팅 | `std::format` | `format!` | `f"… {식}"` |
| 단위 | 라이브러리(`mp-units` 등) | 라이브러리(`uom` 등) | 언어 문법 `5[mg]`, 진단 `E_UNIT` |

## C++와 Rust의 요소가 만나는 지점

아래 프로그램은 C++에서 가져온 요소(구조체 내부의 메서드, `~T()` 소멸자)와 Rust에서 가져온 요소(`Result`와 `?`, `&` borrow, exhaustive `match`)를 함께 보여 줍니다.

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

- `admit`이 반환될 때 `lease`의 소멸자가 실행됩니다(RAII). 따라서 `release bed 1`이 `bed 1`보다 먼저 출력됩니다. `trace::audit`는 감사 스트림(표준 오류)에 기록합니다.
- `describe(&lease)`는 `&lease`를 borrow할 뿐 소유권을 가져가지 않으므로 `lease`는 `admit`에 그대로 남아 있습니다.
- `spare?.bed ?? 0`은 값이 없으면 필드 접근을 건너뛰고 기본값을 사용합니다. Swift·Kotlin·C#의 표기법과 같습니다.

## C++에서 왔다면

먼저 익숙한 부분부터 살펴봅니다. 값 의미론, 수명이 끝날 때의 소멸(생성 역순), 구조체 본문 안의 메서드, 기본 인자, `constexpr`, `module`/`import`/`export`, `pre`/`post` 계약은 C++의 형태를 그대로 따릅니다.

처음에 헷갈리기 쉬운 차이점은 다음과 같습니다.

| C++의 습관 | Salus에서는 |
|---|---|
| `T x = y;` 뒤에 `y`를 계속 사용 | 구조체는 대입과 인자 전달 시 **이동(move)**합니다. 이동 후 `y`를 사용하면 `E_MOVE`가 발생합니다. 읽기 전용으로만 접근하려면 `&y`로 borrow해야 합니다. 숫자·`bool`·`str`·단위 수량은 복사됩니다. |
| `int n = 3;` | 타입이 이름 뒤에 옵니다: `let n: i32 = 3;`. 가변 바인딩에는 `var`를 사용합니다. |
| 타입 없는 정수 리터럴은 `int` | 제약 없는 맨 정수 리터럴의 기본 타입은 `i32`(`-7 / 2 == -3`)이며, 함수 본문 안에서 `i64`·`u8`·`f64` 등 문맥 타입에 맞춰 추론됩니다. 함수 시그니처와 `const` 선언에는 타입을 명시해야 합니다. |
| `int`가 `long`으로 암묵적 확장 | 암묵적 변환이 없습니다. `let w: i64 = n;`은 `E_TYPE`이므로 `n as i64`로 명시합니다. 값 손실이 발생할 수 있는 변환에는 `u8::try_from(n)`을 사용합니다. |
| `if (x) stmt;` | 조건식에 괄호가 필요 없으며 중괄호는 필수입니다. `if` 자체가 값을 반환하는 식이므로 `?:` 삼항 연산자가 없습니다. |
| `n++`, `a % b`, `for (;;)` | `n += 1`을 사용합니다. `%`는 단위 없는 `i32`/`i64`/`u32`/`u64`를 지원하며 부호는 C++과 같이 왼쪽 피연산자를 따릅니다. 무한 반복에는 `loop { … }`를 사용합니다. |
| `switch`에서 `case`를 누락해도 컴파일됨 | `match`는 모든 분기를 검사하는 exhaustive match여야 합니다. 누락된 경우가 있으면 `E_MATCH`가 빠진 값을 알려 줍니다. |
| 예외를 던지고 `try`/`catch`로 처리 | 예외가 없습니다. `Result<T, E>`를 반환하고 `?`나 `match`로 처리합니다. 버그성 오류에서는 패닉이 발생합니다. |
| 반환값을 무시해도 됨 | `Result`를 무시하면 `E_TYPE` 오류입니다. 의도적으로 버릴 때는 `let _ = f();`로 작성합니다. |
| `nullptr`, 빈 `optional` 역참조 | null이 없습니다. 옵셔널(`T?`)은 `match`, `if let`, `??`로 값을 꺼낸 뒤에만 사용할 수 있습니다. |
| `double dose_mg` 같은 명명 관례 | `f64[mg]`처럼 단위 타입을 사용합니다. 단위가 맞지 않으면 `E_UNIT` 오류입니다. |
| 같은 블록에서 이름을 한 번만 선언 | 같습니다. 같은 스코프에서 이름을 다시 선언하면 `E_NAME` 오류입니다. |
| 구조체 `==` 기본 생성(`= default`) | 구조체 비교 연산자는 아직 구현되지 않았습니다. 개별 필드를 비교해야 합니다. |
| 템플릿, 컨셉, 오버로딩 | 다중 타입 매개변수(`struct`/`enum`/`fn`), 연관 타입과 교차 모듈 `impl`을 지원하는 `concept`, `Quantity` 제약을 제공합니다. 임의 오버로딩(ad-hoc overloading)은 의도적으로 제외했습니다. |
| 원시 포인터, `reinterpret_cast`, 인라인 어셈블리 | `reinterpret_cast`와 인라인 어셈블리는 없으며, 원시 FFI 포인터(`*const T`/`*mut U`)와 `extern "C"` 호출은 명시적 `#[safety("...")] unsafe { ... }` 블록 내부에서만 허용됩니다. |

정수 오버플로는 C++에서 정의되지 않은 동작(UB)이지만, Salus에서는 해당 연산자 위치에서 즉시 실행이 중단됩니다. 아래 코드를 `example.sal`로 저장해 실행하면 종료 코드 1이 반환되며, 3개 실행 엔진 모두 동일한 위치를 보고합니다.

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

둘째 줄의 `// exit: 1`은 이 안내서의 자동 테스트 스위트가 읽는 마커(marker)이며, 언어 기능이 아닙니다.

## Rust에서 왔다면

소유권과 이동(move), 공유 borrow(`&T`), `Result`·`Option`·`?`, exhaustive `match`, `if let`·`while let`·`let … else`, `#[test]`, `Vec`·`String`·`Arc`의 이름과 의미는 Rust와 같습니다. 주요 차이점은 다음과 같습니다.

| Rust의 습관 | Salus에서는 |
|---|---|
| `let mut x` | `var x`를 사용합니다. `mut`는 예약어이므로 `let mut`을 쓰면 `E_SYNTAX` 오류가 발생합니다. |
| `let x = x + 1;`로 shadowing(이름 가리기) | 같은 스코프에서 이름을 다시 선언하면 `E_NAME`이므로 새 이름을 사용해야 합니다. 안쪽 블록에서 바깥 스코프의 이름을 shadowing(이름 가리기)하는 것은 허용됩니다. |
| `impl T { … }` | 메서드와 연관 함수를 `struct` 본문 내부에 작성합니다. |
| `impl Drop for T` | `~T() { … }` |
| 구조체 필드 `a: i32,` | 구조체 필드는 세미콜론으로 끝납니다(`a: i32;`). enum variant는 쉼표로 구분합니다. |
| `let n = 8;`은 `i32` | 제약 없는 맨 정수 리터럴은 `i32`가 기본이며 함수 본문 안에서 다른 정수·실수 폭으로도 추론됩니다. 함수 시그니처와 `const`에는 타입을 명시해야 합니다. |
| `?`가 `From`으로 오류 변환 | `?`는 오류 타입이 일치할 때만 사용할 수 있습니다. 오류 타입이 다르면 `match`로 직접 변환해야 합니다. |
| `&mut T` 매개변수 | 일반 `&mut T` 매개변수, NLL(Non-Lexical Lifetimes) 기반 지역 `&T`/`&mut T`, 개별 필드 borrow 분할(disjoint field borrow), `&T` 참조 반환을 지원합니다. 구조체 내부의 참조 저장과 명시적 수명 매개변수는 아직 지원하지 않습니다. |
| 클로저가 환경을 borrow해 캡처 | `\|x\| …` 클로저는 바깥 변수를 캡처할 수 없습니다(`E_BORROW`). 소유권을 넘기려면 `move \|x\| …`를 사용해야 합니다. |
| 트레이트와 제네릭 함수 | 다중 타입 매개변수를 갖는 함수·구조체·열거형, 연관 타입 및 교차 모듈 `impl`을 지원하는 `concept`, `F: Fn` 메서드 콜백을 지원합니다. |
| `#[derive(PartialEq, Clone, Debug)]` | 구조체에서 `#[derive(Clone)]`을 지원합니다(`String`, `Arc` 및 `#[derive(Clone)]` 적용 구조체에 `.clone()` 제공). 구조체 `==` 비교와 `Debug` 출력은 아직 지원하지 않습니다. |
| `loop`, `break 값`, `values[i]`(`Vec`) | 동일한 의미로 동작합니다. 고정 크기 배열 `[T; N]`과 `var` / `&mut` `Vec<T>` 모두 `values[i] = x` 인덱스 대입을 지원하며, 복사가 불가능한 원소를 꺼내려면 `remove(i)`나 `pop()`을 사용해야 합니다. `%`는 `i32`/`i64`/`u32`/`u64`를 지원하며 실수(`f64`/`f32`)에서는 사용할 수 없습니다. |
| 릴리스 빌드에서 오버플로는 래핑(wrap) | 모든 실행 엔진에서 항상 패닉이 발생합니다. |
| `Result`를 무시하면 경고 | 오류로 처리됩니다. 이름에 바인딩해 두고 읽지 않아도 오류입니다. |
| `tokio::spawn`으로 분리(detached)된 태스크 | 태스크는 `task::scope` 내부에서만 생성할 수 있으며 스코프보다 오래 살 수 없습니다. 스케줄링은 결정론적이며 시간은 가상 시계 틱(tick)을 사용합니다. |
| `f(a, b)` 위치 인자만 지원 | 이름 있는 인자와 기본값을 지원합니다: `scale(3, offset: 1)` |
| `unsafe`, `extern "C"` | FFI 호출 시 `#[safety("...")]` 안전 근거 어트리뷰트를 반드시 명시해 사용합니다. |
| `cargo`와 크레이트 | `salus pkg`가 락파일(`salus.lock`)과 로컬·Git 의존성 벤더링을 지원합니다. 공개 중앙 레지스트리는 아직 없습니다. |

Rust의 전체 수명 시스템과 비교하면, 현재 Salus는 CFG NLL 기반 지역 `&T`/`&mut T`, 일반 및 전달 `&mut T` 매개변수, 개별 필드 borrow 분할, `[T; N]`/`&mut Vec<T>` 인덱스 접근, 댕글링 없는 `&T` 구조체 반환을 지원하며, 스칼라 `&mut i32` 참조·구조체 내부 참조 필드·태스크 경계 borrow 전달은 미지원입니다(필요한 경우 값을 이동해 반환하거나 지역 변수로 먼저 읽어 전달). [borrow 규칙](safety.ko.md#참조와-borrow)

## C++와 Rust에 없는 고유 기능

| 기능 | 한 줄 설명 | 안내 |
|---|---|---|
| 단위 수량 | `5[mg]`, `f64[mL/h]`. 차원과 배율을 검사하며 암묵적 환산은 수행하지 않음 | [단위](safety.ko.md#단위가-있는-수량) |
| 절대 눈금 온도(Cel/[degF])와 온도 차(K) | `4[Cel] + 3[K]`는 허용되지만 `4[Cel] + 4[Cel]`은 거부됨 | [온도](safety.ko.md#절대-눈금-온도celdegf와-온도-차k) |
| 좌표계 타입 | `Point3<Lps>`와 `Point3<Ras>`를 혼용하면 `E_SPACE` 발생 | [좌표계](safety.ko.md#좌표계) |
| 범위 타입 | `type HeartRate = u16 in 0..=350;` | [범위](safety.ko.md#범위를-가진-타입) |
| 코드 체계 | 컴파일 타임에 `loinc!("2345-7")`의 체크 디지트(check digit) 검증 | [코드 체계](safety.ko.md#코드-체계) |
| PHI 보호 값(Phi<T>) | `Phi::new(…)`는 출력·로그에 전달 불가 (`E_PHI`) | [PHI 보호 값](safety.ko.md#phi-보호-값phit) |
| 3개 실행 엔진 비교 | 동일한 테스트를 두 인터프리터와 네이티브에서 실행해 결과 비교 | [테스트](tools.ko.md#테스트) |
| 요구사항 추적성 | 컴파일러 도구가 `#[req]`, `#[verifies]` 어트리뷰트를 직접 분석 | [추적](tools.ko.md#요구사항-추적) |
| 결정론적 스케줄과 탐색 | 태스크 스케줄을 바꿔 가며 실패 사례를 찾고 동일 순서로 재현 | [동시성](concurrency.ko.md#가능한-순서를-모두-찾아보기) |
| 실행 기록과 리플레이 | 빌드된 실행 파일의 실행을 기록하고 디버거에서 다시 열기 | [실행 기록](debugging.ko.md#실행-기록과-재생) |
| 파이프 `\|>` | `x \|> f(a)`는 `f(x, a)`와 동일 | [파이프](language.ko.md#값을-소유하는-클로저와-파이프) |

## 아직 지원하지 않는 기능과 한계

- **범용 상위 프레임워크는 아직 제한적입니다.** `stdlib/salus/`에 24개 프로토타입 모듈(컬렉션, 문자열, 파일 `fs`, TCP/UDP `net`, TLS/HTTP, SQLite `db`, HL7/FHIR/DICOM 보조 기능, 가상 및 실제 시계)이 구현되어 있으나, 범용 비동기 웹 프레임워크와 인증된 임상 제품은 아직 제공되지 않습니다.
- **외부 연동은 C ABI 중심입니다.** C ABI(`extern "C"` 및 `salus bindgen`)와 패키지 관리(`salus pkg`의 `salus.lock`·벤더링)는 지원되지만, `import cpp`와 공개 중앙 패키지 레지스트리는 아직 없습니다.
- **성능 목표는 아직 검증되지 않았습니다.** 네이티브 빌드는 인터프리터와의 실행 결과 일치(equivalence)를 확인하기 위한 개발용 산출물입니다. 성능 실측은 CPU job 워커 풀(worker pool) 같은 일부 개별 실험에만 존재합니다.
- **호환성 보장이 없습니다.** 문법과 동작은 리비전마다 변경될 수 있습니다.

전체 목록은 [현재 상태: 아직 없는 것](status.ko.md#아직-없는-것)에서 확인할 수 있습니다. Rust나 C++에 라이브러리와 린트를 추가하는 대안과의 비교는 [로드맵 8.8](../08-roadmap.ko.md#88-대안-검토-꼭-새-언어여야-하나)에서 확인할 수 있습니다.
