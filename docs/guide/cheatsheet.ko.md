# 빠른 참조

> **언어**: [English](cheatsheet.md) | **한국어**

지금의 시제품에서 동작하는 문법과 명령을 한 장에 모았다. 설명과 실행 예제는 각 절 끝에 연결한 문서에 있다. 처음 읽는다면 [시작하기](getting-started.md)와 [언어 둘러보기](language.md)가 먼저다.

## 파일의 뼈대

| 쓰는 것 | 모양 |
|---|---|
| 모듈 선언(파일의 첫 선언, 필수) | `module clinic.queue;` |
| 가져오기 | `import dose.rate;` → `rate::f(…)` · `import dose.rate as r;` · `import dose.rate.{f};` · `import dose.rate.*;` |
| 공개 | `export fn …`, `export struct …`, `export const …` |
| 시작 함수 | `fn main() { … }` · `async fn main() { … }` · `fn main() -> Result<void> { … }` |
| 주석 | `// 한 줄` |

## 값과 타입

| 쓰는 것 | 모양 |
|---|---|
| 불변·가변 바인딩 | `let limit: i32 = 8;` · `var used: i32 = 0;` |
| 상수 | `const BEDS: i32 = 8;` · `constexpr fn twice(n: i32) -> i32 { n * 2 }` |
| 정수 | `i32`(기본), `i64`, `u8`, `u16`, `u32`. 철자 `1_000`, `0xFF`, `0b1010` |
| 실수 | `f64`(문맥 없는 숫자의 기본), `f32` |
| 그 밖의 기본 타입 | `bool`, `str`, `String`(`String::from("…")`, `.clone()`) |
| 변환 | 값을 잃지 않을 때 `n as i64`, 잃을 수 있으면 `u8::try_from(n)`(`Result`) |
| 배열 | `let a: [i32; 3] = [5, 9, 12];` · `[0; 3]` · `a[i]` · `a.len()` |
| 나머지 | `a % b`·`n %= 10`(단위 없는 `i32`만, 부호는 왼쪽을 따른다: `-7 % 3`은 `-1`) |
| 튜플 | `(i32, bool)` · `pair.0` · `let (a, b) = pair;` |
| 가변 길이 컬렉션 | `Vec::<T>::new()`, `push`, `len`, `v[i]`(읽기만), `remove(i)`, `retain(\|x\| …)`, `for x in &v` |
| 선택 값 | `T?` 또는 `Option<T>` · `Some(v)`, `None` · `a ?? b` · `a?.field` |
| 실패 | `Result<T, E>`(`E` 생략 시 `Error`) · `Ok(v)`, `Err(e)` · `f()?` · `let _ = f();` |
| 문자열 보간 | `f"{name}: {count}"` |

## 제어 흐름

| 쓰는 것 | 모양 |
|---|---|
| 조건(식이다) | `let label = if free > 0 { "open" } else { "full" };` |
| 범위 반복 | `for i in 0..n { … }`(끝 제외) · `for i in 1..=n { … }`(끝 포함) |
| 배열·`Vec` 반복 | `for value in samples { … }` · `for value in &values { … }` |
| 조건 반복 | `while 조건 { … }` · `while true { … }` · `break;` · `continue;` |
| 무한 반복 | `loop { … }` · `let found = loop { if done { break value; } };`(값 있는 `break`는 `loop`에서만) |
| 분기 | `match x { 0 => "none", 1..=3 => "low", 4 \| 5 => "mid", _ => "high" }` |
| 가드와 바인딩 | `Job::Queued(n) if n < 0 => …` · `other => …` |
| 패턴으로 꺼내기 | `if let Some(x) = a { … }` · `while let … = … { … }` · `let Some(x) = a else { return; };` |

## 함수, 구조체, 열거형

| 쓰는 것 | 모양 |
|---|---|
| 함수 | `fn scale(value: i32, factor: i32 = 2) -> i32 { value * factor }` |
| 이름 있는 인자 | `scale(3, factor: 10)` |
| 계약 | `fn f(a: i32) -> i32 pre(a >= 0) post(result: result >= 0) { … }` · `assert(조건);` |
| 클로저 | `\|x: i32, y: i32\| x + y`(바깥 변수 사용 불가) · `move \|n: i32\| -> i32 { … }` |
| 파이프 | `5 \|> double() \|> add(1)` |
| 구조체 | `struct Order { id: i32; urgent: bool; }` · `Order { id: 7, urgent: false }` |
| 갱신 리터럴 | `Alarm { muted: true, ..base }` |
| 메서드 | 구조체 본문 안에 `fn label(&self) -> str`, `fn expedite(&mut self)`, `fn finish(self) -> str` |
| 연관 함수 | 수신자 없는 `fn routine(id: i32) -> Order` → `Order::routine(7)` |
| 소멸자 | `~Guard() { … }` |
| 타입 매개변수 | `struct Tagged<T> { value: T; }` → `Tagged::<i32> { value: 7 }` |
| 열거형 | `enum Job { Idle, Queued(i32), Held { count: i32, retry: bool } }` → `Job::Queued(3)` |

## 안전 타입

| 쓰는 것 | 모양 |
|---|---|
| 단위 수량 | `250.0[mg]` · 타입 `f64[mg]`, `f64[mL/h]`, `i32[ms]` |
| 환산(명시해야 한다) | `0.75[g] as f64[mg]` · `2[s] as i32[ms]`(정수는 정확한 방향만) |
| 시간 | `Duration`(= `i64[ns]`) · `Duration::from_secs_f64(0.5, round: Nearest)` |
| 온도 | 점 `4[Cel]`, 차이 `3[K]` · `점 + 차이`, `점 - 점` |
| 좌표계 | `Point3::<Lps>::new(x, y, z)` · `Affine::<Ras, Lps>::flip_xy() * p` |
| 범위 타입 | `type HeartRate = u16 in 0..=350;` · `HeartRate::new(v)`(`Result`) · `HeartRate::of(60)`(상수) |
| 코드 체계 | `loinc!("2345-7")` · `snomed!("22298006")` · `kcd!("I21.9", edition: 9)` |
| 보호 값 | `Phi::new("…")`. 출력·로그·보간에 넣으면 `E_PHI` |
| 빌려주기 | `fn f(series: &Series)` → `f(&series)` |
| 공유 소유 | `Arc::new(v)` · `handle.clone()` |

지원 단위: `ug`(`mcg`), `mg`, `g`, `kg`, `mm`, `cm`, `m`, `mL`, `L`, `ns`, `ms`, `s`, `min`, `h`, `mm[Hg]`, `K`, `Cel`, `[degF]`, `[degR]`, `%`. [안전을 위한 타입](safety.md)

## 동시성

| 쓰는 것 | 모양 |
|---|---|
| 비동기 함수와 기다림 | `async fn f() { … }` · `f().await` · 공유 인자는 `async fn g(c: &Client)`를 `g(&c).await`처럼 그 자리에서 기다린다 |
| 태스크 스코프 | `task::scope(async \|s\| { s.spawn(f()); }).await;` |
| 채널 | `let ch = channel::bounded(1);` · `ch.send(v).await` · `ch.recv().await` |
| CPU 잡 | `s.spawn_parallel(work(x), task::Priority::High);` · `s.join_next().await` |
| 기한 | `task::timeout_at(틱, async \|s\| { … }).await`(`bool`) · `time::sleep_until(틱).await` · `time::now()` |
| 공유 정수 | `AtomicI32::new(0)` · `.load()` · `.store(v)` |
| 비동기 순회 | `for await item in 생산자 { … }` |

[동시성](concurrency.md)

## 내장 함수

| 함수 | 하는 일 |
|---|---|
| `io::println(값)` | 한 줄 출력 |
| `io::read_line()` | 한 줄 읽기(줄 끝 포함, EOF는 `""`) |
| `text::field(s, 구분자, 번호)` · `text::field_count(s, 구분자)` · `text::byte_len(s)` | 필드 나누기, 필드 수, 바이트 수 |
| `log::info(s)` | 일반 로그 |
| `trace::audit(s)` | 감사 스트림(표준 오류, `audit:` 접두사) |

## 속성

| 속성 | 붙이는 곳 |
|---|---|
| `#[test]` | 인자 없는 테스트 함수 |
| `#[req("ID")]` | 요구사항을 구현하는 함수 |
| `#[risk_control("ID", hazard = "HZ-…")]` | 위험 통제를 구현하는 함수 |
| `#[verifies("ID", …)]` | 그 ID를 검증하는 테스트 |

## 명령

| 하려는 일 | 명령 |
|---|---|
| 검사만 | `salus check app.sal` · `--max-errors 50` · `--library`(`main` 없는 모듈) |
| 실행 | `salus run app.sal` · `--engine mir` · `--input 파일` |
| 실행 파일 만들기 | `salus build -o app app.sal` |
| 테스트 | `salus test app.sal` · `--engines=both` · `--filter 이름` · `--verifies ID` |
| 요구사항 추적 | `salus trace app.sal` · `--requirements ids.txt` · `--impact 커밋..커밋` |
| 프로젝트 검증 | `salus verify app.salproj` |
| 서식 | `salus fmt app.sal` · `--check` |
| 대화형 | `salus repl app.sal` |
| 디버거 | `salus debug app.sal` → `b 행`, `c`, `s`, `n`, `o`, `locals`, `bt`, `panic on`, `q` |
| 스케줄 탐색 | `salus run --engine mir --explore-schedules app.sal` |
| 기록과 재생 | `salus run --record r.salrec app.sal` · `salus replay r.salrec` · `--debug` |

종료 코드: 0 성공, 1 소스의 진단·실패한 테스트·패닉, 2 도구·환경 문제, 3 스케줄 탐색 한도. [도구 사용하기](tools.md) · [디버깅과 실행 기록](debugging.md)

## 진단 코드

| 코드 | 뜻 | 시점 |
|---|---|---|
| `E_SYNTAX` | 문법에 맞지 않는다 | 검사 |
| `E_NAME` | 이름을 찾을 수 없거나 다시 선언했다 | 검사 |
| `E_TYPE` | 타입 불일치, 버린 `Result`, 범위 밖 리터럴, 코드 체계 혼용 | 검사 |
| `E_UNIT` | 단위·차원 불일치, 암묵 환산 | 검사 |
| `E_SPACE` | 좌표계 혼용 | 검사 |
| `E_PHI` | 보호 값의 평문 출력 | 검사 |
| `E_MOVE` | 이동한 값 다시 쓰기 | 검사 |
| `E_BORROW` · `E_LIFETIME` | 대여 규칙 위반, 소유자보다 오래 남는 참조 | 검사 |
| `E_MATCH` | 처리하지 않은 경우 | 검사 |
| `E_MIR` | MIR 실행기·빌드가 아직 지원하지 않는 구문(AST 실행은 된다) | 실행·빌드 전 |
| `E_MODULE_…` · `E_PROJECT…` | 모듈과 프로젝트 파일의 문제 | 검사 |
| `E_TEST_…` · `E_TRACE_…` | 테스트 대조와 요구사항 연결의 문제 | 테스트·추적 |
| `E_RUNTIME` | 오버플로, 0 나눗셈, 범위 밖 첨자, 계약 위반, 교착 | 실행 중 |

[진단 해결하기](diagnostics.md)

## 아직 없는 것

구조체 내부 참조 저장, 고정 배열(`[T; N]`) 첨자 대입(`Vec<T>` 첨자 대입은 지원됨), 실수의 `%`, 비동기 `&mut self`, 일반 컴파일 타임 매크로, 임상 인증 제품용 의료 라이브러리(`med.hl7`, `med.fhir`, `med.pacs`; 합성 데이터용 시제품 `salus.hl7`/`salus.fhir`/`salus.dicom`/`salus.workflow` 모듈은 제공됨). [현재 상태](status.ko.md#아직-없는-것)
