# 실습: 수액 주입 점검기 만들기

> **언어**: [English](tutorial.md) | **한국어**

작은 프로그램 하나를 처음부터 끝까지 직접 만들어 봅니다. 수액 백 코드와 주입 속도 지시를 읽어 펌프에 설정할 시간당 주입량을 계산하고, 펌프가 설정할 수 없는 속도는 거부하는 점검기입니다. 만드는 과정에서 단위, 범위 타입, `Result`, `match`, 입력 처리, 테스트, 요구사항 추적성, 프로젝트 파일, 디버거를 한 번씩 사용해 봅니다. 약 30분 정도 소요됩니다.

[시작하기](getting-started.ko.md)를 마쳐 `salus` 명령을 사용할 수 있다고 가정합니다. 이 문서의 Salus 예제는 모두 3개 실행 엔진(AST·MIR·네이티브)에서 실행해 표시된 출력과 일치함을 확인했습니다.

> 이 실습의 수치와 규칙은 문법을 익히기 위해 임의로 설정한 예시입니다. 임상 기준이 아니므로 실제 주입 펌프나 처방 점검에 사용할 수 없습니다.

## 만들 것

| 입력 한 줄 | 뜻 | 출력 |
|---|---|---|
| `M\|STD` | 500 mL 백을 표준 속도(4시간)로 | `M STD: 125 mL/h` |
| `L\|STAT` | 1000 mL 백을 30분에 | `L STAT: rate out of range` |
| `X\|STD` | 없는 백 코드 | `unknown bag X` |
| `END` | 입력 끝 | 받아들인 건수 |

작업 폴더를 하나 만들고 그 안에서 진행합니다. 소스 파일 이름은 `check.sal`로 합니다.

## 1단계: 단위로 계산하기

부피를 시간으로 나누면 주입 속도가 됩니다. 매개변수와 반환 타입에 단위를 직접 표기합니다.

```salus
module infusion_check;

fn rate(volume: f32[mL], duration: f32[h]) -> f32[mL/h] {
    volume / duration
}

fn main() {
    io::println(rate(500.0[mL], 4.0[h]));
    io::println(rate(1000.0[mL], 0.5[h]));
}
```

```text
125 mL/h
2000 mL/h
```

```sh
salus run check.sal
```

- `500.0[mL]`처럼 숫자 뒤에 `[단위]`를 붙이면 수량이 됩니다. 나눗셈 결과의 단위 `mL/h`는 검사기가 자동으로 유도해 반환 타입과 대조합니다.
- 여기서는 기반 타입으로 `f32`를 선택했습니다. 3단계에서 사용할 범위 타입이 실수 중 `f32`만 지원하기 때문입니다. 범위 타입이 필요 없는 계산에는 보통 `f64`를 사용합니다. [단위가 있는 수량](safety.ko.md#단위가-있는-수량)

## 2단계: 검사기가 잡는 실수 보기

이번에는 30분을 시간으로 바꾸지 않고 분 단위로 그대로 전달해 봅니다.

```salus
module infusion_check;

fn rate(volume: f32[mL], duration: f32[h]) -> f32[mL/h] {
    volume / duration
}

fn main() {
    io::println(rate(500.0[mL], 30.0[min])); // expect-error: E_UNIT
}
```

```text
check.sal:8:33: [E_UNIT] argument 2 (`duration`) of `rate` expects f32[h] but receives f32[min]
```

분과 시간은 같은 차원이지만 Salus는 암묵적 환산을 수행하지 않습니다. 30분을 30시간으로 잘못 해석해 60배 느리게 또는 60배 빠르게 주입하는 식의 실수를 실행 전에 차단하기 위해서입니다. 프로그램은 실행되지 않으며 종료 코드는 1입니다.

이를 해결하는 방법은 두 가지입니다.

- 기대하는 단위에 맞춰 값을 적습니다: `0.5[h]`. 이 실습에서는 이 방법을 사용합니다.
- `f64` 수량이라면 `30[min] as f64[h]`처럼 환산을 명시합니다. 단, `f32` 수량의 `as` 캐스트는 단위를 바꿀 수 없습니다(`an f32 cast cannot remove or change a unit`).

## 3단계: 범위 타입과 실패 값

펌프가 설정할 수 있는 속도를 시간당 0.1~999 mL라고 가정합니다. 이 범위를 타입에 담아 두면 `PumpRate` 값을 전달받는 함수는 범위를 다시 검증할 필요가 없습니다. 백 코드를 알 수 없는 경우와 속도가 범위를 벗어난 경우는 서로 다른 실패 원인이므로 열거형으로 구분합니다.

```salus
module infusion_check;

type PumpRate = f32[mL/h] in 0.1..=999.0;

enum Rejected {
    UnknownBag(str),
    OutOfRange,
}

fn bag_volume(code: str) -> Result<f32[mL], Rejected> {
    match code {
        "S" => Ok(100.0[mL]),
        "M" => Ok(500.0[mL]),
        "L" => Ok(1000.0[mL]),
        other => Err(Rejected::UnknownBag(other)),
    }
}

fn plan(bag: str, duration: f32[h]) -> Result<PumpRate, Rejected> {
    let volume = bag_volume(bag)?;
    match PumpRate::new(volume / duration) {
        Ok(rate) => Ok(rate),
        Err(_) => Err(Rejected::OutOfRange),
    }
}

fn report(bag: str, duration: f32[h]) {
    match plan(bag, duration) {
        Ok(rate) => io::println(f"{bag}: {rate}"),
        Err(Rejected::UnknownBag(name)) => io::println(f"unknown bag {name}"),
        Err(Rejected::OutOfRange) => io::println(f"{bag}: rate out of range"),
    }
}

fn main() {
    report("M", 4.0[h]);
    report("L", 0.5[h]);
    report("X", 1.0[h]);
}
```

```text
M: 125 mL/h
L: rate out of range
unknown bag X
```

새로 도입한 구문은 네 가지입니다.

| 코드 | 역할 |
|---|---|
| `type PumpRate = f32[mL/h] in 0.1..=999.0;` | 범위 밖의 값으로는 생성할 수 없는 타입입니다. `PumpRate::new(값)`은 `Result`를 반환합니다 |
| `Result<f32[mL], Rejected>` | 실패할 수 있는 함수의 반환 타입입니다. 성공은 `Ok(값)`, 실패는 `Err(오류)`입니다 |
| `bag_volume(bag)?` | 실패면 같은 오류를 즉시 상위로 반환하고, 성공이면 내부 값을 꺼냅니다 |
| `other => Err(Rejected::UnknownBag(other))` | 나머지 문자열 전체를 `other`에 바인딩해 오류 값에 담습니다 |

`PumpRate::new`의 실패 타입은 내장 `Error`이므로 `?`로 바로 전파할 수 없습니다. `?`는 오류 타입이 같을 때만 동작하므로, 다른 오류 타입으로 변환할 때는 `plan` 함수처럼 `match`를 사용해 옮겨 적습니다.

**누락된 분기를 검사기가 찾아냅니다.** `report`에서 `Err(Rejected::OutOfRange) => …` 줄을 지우고 `salus check check.sal`을 실행하면 `match`가 시작하는 줄을 가리키는 진단 오류가 출력됩니다.

```text
check.sal:28:5: [E_MATCH] non-exhaustive match: missing a payload of Result<PumpRate, Rejected>::Err; add an unguarded arm
```

나중에 `Rejected` 열거형에 새 variant를 추가하면, 그 variant를 처리하지 않는 모든 `match`가 같은 방식으로 검출됩니다. 지웠던 줄을 되돌리고 다음 단계로 넘어갑니다.

## 4단계: 입력을 읽고 테스트 붙이기

지시 속도도 코드로 입력받고, 표준 입력에서 한 줄씩 읽어 처리하도록 확장합니다. 파일 끝에는 테스트 두 개를 추가하고, 요구사항과 위험 통제 ID를 구현 코드와 테스트에 연결합니다. 아래가 완성본입니다. `check.sal` 내용을 이 코드로 교체합니다.

```salus
module infusion_check;

// stdin: M|STD\nL|STAT\n\nX|STD\nM|NOW\nEND\nS|STD\n

type PumpRate = f32[mL/h] in 0.1..=999.0;

enum Rejected {
    UnknownBag(str),
    UnknownPace(str),
    OutOfRange,
}

fn bag_volume(code: str) -> Result<f32[mL], Rejected> {
    match code {
        "S" => Ok(100.0[mL]),
        "M" => Ok(500.0[mL]),
        "L" => Ok(1000.0[mL]),
        other => Err(Rejected::UnknownBag(other)),
    }
}

fn pace_duration(code: str) -> Result<f32[h], Rejected> {
    match code {
        "SLOW" => Ok(8.0[h]),
        "STD" => Ok(4.0[h]),
        "STAT" => Ok(0.5[h]),
        other => Err(Rejected::UnknownPace(other)),
    }
}

#[req("REQ-RATE")]
#[risk_control("RC-RATE-LIMIT", hazard = "HZ-OVERINFUSION")]
fn plan(bag: str, pace: str) -> Result<PumpRate, Rejected> {
    let volume = bag_volume(bag)?;
    let duration = pace_duration(pace)?;
    match PumpRate::new(volume / duration) {
        Ok(rate) => Ok(rate),
        Err(_) => Err(Rejected::OutOfRange),
    }
}

fn main() {
    var accepted: i32 = 0;
    var seen: i32 = 0;
    while true {
        let raw = io::read_line();
        if raw == "" {
            break;
        }
        let line = text::field(raw, "\n", 0);
        if line == "" {
            continue;
        }
        if line == "END" {
            break;
        }
        seen += 1;
        let bag = text::field(line, "|", 0);
        let pace = text::field(line, "|", 1);
        match plan(bag, pace) {
            Ok(rate) => {
                accepted += 1;
                io::println(f"{bag} {pace}: {rate}");
            },
            Err(Rejected::UnknownBag(name)) => io::println(f"unknown bag {name}"),
            Err(Rejected::UnknownPace(name)) => io::println(f"unknown pace {name}"),
            Err(Rejected::OutOfRange) => io::println(f"{bag} {pace}: rate out of range"),
        }
    }
    io::println(f"{accepted} of {seen} accepted");
}

#[test]
#[verifies("REQ-RATE")]
fn divides_volume_by_duration() {
    match plan("M", "STD") {
        Ok(rate) => assert(rate == PumpRate::of(125.0[mL/h])),
        Err(_) => assert(false),
    }
}

#[test]
#[verifies("RC-RATE-LIMIT")]
fn rejects_rates_the_pump_cannot_set() {
    match plan("L", "STAT") {
        Err(Rejected::OutOfRange) => {},
        _ => assert(false),
    }
    match plan("L", "SLOW") {
        Ok(_) => {},
        Err(_) => assert(false),
    }
}
```

```text
M STD: 125 mL/h
L STAT: rate out of range
unknown bag X
unknown pace NOW
1 of 4 accepted
```

예시 입력을 파일에 저장하고 프로그램을 실행합니다.

```sh
printf 'M|STD\nL|STAT\n\nX|STD\nM|NOW\nEND\nS|STD\n' > orders.txt
salus run --input orders.txt check.sal
```

- 셋째 줄의 `// stdin: …` 주석은 이 안내서의 자동 테스트 러너(runner)가 읽는 표식(marker)입니다. 언어 기능이 아니므로 지워도 무방합니다.
- `io::read_line()`은 줄 끝 문자까지 함께 반환하며, 입력이 끝나면(EOF) 빈 문자열을 반환합니다. `text::field(raw, "\n", 0)`으로 줄 끝 문자를 제거합니다.
- 빈 줄은 `continue`로 건너뛰고, `END` 뒤에 오는 `S|STD`는 읽지 않습니다.
- 문자열에서 숫자로의 암묵적 변환이 없으므로 이 예제에서는 기호 코드(`SLOW`, `STD`, `STAT`)를 `match`로 분기해 처리했습니다. 실제 숫자 문자열 파싱에는 `salus.strings`의 `strings::parse_i32`·`strings::parse_i64` 또는 내장 `text::parse_i32`·`text::parse_i64`를 사용할 수 있습니다.
- `#[test]` 함수는 `main`과 같은 파일에 작성합니다. `PumpRate::of(…)`는 상수 자리에서 컴파일 타임에 범위를 검사하는 생성자입니다.

## 5단계: 도구로 확인하기

### 3개 실행 엔진에서 테스트하기

```sh
salus test --engines=both check.sal
```

```text
passed divides_volume_by_duration (check.sal:75)
passed rejects_rates_the_pump_cannot_set (check.sal:84)
2 passed, 0 failed, 0 errors
```

`--engines=both`는 각 테스트를 AST 인터프리터, MIR 인터프리터, 네이티브 실행 파일에서 따로 실행하고 결과를 대조합니다(`clang++` 필요). 개발 중 인터프리터에서 확인한 동작이 빌드된 실행 파일에서도 동일함을 검증하는 수단입니다.

### 요구사항이 구현·검증되었는지 보기

`#[req]`·`#[risk_control]`·`#[verifies]` 어트리뷰트로 붙인 ID 간의 연결 관계를 도구가 찾아 줍니다.

```sh
salus trace check.sal
```

```text
RC-RATE-LIMIT [risk_control, hazard=HZ-OVERINFUSION]
  implementation check.sal:33:4 plan
  test check.sal:84:4 rejects_rates_the_pump_cannot_set
REQ-RATE [requirement]
  implementation check.sal:33:4 plan
  test check.sal:75:4 divides_volume_by_duration
2 IDs, 0 issues (static links)
```

`rejects_rates_the_pump_cannot_set`에서 `#[verifies(…)]` 줄을 지우고 다시 실행하면, 위험 통제 `RC-RATE-LIMIT`을 검증하는 테스트가 없다는 `E_TRACE_TEST` 오류가 발생합니다. 도구가 확인하는 것은 **정적 연결이 존재한다**는 사실까지이며, 그 테스트가 내용상 충분한지는 사람이 판단해야 합니다.

### 프로젝트 파일로 한 번에 검증하기

같은 디렉터리에 두 파일을 만듭니다. 요구사항 목록에는 요구사항 ID만 한 줄에 하나씩 적습니다. 위험 통제 ID(`RC-…`)는 소스의 `#[risk_control]`에서 읽어 들이므로 목록에 넣지 않아야 합니다(넣으면 `E_TRACE_CONFLICT` 오류가 발생합니다).

```sh
printf 'REQ-RATE\n' > requirements.txt
printf 'entry "check.sal";\nrequirements "requirements.txt";\n' > check.salproj
salus verify check.salproj
```

`verify`는 정적 검사, 추적성 분석, 3개 실행 엔진 테스트를 차례로 수행하며 하나라도 실패하면 0이 아닌 종료 코드를 반환합니다. 마지막 줄에 `2 passed, 0 failed, 0 errors`가 출력되면 모두 통과한 것이므로, CI 파이프라인에는 이 한 줄만 추가하면 됩니다. [프로젝트 파일](tools.ko.md#프로젝트-파일salproj)

### 실행 파일 만들기

```sh
salus build -o check check.sal
./check < orders.txt
```

출력은 인터프리터와 같습니다. 생성된 실행 파일은 `salus` 도구나 소스 파일 없이 단독으로 실행됩니다. `salus build --release -o check check.sal`로 빌드하면 `-O3` 최적화, PIE, stack-protector, 심볼 제거, 릴리스 트레이스/기록 차단이 적용되며(`CL-01`), 코드 서명과 제품 배포 적격성 평가는 별도 릴리스 절차를 따릅니다.

## 6단계: 디버거로 들여다보기

범위를 검사하는 줄(36행)에 중단점을 설정하고 변수 값을 확인합니다.

```sh
salus debug --input orders.txt check.sal
```

```text
(salus) b 36
breakpoint on line 36
(salus) c
[breakpoint] plan at check.sal:36:5 (task 1, frame 2)
(salus) locals
  bag: str = <masked>
  pace: str = <masked>
  volume: f32[mL] = 500 mL
  duration: f32[h] = 4 h
(salus) bt
#0 plan at check.sal:36:5 (frame 2)
#1 main at check.sal:60:9 (frame 1)
(salus) q
```

- 수량은 단위와 함께 출력됩니다.
- 문자열은 `<masked>`로 마스킹됩니다. 문자열에는 환자 정보가 포함될 수 있으므로 디버거 화면에 노출하지 않으며, 중단점 조건식에서도 문자열 비교를 사용할 수 없습니다.
- 특정 주문에서만 멈추려면 스칼라 값으로 조건을 지정합니다. `b 36 if duration == 0.5[h]`는 30분 지시(`L|STAT`)에서만 멈춥니다.
- `c`를 다시 입력하면 다음 주문에서 멈춥니다. VS Code에서는 **F5** 키로 같은 디버거를 열 수 있습니다. [디버깅과 실행 기록](debugging.ko.md)

## 더 해 보기

| 과제 | 활용해 볼 기능 |
|---|---|
| 250 mL 백 `P`를 추가합니다 | `bag_volume`에 분기 추가, 테스트 추가 |
| 빈 속도 코드에 대해 "지시 없음" 거부 사유를 추가합니다 | `Rejected`에 variant 추가. 검사기가 수정할 `match` 위치를 알려 줍니다 |
| 받아들인 주문의 최대 속도를 마지막에 출력합니다 | 옵셔널(`PumpRate?`)과 `??`, 또는 `var`와 비교 연산 |
| 백과 속도를 구조체 `Order`로 묶고 `plan(&order)`로 전달합니다 | [구조체](language.ko.md#구조체), [참조와 borrow](safety.ko.md#참조와-borrow) |
| 조회 표를 별도 파일 `pump/tables.sal`로 분리합니다 | [여러 파일로 나누기](language.ko.md#여러-파일로-나누기). `export fn`과 `import pump.tables;` |
| 실패한 실행을 기록해 두었다가 다시 엽니다 | `salus run --record`, `salus replay --debug`. [실행 기록](debugging.ko.md#실행-기록과-재생) |

## 이 실습에서 쓴 것

| 주제 | 자세한 설명 |
|---|---|
| 단위 수량, 명시적 환산 | [안전: 단위가 있는 수량](safety.ko.md#단위가-있는-수량) |
| 범위 타입 | [안전: 범위를 가진 타입](safety.ko.md#범위를-가진-타입) |
| `Result`, `?`, 오류 열거형 | [안전: 실패를 값으로](safety.ko.md#실패를-값으로-result와-) |
| `match`와 exhaustive match 검사 | [언어: 열거형과 match](language.ko.md#열거형과-match) |
| 입력 읽기 | [언어: 문자열과 입출력](language.ko.md#문자열과-입출력) |
| 테스트, 추적, 프로젝트 파일 | [도구 사용하기](tools.ko.md) |
| 디버거 | [디버깅과 실행 기록](debugging.ko.md) |
| 진단 코드의 뜻 | [진단 해결하기](diagnostics.ko.md) |
