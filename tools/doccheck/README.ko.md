# 문서의 주장과 Salus 예제 검사하기

> **언어**: [English](README.md) | **한국어**

문서 검사기는 보장 문장의 태그와 주장 대장을 양방향으로 대조하고, 예제의 표지와 예상 진단이 붙은 원본 행을 확인한다. 루트 `README.md`와 `docs/`·`examples/` 아래의 Markdown에 있는 Salus 코드 블록, `examples/` 아래의 독립 `.sal` 파일을 예제로 읽는다. 주장 태그는 루트 `README.md`, `docs/` 아래의 Markdown, 독립 `.sal` 예제의 주석에서 검사한다. 저장소 루트에서 Python 3.9 이상으로 실행하며 표준 라이브러리만 사용한다. [주장 대장](../../spec/claims.md) · [진단 ID 목록](../../spec/diagnostics.md)

## 변경한 문서 검사하기

```sh
python3 -B tools/doccheck/check.py --syntax
```

`design syntax` 행에 설계 문법을 통과한 예제 수와 검사한 예제 수가 나온다. 마지막 줄이 `OK: no findings`이면 문법·주장·표지 검사를 모두 통과했다. 종료 코드 0은 통과, 1은 문서나 문법에서 발견한 오류, 2는 명령 인수나 복구할 수 없는 파일 읽기 문제를 뜻한다.

| 하려는 일 | 저장소 루트에서 실행할 명령 |
|---|---|
| 시니어가 검토할 보장 후보 문장과 위치 보기 | `python3 -B tools/doccheck/check.py --candidates` |
| 예제별 문법 결과, 표지, 예상 진단 행을 JSON으로 보기 | `python3 -B tools/doccheck/check.py --syntax --json` |
| 사본의 문법과 예제 함께 검사하기 | `python3 -B tools/doccheck/check.py --syntax --root /path/to/salus-lang` |
| 주장·표지만 빠르게 확인하기 | `python3 -B tools/doccheck/check.py` |

`--candidates`는 README와 설계 문서 01~07에서 보장처럼 읽히는 문장을 추린다. 후보가 있어도 구조 검사를 통과할 수 있다. 검토자는 각 문장을 읽고 실제 보장을 선언하는지, 대장에 등록할 조건이나 예외가 있는지 판정한다.

JSON에서는 `errors`의 `path`, `line`, `code`, `message`를 먼저 본다. 보장 후보의 원문과 위치는 `claims.candidates`에 있다. 각 예제의 경로·시작 행·표지는 `examples.items`에, 같은 항목의 `expectations`에는 예상 진단별 `line`과 `code`가 있다.

## 문법 오류 찾기

문법 검사는 실행할 때마다 지정한 저장소의 EBNF에서 파서를 생성한다. 독립 `.sal` 파일에는 `module` 선언이 필요하다. Markdown에서는 `module`을 선언한 블록을 파일로 읽고, 선언만 모은 블록에는 모듈을 붙인다. 문장이 있으면 최상위 `import`를 모듈에 모으고 나머지를 `async fn` 본문에 넣는다. 마지막 식은 `Ok(식)`으로, 값이 없는 본문은 `Ok(())`로 끝낸다. [설계 문법](../../spec/grammar.ebnf) · [문서 예제를 읽는 규칙](../../docs/08-roadmap.ko.md#실행되는-문서)

Markdown에서는 함수·제어문·구조체 본문 전체를 `{ ... }`로 생략할 수 있다. 생략한 구조체의 필드에 의존하는 예제는 작성자가 `fragment`로 표시한다. `fragment`, `roadmap`, `requires`, `expect-error`를 붙인 코드도 문법 검사를 받는다. 예를 들어 대입의 오른쪽 값이 빠지면 `// expect-error: E_TYPE`가 있어도 해당 행에서 실패한다.

`design-syntax` 오류에는 원본의 `경로:행:열`이 나온다. 행과 열은 1부터 세며, 열은 Markdown 인용·목록의 접두사까지 포함한 유니코드 문자 위치다. JSON의 `syntax.items`에는 예제마다 `status`가 있고, 통과한 예제에는 `wrapper`(`file`, `module`, `async-body`), 마지막 값을 감쌌는지 나타내는 `value_tail`, 모듈로 옮긴 import 수 `hoisted_imports`가 있다.

## 보장 문장을 추가하거나 옮길 때

1. 주장 대장에서 같은 보장을 찾는다. 새 보장이면 ID·구분·주장·조건과 한계·검증 수단·시험할 수 있는 단계·상태·선언 위치를 채운다. 최초 상태는 `설계만`이다.
2. 대장에 적은 **각 선언 위치**에서 해당 보장을 말하는 문장 끝에 `[CL-32]` 형식의 태그를 붙인다. 예를 들어 손실이 있는 수치 변환에 관한 주장의 선언 위치는 `02 2.3`이다. 다른 절에서도 이 ID를 인용할 수 있다. 태그 표기 자체를 설명할 때는 인라인 코드로 감싼다. [실제 선언 문장](../../docs/02-syntax.ko.md#23-바인딩과-기본-타입) · [대장](../../spec/claims.md)
3. 검사를 다시 실행한다. 예를 들어 2.3절에서 선언 태그를 지우면 다음과 같이 **대장의 행**이 표시된다. 행 번호는 파일을 편집하면 달라질 수 있다.

```text
spec/claims.md:50: missing-declaration: CL-32 declared in docs/02-syntax.md 2.3 but no [CL-32] tag found there
```

이 경우 대장 행의 `02 2.3`을 따라가 그 절이나 하위 절에서 보장 문장과 태그를 확인한다. 보장 문장 자체를 다른 절로 옮겼다면 대장의 선언 위치도 함께 고친다.

## 예제에 표지와 예상 진단 붙이기

Markdown에서는 코드 블록의 언어를 `salus`로 지정하고, 독립 예제는 `examples/`에 `.sal` 파일로 저장한다. 일반 예제는 코드만 쓴다. 아래 경우에는 블록이나 파일마다 표지 하나를 첫 번째 비어 있지 않은 줄의 주석 또는 실제 코드 줄 끝의 주석에 붙인다.

| 표지 형식 | 언제 쓰나 |
|---|---|
| `// doc: requires borrowck-2` | 2차 대여 검사기가 필요한 예제. 1차에서 거부할 대여 위치에 `// expect-error: E_BORROW`를 단다. 2차에서는 이 단계 한정 기대를 적용하지 않는다. |
| `// doc: fragment(사유, 검토자)` | 필요한 문맥이 생략되어 조각으로 취급할 예제. Markdown Salus 블록 전체의 20%까지 허용하며, 독립 파일은 분모에서 제외한다. |
| `// doc: roadmap(과제, 사유, 검토자)` | 장기 기능을 실제로 쓰는 예제. 코드에 맞는 과제명 `import cpp`, `3D 렌더링`, `Class C 제품 적용` 중 하나를 쓴다. |

오류가 나야 하는 코드는 실행문으로 남겨 두고 그 줄 끝에 등록된 진단 ID를 적는다. 블록의 용도를 정하는 `// doc:`와 달리, `// expect-error:`는 오류가 날 줄마다 붙인다. [장기 기능 표지 예제](../../examples/viewer_4panel.sal) · [예상 진단을 단 예제](../../docs/07-regulatory.md)

```salus
// 오른쪽 값을 mg으로 먼저 환산해야 하므로 덧셈 위치에 진단을 기대한다.
let total = 250.0[mg] + 0.75[g]; // expect-error: E_UNIT
```

## CI에서 실패한 경우

올리기 전에 로컬에서 같은 검사기(`--json`)와 아래 단위 시험을 실행해 같은 내용을 본다. GitHub Actions의 `design-docs` 작업 요약에서 오류 수를 확인하고, `Show design-docs report` 단계 로그를 열어 전체 JSON을 보는 방법은 `main`으로 가는 pull request에서만 해당한다. 이 작업은 그 pull request에서만 실행되기 때문이다. [워크플로 정의](../../.github/workflows/design-docs.yml)

| 오류 코드 | 확인하고 고칠 곳 |
|---|---|
| `unknown-claim` | 표시된 행의 ID 철자를 대장과 대조한다. 새 보장이면 선언과 대장 행을 함께 추가한다. |
| `roadmap-required` / `roadmap-evidence` | 코드에 쓴 장기 기능과 표지의 과제명을 맞춘다. 기능 이름이 주석이나 문자열에만 있으면 해당 기능 사용으로 집계되지 않는다. |
| `missing-expectation` / `invalid-expectation` | 오류를 설명한 실행문의 줄 끝에 등록된 `// expect-error: E_…` 하나를 붙인다. `❌`만 적거나 실행문 전체를 주석 처리한 줄도 확인한다. |
| `fragment-limit` | 빠진 문맥을 보완해 일반 예제로 실행할 수 있는 블록부터 조각 표지를 걷고 다시 검사한다. |
| `design-syntax` | 원본의 행과 열에서 누락된 피연산자·구분자, 예약어, 단위 주석을 확인한다. |
| `design-grammar` | `spec/grammar.ebnf`의 표시된 행에서 닫히지 않은 규칙이나 정의되지 않은 기호를 고친다. |

```sh
python3 -IB -m unittest discover -s tests/doc -p 'test_*.py'
```

## 시제품에서 타입 검사하기

```sh
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

`--compiler`는 실행 파일을 지정하는 선택 옵션이다. `salus check --library`에 원본 소스 전체를 보낸다. Markdown의 모듈·본문 배치와 import는 설계 문법의 구분을 재사용한다. 독립 예제는 실제 프로젝트의 진입점과 검사 경로를 쓰며, 문서에서 프로젝트를 가리키는 두 모듈은 별도 명시한 뿌리를 쓴다. `roadmap`과 `fragment`만 타입 검사에서 유보한다. `requires borrowck-2`는 현재 시제품으로 검사하고 1차 진단 표지를 대조한다. [프로젝트 대응](../../tests/doc/prelude/projects.json)

Markdown 블록에만 `check --library --doc-omissions --stdin NAME`을 사용한다. 함수 본문의 유일한 토큰이 `...`이면 원본 위치에서 함수의 매개변수·반환 타입, 기본식, 계약과 호출을 검사한다. 생략 본문에서 추론할 수 없는 `Result<_>`는 명시한 타입이 필요하다. 생략한 함수의 효과와 소유권은 확인할 수 없으므로 계약·`assert`·CPU 잡처럼 효과를 제한하는 문맥에서 해당 함수에 이르는 호출은 `E_TYPE`이다. 독립 예제와 연결된 파일은 일반 프로그램 문법으로 검사한다.

`struct Name { ... }`는 선언한 범위에서 필드가 없는 명목 구조체로 검사한다. 필드를 읽거나 초기화하려면 실제 선언이 필요하다. 없는 필드가 생략 구조체에 속한 경우 `E_DOC_FRAGMENT`를 해당 필드의 원본 위치에서 보고하고 JSON에 `fragment_required`를 기록한다. 작성자는 실제 필드를 선언하거나 사유와 검토자를 포함한 `fragment` 표지를 붙인다. 표지를 붙이기 전에는 블록이 막힌 것으로 집계하며, 같은 이름의 다른 구조체와 독립적인 타입 오류는 일반 진단을 유지한다.

독립 블록 식, `if`·`else`, 각 `match` 분기, `while`·`for`·`for await`, `let … else`의 실패 블록과 `task::scope`·`task::timeout_at`의 스코프 본문에서 `{ ... }`를 `{}`처럼 검사한다. 머리 식과 패턴, 중첩 블록 밖의 문장은 그대로 검사한다. 빈 분기의 결과는 `void`이고, 반드시 탈출해야 하는 `let … else`의 실패 블록에는 `return` 같은 탈출문이 필요하다. 시제품에서 `loop` 지원은 남아 있다. 전체 `match` 분기 목록과 소멸자·이동 클로저 본문의 생략은 거부한다.

외부 값이나 아직 구현하지 않은 모듈이 필요한 본문에는 파일·시작 행·본문 SHA-256으로 시험 문맥을 지정한다. §3.5의 검사기는 래퍼에 `sensor: Sensor` 매개변수를 추가하고 `check --library --project … --doc-prelude med.units=…`로 합성 센서 선언을 연결한다. 수신자의 명목 타입과 선택한 함수가 모두 지정 모듈에 속할 때만 `sensor.read_f64()`를 일반 함수 시그니처로 검사한다. 이 함수의 합성 본문도 타입 검사한다. 이 옵션은 라이브러리 검사에서만 쓸 수 있다. 원본 블록의 위치나 내용이 달라지거나 지정한 문맥 파일이 없으면 검사기가 오류를 낸다. [섹션 문맥](../../tests/doc/prelude/sections.json) · [합성 센서 선언](../../tests/doc/prelude/med/units.sal)

§3.2는 `body_prelude`에서 선언한 `var series = initial_series;`로 원문이 사용하는 가변 소유자를 준비한다. 합성 입력과 이 문장은 감싸는 코드의 위치로 분류된다. [섹션 문맥](../../tests/doc/prelude/sections.json)

§3.6처럼 외부 함수나 모듈 없이 입력값만 필요한 본문은 `parameters`만 등록할 수 있다. 해시로 원문을 고정하고 매개변수는 기존 문서 래퍼에만 추가한다. 보고서에서 `parameters`, 원문의 `snippet_sha256`, 합성 입력의 `source_sha256`을 확인할 수 있다. [섹션 문맥](../../tests/doc/prelude/sections.json) · [KCD 원문 대조](../../docs/prereg/p1a-doc-typecheck.ko.md#kcd-판-구분과-원문-타입-검사)

§3.4처럼 독립 메서드를 보여 주는 블록에는 `receiver`로 구조체 `name`, 필드 이름과 타입의 `fields`, `doc_modules`에 등록한 `module`, 가져올 `members`를 지정한다. 원문의 메서드 조각은 그대로 두고 구조체와 import만 감싼다. JSON의 `snippet_sha256`은 원문 조각의 해시이고 `source_sha256`은 합성 검사 입력의 해시다. 합성 선언의 위치는 `wrapper`, 연결 파일의 위치는 `linked`, 원문 조각의 위치는 `source`로 보고된다. [섹션 문맥](../../tests/doc/prelude/sections.json) · [펌프 계약 대조](../../docs/prereg/p1a-doc-typecheck.ko.md#펌프-계약의-문서-타입-검사)

§2.5처럼 완전한 구조체에 외부 선언과 생략된 공유 메서드가 필요한 경우 `extend_structure`를 쓴다. 대상 구조체 `name`, 등록한 외부 `module`과 선택할 `members`, 생략할 `shared_void_methods` 이름을 지정한다. 검사기는 한 구조체로 된 블록에서 문법에 맞는 닫는 괄호를 찾고, 그 앞에 공유 `&self`·`void` 서명만 추가한다. 선택 import와 메서드는 `wrapper`에, 원문은 원래 행과 열에 대응한다. [문서 섹션 등록](../../tests/doc/prelude/sections.json) · [원문 대조](../../docs/prereg/p1a-doc-typecheck.ko.md#association-소멸자의-문서-타입-검사)

`import_prelude`를 지정한 §6.6에서는 래퍼가 합성 입력의 모듈도 가져와 `slice`와 `nifti`의 매개변수 타입을 해석한다. 표준 `med.geometry`는 원문과 합성 입력 모듈이 각각 평소의 로더로 가져온다. [좌표 입력 선언](../../tests/doc/prelude/med/doc_coordinates.sal)

Salus 문서 블록에서 `doc_modules`로 외부 모듈 이름과 `.sal` 선언 파일을 각각 지정할 수 있다. 문서 래퍼가 필요한 블록은 import를 모듈 수준에 배치하며 원문의 import와 본문 텍스트를 유지한다. 자식 항목에 `"public": true`를 지정하면 같은 목록에 직접 부모가 있어야 한다. 부모에서 그 이름을 선택하면 자식 모듈이 한정자로 연결된다. 타입·함수는 기존 선택 가져오기로 해석하며, 공개 자식과 공개 멤버가 같은 이름을 쓰면 충돌 진단을 낸다. 전체 경로의 모듈 별칭은 그 모듈 자체가 등록되어 있어야 한다.

§5.6처럼 본문이 모듈 한정 경로와 비한정 타입 이름을 함께 쓰면 `doc_imports`에 등록 모듈과 선택할 이름 목록을 지정한다. 검사기는 래퍼에 해당 모듈의 일반 import와 선택 import를 추가하고 `parameters`로 본문 입력을 받는다. 합성 import와 매개변수 진단은 `wrapper` 위치로 보고된다. [감사 로그 대조](../../docs/prereg/p1a-doc-typecheck.ko.md#환자-기록-열람-감사의-문서-타입-검사)

§7.3처럼 선언만 있는 모듈 블록이 등록 모듈의 이름을 한정자 없이 쓰면 같은 `doc_imports`를 쓴다. 래퍼 함수를 만들지 않고 합성한 `module` 머리 뒤에 일반 import와 선택 import만 붙이며, 그 줄의 진단은 `wrapper`로 보고된다. 원문을 옮기지 않은 독립 모듈 블록에만 적용되고, 원문이 같은 모듈을 이미 `import`하면 `module_imports`와 같은 이유로 거부한다. `parameters` 같은 본문 문맥과 함께 쓰면 문장 본문이 필요하다는 오류를 낸다. [원문 대조](../../docs/prereg/p1a-doc-typecheck.ko.md#클로저비동기주입-속도-예제의-입력-문맥)

§5.2 FHIR 변환처럼 모듈 조각 원문이 가져오지 않은 모듈을 한정자로만 쓰면 `module_imports`에 `doc_modules`로 등록한 모듈 이름을 적는다. 검사기는 합성한 `module` 머리 뒤에 그 모듈의 일반 import만 추가하고 선택 import는 만들지 않는다. 이 키는 `doc_modules`와만 함께 쓸 수 있고, 원문을 옮기지 않은 모듈 조각에만 적용된다. 원문이 같은 모듈 경로를 이미 `import`하면(별칭·선택 import 포함) 검사기가 거부한다. 겹친 import를 처리계에 넘기면 원문의 import가 한정자 중복 진단을 받기 때문이다. 부모 모듈에서 자식을 선택하는 `import med.a.{b}` 같은 다른 경로로 같은 한정자를 만드는 경우는 찾지 않는다. 합성 import의 위치는 `wrapper`로 보고되며 JSON의 `module_imports`로 확인한다. [문서 섹션 등록](../../tests/doc/prelude/sections.json) · [원문 대조](../../docs/prereg/p1a-doc-typecheck.ko.md#pacs-서버의-sop-수락과-fhir-변환-입력의-문서-문맥)

검사기는 `check --library --stdin`에만 `--doc-module MODULE=FILE.sal`과 `--doc-public MODULE`을 전달한다. JSON의 `doc_modules`에서 해당 블록의 목록을 확인할 수 있다. 미등록 외부 모듈은 접두사나 디스크의 위치로 찾아내지 않으며, `med.geometry`는 내장 선언을 유지한다. [블록별 모듈 등록](../../tests/doc/prelude/sections.json) · [원문 대조](../../docs/prereg/p1a-doc-typecheck.ko.md#블록별-외부-모듈-문맥)

§5.1의 등록된 `std.net`은 문서용 명목 `TcpListener`를 내보낸다. 문서 검사에서 이 공개 구조체를 직접 명시해 가져올 때 같은 이름의 로컬 타입 바인딩을 허용한다. 모듈 자체만 가져오면 `net::TcpListener`가 문서 타입이고 한정하지 않은 `TcpListener`는 내장 핸들이다. 와일드카드로는 내장 이름을 바꿀 수 없다. [TLS 리스너의 문서 타입 검사](../../docs/prereg/p1a-doc-typecheck.ko.md#tls-리스너의-문서-타입-검사)

`import std.net.Tls;`처럼 점 경로가 등록한 모듈의 공개 항목으로 끝나면 그 항목을 선택한다. 전체 경로가 별도 등록된 모듈이면 한정자로 연결하며, 양쪽에 같은 이름이 있으면 모호성을 보고한다. README와 §6.2는 원래 import 줄을 유지한 채 이 방법으로 `Tls`와 PACS 타입을 검사한다. [점 경로 원문 대조](../../docs/prereg/p1a-doc-typecheck.ko.md#점-경로-하나로-가져오기)

`compiler.items`의 `diagnostics`는 물리적 원본 행·열, 감싸는 코드 또는 연결된 파일의 위치를 구별한다. `expectations`는 행과 ID가 일치했는지, 다른 코드가 나왔는지, 그 행의 진단을 관측하지 못했는지 적는다. 지정 진단과 별도로 나온 오류가 있으면 항목을 통과시키지 않는다. 마지막 식이 없는 본문은 `async fn … -> Result<void>`(`async-result-void`)로 감싼다. 마지막 식이 있으면 그 식을 `Result::Ok(…)`의 인자로 두고 `async fn … -> Result<_>`(`async-result-inferred`)에서 검사한다. 시제품은 함수 반환 위치의 `Result<_>`에서 성공 타입을 추론하고 기본 `Error`를 사용한다. 문서별 매개변수와 합성 모듈은 두 래퍼에 적용된다.

현재 원본에는 검사 미완료와 미관측 기대 진단이 남아 있으므로 이 명령은 1을 반환한다. JSON에서 개별 진단과 기대값을 확인할 수 있다. `--compiler` 없이 실행하면 기존 문법·표지 검사만 수행한다. [실제 98건 대조와 다음 범위](../../docs/prereg/p1a-doc-typecheck.md)

## 프로젝트 선언이 있는 문서 검토하기

Markdown의 `salproj` 블록은 프로젝트 선언 예제다. `--syntax`는 `salus` 블록과 독립 `.sal` 파일을 설계 문법으로 파싱한다. `.salproj` 예제는 시제품 파서로 검사하고, 문서에 적은 결과까지 확인할 때는 같은 파일로 `verify`를 실행한다. 저장소 루트에서 다음 명령을 사용할 수 있다.

```sh
make -C compiler/prototype
compiler/prototype/build/salus project --check examples/traceability.salproj
compiler/prototype/build/salus verify examples/traceability.salproj
```

선언 검사는 출력 없이 종료 코드 0을 반환한다. 실행 예제의 검증 결과는 추적 ID 두 개, 누락 0건, 테스트 두 개 통과다. [예제 파일](../../examples/traceability.salproj)
