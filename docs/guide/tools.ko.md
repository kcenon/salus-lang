# 도구 사용하기

> **언어**: [English](tools.md) | **한국어**

`salus` 명령 하나로 검사·실행·테스트·추적·서식·빌드를 한다. 이 문서는 일상적으로 쓰는 명령을 다룬다. 디버거와 실행 기록은 [디버깅과 실행 기록](debugging.ko.md)에 따로 있다. 모든 옵션은 `salus --help`와 [사용법](../usage.ko.md)에 있다.

![Salus 개발 및 검증 워크플로](../images/diagrams/dev-workflow-lifecycle.ko.svg)

## 명령 한눈에 보기

| 명령 | 하는 일 |
|---|---|
| `salus check FILE` | 정적 검사만 한다. 통과하면 출력 없이 0 |
| `salus run FILE` | 검사한 뒤 `main`을 실행한다. `--engine mir`로 MIR 인터프리터를 고른다 |
| `salus build -o OUT FILE` | 네이티브 실행 파일을 만든다(`--release`로 PIE·stack-protector·심볼 제거·트레이스 훅 차단 적용; `clang++` 필요) |
| `salus pkg SUBCMD` | 패키지 의존성, `salus.lock`, 로컬 벤더링을 관리한다(`salus pkg --help`) |
| `salus test [FILE\|DIR]` | `#[test]` 함수를 실행한다 |
| `salus trace [FILE\|DIR]` | 요구사항 ID와 구현·테스트의 연결을 검사한다 |
| `salus verify FILE.salproj` | 검사 + 추적 + 세 실행기 테스트를 한 번에 한다 |
| `salus fmt FILE` | 서식을 맞춘 소스를 출력한다 |
| `salus units --help` | 단위 표시와 입력에 쓸 수 있는 옵션을 안내한다 |
| `salus repl [FILE]` | 대화형으로 식을 평가한다 |
| `salus debug FILE` | MIR 소스 디버거를 연다 |
| `salus replay REC.salrec` | 기록한 실행을 재생한다 |
| `salus inspect FILE` | 편집기용 심볼·타입·참조 정보를 JSON으로 낸다 |
| `salus project FILE.salproj` | 프로젝트 파일이 가리키는 시작 소스·검사 범위·요구사항 목록의 경로를 JSON으로 낸다 |
| `salus sources DIR --keep REC.salrec` | 기록 재생에 쓰는 원문 저장소에서 어느 기록에도 필요 없는 원문을 찾는다(`--prune`을 줄 때만 지운다) |

전체 옵션은 `salus --help`가 보여 준다.

`FILE` 자리에는 `.sal` 소스나 `.salproj` 프로젝트 파일을 줄 수 있다.

종료 코드는 명령마다 같은 뜻을 쓴다.

| 코드 | 뜻 |
|---|---|
| 0 | 성공 |
| 1 | 소스의 진단, 실패한 테스트, 실행 중 패닉 |
| 2 | 잘못된 옵션, 읽을 수 없는 파일, 재생 불일치 같은 도구·환경 문제 |
| 3 | 스케줄 탐색이 한도에 걸려 끝까지 보지 못함 |

## 검사하기

```sh
salus check app.sal                     # 첫 오류 하나를 보고한다
salus check --max-errors 50 app.sal     # 서로 독립인 오류를 50개까지 보고한다
salus check --library units.sal         # main이 없는 모듈을 검사한다
```

`run`, `build`, `test`, `debug`는 모두 같은 검사를 먼저 거친다. 검사를 통과하지 못한 프로그램은 실행되지 않는다.

## 수량 표시와 입력

`salus units format 30.0400 mg`는 `30.04 mg`를 출력한다. 값 앞에 `--kind measurement`를 주면 끝자리 0을 포함한 소수 자릿수를 보존한다. 기본값은 `dose`이며 종류는 한 번만 지정한다.

`salus units parse-entry '30.0400 mg'`는 `dose_display`, `measurement_display`, `unit`을 JSON으로 돌려준다. 한 줄에 값과 단위를 명시한다. 연산자 주위에는 공백을 쓸 수 있다. 지수는 `kg/m2`처럼 기호에 붙인다. 빈 단위나 `mg 5`처럼 분리한 지수는 `E_UNIT`으로 거부하며 종료 코드는 1이다.

`--allow-alias`는 단위 전체가 일치할 때 쓸 표기를 선택한다. 예를 들어 `salus units parse-entry --allow-alias 'ml=mL,mmHg=mm[Hg]' '10.0 ml'`는 `mL`를 사용한다. 허용하는 쌍은 `ml=mL`, `mmHg=mm[Hg]`, `mcg=ug` 세 가지다. 파서는 이미 `mcg`를 인식한다. 마지막 쌍을 지정하면 출력 표기도 `ug`로 바뀐다.

**호환성 변경.** 이전 버전에서는 임의 치환으로 값을 환산하지 않고 기존 단위를 바꿀 수 있었다. 이제 지원하지 않거나 중복되거나 잘못 작성한 쌍은 입력에서 사용하지 않더라도 종료 코드 2로 거부한다. 배율을 바꾸려면 [Salus 소스](safety.ko.md)에서 명시적으로 환산한다.

## 실행 방식 고르기

```sh
salus run app.sal                       # AST 인터프리터
salus run --engine mir app.sal          # MIR 인터프리터
salus run --input data.txt app.sal      # 표준 입력 대신 파일을 읽힌다
salus run --trace-tasks app.sal         # 태스크 스케줄 이벤트를 표준 오류에 쓴다
salus run --trace-result app.sal        # main의 반환값을 표준 오류에 쓴다
salus build -o app app.sal && ./app
```

네이티브 빌드에 쓸 컴파일러는 환경 변수 `SALUS_CLANGXX`로 바꿀 수 있다. `salus build --sanitize-native`는 ASan·UBSan을 켠 실행 파일을 만든다(먼저 `make -C compiler/prototype all sanitized-runtime`).

## 테스트

테스트는 인자 없는 함수에 `#[test]`를 붙인다. 동기·비동기 함수 모두 된다. 정상 반환하면 통과, 단언이나 계약에서 패닉이 나면 실패다. 테스트만 담은 파일에는 `main`이 없어도 된다.

```sh
salus test examples/logic.sal                                   # AST에서 실행
salus test --engines=both examples/logic.sal                    # AST·MIR·네이티브 대조
salus test --list examples/logic.sal                            # 이름과 위치만 본다
salus test --filter zero_groups_skip_division examples/logic.sal
salus test --json examples                                      # 디렉터리 아래를 모두 실행하고 JSON으로 낸다
```

```text
passed zero_groups_skip_division (examples/logic.sal:16)
passed group_size_boundary (examples/logic.sal:21)
2 passed, 0 failed, 0 errors
```

`--engines=both`는 같은 테스트를 세 실행기에서 따로 실행해 표준 출력, 감사 기록, 반환값, 패닉 위치를 바이트 단위로 대조한다. 하나라도 다르면 `E_TEST_DIFF`다. 이 대조는 "인터프리터에서 본 동작이 배포 바이너리에서도 같다"는 것을 확인하는 수단이므로, 커밋 전에는 이 옵션으로 실행하는 것을 권한다.

테스트는 매번 빈 입력과 새 스케줄에서 시작한다. 입력이 필요하면 `--input FILE`을 준다.

## 요구사항 추적

요구사항·위험 통제 ID를 소스에 속성으로 붙이면, 어떤 함수가 구현하고 어떤 테스트가 검증하는지 도구가 찾아 준다.

```salus
module batch;

#[req("REQ-BATCH-SIZE")]
#[risk_control("RC-CAPACITY", hazard = "HZ-OVERFLOW")]
export fn accepts_count(count: i32) -> bool {
    count >= 1 && count <= 8
}

fn main() {
    io::println(accepts_count(8));
}

#[test]
#[verifies("REQ-BATCH-SIZE", "RC-CAPACITY")]
fn accepts_endpoints() {
    assert(accepts_count(1));
    assert(accepts_count(8));
}

#[test]
#[verifies("RC-CAPACITY")]
fn rejects_outside_range() {
    assert(!accepts_count(0));
    assert(!accepts_count(9));
}
```

```text
true
```

| 속성 | 붙이는 곳 | 뜻 |
|---|---|---|
| `#[req("ID")]` | 구현 함수 | 이 함수가 그 요구사항을 구현한다 |
| `#[risk_control("ID", hazard = "HZ-…")]` | 구현 함수 | 이 함수가 그 위험 통제를 구현하고, 관련 위해는 `hazard`다 |
| `#[verifies("ID", …)]` | `#[test]` 함수 | 이 테스트가 그 ID들을 검증한다 |

```sh
salus trace examples/traceability.sal                                   # ID별 구현과 테스트 위치
salus trace --requirements ids.txt examples/traceability.sal            # 목록의 ID가 모두 구현·검증되었는지
salus test --verifies RC-CAPACITY --engines=both examples/traceability.sal   # 그 ID의 테스트만 실행
```

```text
RC-CAPACITY [risk_control, hazard=HZ-OVERFLOW]
  implementation examples/traceability.sal:5:11 accepts_count
  test examples/traceability.sal:15:4 accepts_endpoints
  test examples/traceability.sal:22:4 rejects_outside_range
REQ-BATCH-SIZE [requirement]
  implementation examples/traceability.sal:5:11 accepts_count
  test examples/traceability.sal:15:4 accepts_endpoints
2 IDs, 0 issues (static links)
```

요구사항 목록 파일은 ID를 한 줄에 하나씩 적은 텍스트다. 목록에 있는데 구현이 없으면 `E_TRACE_IMPLEMENTATION`, 검증하는 테스트가 없으면 `E_TRACE_TEST`가 나고 종료 코드는 1이다.

`trace`가 확인하는 것은 **연결이 있다**는 사실이다(정적 연결). 테스트가 그 요구사항을 충분히 검증하는지는 사람이 판단해야 한다.

### 바뀐 코드에 맞춰 다시 실행할 테스트 찾기

```sh
salus trace --impact 970f286..b6912f6 examples/traceability.sal
```

두 Git 커밋 사이에 바뀐 함수, 그 함수에 연결된 ID, 다시 실행해야 할 테스트를 알려 준다. 호출 관계(계약식과 소멸자 포함)를 따라가며, 주석이나 공백만 바뀐 함수는 넣지 않는다. 커밋하지 않은 편집은 비교하지 않는다. 범위 표기는 `REV`, `BASE..TIP`, `BASE...TIP`을 쓴다.

## 프로젝트 파일(.salproj)

시작 파일과 검증 범위를 팀·CI·편집기가 함께 쓰려면 `.salproj`에 적는다.

```salproj
entry "app.sal";                        // 필수. 실행할 시작 소스
checks ".";                             // 테스트와 추적에서 읽을 파일이나 폴더. 생략하면 entry
requirements "requirements.txt";        // 구현·검증되어야 할 요구사항 ID 목록
```

경로는 `.salproj`가 있는 폴더를 기준으로 한다. `entry`가 있는 폴더가 모듈 뿌리가 된다.

```sh
salus run examples/traceability.salproj         # entry를 실행한다
salus verify examples/traceability.salproj      # 검사 → 추적 → 세 실행기 테스트
salus project examples/traceability.salproj     # 해석된 경로를 JSON으로 본다
```

`verify`는 CI에서 한 줄로 쓰기 좋은 명령이다. 시작 소스를 검사하고, `requirements`가 있으면 연결을 확인하고, AST·MIR·네이티브의 테스트 결과를 대조한다. 테스트가 하나도 없으면 `E_TEST_NONE`으로 실패한다.

## 서식 맞추기

```sh
salus fmt app.sal                       # 서식을 맞춘 소스를 표준 출력에 쓴다
salus fmt --check app.sal               # 바꿀 것이 있으면 종료 코드 1(CI용)
salus fmt --indent-width 2 --stdin < app.sal
```

기본 들여쓰기는 공백 4칸이다. `--indent-width 1`~`16` 또는 `--use-tabs`로 바꾼다. 파일을 직접 고치지는 않으므로, 덮어쓰려면 출력을 임시 파일에 받은 뒤 옮긴다.

## 대화형 인터프리터(REPL)

```sh
salus repl examples/prototype.sal
```

```text
salus> let mass = total(250[mg], 750[mg])
mass : f64[g]
salus> :type mass
f64[g]
salus> mass
1 g
salus> :own mass
mass : f64[g] (copy)
salus> :quit
```

| 입력 | 동작 |
|---|---|
| 식, `let 이름 = 식` | 평가하고 바인딩을 유지한다. 끝에 `;`를 붙이면 결과를 표시하지 않는다 |
| `:type 식` | 실행하지 않고 타입만 본다 |
| `:own 이름` | 소유권 상태(`copy`, `owned`, `moved`, `partially moved`)를 본다 |
| `:load 경로` | 모듈을 검사하고 새 범위를 연다 |
| `:reset` | 바인딩을 지우고 같은 모듈에서 다시 시작한다 |
| `:{` … `:}` | 여러 줄에 걸친 입력 하나 |
| `:trace on` / `:trace off` | 태스크 스케줄 이벤트 표시 |
| `:help`, `:quit` | 도움말, 종료 |

타입·소유권 오류가 있는 입력은 실행하지 않는다. 문자열과 보호 값의 결과는 `<masked>`로 표시한다. `salus repl --engine native 모듈.sal`은 함수를 네이티브 코드로 컴파일해 부르고, `:reload`로 함수 본문을 바꿔 넣는다. [네이티브 REPL](../usage.ko.md#네이티브-repl에서-함수-본문-교체하기)

## AI에게 코드를 맡길 때

AI에게 Salus 함수를 요청할 때는 세 가지를 함께 준다.

1. 첫 줄에 쓸 모듈 선언(예: `module study;`)
2. 함수 시그니처: 매개변수와 반환값의 타입·단위
3. 경계 조건: 끝점을 포함하는지, 빈 입력은 어떻게 하는지

받은 코드는 `salus check --library`로 먼저 검사하고, 경계값을 담은 `#[test]`를 붙여 `salus test --engines=both`로 실행한다. 요청 예시와 측정 결과는 [사용법](../usage.ko.md#ai에-salus-함수-작성을-맡기기)에 있다.
