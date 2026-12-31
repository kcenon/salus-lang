# 빠른 참조

> **언어**: [English](cheatsheet.md) | **한국어**

현재 프로토타입에서 동작하는 문법과 명령어를 한 페이지에 모았습니다. 자세한 설명과 실행 예제는 각 절 끝에 연결된 문서에서 확인할 수 있습니다. 처음 읽는 경우에는 [시작하기](getting-started.ko.md)와 [언어 둘러보기](language.ko.md)부터 시작하는 것을 권장합니다.

## 파일 구조

| 구문 | 표기 |
|---|---|
| 모듈 선언 (파일 첫 선언, 필수) | `module clinic.queue;` |
| `import` | `import dose.rate;` → `rate::f(…)` · `import dose.rate as r;` · `import dose.rate.{f};` · `import dose.rate.*;` |
| 공개(`export`) | `export fn …`, `export struct …`, `export const …` |
| 시작 함수 | `fn main() { … }` · `async fn main() { … }` · `fn main() -> Result<void> { … }` |
| 주석 | `// 한 줄 주석` |

## 값과 타입

| 구문 | 표기 |
|---|---|
| 불변·가변 바인딩 | `let limit: i32 = 8;` · `var used: i32 = 0;` |
| 상수 | `const BEDS: i32 = 8;` · `constexpr fn twice(n: i32) -> i32 { n * 2 }` |
| 정수 | `i32`(기본), `i64`, `u8`, `u16`, `u32`, `u64` · 리터럴 표기법 `1_000`, `0xFF`, `0b1010` |
| 실수 | `f64`(타입 미지정 숫자의 기본값), `f32` |
| 기타 기본 타입 | `bool`, `str`, `String` (`String::from("…")`, `.clone()`) |
| 타입 변환 | 손실 없을 때 `n as i64`, 손실 가능 시 `u8::try_from(n)` (`Result`) |
| 배열 | `var a: [i32; 3] = [5, 9, 12];` · `a[i] += 1;` · `[0; 3]` · `a[i]` · `a.len()` |
| 슬라이스 | `&[T]` / `&mut [T]` · `&a[lo..hi]`, `&a[..=end]`, `&a[..]`, `&a`, `&mut v` · `len()`, `is_empty()`, `get(i)`, `first()`, `last()` |
| 나머지 연산 | `a % b` · `n %= 10` (같은 타입의 단위 없는 `i32`·`i64`·`u32`·`u64`, 부호는 왼쪽 피연산자 기준: `-7 % 3`은 `-1`) |
| 튜플 | `(i32, bool)` · `pair.0` · `let (a, b) = pair;` |
| 가변 길이 컬렉션 | `Vec::<T>::new()`, `push`, `len`, `v[i]`(`var`/`&mut` 읽기·쓰기), `remove(i)`, `retain(\|x\| …)`, `for x in &v` |
| 옵셔널(`T?`) | `T?` 또는 `Option<T>` · `Some(v)`, `None` · `a ?? b` · `a?.field` |
| 오류 처리 | `Result<T, E>` (`E` 생략 시 기본값 `Error`) · `Ok(v)`, `Err(e)` · `f()?` · `let _ = f();` |
| 문자열 보간 | `f"{name}: {count}"` |

## 제어 흐름

| 구문 | 표기 |
|---|---|
| 조건문 (식) | `let label = if free > 0 { "open" } else { "full" };` |
| 범위 반복 | `for i in 0..n { … }` (끝 제외) · `for i in 1..=n { … }` (끝 포함) |
| 배열·`Vec` 반복 | `for value in samples { … }` · `for value in &values { … }` |
| 조건 반복 | `while 조건 { … }` · `while true { … }` · `break;` · `continue;` |
| 무한 반복 | `loop { … }` · `let found = loop { if done { break value; } };` (값을 동반한 `break`는 `loop`에서만 허용) |
| 패턴 매칭 | `match x { 0 => "none", 1..=3 => "low", 4 \| 5 => "mid", _ => "high" }` |
| 가드와 바인딩 | `Job::Queued(n) if n < 0 => …` · `other => …` |
| 패턴 추출 | `if let Some(x) = a { … }` · `while let … = … { … }` · `let Some(x) = a else { return; };` |

## 함수, 구조체, 열거형

| 구문 | 표기 |
|---|---|
| 함수 | `fn scale(value: i32, factor: i32 = 2) -> i32 { value * factor }` |
| 이름 있는 인자 | `scale(3, factor: 10)` |
| 계약 | `fn f(a: i32) -> i32 pre(a >= 0) post(result: result >= 0) { … }` · `assert(조건);` |
| 클로저 | `\|x: i32, y: i32\| x + y` (바깥 변수 캡처 불가) · `move \|n: i32\| -> i32 { … }` |
| 파이프 | `5 \|> double() \|> add(1)` |
| 구조체 | `struct Order { id: i32; urgent: bool; }` · `Order { id: 7, urgent: false }` |
| 구조체 갱신 리터럴 | `Alarm { muted: true, ..base }` |
| 메서드 | 구조체 본문 내부: `fn label(&self) -> str`, `fn expedite(&mut self)`, `fn finish(self) -> str` |
| 연관 함수 | 리시버(self) 없음: `fn routine(id: i32) -> Order` → `Order::routine(7)` |
| 소멸자 | `~Guard() { … }` |
| 타입 매개변수 | `struct Tagged<T> { value: T; }` → `Tagged::<i32> { value: 7 }` |
| 열거형 | `enum Job { Idle, Queued(i32), Held { count: i32, retry: bool } }` → `Job::Queued(3)` |
| 타입 별칭 | `type DoseMg = f64[mg];` · 모듈·지역 스코프의 일반 타입 별칭(전방 참조 허용, 순환 거부) |

## 안전 타입

| 구문 | 표기 |
|---|---|
| 단위 수량 | `250.0[mg]` · 타입 `f64[mg]`, `f64[mL/h]`, `i32[ms]` |
| 단위 환산 (명시적 지정 필수) | `0.75[g] as f64[mg]` · `2[s] as i32[ms]` (정수는 손실 없는 방향만 허용) |
| 시간 간격 | `Duration` (`= i64[ns]`) · `Duration::from_secs_f64(0.5, round: Nearest)` |
| 온도 | 절대 눈금 온도 `4[Cel]`, 온도 차 `3[K]` · `점 + 차이`, `점 - 점` |
| 좌표계 | `Point3::<Lps>::new(x, y, z)` · `Affine::<Ras, Lps>::flip_xy() * p` |
| 범위 타입 | `type HeartRate = u16 in 0..=350;` · `HeartRate::new(v)` (`Result`) · `HeartRate::of(60)` (상수) |
| 코드 체계 | `loinc!("2345-7")` · `snomed!("22298006")` · `kcd!("I21.9", edition: 9)` |
| PHI 보호 값(`Phi<T>`) | `Phi::new("…")` (non-`Copy` 이동 타입; 순수 `.clone()`으로 명시적 복제, 출력·로그·보간 전달 시 `E_PHI` 발생) |
| borrow | `fn f(series: &Series)` → `f(&series)` |
| 공유 소유권 | `Arc::new(v)` · `handle.clone()` |

지원 단위(33종 + 무차원 `1`): `ug`(`mcg`), `mg`, `g`, `kg`, `mm`, `cm`, `m`, `mL`, `L`, `ns`, `ms`, `s`, `min`, `h`, `mm[Hg]`, `K`, `Cel`, `[degF]`, `[degR]`, `mGy`, `Gy`, `uSv`, `mSv`, `Sv`, `Bq`, `kBq`, `MBq`, `Hz`, `kHz`, `HU`, `SUV`, `Z_EFF`, `%`(`1`). [안전을 위한 타입](safety.ko.md)

## 동시성

| 구문 | 표기 |
|---|---|
| 비동기 함수와 대기 | `async fn f() { … }` · `f().await` · 공유 인자를 받는 `async fn g(c: &Client)`는 호출 지점에서 `g(&c).await`로 즉시 대기 |
| 태스크 스코프 | `task::scope(async \|s\| { s.spawn(f()); }).await;` |
| 채널 | `let ch = channel::bounded(1);` · `ch.send(v).await` · `ch.recv().await` |
| CPU job | `s.spawn_parallel(work(x), task::Priority::High);` · `s.join_next().await` |
| 기한 및 대기 | `task::timeout_at(틱, async \|s\| { … }).await` (`bool`) · `time::sleep_until(틱).await` · `time::now()` |
| 공유 정수 | `AtomicI32::new(0)` · `.load()` · `.store(v)` |
| 비동기 순회 | `for await item in 생산자 { … }` |

[동시성](concurrency.ko.md)

## 내장 함수

| 함수 | 동작 |
|---|---|
| `io::println(값)` | 한 줄 출력 |
| `io::read_line()` | 한 줄 읽기 (줄 끝 문자 포함, EOF 시 `""`) |
| `text::field(s, 구분자, 인덱스)` · `text::field_count(s, 구분자)` · `text::byte_len(s)` | 필드 분리, 필드 개수, 바이트 길이 |
| `log::info(s)` | 일반 로그 출력 |
| `trace::audit(s)` | 감사 스트림 출력 (표준 오류, `audit:` 접두사) |

## 어트리뷰트

| 어트리뷰트 | 적용 대상 |
|---|---|
| `#[test]` | 인자 없는 테스트 함수 |
| `#[test_only]` | 테스트·개발 전용 `fn`·`struct`·`enum`·`type`·`const`·메서드 (제품 코드 금지, `--release` IR에서 제거) |
| `#[req("ID")]` | 요구사항을 구현하는 함수 |
| `#[risk_control("ID", hazard = "HZ-…")]` | 위험 통제를 구현하는 함수 |
| `#[verifies("ID", …)]` | 해당 ID를 검증하는 테스트 함수 |

## 명령

| 목적 | 명령 |
|---|---|
| 정적 검사만 수행 | `salus check app.sal` · `--max-errors 50` · `--library` (`main` 없는 모듈) |
| 실행 | `salus run app.sal` · `--engine ast` · `--input 파일` |
| 실행 파일 빌드 | `salus build -o app app.sal` |
| 테스트 | `salus test app.sal` · `--engines=both` · `--filter 이름` · `--verifies ID` |
| 요구사항 추적성 검증 | `salus trace app.sal` · `--requirements ids.txt` · `--impact 커밋..커밋` |
| 프로젝트 검증 | `salus verify app.salproj` |
| 코드 포매팅 | `salus fmt app.sal` · `--check` |
| 대화형 REPL | `salus repl app.sal` |
| 디버거 | `salus debug app.sal` → `b 행`, `c`, `s`, `n`, `o`, `locals`, `bt`, `panic on`, `q` |
| 스케줄 탐색 | `salus run --engine mir --explore-schedules app.sal` |
| 실행 기록과 리플레이 | `salus run --record r.salrec app.sal` · `salus replay r.salrec` · `--debug` |

종료 코드: 0 성공, 1 소스 진단·테스트 실패·패닉, 2 도구·환경 오류, 3 스케줄 탐색 한도 도달. [도구 사용하기](tools.ko.md) · [디버깅과 실행 기록](debugging.ko.md)

## 진단 코드

| 코드 | 의미 | 단계 |
|---|---|---|
| `E_SYNTAX` | 문법 오류 | 검사 |
| `E_NAME` | 이름을 찾을 수 없거나 중복 선언함 | 검사 |
| `E_TYPE` | 타입 불일치, 무시된 `Result`, 범위 밖 리터럴, 코드 체계 혼용 | 검사 |
| `E_UNIT` | 단위·차원 불일치, 암묵적 환산 | 검사 |
| `E_SPACE` | 좌표계 혼용 | 검사 |
| `E_PHI` | PHI 보호 값(`Phi<T>`)의 평문 출력 | 검사 |
| `E_MOVE` | 이동된 값 재사용 | 검사 |
| `E_BORROW` · `E_LIFETIME` | borrow 규칙 위반, 소유자보다 오래 유지되는 참조 | 검사 |
| `E_MATCH` | exhaustive match 미충족 (처리하지 않은 분기 존재) | 검사 |
| `E_MIR` | MIR 실행 엔진·빌드가 아직 지원하지 않는 구문 (AST에서는 실행 가능) | 실행·빌드 전 |
| `E_AST` | 동결된 AST 인터프리터·기본 REPL 범위를 벗어난 신규 구문 (`salus run` / `--engine mir` 또는 `salus build` 사용) | AST 실행·REPL 커밋 전 |
| `E_MODULE_…` · `E_PROJECT…` | 모듈 및 프로젝트 파일 오류 | 검사 |
| `E_TEST_…` · `E_TRACE_…` | 테스트 결과 비교 및 요구사항 연결 오류 | 테스트·추적 |
| `E_RUNTIME` | 오버플로, 0으로 나눗셈, 범위 밖 인덱스(index), 계약 위반, 교착 상태 | 실행 중 |

[진단 해결하기](diagnostics.ko.md)

## 아직 없는 것

구조체 내부의 참조 저장, 실수형 `%` 연산, 비동기 `&mut self`, 일반 컴파일 타임 매크로, 임상 인증 제품용 의료 라이브러리(`med.hl7`, `med.fhir`, `med.pacs`; 합성 데이터용 프로토타입 `salus.hl7`/`salus.fhir`/`salus.dicom`/`salus.workflow` 모듈은 제공됨). [현재 상태](status.ko.md#아직-없는-것)
