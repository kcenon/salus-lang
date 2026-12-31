# 안전을 위한 타입

> **언어**: [English](safety.md) | **한국어**

Salus가 다른 언어와 가장 크게 구별되는 지점입니다. 단위가 다른 값을 섞거나, 좌표계를 혼동하거나, 환자 식별자를 로그에 출력하거나, 이미 소유권을 넘긴 자원을 다시 사용하는 실수를 **실행하기 전에** `check` 단계에서 거부합니다. 이 문서는 프로토타입이 현재 실제로 검사하는 범위만 다룹니다. 단위, 좌표계, 범위 타입, 코드 체계, PHI 보호 값(`Phi<T>`), 소유권과 borrow, `Result`와 옵셔널(`T?`), 패닉 순서로 살펴봅니다. 전체 설계 명세는 [03-safety](../03-safety.ko.md)에 있습니다.

이 문서에서 오류가 발생하는 예제에는 해당 줄에 `// expect-error: 코드` 주석을 달아 두었으며, 프로토타입을 통해 실제로 해당 줄에서 그 진단이 출력됨을 확인했습니다.

![Salus 안전성 모델 5중 방어 계층](../images/diagrams/safety-defense-layers.ko.svg)

## 단위가 있는 수량

숫자 뒤에 `[단위]`를 붙이면 물리 수량이 되며, 타입은 `f64[mg]`처럼 표기합니다.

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

규칙은 세 가지입니다.

1. **차원이 다르면 더하거나 비교하거나 대입할 수 없습니다.** `5[mg] + 2[mL]`은 `E_UNIT` 오류를 발생시킵니다.
2. **차원이 같더라도 배율이 다르면 암묵적으로 환산하지 않습니다.** `250[mg] + 0.75[g]` 역시 `E_UNIT`입니다. 어느 쪽 단위로 맞출지 `as f64[mg]`처럼 명시적으로 지정해야 합니다.
3. **곱셈과 나눗셈은 단위를 조합합니다.** `500[mL] / 4[h]`의 타입은 `f64[mL/h]`입니다. 지수 표기도 지원하므로 `kg/m2`는 `kg/m/m`과 같고 `s-1`은 `1/s`를 뜻합니다.

```salus
module mixed;

fn main() {
    let dose = 5[mg];
    let volume = 2[mL];
    io::println(dose + volume); // expect-error: E_UNIT
}
```

지원하는 단위는 다음과 같습니다(UCUM 표기법 기준 — **임상·표준 단위 원자 31종** 및 무차원 `1`, 임상 별칭 `mcg`, `mmHg`, `[hnsf'U]`):

| 종류 | 단위 |
|---|---|
| 질량 | `ug`(별칭(alias) `mcg`), `mg`, `g`, `kg` |
| 길이·부피 | `mm`, `cm`, `m`, `mL`, `L` |
| 시간 | `ns`, `ms`, `s`, `min`, `h` |
| 압력 | `mm[Hg]`(별칭(alias) `mmHg`) |
| 온도 | `K`, `Cel`, `[degF]`, `[degR]` |
| 흡수선량 | `mGy`, `Gy` |
| 등가선량 | `uSv`, `mSv`, `Sv` |
| 방사능 | `Bq`, `kBq`, `MBq` |
| 주파수 | `Hz`, `kHz` |
| CT 감쇠 계수 | `HU`(별칭(alias) `[hnsf'U]`) |
| 비율·무차원 | `%` (무차원 스칼라 `1`) |

`mcg`는 `ug`로(`250[mcg]`는 `250 ug`로 출력), `mmHg`는 `mm[Hg]`로, `[hnsf'U]`는 `HU`로 정규화됩니다. ISMP가 오독 위험 때문에 사용을 금지한 약어(`cc`/`CC` -> `mL` 제안, `U`/`u`, `IU`/`Iu`/`iu`)는 `check` 단계에서 `E_UNIT` 오류로 거부됩니다.

### 정수 수량과 Duration

수량의 기반 타입으로는 `f64` 외에도 `f32`, `i32`, `i64`를 사용할 수 있습니다. 정수 수량은 반올림 오차가 개입하면 안 되는 시간이나 횟수를 다룰 때 사용합니다.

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

- 정수 수량의 `as` 환산은 **정확한 정수 배율 곱셈이 가능한 방향**만 허용합니다. 초를 밀리초로 바꾸는 것은 가능하지만, 반대 방향은 나머지가 손실될 수 있어 `E_UNIT` 오류가 발생합니다. 곱셈 도중 오버플로가 발생하면 런타임에 실행이 중단됩니다.
- `Duration`은 `i64[ns]`의 별칭(alias)입니다. `Duration`을 받는 자리에는 `500[ms]`처럼 손실 없이 나노초로 변환되는 정수 리터럴을 바로 전달할 수 있습니다.
- 실수 초 단위 값으로 `Duration`을 생성할 때는 `Duration::from_secs_f64(0.5, round: Nearest)`처럼 반올림 방식을 명시해야 합니다.
- `i32` 수량은 같은 단위끼리의 덧셈·뺄셈을, `i64` 수량은 같은 단위끼리의 비교와 환산을 지원합니다.
- `f32` 수량(`let p: f32[%] = 98.5[%];`)은 소스 리터럴을 단정밀도(binary32)로 직접 반올림합니다. `f32`와 `f64` 값은 암묵적으로 섞어 쓸 수 없습니다.

```salus
module lossy;

fn main() {
    let elapsed: i32[ms] = 1500[ms];
    io::println(elapsed as i32[s]); // expect-error: E_UNIT
}
```

[정수 환산과 오버플로 시험](../prereg/p1a-doc-typecheck.ko.md#손실-없는-i32-단위-환산) · [단위 지수와 BMI](../prereg/p1a-doc-typecheck.ko.md#단위-지수와-bmi)

### 절대 눈금 온도(Cel/[degF])와 온도 차(K)

섭씨(`Cel`)와 화씨(`[degF]`)는 온도 눈금 위의 **절대 위치(절대 눈금 온도)**를 나타내고, 켈빈(`K`)은 여기에서 **온도 차(차이)**를 나타냅니다. 절대 눈금 온도끼리는 더할 수 없으며, 두 절대 눈금 온도를 빼면 온도 차(`K`)가 됩니다.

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

`start + start`처럼 두 절대 눈금 온도를 더하면 `E_UNIT` 오류가 발생합니다.

## 좌표계

`Point3<Lps>`와 `Point3<Ras>`는 서로 다른 타입입니다. 좌표계가 다른 두 점 사이의 거리를 계산하려면 먼저 좌표 변환을 명시해야 합니다. 이는 의료 영상에서 좌우가 뒤바뀌는 사고를 방지하기 위함입니다.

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

변환을 생략하고 `lps.distance(ras)`라고 작성하면 `E_SPACE` 오류가 발생합니다. 이 검사는 코드 수준에서 좌표계를 혼용하는 실수를 방지하지만, 영상 헤더 자체의 값이 잘못되었거나 화면 표시 단계에서 좌우가 뒤집히는 경우까지 막아주지는 못합니다.

## 범위를 가진 타입

`type 이름 = 기반타입 in 범위;` 선언은 값이 해당 범위 안에 있음을 타입 수준에서 보장합니다. 범위 밖의 값으로는 이 타입의 인스턴스를 생성할 수 없으므로, 값을 전달받는 쪽에서는 범위를 다시 검증할 필요가 없습니다.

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

- `HeartRate::new(값)`은 `Result<HeartRate>`를 반환하며, 범위 밖의 입력이면 `Err`를 돌려줍니다.
- `SpO2::from_str("98.5")`는 선언한 단위의 십진 문자열을 파싱합니다. `f32` 기반에서는 형식 오류, 오버플로, 그리고 0이 아닌 값이 반올림으로 0이 되는 경우(`-1e-50` 등)에 `ParseError::InvalidScalar`를 반환합니다. 부호가 있는 0과 표현 가능한 비정규 수(subnormal)는 유효한 스칼라로 허용합니다. 반올림된 값이 지정 범위를 벗어나면 `ParseError::OutOfRange`를 반환합니다.
- `HeartRate::of(값)`은 상수 위치에서 사용하며, 범위 밖이면 컴파일되지 않습니다(`E_TYPE`, ``constant is outside `HeartRate` range 0..=350``).
- `0..=350`은 상한 350을 포함하고, `0..350`은 350을 제외합니다.
- 기반 타입으로는 정수(`i8`, `i16`, `u8`, `u16`, `u32`, `i32`, `i64`)와 `f32`, `f32[단위]`를 지원합니다. 단위가 있는 경우 `SpO2::new(99.0[%])`처럼 해당 단위를 붙인 값을 전달해야 합니다. `NaN`은 거부합니다.
- 범위가 같더라도 타입 이름이 다르면 서로 다른 nominal 범위 타입입니다. 기반 타입의 값을 생성자 없이 그대로 넘길 수 없습니다.

범위는 **장치가 물리적으로 생성할 수 있는 한계 값**으로 설정해야 합니다. 임상 정상 범위로 좁게 잡으면 실제로 위급한 환자의 측정값을 버리게 됩니다.

## 코드 체계

검사 코드와 진단 코드는 체계별로 서로 다른 타입으로 구분됩니다. LOINC 코드를 받는 함수에 SNOMED CT 코드를 전달할 수 없습니다.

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

| 리터럴 | 타입 | 컴파일 타임 검증 항목 |
|---|---|---|
| `loinc!("2345-7")` | `Code<Loinc>` | 숫자 본체, 하이픈, Mod 10 체크 디지트(check digit) |
| `snomed!("22298006")` | `Code<Snomed>` | 선행 `0`이 없는 6~18자리, Verhoeff 체크 디지트(check digit), 개념 식별자 파티션(`00`, `10`) |
| `kcd!("I21.9", edition: 9)` | `Code<Kcd<9>>` | 대문자 1자 + 숫자 2자리, 점 뒤 숫자 1~3자리. 8판(`edition: 8`)은 별도 타입 `Code<Kcd<8>>`입니다 |

```salus
module codes_mixed;

fn order(test: Code<Loinc>) -> bool { true }

fn main() {
    io::println(order(snomed!("22298006"))); // expect-error: E_TYPE
}
```

- 코드 값은 복사(Copy) 가능하며, 같은 타입끼리 `==`와 `!=`로 비교할 수 있습니다. 상수, 함수 매개변수 및 반환 타입으로 사용할 수 있습니다.
- 일반 문자열은 코드 인자에 전달할 수 없습니다. 체크 디지트가 잘못된 리터럴(`loinc!("2345-8")`)은 `E_TYPE` 오류로 거부됩니다.
- 컴파일 타임 검증은 **구문 형식(문법)**까지만 확인합니다. 해당 코드가 실제 용어집에 등재되어 있는지나 현재 릴리스에서 유효한지까지는 확인하지 않습니다.

[LOINC Mod 10 규칙](https://loinc.org/kb/users-guide/calculating-mod-10-check-digits) · [SNOMED CT 식별자 명세](https://docs.snomed.org/snomed-ct-specifications/snomed-ct-release-file-specification/snomed-ct-identifiers) · [통계청 KCD 제9차 개정 자료](https://kostat.go.kr/boardDownload.es?bid=246&list_no=437418&seq=1#page=4) · [원문 시험](../prereg/p1a-doc-typecheck.ko.md#loinc-리터럴과-명목-코드)

## PHI 보호 값(Phi<T>)

`Phi::new(값)`으로 감싼 PHI 보호 값(`Phi<T>`)은 출력, 로그, 문자열 보간에 넣을 수 없습니다.

![PHI 정보 흐름 및 소유권 소멸 생명주기](../images/diagrams/phi-ownership-flow.ko.svg)

```salus
module audit;

fn main() {
    let id = Phi::new("SYNTHETIC-ID");
    log::info("accepted");          // 보호 값이 없는 메시지는 괜찮다
    log::info(f"patient {id}"); // expect-error: E_PHI
}
```

- `io::println(id)`, `log::info(f"… {id}")`, PHI 보호 값을 일반 문자열 함수에 넘기기, 문자열 패턴 매칭은 모두 `E_PHI` 오류를 발생시킵니다.
- 모든 `Phi<T>` 값과 `PatientId`는 이동(move) 규칙이 적용되는 **non-`Copy` 소유 값**입니다. 이미 이동한 값을 다시 사용하거나 `[x; N]` 반복 배열에 넣거나 `Phi<T>`에서 `.reveal()`·`.map()`을 복제 없이 두 번 호출하면 `E_MOVE` 오류가 발생합니다(`PatientId`는 `.reveal()`·`.map()`이 없는 별도의 nominal 타입입니다).
- `Phi<T>`나 `PatientId`를 명시적으로 복제하려면 `.clone()`을 호출하거나 복제 가능한 보호 필드를 포함한 구조체에 `#[derive(Clone)]`을 적용합니다(`[Phi<T>; N]`처럼 non-`Copy` 고정 배열·튜플 필드는 `Clone` 파생을 지원하지 않으므로 원소별 `.clone()`이나 `Vec<Phi<T>>`를 사용하세요). `Phi<T>`의 `.clone()`은 순수해야 하며 비순수 `.clone()` 경로는 `E_PHI`(`[CL-72]`)로 거부됩니다.
- 함수의 `&PatientId` 매개변수에는 이름 있는 식별자를 `&id`로 borrow하여 넘길 수 있습니다. 비동기 함수라면 `lookup(&id).await`처럼 호출 지점에서 바로 `await`해야 합니다. 이미 borrow된 매개변수를 다른 함수의 `&PatientId`에 전달할 때는 `id`만 그대로 넘깁니다. borrow된 매개변수를 값 인자로 전달하거나 반환·저장하면 `E_BORROW` 오류가 발생합니다.
- 디버거와 REPL에서는 문자열과 PHI 보호 값을 `<masked>`로 마스킹해 표시합니다.
- `.reveal(reason)`은 `audit:<reason>` 기록을 남긴 뒤 `Phi<T>`를 해제합니다. 빈 문자열 또는 공백 사유는 문자열 리터럴에 대해 컴파일 시점(`[E_PHI]`), 동적 문자열에 대해 AST·MIR VM·네이티브 런타임(`[E_RUNTIME]`, `[CL-10]`)에서 모두 거부됩니다. **프로토타입 한계(`CL-10`·`CL-43`)**: 언어 수준의 `.reveal()`은 프로세스 감사 스트림에 기록하며(감사 장애 시 차단과 격리 보존은 `salus.clinical.gateway`에서 `시험함`), 힙 고정 이동 전용 `Secret<T>` 소멸 시 0으로 덮어쓰기(zeroization)는 범위 명시 `시험함` 상태입니다(OS 스왑·코어 덤프·`SIGKILL` 한계 명시).
- 이 장치는 실수로 인한 명시적 정보 흐름을 막기 위한 것이며, 악의적이고 의도적인 유출까지 막는 보안 경계는 아닙니다.

```salus
module phi_clone;

fn main() {
    let id = Phi::new("SYNTHETIC-ID");
    let dup = id.clone();
    if id.reveal("primary") == dup.reveal("backup") {
        log::info("cloned");
    }
}
```

```text
audit:primary
audit:backup
cloned
```

## 소유권과 이동

구조체 값은 한 시점에 하나의 바인딩만 소유권을 가집니다. 다른 함수에 인자로 전달하거나 다른 변수에 대입하면 소유권이 **이동(move)**하며, 원래 변수는 더 이상 사용할 수 없습니다. 소유자가 스코프를 벗어날 때 소멸자 `~타입()`이 한 번 실행됩니다.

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

소유권이 이동한 뒤에 원래 변수를 다시 사용하면 `E_MOVE` 오류가 발생합니다.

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

- 숫자, `bool`, `char`, 단위 수량, `str` 같은 값은 복사되므로 이동 규칙이 적용되지 않지만, 모든 `Phi<T>` 값과 `PatientId`는 non-`Copy` 소유 값으로 `.clone()` 없이는 이동합니다.
- 루프 안에서 같은 값을 반복마다 이동시키면 `loop may move … more than once` 오류로 거부됩니다.
- 패닉으로 실행이 중단될 때도 살아 있는 값의 소멸자가 역순으로 실행됩니다. 소멸자 안에서 다시 패닉이 발생하면(이중 패닉) 프로세스가 즉시 강제 종료되므로, 소멸자 내부에는 실패할 수 있는 연산을 두지 않아야 합니다. [예제](../../examples/cleanup_panic.sal)

## 참조와 borrow

소유권을 이전하지 않고 읽기 전용으로만 접근하려면 `&`를 사용해 **borrow(참조 빌림)**합니다.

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

borrow된 참조가 소유자보다 오래 살아남으면 `E_LIFETIME` 오류가 발생하며, borrow가 유지되는 동안 소유자를 이동하거나 변경하면 `E_BORROW` 오류가 발생합니다.

`name.clone()`은 소유한 `String`을 읽어 별도의 소유권을 갖는 새 복제본을 생성하므로, 원본과 복제본을 각각 독립적으로 이동할 수 있습니다. `let saved: String = view.into();` 역시 borrow된 문자열로부터 같은 방식으로 소유 `String`을 얻습니다. `.into()`에 필요한 기대 타입 `String`은 변수 타입 표기, 반환 타입, 함수 인자 또는 `String?`의 `??` 기본값 위치에서 추론됩니다.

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

현재 borrow checker는 CFG NLL 기반 지역 `&T`/`&mut T`, 동기 및 `async` 호출의 공유 borrow, 지역 `String` borrow, `Vec` 공유 순회, 일반·전달 `&mut T` 구조체 매개변수, 개별 필드 borrow 분할(disjoint field borrow), `[T; N]`/`&mut Vec<T>` 인덱스 접근, 댕글링 없는 `&T` 구조체 반환을 지원합니다(정확한 지원 범위는 아래 표 참조). 가변 리시버(`&mut self`)는 인자를 평가할 때부터 호출이 끝날 때까지 배타적으로 가변 borrow(`&mut T`)됩니다. 따라서 인자 평가 식에서 겹치는 필드를 읽거나 변경하면 `E_BORROW` 오류가 발생하므로, 필요한 값은 먼저 지역 변수로 읽어 둔 뒤 메서드를 호출해야 합니다.

가변 리시버(`&mut self`) 메서드는 `self`의 필드에 새 값을 대입할 수 있습니다. 소유 필드를 교체할 때는 새 값을 먼저 기록한 뒤 이전 값을 해제합니다. 이전 값의 소멸자가 패닉을 일으키더라도 상위 구조체는 새 필드가 들어간 상태로 정상 정리됩니다. 스칼라 `&mut T`(예: `&mut i32`), 구조체 내부 참조 저장, 태스크로의 borrow 전달은 보류된 후속(Phase 2) 범위입니다.

값 리시버(`self`)는 함수의 소유 매개변수와 같은 규칙으로 정리됩니다. 메서드가 값을 반환하면 호출자가 반환값의 소유권을 넘겨받습니다. 호출자는 후행 인자를 평가하기 전에 리시버를 먼저 이동시키며, 후행 인자의 평가나 비동기 호출이 패닉 또는 취소로 끝나더라도 이미 이동한 값은 안전하게 정리됩니다. 소멸자가 있는 구조체의 소유 필드는 값 리시버 메서드 내에서도 부분 이동(partial move)할 수 없습니다.

호출 지점에서 바로 `await`하는 비동기 `&self` 메서드는 후행 인자를 평가하는 시점부터 반환 또는 취소될 때까지 리시버를 공유 borrow(`&T`) 상태로 유지합니다. 후행 인자를 평가하는 도중 실행이 일시 중단될 수 있으며, 그 동안 겹치는 필드를 변경하거나 이동하는 것은 계속 금지됩니다. 배열 원소가 리시버라면 해당 배열 경로가 borrow되며, 다른 구조체 필드는 계속 사용할 수 있습니다. 메서드 내부에서는 공유 리시버를 읽고 다른 공유 메서드에 다시 borrow해 넘길 수 있습니다. 임시 리시버는 호출자 쪽에서 정리합니다. 이 Future를 변수에 저장하거나 반환하거나 별도 태스크로 넘길 수는 없습니다.

비동기 함수의 공유 구조체 매개변수(`async fn fetch(client: &Client, n: i32)`)와 `&PatientId` 매개변수도 같은 규칙을 따릅니다. `fetch(&client, n).await`처럼 호출 지점에서 바로 `await`하면 되며, 후행 인자의 평가가 일시 중단되는 동안에도 `client`를 이동하거나 변경할 수 없습니다. 이미 borrow된 매개변수는 `fetch(client, 1).await`처럼 변수 이름만 써서 다시 borrow합니다. `&Vec<T>`, `&Arc<T>` 매개변수와 `&self` 리시버에 공유 매개변수를 함께 받는 비동기 메서드(`a.compare(&b, later().await).await`)에도 동일한 규칙이 적용됩니다. borrow된 `Vec`은 대기 중 원소를 이동할 수 없고, borrow된 `Arc`는 참조 카운트를 바꿀 수 없습니다. 이러한 호출의 Future를 변수에 바인딩하거나 반환하거나 `let _ =`로 폐기하면 `E_TYPE` 오류가 나고, `s.spawn(…)`으로 자식 태스크에 넘기면 `E_BORROW` 오류가 발생합니다. 태스크로 borrow를 전달하는 기능은 2단계(Phase 2) borrow checker의 범위입니다. [로드맵 8.5](../08-roadmap.ko.md#85-p1a의-핵심-난제-대여-검사기)

### 현재 지원/미지원 borrow 형태

| 형태 | 지원 여부 | 규칙 및 진단 |
|---|---|---|
| 이름 있는 구조체 `&T` / `&mut T` (`&self` / `&mut self` 포함) | **지원** | CFG NLL 지역 borrow, 전달 `&mut T` 매개변수, 개별 필드 borrow 분할(disjoint field borrow), 댕글링 없는 `&T` 구조체 반환(`E_BORROW` / `E_LIFETIME`). |
| 지역 `&str` 및 `&Cell<i32>` | **지원** | 함수 내 공유 문자열 뷰와 `let` / 동기 호출의 `Cell<i32>` 공유 borrow(소유자보다 오래 살면 `E_LIFETIME`). |
| `Vec<T>` 공유 순회 및 `[T; N]` / `&mut Vec<T>` 인덱스(index) 접근 | **지원** | 순회 중 공유 원소 뷰와 제자리 원소 인덱스 접근을 지원하나, 공유 `Vec` 원소에서 가변 공유 핸들(`Channel` / `AtomicI32`) 노출은 거부합니다(`E_BORROW`). |
| 동기 `move \|...\|` 클로저 | **지원** | 소유 값을 명시적 이동(`move`)으로 캡처하는 클로저를 지원합니다. |
| 스칼라 `&mut T` (예: `&mut i32`) | **미지원** | `check`에서 거부합니다(`E_TYPE`: 가변 `&mut` 참조는 이름 있는 구조체 소유자가 필요함). |
| 구조체 내부 참조 필드 | **미지원** | 구조체 필드에 `&T`나 `&mut T`를 저장할 수 없습니다(`E_TYPE` / `E_BORROW`). |
| 슬라이스 (`&[T]`, `&mut [T]`) | **지원** | 배열·`Vec`·하위 슬라이스에 대한 무복사 borrow 뷰(`&a[lo..hi]`, `..=`, 열린 경계, `&a`/`&v`/`&mut a`/`&mut v` 자동 변환); 비-Copy 원소는 제자리 읽기·쓰기(`s[i].field`, `m[i] = x`)를 사용하며, 반환 슬라이스는 매개변수 기원을 추적하고(`E_BORROW`) 가변 슬라이스는 aliasing을 금지합니다(`E_BORROW`). |
| 비-`move` 캡처 클로저 및 태스크 경계 borrow 전달 | **미지원** | `move` 없는 클로저는 외부 변수를 캡처할 수 없으며, `async move`나 `s.spawn(...)`에 `&T` / `&str` borrow를 넘기면 `E_BORROW`로 거부됩니다. |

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

`push`, `remove`, `retain` 메서드는 `var`로 선언한 컬렉션이나 그 가변 필드에 대해 호출할 수 있습니다. `for sample in &samples`는 원소의 소유권을 컬렉션에 유지한 채 앞에서부터 차례로 읽습니다. 복사(Copy)할 수 없는 원소는 루프 본문에서 borrow하여 접근하며, 순회가 끝난 뒤에야 컬렉션을 다시 변경할 수 있습니다. 인덱스(`index`) 접근 `samples[i]` 역시 원소를 borrow하여 읽습니다. `samples[i].label`처럼 제자리에서 참조해 사용하는 것은 허용되지만, `let s = samples[i];`처럼 이동 전용 원소를 꺼내려 하면 `E_MOVE` 오류가 발생합니다(꺼내려면 `remove(i)`를 사용해야 합니다). 인덱스 식을 평가하는 동안 같은 컬렉션을 변경하면 `E_MOVE`, 공유 순회 중에 변경하면 `E_BORROW` 오류가 발생합니다.

`remove(index)`는 0부터 시작하는 `i32` 인덱스에 있는 원소를 꺼내 반환하며, 나머지 원소의 순서는 그대로 유지됩니다. 범위를 벗어난 인덱스를 전달하면 런타임에 `E_RUNTIME`으로 중단됩니다. 위 예제처럼 반환값을 사용하지 않으면 꺼낸 원소는 문장이 끝날 때 소멸합니다. 컬렉션이 해제될 때는 남아 있는 원소들이 역순으로 소멸합니다.

`retain`은 동기 비캡처 클로저를 원소마다 앞에서부터 한 번씩 호출합니다. 복사할 수 없는 원소는 클로저 내부에서 borrow로 전달받습니다. `true`를 반환한 원소는 기존 순서대로 남고, `false`를 반환한 원소는 그 자리에서 즉시 소멸합니다. 클로저나 소멸자 실행 중 패닉이 발생하면 남은 원소는 표준 패닉 정리 규칙에 따라 해제됩니다.

## 실패를 값으로: Result와 ?

Salus에는 예외(exception)가 없습니다. 실패할 수 있는 함수는 `Result<T, E>`를 반환하며, 호출자는 `match`로 분기하거나 `?` 연산자로 오류를 상위로 전파합니다. `Result<T>`는 기본 오류 타입으로 내장 `Error`를 사용합니다.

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

- `Result`를 반환하는 식을 단독 문장으로 쓰면 `E_TYPE`(`unused Result`) 오류가 발생합니다. 변수에 바인딩해 두고 한 번도 읽지 않는 경우(`let saved = store();`)도 폐기한 것으로 간주하여 `E_TYPE`(``unused Result bound to `saved` ``) 오류가 나며, `_saved`처럼 밑줄로 시작하는 이름도 마찬가지입니다. 의도적으로 버리려면 정확히 `let _ = …;` 형식으로 작성해야 합니다. `var _ = …;`이나 `let _ | _ = …;` 같은 다른 표기법은 허용하지 않습니다. `var` 변수에 담은 `Result`를 다시 대입하려면 기존 값을 모든 실행 경로에서 먼저 읽어야 합니다. 한 분기에서만 처리했거나 이전 루프 반복에서 대입한 값을 읽지 않고 덮어쓰면 해당 대입 지점에서 ``unused Result in `pending` is overwritten`` 오류가 발생하며, 마지막으로 대입한 값을 그 `var`를 선언한 스코프의 끝(`return`, `break`, `continue`로 빠져나가는 지점 포함)까지 읽지 않으면 ``unused Result assigned to `pending` `` 오류가 발생합니다(둘 다 `E_TYPE`). 우변에서 기존 값을 읽는 `pending = retry(pending);`은 읽은 뒤에 덮어쓰는 것으로 인정됩니다. 이 검사는 `Result` 전체를 버리는 경우를 잡아내지만, 튜플이나 구조체 내부에 중첩된 `Result`나 값을 읽기만 하고 오류 처리를 하지 않은 경우까지는 걸러내지 못합니다. `?` 전파나 패닉으로 함수를 빠져나가는 경로는 이미 실패를 보고하며 종료되므로 읽지 않은 재대입을 거부하지 않습니다. 외부 `var` 변수는 일반 클로저가 캡처할 수 없고, `move` 클로저로 이동하면 읽은 것으로 처리되므로 그 클로저를 호출하지 않을 경우 실패 정보가 유실될 수 있습니다. owned Future도 동일한 표기법으로 폐기합니다. `let _ = g(args);`로 borrow가 없는 비동기 함수를 폐기하면 인자만 평가하고 함수 본문은 실행하지 않는 반면, 동기 `Result` 함수는 본문을 실행해 얻은 반환값을 버립니다. [폐기 검수](../../spec/p0-hazards.ko.md#검증-id-읽기)
- `?`는 오류 타입이 같은 `Result`를 반환하는 함수 안에서만 사용할 수 있습니다(성공 타입은 달라도 됩니다). 다른 오류 타입으로 변환할 때는 위 예제처럼 `match`를 사용합니다.
- 기대 타입이 `Result`인 반환식, 타입 표기, 함수 인자 위치에서는 `Ok(value)`와 `Err(error)`로 값을 생성합니다. 같은 이름의 함수, 클로저, import한 함수가 스코프에 있으면 그 이름을 먼저 해석합니다. `Result::Ok(…)`와 `Result::Err(…)`는 `Result`가 내장 이름공간을 가리킬 때 내장 생성자를 의미하며, `Result`라는 모듈 별칭(alias)이나 같은 이름의 타입이 있으면 일반 한정 이름 규칙을 따릅니다.
- 오류 타입으로는 사용자 정의 구조체나 열거형을 사용할 수 있습니다. `Err(error)`에 소유 값을 넣으면 반환된 `Result`가 그 소유권을 가져갑니다.
- `match`, `if let`, `while let`, `let … else`에서는 검사 대상의 `Result` 타입에 맞춰 `Ok(value)`와 `Err(error)`를 분해합니다. 괄호 없는 `Ok`나 `Err`는 일반 바인딩이 허용되는 패턴 자리에서 새 변수 이름으로 바인딩됩니다. 다른 열거형의 variant는 반드시 `Type::Variant` 형식으로 적어야 합니다.
- `Result<void, E>`의 성공 값은 `Ok(())` 또는 `Ok()`로 생성하고, `Ok(())`, `Ok()`, `Result::Ok`로 분해합니다. `()`는 `void` 식이므로 성공 값 안에 별도의 페이로드를 저장하지 않습니다.
- 성공 타입에는 스칼라, 구조체, 열거형 등 일반 값 타입을 쓸 수 있습니다. `Result<void, E>` 함수가 정상적으로 끝에 도달하면 암묵적으로 `Result::Ok`를 반환합니다. `Result<_>`는 오류 타입을 기본 `Error`로 두고 성공 타입을 추론합니다.

## 값이 있을 수도 있을 때

Salus에는 `null`이 없습니다. 값이 비어 있을 수 있다면 타입 뒤에 `?`를 붙여 옵셔널(`T?`)임을 드러내야 하며, 사용하는 쪽에서 값이 없는 경우를 반드시 처리해야 합니다.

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

| 표기 | 의미 |
|---|---|
| `Bed?` | `Option<Bed>`와 동일한 타입 |
| `Some(값)`, `None` | 값이 있음 / 값이 없음 |
| `a ?? b` | `a`가 `Some`이면 내부 값, `None`이면 `b`를 반환합니다(`b`는 필요할 때만 평가됩니다) |
| `a?.field` | `a`가 `None`이면 뒤따르는 접근·호출·인덱싱을 모두 건너뛰고 `None`을 반환합니다 |
| `if let Some(x) = a`, `let Some(x) = a else { … }` | 값이 있을 때만 안전하게 꺼냅니다 |

자세한 규칙은 다음과 같습니다.

`Option<T>`와 `T?`는 같은 타입입니다. `Some(value)`는 값을 감싸고, `None`은 반환 타입이나 변수 타입 표기처럼 `Option` 타입을 확정할 수 있는 문맥이 필요합니다. `let label: String? = Some(String::from("ready"));`처럼 소유 값도 담을 수 있습니다. `let Some(text) = label else { return; };`는 매칭에 성공하면 값을 `text`로 이동시킵니다. `match label { Some(text) => …, None => … }`처럼 두 variant를 모두 처리할 수 있습니다. `if let None` 등의 패턴은 대상이 `Option`일 때 빈 variant(`None`)와 매칭되며, 다른 타입에서는 일반 변수 바인딩으로 동작합니다.

`option ?? fallback`은 왼쪽의 `Option<T>`를 한 번 평가하여 `Some`이면 내부 값을 꺼내고, `None`일 때만 오른쪽의 `T` 식을 평가합니다. `a ?? b ?? c`는 `a ?? (b ?? c)`로 우결합하며, `opt ?? 0 > 5`는 `(opt ?? 0) > 5`로 해석됩니다. 중첩 옵셔널 타입(`T??`)의 `Some(None)`은 바깥 값이 존재하므로 안쪽 `None`을 그대로 반환합니다.

`Result<String?>`를 반환하는 함수는 `Ok(Some(text))`, `Ok(None)`, `Err(error)` 세 경우를 구분합니다. `lookup()? ?? "default".into()`에서는 `?`가 먼저 `Err`를 전파하고, 그 결과로 얻은 Option 값에 `??`가 적용됩니다. 타입 위치의 `T??`는 중첩 옵셔널 타입을 뜻합니다.

`packet?.payload.values[index()]`는 `packet`이 `None`이면 이어지는 후위 연산을 전부 건너뛰고, `Some`이면 실제 페이로드에서 연산을 이어 갑니다. `packet?.payload?.values[index()]`에서 중간 값이 `None`인 경우에도 남은 인덱스 식과 인자 평가를 건너뜁니다. 괄호는 체인을 끝내며, 일반 마지막 접근의 결과가 이미 Option 값이라면 한 겹 더 감쌉니다. `Result`에 붙인 `?.`는 `Err`를 전파하고 `Ok` 페이로드에 대해 후위 연산을 계속 수행합니다. `Option` 체인의 결과는 저장 가능한 값이어야 합니다.

페이로드가 기본 동등성 비교를 지원하면 `Option`도 `==`와 `!=` 연산자를 사용할 수 있습니다. 두 `None`은 같다고 판단하고, 두 `Some`은 내부 페이로드를 비교하며, 두 피연산자의 소유권은 그대로 유지됩니다. [옵셔널 체인 실행 검증](../../tests/run/p0-optional-chain.sal)

## 패닉: 계속할 수 없는 오류

프로그램의 버그로 간주되는 상황은 값으로 반환하지 않고 **패닉(panic)**을 일으켜 실행을 중단합니다. 종료 코드는 1이며 `E_RUNTIME` 진단이 출력됩니다.

| 상황 | 진단 위치 |
|---|---|
| `i32` 오버플로, 0으로 나누기(`/`·`%`) | 해당 연산자 |
| 실수를 0으로 나누기, 결과가 무한대나 NaN이 되는 실수 사칙연산 | 해당 연산자 |
| 배열·`Vec` 인덱스(index)가 범위 밖 | 여는 대괄호 |
| 중첩 호출 깊이가 엔진 한도(AST·MIR VM·REPL `256`프레임/정리 여유 `288`프레임, 네이티브 바이너리 스레드 스택 가드 또는 `SALUS_CALL_LIMIT`) 초과 | 해당 호출 식 |
| `assert(조건)`이 거짓 | `assert` |
| `pre`/`post` 계약 위반 | 해당 계약 줄 |

AST 인터프리터·MIR VM·네이티브 REPL은 진입 프레임을 포함해 **`256`단계**의 중첩 호출 한도(`call_limit`)와 패닉 정리용 **`32`프레임**의 정리 여유(`cleanup_call_reserve`, 최대 `288`단계)를 적용합니다. 반면 컴파일된 네이티브 실행 파일은 `256`호출 상한에 묶이지 않고 대상 OS의 스레드 스택 가드로 무한 재귀를 탐지해 `E_RUNTIME` 스택 오버플로를 보고하고 살아 있는 값의 소멸자를 unwinding으로 정리하며, 명시적 호출 깊이 상한이나 인터프리터 동등성 검증이 필요할 때는 `SALUS_CALL_LIMIT=<N>` 환경 변수를 통해 한도를 지정할 수 있습니다. 패닉이 발생하면 살아 있는 값의 소멸자를 역순으로 실행한 뒤 종료합니다. 3개 실행 엔진이 동일한 진단 위치와 정리 순서를 유지하는지는 `salus test --engines=both`로 확인할 수 있습니다.

## 정리: 무엇을 언제 잡나

| 실수 | 검출 시점 | 진단 |
|---|---|---|
| 단위·차원 불일치, 암묵적 환산, 손실 있는 정수 환산, 금지 약어 `cc`/`CC`/`U`/`u`/`IU`/`Iu`/`iu` | `check` | `E_UNIT` |
| 좌표계 혼용 | `check` | `E_SPACE` |
| PHI 보호 값(`Phi<T>`)의 출력·로그 | `check` | `E_PHI` |
| 이동한 값 재사용 | `check` | `E_MOVE` |
| 소유자보다 오래 살아남는 참조 | `check` | `E_LIFETIME` |
| borrow 중 이동 또는 변경 | `check` | `E_BORROW` |
| 누락된 분기가 있는 `match` | `check` | `E_MATCH` |
| 폐기된 `Result`, 타입 불일치, 범위 밖 리터럴 | `check` | `E_TYPE` |
| 코드 체계 혼용, 체크 디지트가 잘못된 코드, 범위 타입의 범위 밖 상수 | `check` | `E_TYPE` |
| 범위 타입의 범위 밖 런타임 입력 | 실행 중 | `Result`의 `Err`(값으로 처리) |
| 오버플로, 0 나눗셈, 범위 밖 인덱스(index), 계약 위반 | 실행 중 | `E_RUNTIME` |

이 표는 현재 프로토타입이 구현한 범위에서의 동작을 요약한 것입니다. 언어 전체에 대한 보장(예: "safe 코드에는 정의되지 않은 동작(UB)이 없다")은 아직 **설계 목표**이며, 항목별 조건과 검증 상태는 [Claim Ledger](../../spec/claims.ko.md)에서 관리합니다.
