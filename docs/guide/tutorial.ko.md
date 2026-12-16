# 실습: 수액 주입 점검기 만들기

> **언어**: [English](tutorial.md) | **한국어**

작은 프로그램 하나를 처음부터 끝까지 만들어 본다. 수액 백과 주입 속도 지시를 읽어 펌프에 설정할 시간당 주입량을 계산하고, 펌프가 설정할 수 없는 값은 거부하는 점검기다. 만드는 동안 단위, 범위 타입, `Result`, `match`, 입력 처리, 테스트, 요구사항 추적, 프로젝트 파일, 디버거를 한 번씩 쓴다. 30분쯤 걸린다.

[시작하기](getting-started.ko.md)를 마쳐 `salus` 명령을 쓸 수 있다고 가정한다. 이 문서의 Salus 예제는 모두 세 실행기(AST·MIR·네이티브)에서 실행해 적힌 출력을 확인했다.

> 이 실습의 수치와 규칙은 문법을 익히기 위해 지어낸 것이다. 임상 기준이 아니며, 실제 주입 펌프나 처방 점검에 쓸 수 없다.

## 만들 것

| 입력 한 줄 | 뜻 | 출력 |
|---|---|---|
| `M\|STD` | 500 mL 백을 표준 속도(4시간)로 | `M STD: 125 mL/h` |
| `L\|STAT` | 1000 mL 백을 30분에 | `L STAT: rate out of range` |
| `X\|STD` | 없는 백 코드 | `unknown bag X` |
| `END` | 입력 끝 | 받아들인 건수 |

작업 폴더를 하나 만들고 그 안에서 진행한다. 파일 이름은 `check.sal`이다.

## 1단계: 단위로 계산하기

부피를 시간으로 나누면 주입 속도다. 매개변수와 반환값에 단위를 적는다.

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

- `500.0[mL]`처럼 숫자 뒤에 `[단위]`를 붙이면 수량이 된다. 나눗셈의 결과 단위 `mL/h`는 검사기가 계산해 반환 타입과 맞춰 본다.
- 여기서는 기반 타입으로 `f32`를 골랐다. 3단계에서 쓸 범위 타입이 실수 가운데 `f32`만 받기 때문이다. 범위 타입이 필요 없는 계산에는 보통 `f64`를 쓴다. [단위가 있는 수량](safety.ko.md#단위가-있는-수량)

## 2단계: 검사기가 잡는 실수 보기

30분을 그대로 분 단위로 넘겨 본다.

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

분과 시간은 같은 차원이지만 Salus는 자동으로 환산하지 않는다. 30을 시간으로 읽어 60배 느리게, 또는 60배 빠르게 주입하는 종류의 실수를 실행 전에 막기 위해서다. 프로그램은 실행되지 않고 종료 코드는 1이다.

고치는 방법은 두 가지다.

- 값을 받는 쪽의 단위로 적는다: `0.5[h]`. 이 실습은 이 방법을 쓴다.
- `f64` 수량이라면 `30[min] as f64[h]`로 환산을 명시한다. `f32` 수량의 `as`는 단위를 바꾸지 못한다(`an f32 cast cannot remove or change a unit`).

## 3단계: 범위 타입과 실패 값

펌프가 설정할 수 있는 속도를 시간당 0.1~999 mL라고 하자. 이 범위를 타입에 담으면, `PumpRate` 값을 받은 쪽은 범위를 다시 검사할 필요가 없다. 백 코드를 모르는 경우와 속도가 범위를 벗어난 경우는 서로 다른 실패이므로 열거형으로 구분한다.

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

새로 쓴 것은 네 가지다.

| 코드 | 하는 일 |
|---|---|
| `type PumpRate = f32[mL/h] in 0.1..=999.0;` | 범위 밖의 값으로는 만들 수 없는 타입. `PumpRate::new(값)`은 `Result`를 돌려준다 |
| `Result<f32[mL], Rejected>` | 실패할 수 있는 함수의 반환 타입. 성공은 `Ok(값)`, 실패는 `Err(오류)` |
| `bag_volume(bag)?` | 실패면 같은 오류를 그대로 돌려주고 함수를 끝낸다. 성공이면 값을 꺼낸다 |
| `other => Err(Rejected::UnknownBag(other))` | 남은 문자열 전체를 `other`에 받아 오류에 담는다 |

`PumpRate::new`의 실패는 내장 `Error`라서 `?`로 바로 넘길 수 없다. `?`는 오류 타입이 같을 때만 쓰므로, 다른 오류 타입으로 바꿀 때는 `plan`처럼 `match`로 옮겨 적는다.

**빠뜨린 경우를 검사기가 찾는다.** `report`에서 `Err(Rejected::OutOfRange) => …` 줄을 지우고 `salus check check.sal`을 실행하면 `match`가 시작하는 줄을 가리키는 진단이 나온다.

```text
check.sal:28:5: [E_MATCH] non-exhaustive match: missing a payload of Result<PumpRate, Rejected>::Err; add an unguarded arm
```

나중에 `Rejected`에 변형을 더하면, 그 변형을 처리하지 않는 모든 `match`가 같은 방식으로 드러난다. 지운 줄을 되돌리고 다음 단계로 간다.

## 4단계: 입력을 읽고 테스트 붙이기

지시 속도도 코드로 받고, 표준 입력에서 한 줄씩 읽어 처리한다. 끝에는 테스트 두 개를 붙이고, 요구사항과 위험 통제의 ID를 구현과 테스트에 연결한다. 아래가 완성본이다. `check.sal`을 이 내용으로 바꾼다.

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

입력을 파일에 담아 실행한다.

```sh
printf 'M|STD\nL|STAT\n\nX|STD\nM|NOW\nEND\nS|STD\n' > orders.txt
salus run --input orders.txt check.sal
```

- 셋째 줄의 `// stdin: …` 주석은 이 안내서의 자동 시험이 읽는 표지다. 언어 기능이 아니므로 지워도 된다.
- `io::read_line()`은 줄 끝 문자까지 돌려주고, 입력이 끝나면 빈 문자열을 돌려준다. `text::field(raw, "\n", 0)`으로 줄 끝을 뗀다.
- 빈 줄은 `continue`로 건너뛰고, `END` 뒤의 `S|STD`는 읽지 않는다.
- 숫자를 문자열에서 읽는 내장 함수는 아직 없다. 그래서 속도를 숫자가 아닌 코드(`SLOW`, `STD`, `STAT`)로 받았다.
- `#[test]` 함수는 `main`과 같은 파일에 둔다. `PumpRate::of(…)`는 상수 자리에서 범위를 컴파일할 때 검사하는 생성자다.

## 5단계: 도구로 확인하기

### 세 실행기에서 테스트하기

```sh
salus test --engines=both check.sal
```

```text
passed divides_volume_by_duration (check.sal:75)
passed rejects_rates_the_pump_cannot_set (check.sal:84)
2 passed, 0 failed, 0 errors
```

`--engines=both`는 같은 테스트를 AST 인터프리터, MIR 인터프리터, 네이티브 실행 파일에서 따로 돌려 결과를 대조한다(`clang++` 필요). 개발할 때 인터프리터에서 본 동작이 빌드한 실행 파일에서도 같다는 것을 확인하는 수단이다.

### 요구사항이 구현·검증되었는지 보기

`#[req]`·`#[risk_control]`·`#[verifies]`로 붙인 ID의 연결을 도구가 찾아 준다.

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

`rejects_rates_the_pump_cannot_set`의 `#[verifies(…)]` 줄을 지우고 다시 실행하면, 위험 통제 `RC-RATE-LIMIT`을 검증하는 테스트가 없다는 `E_TRACE_TEST`가 나온다. 도구가 확인하는 것은 **연결이 있다**는 사실까지다. 그 테스트가 충분한지는 사람이 판단한다.

### 프로젝트 파일로 한 번에 검증하기

같은 폴더에 두 파일을 만든다. 요구사항 목록에는 요구사항 ID만 한 줄에 하나씩 적는다. 위험 통제 ID(`RC-…`)는 소스의 `#[risk_control]`에서 읽으므로 목록에 넣지 않는다. 넣으면 `E_TRACE_CONFLICT`다.

```sh
printf 'REQ-RATE\n' > requirements.txt
printf 'entry "check.sal";\nrequirements "requirements.txt";\n' > check.salproj
salus verify check.salproj
```

`verify`는 검사, 추적, 세 실행기 테스트를 차례로 하고 하나라도 실패하면 0이 아닌 종료 코드를 낸다. 마지막 줄이 `2 passed, 0 failed, 0 errors`이면 통과다. CI에는 이 한 줄을 넣으면 된다. [프로젝트 파일](tools.ko.md#프로젝트-파일salproj)

### 실행 파일 만들기

```sh
salus build -o check check.sal
./check < orders.txt
```

출력은 인터프리터와 같다. 만든 실행 파일은 `salus`와 소스 없이 실행된다. 다만 지금의 `build` 산출물은 개발용이며, 서명·하드닝을 거친 배포용 빌드(`build --release`)는 아직 설계 단계다.

## 6단계: 디버거로 들여다보기

범위를 검사하는 줄(36행)에 중단점을 걸고 값을 본다.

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

- 수량은 단위와 함께 보인다.
- 문자열은 `<masked>`로 가려진다. 문자열에는 환자 정보가 들어 있을 수 있으므로 디버거 화면에 남기지 않는다. 중단점 조건에도 문자열 비교는 쓸 수 없다.
- 특정 주문에서만 멈추려면 스칼라 값으로 조건을 건다. `b 36 if duration == 0.5[h]`는 30분 지시(`L|STAT`)에서만 멈춘다.
- `c`를 다시 누르면 다음 주문에서 멈춘다. VS Code에서는 **F5**가 같은 디버거를 연다. [디버깅과 실행 기록](debugging.ko.md)

## 더 해 보기

| 과제 | 써 볼 것 |
|---|---|
| 250 mL 백 `P`를 더한다 | `bag_volume`에 분기 추가, 테스트 추가 |
| 거부 사유에 "지시 없음"을 더한다. 빈 속도 코드를 따로 구분한다 | `Rejected`에 변형 추가. 검사기가 고칠 `match`를 알려 준다 |
| 받아들인 주문의 최대 속도를 마지막에 출력한다 | `PumpRate?` 선택 값과 `??`, 또는 `var`와 비교 |
| 백과 속도를 구조체 `Order`로 묶고 `plan(&order)`로 넘긴다 | [구조체](language.ko.md#구조체), [빌려주기](safety.ko.md#빌려주기) |
| 표를 다른 파일 `pump/tables.sal`로 옮긴다 | [여러 파일로 나누기](language.ko.md#여러-파일로-나누기). `export fn`과 `import pump.tables;` |
| 실패한 실행을 기록해 두었다가 다시 연다 | `salus run --record`, `salus replay --debug`. [실행 기록](debugging.ko.md#실행-기록과-재생) |

## 이 실습에서 쓴 것

| 주제 | 자세한 설명 |
|---|---|
| 단위 수량, 명시적 환산 | [안전: 단위가 있는 수량](safety.ko.md#단위가-있는-수량) |
| 범위 타입 | [안전: 범위를 가진 타입](safety.ko.md#범위를-가진-타입) |
| `Result`, `?`, 오류 열거형 | [안전: 실패를 값으로](safety.ko.md#실패를-값으로-result와-) |
| `match`와 완전성 검사 | [언어: 열거형과 match](language.ko.md#열거형과-match) |
| 입력 읽기 | [언어: 문자열과 입출력](language.ko.md#문자열과-입출력) |
| 테스트, 추적, 프로젝트 파일 | [도구 사용하기](tools.ko.md) |
| 디버거 | [디버깅과 실행 기록](debugging.ko.md) |
| 진단 코드의 뜻 | [진단 해결하기](diagnostics.ko.md) |
