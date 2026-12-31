# 진단 해결하기

> **언어**: [English](diagnostics.md) | **한국어**

진단은 `파일:행:열: [코드] 설명` 형식의 한 줄로 출력됩니다. 행과 열은 1부터 시작하며, 열은 유니코드 문자 단위로 셉니다. 이 문서는 진단 코드별 주요 원인과 해결 방법을 정리합니다. 각 코드의 공식 정의는 [spec/diagnostics.md](../../spec/diagnostics.ko.md)에 있습니다.

```text
dose.sal:4:27: [E_UNIT] cannot add f64[mg] and f64[g]; both measure the same dimension at a different scale and Salus never converts implicitly; convert explicitly with `as f64[mg]`
```

- `check`는 기본적으로 첫 번째 오류 하나만 보고합니다. `--max-errors N` 옵션을 지정하면 서로 독립적인 오류를 최대 N개까지 보고합니다. 시그니처가 확정된 지역 함수의 본문에 오류가 있더라도 그 이후 문장을 계속 검사합니다.
- 정적 진단(아래 "검사 단계의 진단")이 하나라도 발생하면 프로그램은 실행되지 않으며 종료 코드 1로 종료됩니다.
- `E_RUNTIME`만 런타임(실행 중)에 발생합니다. 패닉 직전까지 발생한 출력은 그대로 남고 종료 코드 1로 종료됩니다.

## 검사 단계의 진단

### E_SYNTAX — 문법 오류

| 주요 원인 | 해결 방법 |
|---|---|
| 파일 첫 줄에 `module 이름;`이 없음 | 첫 선언으로 모듈 선언 추가 |
| 식이나 세미콜론이 누락됨(`total += ;`) | 지적된 열 위치에 빠진 구문 보완 |
| 구조체 리터럴을 `if`·`for` 조건식에 직접 작성함 | `(Feed { … })`처럼 괄호로 감싸기 |
| 아직 구현되지 않은 문법을 사용함 | [아직 쓸 수 없는 문법](language.ko.md#아직-쓸-수-없는-문법) 확인 |

### E_NAME — 이름을 찾을 수 없음

식별자의 철자(오타), 대소문자, `import` 선언 여부를 확인합니다. 다른 모듈의 함수는 `모듈마지막이름::함수` 형식으로 호출합니다. `import a.b as x;`처럼 별칭(alias)으로 `import`했다면 반드시 그 별칭을 사용해야 합니다. `task::Priority`에 존재하지 않는 등급을 사용한 경우에도 이 오류가 발생합니다.

### E_TYPE — 타입 불일치

| 메시지 | 원인 및 해결 방법 |
|---|---|
| `cannot assign to immutable binding … declare it with var` | `let`으로 선언한 불변 바인딩에 대입함. `var`로 선언하도록 변경 |
| `operator … needs two i32 operands … got f64 and i32` | `i32` 피연산자와 `f64` 값이나 소수점 리터럴(`1.0`)을 섞어 씀. 의도에 맞게 `as f64`로 변환하거나 양쪽을 `i32`로 맞춤 |
| `unused Result; handle it or bind it with let _ =` | `Result`를 반환받고 처리하지 않음. `match`나 `?`로 처리하거나 `let _ = …;`로 명시적으로 폐기 |
| ``unused Result bound to `saved` `` · `unused owned future bound to …` | 이름에 바인딩해 두고 한 번도 읽지 않음. 해당 바인딩을 `match`, `?`, `.await`로 처리하거나, 의도적으로 버릴 때는 이름 대신 `let _ = …;` 사용 |
| ``unused Result in `pending` is overwritten`` · ``unused Result assigned to `pending` `` | `var`에 저장된 `Result`를 어떤 경로에서 읽지 않은 채 덮어썼거나(첫 번째), 마지막에 대입한 값을 해당 `var`의 선언 스코프를 벗어나거나 `return`·`break`·`continue`로 빠져나가기 전까지 읽지 않음(두 번째). 재대입 전에 모든 분기(branch)에서 `match`·`?`로 처리하거나 `let _ = pending;`으로 폐기해야 함. 반복문에서는 다음 반복(iteration)의 대입 전에 읽어야 함. owned Future는 `unused owned future in …` 메시지를 출력하며 `.await`로 처리 |
| ``discard with `let _ =` `` | `var _ = …;`, `let _ \| _ = …;`처럼 다른 형식으로 `Result`나 Future를 폐기함. `let _ = …;` 형식으로 수정 |
| `cannot cast … without losing values` | 원본 타입에 대상 타입이 표현할 수 없는 값이 존재함(`i32 as f32`, `i64 as f64`, `u32 as i32`). 현재 값이 작더라도 타입 기준으로 판정. 더 넓은 대상 타입(`f64`)을 사용하거나 `try_from`으로 검증 |
| `array index expects i32` | 인덱스(index) 식이 `i32` 타입이 아님 |
| `contract predicate expects bool` | `pre`·`post`·`assert` 조건식이 `bool` 타입이 아님 |
| 범위 밖 정수 리터럴 | `i32`에 `2147483648`, `u8`에 `256`처럼 타입 범위를 초과한 값 지정 |
| ``constant is outside `HeartRate` range 0..=350`` | 범위 타입 상수(`HeartRate::of(400)`)가 범위를 벗어남. 상수 값을 수정하거나, 런타임에 결정되는 값이라면 `HeartRate::new(…)`로 `Result`를 받도록 변경 |
| `expects Code<Loinc> but receives Code<Snomed>` | 코드 체계를 혼용함. 요구되는 체계에 맞는 코드 전달 |
| `a LOINC literal has an invalid Mod 10 check digit` | LOINC 코드 오타로 인해 Mod 10 체크 디지트(check digit)가 일치하지 않음. 원본 용어집에서 코드 재확인 |
| `… is an async function; await the call directly …` | 비동기 함수를 호출하고 대기하지 않음. `.await`를 붙이거나 태스크 스코프에서 `spawn`으로 실행 |
| `expects F but receives G` (범위가 같은 두 범위 타입) | 이름이 다른 범위 타입은 서로 다른 별개의 타입. 받는 쪽 타입으로 값을 새로 생성 |
| 계약 또는 CPU job 내부의 입출력 | 계약 조건식과 `spawn_parallel`에 전달한 함수는 외부 부작용(side effect) 수행 불가 |

### E_UNIT — 단위 불일치

| 상황 | 해결 방법 |
|---|---|
| 차원이 같고 배율이 다름(`mg`와 `g`) | 한쪽을 `as f64[mg]`로 명시적 환산 (자동 환산 없음) |
| 차원이 다름(`mg`와 `mL`) | 수식 오류. 농도나 밀도처럼 두 차원을 연결하는 값을 곱하거나 나누어야 함 |
| 반환 타입의 단위와 불일치 | 반환 단위로 `as` 환산하거나 함수 시그니처 수정 |
| 절대 눈금 온도 두 개를 더함 | 절대 눈금 온도에는 온도 차(`K`)를 더해야 함. 두 온도의 차이는 뺄셈으로 계산 |
| 배열 원소의 단위가 서로 다름 | 모든 원소를 동일한 단위로 통일 |
| `integer unit conversion would divide and could lose a remainder` | 정수 수량을 더 큰 단위로 환산함(`i32[ms]` → `i32[s]`). 더 작은 단위로 계산하거나, 반올림이 허용된다면 `f64` 수량 사용 |
| `forbidden unit abbreviation 'cc' …; use 'mL' instead` | 금지된 약어 사용. 오류 메시지가 제안하는 UCUM 단위로 교체 |

### E_SPACE — 좌표계 불일치

`Point3<Lps>`와 `Point3<Ras>`를 혼용했습니다. 메시지가 안내하는 대로 한쪽을 먼저 변환해야 합니다: `Affine::<Ras, Lps>::flip_xy() * point`.

### E_PHI — PHI 보호 값(Phi<T>)의 평문 출력

`Phi::new(…)`로 감싼 값을 `io::println`, `log::info`, `f"…"` 보간, 일반 문자열 함수, 문자열 패턴 등에 전달했습니다. 출력 메시지에서 PHI 보호 값을 제거하고 처리 상태나 건수처럼 개인을 식별할 수 없는 정보만 남겨야 합니다.

### E_MOVE — 이동된 값 재사용

| 메시지 | 해결 방법 |
|---|---|
| `use of moved value 'x'` | `x`를 함수에 전달하거나, 다른 변수에 대입하거나, `self` 리시버 메서드를 호출하거나, 튜플을 구조 분해하거나, `move` 클로저로 소유권을 넘긴 뒤 다시 사용함. 읽기만 필요하면 `&x`로 borrow하고, 소유권이 필요하면 함수가 값을 다시 반환하게 하거나 이동 전에 필요한 필드를 미리 추출 |
| `loop may move 'x' more than once` | 반복문 안에서 동일한 값을 매 반복마다 이동시킴. 반복마다 새 값을 생성하거나 borrow로 전달 |

### E_BORROW · E_LIFETIME — borrow 규칙 및 수명 위반

| 진단 | 원인 | 해결 방법 |
|---|---|---|
| `E_LIFETIME` | 지역 값에 대한 참조를 함수 밖으로 반환하거나 소유자 블록 밖으로 내보냄 | 참조 대신 소유 값(`String`) 반환 |
| `E_BORROW` `cannot change … while a shared … reference is live` | borrow가 활성 상태인 동안 소유자를 이동하거나 재대입함 | 참조 사용이 끝난 뒤에 소유자 이동·수정 |
| `E_BORROW` `a non-capturing closure cannot capture …` | 클로저나 지역 함수가 바깥 스코프의 지역 변수를 참조함 | 필요한 값을 매개변수로 전달하거나 `move \|…\| …` 클로저 사용 |
| `E_BORROW` (메서드 인자) | `&mut self` 메서드의 인자를 평가하면서 동일한 리시버(self)의 필드를 읽거나 수정함 | 필요한 값을 먼저 지역 변수로 읽어 둔 뒤 메서드 호출 |
| `E_BORROW` `cannot change a Vec while it is borrowed for iteration` | `for x in &values` 순회 중에 같은 `Vec`에 `push`·`remove` 호출 | 순회가 끝난 뒤에 수정하거나 `retain` 사용 |
| `E_BORROW` ``cannot move … out of a shared borrow with `*` `` | borrow된 원소를 매칭한 패턴이 바인딩한 구조체·문자열이나 borrow된 열거형 자체를 `*`로 역참조하려 함 | 필드를 직접 읽거나 공유 매개변수로 전달. `*`는 `bool`·`i32`·`i64`·`f32`·`f64` 바인딩에만 지원됨. 참조가 아닌 값에 `*`를 쓰면 `E_TYPE` ``cannot dereference … that is not a reference``, borrow된 바인딩이지만 미지원 타입(`u8`, 범위 타입, `str` 등)에 `*`를 쓰면 `E_TYPE` ``dereferencing borrowed … is not supported yet`` 발생 |
| `E_BORROW` (기타) | 참조를 구조체에 저장하거나 태스크로 넘기는 등 1차 borrow checker가 아직 지원하지 않는 패턴 | 값으로 전달하거나 소유권을 직접 이동 |

### E_MATCH — exhaustive match 위반 (누락된 분기)

| 메시지 | 해결 방법 |
|---|---|
| `non-exhaustive match: missing 5` · `missing Job::Held` | 보고된 값이나 enum variant를 처리하는 분기 추가. 가드(`if`)가 붙은 분기는 가드가 거짓일 때를 처리할 대체 분기도 필요 |
| `missing other strings` | 문자열 `match`에는 `_ =>` 와일드카드 분기 필수 |
| `unreachable match arm` | 앞선 분기가 이미 모든 경우를 포괄함. 분기 순서를 조정하거나 불필요한 분기 삭제. 앞 분기에 `Idle =>`처럼 열거형 이름 없이 variant만 적으면 모든 값을 받는 이름 바인딩으로 해석되므로 `Job::Idle`로 한정 (`Some`·`None`·`Ok`·`Err`만 열거형 이름 생략 가능) |
| `the else block of a pattern binding must exit` | `let … else { }`의 `else` 블록은 반드시 `return`·`break`·`continue`로 빠져나가야 함 |

### E_MIR — MIR lowering 미지원 구문

`check`와 AST 실행은 통과하지만 `run`, `build`, `debug`가 해당 구문을 아직 MIR lowering하지 못하는 경우입니다. AST 인터프리터(`salus run --engine ast`)를 사용하거나, 지적된 위치의 구문을 지원하는 형태로 수정해야 합니다.

### E_AST — 동결된 AST 인터프리터 미지원 구문

AST 인터프리터는 제한된 비교용 기능 집합에서 동결되어 있습니다([ADR-017](../adr/adr-017-execution-engine-consolidation.ko.md)). `check`, 기본 `salus run`(`--engine mir`), 기본 `salus repl`(`--engine mir`), `salus build`는 해당 구문을 지원하지만, `--engine ast`는 프로그램 출력 전에 거부하고 `salus repl --engine ast`는 셀 커밋 전에 거부해 이전 바인딩을 유지합니다. 기본 `salus run`(`--engine mir`), 기본 `salus repl`(`--engine mir`), `salus build`, 또는 `salus repl --engine native`를 사용해야 합니다.

### E_PROFILE — 안전 등급 프로파일 규칙 위반

`#![safety_class(A|B|C)]` 정적 프로파일 규칙을 위반했을 때 발생합니다:

- 상위 안전 등급 모듈에서 하위 등급 모듈(예: Class B에서 Class A `salus.net`)을 `import`함 — 허가된 등급 경계로 분리하거나 모듈 안전 등급을 일치시켜야 합니다.
- 제품 코드에서 `dev::*` 또는 `#[test]` 함수를 호출함 — 개발 전용 훅을 테스트 또는 `dev` 모듈로 옮겨야 합니다.
- Class C 프로파일 제한 위반: `async fn`/`task::*`, 명시적 `panic()`, `.unwrap()`/`.expect()`, 재귀 호출, 공개 타입의 단독 `f32`/`f64` 필드, `#[init]` 외부의 동적 할당/문자열 보간, 반복문 또는 비-`#[init]`/`main` 함수에서의 `#[init]` 호출, 정적 경계 또는 `#[bounded(N)]`가 없는 반복문 사용. Class C의 `unsafe` 블록은 `E_TYPE`으로, 금지된 평문 네트워크 프리미티브는 `E_PHI`로 진단됩니다.

## 모듈과 프로젝트의 진단

| 코드 | 원인 | 해결 방법 |
|---|---|---|
| `E_MODULE_NOT_FOUND` | `import a.b;`에 대응하는 `a/b.sal` 파일이 모듈 루트(root) 아래에 없거나 `salus.*` 표준 라이브러리를 찾지 못함 | 로컬 모듈은 표시된 경로와 시작 소스 위치를 확인하고, `salus.*` 모듈은 `bin/salus` 옆에 `share/salus/stdlib`가 설치되었는지(`install.sh`) 확인하거나 `SALUS_STDLIB_DIR` / `SALUS_HOME`을 설정 |
| `E_MODULE_NAME` | 파일의 `module` 선언이 `import`한 이름과 일치하지 않음 (대소문자 구분) | 두 이름을 동일하게 맞춤 |
| `E_MODULE_CYCLE` | 모듈 간에 순환 `import` 발생 | 공통 부분을 제3의 모듈로 분리 |
| `E_MODULE_PRIVATE` | 다른 모듈의 `export`되지 않은 항목이나 비공개 필드에 접근함 | 정의에 `export`를 붙이거나 공개 함수를 통해 접근 |
| `E_MODULE_QUALIFIER` | 한정자(별칭 또는 마지막 이름)가 다른 `import`나 내장 이름(`io`, `text` 등)과 충돌함 | `import … as 다른이름;`으로 별칭(alias) 지정 |
| `E_MODULE_UNSUPPORTED` | 미지원 모듈 연산: 내장 `std`/`med` 라이브러리에 별칭·선택 `import`·재수출 적용, 디렉터리 없는 `--stdin`/`repl`/`trace --impact`에서 로컬 `import` 사용, 이전 디버그 편집기 프로토콜 | 내장 모듈의 별칭·선택·재수출 구문을 제거하고 파일·프로젝트 루트를 지정하거나 편집기 `sources` 협상을 사용 |
| `E_PROJECT` | `.salproj` 파일의 지시어 표기 오류, 알 수 없는 키, 또는 중복 지정 | 지원 지시어(`entry`, `checks`, `requirements`, `runtime_backend`, `kcenon_adapters`, `report`, `report_format`)만 각각 최대 한 번씩 작성 |
| `E_PROJECT_IO` | `.salproj` 파일을 읽을 수 없음 (종료 코드 2) | 파일 경로 확인 |

## 테스트 · 추적 · 증거 · 봉인 진단

| 코드 | 원인 | 해결 방법 |
|---|---|---|
| `E_TEST_DIFF` | 동일한 테스트의 결과가 AST·MIR·네이티브 실행 엔진 간에 서로 다름 | 컴파일러·런타임 결함일 가능성이 크므로 소스 코드와 3개 출력을 함께 보고 |
| `E_TEST_NONE` | 지정된 범위에 `#[test]` 함수가 없음 | 테스트를 추가하거나 경로 및 `--filter` 옵션 확인 |
| `E_TRACE_IMPLEMENTATION` | 목록의 요구사항 ID에 대응하는 `#[req]`·`#[risk_control]` 구현이 없음 | 구현 함수에 해당 어트리뷰트 추가 |
| `E_TRACE_TEST` | 해당 ID를 `#[verifies]`로 검증하는 테스트가 없음 | 테스트 함수에 `#[verifies]` 어트리뷰트 추가 |
| `E_TRACE_PUBLIC` | 공개 구현 함수에 `#[req]`가 누락됨 | 요구사항 ID 연결 |
| `E_TRACE_CONFLICT` | 동일한 ID를 서로 다른 종류나 위해 요소(`hazard`)로 선언함 | 선언을 하나로 통일 |
| `E_TRACE_IO` · `E_TRACE_EMPTY` · `E_TRACE_INVENTORY` · `E_TRACE_DUPLICATE_TEST_ID` | 요구사항·소스 파일을 읽지 못하거나 ID가 없고, 목록 형식이 잘못되었거나 `test_id`가 중복됨 | 경로를 확인하고 추적 ID·목록 형식을 보완하며 고유 `test_id` 사용 |
| `E_TRACE_EVIDENCE` · `E_TRACE_EVIDENCE_UNKNOWN_ID` · `E_TRACE_EVIDENCE_FAILED` | 외부 `--evidence` 보고서의 스키마 오류, 미등록 ID 참조, 또는 미통과 테스트 보고 | 등록된 ID와 통과 결과를 포함한 유효한 증거 JSON 재생성 |
| `E_IMPACT_GIT` | `salus trace --impact`가 Git 이력이나 diff를 읽지 못함 | 기준 커밋에 접근 가능한 Git 작업 트리에서 실행 |
| `E_EVIDENCE_USABILITY` | `salus evidence`가 `usability_notes` 필수 항목(`formative_usability`, `representative_user_participants`, `residual_use_risks`, `manufacturer_duties`) 누락·오류를 탐지함 | 증거 입력 JSON에 완전한 IEC 62366 사용적합성 메타데이터 입력 |
| `E_SEALED_TTL` · `E_SEALED_EXPIRED` | `salus seal`/`unseal` 보관 기간이 `1..=90`일 범위를 벗어나거나 메타데이터가 손상됨, 또는 보관 기한이 만료됨 | `--retention`을 `1..=90`일 사이로 지정하거나 만료된 봉인 진단 번들을 폐기 |

## 린트 및 런타임 경고

| 코드 | 원인 | 해결 방법 |
|---|---|---|
| `W_MED_UNSAFE_BLOCK` | `salus lint`가 릴리스 전 임상 안전 검토가 필요한 `unsafe` 블록을 탐지함 | FFI·포인터 경계를 검토하고 릴리스 감사 매니페스트에 검토 서명을 기록 |
| `W_MED_FLOAT_EQ` | `salus lint`가 부동소수점 값의 직접 `==` / `!=` 비교를 탐지함 | 절댓값 오차를 명시적 허용 오차와 비교하도록 수정 |
| `W_MED_PHI_REVEAL_TO_OUTPUT` | `salus lint`가 `io::println` 또는 `log::info`에 `.reveal(...)` 결과를 직접 전달하는 흐름을 탐지함 | 공개된 평문을 로그에 남기지 말고 명시적 표시·마스킹 정책을 경유 |
| `W_MED_PLAINTEXT_NO_REASON` | `salus lint`가 비어 있거나 공백뿐인 `reason = "..."`를 가진 `#[allow(plaintext)]`를 탐지함 | 네트워크 격리와 장치 제약을 설명하는 공백이 아닌 `reason = "..."` 추가 |
| `W_MED_MIXED_SAFETY_CLASS` | `salus lint`가 단일 프로그램 내 혼재된 IEC 62304 안전 등급 링크를 탐지함 (`CL-13`) | OS/프로세스 경계로 등급을 분리하거나 `#![safety_class(...)]` 선언 통일 |
| `W_FP_ENV` | 네이티브 런타임이 `extern "C"` 호출 후 x87/SSE/FPSR 반올림 모드 또는 FTZ/DAZ 상태 변경을 탐지해 이전 환경을 복원함 | 외부 C 함수가 부동소수점 제어 레지스터를 변경한 뒤 복구하도록 수정 |

## 런타임 진단: E_RUNTIME

프로그램이 복구할 수 없는 상태에 도달해 실행이 중단(패닉)되었습니다. 살아 있는 값의 소멸자를 모두 실행한 뒤 종료 코드 1로 종료됩니다.

| 메시지 | 원인 | 해결 방법 |
|---|---|---|
| `i32 overflow in +` | 정수 산술 연산이 표현 범위를 초과함 | 더 넓은 타입(`i64`)을 사용하거나 `pre` 계약으로 입력 범위 제한 |
| `i32 division by zero` | 0으로 나눔 (`%`의 오른쪽 피연산자가 0인 경우 포함) | 나눗셈 전 검사 (`x > 0 && total / x >= 3`처럼 `&&` 단락 평가 활용 가능) |
| `i32 overflow in %` | `-2147483648 % -1`처럼 몫이 `i32` 범위를 넘는 나머지 연산 | `/`와 마찬가지로 최솟값을 −1로 나누는 연산 회피 |
| `division by zero` | 실수(`f64`·`f32`, 단위 수량 포함)를 `0.0` 또는 `-0.0`으로 나눔(`/=` 포함) 또는 `0.0 / 0.0` 연산. Salus는 무한대나 NaN을 반환하지 않음. 모듈 상수 초기식의 `1.0 / 0.0`은 실행 전에 `check`가 `E_TYPE` (`division by zero in const initializer`)으로 거부 | 정수 연산과 마찬가지로 나눗셈 전에 제수 검사 |
| `numeric overflow: the result of * is not a finite f64` | 실수 산술 연산(`+=` 포함) 결과가 무한대 또는 NaN이 됨 (오버플로, `f64::NAN` 덧셈 등). `*` 자리에는 해당 연산자, `f64` 자리에는 `f32`가 올 수 있음 | `pre`로 입력 범위를 제한하고 특수값은 계산 전 `is_finite()`로 필터링 |
| `array index out of bounds` · `Vec index out of bounds` (여는 대괄호 위치) | 배열이나 `Vec`의 인덱스(index)가 음수이거나 길이 이상임 | `pre(index >= 0)`, `pre(index < items.len())`로 호출자 책임을 명시 |
| `assertion failed` | `assert` 조건식이 거짓으로 평가됨 | 가정이 틀렸으므로 디버거에서 `panic on` 실행 후 값 확인 |
| `precondition failed in f` | `f`의 호출자가 `pre` 계약을 위반함 | 호출부 수정 |
| `postcondition failed in f` | 함수 `f` 본문이 `post` 계약을 위반함 | 함수 본문 수정 |
| `task deadlock: task 0 blocked on receive` | 모든 태스크가 서로 대기하며 교착 상태에 빠짐 | 채널의 송신·수신 짝과 버퍼 용량 확인 (`--trace-tasks`로 실행 순서 추적) |
| `double panic while unwinding` | 패닉에 따른 스택 unwinding 중 소멸자 내부에서 다시 패닉이 발생함 | 소멸자에서 실패할 수 있는 연산 제거 |

패닉 원인을 추적할 때는 `salus debug`에서 `panic on`, `c`를 차례로 입력하면 스택 unwinding이 시작되기 전 상태에서 멈춥니다. [디버깅과 실행 기록](debugging.ko.md)

## main이 Err를 반환할 때

`main() -> Result<void>`가 `Err`를 반환하거나 `?` 연산자가 오류를 `main` 밖으로 전파하면, 자원 정리 후 표준 오류에 다음 한 줄을 출력하고 종료 코드 1로 종료됩니다.

```text
salus: [E_MAIN_ERR] main returned Err
```

출력 문구는 고정되어 있으며 오류의 상세 내용이나 발생 위치는 표시되지 않습니다. 원인을 알리려면 `main` 내부에서 `match`로 오류를 받아 직접 출력해야 합니다.

## 도구 실행 메시지

`salus: …`로 시작하고 `[코드]`가 없는 출력 줄은 소스 코드 오류가 아니라 도구 사용법이나 환경 문제(종료 코드 2)를 뜻합니다. 옵션 표기(오타 여부), 파일 경로, 네이티브 빌드에 필요한 `clang++` 설치 여부를 확인합니다. 리플레이 시 `cannot read a valid recording`이 출력되면 해당 기록을 생성할 때 사용한 것과 동일한 키(`record.key`)가 있는지 확인합니다.
