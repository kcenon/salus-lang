# 디버깅과 실행 기록

> **언어**: [English](debugging.md) | **한국어**

문제를 찾는 도구는 세 가지다. 지금 실행을 멈춰 가며 보는 **디버거**, 실행 순서에 따라 달라지는 문제를 찾는 **스케줄 탐색**([동시성](concurrency.ko.md#가능한-순서를-모두-찾아보기)), 이미 일어난 실행을 그대로 다시 돌리는 **실행 기록**이다. 디버거와 재생은 MIR 인터프리터 위에서 동작한다.

![이중 실행 파이프라인 및 차등 동등성](../images/diagrams/dual-execution-pipeline.ko.svg)

## 디버거

```sh
salus debug examples/prototype.sal
```

디버거 명령은 표준 입력으로 받고, 디버거의 출력은 표준 오류로 나간다. 프로그램의 출력은 표준 출력에 그대로 남는다.

```text
(salus) b 9
breakpoint on line 9
(salus) c
[breakpoint] main at examples/prototype.sal:9:5 (task 1, frame 1)
(salus) s
[step] total at examples/prototype.sal:5:5 (task 1, frame 2)
(salus) locals
  first: f64[mg] = 250 mg
  second: f64[mg] = 750 mg
(salus) bt
#0 total at examples/prototype.sal:5:5 (frame 2)
#1 main at examples/prototype.sal:9:5 (frame 1)
(salus) q
```

| 명령 | 동작 |
|---|---|
| `c` | 다음 중단점이나 프로그램 끝까지 실행한다. 처음에는 프로그램을 시작한다 |
| `s` / `n` / `o` | 안으로 들어가기 / 다음 문장 / 호출자로 나가기 |
| `b 행` | 그 행에 중단점을 건다. `b`만 치면 목록을 본다 |
| `b 행 hit N` · `hit >=N` · `hit %N` | N번째 방문에서, N번째부터, N번마다 멈춘다 |
| `b 행 if 식` | 식이 참일 때만 멈춘다. 횟수 조건과 함께 쓸 수 있다 |
| `d 행` | 중단점을 지운다 |
| `locals` / `bt` | 현재 프레임의 지역 변수 / 호출 스택 |
| `panic on` | 패닉이 나면 정리(소멸자 실행) 전에 멈춘다 |
| `watch 이름` | 보이는 `AtomicI32`의 값이 바뀌면, 바꾼 태스크에서 멈춘다 |
| `sources` | 여러 파일 프로그램의 파일 번호를 본다. 모듈의 중단점은 `b 파일번호:행` |
| `reload` | 저장한 소스의 함수 본문을 실행 중에 바꿔 넣는다 |
| `q` | 끝낸다 |

- 문자열과 보호 값은 변수 보기에서 `<masked>`로 가려진다. 디버거 화면에 환자 정보가 남지 않게 하기 위한 것이다.
- 튜플과 `Option` 같은 복합 값은 타입만 보이고 값은 `<opaque>`로 나온다(`maybe: Option<i32> = <opaque>`). 안의 값을 보려면 스칼라 지역 변수로 꺼내 둔다.
- 조건부 중단점 예: `b 4 hit 1 if n == 0`은 조건이 참인 첫 방문에서 멈춘다.
- 패닉이 난 순간의 값을 보려면 `panic on`을 먼저 입력한 뒤 `c`를 누른다.

### 실행 중에 함수 본문 바꾸기

중단점에서 멈춘 채로 소스의 함수 **본문**을 고쳐 저장하고 `reload`를 입력하면, 그 뒤에 시작하는 호출부터 새 본문이 실행된다. 이미 실행 중이던 호출은 원래 본문으로 끝난다. 함수 시그니처, 구조체 배치, import를 바꾼 경우에는 다시 시작해야 한다. [자세한 규칙](../usage.ko.md#디버깅-중-함수-본문-바꾸기)

### VS Code에서

**F5**로 시작하고, 줄 번호 옆을 눌러 중단점을 건다. 중단점을 우클릭해 조건과 히트 횟수를 넣는다. 변수·호출 스택·태스크 목록이 **실행 및 디버그** 보기에 나온다. 저장하면 본문 교체가 적용된다. [확장 설명서](../../editors/vscode/README.ko.md#중단점에서-값-확인하기)

## 실행 기록과 재생

실행을 한 번 기록해 두면, 나중에 같은 실행을 그대로 재생하고 디버거로 열 수 있다. "현장에서 한 번 일어난 실패"를 책상에서 다시 볼 때 쓴다.

```sh
salus run --record timeout.salrec examples/timeout.sal      # 실행하면서 기록한다
salus replay timeout.salrec --info                          # 기록의 요약을 본다(실행하지 않는다)
salus replay timeout.salrec                                 # 같은 실행을 재생한다
salus replay timeout.salrec --debug                         # 디버거에서 재생한다
```

```text
{"version":1,"engine":"ast","input":"empty","events":3}
```

재생은 실행 전에 소스와 입력이 기록과 같은지 확인하고, 실행 중에는 태스크 선택과 가상 시계가 기록과 일치하는지, 끝에서는 반환값이나 패닉 위치가 같은지 대조한다.

| 재생의 종료 코드 | 뜻 |
|---|---|
| 0 | 기록과 같은 정상 종료 |
| 1 | 기록된 패닉을 그대로 재현했다 |
| 2 | 키·소스·입력이 다르거나 재생이 기록과 어긋났다 |

### 입력이 있는 프로그램

기록에는 기본으로 프로그램이 읽은 입력의 **길이와 해시**만 들어간다. 재생할 때 같은 입력을 다시 준다.

| 상황 | 기록 | 재생 |
|---|---|---|
| 입력을 읽지 않음 | `run --record R.salrec app.sal` | `replay R.salrec` |
| 입력 파일을 읽음 | `run --record R.salrec --input in.txt app.sal` | `replay R.salrec --input in.txt` |
| 입력까지 기록에 담기 | `run --record R.salrec --embed-input --input in.txt app.sal` | `replay R.salrec` |

`--embed-input`은 읽은 원문을 기록 안에 넣는다. 합성 데이터에만 쓴다. 실제 환자 데이터를 기록에 담는 용도로 만든 기능이 아니다.

### 빌드한 실행 파일의 기록

`salus build`로 만든 실행 파일은 컴파일러와 소스 없이 스스로 기록한다.

```sh
salus build -o shift examples/cleanup_panic.sal
printf 'bed 1\n' > in.txt
./shift --record shift.salrec --input in.txt
salus replay shift.salrec --input in.txt        # 개발 장비에서 MIR 인터프리터로 재생한다
salus replay shift.salrec --input in.txt --debug
```

네이티브로 실행한 것을 인터프리터와 디버거로 다시 볼 수 있다. 패닉으로 끝난 실행은 파일·행·열까지 기록하므로, 재생하면 같은 자리에서 멈춘다.

### 기록 파일의 보호

- `.salrec`은 파일마다 새 난수로 인증·암호화한다(XChaCha20-Poly1305).
- 키는 처음 기록할 때 `$XDG_STATE_HOME/salus/record.key`(없으면 `~/.local/state/salus/record.key`)에 생긴다. **재생에는 같은 키가 필요하다.** 다른 장비에서 재생하려면 키도 함께 옮겨야 한다.
- 기록과 키는 소유자만 읽고 쓸 수 있게 만든다.
- 한 실행의 한도는 소비 입력 16 MiB, 이벤트 100만 건이다.

### 더 나아간 사용

디버그 세션 자체를 기록하기(`debug --record`), 본문을 바꾼 세션을 판마다 다시 재생하기(`--keep-sources`, `--sources-from`), 중단한 세션을 그 자리에서 이어 가기(`resume`), 원문 저장소 정리(`salus sources`)는 [사용법의 실행 기록 절](../usage.ko.md#실행을-기록하고-중단점에서-다시-열기)에 단계별로 있다.

## 어떤 도구를 쓸까

| 증상 | 먼저 써 볼 것 |
|---|---|
| 값이 예상과 다르다 | `salus debug`에서 `b 행`, `locals` |
| 특정 입력에서만 틀린다 | 조건부 중단점 `b 행 if 식`, 또는 그 입력으로 `#[test]` 추가 |
| 패닉이 난다 | `panic on` 후 `c`, 그 자리에서 `bt`와 `locals` |
| 가끔만 실패한다(태스크 순서) | `run --explore-schedules` → `debug --schedule-path` |
| 인터프리터와 빌드 결과가 다르다 | `salus test --engines=both`의 `E_TEST_DIFF` |
| 이미 일어난 실패를 다시 보고 싶다 | `--record`로 기록한 뒤 `replay --debug` |
