# 동시성

> **언어**: [English](concurrency.md) | **한국어**

Salus의 동시성은 **스코프에 묶인 태스크**를 기본으로 한다. 태스크는 자기를 만든 스코프보다 오래 살 수 없고, 스코프는 안에서 시작한 일이 모두 끝나야 끝난다. 시제품은 이 실행을 **결정적**으로 만든다. 같은 소스·입력·스케줄이면 언제나 같은 순서로 실행되므로, 순서에 따라 달라지는 버그를 찾고 그대로 재현할 수 있다.

![구조적 동시성, 가상 시계 및 CPU 워커 풀](../images/diagrams/structured-concurrency.ko.svg)

| 하려는 일 | 쓰는 것 |
|---|---|
| 대기(I/O·타이머)가 필요한 비동기 작업(채널, 시간)을 동시에 진행 | `s.spawn(비동기 함수 호출)` |
| 독립적인 계산을 여러 CPU에서 실행 | `s.spawn_parallel(함수 호출, 우선순위)` |
| 태스크끼리 값을 주고받기 | `Channel<i32>` |
| 기한을 넘기면 취소 | `task::timeout_at(틱, …)` |
| 여러 태스크가 함께 보는 정수 | `AtomicI32` |
| 차례로 도착하는 항목을 하나씩 처리 | `for await 항목 in 생산자` |
| 값을 가지고 나중에 실행할 일(서버 콜백용. 지금은 쓸 자리가 거의 없다) | `async move { … }` |
| 값 하나를 여러 소유자가 함께 쓰기 | `Arc<T>` |

## 태스크와 채널

```salus
module relay;

async fn produce(ch: Channel<i32>, value: i32) {
    ch.send(value).await;               // 버퍼가 가득 차면 여기서 기다린다
}

async fn main() {
    let ch = channel::bounded(1);       // 한 칸짜리 버퍼
    task::scope(async |s| {
        s.spawn(produce(ch, 7));
        let received = ch.recv().await; // 값이 올 때까지 기다린다
        io::println(received);
    }).await;                           // 스코프 안의 태스크가 모두 끝나야 지나간다
}
```

```text
7
```

- 기다릴 수 있는 함수는 `async fn`으로 선언하고, 기다리는 자리에 `.await`를 쓴다. 어디서 실행이 다른 태스크로 넘어갈 수 있는지 호출부에서 보인다.
- `task::scope(async |s| { … }).await` 안에서 `s.spawn(…)`으로 태스크를 시작한다.
- 채널은 현재 `i32` 값을 나른다(`Channel<i32>`). 다른 타입을 보내면 `E_TYPE`이다.
- 기다리는 태스크를 깨울 실행이 하나도 남지 않으면(교착) 실행 중 `E_RUNTIME`으로 알린다.

## 비동기 순회

`for await`는 생산자의 `async fn next(&self) -> Option<T>`를 차례로 기다려, `Some`의 항목으로 본문을 실행하고 `None`에서 끝난다.

```salus
module feed;

struct Ticks {
    start: i32;
    limit: i32;

    async fn next(&self) -> Option<i32> {
        let now = time::now();
        let n = now - self.start;
        time::sleep_until(now + 1).await;       // 다음 항목이 준비될 때까지 기다린다
        if n == self.limit { None } else { Some(n) }
    }
}

async fn main() {
    var total: i32 = 0;
    for await n in (Ticks { start: time::now(), limit: 3 }) {
        total += n;
        io::println(n);
    }
    io::println(f"total {total} at tick {time::now()}");
}
```

```text
0
1
2
total 3 at tick 4
```

- 생산자 식은 한 번만 평가하고, 순회가 끝나면 해제한다. 구조체 리터럴을 바로 쓸 때는 예제처럼 괄호로 감싼다.
- 한 항목의 본문이 끝난 뒤에 다음 항목을 기다린다. 항목을 동시에 처리하지 않는다.
- 항목이 `Result`면 본문에서 `?`나 패턴으로 처리한다. `break`, `continue`, `return`도 쓸 수 있다.
- `(item, n)`처럼 튜플 패턴으로 항목을 바로 분해할 수 있다.

## 소유 퓨처

**지금은 쓸 자리가 거의 없는 기능이다.** 소유 퓨처는 서버가 메시지마다 핸들러를 부르고, 핸들러가 돌려준 일을 나중에 실행하는 구조를 위한 것이다. 그때 퓨처가 바깥 값을 빌리고 있으면 핸들러가 끝난 뒤 가리킬 곳이 없으므로, 퓨처가 값을 소유해야 한다. 설계의 MLLP 서버 예제가 이 모양을 쓴다([05 §5.2](../05-network-hl7.ko.md#52-hl7-v2)). 그런데 콜백을 등록하는 서버 API(`std.net`, `med.hl7`)는 아직 없고, `s.spawn(…)`도 소유 퓨처를 받지 않는다. 지금 할 수 있는 것은 퓨처를 지역에 담았다가 같은 함수 안에서 기다리는 것뿐이며, 이는 `async fn`을 부르고 바로 기다리는 것과 결과가 같다. 일을 동시에 진행하려면 위의 [태스크와 채널](#태스크와-채널)을 쓴다.

`let pending = async move { time::sleep_until(3).await; value };`는 본문이 사용할 바깥 바인딩만 캡처한다. 소유 값은 블록을 만들 때 이동하고 복사 가능한 값은 그 시점에 복사한다. 본문은 `pending.await`가 실행될 때 시작한다. 퓨처는 한 번만 기다릴 수 있다. `let _ = pending;`으로 아직 실행하지 않은 퓨처를 폐기하는 경우 캡처만 해제한다. 본문에서 `return`과 `?`는 그 퓨처에서 반환한다.

퓨처는 블록마다 고유한 추론 타입을 가진다. 지역에 저장하거나, 타입을 추론하는 클로저에 넘기거나, 동기 `move` 클로저의 결과로 돌려줄 수 있다. 대여 중인 참조는 캡처할 수 없다. `s.spawn(…)`은 기존대로 직접 비동기 함수 호출을 받는다. [소유·취소 및 원문 대조](../prereg/p1a-doc-typecheck.ko.md#소유-async-move-퓨처)

## 공유 소유 핸들

`Arc::new(value)`는 값을 공유 상자로 옮긴다. `handle.clone()`은 같은 상자를 가리키는 별도 소유 핸들을 만든다. `let moved = handle`은 핸들 하나를 이동하며, 마지막 핸들을 해제할 때 페이로드를 한 번 소멸시킨다. `Arc<T>`의 타입 인자는 값의 명목 타입을 유지한다.

핸들에서 페이로드의 `&self` 메서드를 호출할 수 있다. 비동기 공유 메서드는 호출 자리에서 곧바로 기다리며, 임시 핸들도 대기가 끝날 때까지 유지된다. 페이로드의 직접 필드 접근, 값 수신자, `&mut self`, 메서드에서 빠져나가는 대여는 지원 범위 밖이다. 동기 `move` 클로저는 Arc 핸들을 소유하고 호출마다 `clone()`으로 새 핸들을 만들 수 있다. `async move`는 자신이 사용할 핸들을 소유한다.

```salus
module shared;

struct Config {
    name: str;
    ~Config() { trace::audit("drop-config"); }

    fn label(&self) -> str { self.name }
}

async fn main() {
    let first = Arc::new(Config { name: "ward-a" });
    let second = first.clone();
    io::println(first.label());
    let pending = async move {
        time::sleep_until(2).await;
        second.label()
    };
    io::println("created");
    io::println(pending.await);
    io::println("done");
}
```

```text
ward-a
created
ward-a
done
audit:drop-config
```

`second`는 `async move` 블록이 가져갔고, `first`는 `main`이 끝날 때 해제된다. 두 핸들이 모두 사라진 뒤에 `Config`의 소멸자가 한 번 실행된다.

이 시제품의 태스크 제출은 기존 전달 규칙을 적용한다. `s.spawn`과 `s.spawn_parallel`에 Arc 핸들이나 Arc를 포함한 집합체를 보낼 수 없다. [소유권·스레드 경계와 원문 대조](../prereg/p1a-doc-typecheck.ko.md#arc의-공유-소유권)

## CPU 잡

채널이나 시간을 기다리지 않는 순수한 계산은 CPU 잡으로 제출한다. 네이티브 실행 파일에서는 실제 워커 스레드에서 동시에 돈다.

```salus
module tiles;

fn tile_total(tile: [i32; 4]) -> i32 {
    var total: i32 = 0;
    for value in tile {
        total += value;
    }
    total
}

async fn main() {
    task::scope(async |s| {
        s.spawn_parallel(tile_total([1, 2, 3, 4]), task::Priority::Low);
        s.spawn_parallel(tile_total([10, 20, 30, 40]), task::Priority::High);
        let first = s.join_next().await;    // 먼저 제출한 잡의 결과
        let second = s.join_next().await;
        io::println(f"{first}, {second}");
    }).await;
}
```

```text
10, 100
```

- 우선순위는 `task::Priority::Low`, `Normal`, `High`다. 생략하면 `Normal`이다. 우선순위는 **시작 순서**에 영향을 준다.
- `s.join_next().await`는 끝난 순서가 아니라 **제출한 순서**로 결과를 돌려준다. 그래서 워커 수가 달라져도 출력이 같다.
- 잡 함수는 출력·입력 같은 외부 효과를 쓸 수 없다. 쓰면 제출 위치에 `E_TYPE`이 난다.

빌드한 실행 파일은 실행할 때 워커 수를 고를 수 있다.

```sh
salus build -o tiles tiles.sal
./tiles                       # 첫 잡에서 워커를 최대 4개까지 자동으로 시작한다
./tiles --job-workers 0       # 워커 없이 순차로 실행한다(참조 실행)
./tiles --job-workers 8       # 고정 크기 풀(1~64)
./tiles --job-stats           # 워커별 처리 건수를 표준 오류에 쓴다
```

잡을 너무 잘게 나누면 순차 실행보다 느려진다. Apple M1 실측에서 4096×1024 영상 집계는 256행씩 묶은 4워커가 순차보다 약 2.7배 빨랐지만, 512×256 영상을 4행씩 128개 잡으로 나누면 오히려 느렸다. 입력 길이를 모르는 스트림에서 미회수 잡 수를 제한하는 방법은 [`examples/windowed_jobs.sal`](../../examples/windowed_jobs.sal)에, 측정 조건은 [CPU 잡 검토 기록](../prereg/thread-pool-jobs.ko.md)에 있다.

## 가상 시계와 타임아웃

시제품의 시간은 실제 시계가 아니라 **가상 틱**이다. 실행할 수 있는 태스크가 모두 기다릴 때만 시계가 다음 기한으로 넘어간다. 그래서 타임아웃 시험이 실제로 기다리지 않고 즉시, 항상 같은 결과로 끝난다.

```salus
module deadline;

struct Guard {
    ~Guard() { trace::audit("drop-child"); }    // 취소되어도 소멸자는 실행된다
}

async fn delayed() {
    let guard = Guard {};
    time::sleep_until(5).await;                 // 틱 5까지 잔다
    io::println("late");
}

async fn main() {
    let completed = task::timeout_at(3, async |s| {
        s.spawn(delayed());
    }).await;                                   // 틱 3에 기한이 지나 자식을 취소한다
    if !completed {
        io::println("timeout");
    }
}
```

```text
audit:drop-child
timeout
```

`task::timeout_at(틱, …)`은 스코프가 기한 안에 끝나면 `true`, 기한이 지나 안의 태스크를 취소했으면 `false`를 돌려준다. 취소된 태스크가 가진 값도 소멸자를 거쳐 정리된다. 위 예제에서 `late`는 출력되지 않는다.

## 함께 보는 값과 실행 순서

`AtomicI32`는 여러 태스크가 함께 읽고 쓰는 정수다. 읽기와 쓰기 하나하나는 원자적이지만, **읽고 나서 쓰는 사이**에 다른 태스크가 끼어들 수 있다.

```salus
module counter;

fn increment(cell: AtomicI32) {
    let previous = cell.load();
    cell.store(previous + 1);       // 읽기와 쓰기 사이에 다른 태스크가 들어올 수 있다
}

async fn update(cell: AtomicI32) {
    increment(cell);
}

async fn main() -> i32 {
    let cell = AtomicI32::new(0);
    task::scope(async |s| {
        s.spawn(update(cell));
        s.spawn(update(cell));
    }).await;
    let count = cell.load();
    assert(count == 2);
    count
}
```

기본 스케줄로 실행하면 이 프로그램은 아무 문제 없이 2를 돌려준다(`salus run --trace-result`로 보면 `result i32:2`). 하지만 두 태스크가 모두 0을 읽은 뒤에 쓰는 순서가 있고, 그때는 단언이 실패한다.

### 가능한 순서를 모두 찾아보기

`--explore-schedules`는 태스크가 선택될 수 있는 순서를 바꿔 가며 프로그램을 여러 번 실행한다. 저장소에 같은 예제가 있다.

```sh
salus run --engine mir --explore-schedules examples/lost_update.sal
```

실패하는 순서를 찾으면 종료 코드 1로 끝나고, 표준 출력의 JSON 보고서에 그 순서를 가리키는 경로(`failure.schedulePath`)가 들어 있다.

| 보고서의 `status` | 종료 코드 | 뜻 |
|---|---|---|
| `complete` | 0 | 이 입력에서 가능한 순서를 모두 실행했고 실패가 없었다 |
| `panic` | 1 | 실패하는 순서를 찾았다. `failure`에 위치와 재현 경로가 있다 |
| `limited` | 3 | 한도에 걸려 다 보지 못했다. `--max-schedules N`(기본 256), `--schedule-depth N`(기본 8)으로 늘린다 |

### 찾은 순서를 그대로 재현하기

보고서의 경로를 `--schedule-path`에 주면 그 순서로만 실행한다. 디버거에서도 같은 순서로 멈춰 볼 수 있다.

```sh
path='v1.0/2.0/3.0/3.1/2.1/2.2/2.2/2'
salus run --engine mir --schedule-path "$path" examples/lost_update.sal     # 같은 실패를 재현한다
salus debug --schedule-path "$path" examples/lost_update.sal                # 디버거에서 panic on, c, locals
```

경로는 소스·입력이 같을 때만 같은 실행을 가리킨다. 탐색에 `--fingerprint`를 더하고 재현에 `--expect-replay 식별값`을 주면 소스나 입력이 달라졌을 때 실행 전에 거부한다. VS Code에서는 **태스크 스케줄 탐색** 명령이 같은 일을 하고, 고른 결과를 바로 디버거로 연다. [확장 설명서](../../editors/vscode/README.ko.md#태스크-실행-순서에-따라-달라지는-오류-찾기)

미리 정의된 순서 몇 가지는 이름으로 고를 수 있다: `--schedule receiver-first`(기본), `sender-first`, `deadline-first`, `store-first`, `load-first`. `--trace-tasks`를 주면 태스크의 생성·대기·재개가 표준 오류에 나온다.

## 지금의 한계

- 채널이 나르는 값은 `i32`뿐이다.
- `Arc` 핸들은 태스크(`s.spawn`, `s.spawn_parallel`)로 넘길 수 없다. 한 태스크 안에서 소유권을 나누는 데까지만 쓴다.
- 비동기 함수를 부르고 기다리지 않으면 `E_TYPE`이다. 바로 `.await`하거나 스코프에서 `spawn`한다. 일부러 버릴 때는 `let _ = f(…);`로 적으며, 이때 함수 본문은 실행되지 않는다. 소유 퓨처를 이름에 묶어 두고 기다리지 않는 것도 `E_TYPE`이다.
- 시간은 가상 틱이다. 실제 시계, 네트워크, 파일 입출력과 연결한 비동기는 아직 없다.
- 태스크에 참조(`&`)를 넘길 수 없다. 값이나 채널·`AtomicI32` 같은 공유 핸들을 넘긴다.
- 스케줄 탐색은 협력 태스크의 선택 지점을 다룬다. 네이티브 워커 스레드의 실제 타이밍을 모두 탐색하는 것은 아니다. CPU 잡은 외부 효과를 금지하고 결과를 제출 순서로 돌려주는 규칙으로 결과가 워커 수에 따라 달라지지 않게 한다.

자세한 실행 예와 추적 출력은 [사용법](../usage.ko.md#채널의-수신-순서-확인하기)의 채널·CPU 잡·가상 시계·원자 연산 절에 있다.
