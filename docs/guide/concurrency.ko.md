# 동시성

> **언어**: [English](concurrency.md) | **한국어**

Salus의 동시성은 **스코프에 묶인 태스크(scoped task)**를 기본 모델로 합니다. 태스크는 자신을 생성한 스코프보다 오래 살아남을 수 없으며, 스코프는 내부에서 시작한 모든 작업이 완료되어야 종료됩니다. 프로토타입은 이러한 실행을 **결정적(deterministic)**으로 보장합니다. 소스 코드, 입력, 스케줄이 같으면 항상 동일한 순서로 실행되므로, 실행 순서에 따라 달라지는 버그를 찾아내고 그대로 재현할 수 있습니다.

![구조적 동시성, 가상 시계 및 CPU 워커 풀](../images/diagrams/structured-concurrency.ko.svg)

| 하려는 일 | 사용하는 구문 |
|---|---|
| 대기가 필요한 비동기 작업(채널, 타이머)의 동시 실행 | `s.spawn(비동기 함수 호출)` |
| 독립적인 연산을 여러 CPU 코어에서 병렬 실행 | `s.spawn_parallel(함수 호출, 우선순위)` |
| 태스크 간 값 교환 | `Channel<T>` (`Channel<i32>`, `Channel<str>` 등) |
| 패닉 포이즈닝(poisoning)을 포함한 공유 가변 상태 잠금 | `Mutex<T>` / `RwLock<T>` (`LockError`) |
| 재시작 예산 기반 자식 태스크 감독 | `task::supervise` |
| 제한 시간 초과 시 작업 취소 | `task::timeout_at(틱, …)` |
| 여러 태스크가 함께 읽고 쓰는 정수 공유 | `AtomicI32` |
| 순차적으로 도착하는 항목을 하나씩 처리 | `for await 항목 in 생산자` |
| 값을 소유한 채 나중에 실행할 지연 작업(서버 콜백용으로, 현재는 활용처가 거의 없습니다) | `async move { … }` |
| 단일 값을 여러 소유자가 공유 | `Arc<T>` |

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

- 대기할 수 있는 함수는 `async fn`으로 선언하고, 대기 지점에 `.await`를 붙입니다. 이를 통해 호출 지점에서 실행 흐름이 다른 태스크로 넘어갈 수 있는 위치를 명확히 파악할 수 있습니다.
- `task::scope(async |s| { … }).await` 블록 안에서 `s.spawn(…)`으로 태스크를 시작합니다.
- 채널은 타입 매개변수화된 `Channel<T>`(`i32`, `f64`, `str` 등, `channel::bounded::<T>(용량)` 또는 `channel::bounded(용량)`)를 지원합니다. 호환되지 않는 타입을 전송하면 `E_TYPE` 오류가 발생합니다.
- 대기 중인 태스크를 깨울 실행 가능한 태스크가 하나도 남지 않으면(교착 상태, deadlock) 런타임에 `E_RUNTIME` 오류가 보고됩니다.

## 비동기 순회

`for await`는 생산자(producer)의 `async fn next(&self) -> Option<T>`를 차례로 `await`하며, `Some`에 담긴 항목으로 루프 본문을 실행하고 `None`을 만나면 순회를 마칩니다.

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

- 생산자 식은 한 번만 평가하며, 순회가 끝나면 해제됩니다. 위 예제처럼 구조체 리터럴을 직접 작성할 때는 괄호로 감싸야 합니다.
- 현재 항목의 본문이 완료된 뒤에야 다음 항목을 기다립니다. 항목들을 동시에 병렬 처리하지는 않습니다.
- 항목이 `Result` 타입이면 본문 안에서 `?`나 패턴 매칭으로 처리합니다. `break`, `continue`, `return`도 사용할 수 있습니다.
- `(item, n)`과 같은 튜플 패턴으로 항목을 바로 분해할 수 있습니다.

## Owned Future

**현재는 활용처가 거의 없는 기능입니다.** owned Future는 서버가 메시지마다 핸들러를 호출하고, 핸들러가 반환한 작업을 나중에 실행하는 아키텍처를 위해 설계되었습니다. 이때 Future가 외부 값을 borrow하고 있으면 핸들러가 반환된 뒤에 참조 대상이 유효하지 않게 되므로, Future가 값을 직접 소유해야 합니다. 설계 문서의 MLLP 서버 예제가 이 패턴을 사용합니다([05 §5.2](../05-network-hl7.ko.md#52-hl7-v2)). 그러나 콜백을 등록하는 서버 API(`std.net`, `med.hl7`)는 아직 구현되지 않았으며, `s.spawn(…)`도 owned Future를 받지 않습니다. 지금 할 수 있는 것은 Future를 지역 변수에 저장했다가 같은 함수 안에서 `await`하는 것뿐이며, 이는 `async fn`을 호출하고 즉시 `await`하는 것과 결과가 같습니다. 작업을 동시에 실행하려면 위의 [태스크와 채널](#태스크와-채널)을 사용합니다.

`let pending = async move { time::sleep_until(3).await; value };`는 본문이 참조하는 외부 바인딩만 캡처합니다. 소유 값은 블록 생성 시점에 이동(move)하며, 복사 가능한 값은 그 시점에 복사됩니다. 본문은 `pending.await`가 실행될 때 시작됩니다. Future는 한 번만 `await`할 수 있습니다. `let _ = pending;`으로 아직 실행하지 않은 Future를 폐기하면 캡처한 값만 해제됩니다. 본문 안의 `return`과 `?`는 해당 Future에서 반환합니다.

각 `async move` 블록은 고유한 추론 타입을 가집니다. 지역 변수에 저장하거나, 타입이 추론되는 클로저에 전달하거나, 동기 `move` 클로저의 결과로 반환할 수 있습니다. borrow된 참조는 캡처할 수 없습니다. `s.spawn(…)`은 기존과 마찬가지로 직접 비동기 함수 호출만 인자로 받습니다. [소유·취소 및 원문 대조](../prereg/p1a-doc-typecheck.ko.md#소유-async-move-퓨처)

## 공유 소유 핸들

`Arc::new(value)`는 값을 참조 카운팅 공유 래퍼(`Arc<T>`)로 이동시킵니다. `handle.clone()`은 같은 공유 래퍼를 가리키는 별도의 소유 핸들을 생성합니다. `let moved = handle`은 핸들 하나를 이동하며, 마지막 핸들이 해제될 때 페이로드의 소멸자가 한 번 실행됩니다. `Arc<T>`의 타입 인자는 값의 nominal 타입을 유지합니다.

핸들을 통해 페이로드의 `&self` 메서드를 호출할 수 있습니다. 비동기 공유 메서드는 호출 지점에서 곧바로 `await`되며, 임시 핸들도 대기가 끝날 때까지 유지됩니다. 페이로드의 직접 필드 접근, 값 리시버(`self`), `&mut self`, 메서드 밖으로 탈출하는 borrow는 지원 범위 밖입니다. 동기 `move` 클로저는 `Arc` 핸들을 소유한 채 호출할 때마다 `clone()`으로 새 핸들을 생성할 수 있습니다. `async move` 블록은 자신이 사용하는 핸들을 직접 소유합니다.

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

`second`는 `async move` 블록이 소유권을 가져갔고, `first`는 `main`이 반환될 때 해제됩니다. 두 핸들이 모두 사라진 뒤에 `Config`의 소멸자가 한 번 실행됩니다.

태스크 제출(`s.spawn`·`s.spawn_parallel`·`task::supervise`)은 `T`가 `Send`와 `Sync`를 모두 만족할 때(예: `Arc<Mutex<T>>`) `Arc<T>` 핸들을 전달할 수 있습니다. `Send`를 만족하는 이동 전용(move-only) 값(이동 전용 구조체·`Vec`·락·`Cell<T>` 및 `Arc`를 필드로 포함한 비-`Arc` 구조체 포함)은 세 경로 모두에서 `E_MOVE`로, 소유권이 없거나 복사 가능한 비-`Send` 타입(예: 직접 원시 포인터, 포인터를 담은 `Channel`/배열, `Send` 또는 `Sync`를 만족하지 않는 `Arc<T>` 페이로드, `&str`)은 컴파일 타임에 `E_TYPE`으로 거부됩니다. 비-`Arc` 이동 전용이면서 동시에 비-`Send`인 값(락 가드인 `MutexGuard`·`RwLockReadGuard`·`RwLockWriteGuard`뿐 아니라 `Cell<*const T>`·원시 포인터 등 비-`Send` 필드를 포함한 이동 전용 구조체 포함)은 `s.spawn_parallel`이 `Send`를 먼저 검사해 `E_TYPE`으로 거부하고, `s.spawn`과 `task::supervise`는 이동 전용 소유권을 먼저 검사해 `E_MOVE`로 거부합니다. [소유권·스레드 경계와 원문 대조](../prereg/p1a-doc-typecheck.ko.md#arc의-공유-소유권)

## CPU job

채널이나 타이머를 기다리지 않는 순수 계산은 병렬 CPU job으로 제출합니다. 네이티브 실행 파일에서는 실제 워커 스레드에서 동시에 실행됩니다.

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

- 우선순위는 `task::Priority::Low`, `Normal`, `High`이며 기본값은 `Normal`입니다. 우선순위는 **시작 순서**에 영향을 줍니다.
- `s.join_next().await`는 완료 순서가 아니라 **제출한 순서**로 결과를 반환합니다. 따라서 워커 수가 달라져도 출력 결과는 같습니다.
- CPU job 함수는 입출력과 같은 외부 효과를 사용할 수 없습니다. 이를 위반하면 제출 지점에서 `E_TYPE` 오류가 발생합니다.
- 스코프당 미회수 CPU job 수와 네이티브 워커 풀 대기 큐 상한은 최대 **`256`건**(`kJobLimit`)입니다. 이 큐 한도를 넘기면 무제한으로 대기열을 늘리지 않고 fail-closed로 중단합니다.

빌드된 실행 파일은 실행 시점에 워커 수를 지정할 수 있습니다.

```sh
salus build -o tiles tiles.sal
./tiles                       # 첫 잡에서 워커를 최대 4개까지 자동으로 시작한다
./tiles --job-workers 0       # 워커 없이 순차로 실행한다(참조 실행)
./tiles --job-workers 8       # 고정 크기 풀(1~64)
./tiles --job-stats           # 워커별 처리 건수를 표준 오류에 쓴다
```

CPU job을 너무 잘게 나누면 순차 실행보다 느려집니다. Apple M1 실측에서 4096×1024 영상 집계는 256행씩 묶은 4개 워커가 순차 실행보다 약 2.7배 빨랐지만, 512×256 영상을 4행씩 128개 job으로 나누었을 때는 오히려 더 느렸습니다. 입력 길이를 알 수 없는 스트림에서 아직 회수하지 않은 job 수를 제한하는 방법은 [`examples/windowed_jobs.sal`](../../examples/windowed_jobs.sal)에서, 측정 조건은 [CPU job 검토 기록](../prereg/thread-pool-jobs.ko.md)에서 확인할 수 있습니다.

## 가상 시계와 타임아웃

프로토타입의 시간은 실제 시계가 아니라 **가상 시계 틱(tick)**입니다. 실행 가능한 태스크가 모두 대기 상태일 때만 시계가 다음 기한으로 넘어갑니다. 따라서 타임아웃 테스트가 실제로 대기하지 않고 즉시 끝나며, 항상 같은 결과를 냅니다.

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

`task::timeout_at(틱, …)`은 스코프가 기한 내에 완료되면 `true`를, 기한이 지나 내부 태스크를 취소했으면 `false`를 반환합니다. 취소된 태스크가 보유한 값도 소멸자를 거쳐 정리됩니다. 위 예제에서 `late`는 출력되지 않습니다.

## 공유 값과 실행 순서

`AtomicI32`는 여러 태스크가 함께 읽고 쓰는 정수입니다. 개별 읽기와 쓰기 연산은 원자적이지만, **값을 읽은 뒤 다시 쓰는 사이**에 다른 태스크가 끼어들 수 있습니다.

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

기본 스케줄로 실행하면 이 프로그램은 문제없이 `2`를 반환합니다(`salus run --trace-result`로 실행하면 `result i32:2`가 출력됩니다). 그러나 두 태스크가 모두 `0`을 읽은 뒤에 값을 쓰는 스케줄 순서도 존재하며, 이 경우에는 assertion이 실패합니다.

### 가능한 순서를 모두 찾아보기

`--explore-schedules`는 태스크가 선택될 수 있는 스케줄 순서를 바꾸어 가며 프로그램을 여러 번 실행합니다. 저장소에 동일한 예제가 포함되어 있습니다.

```sh
salus run --engine mir --explore-schedules examples/lost_update.sal
```

실패하는 순서를 찾으면 종료 코드 1로 종료되며, 표준 출력의 JSON 보고서에 해당 순서를 가리키는 경로(`failure.schedulePath`)가 포함됩니다.

| 보고서의 `status` | 종료 코드 | 의미 |
|---|---|---|
| `complete` | 0 | 이 입력에서 가능한 모든 실행 순서를 탐색했으며 실패가 없었습니다 |
| `panic` | 1 | 실패하는 순서를 찾았습니다. `failure`에 위치와 재현 경로가 기록됩니다 |
| `limited` | 3 | 한도에 걸려 탐색을 마치지 못했습니다. `--max-schedules N`(기본 256), `--schedule-depth N`(기본 8)으로 늘릴 수 있습니다 |

### 찾은 순서를 그대로 재현하기

보고서의 경로를 `--schedule-path`에 전달하면 해당 순서로만 실행합니다. 디버거에서도 동일한 순서로 중단해 확인할 수 있습니다.

```sh
path='v1.0/2.0/3.0/3.1/2.1/2.2/2.2/2'
salus run --engine mir --schedule-path "$path" examples/lost_update.sal     # 같은 실패를 재현한다
salus debug --schedule-path "$path" examples/lost_update.sal                # 디버거에서 panic on, c, locals
```

스케줄 경로는 소스와 입력이 같을 때만 동일한 실행을 가리킵니다. 탐색 시 `--fingerprint`를 추가하고 재현 시 `--expect-replay 실행 식별자(fingerprint)`를 지정하면, 소스나 입력이 달라졌을 때 실행 전에 거부합니다. VS Code에서는 **태스크 스케줄 탐색** 명령이 같은 역할을 하며, 선택한 결과를 디버거에서 바로 엽니다. [확장 설명서](../../editors/vscode/README.ko.md#태스크-실행-순서에-따라-달라지는-오류-찾기)

미리 정의된 스케줄 몇 가지는 이름으로 선택할 수 있습니다: `--schedule receiver-first`(기본값), `sender-first`, `deadline-first`, `store-first`, `load-first`. `--trace-tasks` 옵션을 주면 태스크의 생성·대기·재개 내역이 표준 오류로 출력됩니다.

## 지금의 한계

- 채널은 제네릭(`Channel<T>`: `i32`, `f64`, `str` 등)을 지원합니다.
- `Arc<T>` 핸들은 `T`가 `Send`와 `Sync`를 모두 만족하는 경우(예: `Arc<Mutex<T>>`) 태스크(`s.spawn`·`s.spawn_parallel`·`task::supervise`)로 전달할 수 있습니다. `Send` 이동 전용 인자(`Arc`를 포함한 비-`Arc` 복합 타입 포함)는 세 경로 모두에서 `E_MOVE`로, 소유권이 없거나 복사 가능한 비-`Send`/`Sync` 타입(직접 원시 포인터, 포인터를 담은 채널/배열, 비-`Send`/`Sync` `Arc` 페이로드, `&str`)은 세 경로 모두에서 `E_TYPE`으로 거부되며, 비-`Arc` 이동 전용이자 비-`Send`인 값(락 가드뿐 아니라 `Cell<*const T>`·원시 포인터 등 비-`Send` 필드를 포함한 이동 전용 구조체 포함)은 `s.spawn_parallel`에서 `E_TYPE`, `s.spawn`·`task::supervise`에서 `E_MOVE`로 거부됩니다.
- 비동기 함수를 호출하고 `await`하지 않으면 `E_TYPE` 오류가 발생합니다. 바로 `.await`하거나 스코프 내에서 `spawn`해야 합니다. 의도적으로 폐기할 때는 `let _ = f(…);`로 작성하며, 이 경우 함수 본문은 실행되지 않습니다. owned Future를 변수에 바인딩해 두고 `await`하지 않는 경우에도 `E_TYPE` 오류가 발생합니다.
- 결정론적 시뮬레이션 시간은 가상 시계 틱(tick) 기반입니다. `LiveIo` / 스케줄러를 통한 프로토타입 비동기 소켓 폴링(`salus.net`)은 구현되어 있으나, 고수준 비동기 파일 스트림과 P3 임상 네트워크 스택은 아직 구현되지 않았습니다.
- 태스크에 참조(`&`)를 전달할 수 없습니다. 값이나 채널·`AtomicI32` 같은 공유 핸들을 전달해야 합니다.
- 대기 중인 CPU job은 스코프당 미회수 작업 및 풀 큐 항목 기준 **`256`건**(`kJobLimit`)으로 제한됩니다.
- 상호 배제와 읽기/쓰기 잠금은 `Mutex<T>`·`RwLock<T>`를 사용합니다(일반적으로 `Arc<Mutex<T>>` / `Arc<RwLock<T>>`로 공유). 잠금 획득은 `Result<Guard, LockError>`를 반환하며 세 엔진 모두에서 `Mutex<T>`는 보유 중 패닉 시, `RwLock<T>`는 쓰기 가드(`WriteGuard`) 보유 중 패닉 unwinding으로 종료할 때 포이즈닝(poisoning) 상태로 전환됩니다(`CL-44`; 읽기 가드 패닉에서는 포이즈닝되지 않습니다).
- `task::supervise`는 AST·MIR·네이티브 세 엔진에서 재시작 예산을 두고 자식 태스크를 감독하며, 비-`Send` 및 비-`Arc` 이동 전용 인자는 컴파일 타임에 거부합니다(`E_MOVE` / `E_TYPE`).
- 스케줄 탐색은 협력 태스크(cooperative task)의 선택 지점을 다루며, 네이티브 워커 스레드의 실제 타이밍 인터리빙을 모두 탐색하지는 않습니다. CPU job은 외부 효과를 금지하고 결과를 제출 순서대로 반환하는 규칙을 통해 실행 결과가 워커 수에 따라 달라지지 않도록 보장합니다.

자세한 실행 예제와 추적 출력은 [사용법](../usage.ko.md#채널의-수신-순서-확인하기)의 채널·CPU job·가상 시계·원자 연산 절에서 확인할 수 있습니다.
