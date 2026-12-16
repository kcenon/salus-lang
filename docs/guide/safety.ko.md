# 안전을 위한 타입

> **언어**: [English](safety.md) | **한국어**

Salus가 다른 언어와 가장 다른 부분이다. 단위가 다른 값을 섞거나, 좌표계를 혼동하거나, 환자 식별자를 로그에 쓰거나, 이미 넘겨준 자원을 다시 쓰는 실수를 **실행하기 전에** `check`가 거부한다. 이 문서는 시제품이 지금 실제로 검사하는 범위만 다룬다. 단위, 좌표계, 범위 타입, 코드 체계, 보호 값, 소유권과 대여, `Result`와 선택 값, 패닉 순서로 본다. 설계 전체는 [03-safety](../03-safety.ko.md)에 있다.

이 문서에서 오류가 나는 예제는 해당 줄에 `// expect-error: 코드`를 달았다. 그 줄에서 그 진단이 나는 것을 시제품으로 확인했다.

![Salus 안전성 모델 5중 방어 계층](../images/diagrams/safety-defense-layers.ko.svg)

## 단위가 있는 수량

숫자 뒤에 `[단위]`를 붙이면 수량이 된다. 타입은 `f64[mg]`처럼 쓴다.

```salus
module infusion;

fn rate(volume: f64[mL], duration: f64[h]) -> f64[mL/h] {
    volume / duration
}

fn main() {
    let hourly = rate(500[mL], 4[h]);
    io::println(hourly);
    io::println(hourly as f64[mL/min]);          // 같은 차원 안의 환산은 as로 명시한다
    let total = 250.0[mg] + (0.75[g] as f64[mg]);
    io::println(total);
    io::println(1500[ms] as f64[s]);
}
```

```text
125 mL/h
2.0833333333333335 mL/min
1000 mg
1.5 s
```

규칙은 세 가지다.

1. **차원이 다르면 더하거나 비교하거나 대입할 수 없다.** `5[mg] + 2[mL]`은 `E_UNIT`이다.
2. **차원이 같아도 배율이 다르면 자동으로 환산하지 않는다.** `250[mg] + 0.75[g]`도 `E_UNIT`이다. 어느 쪽을 환산할지 `as f64[mg]`로 직접 적는다.
3. **곱셈과 나눗셈은 단위를 조합한다.** `500[mL] / 4[h]`의 타입은 `f64[mL/h]`다. 지수도 쓸 수 있어서 `kg/m2`는 `kg/m/m`과 같고 `s-1`은 `1/s`다.

```salus
module mixed;

fn main() {
    let dose = 5[mg];
    let volume = 2[mL];
    io::println(dose + volume); // expect-error: E_UNIT
}
```

지원하는 단위는 다음과 같다(UCUM 표기).

| 종류 | 단위 |
|---|---|
| 질량 | `ug`(별칭 `mcg`), `mg`, `g`, `kg` |
| 길이·부피 | `mm`, `cm`, `m`, `mL`, `L` |
| 시간 | `ns`, `ms`, `s`, `min`, `h` |
| 압력 | `mm[Hg]` |
| 온도 | `K`, `Cel`, `[degF]`, `[degR]` |
| 비율 | `%` |

`mcg`는 `ug`의 별칭이어서 `250[mcg]`는 `250 ug`로 출력된다. 부피를 `cc`로 적으면 `E_UNIT`(`forbidden unit abbreviation 'cc' …; use 'mL' instead`)이다. `cc`는 ISMP가 오독 위험 때문에 쓰지 말라고 한 약어다. 그 밖의 금지 약어(`U`, `IU` 등)를 막는 것은 설계에만 있다.

### 정수 수량과 Duration

수량의 기반 타입은 `f64` 말고도 `f32`, `i32`, `i64`가 될 수 있다. 정수 수량은 반올림이 끼어들면 안 되는 시간·횟수에 쓴다.

```salus
module timing;

fn wait_for(timeout: Duration) -> i64[ns] { timeout }  // Duration은 i64[ns]의 별칭이다

fn main() {
    let short: i32[s] = 2[s];
    io::println(short as i32[ms]);              // 큰 단위에서 작은 단위로: 정확한 곱셈
    let long: i64[s] = 2[s];
    io::println(long as i64[ns]);
    io::println(wait_for(500[ms]));             // 손실 없는 정수 리터럴은 그대로 받는다
    io::println(Duration::from_secs_f64(0.5, round: Nearest));

    let dose = 250[mcg];                        // mcg는 ug의 별칭이다
    io::println(dose);
    let bmi: f64[kg/m2] = 70[kg] / (1.75[m] * 1.75[m]);
    io::println(bmi);
}
```

```text
2000 ms
2000000000 ns
500000000 ns
500000000 ns
250 ug
22.857142857142858 kg/m/m
```

- 정수 수량의 `as` 환산은 **정확한 곱셈이 되는 방향만** 허용한다. 초를 밀리초로 바꾸는 것은 되지만 반대 방향은 나머지를 잃을 수 있어 `E_UNIT`이다. 곱셈이 범위를 넘으면 실행 중에 멈춘다.
- `Duration`은 `i64[ns]`의 별칭이다. `Duration`을 받는 자리에는 `500[ms]`처럼 손실 없이 나노초가 되는 정수 리터럴을 바로 넣을 수 있다.
- 실수 초에서 `Duration`을 만들 때는 `Duration::from_secs_f64(0.5, round: Nearest)`처럼 반올림 방식을 적어야 한다.
- `i32` 수량은 같은 단위끼리의 덧셈·뺄셈을, `i64` 수량은 같은 단위끼리의 비교와 환산을 지원한다.
- `f32` 수량(`let p: f32[%] = 98.5[%];`)은 원문 리터럴을 단정밀도로 바로 반올림한다. `f32`와 `f64` 값은 암묵적으로 섞이지 않는다.

```salus
module lossy;

fn main() {
    let elapsed: i32[ms] = 1500[ms];
    io::println(elapsed as i32[s]); // expect-error: E_UNIT
}
```

[정수 환산과 오버플로 시험](../prereg/p1a-doc-typecheck.ko.md#손실-없는-i32-단위-환산) · [단위 지수와 BMI](../prereg/p1a-doc-typecheck.ko.md#단위-지수와-bmi)

### 온도: 점과 차이

섭씨·화씨는 눈금 위의 **점**이고, 켈빈은 여기서 **차이**를 나타낸다. 점과 점을 더할 수 없고, 점에서 점을 빼면 차이가 나온다.

```salus
module fridge;

fn main() {
    let start = 4[Cel];
    let end = start + 3[K];                     // 점 + 차이 = 점
    let change: f64[K] = end - start;           // 점 - 점 = 차이
    io::println(end);
    io::println(end as f64[[degF]]);            // 화씨의 안쪽 대괄호는 UCUM 기호의 일부다
    io::println(change);
    io::println(Cel::from_absolute(273.15[K])); // 절대 온도를 점으로 바꿀 때는 명시한다
}
```

```text
7 Cel
44.6 [degF]
3 K
0 Cel
```

`start + start`처럼 두 온도점을 더하면 `E_UNIT`이다.

## 좌표계

`Point3<Lps>`와 `Point3<Ras>`는 다른 타입이다. 좌표계가 다른 두 점의 거리를 재려면 먼저 변환을 적어야 한다. 영상에서 좌우가 뒤집히는 사고를 막기 위한 것이다.

```salus
module frames;

fn main() {
    let lps = Point3::<Lps>::new(1.0[mm], 2.0[mm], 3.0[mm]);
    let ras = Point3::<Ras>::new(-1.0[mm], -2.0[mm], 3.0[mm]);  // 같은 위치를 RAS로 적었다
    let aligned = Affine::<Ras, Lps>::flip_xy() * ras;          // RAS → LPS
    io::println(lps.distance(aligned));
}
```

```text
0 mm
```

변환을 빼고 `lps.distance(ras)`라고 쓰면 `E_SPACE`가 난다. 이 검사는 코드에서 좌표계를 섞는 실수를 막는다. 영상 헤더의 값이 틀렸거나 화면 표시 단계에서 뒤집히는 경우는 막지 못한다.

## 범위를 가진 타입

`type 이름 = 기반타입 in 범위;`는 값이 그 범위 안에 있음을 타입으로 보장한다. 범위 밖의 값으로는 이 타입의 값을 만들 수 없으므로, 받는 쪽은 다시 검사하지 않아도 된다.

```salus
module vitals;

type HeartRate = u16 in 0..=350;            // 장치가 낼 수 있는 값의 범위
type SpO2 = f32[%] in 0.0..=100.0;

const RESTING: HeartRate = HeartRate::of(60);   // 상수는 컴파일할 때 범위를 검사한다

fn describe(raw: u16) -> str {
    match HeartRate::new(raw) {             // 실행 중의 값은 Result로 받는다
        Ok(rate) => f"rate {rate}",
        Err(_) => "rejected",
    }
}

fn main() {
    io::println(RESTING);
    io::println(describe(72));
    io::println(describe(400));
    match SpO2::new(99.0[%]) {
        Ok(value) => io::println(value),
        Err(_) => io::println("rejected"),
    }
}
```

```text
60
rate 72
rejected
99 %
```

- `HeartRate::new(값)`은 `Result<HeartRate>`를 돌려준다. 범위 밖이면 `Err`다.
- `SpO2::from_str("98.5")`는 선언한 단위의 십진수를 읽는다. `f32`에서는 형식 오류, 오버플로, 0이 아닌 값이 반올림으로 0이 되는 경우(`-1e-50` 등)에 `ParseError::InvalidScalar`를 돌려준다. 부호가 있는 0과 표현 가능한 비정규 수는 허용한다. 반올림한 값이 범위를 벗어나면 `ParseError::OutOfRange`다.
- `HeartRate::of(값)`은 상수 자리에서 쓰고, 범위 밖이면 컴파일되지 않는다(`E_TYPE`, ``constant is outside `HeartRate` range 0..=350``).
- `0..=350`은 350을 포함하고 `0..350`은 제외한다.
- 기반 타입은 정수(`u8`·`u16`·`u32`·`i32`·`i64`)와 `f32`, `f32[단위]`다. 단위가 있으면 `SpO2::new(99.0[%])`처럼 단위를 붙인 값을 준다. NaN은 거부한다.
- 범위가 같아도 이름이 다르면 다른 타입이다. 기반 타입의 값을 그대로 넘길 수 없다.

범위는 **장치가 낼 수 있는 값**으로 정한다. 임상 정상 범위로 좁히면 실제로 위급한 측정값을 버리게 된다.

## 코드 체계

검사 코드와 진단 코드는 체계마다 다른 타입이다. LOINC 코드를 받는 함수에 SNOMED CT 코드를 넘길 수 없다.

```salus
module codes;

const GLUCOSE: Code<Loinc> = loinc!("2345-7");

fn is_glucose(code: Code<Loinc>) -> bool {
    code == GLUCOSE
}

fn main() {
    let infarction = snomed!("22298006");           // Code<Snomed>
    let diagnosis = kcd!("I21.9", edition: 9);      // Code<Kcd<9>>
    io::println(is_glucose(loinc!("2345-7")));
    io::println(GLUCOSE);
    io::println(infarction);
    io::println(diagnosis);
}
```

```text
true
2345-7
22298006
I21.9
```

| 리터럴 | 타입 | 컴파일할 때 검사하는 것 |
|---|---|---|
| `loinc!("2345-7")` | `Code<Loinc>` | 숫자 본체, 하이픈, Mod 10 체크 숫자 |
| `snomed!("22298006")` | `Code<Snomed>` | 선행 0이 없는 6~18자리, Verhoeff 체크 숫자, 개념 식별자 파티션(`00`, `10`) |
| `kcd!("I21.9", edition: 9)` | `Code<Kcd<9>>` | 대문자 한 자 + 숫자 두 자리, 점 뒤 숫자 1~3자리. 8판(`edition: 8`)은 다른 타입 `Code<Kcd<8>>`이다 |

```salus
module codes_mixed;

fn order(test: Code<Loinc>) -> bool { true }

fn main() {
    io::println(order(snomed!("22298006"))); // expect-error: E_TYPE
}
```

- 코드 값은 복사되고, 같은 타입끼리 `==`·`!=`로 비교한다. 상수, 함수 인자와 반환에 쓸 수 있다.
- 일반 문자열은 코드 인자에 넘길 수 없다. 체크 숫자가 틀린 리터럴(`loinc!("2345-8")`)은 `E_TYPE`이다.
- 검사하는 것은 **철자**까지다. 그 코드가 용어집에 실제로 등재되어 있는지, 현재 릴리스에서 유효한지는 확인하지 않는다.

[LOINC Mod 10 규칙](https://loinc.org/kb/users-guide/calculating-mod-10-check-digits) · [SNOMED CT 식별자 명세](https://docs.snomed.org/snomed-ct-specifications/snomed-ct-release-file-specification/snomed-ct-identifiers) · [통계청 KCD 제9차 개정 자료](https://kostat.go.kr/boardDownload.es?bid=246&list_no=437418&seq=1#page=4) · [원문 시험](../prereg/p1a-doc-typecheck.ko.md#loinc-리터럴과-명목-코드)

## 보호 값(PHI)

`Phi::new(값)`으로 감싼 값은 출력·로그·문자열 보간에 넣을 수 없다.

![PHI 정보 흐름 및 소유권 소멸 생명주기](../images/diagrams/phi-ownership-flow.ko.svg)

```salus
module audit;

fn main() {
    let id = Phi::new("SYNTHETIC-ID");
    log::info("accepted");          // 보호 값이 없는 메시지는 괜찮다
    log::info(f"patient {id}"); // expect-error: E_PHI
}
```

- `io::println(id)`, `log::info(f"… {id}")`, 보호 값을 일반 문자열 함수에 넘기기, 문자열 패턴과 맞춰 보기는 모두 `E_PHI`다.
- 함수의 `&PatientId` 인자에 이름 있는 식별자를 `&id`로 빌려줄 수 있다. 비동기 함수이면 `lookup(&id).await`처럼 부른 자리에서 기다린다. 이미 빌린 인자를 다른 함수의 `&PatientId`에 전달할 때는 `id`만 쓴다. 빌린 인자를 값 인자로 전달하거나 반환·저장하면 `E_BORROW`다.
- 디버거와 REPL은 문자열과 보호 값을 `<masked>`로 가려 보여 준다.
- 설계의 `reveal`(열람하면 감사 기록이 남는 통로)은 아직 구현하지 않았다. 지금은 보호 값을 만들고 흐름을 막는 것까지다.
- 막는 대상은 실수로 인한 명시적 흐름이다. 의도적인 유출을 막는 보안 장치는 아니다.

## 소유권과 이동

구조체 값은 한 번에 한 이름만 소유한다. 다른 함수에 넘기거나 다른 이름에 대입하면 소유권이 **이동**하고, 원래 이름은 더 쓸 수 없다. 소유자가 범위를 벗어나면 소멸자 `~타입()`이 한 번 실행된다.

```salus
module guards;

struct Guard {
    label: str;
    ~Guard() { trace::audit(self.label); }      // 소유자의 수명이 끝날 때 실행된다
}

fn hand_off(guard: Guard) -> Guard { guard }    // 받은 소유권을 그대로 돌려준다

fn main() {
    let first = Guard { label: "first" };
    {
        let second = Guard { label: "second" };
        let owner = hand_off(first);            // first에서 owner로 이동한다
        io::println(owner.label);
    }                                           // 만든 역순으로 owner, second를 해제한다
    io::println("done");
}
```

```text
first
audit:first
audit:second
done
```

이동한 뒤에 원래 이름을 쓰면 `E_MOVE`다.

```salus
module moved;

struct Guard {
    label: str;
    ~Guard() { trace::audit(self.label); }
}

fn consume(guard: Guard) {
    io::println(guard.label);
}

fn main() {
    let guard = Guard { label: "line" };
    consume(guard);
    io::println(guard.label); // expect-error: E_MOVE
}
```

- 숫자, `bool`, 단위 수량, `str` 같은 값은 복사되므로 이동 규칙이 없다.
- 반복문 안에서 같은 값을 매번 넘기면 `loop may move … more than once`로 거부한다.
- 패닉으로 중단될 때도 살아 있는 값의 소멸자를 역순으로 실행한다. 소멸자 안에서 다시 패닉이 나면(이중 패닉) 프로세스는 그 자리에서 멈추므로, 소멸자에는 실패할 수 있는 연산을 두지 않는다. [예제](../../examples/cleanup_panic.sal)

## 빌려주기

소유권을 넘기지 않고 읽기만 허락하려면 `&`로 빌려준다.

```salus
module borrow;

struct Series {
    id: i32;
    slices: i32;

    fn is_empty(&self) -> bool { self.slices == 0 }
}

fn describe(series: &Series) -> str {           // 읽기만 하므로 소유권은 호출자에게 남는다
    if series.is_empty() { "empty" } else { "ready" }
}

fn shout(text: &str) -> i32 { text::byte_len(text) }

fn main() {
    let series = Series { id: 7, slices: 12 };
    io::println(describe(&series));
    io::println(series.id);                     // 빌려준 뒤에도 계속 쓸 수 있다

    let name = String::from("체온");            // 소유하는 문자열
    io::println(shout(&name));
}
```

```text
ready
7
6
```

빌린 참조가 소유자보다 오래 남으면 `E_LIFETIME`, 빌려준 동안 소유자를 옮기거나 바꾸면 `E_BORROW`다.

`name.clone()`은 소유한 `String`을 읽어 별도로 소유하는 값을 만든다. 원본과 복제본은 각각 옮길 수 있다. `let saved: String = view.into();`는 빌린 문자열에서 같은 방식으로 소유 값을 얻는다. `.into()`에 필요한 기대 타입 `String`은 변수 주석, 반환, 함수 인자, 그리고 `String?`의 `??` 기본값 자리에서 정해진다.

```salus
module dangling;

fn pick() -> &str {
    let local = String::from("temp");
    &local // expect-error: E_LIFETIME
}

fn main() {
    io::println(pick());
}
```

```salus
module busy;

fn main() {
    let owner = String::from("abc");
    let view = &owner;
    let moved = owner; // expect-error: E_BORROW
    io::println(view);
}
```

현재 대여 검사는 1차 범위다. 동기 함수의 공유 대여, 지역 `String`의 대여, `Vec`의 공유 순회와 동기 `&mut self` 메서드를 다룬다. 가변 수신자는 인자를 계산할 때부터 호출이 끝날 때까지 배타적으로 빌린다. 겹치는 필드를 인자 계산에서 읽거나 바꾸면 `E_BORROW`다. 먼저 필요한 값을 지역 변수로 읽은 뒤 메서드를 호출한다.

가변 수신자는 `self`의 필드에 새 값을 넣을 수 있다. 소유 필드를 교체하면 새 값을 설치한 뒤 이전 값을 해제한다. 이전 값의 소멸자가 패닉해도 상위 값은 새 필드로 정리된다. 일반 구조체 `&mut` 참조, 참조 저장과 태스크 전달은 후속 범위다.

값 수신자 `self`는 함수의 소유 매개변수처럼 정리한다. 메서드가 값을 돌려주면 호출자가 이어서 소유한다. 호출자는 뒤 인자보다 먼저 수신자를 이동한다. 뒤 인자의 계산이나 비동기 호출이 패닉 또는 취소로 끝나면 이동한 값도 정리한다. 소멸자가 있는 구조체의 소유 필드는 값 수신자 메서드에서도 부분 이동할 수 없다.

직접 기다리는 비동기 `&self` 메서드는 뒤 인자를 계산하는 때부터 반환·취소까지 수신자를 공유로 빌린다. 뒤 인자의 계산이 잠시 멈출 수 있으며, 그동안 겹치는 필드의 변경이나 이동은 계속 금지된다. 배열 원소가 수신자이면 그 배열 경로를 빌리고, 다른 구조체 필드는 계속 쓸 수 있다. 메서드는 공유 수신자를 읽고 다른 공유 메서드에 다시 빌려줄 수 있다. 임시 수신자는 호출자에서 정리한다. 퓨처는 보관·반환하거나 별도 태스크로 넘길 수 없다.

비동기 함수의 공유 구조체 매개변수(`async fn fetch(client: &Client, n: i32)`)와 `&PatientId` 매개변수도 같은 규칙을 따른다. `fetch(&client, n).await`처럼 부른 자리에서 기다리면 되고, 뒤 인자의 계산이 잠시 멈추는 동안에도 `client`를 옮기거나 바꿀 수 없다. 이미 빌린 매개변수는 `fetch(client, 1).await`처럼 이름만 써서 다시 빌려준다. `&Vec<T>`·`&Arc<T>` 매개변수와 `&self` 수신자에 공유 매개변수를 더한 비동기 메서드(`a.compare(&b, later().await).await`)도 같다. 빌린 `Vec`은 기다리는 동안 원소를 옮기지 않고, 빌린 `Arc`는 참조 수를 바꾸지 않는다. 이런 호출의 퓨처를 이름에 묶거나 반환하거나 `let _ =`로 버리면 `E_TYPE`, `s.spawn(…)`으로 자식 태스크에 넘기면 `E_BORROW`다. 태스크로 넘기는 대여는 대여 검사 2차의 범위다. [로드맵 8.5](../08-roadmap.ko.md#85-p1a의-핵심-난제-대여-검사기)

## 소유하는 컬렉션 Vec

```salus
module batch;

struct Sample {
    label: str;
    ~Sample() { trace::audit(self.label); }
}

fn main() {
    var samples = Vec::<Sample>::new();
    samples.push(Sample { label: "a" });
    samples.push(Sample { label: "b" });
    samples.push(Sample { label: "c" });
    io::println(samples.len());
    for sample in &samples {
        io::println(sample.label);
    }
    samples.remove(1);
    samples.retain(|sample| sample.label == "a");
    io::println(samples.len());
}
```

```text
3
a
b
c
audit:b
audit:c
1
audit:a
```

`push`, `remove`, `retain`은 `var`로 선언한 컬렉션이나 그 필드에 쓸 수 있다. `for sample in &samples`는 원소의 소유권을 컬렉션에 두고 앞에서부터 읽는다. 복사할 수 없는 원소는 반복 본문에서 빌려 쓴다. 순회가 끝나면 변경할 수 있다. 첨자 `samples[i]`도 원소를 빌려 읽는다. `samples[i].label`처럼 그 자리에서 쓰는 것은 되지만, `let s = samples[i];`처럼 이동 전용 원소를 꺼내면 `E_MOVE`이고 꺼내려면 `remove(i)`를 쓴다. 첨자식을 계산하는 동안 같은 컬렉션을 바꾸면 `E_MOVE`, 공유 순회 중에 바꾸면 `E_BORROW`다.

`remove(index)`는 0부터 시작하는 `i32` 첨자에 놓인 원소를 반환한다. 나머지 원소의 순서는 유지된다. 범위 밖 첨자는 `E_RUNTIME`이다. 위 예제처럼 반환값을 쓰지 않으면 꺼낸 원소가 문장 끝에 소멸한다. 컬렉션이 해제될 때는 남은 원소가 역순으로 소멸한다.

`retain`은 동기 비캡처 클로저를 원소마다 앞에서부터 한 번씩 호출한다. 복사할 수 없는 원소는 클로저 안에서 빌려 쓴다. `true`인 원소는 기존 순서대로 남고, `false`인 원소는 그 자리에서 소멸한다. 클로저나 소멸자가 패닉하면 남은 원소는 기존 패닉 정리 규칙을 따른다.

## 실패를 값으로: Result와 ?

Salus에는 예외가 없다. 실패할 수 있는 함수는 `Result<T, E>`를 돌려주고, 호출자는 `match`로 나누거나 `?`로 위로 넘긴다. `Result<T>`는 기본 오류 타입 `Error`를 쓴다.

```salus
module narrow;

enum CountError { OutOfRange(i32) }

fn to_byte(value: i32) -> Result<u8, CountError> {
    match u8::try_from(value) {
        Ok(byte) => Ok(byte),
        Err(_) => Err(CountError::OutOfRange(value)),
    }
}

fn print_byte(value: i32) -> Result<void, CountError> {
    let byte = to_byte(value)?;                // 실패면 같은 CountError를 그대로 돌려준다
    io::println(byte);
}

fn report(value: i32) {
    match print_byte(value) {
        Ok(()) => {},
        Err(CountError::OutOfRange(_)) => io::println("out of range"),
    }
}

fn main() {
    report(200);
    report(300);
}
```

```text
200
out of range
```

- `Result`를 내는 식을 단독 문장으로 쓰면 `E_TYPE`(`unused Result`)이다. 이름에 묶어 두고 한 번도 읽지 않는 것(`let saved = store();`)도 버린 것이어서 `E_TYPE`(``unused Result bound to `saved` ``)이다. `_saved`처럼 밑줄로 시작하는 이름도 마찬가지다. 일부러 버리려면 정확히 `let _ = …;`으로 적는다. `var _ = …;`이나 `let _ | _ = …;` 같은 다른 철자는 받지 않는다. `var`에 담은 `Result`를 다시 대입할 때는 지금 값을 모든 경로에서 먼저 읽어야 한다. 한 갈래에서만 처리했거나 반복문의 앞 바퀴가 넣은 값을 읽지 않고 덮어쓰면 그 대입에서 ``unused Result in `pending` is overwritten``이고, 마지막으로 대입한 값을 그 `var`를 선언한 스코프의 끝까지(`return`·`break`·`continue`로 떠나기 전까지 포함) 읽지 않으면 ``unused Result assigned to `pending` ``이다(둘 다 `E_TYPE`). 오른쪽에서 앞 값을 읽는 `pending = retry(pending);`은 읽은 뒤에 덮어쓰는 것이다. 검사하는 것은 `Result` 전체를 버리는 경우까지다. 튜플이나 구조체 안에 든 `Result`, 그리고 읽기는 했지만 실패를 처리하지 않은 경우는 잡지 못한다. `?` 전파나 패닉으로 함수를 떠나는 경로는 실패를 보고하며 끝나므로 다시 대입한 값을 읽지 않아도 거부하지 않는다. 바깥 `var`는 일반 클로저가 캡처할 수 없고, `move` 클로저로 옮기면 읽은 것으로 치므로 그 클로저를 부르지 않으면 실패가 사라질 수 있다. 소유 퓨처도 같은 표기로 폐기한다. `let _ = g(args);`로 대여 없는 비동기 함수를 폐기하면 인자만 평가하고 함수 본문은 실행하지 않는다. 동기 `Result` 함수는 실행해서 얻은 결과를 버린다. [폐기 검수](../../spec/p0-hazards.ko.md#검증-id-읽기)
- `?`는 오류 타입이 같은 `Result`를 돌려주는 함수 안에서 쓴다. 성공 타입은 달라도 된다. 다른 오류 타입으로 바꿀 때는 예제처럼 `match`로 변환한다.
- 기대 타입이 `Result`인 반환식·타입 주석·함수 인자에서는 `Ok(value)`와 `Err(error)`로 값을 만든다. 같은 이름의 함수·클로저·가져온 함수가 있으면 그 이름을 먼저 해석한다. `Result::Ok(…)`와 `Result::Err(…)`는 `Result`가 내장 이름공간을 가리킬 때 내장 생성자를 뜻한다. `Result`라는 모듈 별칭이나 같은 이름의 타입이 있으면 일반 한정 이름 규칙을 따른다.
- 오류에는 선언한 구조체·열거형을 쓸 수 있다. `Err(error)`에 소유 값을 넣으면 결과가 소유권을 받는다.
- `match`, `if let`, `while let`, `let … else`에서는 대상의 `Result` 타입에 맞춰 `Ok(value)`와 `Err(error)`를 분해한다. 괄호를 붙이지 않은 `Ok`나 `Err`는 일반 바인딩을 받는 자리에서 이름을 바인딩한다. 다른 열거형의 변형은 `Type::Variant`로 적는다.
- `Result<void, E>`의 성공은 `Ok(())` 또는 `Ok()`로 만들고, `Ok(())`, `Ok()`, `Result::Ok`로 분해한다. `()`는 `void` 식이며, 성공 값 안에 저장할 페이로드가 없다.
- 성공에는 스칼라, 구조체, 열거형 등 값 타입을 쓸 수 있다. `Result<void, E>`가 정상적으로 끝나면 `Result::Ok`를 돌려준다. `Result<_>`는 기본 `Error`를 두고 성공 타입을 추론한다.

## 값이 있을 수도 있을 때

Salus에는 null이 없다. 값이 없을 수 있으면 타입에 `?`를 붙여 드러내고, 쓰는 쪽이 없는 경우를 처리해야 한다.

```salus
module lookup;

struct Bed {
    ward: str;
    number: i32;
}

fn find(code: str) -> Bed? {
    match code {
        "A1" => Some(Bed { ward: "A", number: 1 }),
        _ => None,
    }
}

fn number_of(code: str) -> i32 {
    find(code)?.number ?? 0
}

fn main() {
    io::println(number_of("A1"));
    io::println(number_of("Z9"));
    if let Some(bed) = find("A1") {
        io::println(bed.ward);
    }
    let Some(bed) = find("Z9") else {
        io::println("no bed");
        return;
    };
    io::println(bed.ward);
}
```

```text
1
0
A
no bed
```

| 표기 | 뜻 |
|---|---|
| `Bed?` | `Option<Bed>`와 같은 타입 |
| `Some(값)`, `None` | 값이 있음, 없음 |
| `a ?? b` | `a`가 `Some`이면 그 값, `None`이면 `b`. `b`는 필요할 때만 계산한다 |
| `a?.field` | `a`가 `None`이면 뒤따르는 접근·호출·첨자를 모두 건너뛰고 `None` |
| `if let Some(x) = a`, `let Some(x) = a else { … }` | 값이 있을 때만 꺼낸다 |

자세한 규칙은 다음과 같다.

`Option<T>`와 `T?`는 같은 타입이다. `Some(value)`는 값을 담는다. `None`은 반환 타입이나 변수 주석처럼 `Option` 타입을 정할 문맥이 필요하다. `let label: String? = Some(String::from("ready"));`처럼 소유 값도 넣을 수 있다. `let Some(text) = label else { return; };`는 성공하면 `text`로 값을 옮긴다. `match label { Some(text) => …, None => … }`처럼 두 변형을 모두 처리할 수 있다. `if let None` 등은 대상이 `Option`일 때 빈 변형과 일치하고, 다른 타입에서 기존 이름 바인딩으로 쓰인다.

`option ?? fallback`은 왼쪽의 `Option<T>`를 한 번 읽고, `Some`이면 안의 값을 꺼낸다. `None`일 때만 오른쪽의 `T` 값을 계산한다. `a ?? b ?? c`는 `a ?? (b ?? c)`로 묶이며, `opt ?? 0 > 5`는 `(opt ?? 0) > 5`다. 중첩 선택 타입의 `Some(None)`은 바깥 값이 있으므로 안쪽 `None`을 그대로 돌려준다.

`Result<String?>`를 돌려주는 함수는 `Ok(Some(text))`, `Ok(None)`, `Err(error)`를 구별한다. `lookup()? ?? "default".into()`에서 `?`는 `Err`를 먼저 전파하고 `??`는 성공한 선택 값에 적용된다. 타입 자리의 `T??`는 중첩 선택 타입을 뜻한다.

`packet?.payload.values[index()]`는 `packet`이 `None`이면 이어지는 후위 연산 전부를 건너뛴다. `Some`이면 실제 페이로드에서 이어서 계산한다. `packet?.payload?.values[index()]`에서 중간의 `None`도 남은 첨자와 인자 계산을 건너뛴다. 괄호는 체인을 끝내며, 평범한 마지막 접근의 결과가 이미 선택 값이면 한 겹 더 감싼다. `Result`에 붙인 `?.`는 `Err`를 전파하고 `Ok` 페이로드에서 후위 연산을 이어간다. `Option` 체인의 결과에는 저장 가능한 값이 필요하다.

페이로드가 기존 동등성 비교를 지원하면 `Option`도 `==`와 `!=`를 쓸 수 있다. 두 `None`은 같고, 두 `Some`은 페이로드를 비교한다. 두 피연산자의 소유권을 유지한다. [옵셔널 체인 실행 검증](../../tests/run/p0-optional-chain.sal)

## 패닉: 계속할 수 없는 오류

프로그램의 버그로 볼 수 있는 상황은 값으로 돌려주지 않고 **패닉**으로 멈춘다. 종료 코드는 1이고 진단은 `E_RUNTIME`이다.

| 상황 | 진단 위치 |
|---|---|
| `i32` 오버플로, 0으로 나누기(`/`·`%`) | 그 연산자 |
| 실수를 0으로 나누기, 결과가 무한대나 NaN인 실수 사칙연산 | 그 연산자 |
| 배열·`Vec` 첨자가 범위 밖 | 여는 대괄호 |
| `assert(조건)`이 거짓 | `assert` |
| `pre`/`post` 계약 위반 | 그 계약 줄 |

패닉이 나면 살아 있는 값의 소멸자를 역순으로 실행한 뒤 종료한다. 세 실행기가 같은 위치와 같은 정리 순서를 내는지는 `salus test --engines=both`로 확인할 수 있다.

## 정리: 무엇을 언제 잡나

| 실수 | 잡는 시점 | 진단 |
|---|---|---|
| 단위·차원 불일치, 암묵 환산, 손실 있는 정수 환산, 금지 약어 `cc` | `check` | `E_UNIT` |
| 좌표계 혼용 | `check` | `E_SPACE` |
| 보호 값의 출력·로그 | `check` | `E_PHI` |
| 이동한 값 다시 쓰기 | `check` | `E_MOVE` |
| 소유자보다 오래 남는 참조 | `check` | `E_LIFETIME` |
| 빌려준 동안의 이동·변경 | `check` | `E_BORROW` |
| 처리하지 않은 `match` 경우 | `check` | `E_MATCH` |
| 무시된 `Result`, 타입 불일치, 범위 밖 리터럴 | `check` | `E_TYPE` |
| 코드 체계 혼용, 체크 숫자가 틀린 코드, 범위 타입의 범위 밖 상수 | `check` | `E_TYPE` |
| 범위 타입의 범위 밖 입력 | 실행 중 | `Result`의 `Err`(값으로 처리) |
| 오버플로, 0 나눗셈, 범위 밖 첨자, 계약 위반 | 실행 중 | `E_RUNTIME` |

이 표는 시제품이 구현한 범위에서의 동작이다. 언어 전체에 대한 보장(예: "safe 코드에는 정의되지 않은 동작이 없다")은 아직 **설계 목표**이며, 항목별 조건과 검증 상태는 [보장 명세표(Claim Ledger)](../../spec/claims.ko.md)에 있다.
