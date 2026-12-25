# 디버깅과 실행 기록

> **언어**: [English](debugging.md) | **한국어**

버그를 찾는 도구는 세 가지입니다. 실행 중인 프로그램을 멈춰 가며 살펴보는 **디버거**, 실행 순서에 따라 달라지는 버그를 찾는 **스케줄 탐색**([동시성](concurrency.ko.md#가능한-순서를-모두-찾아보기)), 이미 일어난 실행을 그대로 다시 돌리는 **실행 기록(recording)**입니다. 디버거와 리플레이(replay)는 모두 MIR 인터프리터 위에서 동작합니다.

![이중 실행 파이프라인 및 교차 검증](../images/diagrams/dual-execution-pipeline.ko.svg)

## 디버거

```sh
salus debug examples/prototype.sal
```

디버거 명령은 표준 입력으로 받고, 디버거의 출력은 표준 오류로 나갑니다. 프로그램의 출력은 표준 출력에 그대로 남습니다.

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
| `c` | 다음 중단점 또는 프로그램 끝까지 실행 (최초 호출 시 프로그램 시작) |
| `s` / `n` / `o` | 함수 내부로 들어가기(step in) / 다음 문장(next) / 호출자로 나가기(step out) |
| `b 행` | 해당 행에 중단점 설정 (`b`만 입력하면 중단점 목록 출력) |
| `b 행 hit N` · `hit >=N` · `hit %N` | N번째 방문 시, N번째부터, 또는 N번마다 일시 정지 |
| `b 행 if 식` | 식이 참일 때만 일시 정지 (히트 횟수 조건과 함께 사용 가능) |
| `d 행` | 중단점 삭제 |
| `locals` / `bt` | 현재 프레임의 지역 변수 / 호출 스택 출력 |
| `panic on` | 패닉 발생 시 스택 unwinding(소멸자 실행) 전에 일시 정지 |
| `watch 이름` | 보이는 `AtomicI32`의 값이 변경될 때 해당 태스크에서 일시 정지 |
| `sources` | 다중 파일 프로그램의 파일 번호 목록 출력 (다른 모듈의 중단점은 `b 파일번호:행`으로 설정) |
| `reload` | 실행 중 저장된 함수 본문 핫 리로드(hot-swap) |
| `q` | 종료 |

- 정지 및 단계 실행 메시지는 동시 실행을 추적할 수 있도록 현재 태스크와 프레임 번호(`(task 1, frame 1)`)를 함께 표시하며, CLI 디버거에 별도의 스레드 목록 명령은 없습니다.

- 문자열과 PHI 보호 값(`Phi<T>`)은 변수 보기에서 `<masked>`로 가려집니다(구조체·`Arc` 내부 문자열 포함; `--show-strings`는 일반 문자열만 표시하며 `Phi<T>`는 계속 가려집니다). 디버거 UI에 환자 정보가 노출되지 않도록 하기 위함입니다.
- `i64`·`u32`·`f32` 스칼라, 범위, 구조체, 열거형, `Option`, `Result`, 튜플, 고정 크기 배열, `Vec`, `Arc`는 `locals`에서 구조가 펼쳐져 표시되며, 필드가 없는 명목 마커·가드, 클로저, 불투명 런타임 리소스 및 `AtomicI32` 같은 불투명 동기화 기본 타입만 `<opaque>`로 표시됩니다.
- 조건부 중단점 예: `b 4 hit 1 if n == 0`은 조건이 참인 첫 번째 방문에서 멈춥니다.
- 패닉이 발생한 시점의 값을 확인하려면 먼저 `panic on`을 입력한 뒤 `c`를 입력합니다.

### 실행 중에 함수 본문 바꾸기

중단점에 멈춘 상태에서 소스 파일의 함수 **본문**을 수정·저장한 뒤 `reload`를 입력하면, 이후 시작하는 호출부터 새 본문이 실행됩니다. 이미 실행 중이던 호출은 원래 본문으로 완료됩니다. 함수 시그니처, 구조체 레이아웃, `import`를 변경한 경우에는 디버깅 세션을 다시 시작해야 합니다. [세부 규칙](../usage.ko.md#디버깅-중-함수-본문-바꾸기)

### VS Code에서 사용하기

**F5** 키로 디버깅을 시작하고, 줄 번호 옆을 클릭해 중단점을 설정합니다. 중단점을 우클릭하면 조건식과 히트 횟수를 지정할 수 있습니다. 변수, 호출 스택, 태스크 목록은 **실행 및 디버그** 보기에 표시됩니다. `salus.debug.reloadOnSave` 설정이 켜져 있으면(기본값 `false`; 수동 **수정한 함수 본문 적용** 명령도 제공) 파일을 저장할 때 함수 본문 핫 리로드가 자동으로 적용됩니다. [확장 설명서](../../editors/vscode/README.ko.md#중단점에서-값-확인하기)

## 실행 기록과 재생

실행을 한 번 기록해 두면, 나중에 동일한 실행을 그대로 리플레이하고 디버거로 열어 볼 수 있습니다. 현장에서 한 번 발생한 실패를 개발 환경에서 다시 재현할 때 유용합니다.

```sh
salus run --record timeout.salrec examples/timeout.sal      # 실행하면서 기록한다
salus replay timeout.salrec --info                          # 기록의 요약을 본다(실행하지 않는다)
salus replay timeout.salrec                                 # 같은 실행을 재생한다
salus replay timeout.salrec --debug                         # 디버거에서 재생한다
```

```text
{"version":1,"engine":"ast","input":"empty","events":3}
```

리플레이는 실행 전에 소스 코드와 입력이 기록과 일치하는지 확인하고, 실행 중에는 태스크 스케줄링과 가상 시계 틱(tick)이 일치하는지 검증하며, 종료 시에는 반환값이나 패닉 위치가 일치하는지 대조합니다.

| 리플레이 종료 코드 | 의미 |
|---|---|
| 0 | 기록과 일치하는 정상 종료 |
| 1 | 기록된 패닉을 그대로 재현함 |
| 2 | 키·소스·입력이 다르거나 리플레이가 기록과 불일치함 |

### 입력이 있는 프로그램

기록에는 기본적으로 프로그램이 읽은 입력의 **길이와 해시(hash)**만 저장됩니다. 리플레이할 때 동일한 입력을 다시 제공해야 합니다.

| 상황 | 기록 | 리플레이 |
|---|---|---|
| 입력을 읽지 않음 | `run --record R.salrec app.sal` | `replay R.salrec` |
| 입력 파일을 읽음 | `run --record R.salrec --input in.txt app.sal` | `replay R.salrec --input in.txt` |
| 입력을 기록에 포함 | `run --record R.salrec --embed-input --input in.txt app.sal` | `replay R.salrec` |

`--embed-input`은 프로그램이 읽은 원본 입력 텍스트를 기록 파일 내부에 직접 저장합니다. 이 옵션은 합성 데이터에만 사용해야 하며, 실제 환자 데이터를 기록에 담는 용도로 만들어지지 않았습니다.

### 빌드한 실행 파일에서 기록하기

`live_io` 바이너리 I/O를 사용하지 않는 프로그램의 비-`--release` `salus build` 실행 파일은 컴파일러나 소스 파일 없이도 스스로 실행을 기록할 수 있습니다. 반면 `--release` 실행 파일은 `[CL-01]`에 따라 실행 기록 기능을 제거하므로 `--record` 또는 `--embed-input` 전달 시 종료 코드 2로 거부합니다:

```sh
salus build -o shift examples/cleanup_panic.sal
printf 'bed 1\n' > in.txt
./shift --record shift.salrec --input in.txt
salus replay shift.salrec --input in.txt        # 개발 장비에서 MIR 인터프리터로 재생한다
salus replay shift.salrec --input in.txt --debug
```

네이티브 환경에서 실행한 기록을 이후 인터프리터와 디버거로 다시 살펴볼 수 있습니다. 패닉으로 종료된 실행은 파일·행·열 위치까지 함께 기록하므로, 리플레이 시 정확히 같은 위치에서 멈춥니다.

### 기록 파일의 보호

- 각 `.salrec` 파일은 매번 새 논스(nonce)를 사용해 인증 암호화(XChaCha20-Poly1305)됩니다.
- 암호화 키는 첫 기록 시 `$XDG_STATE_HOME/salus/record.key`(없으면 `~/.local/state/salus/record.key`)에 생성됩니다. **리플레이에는 동일한 키가 필요합니다.** 다른 장비에서 리플레이하려면 키 파일도 함께 옮겨야 합니다.
- 기록 파일과 키 파일은 소유자만 읽고 쓸 수 있는 권한으로 생성됩니다.
- 한 번의 실행당 한도는 소비 입력 16 MiB, 이벤트 100만 건입니다.

### 고급 사용법

디버그 세션 자체를 기록하기(`debug --record`), 함수 본문을 수정한 세션을 리비전별로 다시 리플레이하기(`--keep-sources`, `--sources-from`), 중단된 세션을 그 자리에서 이어서 실행하기(`resume`), 소스 저장소(source store) 관리하기(`salus sources`)는 [CLI 사용법의 실행 기록 절](../usage.ko.md#실행을-기록하고-중단점에서-다시-열기)에서 단계별로 안내합니다.

## 상황별 도구 선택

| 증상 | 먼저 시도할 방법 |
|---|---|
| 값이 예상과 다름 | `salus debug`에서 `b 행`과 `locals` 실행 |
| 특정 입력에서만 실패함 | 조건부 중단점 `b 행 if 식` 설정 또는 해당 입력에 대한 `#[test]` 추가 |
| 패닉이 발생함 | `panic on` 입력 후 `c` 실행, 이어서 `bt`와 `locals`로 상태 확인 |
| 간헐적으로만 실패함 (태스크 순서) | `run --explore-schedules` → `debug --schedule-path` |
| 인터프리터와 네이티브 빌드 결과가 다름 | `salus test --engines=both`로 `E_TEST_DIFF` 확인 |
| 이미 발생한 실패를 다시 살펴보고 싶음 | `--record`로 기록한 뒤 `replay --debug`로 열기 |
