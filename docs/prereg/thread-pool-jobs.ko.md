# 잡만 구성하는 네이티브 병렬 처리

> **언어**: [English](thread-pool-jobs.md) | **한국어**

**도입 의견은 조건부 채택이다.** 독립적인 CPU 계산에는 `thread_system`의 풀·워커·잡 구조가 적합하다. Salus 사용자는 입력을 어떤 단위로 나누고 결과를 어떻게 합칠지 정한다. 런타임이 스레드 생성, 워커 재사용, 큐의 상한과 종료를 맡는다. 외부 라이브러리의 첫 적용 후보는 소유 데이터를 받는 네이티브 CPU 잡이다. 현재 Salus의 AST·MIR·네이티브에서 `s.spawn`으로 협력 태스크를 실행하고 `s.spawn_parallel`로 우선순위가 있는 CPU 잡을 제출할 수 있다. P1b의 순차 참조 실행과 P2의 네이티브 워커 풀이 같은 잡 우선순위·결과 규칙을 사용한다. Salus 런타임은 C++ 표준 라이브러리로 구현한 풀을 사용한다. 아래에 Salus 실행 파일의 측정값과 원본 C++ 풀에서 수행한 별도 실험을 기록했다. [Salus 동시성 설계](../02-syntax.ko.md#210-비동기와-구조적-동시성) · [검토한 thread_system 커밋](https://github.com/kcenon/thread_system/tree/0f284b585356edbe58f958da297cf68a8e40067b)

## 사용자가 작성하는 일

영상 타일의 통계를 모으는 경우, 개별 타일은 다른 타일의 결과를 기다릴 필요가 없다. 사용자는 타일 묶음 하나를 받아 부분 통계를 반환하는 함수와 병합 순서만 작성하면 된다. 다음은 제품에서 다루려는 타일 통계의 흐름이다. 실행 가능한 시제품 예제에서는 부분 통계로 정수 합을 사용한다.

```text
잡 함수      summarize(소유한 타일 묶음) → (입력 순번, 부분 통계)
스코프 안    각 묶음에 대해 s.spawn_parallel(summarize(묶음)) 제출
스코프 종료  모든 결과를 회수하고 입력 순번대로 병합
저장         병합에 성공한 최종 통계를 한 번 기록
```

이 구성에서는 잡들이 하나의 누산기를 잠그거나 실행 순서를 맞출 필요가 없다. 묶음의 크기는 라이브러리가 작업별 실측으로 기본값을 제공할 수 있다. 결과를 기다리는 병합이나 저장은 선행 계산이 끝난 뒤에 둔다. 바로 실행할 수 있는 C++ 예제의 `batch` 함수도 람다를 제출하고, 제출 순서로 결과를 모은다. [실측 소스](../../review/thread-pool/measure.cpp)

| 구성 요소 | 원본에서 확인한 동작 | Salus에서 맡을 일 |
|---|---|---|
| 잡(`job`) | `submit`이 호출 가능 객체를 잡으로 감싸고 결과를 받을 `future`를 돌려준다. | 입력을 소유하는 계산 한 묶음과 결과를 표현한다. |
| 워커(`thread_worker`) | 큐에서 잡을 꺼내 `do_work()`를 실행하고 다음 잡을 받는다. | 코어를 쓰는 동안만 잡을 실행한다. 다른 잡의 완료 대기는 스코프의 스케줄러에 돌려준다. |
| 풀과 큐(`thread_pool`, `job_queue`) | 여러 워커가 큐를 공유한다. 기본 큐는 무제한이고 용량을 설정한 큐는 가득 차면 제출을 거부한다. | 런타임이 워커 수와 대기 잡 수·바이트 상한을 정하고 완료·실패를 스코프에 전달한다. |

잡 사이의 선후 관계가 더 복잡해지면 원본의 DAG 스케줄러를 검토할 수 있다. 첫 실험은 독립 잡 여러 개와 병합 한 번으로 충분하다. [잡 제출](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/include/kcenon/thread/core/thread_pool_impl.h#L33-L56) · [워커 실행](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/src/impl/thread_pool/thread_worker.cpp#L568-L605) · [유한 큐](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/src/core/job_queue.cpp#L103-L133) · [DAG 의존성](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/include/kcenon/thread/dag/dag_scheduler.h#L120-L142)

## 잡 우선순위의 참조 정책

우선순위는 **제출하는 잡 하나**에 붙는다. 동일한 함수와 풀을 써도 대화식 요청에서 파생된 타일은 `s.spawn_parallel(tile_total(tile), task::Priority::High)`, 배경 집계용 타일은 `task::Priority::Low`로 제출할 수 있다. 생략하면 `Normal`이다. `s.spawn`으로 등록한 협력 태스크는 채널·타이머 등 각자 기다리는 사건에 따라 실행된다. [두 방식을 함께 쓰는 Salus 예제](../../examples/cpu_jobs.sal)

다음 CPU 잡을 시작할 때마다 전체 대기 잡 중 유효 우선순위가 가장 높은 잡을 고른다. 동률이면 먼저 제출한 잡을 고른다. 실행 중인 잡은 선점하지 않는다. 대기 중 다른 CPU 잡 8개가 시작할 때마다 유효 우선순위가 한 단계씩 오른다. `Normal`은 8회, `Low`는 16회 뒤에 `High`와 동률로 경쟁한다. 먼저 제출되어 같은 등급에 도달한 잡도 차례로 실행되므로, 이 횟수는 시작 시각이나 지연 시간의 상한을 뜻하지 않는다. 잡 시작 횟수가 같으면 기록과 재생에서 같은 결정을 내릴 수 있다. 원본 `thread_system`의 타입별 큐에는 선택적으로 켤 수 있는 **경과 시간 기반 승급** 설정이 있다. [Salus 스케줄러](../../compiler/prototype/scheduler.cpp) · [원본의 대기 시간 승급 설정](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/include/kcenon/thread/impl/typed_pool/priority_aging_config.h#L79-L109)

결과는 스코프마다 따로 보관한다. `s.join_next().await`는 먼저 제출한 잡의 `i32` 결과부터 소비한다. 스코프에 접수됐고 결과를 아직 소비하지 않은 잡은 실행이 끝났어도 256개 상한에 포함된다. 22잡 회귀 시험은 같은 등급의 선입선출, 대기 승급, 제출 순서에 따른 결과 수집을 세 실행기에서 함께 확인한다. [엔진 회귀 시험](../../tests/g2/test_engines.py) · [CLI 사용법과 추적 출력](../usage.ko.md#cpu-잡의-우선순위와-결과-확인하기)

## 워커별 선호 등급과 차순위

`thread_system`의 `typed_thread_worker`는 생성할 때 **이 워커가 꺼낼 잡 등급을 선호 순서대로** 받는다. 예를 들어 `{RealTime, Batch, Background}`인 워커는 잡 하나를 꺼낼 때마다 `RealTime`부터 확인한다. 앞의 큐가 비면 다음 큐를 보고, 목록에서 처음 꺼낼 수 있는 잡 하나를 실행한다. 모두 비면 그 워커는 대기한다. 진행 중인 잡은 끝까지 실행한다. 기본 목록은 세 등급 전체이며, `{Batch, RealTime}`처럼 순서를 바꾸거나 등급을 제외할 수 있다. 여러 워커가 동시에 같은 큐를 조회할 수 있으므로 각 워커가 잡을 꺼내는 시점에 이 규칙을 적용한다. [워커 생성자](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/include/kcenon/thread/impl/typed_pool/typed_thread_worker.h#L66-L91) · [워커의 대기와 실행](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/src/impl/typed_pool/typed_thread_worker.cpp#L52-L85) · [큐의 순서 탐색](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/src/impl/typed_pool/aging_typed_job_queue.cpp#L470-L516)

고정한 원본 커밋 `0f284b5`의 실제 풀에 세 등급의 잡을 두 개씩 섞어 넣고 워커를 시작했다. 대기 시간에 따른 승급은 꺼 둔 기본 설정을 사용했다. 아래의 순서는 각 등급 안에서도 먼저 제출한 잡부터 실행됐음을 포함한다. [재현용 C++ 시험](../../review/thread-pool/worker_preferences.cpp)

| 워커의 등급 목록 | 실제 처리 순서 | 남은 잡 |
|---|---|---|
| `RealTime → Batch → Background` | RealTime 2개 → Batch 2개 → Background 2개 | 없음 |
| `Batch → RealTime` | Batch 2개 → RealTime 2개 | Background 2개 |
| 위 풀에 `Background` 전용 워커 추가 | 추가 워커가 Background 2개 처리 | 없음 |

**이미 유휴 상태인 워커에 차순위 잡이 새로 도착하는 경우도 측정했다.** `{RealTime, Batch}` 워커가 두 큐가 비었다고 확인한 직후, 실행 중인 풀의 `enqueue`로 Batch 한 건을 접수했다. 기본 설정에서는 세 번 모두 500ms 관찰 구간에 처리가 끝나지 않았고 `stop(false)`에서 처리됐다. 워커 생성 뒤 시작 전에 `set_wake_interval(std::chrono::milliseconds{5})`를 호출하면 세 번 모두 종료 요청 전에 처리됐다. 5ms는 큐를 다시 확인하는 주기다. 이 커밋의 typed 풀은 접수를 큐에 전달하며, 워커의 기본 대기는 자체 조건 변수를 사용한다. [풀의 접수](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/src/impl/typed_pool/typed_thread_pool.cpp#L92-L103) · [워커 대기 방식](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/src/core/thread_base.cpp#L141-L178) · [유휴 상태 재현 시험](../../review/thread-pool/worker_preferences.cpp)

### Salus의 워커별 배정

Salus에서도 네이티브 실행 시 워커별 등급 목록을 지정할 수 있다. 워커는 자기 목록을 앞에서부터 확인해 처음으로 잡을 꺼낼 수 있는 등급의 FIFO를 사용한다. 예를 들어 한 워커에 `Low,Normal,High`를 주고 세 등급의 짧은 잡 두 개씩을 함께 제출하면 Low 2개, Normal 2개, High 2개 순으로 계산한다. `High` 전담 워커와 `Low,Normal` 워커를 함께 두면 각 잡은 자기 등급을 허용하는 워커에서 실행한다. 어느 워커도 담당하지 않는 등급은 제출 위치에서 진단한다. 큐에 새 잡이 들어오면 대기 워커에 통지한다. [CLI 사용법](../usage.ko.md#워커별로-잡-등급-선택하기) · [워커 큐 시험](../../tests/g2/cpu_job_pool.cpp)

워커의 배정 순서는 프로그램이 결과와 패닉을 관찰하는 참조 스케줄과 독립적이다. 예를 들어 `Low,High` 워커 하나에 장시간 실행되는 Low 두 건과 High 한 건이 함께 대기하면 최초 배정 순서는 Low, Low, High다. 논리적으로는 High가 먼저이며, 이 잡을 받아야 할 워커가 무한 반복이나 긴 재귀에 묶일 수 있다. 미리 시작한 순수 계산은 4,096번의 취소 확인 지점마다 해당 잡이 큐에 있고 이를 맡을 모든 워커가 바쁜지 확인한다. 이때 워커는 계산을 보류하고 같은 등급 선택 규칙으로 다음 잡을 가져간다. 보류한 계산은 같은 워커가 원래 입력으로 다시 실행하며 최초 배정 순번을 유지한다. 사용자 소멸자를 실행할 수 있는 잡은 참조 스케줄상의 자기 차례에만 제출한다. [참조 스케줄러](../../compiler/prototype/scheduler.cpp) · [배정·패닉·재생 대조 시험](../../tests/g2/test_engines.py)

## 과부하와 수명 검증

스코프마다 제출 뒤 미회수 결과를 최대 256개까지 보관한다. 네이티브 풀은 모든 스코프에서 아직 정리하지 않은 잡 256개와 캡처 합계 64 MiB를 허용한다. 바깥 스코프에 256개가 대기하면 안쪽 스코프의 추가 제출에서 오류가 난다. 바깥 결과 하나를 회수하면 안쪽 스코프가 새 잡을 제출하고 자기 결과를 받을 수 있다. 두 스코프의 결과값을 다르게 두어 서로의 결과가 섞이는 경우까지 검사한다. [스코프와 캡처 한도 시험](../../tests/g2/test_engines.py)

스트림 예제는 한 번에 미회수 잡 8개까지 허용한다. 입력 519줄의 제출·회수를 AST, MIR, 네이티브 참조 실행과 두 가지 네이티브 풀 구성에서 대조했다. Apple M1에서 272 KiB의 내용을 담은 줄 257개를 두 워커로 처리했을 때 입력 내용은 총 71,581,696바이트였고, `--job-stats`가 기록한 동시 캡처의 최댓값은 2,228,920바이트였다. 입력이 열려 있는 동안에도 여덟 번째 줄에서 첫 결과를 받았다. [스트림 예제](../../examples/windowed_jobs.sal) · [재현 명령](../usage.ko.md#큰-입력을-일정한-수의-잡으로-처리하기)

네 워커의 콜백이 모두 진입해야 첫 High 잡에서 패닉이 나도록 시험했다. 나머지 세 잡은 네이티브 코드가 사용하는 취소 확인 지점에서 종료했다. 스코프에서 처음 패닉의 위치와 메시지를 전달하고 네 잡의 입력을 모두 해제하는지 기본 풀과 등급별 풀에서 확인한다. [스케줄러와 풀을 함께 실행하는 시험](../../tests/g2/cpu_job_pool.cpp)

풀 자체의 종료 경합에서는 워커 세 개를 점유한 뒤, 생산자 두 개의 제출과 `cancel_pending()` 호출을 같은 신호로 시작한다. 기본 FIFO는 세 워커가 모두 점유돼 있고, 등급별 풀에는 Normal을 맡는 네 번째 워커가 하나 더 있다. 등급별 풀에서는 Normal과 High를 함께 제출한 배치가 전부 접수되거나 전부 거절되는지 검사한다. 이미 실행 중인 잡은 자기 값 또는 원래 예외를 전달한다. 대기 중 폐기한 잡의 `future`에는 `broken_promise`가 전달되며, 풀이 닫힌 뒤 시도한 제출은 호출에서 거절된다. 각 입력의 해제 횟수와 각 콜백의 진입 횟수를 따로 센다. 한 워커가 계산을 보류하기 직전과 큐에 돌려놓은 직후에 각각 취소해, 취소한 계산이 다시 시작되는 경우도 검사한다. [제출·취소 경합 시험](../../tests/g2/cpu_job_pool.cpp)

2026-11-20에 macOS ARM64에서 이 C++ 풀 시험을 일반 빌드로 24회, ThreadSanitizer로 12회 실행해 모두 통과했다. Linux x86-64 배포 런타임에 링크한 시험은 QEMU에서 6회 통과했다.

## Salus 런타임과의 접점

1. **스코프와 소유권.** 기존 `s.spawn`은 결정적 협력 스케줄러가 실행하며 바깥값을 대여하는 설계다. MIR·네이티브 시제품은 시작한 태스크별 호스트 스택을 보존한다. 이 방식을 고정 크기 풀에 그대로 옮기면 부모들이 워커를 차지한 채 자식을 기다려 실행이 멎을 수 있다. 첫 병렬 잡은 소유한 `Send` 입력과 반환값을 쓰는 동기 계산으로 제한한다. 스코프 대기, 채널, I/O는 기존 스케줄러가 맡는다. [스택 보존 런타임](../../compiler/prototype/task_runtime.cpp) · [스코프 합류](../../compiler/prototype/scheduler.cpp)
2. **포화와 오류.** 풀을 시작한 직후 실제 큐의 용량을 확인한다. 제출 창에서 잡 수와 입력 바이트를 제한한다. 포화되면 제출자를 스케줄러에 대기시키거나 명시적인 포화 결과를 돌려준다. 원본 `submit`의 제출 실패는 예외를 담은 `future`로 돌아오므로 어댑터가 Salus의 오류로 변환해야 한다. 실행 중 발생한 패닉에는 원래 잡과 소스 위치를 연결한다. [제출 실패 경로](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/include/kcenon/thread/core/thread_pool_impl.h#L38-L56)
3. **취소와 종료.** 스코프를 취소하면 새 제출을 닫고 대기 잡을 취소 처리한다. 이미 실행 중인 잡은 협력 취소 지점에서 종료하거나 계산을 마친다. 스코프는 접수한 모든 잡의 종료와 소유값 해제를 확인한 뒤 반환한다. 원본의 `stop()`은 실행 중인 잡이 끝나기를 기다리지만 큐에 남은 잡을 모두 실행해 주지는 않는다. 그러므로 이 호출 하나로 Salus의 스코프 종료를 구현할 수 없다. [원본의 종료 예제](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/README.md#L173-L186)
4. **실행 순서와 재생.** 순차 참조 실행기와 네이티브 풀이 같은 잡 함수와 병합 규칙을 사용한다. 순수 계산의 완료 순서는 자유롭다. 공개되는 결과와 외부 쓰기는 스코프가 정해진 순서로 반영한다. 취소·패닉과 경합하는 완료는 잡 ID와 스코프에 전달된 순서로 기록해 재생한다. 성능 지표에는 환자 데이터 본문을 담을 필요가 없다. [기록·재생 설계](../04-dual-execution.ko.md#445-기록과-재생)

## Salus 네이티브 잡의 실측

네이티브 실행 파일은 첫 CPU 잡에서 고정 워커 풀을 시작한다. 스케줄러는 현재 차례인 잡을 배정하고 여유 워커에 다음 우선순위의 독립 계산을 맡긴다. 워커가 먼저 반환해도 값과 패닉은 참조 스케줄에서 해당 잡 차례에 반영한다. 예를 들어 잡이 부모의 다음 출력보다 먼저 패닉을 내는 경로에서는 1워커와 4워커 모두 그 출력 전에 종료한다. [스케줄러](../../compiler/prototype/scheduler.cpp) · [고정 워커 풀](../../compiler/prototype/cpu_job_pool.cpp)

컴파일러는 잡이 호출하는 동기 함수까지 검사한다. 이동 전용 값을 다루는 함수는 소멸 중 두 번째 패닉으로 프로세스를 종료할 수 있어 원래 차례에 워커로 보낸다. 미리 시작할 수 있는 잡과 그 도우미의 반복문과 함수를 더 호출하는 진입점에 취소 확인을 넣는다. 앞선 잡의 패닉으로 뒤의 계산이 필요 없어지면 뒤의 잡이 무한 루프에 있어도 스코프는 캡처를 해제하고 종료할 수 있다. [LLVM 코드 생성](../../compiler/prototype/mir_llvm.cpp) · [패닉·취소 대조 시험](../../tests/g2/test_engines.py)

입력은 두 크기의 합성 영상이다. 각 행의 좌표에서 픽셀 값을 생성하고 임곗값 이상인 픽셀을 센다. 2026-11-20에 물리 8코어 Apple M1, macOS 27.2.1, Apple Clang 21.0.0에서 같은 Salus 실행 파일을 사용했다. 각 구성을 한 번 예열한 뒤 실행 순서를 회전해 11번씩 잰 실험을 두 차례 수행했다. 시간은 프로세스 시작, 풀 시작, 잡 제출·병합과 종료까지 포함한다. 매회 출력을 독립 Python 계산과 대조했다. 512×256에서는 50,918개, 4096×1024에서는 1,632,440개가 나왔다. [Salus 소스](../../review/thread-pool/tile_jobs.sal) · [측정 스크립트](../../review/thread-pool/measure_salus.py) · [두 차례의 측정표](../../review/thread-pool/observed-salus-macos-arm64.csv)

아래 시간과 캡처 바이트는 수동 카운터를 쓴 버전에서 측정했다. 당시 컴파일러·예제·CSV는 커밋 `beba0a6`에 함께 있다. 범위를 도입한 `f667df8`의 예제는 행 범위와 너비를 잡 인수로 받는다. 직접 계산과 잡 실행을 포함한 18개 구성에서 두 버전의 픽셀 수가 일치했고 각 등급에 배정한 잡 개수도 기대값과 일치했다. 이전 측정 절차를 그대로 실행하려면 `beba0a6` 체크아웃에서 아래 명령을 사용한다.

| 영상 | 잡당 행 | 방식 | 전체 p50 (ms) | 전체 p95 (ms) |
|---|---:|---|---:|---:|
| 512×256 | 전체 | 순차 직접 호출 | 4.283 | 4.516 |
| 512×256 | 32 | 4워커·16잡 | 3.641 | 3.940 |
| 512×256 | 4 | 4워커·128잡 | 5.287 | 5.760 |
| 4096×1024 | 전체 | 순차 직접 호출 | 33.639 | 34.198 |
| 4096×1024 | 256 | 1워커·16잡 | 36.301 | 37.155 |
| 4096×1024 | 256 | 2워커·16잡 | 20.526 | 20.803 |
| 4096×1024 | 256 | 4워커·16잡 | 12.594 | 13.258 |
| 4096×1024 | 32 | 4워커·128잡 | 13.521 | 13.926 |

큰 영상에서 256행을 한 잡으로 잡은 4워커의 중앙값 기준 처리량은 순차의 **2.67배**, 독립 반복에서는 **2.70배**였다. 작은 영상에서는 4행씩 나눌 때 제출·병합 비용이 계산을 나눠 얻는 이득보다 컸다. 전체 시간과 따로 측정한 큰 영상·16잡의 첫 실험에서 최대 동시 계산 수는 4, 대기 잡 수는 16, 입력 캡처 합계의 최댓값은 1,920바이트였다. 제출에서 실제 워커 진입까지의 p95는 `High` 2.28 ms, `Normal` 4.45 ms, `Low` 7.85 ms였다. 이 배치의 등급별 표본은 각각 5·5·6개다. 표의 전체 p95와 p99는 최근접 순위를 쓰므로 11회에서는 둘 다 최댓값에 해당한다.

```sh
make -C compiler/prototype
python3 -IB review/thread-pool/measure_salus.py --repeat 11
python3 -IB tests/g2/test_engines.py -k native_cpu_pool
```

동시 실행 검증에서는 네 콜백이 모두 진입해야 첫 번째 콜백이 반환할 수 있게 했다. 다음 네 잡에서도 같은 네 스레드가 그 조건을 충족했다. 정상 결과, 패닉의 원래 소스 위치, 포화, 미배정 잡 취소와 캡처 해제도 확인했다. Apple ThreadSanitizer에서는 이 시험과 공유 문자열·중첩 배열을 쓰는 256잡 실행을 각각 다섯 차례 통과했다. Linux x86-64용 컴파일러와 런타임은 Debian 12에서 GCC 12와 Clang 16으로 빌드했다. QEMU 사용자 모드에서 0·1·2·4워커의 결과, 우선순위 추적, 네 스레드 동시 진입을 확인했다. 실제 Linux x86-64 하드웨어의 처리량과 지연은 별도 측정 항목이다. [동시 진입·큐 포화 시험](../../tests/g2/cpu_job_pool.cpp) · [언어와 네이티브 실행 대조](../../tests/g2/test_engines.py)

## C++ 풀에서의 실측

2026-11-20에 Apple M1(물리 8코어), macOS 27.2.1, Apple Clang 21.0.0, CMake 3.31.10의 Release 빌드로 측정했다. 합성 데이터 16,384행에 행마다 동일한 64비트 정수 혼합 연산을 128회 실행했다. 순차 기준선은 같은 함수를 직접 호출한다. 병렬 경로는 풀을 미리 시작하고, 잡 제출부터 마지막 결과 병합까지 잰다. 다섯 구성을 한 번씩 예열한 뒤 순서를 회전해 각각 21회 측정했다. 아래 p50·p95는 첫 실행에서 얻은 **배치 전체 경과시간**이다. [독립 실행 2회의 원자료](../../review/thread-pool/observed-macos-arm64.csv)

| 실행 방식 | 잡 하나의 행 수 | 제출한 잡 수 | p50 (ms) | p95 (ms) |
|---|---:|---:|---:|---:|
| 순차 직접 호출 | 16,384 | 0 | 2.117 | 2.150 |
| 워커 1개 | 1 | 16,384 | 9.881 | 10.049 |
| 워커 1개 | 128 | 128 | 2.354 | 2.426 |
| 워커 4개 | 1 | 16,384 | 13.024 | 14.108 |
| 워커 4개 | 128 | 128 | 0.642 | 0.734 |

워커 4개에 128행씩 제출하면 순차 대비 중앙값 처리량이 **3.30배**였다. 같은 워커를 쓰면서 한 행씩 제출하면 배치 시간이 순차의 **6.15배**로 늘었다. 한 워커에서는 두 묶음 크기 모두 순차보다 느렸다. 새 프로세스로 반복했을 때도 순차 2.116 ms, 4워커·128행 0.641 ms였다. 프로그램은 각 구성에서 매회 계산한 합을 미리 구한 순차 기대값과 직접 대조했다. CSV의 `checksum`은 예열을 포함한 22개 순차 기대값의 누적 합이며, 실행 간 같은 입력을 계산했는지 확인하는 값이다. 128행은 이 합성 연산에서 비교한 값이다. Salus 실행기나 실제 코덱의 적정 묶음 크기와 성능은 해당 작업으로 다시 측정해야 한다.

**통합 전에 확인해야 할 큐 동작도 발견했다.** 검토한 커밋에서 빌더의 `with_workers(1).with_queue(용량 1)` 경로는 `start()` 직후 조회한 활성 큐가 무제한이었다. 빌더와 풀의 워커 등록이 같은 큐를 두 번 설정하고, 워커가 이전 큐를 정지시키면 풀이 시작할 때 기본 큐를 새로 만든다. 측정 프로그램은 유한 큐를 풀 생성자에 넘기고 각 워커를 한 번만 등록했다. 이 경로에서는 워커 하나를 점유하고 한 잡을 대기시켰을 때 세 번째 제출이 즉시 거부되었고, 먼저 접수한 두 잡은 완료됐다. [빌더의 등록](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/src/impl/thread_pool/thread_pool_builder.cpp#L98-L130) · [풀의 워커 등록](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/src/impl/thread_pool/thread_pool.cpp#L412-L437) · [워커의 큐 교체](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/src/impl/thread_pool/thread_worker.cpp#L114-L151) · [풀 시작 시 큐 선택](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/src/impl/thread_pool/thread_pool.cpp#L212-L234)

### 재현 방법

Salus 저장소 루트에서 실행한다. C++20 컴파일러, CMake, Git이 필요하다. 이 실험은 `thread_system`과 `common_system`을 아래 커밋으로 고정했고 시스템의 simdutf 9.3.3을 사용했다. 워크 스틸링은 기본값인 꺼짐 상태였다. 프로그램은 빌더 경로의 활성 큐 용량을 표준 오류로, 측정값과 체크섬을 CSV로 표준 출력에 쓴다. 큐 포화 검사나 결과 대조가 실패하면 종료 코드 1을 반환한다. [실험용 빌드 정의](../../review/thread-pool/CMakeLists.txt) · [common_system 소스](https://github.com/kcenon/common_system/tree/9edf2e5b91461353c296821e33fff1df4a2395e2)

```sh
work=$(mktemp -d)
git clone https://github.com/kcenon/thread_system.git "$work/thread_system"
git -C "$work/thread_system" checkout --detach 0f284b585356edbe58f958da297cf68a8e40067b
git clone https://github.com/kcenon/common_system.git "$work/common_system"
git -C "$work/common_system" checkout --detach 9edf2e5b91461353c296821e33fff1df4a2395e2
cmake -S review/thread-pool -B "$work/build" -DCMAKE_BUILD_TYPE=Release \
  -DTHREAD_SYSTEM_SOURCE_DIR="$work/thread_system" \
  -DCOMMON_SYSTEM_INCLUDE_DIR="$work/common_system/include"
cmake --build "$work/build" --target salus_job_review salus_worker_preferences --parallel 4
"$work/build/salus_worker_preferences"
"$work/build/salus_job_review"
```

## JPEG-LS 프레임 복호화 비교

DICOM의 JPEG-LS 무손실 전송 구문이 사용하는 코덱으로 프레임 묶음의 크기를 시험했다. 첫 입력은 JPEG-LS 적합성 자료의 `t16e0.jls`다. 정답은 함께 공개된 256×256, 단일 성분, 12비트 PGM의 65,536개 픽셀이다. 추가 프레임은 원본 픽셀의 위치와 밝기를 바꾼 뒤 무손실로 압축했다. 9프레임과 65프레임을 각각 1장 또는 8장씩 묶어 마지막 묶음 하나가 덜 차는 경우까지 포함한다. [공개 원본과 정답](https://github.com/team-charls/charls/tree/14b654dff1efed4d04e278ff3e99f0a486cf20cc/test/conformance) · [DICOM PS3.5 A.4.3](https://dicom.nema.org/medical/dicom/current/output/chtml/part05/sect_A.4.3.html)

모든 구성은 CharLS 2.4.5의 같은 복호화 함수를 실행하고 밝기 2048 이상인 픽셀 수를 제출 순서로 회수한다. 비교 대상은 직접 호출, Salus 참조 실행과 기본 풀, 순서를 지정한 Salus 풀과 원본 typed 풀이다. Salus 쪽은 네이티브 `spawn_parallel`과 `join_next`가 사용하는 C++ 런타임 진입점을 호출한다. 코덱과 외부 풀은 검토용 실행 파일에 링크한다. 이는 DICOM 파일이나 환자 메타데이터를 처리하기 전, 프레임 코덱과 워커 배정 비용을 비교하는 실험이다. [코덱 및 Salus 실행 경로](../../review/thread-pool/jpeg_ls_review.cpp) · [원본 typed 풀 어댑터](../../review/thread-pool/jpeg_ls_upstream.cpp)

잡 등급은 Low, Normal, High 순으로 반복한다. 워커 1개는 Low → Normal → High 순으로 가져간다. 워커 2개는 High → Normal, Low → Normal을 맡고, 4개에서는 Normal → High와 Normal → Low인 워커를 하나씩 추가한다. 원본 풀에는 동일한 등급 순서로 모든 잡을 먼저 큐에 넣고 워커를 시작한다. 각 잡의 결과를 받은 뒤 풀을 종료한다. 유휴 풀에 잡이 새로 도착하는 경우는 앞의 [차순위 도착 시험](#워커별-선호-등급과-차순위)에서 따로 다룬다.

시간을 재기 전에 44개 구성 각각에서 복호화한 **모든 픽셀**을 대조한다. 잘린 헤더, 허용 오차가 있는 정상 JPEG-LS 영상, 정답의 하위 한 비트를 바꾼 경우는 서로 다른 오류로 전달돼야 한다. 시간 측정에는 풀 생성·종료, 제출과 회수, 복호화와 밝은 픽셀 집계가 들어간다. 입력 읽기·압축과 전체 픽셀 대조는 측정 구간 밖에서 수행한다. 매회 묶음별 결과를 확인하고 구성의 실행 순서를 한 칸씩 돌린다. CSV의 `peak_active`와 등급별 `start_p95_ms`는 시간을 따로 잰 픽셀 대조 실행에서 얻는다. 시작 지연은 배치 실행을 요청한 순간부터 각 잡의 첫 콜백 진입까지다. 해당 등급의 잡이 없는 열은 비워 둔다. [별도 PGM 히스토그램과 CSV 검사기](../../review/thread-pool/check_jpeg_ls.py)

2026-11-20에 Apple M1의 물리 8코어, macOS 27.2.1, Apple Clang 21.0.0, simdutf 9.3.3에서 새 프로세스 두 개를 차례로 실행했다. 각 프로세스는 구성마다 한 번 예열하고 22번 측정했다. 9프레임은 압축 입력 540,596바이트에 밝은 픽셀 152,165개, 65프레임은 3,917,775바이트에 1,755,843개였다. 표는 첫 실행의 배치 시간(ms)이다. p95는 정렬한 22개 중 21번째 값이다. [첫 측정 CSV](../../review/thread-pool/observed-jpeg-ls-macos-arm64.csv) · [독립 반복 CSV](../../review/thread-pool/observed-jpeg-ls-macos-arm64-repeat.csv)

| 프레임 수 | 프레임/잡 | 잡 수 | 순차 p50 | 기본 Salus 4워커 p50 | 등급별 Salus 4워커 p50 / p95 | 원본 typed 4워커 p50 / p95 |
|---:|---:|---:|---:|---:|---:|---:|
| 9 | 1 | 9 | 9.318 | 3.525 | 3.535 / 3.949 | 3.358 / 3.936 |
| 9 | 8 | 2 | 9.250 | 8.422 | 8.404 / 8.487 | 8.335 / 8.388 |
| 65 | 1 | 65 | 67.658 | 19.502 | 19.323 / 19.439 | 19.019 / 19.134 |
| 65 | 8 | 9 | 67.611 | 26.453 | 19.278 / 26.390 | 19.001 / 19.076 |

9장을 8장과 1장으로 묶으면 동시에 실행할 수 있는 잡은 두 개다. 한 장씩 나누자 등급별 워커 네 개가 모두 복호화에 진입했고 중앙값이 8.404 ms에서 3.535 ms로 줄었다. 65장을 한 장씩 제출했을 때 등급별 Salus 풀의 중앙값 기준 처리량은 순차의 3.50배, 독립 반복에서는 3.56배였다. 이 구성에서 원본 typed 풀의 중앙값은 등급별 Salus 풀보다 각각 1.57%, 1.27% 짧았다. 65장을 8장씩 묶은 등급별 Salus 풀의 p95는 두 차례 모두 26 ms를 넘었다. 두 번째 측정의 p95는 등급별 Salus에서 26.435 ms, 원본에서 26.362 ms였다.

**시제품의 기본 풀은 유지한다.** 같은 코덱에서 확인한 큰 이득은 프레임을 병렬로 배분해서 얻었다. 원본 어댑터를 제품 런타임에 넣는 판단에는 물리 Linux x86-64의 시간 분포와 Salus 스케줄러에 연결했을 때의 취소·패닉·재생 동등성이 더 필요하다. macOS에서는 일반 빌드, ASan·UBSan 빌드, ThreadSanitizer 빌드가 각각 44개 구성과 오류 전달 검사를 통과했다. Debian 13의 GCC 14.2로 빌드해 Salus 0.30.0 Linux 런타임을 링크한 x86-64 ELF도 QEMU에서 같은 검사를 통과했다. 초기 후보 CharLS 2.4.2는 UBSan 진단이 발생해 제외했고 표는 2.4.5에서 측정했다. [최종 코덱 버전](https://github.com/team-charls/charls/releases/tag/2.4.5)

앞 절의 CMake 준비 명령으로 만든 `work` 폴더와 빌드 디렉터리를 사용한다. 검증할 플랫폼의 C++20 컴파일러로 Salus 런타임과 검토 프로그램을 빌드한다.

```sh
make -C compiler/prototype
git clone --branch 2.4.5 --depth 1 https://github.com/team-charls/charls.git "$work/charls"
git -C "$work/charls" rev-parse HEAD    # 14b654dff1efed4d04e278ff3e99f0a486cf20cc
cmake -S review/thread-pool -B "$work/build" -DCHARLS_SOURCE_DIR="$work/charls"
cmake --build "$work/build" --target salus_jpegls_review --parallel 4
corpus="$work/charls/test/conformance"
"$work/build/salus_jpegls_review" "$corpus" --check
"$work/build/salus_jpegls_review" "$corpus" 22 > "$work/jpeg-ls.csv"
python3 -IB review/thread-pool/check_jpeg_ls.py "$corpus" "$work/jpeg-ls.csv"
```

## 제품 도입을 결정할 다음 실험

| 단계 | 판정 방법 |
|---|---|
| P1b 참조 실행 | 정수 결과를 내는 동기 잡으로 실행했다. 우선순위로 시작 순서를 뒤집은 배치, 제출 순서 수집, 기한 종료·패닉·해제, 기록·재생을 검사했다. 이동 전용 구조체의 소유권 이전은 후속 범위다. [엔진 대조 시험](../../tests/g2/test_engines.py) · [정적 검사와 재생 시험](../../tests/prototype/test_cli.py) |
| P2 네이티브 실험 | 픽셀 집계와 실제 JPEG-LS 복호화를 순차·참조·1·2·4워커에서 대조했다. Apple M1에서 프레임 수, 잡 크기, 등급별 배정에 따른 시간과 동시 실행 수를 기록했다. 물리 Linux x86-64에서 같은 입력을 다시 측정한다. |
| 과부하와 수명 | 기본 풀과 워커별 등급 풀에서 빈 큐·가득 찬 큐, 종료와 동시 제출, 보류한 잡의 취소, 네 워커가 모두 바쁠 때의 패닉을 시험한다. 스트림·중첩 스코프 시험은 정상 회수 뒤 제출 용량 재사용을 확인한다. [재현한 순서와 결과](#과부하와-수명-검증) |
| 외부 의존성 선택 | 실제 코덱을 비교한 시제품은 자체 풀을 유지한다. 제품에 원본 풀을 연결하는 선택은 같은 스케줄러 동작, 목표 플랫폼 지연과 유지보수 부담으로 판단한다. 직접 링크할 때는 BSD-3-Clause 고지와 실제 `common_system`·simdutf 버전을 SBOM에 반영한다. [원본 라이선스](https://github.com/kcenon/thread_system/blob/0f284b585356edbe58f958da297cf68a8e40067b/LICENSE) |

## 프로젝트에서 같은 계산 재현하기

`examples/`에 둔 프로젝트의 최소 선언 `entry "cpu_jobs.sal";`는 기존 타일 예제를 가리킨다. 잡 등급은 `.sal`의 `spawn_parallel` 호출에 있고, 워커의 선호·차순위는 네이티브 실행 파일의 `--job-worker-order` 또는 VS Code의 `salus.native.workerPriorities`로 지정한다. AST·MIR은 참조 순서를 검증하고 실제 병렬 처리량은 네이티브에서 측정한다. [워커 설정과 예상 출력](../usage.ko.md#cpu-잡의-우선순위와-결과-확인하기)
