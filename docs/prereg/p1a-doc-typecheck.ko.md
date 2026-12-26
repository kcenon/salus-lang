# P1a 문서 예제의 실제 타입 검사

> **언어**: [English](p1a-doc-typecheck.md) | **한국어**

2026-11-24에 `b53a35b`의 예제와 Darwin arm64 시제품을 대조했다. 설계 문법은 기존 98건을 모두 통과했다. 시제품은 91건을 검사했고, 그중 완전한 모듈 57건이 통과했다. 실제 `expect-error`와 행·ID가 일치한 사례는 없었다. 현재 문서 타입 검사 완료 조건은 남아 있다. [§8.6 실행되는 문서](../08-roadmap.ko.md#실행되는-문서)

| 실제 판정 | 독립 파일 | Markdown | 합계 |
|---|---:|---:|---:|
| 완전한 모듈 타입 검사 통과 | 48 | 9 | 57 |
| 컴파일러 진단으로 검사 미완료 | 1 | 32 | 33 |
| 기대 진단 불일치 | 0 | 1 | 1 |
| 장기 과제로 문법 검사만 수행 | 2 | 5 | 7 |
| 합계 | 51 | 47 | 98 |

표지 21개 중 장기 과제에 있는 6개는 유보다. 2차 대여 예제의 `E_BORROW` 7개와 일반 예제의 진단 7개는 해당 행에서 관측되지 않았다. 02의 축소 변환 예제는 기대 `E_TYPE`이 적힌 88행에서 실제로 `u8`에 대한 `E_SYNTAX`를 냈다. 같은 블록 85행의 `const`도 구문 단계에서 거부됐다. 다른 33건의 첫 진단은 `E_SYNTAX` 32건과 테스트용 `fixtures::ct_slices`가 해석되지 않은 `E_NAME` 1건이다. [축소 변환과 개발 전용 API](../02-syntax.md)

## 출처와 위치를 유지하는 검사

`salus check --library --max-errors 64`를 실행한다. 독립 파일의 바이트를 그대로 읽고, 명시한 모듈이 있는 블록도 소스 전체를 보낸다. 나머지 블록은 설계 문법에서 얻은 모듈과 본문 구분을 쓴다. 문서 컨테이너 접두부와 옮긴 import를 계산해 원래 행·열을 복원한다. 감싸는 코드와 연결된 다른 파일의 진단은 별도 출처로 표시해 같은 번호의 문서 행과 결합하지 않는다. `...`를 지우거나 기대 오류가 있는 줄만 떼어 검사하지 않는다.

예제 프로젝트의 실제 `entry`와 `checks`를 읽어 모듈 뿌리를 선택했다. 그 결과 DICOM 라이브러리 5개와 투여량 예제 라이브러리 3개의 잘못된 파일 탐색을 해소했다. 02의 `dose.rate`·`app` 블록도 문서에 연결된 투여량 프로젝트를 명시하니 통과했다. 두 블록의 원문을 그대로 입력했다. [예제 프로젝트](../../examples/modules/infusion.salproj) · [문서 프로젝트 대응](../../tests/doc/prelude/projects.json) · [예제 라이브러리 검사](../../tests/prototype/test_examples.py)

설계의 `Result<T>` 반환 래퍼와 문서별 API 시그니처 전제는 아직 적용하지 못했다. 임시 `async` 본문에서 원래 마지막 식은 세미콜론을 붙여 타입을 검사한다. 이 래퍼가 통과하거나 기대 진단을 냈으면 `body-only`로 기록한다. 98건 중 이 판정은 0건이었다. 별도 재현용 정상 본문과 `E_TYPE` 본문에서 `body-only`를 확인했고, 완전한 모듈은 지정 행의 `E_TYPE`과 일치했다. [대조 시험](../../tests/doc/test_compiler_examples.py)

## 첫 대조의 후속 범위

- 문서에 정의된 `Result`·옵셔널 및 API 시그니처 전제와 혼합 항목의 범위를 실제 타입 검사에 연결한다. 03의 UCUM 예제는 와일드카드 import에서, PHI 예제는 본문 구조체 선언에서, 06 공간 예제는 본문 마커 구조체 선언에서 먼저 거부됐다. 작은 동결 UI 사례의 `E_UNIT`·`E_PHI`·`E_SPACE` 재현은 별도 근거다. [03 안전](../03-safety.md) · [06 영상](../06-pacs-3d.md) · [동결 UI 사례](../../tests/ui/README.md)
- 묶음 import와 비동기 호출자 문법이 큰 예제의 1차 대여 진단을 가린다. README와 06 게이트웨이 블록은 묶음 import에서, 02 대여 예제는 `async` 식에서, 독립 게이트웨이는 B등급 모듈 속성에서 멈췄다. 2차 대여 표지 일곱 행의 1차 진단은 해당 구문과 시그니처가 해석된 뒤 다시 대조한다. [README](../../README.md) · [02 동시성](../02-syntax.ko.md#210-비동기와-구조적-동시성) · [게이트웨이 예제](../../examples/radiology_gateway.sal)
- 정수 타입과 변환 범위의 구문을 지원한 뒤 02의 88행에서 손실 있는 변환이 설계상의 `E_TYPE`으로 거부되는지 확인한다. `fixtures::ct_slices`는 실제 서명과 테스트 전용 `dev::`의 적용 범위가 있어야 의미를 대조할 수 있다. 장기 기능 표지와 기대 코드는 이 관측을 맞추기 위해 바꾸지 않았다. [정수 타입](../02-syntax.ko.md#23-바인딩과-기본-타입) · [개발 전용 API](../02-syntax.ko.md#214-개발-전용-apidev)

```sh
make -C compiler/prototype
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json > /tmp/salus-doc-typecheck.json
python3 -IB -m unittest discover -s tests/doc
```

이 판의 대조 명령은 종료 코드 1을 반환한다. JSON의 `compiler.items`에서 소스 해시, 실제 진단, 표지 행의 상태를 확인한다. 이번 판정에 사용한 컴파일러 SHA-256은 `a74ec353cb1e085be260bf9b2fd6e4009ef20af3139ed7984390ef4c144dbc56`이다. [검사기 사용법](../../tools/doccheck/README.ko.md#시제품에서-타입-검사하기)

## u8·u16을 추가한 첫 후속 관측

Darwin arm64에서 원본 98건을 같은 명령으로 검사했다. 완전한 모듈 57건이 통과했고, 시제품 진단으로 막힌 사례는 34건, 장기 과제로 문법만 검사한 사례는 7건이다. 02의 원본 블록에서는 `u8` 구문 오류가 사라졌다. `const`(85행), `?`(89행), `i64`(90행)의 구문 오류 때문에 타입 검사에는 도달하지 못했다. 따라서 88행의 표지는 이전의 다른 코드 1건에서 미관측으로 바뀌었다. 기대 진단의 집계는 일치 0건, 미관측 15건, 유보 6건이다. 원본 블록의 SHA-256은 `df033173989baa0a4460c90469c870feb75262cc17938284a0477e4ce127c6b4`다. [원본 §2.3](../02-syntax.ko.md#23-바인딩과-기본-타입)

두 원문 행을 유효한 모듈에 넣은 별도 시험에서는 같은 88행 15열의 `as`에서 `[E_TYPE] cannot cast i32 to u8 without losing values`를 확인했다. 이 시험의 결과는 98건 대조에 더하지 않는다.

```sh
python3 - <<'PYTHON' | compiler/prototype/build/salus check --stdin narrow-proof.sal
from pathlib import Path
lines = Path("docs/02-syntax.md").read_text().splitlines()
print("\n" * 84 + "module proof;\nfn main() {")
print("\n".join(lines[86:88]))
print("}")
PYTHON
```

시제품은 기대 타입이 있는 10진 정수 리터럴에서 `u8`의 0–255와 `u16`의 0–65,535를 검사한다. 일반 실행·빌드에서는 비교, 출력·보간, 함수와 배열·구조체의 값 전달을 지원한다. `as`에는 항등 변환과 `u8 → u16`, `u8/u16 → i32/f64`를 지원한다. 이미 타입이 있는 값은 바인딩에서 암시적으로 변환하지 않는다. `f64 → u8/u16`과 정수 폭을 줄이는 `as`는 정적으로 거부한다. 산술은 `as i32` 같은 명시적 확장 뒤에 쓴다. 범위를 검사하는 `try_from`, `const`, 다른 정수 폭과 네이티브 REPL에서의 좁은 정수 입출력은 남아 있다. [필수 단위 시험](../../tests/unit/frontend.cpp) · [세 실행기 대조](../../tests/g2/test_engine_parity.py)

## 지역 const·u32를 추가한 후속 관측

같은 98건과 원본 블록 해시로 다시 검사했다. 설계 문법은 98건을 통과했다. 시제품의 57건 통과·34건 중단·7건 유보와 기대 진단 집계(일치 0건, 미관측 15건, 유보 6건)는 그대로다. 02의 원본 블록에서 85행의 `const MAX_BED: u32 = 600;` 구문 오류가 사라졌다. 남은 실제 구문 진단은 89행 28열의 `?`와 90행 8열의 `i64`다. 이 두 오류 때문에 원본 블록에서 88행의 타입 진단은 아직 관측되지 않았다. [원본 §2.3](../02-syntax.ko.md#23-바인딩과-기본-타입)

별도의 완전한 모듈에 원문 83–88행을 넣어 검사하면 85행을 지나 88행 15열의 축소 변환에서 `E_TYPE`이 나온다. 85행 선언의 값 600도 AST·MIR·네이티브에서 같은 출력으로 확인했다. 두 결과는 별도 시험의 관측이다. [단위 시험](../../tests/unit/frontend.cpp) · [세 실행기 대조](../../tests/g2/test_engine_parity.py)

```sh
python3 - <<'PYTHON' | compiler/prototype/build/salus check --stdin const-proof.sal
from pathlib import Path
lines = Path("docs/02-syntax.md").read_text().splitlines()
print("\n" * 80 + "module proof;\nfn main() {")
print("\n".join(lines[82:88]))
print("}")
PYTHON
```

지역 `const`는 `u8`·`u16`·`u32`로 타입을 명시한다. 괄호를 포함한 10진 리터럴의 덧셈·뺄셈·곱셈은 컴파일할 때 계산하며 각 중간 결과가 선언한 타입에 들어야 한다. 호출·이름 참조를 포함한 다른 초기식은 거부한다. 선언된 이름은 블록에서 재대입할 수 없으며, 안쪽 블록에서 다른 상수로 가릴 수 있다. 모듈 수준의 `const`와 일반 컴파일 타임 함수 평가는 남아 있다.

일반 실행·빌드에서 `u32`는 0–4,294,967,295를 보존한다. `u8/u16 → u32`와 `u32 → f64`는 무손실 `as`로 지원한다. `i32`와 `u32` 사이의 `as` 및 `u32`의 런타임 산술은 거부한다. 네이티브 REPL은 `u8/u16/u32`를 쓰는 시그니처나 함수 슬롯을 거부한다. AST REPL은 블록 안의 지역 선언을 검사하며, 프롬프트 최상위의 `const`는 구문 오류를 낸다.

## i64·into를 추가한 후속 관측

원본 98건의 소스·기대 진단 표지를 이전 판과 대조했다. 설계 문법은 98건을 통과했고, 시제품의 57건 통과·34건 중단·7건 유보 및 기대 진단 집계(일치 0건, 미관측 15건, 유보 6건)는 그대로다. 02의 원본 블록에서 90행의 `i64` 구문 오류가 사라졌다. 남은 구문 진단인 89행 28열의 `?`에서 파싱이 중단되어 88행의 타입 진단은 아직 전체 블록에서 관측되지 않았다. [원본 §2.3](../02-syntax.ko.md#23-바인딩과-기본-타입)

별도 실행에서 원문 87행과 90행의 선언을 그대로 사용해 AST·MIR·네이티브가 모두 300을 출력하는지 확인했다. 세 엔진 회귀는 `i64` 최솟값과 최댓값, `f64`의 정수 정밀도를 넘는 9,007,199,254,740,993, 음수 부호 확장, `u32` 최댓값의 0 확장 및 효과가 있는 수신자를 한 번만 평가하는 동작을 대조한다. [단위 시험](../../tests/unit/frontend.cpp) · [세 실행기 대조](../../tests/g2/test_engine_parity.py)

```sh
(
    set -e
    proof_dir=$(mktemp -d)
    trap 'rm -r "$proof_dir"' EXIT
    python3 - <<'PYTHON' > "$proof_dir/wide.sal"
from pathlib import Path
lines = Path("docs/02-syntax.md").read_text().splitlines()
print("\n" * 84 + "module proof;\nfn main() {")
print(lines[86] + "\n\n\n" + lines[89])
print("io::println(z);\n}")
PYTHON
    compiler/prototype/build/salus run "$proof_dir/wide.sal"
    compiler/prototype/build/salus run --engine mir "$proof_dir/wide.sal"
    compiler/prototype/build/salus build -o "$proof_dir/wide" "$proof_dir/wide.sal"
    "$proof_dir/wide"
)
```

`i64`는 타입이 알려진 10진 리터럴의 범위를 정적으로 검사하고, 일반 실행·빌드에서 순서 비교, 출력·보간, 함수 및 배열·구조체의 값 전달을 지원한다. 선언·반환·호출 인자 등의 기대 타입이 `i64`이면 `.into()`가 `i32/u8/u16/u32`를 넓히거나 `i64`를 그대로 반환한다. `as i64`도 같은 확장을 지원한다. 범위를 줄이거나 정밀도를 잃는 `i64 → i32/f64` 등의 변환과 명시적 변환 없는 폭 변경은 정적 오류다. 일반 `i64` 산술은 아직 지원하지 않으며, 네이티브 REPL은 매개변수·결과·값 슬롯에 쓰인 직접 `i64` 타입을 거부한다.

## Result와 검사된 변환 구현 뒤 다시 확인한 결과

원본 98건의 설계 문법이 모두 통과했다. 실제 타입 검사 결과는 일반 통과 57건, 지정 진단 일치 1건, 진단으로 중단 33건, 장기 과제 유보 7건이다. 기대 진단 21개의 결과는 일치 1건, 미관측 14건, 유보 6건이다. 원본 §2.3의 83–90행 전체는 실제 `async fn __doc_example() -> Result<void>`에서 **88행 15열 `E_TYPE` 한 건**을 냈다. 이 진단은 원본의 `x as u8`에 해당한다. 반환할 식이 없는 본문은 이제 실제 `Result<void>`로 검사한다. 값을 돌려주는 마지막 식에는 일반 `Result<T>` 추론이 필요하므로 시제품의 임시 검사는 계속 `body-only`로 센다. [원본 §2.3](../02-syntax.ko.md#23-바인딩과-기본-타입) · [도구와 위치 매핑](../../tools/doccheck/README.ko.md#시제품에서-타입-검사하기)

별도 대조는 88행 하나만 제거하고 같은 래퍼로 검사했다. 검사 결과는 무출력 성공이다. 원문의 `x = 300`을 실행하면 AST·MIR·네이티브 모두 범위 오류를 반환한다. 별도 진입점은 그 반환값을 패턴으로 검사한다. 원본 예제에는 수정을 가하지 않았다. [원본을 읽어 실행하는 대조 시험](../../tests/doc/test_compiler_examples.py)

`u8::try_from(i32)`는 0–255에서 `Ok(u8)`를 만들고 그 밖에서는 호출 위치를 담은 `Error::OutOfRange(파일, 행, 열)`로 `Err`를 만든다. 시제품은 기본 `Error`를 쓰는 `Result<u8>`와 `Result<void>`를 지원한다. `?`는 성공 값을 꺼내고, 실패 시 같은 오류를 둘러싼 함수의 `Result`로 반환한다. 소유한 값은 일반 반환과 같은 순서로 정리하며 사후조건도 검사한다. `Result<void>`에서 본문을 정상적으로 마치면 `Ok`를 반환한다. 계약·단언 술어, 지역 클로저, 인라인 태스크 본문의 조기 반환은 거부한다. 문장으로 버린 `Result`는 `E_TYPE`이며, 명시적인 `let _ = …`는 허용한다. 일반화된 오류 타입, 다른 폭의 검사 변환, 옵셔널 타입·체이닝은 남아 있다.

세 실행기에서 입력 `-1`·`256`·`300`의 조기 반환과 성공 경로를 건너뛴 것을 확인했다. `0`·`255`는 값을 반환했다. 조기 반환의 관측은 구조체 리터럴의 앞서 만든 필드, 함수의 지역 값, 호출자의 지역 값이 각각 한 번 해제된 순서와 오류의 최초 위치를 포함한다. 별도 시험은 실패한 사후조건이 `Err` 반환의 정리 뒤 진단되는지 확인한다. [필수 단위 시험](../../tests/unit/frontend.cpp) · [세 실행기와 관측 순서](../../tests/g2/test_engine_parity.py)

```sh
python3 -IB tests/doc/test_compiler_examples.py CompilerExamples.test_actual_binding_example_uses_typed_result_wrapper
python3 -IB tests/g2/test_engine_parity.py compiler/prototype/build/salus -k checked_results
```

## 로컬 묶음·와일드카드 가져오기 뒤 다시 확인한 결과

로컬 모듈의 `import p.{Type, f as alias};`와 `import p.*;`가 현재 파일에 공개 함수·타입을 가져온다. 와일드카드는 대상의 명시적인 재수출도 포함한다. 대상 내부의 비공개 가져오기와 비공개 선언은 밖으로 전달하지 않는다. 다른 가져오기나 선언과 이름이 충돌하면 진단한다. 실제 프로젝트의 상대 경로, 타입의 정의 위치, AST·MIR·네이티브와 네이티브 REPL에서 이 규칙을 확인했다. 그 프로젝트의 단위 계산은 세 엔진에서 `5 mg`를 출력했다. 같은 프로젝트에서 질량을 질량으로 나눈 식을 `f64[mL/h]`에 넣으면 나눗셈 위치인 9행 45열에서 `E_UNIT`이 났다. 이 프로젝트는 문서 원본과 별도의 대조다. [로컬 모듈 회귀](../../tests/prototype/test_cli.py) · [모듈 사용법](../usage.ko.md#로컬-모듈의-공개-이름-재수출하기)

98건의 원본 코드와 기대 진단 표지를 그대로 검사했다. 57건 일반 통과·1건 지정 진단 일치·33건 중단·7건 유보와 표지 1건 일치·14건 미관측·6건 유보가 유지됐다.

- 03 단위 예제의 첫 진단은 원본 98행 18열의 `*` 구문 오류에서 98행 8열의 `E_MODULE_UNSUPPORTED`로 바뀌었다. `med.units`의 심볼 목록을 시제품에서 읽을 수 없다. 106행의 `E_UNIT`은 미관측이다. 외부 `sensor` 값도 원본에 선언돼 있지 않다. [03 단위 예제](../03-safety.ko.md#35-단위-타입ucum)
- 06 게이트웨이 예제에서는 81행 17열과 82행 23열의 가져오기 구문 오류가 사라졌다. 88행 34열의 이름 있는 인자 오류 때문에 이 블록은 모듈 연결로 넘어가지 않는다. 06 좌표 예제는 여전히 174행의 본문 안 마커 선언과 외부 좌표 값의 문맥이 필요하다. 03 PHI 예제에는 본문 구조체와 `Phi<PersonName>` 등 별도 타입 기능이 남아 있다. [06 영상 예제](../06-pacs-3d.md) · [03 PHI 예제](../03-safety.ko.md#37-phi와-비밀-값)

```sh
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k private_selected_imports
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 명목 좌표계의 선행 구현

§6.6의 선행 단위로 `Point3`가 모듈 수준의 마커 구조체 선언을 해석한다. `struct Space;`를 선언한 모듈과 이름으로 좌표계를 식별한다. 서로 다른 모듈의 `Space`는 다른 좌표계다. 공개 선언을 한정자, 선택 가져오기나 재수출 별칭으로 참조하면 같은 타입이다. 거리 계산·인자 전달·타입 주석·`as`는 이 식별값을 대조한다. 비공개 마커는 `Point3` 또는 그 배열을 반환하는 공개 함수의 외부 호출에서도 `E_MODULE_PRIVATE`로 거부한다. [좌표계 사용법](../usage.ko.md#ras와-lps를-맞춰-거리-계산하기)

별도 CLI 시험은 공간이 같은 두 점을 배열에 보관하고 출력·보간해 AST·MIR·네이티브의 `5 mm` 거리 및 정의 모듈을 포함한 표시를 대조한다. AST·네이티브 REPL에서는 앞서 만든 점을 다음 셀에서 사용한다. 구조체 본문이나 열거형을 가진 이름은 마커 자리에 쓸 수 없다. `struct Lps;`와 `struct Ras;`는 각각 내장 좌표계와 별개이며, `flip_xy()`의 변환 범위는 내장 LPS와 RAS다. [실행과 정적 거부 시험](../../tests/prototype/test_cli.py)

`inspect`에서 타입 주석과 점 생성자의 마커 토큰은 같은 선언으로 이동한다. 공개 마커의 한정 이름과 재수출 별칭은 원래 파일의 이름 범위를 가리킨다. 좌표 인자의 내장 LPS·RAS 폴백과 별개로, 모듈 한정이 빠진 일반 구조체 타입에는 기존의 `E_NAME`과 한정 이름 안내가 나온다. [탐색과 이름 해석 회귀](../../tests/prototype/test_cli.py)

원본 §6.6은 본문 안의 첫 마커 선언인 174행 1열에서 `E_SYNTAX`가 나므로 182행의 `E_SPACE`는 아직 미관측이다. 원문을 검사하려면 본문의 명목 선언과 바깥의 `slice`·`nifti` 시그니처를 연결하고, 문서의 두 마커와 변환의 역할을 정해야 한다. 문서 원문과 기대 행은 유지한다. [원본 §6.6](../06-pacs-3d.ko.md#66-3d-view-rendering-좌표계를-타입으로)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k coordinate
python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus DiagnosticsCatalog.test_p1a_ui_baseline
```

## 블록 지역 좌표계

함수 본문과 중첩 블록의 `struct Name;`이 선언 위치부터 그 블록 끝까지 타입 이름을 도입한다. 같은 블록의 중복 선언은 `E_NAME`이고, 안쪽 선언은 바깥의 같은 이름을 가린다. 점을 생성하거나 타입을 적을 때는 보이는 선언을 사용한다. 블록이 돌려준 점도 원래 명목 타입을 유지하므로 이름이 같은 별도 선언의 점과 섞거나 함수의 다른 좌표계 반환 타입으로 넘기면 `E_SPACE`다. 편집기 정의 탐색은 생성자와 주석의 이름을 각각 해당 선언으로 연결한다. [좌표계 사용법](../usage.ko.md#ras와-lps를-맞춰-거리-계산하기)

회귀에서 같은 지역 좌표계의 거리는 AST·MIR·네이티브 모두 `5 mm`였다. AST REPL은 지역 마커 구조체와 점을 이후 셀에서 사용한다. 네이티브 REPL의 값 바인딩은 복사 가능한 점을 보존한다. 같은 위치에서 입력한 별도 셀의 지역 선언은 서로 다른 좌표계로 판정한다. 네이티브 본문을 성공적으로 다시 불러온 뒤 예전 점을 사용했고, 반환 좌표계가 어긋난 교체는 `E_SPACE`로 거부됐다. [세 실행기·REPL·탐색 회귀](../../tests/prototype/test_cli.py)

문서 검사기는 §6.6의 다섯 선언을 원래대로 함수 본문에서 검사한다. 첫 진단은 외부 이름 `slice`가 선언되지 않은 **180행 22열 `E_NAME`**이다. 원문의 **182행 `E_SPACE`는 미관측**이다. 외부 입력의 명목 타입을 공급하는 문맥과 `flip_xy()` 변환 규칙이 남아 있다. [실제 문서 회귀](../../tests/doc/test_compiler_examples.py) · [원본 §6.6](../06-pacs-3d.ko.md#66-3d-view-rendering-좌표계를-타입으로)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k block_coordinate
python3 -IB -m unittest discover -s tests/doc
```

## §3.5 단위 예제와 문서 전용 센서

원본 98–107행을 그대로 검사했다. 본문 검사기는 지정한 합성 프로젝트에서 공개 `Sensor`와 `read_f64(Sensor) -> f64`를 가져오고, 실제 `async fn __doc_example(sensor: Sensor) -> Result<void>`로 감싼다. 수신자의 명목 타입과 선택한 함수가 모두 이 모듈에 있을 때만 메서드 표기를 실제 함수의 인자·반환·효과·이동 규칙으로 검사한다. 선언의 합성 본문은 주어진 `f64` 필드를 읽는다. 이 문맥에서 관측한 범위는 타입 검사다. [원본 §3.5](../03-safety.ko.md#35-단위-타입ucum) · [문맥과 원본 SHA-256](../../tests/doc/prelude/sections.json) · [센서 선언](../../tests/doc/prelude/med/units.sal)

원본의 유일한 진단은 **106행 27열의 `E_UNIT`**이다. 위치는 `dose / weight`의 `/`이며 메시지는 `f64[mg/kg]`와 `f64[mL/h]`의 차원이 다르다고 알려 준다. 106행만 빈 줄로 바꾼 별도 사본은 같은 문맥과 래퍼에서 진단 없이 통과했다. 센서 호출과 `mm[Hg]` 부착도 그 사본에서 검사했다. 문맥을 끄면 98행 8열에서 `E_MODULE_UNSUPPORTED`가 난다. 수신자 타입, 메서드 이름·인자 수, 함수 반환형이 다른 입력과 수신자를 이동한 뒤 다시 쓰는 입력도 각각 거부됐다. [회귀 시험](../../tests/doc/test_compiler_examples.py) · [압력 단위 환산의 별도 실행 증거](m1-unit-oracle.ko.md#mmhg-압력-단위의-추가-대조)

전체 원본 98건은 설계 문법을 통과했다. 실제 타입 검사에는 일반 통과 57건, 지정 진단 일치 2건, 진단으로 중단 32건, 장기 과제 유보 7건이 있다. 진단 표지 21개 중 2개가 일치했고 13개가 미관측, 6개가 유보다. 아래 전체 명령은 중단 항목 때문에 종료 코드 1을 반환한다.

```sh
python3 -IB tests/doc/test_compiler_examples.py CompilerExamples.test_actual_unit_example_and_blank_only_diagnostic_counterpart
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 표준 좌표계 가져오기와 §6.6 원문 대조

§6.6은 자체 `Lps`·`Ras` 마커를 `import med.geometry.{Lps, Ras};`로 바꿨다. 처리계에 포함된 `med.geometry`는 일반 파일 실행과 검사에서 두 표준 마커를 공개한다. 한정 이름·선택 별칭·재수출을 사용해도 이전 호출자가 쓰는 내장 LPS·RAS와 같은 정체성을 가진다. 동명의 사용자 마커로 만든 점에 표준 `flip_xy()`를 적용하면 `E_SPACE`가 나온다. 표준 선언은 실행의 물리 소스 목록에 추가하지 않아 단일 파일 기록과 본문 리로드도 해당 형식을 유지한다. [사용법](../usage.ko.md#ras와-lps를-맞춰-거리-계산하기)

합성 문맥의 `Slice.position`과 `Nifti.origin`은 각각 표준 `Point3<Lps>`와 `Point3<Ras>` 필드다. 본문 전체에서 표시한 직접 거리 호출은 **182행 20열 `E_SPACE`** 한 건을 냈다. 그 한 줄만 빈 줄로 바꾼 사본은 뒤의 `flip_xy()`와 같은 좌표계 거리 계산까지 진단 없이 검사했다. 같은 사본에 LPS `(1, 2, 3) mm`와 RAS `(-1, -2, 3) mm` 필드를 전달하고 마지막 거리 값을 관측하니 AST·MIR·네이티브에서 모두 `0 mm`였다. [§6.6 예제](../06-pacs-3d.ko.md#66-3d-view-rendering-좌표계를-타입으로) · [합성 필드 선언](../../tests/doc/prelude/med/doc_coordinates.sal) · [실제 문서 회귀](../../tests/doc/test_compiler_examples.py)

98건의 설계 문법이 통과했다. 타입 검사 결과는 일반 통과 57건, 지정 진단 일치 3건, 중단 31건, 유보 7건이다. 진단 표지 21개 중 3개가 일치했고 12개가 미관측, 6개가 유보다.

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k standard_coordinate
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 값을 반환하는 문서 본문

문서 본문의 마지막 식은 원본 토큰을 유지한 채 `Result::Ok(…)`의 인자로 들어간다. 실제 `async fn … -> Result<_>`에서 시제품의 타입 검사기가 그 식의 성공 타입과 기본 `Error`를 사용한다. 문맥에 지정한 매개변수와 합성 모듈도 이 래퍼에 전달한다. 반환 위치의 `_`가 시제품의 추론 표기이며, 다른 타입 위치에는 기존 `Result<u8>`와 `Result<void>`의 명시 표기를 사용한다. [문서 검사 도구](../../tools/doccheck/README.ko.md#시제품에서-타입-검사하기)

먼저 검사한 명시적 `return Result::Ok(2)`의 성공 값에는 기본 리터럴 타입인 `f64`가 적용된다. 뒤의 꼬리식은 그 성공 타입에 맞아야 하므로 `Result<u8>`이면 `E_TYPE`이다. 함수 반환 문맥은 반환 식에 적용된다. 타입 주석 없는 `let value = Result::Ok(…)`에서는 생성자에 기대 타입이 필요하다는 `E_TYPE`이 발생한다.

합성 센서의 `read_f64` 결과에 `mm[Hg]`를 붙인 마지막 식과 `u8::try_from(n)?` 마지막 식이 실제 타입 검사를 통과했다. 인용 블록의 한글 문자열 뒤에서 시작하는 마지막 식의 이름 오류와 그 식 안의 연산자 타입 오류는 각각 원본의 이름과 연산자 열에 대응했다. 실행 대조에서 AST·MIR·네이티브 모두 성공한 `f64[mg]` 값으로 `2.5 mg`를 출력했고 검사 변환 실패는 `Error::OutOfRange`로 반환했다. `void` 식을 감쌌을 때도 효과를 한 번 수행한 뒤 `Ok`를 반환했다. [문서 래퍼와 실행 회귀](../../tests/doc/test_compiler_examples.py)

소유한 성공 값을 `?`로 꺼낸 뒤 반환하면 세 실행기에서 소멸자가 한 번 실행됐다. `if`와 `match`에서 구체적인 `Result`를 주는 분기가 다른 분기의 `Err`나 `Ok` 리터럴에 성공 타입을 제공하는 것도 두 분기 순서로 확인했다. AST·네이티브 REPL에서 성공 값의 타입을 확인했고 지역 좌표계의 점을 다음 셀에서 사용했다. 성공 타입이 달라지는 본문 교체는 디버거와 네이티브 REPL에서 거부됐다. 같은 타입의 본문으로 교체한 뒤에도 이전 셀의 점으로 거리를 계산했다. [추론된 반환 타입 회귀](../../tests/prototype/test_cli.py)

원본 98건이 설계 문법을 통과했다. 타입 검사 결과는 일반 통과 57건, 지정 진단 일치 3건, 중단 31건, 유보 7건이다. 진단 표지 21개 중 3개가 일치했고 12개가 미관측, 6개가 유보다. 마지막 식이 있는 원본 블록 세 곳을 `async-result-inferred`로 검사했고, 세 곳 모두 기존 `E_SYNTAX` 위치에서 중단됐다.

| 원본 블록 | 변경 전과 후의 원본 `E_SYNTAX` 위치 | 구문 범위 |
| --- | --- | --- |
| [§2.10](../02-syntax.ko.md#210-비동기와-구조적-동시성), 281행 | 282행 1열·30열 | 본문의 `async fn`과 `&PacsClient` |
| [§3.10](../03-safety.ko.md#310-실패-모델-패닉에서-안전-상태로), 221행 | 221행 25열 | 이름 있는 인자의 `:` |
| [REST 클라이언트](../05-network-hl7.ko.md#rest-클라이언트), 197행 | 197행 66열, 200행 23열, 206행 5열 | 이름 있는 인자의 `:`, 메서드의 `::<…>`, `for await` |

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k inferred_result
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 이름 있는 함수 인자

§2.4와 설계 문법의 `call_args`에 따라 위치 인자를 먼저 쓰고 나머지 인자를 이름으로 지정할 수 있다. 주어진 식을 왼쪽부터 한 번씩 평가하고 이름이 가리키는 매개변수에 값을 전달한다. 이번 시제품 범위는 선언된 인자를 모두 전달하는 사용자 함수와 지역 소유 클로저다. 기본값과 내장 함수의 이름 있는 인자는 후속 범위다. [설계 예제](../02-syntax.ko.md#24-함수) · [문법](../../spec/grammar.ebnf)

가져온 `score(first: i32, weight: f64[mg], last: i32)`를 `score(trace(1), last: trace(3), weight: 2[mg])`로 호출했다. AST·MIR·네이티브는 인자 효과 `1`, `3`과 반환값 `13`을 같은 순서로 냈다. 계약의 `weight`와 호출 식의 물리적 위치도 검사했다. 역순 이름 호출에서 첫 식이 소유한 값을 만든 후 둘째 식이 패닉한 경우, 세 실행기 모두 생성 효과와 소멸 효과를 각각 한 번 기록했고 나머지 인자와 피호출자 본문을 건너뛰었다. 중복·알 수 없는 이름·누락·뒤늦은 위치 인자·타입 불일치·이동 및 대여 충돌을 검사했다. [CLI 회귀](../../tests/prototype/test_cli.py)

한정·선택 import, 클로저, 비동기 태스크, 순차와 병렬 CPU 잡, REPL 호출에서 같은 매개변수 배치를 확인했다. 실행 중인 함수나 네이티브 셀이 계속 사용할 수 있는 이름 슬롯이 달라지면 리로드는 현재 판을 유지한다. 실행 전이나 빈 프롬프트에서는 선언과 이름 있는 호출을 함께 수정한 후보를 다시 검사해 적용한다. 위치 인자만 쓰는 호출은 매개변수 이름을 바꿔도 기존 리로드 동작을 따른다. [리로드와 영향 분석 회귀](../../tests/prototype/test_cli.py)

문서·예제 98건의 설계 문법이 통과했다. 전체 실제 검사에서 인자 목록의 `:`에 대한 `E_SYNTAX`가 40건에서 0건으로 줄었다. §2.4 원문은 기본값 선언을 포함한 기존 구문에서 계속 중단됐다. 다음은 같은 원문을 전후로 비교한 사례다.

| 원본 블록 | 변경 전 | 변경 후 |
| --- | --- | --- |
| [§3.10](../03-safety.ko.md#310-실패-모델-패닉에서-안전-상태로), 221행 | 221행 25열의 이름 있는 인자에서 `E_SYNTAX` | 224행 35열의 클로저 `\|`에서 `E_SYNTAX` |
| [REST 클라이언트](../05-network-hl7.ko.md#rest-클라이언트), 197행 | 197행 66열 이름 있는 인자, 200행 23열의 `::<…>`, 206행 5열의 `for await`에서 `E_SYNTAX` | 200행 23열과 206행 5열의 `E_SYNTAX` |
| [영상 문서](../06-pacs-3d.md), 129행 | 130행 81열의 이름 있는 인자에서 `E_SYNTAX` | 130행 11열 `dicomweb::Client::connect`에서 `E_NAME` |

타입 검사 결과는 통과 57건, 지정 진단 일치 3건, 중단 28건, 지정 진단 불일치 3건, 유보 7건이다. 진단 표지 21개 중 일치 3개, 미관측 8개, 다른 코드 4개, 유보 6개다. 새로 관측된 코드 네 곳은 README 65행, 06 문서 92행과 독립 예제 `radiology_gateway.sal` 106·151행의 기존 `E_BORROW` 기대 행이다. [문서 회귀](../../tests/doc/test_compiler_examples.py)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k named_arguments
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 함수 매개변수의 리터럴 기본값

§2.4와 설계 문법은 매개변수에 `= expr`을 허용한다. 이번 시제품은 숫자 리터럴, 앞에 `-`를 붙인 숫자, 단위가 있는 수량, `bool`과 일반 문자열을 함수 선언의 타입 문맥에서 검사한다. `f64`의 기본값은 유한해야 하며 범위를 넘는 기본 리터럴은 선언에서 `E_TYPE`을 낸다. 일반 `f64` 리터럴의 범위 초과는 평가할 때 `E_RUNTIME`으로 보고한다. 매개변수 참조와 호출 등 지원 문법으로 읽힌 비리터럴 기본식은 선언에서 `E_TYPE`이며 일반 식 기본값은 후속 범위다. 명시한 인자 식은 왼쪽부터 한 번씩 평가한다. 이름 있는 호출은 중간 슬롯을 생략할 수 있고, 생략한 슬롯에는 선언에서 검사한 기본값을 전달한다. 기본값 없는 슬롯은 인자를 요구한다. [설계 §2.4](../02-syntax.ko.md#24-함수) · [인자 평가 모형](../../review/p1a-semantics/README.md)

축소한 `connect(host: &str, port: u16 = 104, timeout: f64[s] = 30[s])`를 다른 모듈에서 `connect("primary", port: 11112)`로 불렀다. AST·MIR·네이티브 모두 명시한 포트 `11112`와 기본 타임아웃 `30 s`를 출력했다. 중간 슬롯 생략, 명시값 우선, 역순 이름 인자와 출력 순서, 비동기 호출·태스크·CPU 잡도 대조했다. 잘못된 선언의 `E_TYPE`과 `E_UNIT`은 호출 여부와 관계없이 기본식의 물리적 열에 대응한다. [CLI 회귀](../../tests/prototype/test_cli.py) · [문서 회귀](../../tests/doc/test_compiler_examples.py)

호출자가 기본값을 정한다. 값만 바꾼 리로드에서 실행 중인 호출자는 전에 검사한 기본값을 쓰고 새 판의 호출자는 새 기본값을 썼다. 판별 원문을 보관한 MIR 기록을 재생해 같은 값을 확인했다. 기본값을 없애면서 새 판의 호출에 필요한 인자를 빠뜨린 후보는 `E_TYPE`으로 거부됐다. 새 판의 호출을 모두 명시적으로 고친 경우 잠시 정지한 네이티브 셀은 전에 검사한 기본값을 쓰고, 이후 셀에서 같은 인자를 생략하면 `E_TYPE`이 발생했다. CPU 잡은 생략 슬롯에도 값 매개변수를 요구하므로 기본값이 있는 `&str`을 넘기는 작업을 거부한다. Git 영향 분석에서 기본값만 바뀐 함수의 변경도 관측했다. [리로드와 영향 분석 회귀](../../tests/prototype/test_cli.py)

원본 98건의 설계 문법이 통과했다. 매개변수 목록의 `=`에서 나온 구문 진단은 1건에서 0건으로 줄었다. §2.4의 **119행 34열**은 기본값 기호를 지나쳐 **119행 86열**의 `...` 자리에서 `E_SYNTAX`를 냈다. 114행의 본문 내 함수 항목과 130행의 `constexpr` 및 `...` 진단은 남아 있다. `connect` 선언을 모듈로 옮기고 자리표시자 본문만 채운 대조에서는 `Duration`에서 `E_TYPE`을 확인했다. `Duration`을 `f64[s]`로 바꾼 대조에서는 `Result<Conn>`에서 `E_TYPE`을 확인했다. 전체 집계는 통과 57건, 지정 진단 일치 3건, 중단 28건, 지정 진단 불일치 3건, 유보 7건이다. [§2.4 원문](../02-syntax.ko.md#24-함수)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k parameter_defaults
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 함수 매개변수의 동기 기본식

함수 기본식에서 시제품의 동기 산술, 단위 연산과 함수 호출을 검사한다. 식은 선언 모듈의 이름과 가져오기를 사용하므로 그 모듈의 비공개 함수도 부를 수 있다. 선언에서는 사용할 이름과 매개변수 타입을 검사한다. 명시한 슬롯의 기본식은 평가 대상에서 빠지고, 생략한 슬롯의 기본식이 한 번 실행된다. 모듈 수준 상수와 상수 가져오기는 별도 구현 범위다. 직접 `await`, `?`, `return`이나 지역 이동 클로저 선언이 들어간 기본식과 배타·공유 자원 대여를 새로 만드는 기본 인자는 `E_TYPE`으로 진단한다.

가져온 `distance(x: i32 = triple(2))`를 부르면 AST·MIR·네이티브가 모두 선언 모듈의 비공개 `triple`에서 `20`을 한 번 출력하고 `6`을 반환했다. 호출자 쪽 동명 함수는 영향을 주지 않았다. 명시값으로 덮은 패닉 기본식은 실행되지 않았고, `2[mg] + 4[mg]`를 생략해 호출한 경우 `6 mg`를 받았다. 인자를 생략한 호출만 기본식의 효과와 의존성을 갖는다. 계약의 명시 인자 호출은 검사에 통과하고 출력하는 기본식을 사용하는 호출은 `E_TYPE`이다. 공개 형식의 소유 객체와 소멸을 대조했고 비공개 매개변수 타입 및 기본식 내부의 이동 뒤 사용은 거부됐다. [실행·효과·소유 회귀](../../tests/prototype/test_cli.py)

판별 원문을 보관한 MIR 리로드와 기록 재생에서 이전 호출자와 새 호출자가 각각 `seed(1)`과 `seed(2)`를 평가했다. 활성 네이티브 셀의 중첩 기본값을 새 판에서 제거한 경우 남아 있던 셀은 이전에 검사한 중첩 호출 값을 사용한다. 새 셀은 새 선언과 기본식으로 검사한다. [리로드와 기록 회귀](../../tests/prototype/test_cli.py)

원문 98건이 설계 문법을 통과했고, 실제 타입 검사의 진단과 집계는 앞선 리터럴 기본값 대조와 같았다. 통과 57건, 지정 진단 일치 3건, 중단 28건, 지정 진단 불일치 3건, 유보 7건이다. §2.4는 본문 내 함수 항목, `...`, `constexpr` 등 기재한 원문 위치에서 계속 중단됐다. 선언의 함수 이름을 잘못 쓴 축소 예제에서는 값이 명시된 호출만 있어도 기본식 시작 열의 `E_NAME`을 관측했다. [문서 회귀](../../tests/doc/test_compiler_examples.py)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k general_parameter_default
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 함수 본문 생략

시제품의 Markdown 검사에서 함수 본문 전체를 `{ ... }`로 쓸 수 있다. 파서가 원문의 토큰을 읽고 실제 함수 선언을 검사한다. 명시한 반환 타입이 있는 `i32`와 `Result<u8>` 선언을 확인했다. 매개변수 타입, 기본식, `pre`와 `post`의 오류는 Markdown 원문의 행·열에서 검출한다. 성공 타입을 추론하는 `Result<_>`에는 생략한 본문 대신 구체적인 반환 타입을 쓴다. 생략하지 않은 호출자에서 인자 타입, 생략 슬롯 기본식의 출력 효과, 소유 인자 중복 이동의 진단을 대조했다. 생략된 본문의 반환값·효과·소유권은 증거 범위에서 제외한다. 효과를 확인하지 못한 함수에 이르는 호출에는 일반 인자·반환 타입 검사를 적용하며, 효과가 제한된 계약·`assert`·CPU 잡에서는 호출 위치에서 `E_TYPE`을 낸다. [문서 위치 회귀](../../tests/doc/test_compiler_examples.py) · [CLI 회귀](../../tests/prototype/test_cli.py)

이 경로는 `check --library --doc-omissions --stdin NAME`의 표준 입력에 적용된다. 독립 `.sal` 예제와 가져오는 파일은 일반 문법을 사용한다. 일반 `check`, AST·MIR 실행, LLVM 출력과 네이티브 빌드는 생략 표시에 `E_SYNTAX`를 반환한다. 다른 본문 토큰이 섞인 `...`는 함수 생략 문법에 어긋나며, 문자열과 주석 속의 `...`는 일반 문법대로 처리한다. 구조체와 제어 블록은 각 생략 규칙을 따른다. [문서 검사 경로](../../tools/doccheck/README.ko.md#시제품에서-타입-검사하기)

원문 98건에서 설계 문법은 모두 통과했다. §2.4의 **119행 86열** `connect` 생략 진단과 **130행 42열**의 복구 진단이 사라졌다. 114행 1열의 지역 함수, 복구 중 120행 1열의 `let`, 130행 1열의 `constexpr` 및 합성 래퍼의 닫는 중괄호 진단은 남아 있다. 해당 블록은 구문 오류 때문에 전체 선언의 타입 검사까지 도달하지 않았다. `connect` 한 줄을 그대로 모듈에 둔 대조에서는 `Duration`이 `E_TYPE`이었고, 이를 `f64[s]`로 바꾼 경우에는 `Result<Conn>`이 `E_TYPE`이었다. 두 타입을 `f64[s]`와 `Result<u8>`로 바꾼 대조는 생략 표시를 그대로 두고 통과했다. 다른 블록의 결과와 집계는 이전과 같다. 일반 통과 57건, 지정 진단 일치 3건, 중단 28건, 지정 진단 불일치 3건, 유보 7건이다. 지역 함수와 `constexpr`, 다른 위치의 생략 및 미충족 기대 진단이 남아 있어 §8.6의 전체 문서 타입 검사 완료 조건은 충족되지 않았다. [§2.4 원문](../02-syntax.ko.md#24-함수) · [로드맵 §8.6](../08-roadmap.ko.md#실행되는-문서)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k documentation_omissions
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 구조체 본문 생략

`check --library --doc-omissions --stdin NAME`에서 `struct Name { ... }`를 모듈과 블록 범위의 필드 없는 명목 타입으로 검사한다. `Name {}`를 만들고, 타입을 적고, 해당 값을 전달할 수 있다. 같은 이름의 두 선언은 별개의 타입이다. 생략 구조체의 필드 읽기와 이름 있는 초기화에서는 실제로 해석한 구조체 선언을 확인해 원본 필드 위치에서 `E_DOC_FRAGMENT`를 보고한다. 비공개 필드, 다른 구조체의 없는 필드, 일반 타입 오류와 다른 함수에서 나온 진단은 그대로 남는다. 생략한 구조체를 전달하는 `assert` 대조는 빈 구조체와 같은 결과를 냈다. 실제 출력하는 소멸자를 넣으면 같은 호출에서 `E_TYPE`을 보고한다. 생략 상태에서 얻은 타입·이동·효과 검사의 증거는 표시된 빈 레이아웃에 한한다. [CLI 회귀](../../tests/prototype/test_cli.py) · [진단 카탈로그](../../tests/prototype/test_diagnostics_catalog.py)

표지가 없는 Markdown 블록은 `fragment_required`와 진단을 갖고 중단된다. 작성자가 `fragment` 표지에 사유와 검토자를 공급한 블록은 기존 20% 상한에 포함되고 설계 문법 검사를 계속 받는다. 일반 실행과 빌드, 독립 예제와 링크한 소스는 `{ ... }`를 거부한다. 문자열·주석 내용이나 중첩 블록은 구조체 생략 표시에 해당하지 않는다. [Markdown 위치와 표지 회귀](../../tests/doc/test_compiler_examples.py) · [작성 규칙](../../tools/doccheck/README.ko.md#시제품에서-타입-검사하기)

원문 98건의 설계 문법이 모두 통과했고 시제품의 개별 진단과 집계는 직전 판과 같다. §2.11 원문 블록은 312행 1열의 `#[`와 3열의 `derive` 진단에서 중단된다. 314행의 `struct CtSlice { ... }`를 그대로 둔 별도 모듈과 지역 선언 대조에서는 일반 검사에 `E_SYNTAX`, 문서 검사에 종료 코드 0을 관측했다. 지역 대조는 `CtSlice {}`를 실제 타입에 바인딩했다. 원문의 매크로와 어트리뷰트 및 기대 진단 가운데 미충족 항목은 남아 있다. [§2.11 원문](../02-syntax.ko.md#211-어트리뷰트와-매크로) · [로드맵 §8.6](../08-roadmap.ko.md#실행되는-문서)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k documentation
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 제어 블록 생략

시제품에서 Markdown의 `{ ... }`가 지원되는 블록 식 전체이면 빈 블록으로 타입 검사한다. `if`·`if let`·`else`, `while`·`while let`, 동기 `for`, 개별 `match` 분기, `let … else`와 태스크 스코프 본문이 이 경로를 쓴다. 조건과 반복 대상의 타입, 패턴의 전수성 및 바인딩 범위, 머리 식의 출력 효과를 일반 검사기로 대조했다. 생략 분기는 `void`이므로 값이 필요한 분기와 조합하면 `E_TYPE`이다. `let … else`의 빈 실패 블록은 탈출 요구를 만족하지 않아 `E_MATCH`가 나온다. 중첩한 빈 블록 바깥의 실제 문장은 계속 검사한다. [CLI 회귀](../../tests/prototype/test_cli.py)

문서 전용 표준 입력 검사에서만 이 구문을 허용한다. 일반 `.sal`의 검사·실행·빌드와 가져오는 파일은 같은 코드에 `E_SYNTAX`를 보고한다. 소멸자와 이동 클로저의 직접 본문, `match` 분기 목록 전체, `for await`와 `loop`에는 빈 블록 변환을 적용하지 않는다. Markdown의 상태는 일반 타입 검사 결과를 따른다. 인용 블록에서 정상 `for`와 `if` 꼬리를 `Result<void>`로 검사했고, 잘못된 조건이나 반복 대상은 원본 행·열의 `E_TYPE`으로 대조했다. [Markdown 위치 회귀](../../tests/doc/test_compiler_examples.py)

원문 98건이 설계 문법을 통과했고 시제품의 항목별 진단·판정·기대 진단 집계는 직전 판과 같다. §2.10 전체 블록은 282행의 지역 `async fn`과 `&PacsClient`에서 먼저 막힌다. 292행의 `for await msg in mllp_stream { ... }`를 별도로 검사하면 비동기 반복의 `await`에서 `E_SYNTAX`가 난다. 배열을 준비하고 `await`만 뺀 대조는 일반 검사에서 `...`의 `E_SYNTAX`, 문서 검사에서 종료 0을 냈다. 따라서 이 변경의 증거는 지원되는 문법에서 빈 몸체를 검사한 범위에 한한다. [§2.10 원문](../02-syntax.ko.md#210-비동기와-구조적-동시성) · [로드맵 §8.6](../08-roadmap.ko.md#실행되는-문서)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k documentation
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 지역 String의 대여 수명

시제품은 `String::from`이 만드는 문자열을 소유 값으로 검사한다. 이름 있는 소유자에서 만든 `&owner`는 원래 소유자의 범위를 가진다. 별칭, 블록 꼬리, `if`·`match`의 갈래, 명시 `return`과 함수 꼬리에서 그 출처를 보존한다. 지역 참조가 소유자의 범위를 벗어나면 `E_LIFETIME`이다. 살아 있는 공유 대여 중 소유자 이동·재할당 및 대여의 집합체 보관·이동 클로저 캡처는 `E_BORROW`다. `&str`로 전달할 때는 `&owner`를 쓰고 `String::from(view)`로 소유 값을 만든다. 소유권을 넘기는 함수 서명과 집합체 필드에는 `String`을 명시한다. 기존 일반 `str`와 `&str` 호출, 정적 문자열 반환 및 소유 반환을 세 실행기에서 대조했다. 세 실행기는 기존 텍스트 값 표현을 사용한다. [CLI 회귀](../../tests/prototype/test_cli.py) · [진단 카탈로그](../../tests/prototype/test_diagnostics_catalog.py)

동기 `&str` 매개변수를 통해 대여를 사용할 수 있다. 생산 검사기는 반환식에서 도달할 수 있는 형식 매개변수의 출처를 모으고 호출 시 실제 인자로 치환한다. 한 입력을 돌려주는 함수, 입력을 읽고 정적 문자열을 돌려주는 함수, 두 입력 중 하나를 반환하는 함수를 가져온 모듈에서 대조했다. 검사의 진행 중인 재귀 호출과 생략한 함수 본문의 문자열 반환은 전달된 대여 입력을 보수적으로 포함한다. 리로드는 활성 이전 코드가 쓰는 반환 출처의 전제를 확인한다. 이전 코드가 의존하는 대여 입력을 새 함수가 반환에 추가하면 거부하고, 실행 전이나 호출이 끝난 뒤에는 새 소스로 검사한 후보를 적용할 수 있다. 실행 전에 적용한 새 판을 저장하는 MIR 기록과 재생은 같은 결과를 냈다. 이 단계의 증거는 문자열의 지역 공유 대여와 동기 호출에 한한다. [P1a 모형](../../review/p1a-semantics/README.md) · [로드맵 §8.5](../08-roadmap.ko.md#85-p1a의-핵심-난제-대여-검사기)

§3.2 **40–43행**의 함수를 그대로 읽고 모듈 머리와 빈 줄로 원래 행을 보존했다. 이 입력은 앞선 판에서 41행 13열의 `String::from`에 `E_NAME`을 냈다. 현재 판은 **42행 5열** `&s`에서 `E_LIFETIME`을 낸다. 34행에서 시작하는 원문 전체 블록은 40행 1열의 지역 `fn`과 복구 중 46행 1열의 `for`에서 `E_SYNTAX`로 중단된다. 따라서 42행은 전체 원문 집계에서 여전히 미관측이다. `Volume`·`RenderJob`과 `series`의 외부 문맥 및 해당 대여·메서드 구문은 별도 범위다. [§3.2 원문](../03-safety.ko.md#32-소유권과-borrow) · [원문 위치 회귀](../../tests/doc/test_compiler_examples.py)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k string_borrows
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 비캡처 지역 함수

문법 5절의 `stmt`에 속하는 함수 항목을 production 파서가 블록 안의 선언으로 보존한다. 시제품은 선언 위치부터 그 블록의 끝까지 동기 `fn`과 `async fn`을 이름으로 호출한다. 같은 블록에서 함수 이름이 중복되면 `E_NAME`이다. 다른 블록의 동명 함수와 모듈 함수는 각 선언 위치로 구분한다. 지역 함수는 자기 이름으로 재귀 호출할 수 있고 선언 시점에 보이는 다른 함수와 타입을 참조한다. 함수 몸체와 계약·기본식에 접근할 수 있는 값은 자신이 가진 바인딩과 매개변수다. 호출자나 바깥 함수의 지역값은 캡처하지 않는다. 호출 여부에 관계없이 선언과 몸체를 검사한다. [설계 문법 5절](../../spec/grammar.ebnf) · [CLI 회귀](../../tests/prototype/test_cli.py)

정상 코드에서 이름 가림, 재귀, 다른 모듈의 지역 함수·기본식, 지역 비동기 함수의 `await`와 스코프 제출, 지역 CPU 잡의 결과를 AST·MIR·네이티브에서 대조했다. `inspect`의 동명 함수 정의와 참조는 실제 해석된 선언에 대응한다. 이전 프레임이 지역 함수를 호출하면 그 프레임의 판을 사용한다. 이후 프레임에는 새 몸체가 적용된다. 활성 지역 술어의 이전 코드가 동적으로 부르는 모듈 함수 및 암시적 소멸자의 효과가 넓어지는 리로드는 거부한다. 이름만 같은 지역 함수와 모듈 함수의 효과는 구별한다. [탐색과 리로드 대조](../../tests/prototype/test_cli.py)

§3.2의 **40–43행** 함수 원문을 호출하지 않는 지역 함수로 감싸 원래 행을 맞췄다. 일반 검사기가 **42행 5열** `&s`에서 `E_LIFETIME`을 보고했다. 지역 함수 구현 직후, 34행에서 시작하는 전체 블록의 처음 진단은 기존 **40행 1열** 지역 `fn`에서 **51행 25열** 일반 클로저 `|i|`로 바뀌었다. 46행 1열의 복구 진단도 사라졌다. 전체 블록에서 42행 기대 진단은 여전히 미관측이다. 해당 클로저, 외부 `Volume`·`RenderJob`·`series`와 기타 대여 문맥은 별도 범위다. [§3.2 원문](../03-safety.ko.md#32-소유권과-borrow) · [원문 위치 대조](../../tests/doc/test_compiler_examples.py)

설계 문법은 원문 98건을 모두 통과했다. 타입 검사 집계는 일반 통과 57건, 지정 진단 일치 3건, 중단 28건, 지정 진단 불일치 3건, 유보 7건이다. 원문별 진단이 바뀐 다른 세 블록은 §2.4의 `constexpr`, §2.7의 `&PatientId`와 문자열 토큰, §2.10의 `&PacsClient`와 `for await`에서 중단한다. [원문 §2.4·§2.7·§2.10](../02-syntax.md)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k local_function -k local_async_functions
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 비캡처 일반 클로저

일반 파서는 `|매개변수| 식`과 `|매개변수| { … }`, `||`와 블록 앞의 명시 결과 타입을 읽는다. 시제품은 매개변수 타입을 명시한 동기 클로저를 `let`에 바인딩하여 이름으로 호출한다. 즉시 호출하는 리터럴의 생략 타입은 해당 위치 인자의 실제 타입으로 정한다. 인자 식은 소스 순서대로 한 번씩 실행한다. 본문은 매개변수, 자신의 지역값, 선언 위치의 정적 함수와 타입을 참조한다. 매개변수·결과 타입과 술어의 효과를 검사하고 묵시 캡처는 `E_BORROW`로 보고한다. 호출 가능 값의 전달·중첩, 고차 API의 인자 문맥, 묵시 대여 캡처, 지역 `String`을 대여한 인자의 전달과 `async` 클로저는 후속 범위다. MIR 디버거와 네이티브 REPL의 리로드 대조에서는 활성 호출자가 기존 클로저 본문을, 새 호출자가 새 본문을 실행했다. 기존 `move` 클로저의 캡처·호출 규칙을 유지한다. [§2.9 설계](../02-syntax.ko.md#29-클로저와-파이프라인) · [세 실행기 및 타입·효과 회귀](../../tests/prototype/test_cli.py)

§3.2의 **51행 25열** `|i|`에서 나던 `E_SYNTAX`가 사라졌다. 검사기는 34행에서 시작하는 원문 전체 블록에서 **35행 11열** `Volume::load`에 `E_NAME`을 보고한다. 외부 `Volume`, `RenderJob`과 `series` 선언 및 `retain`의 고차 인자 문맥이 남아 있다. 37행 `E_MOVE`, 42행 `E_LIFETIME`, 48행 `E_BORROW`는 전체 블록에서 여전히 미관측이다. 원문의 40–43행 함수만 제자리에 둔 독립 대조에서는 **42행 5열** `E_LIFETIME`을 계속 보고한다. [§3.2 원문](../03-safety.ko.md#32-소유권과-borrow) · [원문 위치 대조](../../tests/doc/test_compiler_examples.py)

`994a55c`와 비교한 동일 원문 98건의 설계 문법 및 타입 검사 결과 분류는 그대로다. 일반 통과 57건, 지정 진단 일치 3건, 중단 28건, 지정 진단 불일치 3건, 유보 7건이다. 중단·불일치 31건 중 첫 진단이 `E_SYNTAX`인 원문은 25건에서 21건으로 줄었다. §3.2 외에 §3.10의 `Supervisor::new`, §6.2의 `Association::connect`, §7.3의 `Result` 제약이 앞선 진단으로 드러났다. §2.9와 `examples/radiology_gateway.sal`에서 일반 클로저 위치의 진단이 사라졌으며 `move`의 식 본문과 파이프라인 같은 별도 구문은 여전히 막혀 있다. 원문 기대 진단은 일치 3개, 미관측 8개, 다른 코드 4개, 유보 6개다. 동결 UI의 단위·좌표계·PHI·소유권 실패와 수정 예제 네 쌍은 기존 기대와 일치했다. [동결 UI 표본](../../tests/ui/p1a-baseline.json)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k closure
python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus -k p1a_ui_baseline
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 구조체 연관 함수

§2.5의 구조체 본문에 수신자 없는 함수를 선언하고 `Type::name(...)`으로 부를 수 있다. 함수 본문과 서명, 인자 평가와 이동은 일반 함수와 같은 경로로 검사한다. 이름의 기준은 실제 명목 구조체 선언이다. 연결된 모듈의 공개 타입과 공개 함수는 모듈 한정자·선택 가져오기·재수출 별칭을 통해 호출할 수 있다. 블록에서 같은 이름의 타입을 선언하면 바깥 타입의 연관 함수도 가려진다. 수신자 `self`를 선언하는 메서드와 일반 명목 공유 대여는 후속 범위다. [§2.5 설계](../02-syntax.ko.md#25-구조체-소멸자-메서드) · [CLI 대조](../../tests/prototype/test_cli.py)

축소 실행 예제에서 명목 `Volume`의 소유권을 `RenderJob::new(Volume)`에 전달했다. AST·MIR·네이티브 실행에서 같은 ID를 읽고 원래 값의 소멸자가 한 번 실행됐다. 전달한 다음 원래 이름에서 필드를 읽는 반례는 `E_MOVE`다. 다른 명목 타입의 인자와 비공개 멤버·타입, 중복 선언, 미호출 함수의 잘못된 반환도 각 원본 위치에서 거부했다. `inspect`의 연관 함수 참조와 네이티브 REPL의 별칭 중단점은 실제 선언에 연결됐다. [CLI 대조](../../tests/prototype/test_cli.py)

`ef7d8f6` 전후 원문 98건의 문법 결과, 컴파일러 진단 목록 및 기대 진단을 대조해 차이가 없음을 확인했다. §2.5 전체 블록은 **140행 14열**의 `Vec<PresentationContext>` 구문에서 중단된다. §3.2는 합성 API 선언과 명시 `Result<Volume>`, `&Series`의 공유 대여, `vol.dims()`의 관찰자 및 진단 순서가 남아 있다. 연관 함수 구현 직후의 검사기는 명시한 명목 성공 타입의 `Result<Volume>`를 거부했다. 전체 블록의 처음 진단은 여전히 **35행 11열** `Volume::load`의 `E_NAME`이다. 따라서 전체 블록의 37행 `E_MOVE`, 42행 `E_LIFETIME`, 48행 `E_BORROW`는 승격하지 않았다. [§3.2 원문](../03-safety.ko.md#32-소유권과-borrow)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k associated_func
python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus -k p1a_ui_baseline
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 명시한 명목 Result 성공 타입

기본 `Error`를 쓰는 `Result<T>`의 성공 타입으로 구조체·열거형을 명시할 수 있다. 함수·연관 함수의 서명, 값 바인딩과 집합체 필드에 같은 타입을 쓴다. 선언이 같으면 가져오기와 재수출 별칭을 사용해도 같은 성공 타입이다. 서로 다른 모듈의 동명 선언은 구별한다. `Result<_>`로 추론한 같은 성공값과 함께 쓸 수 있다. 사용자 정의 오류 타입은 후속 범위다. [구체 타입과 기존 추론 회귀](../../tests/prototype/test_cli.py)

축소 예제의 `Volume::load`는 실제 `Result<Volume>`을 반환한다. 명목 열거형 결과를 반환하는 호출자가 `?`로 실패를 전파할 때 세 실행기에서 공통 오류의 값을 확인했다. 정상 분기의 소유값은 이동해 소멸자가 한 번 실행된다. 비공개 성공 타입을 드러내는 호출, 잘못된 성공값, 이동 후 재사용, 직접·간접 레이아웃 순환, 보호값 출력과 술어에서의 숨은 소멸 효과를 거부한다. MIR·네이티브 리로드에서 동명 필드를 가진 다른 명목 성공 타입으로 바꾸는 후보를 거부했고, 본문만 고치면 진행 중인 호출은 보유한 기존 값을, 새 호출은 새 값을 사용했다. AST REPL에서 지역 타입을 담은 결과를 다음 셀에서 분해했으며, 연결 파일의 깊이 한도 진단은 실제 사용 위치를 가리켰다. [세 실행기 및 리로드 대조](../../tests/prototype/test_cli.py)

§2.4의 `Result<Conn>`과 본문 생략은 명목 `Conn`을 제공한 축소 시그니처에서 검사했다. 원문 **119행** 선언 전체에 같은 `Conn`을 제공하면 **119행 50열**의 `Duration` 타입에서 중단된다. §2.4 전체 블록의 첫 진단은 여전히 `constexpr` 구문이다. 명목 Result 구현 직후에는 §3.2 전체가 **35행 11열** `Volume::load`에서 `E_NAME`이었으며, 실제 서명을 연결하려면 `&Series` 대여와 합성 API 문맥이 필요하다. 두 블록 모두 진단 일치로 승격하지 않았다. [§2.4 원문](../02-syntax.ko.md#24-함수) · [§3.2 원문](../03-safety.ko.md#32-소유권과-borrow) · [원문 선언 위치 회귀](../../tests/doc/test_compiler_examples.py)

`c875997` 전후 98건 모두 같은 설계 문법 결과와 타입 검사 분류를 유지했다. 기대 진단도 같았다. §7.3 **116행 39열**의 사용자 오류 타입 진단 문구만 지원 범위에 맞게 바뀌었으며 `E_TYPE`은 유지된다. [§7.3 원문](../07-regulatory.ko.md#73-추적성) · [동결 UI 표본](../../tests/ui/p1a-baseline.json)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k nominal_result -k inferred_result
python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus -k p1a_ui_baseline
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 동기 함수의 구조체 공유 대여

함수 및 연관 함수의 동기 매개변수에 `&Series`처럼 명목 구조체 공유 타입을 적는다. 이름 있는 소유자에 `&`를 붙여 인자로 보내고, 받은 참조는 같은 타입의 매개변수에 이름으로 전달한다. 읽는 동안 호출자에게 소유권이 남는다. 뒤따르는 인자에서 소유자 이동·재할당 또는 일시 중단을 일으키면 거부한다. 필드·배열의 복사 가능한 값을 읽을 수 있고, 소유 필드를 꺼내거나 참조를 반환·저장·캡처할 수 없다. 내부 공유 상태를 바꿀 수 있는 핸들의 추출과 자식 태스크 전달도 차단한다. [§8.5 1차 분석](../08-roadmap.ko.md#85-p1a의-핵심-난제-대여-검사기) · [CLI 회귀](../../tests/prototype/test_cli.py)

다른 모듈의 재수출 별칭으로 가져온 `Series`에 같은 참조를 여러 슬롯으로 전달했다. 중첩 필드, 고정 배열 및 소유 문자열을 관찰하고 `Volume::load`의 명목 결과를 받아, AST·MIR·네이티브에서 같은 값을 출력하고 원래 소멸자를 한 번 실행했다. 다른 명목 타입과 비공개 필드, 살아 있는 대여 도중의 이동·변경, 비동기 매개변수, 자식 전달은 진단으로 대조했다. [실행 및 진단 대조](../../tests/prototype/test_cli.py)

§8.6의 서두는 `series: Series`와 `Volume::load(series: &Series) -> Result<Volume>`, `RenderJob::new(volume: Volume) -> RenderJob`의 선언을 제공한다. 본문 생략은 문서 검사에 명시한 프렐류드 파일 하나에서 허용한다. 공유 매개변수 구현 직후에는 원문 **35·36행**을 검사한 뒤 **37행 5열** `vol.dims()`에 `E_NAME`이 발생한다. 37행의 `E_MOVE` 표지는 다른 코드, 42행의 `E_LIFETIME`과 48행의 `E_BORROW`는 미관측이다. 37행만 빈 줄로 바꾼 대조에서 **42행 5열** `E_LIFETIME`을 관측했다. `.dims()`의 공유 수신자, `series.instances`의 대여 순회·변경 및 `retain`은 후속 범위다. [합성 서명](../../tests/doc/prelude/med/doc_ownership.sal) · [§3.2 원문](../03-safety.ko.md#32-소유권과-borrow) · [원문과 대조 시험](../../tests/doc/test_compiler_examples.py)

`9322f43` 전후 설계 문법은 원문 98건 모두 통과했다. 컴파일러 분류는 일반 통과 57건, 지정 진단 일치 3건, 중단 27건, 지정 진단 불일치 4건, 유보 7건이다. 기대 진단은 일치 3개, 미관측 7개, 다른 코드 5개, 유보 6개다. §3.2 외 여섯 원문에서는 공유 명목 타입을 읽어 기존 `&` 진단을 지나갔거나 그 문구가 바뀌었다. 첫 구문 진단이 남은 원문에서는 역참조, 제네릭, 선택 타입, 구조체 갱신 같은 별도 문법에서 막힌다. 동결 UI 네 쌍의 실패와 수정 예제는 기존 기대대로였다. [동결 UI 표본](../../tests/ui/p1a-baseline.json)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k shared_structure_parameters
python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus -k p1a_ui_baseline
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 공유 수신자 메서드와 앞 문장의 이동 검사

구조체의 동기 `fn name(&self, ...)`는 수신자의 실제 명목 타입에서 선택한다. 일반 함수와 같은 인자·결과·공개성·효과 검사를 적용하고, 공유 참조를 받는 함수에서도 메서드를 호출할 수 있다. 수신자를 먼저 평가하고 호출이 끝날 때까지 소유권은 호출자에게 둔다. 뒤 인자의 계산이 그 소유자를 옮기거나 바꾸려 하면 거부한다. `&mut self`와 값 수신자, 비동기 공유 메서드는 후속 범위다. AST·MIR·네이티브에서 필드·배열 원소·임시값 수신자의 실제 값과 소멸 순서를 대조했다. 편집기는 본문을 선언한 타입으로 연결하고, 리로드는 본문 교체를 허용하며 메서드가 수신자 없는 연관 함수로 바뀌면 거부한다. [§2.5 설계](../02-syntax.ko.md#25-구조체-소멸자-메서드) · [CLI 대조](../../tests/prototype/test_cli.py)

함수 본문을 검사하는 중 뒤 문장에서 진단이 나면, 그 전에 완전히 타입 검사한 문장까지만 기존 이동 분석에 전달한다. 앞 문장에 이동 오류가 있으면 먼저 보고하며, 진단 상한에 여유가 있으면 뒤 진단을 이어 보고한다. 부분 검사한 문장과 계약의 이동 판정에는 이 경로를 사용하지 않는다. [진단 순서와 상한 대조](../../tests/prototype/test_cli.py)

§3.2 문서 프렐류드에 3축의 정수 크기를 돌려주는 `Volume.dims(&self)` 합성 서명을 더했다. **원문 전체**에서 **37행 1열** `vol`의 `E_MOVE`와 **42행 5열** `&s`의 `E_LIFETIME`을 관측했다. `series.instances`를 순회하며 변경하는 48행의 `E_BORROW`는 미관측이고, 해당 블록 전체의 분류는 중단이다. 37행만 비운 사본은 42행의 수명 진단을 별도로 재현한다. [§3.2 원문](../03-safety.ko.md#32-소유권과-borrow) · [합성 서명](../../tests/doc/prelude/med/doc_ownership.sal) · [원문 대조 회귀](../../tests/doc/test_compiler_examples.py)

`1850196` 전후 설계 문법은 98건 모두 통과했다. 컴파일러 진단이 바뀐 원문은 §3.2 한 건이다. 현 분류는 일반 통과 57건, 지정 진단 일치 3건, 중단 28건, 불일치 3건, 유보 7건이다. 진단 표지는 일치 5개, 미관측 6개, 다른 코드 4개, 유보 6개다. 동결 UI 네 쌍을 대조했다. [동결 UI 표본](../../tests/ui/p1a-baseline.json)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k shared_method -k complete_prefix
python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus -k p1a_ui_baseline
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 소유 컬렉션 `Vec<T>`

`Vec::<T>::new()`는 비어 있는 가변 길이 컬렉션을 만든다. `push(value)`는 `var` 또는 그 필드의 컬렉션에 원소를 하나 추가한다. `len()`은 소유권을 유지하며 현재 길이를 `i32`로 반환한다. 복사 불가 원소는 평가와 공간 확보를 마친 뒤 컬렉션으로 옮긴다. 컬렉션이 해제될 때 원소는 삽입 역순으로 한 번씩 소멸한다. AST·MIR·네이티브에서 빈 길이, 수입 명목 타입, 공유 매개변수의 필드 길이, 삽입 후 이동 오류, 뒤 원소 평가 실패의 해제 순서를 대조했다. 고정 배열의 길이와 첨자 의미는 그대로다. [세 엔진 및 진단 회귀](../../tests/prototype/test_cli.py)

이번 시제품 범위는 지원 스칼라·소유 `String`과 모듈에 선언한 구조체·열거형 원소다. 공유 참조 원소, 중첩 `Vec` 및 `Vec`를 거치는 재귀 레이아웃은 아직 지원하지 않는다. 이 결과는 일반 프로그램의 소유·실행 근거다. 안전등급별 동적 할당 제한, 공유 순회, `remove`, `retain`은 후속 범위다. [할당 규칙](../07-regulatory.md)

§3.2의 합성 `Series`가 `Vec<Instance>` 필드를 갖게 했다. **원문 전체**는 이전과 같은 37행 1열 `E_MOVE`, 42행 5열 `E_LIFETIME` 두 진단을 낸다. 앞의 두 결함만 비운 사본은 46행 13열 `&series.instances`에서 `E_BORROW`를 낸다. 현재 공유 구조체 참조는 동기 호출로만 전달할 수 있어 이 진단은 공유 순회가 시작되기 전에 발생한다. 48행의 목표 변경 충돌은 미관측이다. [§3.2 원문](../03-safety.ko.md#32-소유권과-borrow) · [합성 컬렉션 선언](../../tests/doc/prelude/med/doc_ownership.sal) · [원문 대조](../../tests/doc/test_compiler_examples.py)

`473938b` 전후의 원문 98건은 설계 문법을 모두 통과했다. §2.5는 `Vec` 타입 구문 대신 146행의 가변 수신자에서 멈추고, §2.10은 282행의 `Vec` 구문 진단 없이 292행의 `for await` 진단을 유지한다. `examples/radiology_gateway.sal`에서는 `Vec` 타입 구문 진단 두 개가 사라졌다. 다른 항목의 진단과 전체 분류·표지 집계는 동일하다. [동결 UI 표본](../../tests/ui/p1a-baseline.json)

## 공유 Vec 순회

`for value in &values`는 이름 있는 `Vec` 또는 그 필드를 한 번 평가하고 앞에서부터 순회한다. 스칼라는 복사한다. 소유 구조체와 열거형 페이로드는 이동하지 않고 빌린다. `String` 원소는 반복 본문에 묶인 `&str`로 읽는다. 같은 컬렉션을 바꾸거나 소유자를 옮기는 작업과 대여를 품은 정지는 `E_BORROW`다. 별개 필드의 컬렉션은 바꿀 수 있다. `break`·`continue`·`return`, 빈 컬렉션, 반복 뒤 추가와 원소의 역순 소멸을 AST·MIR·네이티브에서 확인했다. [회귀 시험](../../tests/prototype/test_cli.py) · [안내서 예제](../guide/safety.ko.md#소유하는-컬렉션-vec)

§3.2 원문 전체는 앞과 같은 37행 1열 `E_MOVE`와 42행 5열 `E_LIFETIME`을 낸다. 이 두 결함을 비운 사본에서는 46행의 공유 순회와 47행의 관찰자 호출을 검사한 뒤 **48행 26열**에서 `remove`가 없다는 `E_NAME`을 관측했다. 목표 `E_BORROW`는 `remove` 구현 뒤 검사한다. [원문 대조](../../tests/doc/test_compiler_examples.py)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k vector
python3 -IB tests/doc/test_compiler_examples.py
python3 -IB tests/doc/test_guide_examples.py
```

## Vec 원소 꺼내기

`remove(index)`는 가변 컬렉션의 0부터 시작하는 `i32` 첨자를 검사한다. 범위 안이면 원소를 호출자에게 옮기고 나머지 원소의 순서를 보존한다. 범위 밖이면 컬렉션을 변경하기 전에 패닉한다. AST·MIR·네이티브에서 중간 원소를 꺼낸 결과, 명목 원소와 `String`의 소유권, 범위 실패와 다음 인자에서 패닉한 경우의 정리 순서를 대조했다. [회귀 시험](../../tests/prototype/test_cli.py) · [안내서 예제](../guide/safety.ko.md#소유하는-컬렉션-vec)

§3.2의 앞 두 결함만 비운 사본은 **48행 16열** `instances`에서 `E_BORROW`를 낸다. 수신 컬렉션을 바로 위 루프에서 빌렸다는 진단이다. 원문 전체에서는 지역 함수 `tag_label`의 검사 오류에서 멈춰 **37행 1열 `E_MOVE`와 42행 5열 `E_LIFETIME`**을 보고한다. 따라서 원문 전체의 분류와 집계는 이전과 같다. 51행의 `retain`은 후속 범위다. [원문](../03-safety.ko.md#32-소유권과-borrow) · [원문 대조 시험](../../tests/doc/test_compiler_examples.py)

## 지역 함수 본문의 진단 복구

`check --max-errors N`은 진단 한도에 여유가 있으면 서명과 기본식 검사를 마친 지역 함수의 본문 오류를 보존하고 뒤 문장으로 진행한다. 지역 본문과 바깥 범위의 이동 오류는 원문 순으로 보고한다. 서명·기본식·결과 타입 추론의 진단에서는 계속하지 않으며, 실행·빌드에 필요한 분석은 첫 진단에서 끝난다. [상한·중첩·실행 회귀](../../tests/prototype/test_cli.py)

문서 프렐류드를 연결한 §3.2 **원문 전체**에서 **37행 1열 `E_MOVE`**, **42행 5열 `E_LIFETIME`**, **48행 16열 `E_BORROW`**를 차례로 관측했다. 원문 위치와 세 기대 표지가 하나씩 일치해 블록이 지정 진단 일치로 분류된다. 세 결함만 비운 사본은 **51행 25열**의 클로저 인자에 `E_TYPE`을 낸다. 인자만 정수로 바꾼 대조는 **51행 18열**의 `retain` 이름에 `E_NAME`을 내므로 그 메서드와 콜백 인자 지원은 후속 범위다. [원문](../03-safety.ko.md#32-소유권과-borrow) · [원문 대조 시험](../../tests/doc/test_compiler_examples.py)

설계 원문 98건의 타입 감사 결과는 일반 통과 57건, 지정 진단 일치 4건, 차단 27건, 지정 진단 불일치 3건, 유보 7건이다. 진단 표지 21개 중 일치 6개, 미관측 5개, 다른 코드 4개, 유보 6개다. 사용자 안내서를 더한 전체 129건은 설계 문법을 통과했고, 컴파일러 집계는 일반 통과 82건, 지정 진단 일치 10건, 차단 27건, 지정 진단 불일치 3건, 유보 7건이다.

```sh
make -C compiler/prototype
python3 -IB tests/doc/test_compiler_examples.py
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Vec 조건부 보존

`retain(|value| …)`은 가변 컬렉션의 원소를 앞에서부터 동기 비캡처 클로저에 한 번씩 전달한다. 스칼라는 복사하고, 소유 값은 빌린다. `true`인 원소는 순서대로 남고 `false`인 원소는 즉시 소멸한다. 빈 구간에 남길 원소를 한 번씩 옮겨 컬렉션 정리에 원소 수에 비례한 시간이 든다. 클로저나 소멸자가 패닉해도 이미 제거한 원소는 다시 해제되지 않는다. 컬렉션을 가진 상위 구조체 소멸자는 검사하지 않은 원소까지 올바른 길이와 순서로 읽는다. AST·MIR·네이티브와 로드한 함수를 부르는 REPL에서 대조했다. [실행 회귀](../../tests/prototype/test_cli.py) · [사용자 예제](../guide/safety.ko.md#소유하는-컬렉션-vec)

문서 검사의 §3.2 프렐류드는 `initial_series: Series`를 받아 합성 서두에서 `var series = initial_series;`를 선언한다. 원문 블록과 위치를 유지한 전체 검사에서는 **37행 1열 `E_MOVE`**, **42행 5열 `E_LIFETIME`**, **48행 16열 `E_BORROW`**가 그대로 일치했다. 앞의 세 결함을 비운 사본의 **51행 `series.instances.retain(|i| !i.is_duplicate());`**는 타입 검사를 통과했다. 같은 사본에 불변 매개변수 `series: Series`를 주면 **51행 8열**에서 가변 소유자가 필요하다는 `E_TYPE`을 낸다. 원문 98건과 안내서 31건의 감사 분류는 이전과 같다. [원문](../03-safety.ko.md#32-소유권과-borrow) · [합성 서두](../../tests/doc/prelude/sections.json) · [원문 대조 시험](../../tests/doc/test_compiler_examples.py)

## 동기 메서드의 배타 수신자

`&mut self`는 `var` 또는 그 필드를 수신자로 받는다. 수신자 평가 뒤부터 호출이 끝날 때까지 겹치는 필드의 읽기·이동·변경을 검사한다. 메서드 안에서는 별개의 필드를 배타 대여하거나 공유로 다시 빌릴 수 있다. 공유 대여와 겹치는 변경 및 인자의 `.await`는 `E_BORROW`다. 수신자 필드의 교체는 새 값을 설치한 뒤 이전 소유 값을 소멸시키므로 패닉 정리에서도 상위 소멸자가 새 필드를 읽는다. 공유와 배타 수신자 사이를 바꾼 리로드는 인터페이스 변경으로 거부한다. 일반 `&mut` 구조체 참조, 첨자로 지정하는 가변 수신자, 값 수신자와 비동기 수신자는 후속 범위다. [실행·계약·리로드 회귀](../../tests/prototype/test_cli.py)

§2.5의 **146행** `echo(&mut self)`를 그대로 최소 `Association` 안에 두면 시그니처 검사를 통과한다. 원문 전체는 **148행 20열** `close(self)`의 값 수신자에서 `E_SYNTAX`로 중단된다. 148행만 비운 사본은 **139행 11열** `TlsStream`에서 `E_TYPE`을 내며, 뒤의 의료 프로토콜 타입과 API는 검사하지 않는다. §3.4의 원문은 수신자가 있는 독립 함수이므로 **82행 13열**에서 `E_SYNTAX`다. 원문 메서드를 `rate: f64[mL/h]` 필드가 있는 합성 구조체 안에 그대로 두면 **82행 41열**의 사용자 정의 `PumpError` 결과 타입에서 `E_TYPE`을 낸다. `MAX_RATE`와 계약까지 도달하려면 그 문맥이 더 필요하다. 설계 문법 129건은 모두 통과했고 컴파일러 집계는 앞과 같다. [§2.5 원문](../02-syntax.ko.md#25-구조체-소멸자-메서드) · [§3.4 원문](../03-safety.ko.md#34-계약) · [원문 대조 시험](../../tests/doc/test_compiler_examples.py)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k mutable_receiver -k shared_method_reload
python3 -IB tests/doc/test_compiler_examples.py
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 동기와 비동기 메서드의 값 수신자

`self`는 첫 번째 소유 매개변수다. 호출은 다른 인자보다 먼저 이름·임시값·필드의 수신자를 이동한다. 나중 인자에서 수신자를 다시 사용하거나 대여한 값과 소멸자가 있는 상위 구조체의 소유 필드를 이동하면 거부한다. 메서드는 `self`를 반환해 소유권을 다시 넘길 수도 있다. 값 수신자에는 일반 소멸 규칙이 적용되며, §2.5 설계의 소멸자를 생략하는 `into_parts` 분해는 구현 범위 밖이다.

비동기 값 수신자는 직접 `.await`한다. 호출 본문과 뒤 인자의 대기 중에 각각 타임아웃을 발생시켰으며, 이동한 수신자는 두 경우 모두 한 번씩 소멸했다. 뒤 인자의 조기 반환과 패닉, 대기 뒤 메서드 본문의 패닉도 AST·MIR·네이티브에서 대조했다. AST REPL은 동기·비동기 메서드를, 동기 모듈을 받는 네이티브 REPL은 동기 메서드를 실행한다. 편집기는 값 수신자를 `self`로 표시하고 호출을 메서드 정의에 연결한다. 공유 수신자를 값 수신자로 바꾸면 리로드에서 거부한다. 비동기 대여 수신자와 소유 값을 별도 자식 태스크에 전달하는 기능은 후속 범위다. [실행·편집기·리로드 회귀](../../tests/prototype/test_cli.py)

§2.5의 **146행** `echo(&mut self)`와 **148행** `async fn close(self) -> Result<void>`를 각각 최소 `Association`에 원문 그대로 두고 문서용 본문 생략을 허용하면 서명 검사를 통과한다. 전체 원문은 **139행 11열**에서 지원되지 않는 `TlsStream` 때문에 `E_TYPE`으로 중단된다. 따라서 실제 TLS 연결이나 A-RELEASE 왕복의 타입과 동작은 이 검사에서 관측하지 않았다. [§2.5 원문](../02-syntax.ko.md#25-구조체-소멸자-메서드) · [원문 대조 시험](../../tests/doc/test_compiler_examples.py)

설계 원문 98건과 사용자 안내서 31건은 모두 설계 문법을 통과했다. 원문 단독 컴파일러 집계는 일반 통과 57건, 지정 진단 일치 4건, 차단 27건, 지정 진단 불일치 3건, 유보 7건이다. 차단·불일치의 첫 진단 중 `E_SYNTAX`는 21건에서 20건으로 줄었다. 원문의 진단 표지 21개는 일치 6개, 미관측 5개, 다른 코드 4개, 유보 6개다.

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k owned_receiver -k shared_method_reload
python3 -IB tests/doc/test_compiler_examples.py
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 직접 기다리는 비동기 공유 수신자

§8.5의 비동기 `&self` 메서드를 `value.read().await` 형태로 부른다. 소유권은 호출자에 있으며, 수신자를 먼저 빌리고 다른 인자를 평가한다. 뒤 인자에서 직접 기다리는 동안에도 같은 장소나 겹치는 필드를 이동하거나 바꿀 수 없다. 별개 필드는 읽거나 바꿀 수 있으며, 메서드 본문의 공유 수신자는 다른 공유 메서드에 다시 빌려줄 수 있다. 일반 비동기 구조체 공유 인자와 `&mut self`, 별도 태스크로 보내거나 저장하는 퓨처는 후속 범위다. [§8.5 규칙](../08-roadmap.ko.md#85-p1a의-핵심-난제-대여-검사기)

AST·MIR·네이티브에서 이름, 필드, 임시 수신자를 대조했다. 뒤 인자와 메서드 본문의 대기 중 각각 타임아웃을 일으켜 호출자의 소유권이 유지되는지 확인했다. 인자에서 조기 반환·패닉하거나, 메서드 본문이 대기 뒤 패닉한 경우에는 호출자와 피호출자의 소멸 순서가 일치했다. 술어와 계약에서 `.await`를 쓰면 정적 진단을 낸다. AST REPL에서 셀 사이에 소유자가 남는다. 네이티브 REPL은 동기 모듈을 받는다. 디버거는 수신자 종류를 바꾼 리로드와 살아 있는 비동기 호출 본문의 교체를 거부한다. 호출 반환 뒤의 본문 변경은 이후 호출에 반영된다. [실행·리로드 회귀](../../tests/prototype/test_cli.py)

§5.2 MLLP 서버의 전체 원문은 **127행 27열**의 외부 모듈 별칭 `E_MODULE_UNSUPPORTED`와 **138행 13열**의 `async move` 식 `E_SYNTAX`에서 막힌다. 원문 **141행** `fhir.upsert(adt_to_patient(&adt)?).await?;`만 같은 행 번호로 유지하고, 전달할 환자와 클라이언트를 합성 명목 타입으로 정의하면 타입 검사를 통과한다. 이 최소 문맥은 §5.2의 동기 `adt_to_patient` 공유 인자와 비동기 메서드 호출 형태를 검증한다. `.await`만 없앤 대조의 `upsert`는 **141행 30열**에서 `E_TYPE`을 낸다. 원문의 `Arc`·TLS·MLLP·FHIR 구현은 이 대조의 범위 밖이다. [§5.2 원문](../05-network-hl7.ko.md#mllp-서버와-자동-ack) · [원문 대조 시험](../../tests/doc/test_compiler_examples.py)

설계 원문 98건과 사용자 안내서 31건은 모두 설계 문법을 통과했다. 원문 컴파일러 분류는 일반 통과 57건, 지정 진단 일치 4건, 차단 27건, 지정 진단 불일치 3건, 유보 7건이다. 차단·불일치의 첫 `E_SYNTAX`는 20건이다.

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k async_shared_receiver
python3 -IB tests/doc/test_compiler_examples.py
python3 -IB tests/doc/test_guide_examples.py
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Result의 명목 오류 타입

`Result<T, E>`에서 `E`는 선언한 구조체·열거형이고, `T`에는 수량 같은 스칼라와 저장할 수 있는 집합체 또는 `void`를 쓴다. 별칭이 같은 선언을 가리키면 타입이 같고, 서로 다른 모듈이나 블록의 동명 선언은 구별한다. `Result<T>`와 `Result<_>`는 기본 제공 `Error`를 쓴다. 같은 이름의 사용자 오류는 명시한 `Result<T, Error>`에서 일반 이름 해석으로 고른다. 기본 타입을 쓰는 기존 `u8::try_from`의 변환과 호출 위치는 유지된다.

`Result::Ok`와 `Result::Err`는 기대한 타입에서 페이로드를 검사한다. `match`는 오류의 변형을 분해할 수 있다. `?`에서 성공 타입이 달라져도 원래 오류를 옮기며, 오류 타입이 다르면 검사 단계에서 거부한다. 두 변형의 비공개 타입, 레이아웃 순환, 보호 필드, 소멸자 효과를 함께 검사한다. AST·MIR·네이티브에서 같은 타입의 반환과 다른 성공 타입으로 재구성하는 실패를 대조했다. 사후조건이 패닉을 내면 보유한 오류와 지역 값을 한 번씩 소멸시킨다. AST REPL은 셀 사이에 소유 결과를 보존하고, 서로 다른 셀의 같은 행·열에 선언한 명목 성공·오류 타입과 좌표 표지를 나누어 유지한다. 네이티브 REPL에서는 한 셀 안에서 결과를 분해할 수 있고 셀 사이의 저장은 기존 복사 타입 범위다. [실행·분해·REPL 회귀](../../tests/prototype/test_cli.py)

- **§2.8** · 원문 `Result<String?>`의 선택 타입은 **219행 46열**에서 `E_SYNTAX`다. 이 블록은 DB 서명, 선택 타입·체이닝과 `??`를 함께 쓴다. `Ok(…)`·`Err(…)`의 비한정 표기도 별도 후속 문법이며, 이번 구현은 `Result::Ok`·`Result::Err`로 같은 오류 값을 처리한다. [§2.8 원문](../02-syntax.ko.md#28-오류와-옵셔널)
- **§3.4** · 전체 원문은 독립 함수의 수신자가 나오는 **82행 13열**에서 `E_SYNTAX`다. 합성 `Pump`에 원문을 그대로 두면 `PumpError` 선언이 없어 **82행 41열**에서 `E_TYPE`이다. 합성 오류 열거형을 추가하면 원문 서명은 통과하고 전체 메서드의 계약은 **84행 23열** `MAX_RATE`의 `E_NAME`까지 진행한다. [§3.4 원문](../03-safety.ko.md#34-계약)
- **§7.3** · 전체 원문은 `RateError` 선언이 없어 **116행 39열**에서 `E_TYPE`이다. 원문에 이름이 나오는 두 변형으로 합성 열거형을 만들면 원문 `Result<f64[mL/h], RateError>` 서명은 통과한다. 전체 블록의 다음 진단은 **117행 32열** `map_or`에 넘기는 클로저의 `E_TYPE`이다. 진단 상한을 높인 대조에서 **132행 40열**의 비한정 `Err`와 **139행 23열**의 `f64::NAN`도 각각 `E_NAME`, `E_SYNTAX`로 남는다. [§7.3 원문](../07-regulatory.ko.md#73-추적성) · [세 원문 대조 시험](../../tests/doc/test_compiler_examples.py)

설계 문법 129건은 모두 통과했다. 원문 98건의 컴파일러 결과는 일반 통과 57건, 지정 진단 일치 4건, 차단 27건, 지정 진단 불일치 3건, 유보 7건이다. 차단·불일치의 최초 `E_SYNTAX`는 20건이다.

네이티브 REPL의 기본 인자 리로드 회귀가 표준 오류의 줄바꿈을 별도 읽기로 받았을 때 종료 후 남은 바이트를 보고했다. 시험의 진단 읽기가 찾은 줄의 끝까지 기다리도록 수정했다. 코드 표시, 본문, 줄바꿈을 나눈 모의 읽기와 여러 줄 표시로 검증했으며, 기본 인자 회귀는 전체 진단과 종료 뒤 빈 표준 오류를 모두 확인한다. [REPL 회귀](../../tests/prototype/test_cli.py)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k custom_result -k nominal_result -k inferred_result
python3 -IB tests/doc/test_compiler_examples.py
python3 -IB tests/doc/test_guide_examples.py
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 한정자 없는 Result 생성자

기대 타입이 `Result`인 반환식, 주석이 붙은 바인딩, 함수 인자와 기본 인자, 구조체 필드와 배열 원소에서 `Ok(…)`·`Err(…)`로 값을 만든다. 기존 함수·지역 함수·클로저·선택 가져오기를 먼저 해석한다. 그 호출의 인자나 타입이 맞지 않아도 기존 선언에 대한 진단을 내며 생성자로 다시 해석하지 않는다. `Result<_>`의 한 분기가 구체 `Result`를 반환하면 그 성공 타입을 생성자 분기에 전한다. 분기에서 이름을 가린 경우, `Result`가 모듈 한정자 또는 연관 함수가 있는 타입인 경우도 대조했다. 단독 생성자에서 기대 타입이 없거나 `Err`만으로 성공 타입을 정해야 할 때는 `E_TYPE`이다. [이름 해석·추론 및 세 실행기 회귀](../../tests/prototype/test_cli.py)

이 단계에서 `Result<void, E>`는 인자 없는 `Ok()`로 만들었다. 단위 값 식 `()`와 한정자 없는 패턴은 다음 단계에서 다룬다. REPL에서 지원하는 타입은 두 표기로 모두 실행하며 편집기는 기본 생성자의 결과 타입, 일반 호출의 선언 위치를 각각 보여 준다. [설계 EBNF](../../spec/grammar.ebnf) · [REPL·편집기 회귀](../../tests/prototype/test_cli.py)

- **§2.8** · 원문 **219행 46열**의 `String?`에서 계속 `E_SYNTAX`가 난다. 이 블록에는 선택 체이닝과 `??`, DB 문맥도 필요하다. [§2.8 원문](../02-syntax.ko.md#28-오류와-옵셔널)
- **§7.3** · 합성 오류 열거형과 범위 조건을 쓴 축소 문맥에서 **121행**과 **124행**의 `return Err(…)`, **126행**의 `Ok(r)`를 원문 텍스트와 위치 그대로 확인했다. 전체 원문은 **116행 39열**의 미선언 `RateError`에서 중단된다. 오류 선언을 채우면 **117행 32열**의 `map_or` 클로저 인자에서 `E_TYPE`이 난다. 상한을 높인 대조에서 **132행 40열**의 `Err`는 기대 `Result` 타입이 필요하다는 `E_TYPE`을 낸다. 비교 연산에 `Result` 동등성을 추가하는 작업은 별도다. **139행 23열**의 `f64::NAN`은 계속 `E_SYNTAX`다. [§7.3 원문](../07-regulatory.ko.md#73-추적성) · [원문 대조 시험](../../tests/doc/test_compiler_examples.py)

설계 문법 129건은 모두 통과했고, 원문 98건의 컴파일러 분류와 진단 표지 집계는 직전 기록과 같다.

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k bare_result_constructors -k inferred_result
python3 -IB tests/doc/test_compiler_examples.py
python3 -IB tests/doc/test_guide_examples.py
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Result 패턴과 단위 성공

`Ok(value)`와 `Err(error)` 패턴은 `match`, `if let`, `while let`, `let … else`에서 대상의 실제 `Result` 타입을 따른다. 중첩 패턴과 가드도 기존 변형 검사와 소유권 규칙을 쓴다. 함수나 클로저 이름 `Ok`·`Err`의 우선순위는 식에서 적용된다. 괄호 없이 적은 `Ok`와 `Err`는 일반 식별자 바인딩을 허용하는 자리에서 그대로 값을 바인딩한다. 다른 열거형은 `Type::Variant`를 쓴다.

`Result<void, E>`에서 `Ok(())`와 `Ok()`는 같은 성공을 만들고 분해한다. 기존 `Result::Ok` 단위 패턴과 한정 생성자도 사용할 수 있다. `()`는 `void` 식이며 성공 변형에 저장되는 페이로드가 없다. 단위 패턴을 값이 있는 성공이나 오류 페이로드에 쓰면 `()` 위치에서 `E_TYPE`이다. AST·MIR·네이티브에서 분해하면서 소유 오류를 한 번씩 소멸시키는 경로를 대조했다. AST·네이티브 REPL의 한 셀 안 실행과 서식 재적용도 확인했다. 편집기는 내장 패턴 이름의 토큰 범위와 변형 이름을 보여 준다. [실행·REPL·편집기 회귀](../../tests/prototype/test_cli.py)

- **영상 게이트웨이** · 합성 `Result` 대상을 쓴 대조에서 **181행 16열**과 **367행 16열**의 `Err(e)`, **216행 17열**의 `Ok(d)`, **221행 17열**의 `Err(_)`를 원문과 같은 위치에서 확인했다. **197행**은 성공 분기 전체를 보존했다. **254행 80열**과 **383행 72열**의 `Ok(())` 반환은 합성 `Claim` 대상으로 원문 `let … else`의 패턴과 열을 보존했다. [원문](../../examples/radiology_gateway.sal)
- **경보 함수** · **434–439행** 전체를 합성 `alert`·`diag` 모듈로 검사했다. `alert::raise`가 `Result<void, Issue>`를 반환하면 통과한다. 합성 모듈에서 성공 타입을 `i32`로 바꾸면 원문의 **436행 12열**에서 단위 페이로드 진단을 낸다. [원문](../../examples/radiology_gateway.sal) · [대조 시험](../../tests/doc/test_compiler_examples.py)

전체 영상 게이트웨이 원문의 진단 26건 중 **197행 32열**, **216행 17열**, **254행 84열**, **383행 76열**, **436행 9열**의 `E_SYNTAX` 다섯 건이 사라졌다. 원문의 최초 진단은 **29행 1열** `#![safety_class(B)]`의 `E_SYNTAX`다. 비동기 순회와 클로저, 일반 대여를 받는 비동기 함수와 의료 라이브러리 등 전체 프로그램의 문맥은 남아 있다. 106·151행에서 기대한 `E_BORROW`도 아직 일치하지 않는다.

설계 문법 129건은 모두 통과했다. 원문 98건의 컴파일러 결과는 일반 통과 57건, 지정 진단 일치 4건, 차단 27건, 지정 진단 불일치 3건, 유보 7건이다. 안내서 31건은 일반 통과 25건과 지정 진단 일치 6건이다.

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k bare_result_constructors -k result_patterns
python3 -IB tests/doc/test_compiler_examples.py
python3 -IB tests/doc/test_guide_examples.py
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 선택 타입과 옵셔널 패턴

`Option<T>`와 `T?`는 동일한 내장 열거형 타입이다. `T??`와 `Option<Option<T>>`도 같은 중첩을 뜻한다. `Some(payload)`는 문맥에서 페이로드 타입을 받거나 값에서 추론한다. `None`은 반환·인자·주석처럼 기대 타입을 주는 문맥에서 생성한다. 같은 이름의 지역 바인딩과 함수·가져온 함수는 식에서 일반 우선순위를 따른다. 패턴은 확인한 대상이 `Option`이면 내장 변형을 선택한다. 일반 바인딩을 허용하는 자리의 `None`은 다른 타입에서 계속 이름을 바인딩한다.

숫자·단위·배열·소유 `String`·명목 구조체와 열거형 등을 담을 수 있다. `Some`이 소유 값을 받으면 값을 옮기고, 활성 페이로드만 해제한다. `void`와 대여는 페이로드 제약을 따른다. 중첩 `Result<String?>`에서는 `Err`와 두 `Ok`를 구별한다. 식 후위의 `?`는 계속 `Result`만 전파한다. `x as T?`는 형 변환 후 전파이며, 꺾쇠 안에서는 `Option<T?>`처럼 중첩 타입을 쓴다. `Vec`의 원소 타입 제약과 네이티브 REPL의 셀 간 보존 제약은 기존과 같다. [세 실행기와 REPL 회귀](../../tests/prototype/test_cli.py)

- **§2.6** · 원문은 **185행 48열**의 역참조와 **192행 25열**의 `Map` 제네릭 대여에서 `E_SYNTAX`다. 합성 `Lookup`과 `Order`로 **192행**의 `Order?` 열, **193–194행**의 `let Some(order) … return None`과 `Some(order.clone())`를 그대로 검사했다. [원문](../02-syntax.ko.md#26-열거형과-패턴-매칭)
- **§2.8** · 원문 `Result<String?>`의 **219행 46열** `E_SYNTAX`가 사라졌다. DB 문맥을 대신하는 합성 매개변수로 같은 열의 반환 타입과 `Ok(None)`·`Ok(Some(String …))`를 검사했다. 원문 매개변수 `&PatientId`만 복원한 대조는 **219행 18열**에서 `E_TYPE`이다. 합성 `Patient?`에서 원문 **221행** 체인을 검사하면 **9열**에서 `?`에 `Result` 피연산자가 필요하다는 `E_TYPE`이다. 전체 원문의 최초 진단은 **224행 31열**의 `??` 처리 중 `E_SYNTAX`다. `??` 병합과 선택 체이닝 `?.`은 별도 구현이 필요하다. [원문](../02-syntax.ko.md#28-오류와-옵셔널) · [원문 위치 대조](../../tests/doc/test_compiler_examples.py)
- **영상 게이트웨이** · 원문에서 `Some` 패턴 문법 진단 일곱 건이 사라졌다. 위치는 **299:12**, **309:9**, **313:9**, **316:9**, **321:9**, **336:13**, **339:13**이다. 진단은 21건에서 14건으로 줄었고, 최초 진단은 계속 **29행 1열**의 파일 분류 속성에 있다. [원문](../../examples/radiology_gateway.sal)

설계 문법 129건은 모두 통과했다. 컴파일러의 원문 98건 및 안내서 31건 분류는 직전 기록과 같다.

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k test_option_
python3 -IB tests/doc/test_compiler_examples.py
python3 -IB tests/doc/test_guide_examples.py
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 선택 값의 기본값 연산

`Option<T> ?? T`의 결과는 `T`다. 왼쪽을 한 번 평가하고 `Some`이면 페이로드를 꺼내며, `None`일 때 오른쪽을 한 번 평가한다. 소유 페이로드는 이동하므로 원래 변형에 남아 다시 해제되지 않는다. 우변의 반환과 패닉은 우변을 평가한 경로에만 적용된다. 우변의 리터럴은 페이로드 타입을 따르며, 단위가 다르면 기존 단위 진단을 낸다. 좌변의 단독 `None`은 바깥 기대 타입이나 우변에서 페이로드 타입을 구한다. [평가 순서·타입·해제 회귀](../../tests/prototype/test_cli.py)

병합은 오른쪽으로 결합하고 비교보다 강하게, 산술보다 약하게 결합한다. `T??`와 `T? ?`는 타입 자리에서 중첩 선택 타입이다. 식에서는 `expr? ?? fallback`의 후위 `?`가 먼저 적용되며, 연속 전파 `expr? ?`의 구분 공백을 서식 도구가 유지한다. 전체 설계 문법의 비트 연산자 계층은 이 시제품의 별도 범위다. [결합과 우선순위](../../spec/grammar.ebnf) · [서식과 REPL 회귀](../../tests/prototype/test_cli.py)

§2.8 전체 원문에서 **224행 31열**의 병합 구문 오류가 사라졌다. 최초 진단은 **219행 18열** `&PatientId` 매개변수의 `E_TYPE`이다. 합성 `Id`와 `Result<String?>`를 돌려주는 `ward_name`으로 **224행 전체**를 검사하면 **37열**의 `.into()`에서 `E_TYPE`이다. 현재 이 변환은 정수에서 `i64`로의 변환을 지원한다. 기본값을 `String::from("미배정")`으로 바꾼 대조는 통과한다. **221행**의 선택 체이닝은 후속 구현 범위다. [§2.8 원문](../02-syntax.ko.md#28-오류와-옵셔널) · [원문 위치 대조](../../tests/doc/test_compiler_examples.py)

설계 문법 129건은 모두 통과했다. 원문 98건과 안내서 31건의 컴파일러 분류는 직전 기록과 같다.

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k test_coalesce_
python3 -IB tests/doc/test_compiler_examples.py
python3 -IB tests/doc/test_guide_examples.py
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 옵셔널 체이닝과 동등성

`?.`의 `Option` 수신자는 한 번 평가한다. `None`이면 연속 후위 연산과 인자 식을 건너뛴다. `Some`이면 페이로드에서 계속하고 결과를 감싼다. 같은 체인에서 중간 `None`도 남은 경로를 건너뛴다. 괄호로 끊은 체인은 독립 식이다. 평범한 마지막 접근이 `Option<T>`를 돌려주면 바깥 체인의 성공 안에 그 값을 보존한다. `Result` 수신자의 `Err`는 함수로 전파하고 `Ok`는 페이로드에서 후위를 이어간다. 타입의 `T?`와 식의 단독 `?`는 기존 규칙을 따른다. `Option` 체인은 저장할 수 있는 값을 요구한다. [세 실행기의 첨자·인자 평가 및 소유 값 해제 회귀](../../tests/prototype/test_cli.py)

`Option`에서 `==`와 `!=`는 두 값을 관찰한다. 태그가 다르면 페이로드를 읽지 않는다. 두 `Some`은 같은 타입의 비교 가능한 페이로드로 비교한다. 오른쪽을 평가하는 동안 왼쪽 피연산자가 가리키는 값을 이동하거나 변경할 수 없다. [동등성·대여 회귀](../../tests/prototype/test_cli.py)

- **§2.8** · 전체 원문의 최초 진단은 **219행 18열**의 `&PatientId` 매개변수 `E_TYPE`이다. 합성 `Patient?`로 **221행**의 체인 전체를 검사했다. `Ward.name`이 실제 소유 `String`이면 **221행 32열**의 `.clone()`에서 `E_MOVE`다. 같은 줄을 그대로 두고 합성 `Label.clone() -> String`을 갖춘 대조는 통과한다. **224행**의 문자열 `.into()` 제약도 남아 있다. [원문](../02-syntax.ko.md#28-오류와-옵셔널) · [원문 위치 대조](../../tests/doc/test_compiler_examples.py)
- **HZ-P0-13** · 이전 파일의 **18행 22열**은 단언에서 바깥 `packet`을 이동해 `E_MOVE`다. 등록 파일은 그 `read` 호출만 단언 앞 지역 바인딩으로 옮겼다. **12행** 체인, 두 분기의 입력, 첨자 안의 단언과 기대값을 그대로 뒀다. AST·MIR·네이티브에서 수정한 파일을 실행했고, `None`일 때 첨자를 건너뛰는 단언과 `Some`일 때 값 7을 얻는 단언이 통과했다. [실행 파일](../../tests/run/p0-optional-chain.sal) · [위해 통제 HZ-P0-13](../../spec/p0-hazards.md)

설계 문법 129건은 모두 통과했다. 기본 검수 43/43, 위해 소스 문법 6/6이다. 위해 통제 23건 중 실행 사례에 연결해 통과한 항목은 8건이다.

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k test_optional_chain_ -k test_option_equality
python3 -IB tests/doc/test_compiler_examples.py
python3 -IB tools/verify.py --hazard HZ-P0-13 --json
python3 -IB tools/verify.py --json
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 소유 문자열 복제와 변환

`String.clone()`은 수신자를 공유 읽기해 독립적으로 소유하는 값을 만든다. 원래 이름, 구조체 필드 또는 배열 원소는 읽은 뒤에도 쓸 수 있다. `str`·`&str`의 `.into()`는 기대 타입이 소유 `String`인 자리에서 `String::from`과 같은 변환을 한다. 결과에는 원래 대여 수명이 붙지 않는다. 네이티브 실행기는 불변 텍스트를 참조 계수로 보관하고, 복제본과 원본의 소유 슬롯을 따로 관리한다. 원본의 재대입·범위 종료 뒤에도 복제본을 사용한다. 대입과 소유 함수 인자는 기존 이동 규칙을 따른다. [세 실행기·REPL 회귀](../../tests/prototype/test_cli.py)

§2.8의 **221행** 체인과 **224행** 기본값을 같은 합성 모듈에 원문 텍스트와 줄 번호 그대로 넣었다. `Ward.name`은 소유 `String`이며 조회는 합성 `Id`를 받는다. 바깥 `None`과 중간 `None`은 `미배정`, 값이 있는 경우는 `ward`를 출력했다. 오류 경로는 기본값을 계산하지 않고 오류를 전파했다. 세 실행기가 같은 결과를 냈다. 전체 원문의 최초 진단은 **219행 18열**의 `&PatientId` 매개변수에서 `E_TYPE`이다. 내장 보호 타입의 대여 및 실제 조회 라이브러리는 축소 실행의 전제에 들어 있지 않다. [§2.8 원문](../02-syntax.ko.md#28-오류와-옵셔널) · [원문 위치와 실행 대조](../../tests/doc/test_compiler_examples.py)

설계 문법 129건은 모두 통과했다. 원문 98건과 안내서 31건의 컴파일러 분류는 직전 기록과 같다.

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k test_owned_string_clone -k test_str_into_owned -k test_string_clone_and_into
python3 -IB tests/doc/test_compiler_examples.py -k original_optional
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 보호 환자 식별자의 공유 인자

동기 함수의 `&PatientId`는 내장 보호 값의 공유 인자다. 이름 있는 `PatientId` 소유자와 그 필드는 `&id`나 `&record.id`로 빌려주고, 이미 공유 인자인 `id`는 다른 공유 인자로 그대로 전달한다. 빌린 값을 일반 값 인자로 전달하거나 반환·저장·캡처할 수 없다. 대여 인자를 만든 뒤 남은 인자를 평가하는 동안 그 장소를 바꾸거나 정지할 수 없다. 값 형식의 `PatientId`에 대한 출력·보간은 기존 `E_PHI`를 내며, 공유 인자를 이런 식의 값으로 쓰면 `E_BORROW`다. 실제 보호 타입의 모듈 간 호출, 명명 인자, 필드 대여와 재전달을 검사하고 MIR·네이티브에 내렸다. 시제품은 `PatientId`의 공개 생성자를 제공하지 않는다. [인자·빌림·PHI 대조](../../tests/prototype/test_cli.py)

선택 체인과 기본값의 실행 대조에는 합성 조회 결과 `Result<Patient?>`를 바로 전달했다. 바깥 `None`, 중간 `None`, 값이 있는 경우, 오류의 네 결과를 세 실행기에서 비교했다. [조회 결과의 실행 대조](../../tests/prototype/test_cli.py)

§2.8의 **219–224행** 전체에 [등록된 문맥](../../tests/doc/prelude/sections.json)을 연결했다. 문서 래퍼가 `id: PatientId`를 받고, 문서 전용 `med.db`가 `Patient`·`Admission`·`Ward`의 필드 타입과 `find_patient(id: &PatientId) -> Result<Patient?>` 서명을 제공한다. 이 파일의 생략 본문은 문서 검사에만 쓴다. 원문 조각의 바이트를 보존했으며 **219–224행 전체가 진단 없이 통과**했다. 문맥을 빼면 **220행 13열** `db::find_patient`의 `E_NAME`을 내고, 서명만 연결하고 래퍼의 `id`를 빼면 **224행**에서 `id`의 `E_NAME`을 낸다. [원문](../02-syntax.ko.md#28-오류와-옵셔널) · [문서용 조회 서명](../../tests/doc/prelude/med/db.sal) · [원문 위치 대조](../../tests/doc/test_compiler_examples.py)

원문 98건 중 §2.8 한 건이 차단에서 일반 통과로 바뀌었다. 현재 일반 통과 58건, 지정 진단 일치 4건, 차단 26건, 지정 진단 불일치 3건, 유보 7건이다. 차단·불일치 29건 중 최초 `E_SYNTAX`는 19건으로, `4fefa1d`와 같은 원문 위치에서 발생한다. 다른 원문의 진단과 분류는 직전과 일치하고, 안내서 31건을 포함한 설계 문법은 129/129다.

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k test_patient_id_shared_arguments -k test_optional_lookup_result
python3 -IB tests/doc/test_compiler_examples.py -k original_optional
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
python3 -IB tools/verify.py --hazard HZ-P0-13 --json
```

## 비동기 핸들러의 대여 캡처

일반 `async |…|`와 `async ||`의 식·블록 본문을 읽는다. 바깥 지역을 실제로 대여해야 하는 캡처는 클로저의 `async` 위치에서 `E_BORROW`다. 이미 빌린 값, 명시적인 공유 대여, 공유·배타 수신자의 호출 등에서 캡처를 찾는다. 매개변수·지역 선언·패턴·태스크 범위 바인더가 같은 이름을 가리는 경우 그 이름은 바깥 캡처가 아니다. 지원 경로는 비캡처 클로저의 지역 바인딩 및 즉시 호출이다. 호출 결과는 만든 자리에서 await하며, 즉시 호출의 생략한 매개변수 타입은 실제 인자가 정한다. AST·MIR·네이티브에서 같은 결과를 확인했다. 일반 콜백 등록, 소유 캡처와 독립 `async move`는 남아 있고 기존 `task::scope` 경로는 계속 동작한다. [§8.5 대여 규칙](../08-roadmap.ko.md#85-p1a의-핵심-난제-대여-검사기) · [CLI 회귀](../../tests/prototype/test_cli.py)

| 원문 | 진단을 확인한 축소 문맥 | 전체 원문의 검사 |
|---|---|---|
| README | 65행 19열 `E_BORROW` (`quarantine`) | 66행 17열의 튜플 `let`에서 `E_SYNTAX` |
| §6.2 | 92행 19열 `E_BORROW` (`archive`), 97행 18열 `E_BORROW` (`index`) | 93행 17열의 튜플 `let`에서 `E_SYNTAX` |
| 독립 게이트웨이 | 106행 21열과 151행 19열 `E_BORROW` (`ctx`) | 첫 오류는 29행 1열의 모듈 속성 `E_SYNTAX`. 107행 55열과 134행 21열의 구문 진단이 뒤따른다 |

축소 문맥에서는 원문의 핸들러 헤더와 대표 대여 식을 원래 행에 두고 합성 수신자와 서명을 붙였다. 같은 이름의 선언을 클로저 안으로 옮기는 대조에서는 대여 진단 대신 지원 범위 밖의 콜백 인자를 보고한다. 전체 원문은 그대로 검사했다. `a7579f9`와 비교하면 지정 행 불일치 세 건이 차단으로 바뀌고, 해당 다섯 기대 행은 전체 검사에서 모두 미관측이다. 전체 원문 98건은 일반 통과 58건, 지정 진단 일치 4건, 차단 29건, 유보 7건이다. 기대 진단 21개는 일치 6개, 미관측 9개, 유보 6개다. 차단 29건 중 첫 진단이 구문 오류인 원문은 19건이다. 안내서 31건을 합친 설계 문법은 129/129다. [원문 위치와 가림 대조](../../tests/doc/test_compiler_examples.py) · [README 원문](../../README.ko.md#2-맛보기) · [§6.2 원문](../06-pacs-3d.ko.md#62-pacs-네트워크-서비스dimse) · [게이트웨이 원문](../../examples/radiology_gateway.sal)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k test_async_closures
python3 -IB tests/doc/test_compiler_examples.py -k async_handler
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 익명 튜플과 분해

익명 튜플 타입은 순서·길이·원소 타입으로 구분한다. 별칭을 통해 같은 명목 원소를 지정해도 같은 튜플이고, 이름이나 레이아웃이 우연히 같은 별개 명목 원소는 구분한다. 함수의 결과와 `Result<(Instance, Issues)>` 성공 값으로 튜플을 넘긴 뒤 `?`로 오류를 전파할 수 있다. 원소를 왼쪽부터 한 번씩 평가하고, 뒤의 식에서 오류를 전파하거나 패닉이 나면 먼저 만든 원소를 역순으로 해제한다. `let (inst, _issues)`의 두 이름은 각 원소를 소유한다. `_`로 남기지 않은 원소는 초기화식 정리 때 해제한다. 위치 접근 `.0.1`은 일반 후위 필드 두 개이며, 이름으로 시작하는 기존 선택 체인 뒤에도 붙일 수 있다. 원소를 이동해도 형제는 남고 이미 이동한 원소를 다시 쓸 수 없다. 보호 원소의 출력·보간은 기존 진단으로 거부한다. [설계 문법](../../spec/grammar.ebnf) · [세 실행기와 소유권 회귀](../../tests/prototype/test_cli.py)

한 원소 값의 철자는 `(value,)`, 패턴은 `(name)`이며, `(value)` 식과 `()`의 기존 의미를 보존한다. 구현된 튜플 패턴은 이름·`_`·중첩 튜플의 분해다. AST 프롬프트에서는 튜플을 바인딩하고 분해할 수 있다. 네이티브 프롬프트에서는 임시 튜플의 원소 접근이나 블록 안의 분해를 쓸 수 있으며, 지속 프롬프트 바인딩의 기존 복사 타입 제한이 적용된다. [언어 둘러보기](../guide/language.ko.md#튜플)

README **66행**과 §6.2 **93행**의 원문을 각각 합성 `Request`, `Dataset`, `Instance`, `Issues` 문맥에 같은 줄로 배치했다. 정상 경로는 질의 결과로 `3`, `28`을 출력하고 오류 경로는 `?`가 전파한 오류에서 `7`을 출력한다. AST·MIR·네이티브의 출력이 일치했다. 전체 원문은 수정하지 않았다. README의 첫 진단은 **52행 8열**, §6.2는 **81행 8열**의 `med.pacs` 선택 import에서 `E_MODULE_UNSUPPORTED`다. 게이트웨이 전체 검사의 첫 진단은 **29행 1열**의 모듈 속성 `E_SYNTAX`로 유지되며, 160행 9열과 669행 9열의 튜플 바인딩 구문 진단은 사라졌다. 이 세 원문만 진단이 바뀌었다. [원문 줄 실행 대조](../../tests/doc/test_compiler_examples.py) · [README 원문](../../README.ko.md#2-맛보기) · [§6.2 원문](../06-pacs-3d.ko.md#62-pacs-네트워크-서비스dimse) · [게이트웨이 원문](../../examples/radiology_gateway.sal)

원문 98건은 일반 통과 58건, 지정 진단 일치 4건, 차단 29건, 유보 7건으로 분류가 같다. 지정 진단 불일치는 0건이다. 최초 구문 오류는 19건에서 17건으로 줄었고, 안내서 31건을 합친 설계 문법은 129/129다.

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k anonymous_tupl
python3 -IB tests/doc/test_compiler_examples.py -k tuple_bindings
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 블록별 외부 모듈 문맥

파일·시작 행·원문 SHA-256에 묶인 문맥에 외부 모듈 이름과 소스 파일을 등록했다. 부모에서 선택할 하위 모듈은 같은 문맥의 목록에서 공개를 지정한다. 문서 검사기는 원문을 변경하지 않고 연결 옵션으로 목록을 전달한다. 로더는 등록한 파일에서 실제 `module`, 공개 타입·함수와 자식 파일의 선언 이름을 검사한다. 따라서 선택한 자식의 별칭과 전체 경로의 별칭으로 같은 명목 타입을 가리킬 수 있다. 이름이 같은 다른 모듈의 타입은 구분한다. 미등록 모듈을 선택하거나 별칭으로 가져오면 기존 진단을 내며, 일반 `check`·`run`·`build`에는 이 문맥을 적용하지 않는다. 기존 단일 프렐류드와 표준 `med.geometry`는 기존 연결 경로를 쓴다. [모듈 등록](../../tests/doc/prelude/sections.json) · [검사기 사용법](../../tools/doccheck/README.md)

| 원문 | 등록한 선언의 축소 타입 대조 | 전체 원문의 첫 진단 |
|---|---|---|
| README 52행 | `Scp`는 명목 타입이며 `sop`를 선택한 한정자에서 자식 모듈의 문서용 `SopClass` 타입을 읽는다. 같은 자식을 전체 경로로 가져온 별칭의 타입과 일치한다. | 55행 8열 `med.workflow` 선택 import의 `E_MODULE_UNSUPPORTED` |
| §6.2 81행 | `Scp`·`Query`는 타입이고, `sop`·`ts`는 각각 문서용 타입 선언을 담은 별개의 하위 모듈이다. | 82행 8열 `med.pacs.store` 선택 import의 `E_MODULE_UNSUPPORTED` |
| §5.2 127행 | `med.hl7.v2.v251 as v251`로 실제 `Message` 열거형을 선택하고 `Message::AdtA01(adt)`의 페이로드를 `&v251::AdtA01` 인자로 보낸다. | 138행 13열 독립 `async move`의 `E_SYNTAX` |

축소 타입 대조에는 등록한 소스와 원래 import 행을 썼다. 이 선언은 모듈 해석의 근거이며, SOP 상수·서버나 HL7 처리 API 본문의 동작은 시험하지 않는다. 세 전체 원문의 소스 해시는 `6a26b88` 때와 같다. 전체 §5.2는 파싱 진단이 먼저 발생하므로 전체 모듈 그래프가 연결되기 전에 중단된다. 전체 결과 분류는 일반 통과 58건, 지정 진단 일치 4건, 차단 29건, 지정 진단 불일치 0건, 유보 7건이다. §5.2의 별칭 진단이 사라지면서 첫 진단이 구문 오류인 원문은 17건에서 18건으로 바뀌었다. 설계 문법은 안내서를 포함해 129/129다. [실제 원문과 타입 대조](../../tests/doc/test_compiler_examples.py)

```sh
make -C compiler/prototype
python3 -IB tests/doc/test_compiler_examples.py -k external_module
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 점 경로 하나로 가져오기

`import a.b.C as Name;`의 전체 경로가 소스 모듈이면 그 모듈을 한정자로 연결한다. 없으면 직접 부모의 공개 타입·함수·재수출 중에서 `C`를 선택한다. 열거형을 가져온 이름에서 `Name::Variant`로 그 변형을 쓴다. 실제 모듈과 공개 항목이 모두 있으면 마지막 이름에 `E_NAME`을 보고한다. 파일은 있으나 문법·선언 이름·읽기에 문제가 있으면 그 모듈의 진단을 낸다. 기존 공개성, 이름 충돌, 연결된 명목 타입과 정의 이동 규칙을 적용한다. 로컬 세 실행기로 선택한 타입·함수와 별도 자식 모듈을 대조했고, 본문 리로드 뒤 저장된 원문만으로 점 경로의 함수 호출을 재생했다. [설계 문법](../../spec/grammar.ebnf) · [CLI 회귀](../../tests/prototype/test_cli.py)

두 블록의 원문 import 줄은 그대로 두었다. `std.net`은 §5.1의 `Tls`와 `from_env()`를, `med.pacs.store`와 `med.workflow`는 실제 호출을 바탕으로 단일 텍스트 인자의 `open`을 선언한다. `med.pacs`는 두 문서의 `Scp::bind` 인자와 `Tls` 타입을 대조한다. 본문은 문서 검사에만 쓰는 생략 표시다. 입력 형식이 드러나지 않은 `MatchKeys::of`와 `Event::InstanceReceived`의 페이로드는 확정하지 않고 명목 타입 이름만 연결했다. SOP 상수 값·배열 길이와 핸들러 콜백은 이 문맥에 없다. [등록 선언](../../tests/doc/prelude/sections.json) · [TLS 원문](../05-network-hl7.ko.md#51-network-보안이-기본값) · [연결된 서명 회귀](../../tests/doc/test_compiler_examples.py)

| 원문 | 전체 검사에서 관측한 첫 진단 | 같은 검사에서 뒤따른 진단 |
|---|---|---|
| README | 59행 27열 `E_TYPE`. 시제품의 `main`은 `Result<void>`를 반환할 수 없다. | 60행 39열의 미등록 `env::get`에서 `E_NAME` |
| §6.2 | 84행 27열의 같은 `main` 반환형 `E_TYPE` | 89행 17열의 구현되지 않은 `sop::STORAGE_ALL` 값 경로에서 `E_SYNTAX` |

축소 문맥에서는 이 두 블록의 원래 import 줄과 선언된 호출을 검사해 진단 없이 통과했다. 같은 블록에서 별칭과 부모 한정자로 쓴 `Tls`의 타입도 일치했다. 등록 없이 같은 외부 별칭을 쓰면 기존 `E_MODULE_UNSUPPORTED`다. `579df5e`와 비교해 진단이 바뀐 곳은 원문 해시가 유지된 두 블록이다. 98건의 분류는 일반 통과 58건, 기대 진단 일치 4건, 차단 29건, 불일치 0건, 유보 7건이다. 최초 구문 오류 18건과 안내서를 합친 설계 문법 129/129는 그대로다. [원문 대조](../../tests/doc/test_compiler_examples.py)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k dotted_single_import
python3 -IB tests/doc/test_compiler_examples.py -k external_module
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## `Result<void>` 진입점

무인자 동기·비동기 `main() -> Result<void>`에서 명시적 `Ok(())`와 본문 끝의 암묵적 `Ok()`를 실행했다. 내장 `Error`의 직접 반환과 실제 `await` 다음의 `?` 오류 전파에서 AST·MIR·네이티브 모두 정리를 마친 뒤 고정 진단과 종료 코드 1을 냈다. 기존 `void`와 `i32`의 성공 종료 코드는 0이다. 결과 추적·기록·재생·스케줄 탐색은 `Ok`·`Err`·패닉을 구별한다. 사용자 오류 타입, 값 있는 성공 타입과 매개변수가 있는 진입점은 거부한다. [실행 정책](../usage.ko.md#진입점의-결과) · [회귀 시험](../../tests/prototype/test_cli.py)

같은 원문 해시와 외부 모듈 목록에서 `b050841`과 달라진 원문은 아래 두 건이다. 모듈 등록을 끈 대조는 각각 52행 8열, 81행 8열의 `E_MODULE_UNSUPPORTED`로 유지된다.

| 원문 | 이전의 첫 진단 | 지금의 첫 진단 |
|---|---|---|
| README | 59행 27열의 `main` 반환형 `E_TYPE` | 60행 39열의 `env::get`에서 `E_NAME`. 현재 문맥은 그 호출을 연결하지 않는다. |
| §6.2 | 84행 27열의 `main` 반환형 `E_TYPE` | 89행 17열의 `sop::STORAGE_ALL`에서 `E_SYNTAX`. 한정된 함수 경로로 읽혀 인자 목록을 요구한다. |

§5.2의 138행 13열 `async move` 진단은 그대로다. 설계 문법은 안내서를 포함해 129/129다. 원문 98건의 시제품 분류는 일반 통과 58건, 기대 진단 일치 4건, 차단 29건, 불일치 0건, 유보 7건이다. §6.2의 두 번째 진단이 처음으로 올라와 첫 진단이 `E_SYNTAX`인 원문은 18건에서 19건이 됐다. [원문 대조](../../tests/doc/test_compiler_examples.py)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k test_checked_main
python3 -IB tests/doc/test_compiler_examples.py -k external_module
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 모듈 상수와 PACS 문서 문맥

모듈 `const`는 타입을 명시하며 초기자는 컴파일할 때 평가한다. 스칼라 상수는 자기 모듈과 직접 가져온 모듈의 공개 상수를 참조할 수 있다. 별칭, 단일·선택·와일드카드 import, 재수출은 정의의 값과 타입을 유지한다. 단위 불일치, 순환 초기자, 산술 범위 오류, 비공개 접근, 대입과 호출을 검사한다. `examples/infusion_rate.sal`의 27행 `export const MAX_RATE: f64[mL/h] = 999.9[mL/h];`를 같은 줄에 둔 별도 모듈을 가져오고 세 실행기에서 `999.9 mL/h`를 확인했다. 독립 주입 예제 전체는 기존 장기 과제 유보다. [언어 안내](../guide/language.ko.md#값과-변수) · [실행 대조](../../tests/doc/test_compiler_examples.py)

README의 문서 등록에만 `std.env.get(key: str) -> Result<String>`을 추가했다. 60·61행의 두 `?`를 대조하기 위해 `Quarantine.open`과 `WorkflowDb.open`은 소유 `String`을 받는다고 가정했다. 환경 조회 본문은 생략했다. PACS의 공개 상수는 등록된 문서 모듈에서만 `= ...;`를 쓰며 검사에는 선언한 타입만 준다. README 64행은 `CT_IMAGE_STORAGE`, `MR_IMAGE_STORAGE` 두 `SopClass`를 직접 배열로 구성한다. §6.2는 89행과 90행의 `STORAGE_ALL`, `PREFERRED_LOSSLESS`를 서로 다른 불투명 명목 목록 타입으로 읽는다. UID, 전체 목록의 길이, 값이나 제품 메서드 서명은 정하지 않았다. [문서 모듈 등록](../../tests/doc/prelude/sections.json)

원문 전체와 축소 대조를 별도로 검사했다. 축소 문맥은 원문의 호출 줄을 같은 행에 두고 시험용 수신자가 두 원소 배열 또는 각 불투명 타입을 받게 했다. 이 수신자를 사용한 검사는 통과했고, 배열 길이나 명목 타입을 바꾼 대조는 같은 줄에 `E_TYPE`을 냈다. 전체 원문의 실제 첫 진단은 다음과 같다.

| 원문 | `0330773`의 첫 진단 | 지금의 첫 진단 |
|---|---|---|
| README | 60행 39열 `E_NAME`, `env::get` | 64행 10열 `E_NAME`, `Scp`에 `.accept()` 없음 |
| §6.2 | 89행 17열 `E_SYNTAX`, `sop::STORAGE_ALL` 뒤 인자 목록 요구 | 같은 행의 더 왼쪽인 10열 `E_NAME`, `Scp`에 `.accept()` 없음 |

전체 검사에서 수신자의 메서드를 찾지 못하면 그 호출의 인자를 타입 검사하지 않는다. 축소 대조에서 qualified 상수의 타입을 확인했다. §5.2의 첫 진단은 138행 13열 `async move`다. 원문 해시는 그대로이며, 설계 문법은 안내서 포함 129/129다. 원문 98건 중 일반 통과 58건, 기대 진단 일치 4건, 차단 29건, 불일치 0건, 유보 7건이다. 차단 원문의 최초 구문 오류는 19건에서 18건이 됐다. [원문 검사와 축소 대조](../../tests/doc/test_compiler_examples.py)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k module_constants
python3 -IB tests/doc/test_compiler_examples.py -k external_module -k infusion_rate_module_constant
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 구조체 갱신 리터럴

`Type { field: value, ..base }`는 명시 필드를 쓴 순서대로 평가하고, 같은 명목 타입의 기반 식을 한 번 평가한다. 명시 필드가 모든 자리를 채울 때도 기반 식은 실행한다. 가져올 필드는 선언 순서로 읽는다. 소유 필드는 이동하고 복사 가능한 필드는 복사한다. 이름이나 투영 경로로 준 기반의 덮어쓴 자리에는 원래 값이 남는다. 앞서 이동한 필드가 모두 명시 필드로 덮이면 기반의 아직 살아 있는 필드를 가져올 수 있다. 공유 대여·배열 첨자·소멸자 규칙은 일반 필드 투영과 같고, 외부 모듈의 비공개 필드도 그대로 막는다. 명시한 값 뒤에 기반을 붙이면 쉼표로 구분한다. `field: a..b`는 종전과 같은 범위 식이다. [설계 §2.5](../02-syntax.ko.md#25-구조체-소멸자-메서드) · [CLI 대조](../../tests/prototype/test_cli.py)

세 실행기에서 명시 필드 `?`와 기반 식 `?`·조기 반환·패닉의 정리를 대조했다. 탈출 전 만든 명시 필드는 만든 순서의 역순으로 해제한다. 임시 기반의 남은 필드와 새 구조체로 이동한 필드는 각자의 수명에 한 번씩 해제된다. 서식 검사와 정의 이동에서도 기반 식을 일반 식으로 처리한다.

| 원문 | 전체 검사 | 별도 축소 실행 |
|---|---|---|
| §5.2 FHIR 변환 | **172행 9열** `..`의 `E_SYNTAX`가 사라졌다. 현재 첫 진단은 **167행 24열** `v251::AdtA01`의 `E_NAME`이다. 이 블록에는 `v251`을 연결하는 import가 없다. | 172행의 `..r4::Patient::default()` 원문을 같은 행에 두고 합성 `Patient`에서 명시 값 `12`와 물려받은 `inherited`를 확인했다. |
| §6.7 볼륨 생성 | 원래 표지에 따라 장기 과제로 유보한다. | 194–196행의 명시 필드와 `..VolumeOptions::default()`를 원래 행에 두고, 합성 타입으로 `0.01 mm`, `Resample`, 물려받은 불리언 `true`를 확인했다. |

합성 실행에 쓰인 선언은 제품 FHIR·HL7 변환이나 볼륨 처리 서명을 확정하지 않는다. `6f00ce4`와 비교해 전체 감사의 원문 해시 및 98건 분류는 같고, 전체 검사에서 진단이 달라진 원문은 FHIR 변환 한 건이다. 차단 원문의 최초 구문 오류는 18건에서 17건, 안내서 포함 설계 문법은 129/129다. [원문 줄 실행 대조](../../tests/doc/test_compiler_examples.py)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k struct_update
python3 -IB tests/doc/test_compiler_examples.py -k struct_update
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 소유 `async move` 퓨처

함수 본문에서 `async move { … }`는 사용한 바깥 바인딩을 한 번 옮기거나 복사하고, 본문 실행은 `.await`까지 미룬다. 내부 선언은 바깥 이름을 가릴 수 있으며, `let value = value + 1`의 초기식에는 기존 바인딩이 보인다. `.await`는 퓨처를 소비한다. `return`과 `?`는 블록의 결과를 반환하고, `?`는 블록에서 사용하는 `Result` 오류 타입을 검사한다. 미실행 퓨처를 `let _ = …`으로 버리는 경우에는 캡처를 해제한다. 완료·오류·패닉·기한 취소에서 값의 해제 순서를 세 실행기로 대조했다. [동시성 안내](../guide/concurrency.ko.md#owned-future) · [CLI 회귀](../../tests/prototype/test_cli.py)

퓨처는 블록마다 고유한 추론 타입이다. 지역 저장, 값 전달을 위한 즉시 호출 클로저의 인자 추론, 재사용하는 동기 `move` 클로저의 결과를 검사했다. 시제품에는 퓨처 공통 표기 타입과 퓨처 직접 `spawn`이 없다. 기존 `async fn` 호출과 대여를 가진 호출의 직접 대기 규칙은 유지한다. 작성한 모듈 함수는 AST 프롬프트에서 기다릴 수 있다. 프롬프트에서 직접 블록을 만드는 기능과 비동기 모듈의 네이티브 REPL은 이 단계의 지원 범위 밖이다. 퓨처 본문은 정의한 판의 코드에 고정하고, 추론 반환형을 통해 퓨처를 전달할 수 있는 생산자의 본문 변경은 디버거 리로드에서 거부한다.

§5.2의 **137행** `let fhir = fhir.clone();`과 **138행** `async move {`의 원문을 각각 같은 행에 유지한 축소 실행에서, 합성 `Message`를 받는 동기 핸들러를 두 번 호출했다. 합성 핸들러는 지역 `String`을 복제하고 각 호출에서 소유 퓨처를 돌려준다. 두 퓨처를 만든 뒤 두 번째부터 기다리면 세 실행기 모두 `created`, `second`, `7`, `failed` 순으로 출력했다. `Arc`, 원래의 MLLP/FHIR 메서드 및 프로토콜 효과는 별도의 전제다. [수정하지 않은 원문](../05-network-hl7.ko.md#mllp-서버와-자동-ack) · [축소 실행](../../tests/doc/test_compiler_examples.py)

전체 원문과 등록 문맥은 변경하지 않았다. `c4938fb`에서 **138행 13열** `async move`에서 나던 구문 오류는 없어졌다. 현재 등록 문맥의 첫 오류는 **139행 32열** `msg.typed::<v251::Message>()`의 `::`에서 나는 `E_SYNTAX`다. 모듈 등록을 끄면 **127행 27열**의 외부 모듈 별칭 `E_MODULE_UNSUPPORTED`가 먼저 관측된다. 두 감사에서 바뀐 원문 진단은 이 블록 한 건이다. 원문 98건의 통과 58, 기대 진단 일치 4, 차단 29, 불일치 0, 유보 7과 최초 구문 오류 17건이 유지된다. 설계 문법은 안내서와 함께 129/129다. [문서 감사](../../tools/doccheck/README.md)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k test_async_move_
python3 -IB tests/doc/test_compiler_examples.py -k owned_async_move -k registered_external_modules
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 명시적 타입 인자를 받는 동기 메서드

명목 구조체의 동기 수신자 메서드에 타입 매개변수 하나를 선언하고, `value.echo::<T>(…)`에서 구체 타입을 명시한다. 호출 위치에서 구체 타입의 별칭과 공개 범위를, 선언 위치에서 본문의 다른 이름을 해석한다. 같은 선언의 재수출 별칭은 같은 특수화를 사용하고 같은 이름의 다른 명목 타입은 다른 특수화를 만든다. 일반 수신자 규칙과 인자 소유권을 그대로 적용한다. 사용한 특수화의 서명·기본식·계약·지역 선언과 본문을 검사하고, 검사 중에 같은 메서드를 다시 부르면 같은 타입을 사용해야 한다. 한 번도 특수화하지 않은 메서드는 모든 본문을 검사한 뒤 시험 타입 `i32`·`bool`·`String`으로 하나씩, 결과를 버리는 분석에서 특수화해 본다. 실패한 곳이 타입 매개변수에 닿지 않는 최상위 문장이면 그 진단을 정의 지점의 오류로 보고한다. 닿는 문장은 `T`나 `T`를 타입에 쓴 매개변수를 적은 문장, 앞의 닿는 문장이 적은 낱말을 적은 문장, 명시 타입 인자로 제네릭 메서드를 부르는 문장, 결과 타입이 `T`에 닿거나 추론될 때(`Result<_>`) 결과 자리(`return`·`?`·꼬리 식)를 쓰는 문장이다. 낱말은 타입 이름·변형 이름·메서드 이름·숫자 리터럴까지 세므로, 닿는 문장과 낱말을 하나라도 공유하면 닿는 문장이 된다(예: `let w: Option<T> = Some(v);` 뒤의 `let m: Option<i32> = Some(missing);`). 결과 타입이 닿으면 지역 함수·클로저·블록의 꼬리 식이 든 문장도 닿는다(`-> T`인 메서드 안의 `fn inner(n: i32) -> i32 { n + nope }`). 시험 대상이 수신자의 구체 타입으로 자기 자신을 다시 특수화하다 난 실패는 판정하지 않는다. 그래서 닿지 않는 문장의 미선언 이름이나 타입 오류는 부르지 않아도 거부되지만(메서드마다 많아야 하나), `T`에 닿는 문장(`v + 1` 등)과 서명·진입 조건의 오류, 이동 검사, 모듈 효과 검사는 특수화 시점에만 본다. 02 §2.7의 "제네릭 본문은 정의하는 지점에서 검사한다"와는 이 범위만큼 차이가 남는다. [이상 목록 ANO-008](../anomalies.ko.md#ano-008-재현) 동기 수신자 세 종류와 소유 `String`, 동명 명목 타입, 중첩 `Result<T>`를 세 실행기로 대조했다. 타입 인자 생략, 비동기·독립 제네릭 선언, 수신자 없는 제네릭 선언은 지원하지 않는다. REPL에서는 로드한 모듈의 함수 본문이나 기본식에 구체 호출을 두고 그 함수를 부른다. 프롬프트에서 직접 명시 타입 인자로 메서드를 호출하면 `E_TYPE`이다. 네이티브 셀이 기본식을 평가하는 동안 리로드하면 기존 셀은 이전 특수화, 다음 셀은 새 특수화를 부른다. [언어 안내](../guide/language.ko.md#구조체) · [CLI 회귀](../../tests/prototype/test_cli.py)

- **§5.2 MLLP 서버** · 139행의 `match msg.typed::<v251::Message>()? {`를 같은 위치에 두고, 별도로 등록한 문서용 `Envelope.typed<T>() -> Result<T>` 서명에 연결했다. 구체 타입은 기존 문서용 `med.hl7.v2.v251`에 선언한 `Message`다. `?` 다음에는 그 열거형의 `AdtA01` 패턴으로 실제 `&v251::AdtA01` 인자를 검사했다. `?` 전에는 `Result::Ok` 안에서 같은 버전 패턴을 쓸 수 있다. `?` 뒤의 `Result::Ok` 또는 동명 변형이 있는 다른 열거형 패턴은 140행 1열에서 `E_TYPE`이다. 전체 원문은 등록 문맥에서 **144행 21열** `other` 이름 바인딩 패턴의 `E_SYNTAX`가 처음이다. 등록을 끄면 **127행 27열** `E_MODULE_UNSUPPORTED`가 먼저다. [§5.2 원문](../05-network-hl7.ko.md#mllp-서버와-자동-ack)
- **§5.3 REST 클라이언트** · **200행**의 `fhir.search::<r4::Observation>()`에 구분용 세미콜론을 덧붙여 별도의 합성 메서드와 명목 타입으로 검사했다. 합성 메서드의 `Result<T?>`로 해당 타입이 전달되는지 대조했다. 전체 원문은 **202행 25열**에서 `loinc!`의 `!`를 만나 `E_SYNTAX`를 내고, **206행 5열**의 비동기 반복에도 `E_SYNTAX`를 낸다. [§5.3 원문](../05-network-hl7.ko.md#rest-클라이언트)
- **영상 게이트웨이** · 후속 진단 가운데 **107행 55열** 제네릭 메서드 호출의 `E_SYNTAX`가 없어졌다. 최초 진단은 **29행 1열** 모듈 속성의 `E_SYNTAX`다. [독립 파일](../../examples/radiology_gateway.sal)

세 원문의 바이트와 등록된 전체 문서 문맥은 동일하다. 축소 검사는 제품 MLLP·FHIR 구현 없이 호출과 패턴의 명목 타입을 검사한다. 설계 문법은 안내서 포함 129/129다. 원문 98건의 시제품 판정은 통과 58, 기대 진단 일치 4, 차단 29, 불일치 0, 유보 7이며 최초 구문 오류 17건도 유지된다. [원문과 축소 대조 시험](../../tests/doc/test_compiler_examples.py) · [감사 명령](../../tools/doccheck/README.md)

## `match`의 전체 값 바인딩

`match value { other if condition(other) => first(other), remaining => second(remaining) }`에서 두 이름은 각각 자기 분기의 전체 값에 붙는다. 대상 식은 한 번 평가한다. 가드에서 소유 값을 읽거나 빌릴 수 있으며 가드가 거짓이면 다음 분기에 원래 값이 남는다. 선택한 분기 본문은 소유 값과 소유 필드를 이동할 수 있다. 가드 없는 이름 분기는 나머지 경우를 모두 덮고, 이후 분기는 도달 불가로 진단한다. `|`의 각 대안은 같은 이름을 같은 타입으로 바인딩한다. `Option`의 `None`은 대상 타입에 따라 변형으로 해석하고 다른 대상에서는 일반 이름으로 쓴다. `Some(…)`, `Ok(…)`, `Err(…)`, 한정자 있는 변형과 기존 대상 타입 범위를 유지했다. AST·MIR·네이티브에서 분기 선택, 단일 평가, 소유 값 해제가 일치했다. REPL, 서식, 정의 이동과 디버거의 순수 스칼라 중단 조건에서 분기 범위를 확인했다. [CLI 회귀](../../tests/prototype/test_cli.py)

- **§5.2 MLLP 서버** · 바이트를 유지한 전체 원문은 등록된 문맥에서 **126행 8열** `med.hl7.v2` 선택 import의 `E_MODULE_UNSUPPORTED`에서 먼저 멈춘다. 등록을 끄면 **127행 27열**의 모듈 별칭 진단이 먼저다. **144행**만 실제 문서용 `v251::Message` 및 합성 `Ack` 문맥에 옮긴 대조는 **144행 72열**의 미지원 `other.event()`에서 `E_NAME`을 냈다. 그 호출만 `event(other)`로 바꾼 대조는 `other`를 명목 `v251::Message` 인자로 전달한다. [§5.2 원문](../05-network-hl7.ko.md#mllp-서버와-자동-ack)
- **영상 게이트웨이** · 전체 원문의 최초 진단은 **29행 1열** 모듈 속성의 `E_SYNTAX`다. **134행 21열** 이름 패턴의 후속 오류가 없어졌고 같은 줄 **30열**에서 식 자리의 `return`이 `E_SYNTAX`다. 같은 줄을 합성 `i32` 대상에 둔 대조도 동일한 구문 진단을 내며, `return`을 블록으로 감싸면 `other`를 보간하는 분기가 타입 검사를 통과한다. [게이트웨이 원문](../../examples/radiology_gateway.sal#L134)

`eb66673` 대비 두 원문 바이트와 문서 등록, 98건의 분류는 같다. 통과 58건, 기대 진단 일치 4건, 차단 29건, 불일치 0건, 유보 7건이다. 최초 진단이 `E_SYNTAX`인 원문은 17건에서 16건으로 줄었고 설계 문법은 안내서 포함 129/129다. 축소 검사의 합성 선언은 제품 HL7 응답과 연결하지 않는다. [원문과 축소 대조 시험](../../tests/doc/test_compiler_examples.py) · [문서 감사](../../tools/doccheck/README.md)

## MLLP 문서 모듈 연결

§8.6 등록은 §5.2 MLLP 서버 블록의 원문 해시 `a1049002f2a91e2d618c5351d326bba4f469b827f492ecfcf2ae5227243082b4`에 묶여 있다. 기존 `std.env`, `std.net`, `med.hl7.v2.v251`과 새 `med.hl7.v2`, 공개 자식 `med.hl7.v2.mllp`, `med.fhir`를 연결한다. `mllp`는 모듈이고 `Message`와 `Ack`는 부모의 명목 타입이다. 원래 선택 import와 별도의 직접 별칭은 같은 `mllp::Server` 타입을 가리킨다. [등록 목록](../../tests/doc/prelude/sections.json)

- **133행**의 `Client::connect`를 바깥 `Arc::new`에서 분리한 대조는 기존 `env::get`의 소유 `String`과 `Smart::from_env()?`로 얻은 `Smart`를 전달한다. 이 매개변수 타입과 `Result<Client>`는 해당 호출을 검사하는 문맥이다. **135행**의 `Server::bind`는 원문 주소와 `tls: Tls::from_env()?`로 `Result<Server>`를 검사한다. FHIR 인증 인자에 `Tls`를 보내는 대조는 `E_TYPE`이다. [원문과 타입 대조](../../tests/doc/test_compiler_examples.py)
- **139–142행**의 별도 대조는 수신 메시지의 동기 `typed<T>(&self) -> Result<T>`에 기존 `v251::Message`를 명시하고, `?` 뒤의 `AdtA01` 패턴과 `Ack::accept(&msg)`를 검사한다. `Ack::reject(&msg, reason)`는 수신 메시지와 문구를 받는다. `v251::Message`를 원래 수신 `Message`의 결과로 반환하면 `E_TYPE`이며, 시험에서만 추가한 동명 `v231::Message::AdtA01` 패턴도 `E_TYPE`이다. [HL7 선언](../../tests/doc/prelude/med/hl7/v2.sal) · [버전별 선언](../../tests/doc/prelude/med/hl7/v2/v251.sal)
- 등록에서 `mllp`를 빼면 `E_NAME`, 공개 표지를 빼면 `E_MODULE_PRIVATE`다. `med.fhir` 등록을 빼면 선택 import에서 `E_MODULE_UNSUPPORTED`다. 모든 새 함수 본문은 생략했으며 문서 생략 모드를 끄면 이 본문은 거부된다. 이 등록은 환경 조회, TLS 연결, FHIR 요청, ACK 생성 및 전송, 콜백이나 `Arc<T>`의 실행을 검증하는 문맥으로 쓰이지 않는다. [누락과 공개 범위 대조](../../tests/doc/test_compiler_examples.py)

문서 모듈을 연결한 단계에서 전체 원문의 **126행 8열** `E_MODULE_UNSUPPORTED`가 없어졌고, 당시 첫 진단은 **133행 16열** `Arc::new`의 `E_NAME`이었다. 등록 없이 실행한 문서 검사는 **127행 27열**의 별칭 진단을 유지한다. `6ad9132`와 비교해 진단이 바뀐 원문은 이 블록 한 건이다. 98건의 분류는 통과 58, 기대 진단 일치 4, 차단 29, 불일치 0, 유보 7이며 첫 구문 오류는 16건이다. 설계 문법은 안내서 포함 129/129다. [§5.2 원문](../05-network-hl7.ko.md#mllp-서버와-자동-ack) · [감사 명령](../../tools/doccheck/README.md)

## `Arc`의 공유 소유권

`Arc::new(value)`는 인자를 한 번 평가해 공유 상자로 옮긴다. `Arc::<T>::new(…)`로 타입을 적거나 `Arc<T>`가 기대되는 자리에 놓을 수 있다. 핸들은 이동 전용이며 `.clone()`으로 상자를 가리키는 새 소유 핸들을 만든다. 실행기의 대여와 임시 참조는 언어의 소유 핸들 계수에 포함하지 않는다. 원자 계수에서 마지막으로 떠나는 핸들은 기존 소멸·되감기 경로에서 페이로드를 한 번 정리한다. `Arc<T>`의 타입 정체성과 보호 값 규칙은 페이로드의 타입을 따른다. [언어 안내](../guide/concurrency.ko.md#공유-소유-핸들)

공유 `&self` 메서드는 페이로드를 빌려 호출한다. 비동기 메서드는 직접 기다리는 동안 핸들을 유지한다. 가변·값 수신자, 직접 필드 접근, 빌린 반환은 거부된다. 동기 `move` 클로저는 캡처한 핸들을 호출마다 빌려 복제할 수 있고, 복제한 핸들을 `async move` 퓨처가 소유할 수 있다. 미실행 폐기, 완료, 취소, 패닉의 해제 순서를 세 실행기로 대조했다. 태스크 제출(`spawn`·`spawn_parallel`·`task::supervise`)은 이제 컴파일 시점 `Send`·`Sync` 적격성 검사를 적용한다. `T`가 `Send`와 `Sync`를 모두 만족하면 `Arc<T>` 전달이 허용되고(예: `Arc<Mutex<T>>`), 페이로드가 `Send` 또는 `Sync`를 만족하지 않는 `Arc<T>`는 `E_TYPE`으로 거부되며, `Arc`를 담은 비-`Arc` 집합체는 `E_MOVE`로 거부된다([언어 안내](../guide/concurrency.ko.md#공유-소유-핸들)). [CLI 회귀](../../tests/prototype/test_cli.py)

- **§5.2 MLLP 서버** · **133행**을 기존 문서 모듈과 `Result<Arc<Client>>` 반환 문맥에 두어 타입 검사했다. 전체 원문의 첫 진단은 `Arc::new`에서 **136행 21열**의 인라인 `move` 클로저 `E_TYPE`으로 이동했다. 이전에 등록한 모듈이 빠진 대조는 127행 27열의 별칭 진단을 유지한다. 실제 콜백 등록과 FHIR 전송은 별도의 전제다. [§5.2 원문](../05-network-hl7.ko.md#mllp-서버와-자동-ack)
- **영상 게이트웨이** · **55–58행**을 같은 위치의 축소 `Ctx`에 넣고 기존 `WorkflowDb`, `Quarantine`, `Archive`, `Client`의 문서용 타입을 연결했다. 네 입력을 각각 `Arc::new`에 넘겨 필드를 초기화하고, 공유 `Ctx`의 FHIR 핸들을 복제했다. 복제 결과를 데이터베이스 핸들로 반환하는 대조는 `E_TYPE`이다. 전체 원문의 최초 진단 **29행 1열**과 나머지 진단은 그대로다. 축소 대조에는 원문의 파생 속성, 태스크 적격성 및 저장소 구현을 사용하지 않았다. [게이트웨이 원문](../../examples/radiology_gateway.sal#L55)

`4027846`과 원문 바이트 해시 및 98건의 분류가 같다. 전체 감사에서 진단이 바뀐 원문은 §5.2 MLLP 블록 한 건이다. 통과 58건, 기대 진단 일치 4건, 차단 29건, 불일치 0건, 유보 7건이고 첫 구문 오류는 16건이다. 설계 문법은 안내서 포함 129/129다. [원문 대조](../../tests/doc/test_compiler_examples.py) · [감사 명령](../../tools/doccheck/README.md)

## 동기 메서드의 Fn 콜백

동기 수신자 메서드의 `F: Fn`은 타입 매개변수 하나와 그 타입을 쓰는 직접 콜백 인자 하나를 받는다. 구체 타입은 지역 클로저 이름이나 동기 클로저 식에서 정한다. 클로저의 매개변수 타입을 적고, 메서드를 특수화할 때 실제 인자 타입과 반환 타입을 검사한다. 메서드는 같은 콜백을 여러 번 호출하거나 다른 `F: Fn` 메서드에 전달할 수 있다. 콜백 자체의 저장·반환·비동기 캡처는 거부한다. 클로저 타입이 있어야 특수화하므로, 한 번도 부르지 않은 `F: Fn` 메서드의 본문은 검사하지 않는다(ANO-008의 남은 범위). `FnMut`·`FnOnce` 제약과 태스크 사이의 콜백 전달은 아직 지원하지 않는다. [설계 §2.9](../02-syntax.ko.md#29-클로저와-파이프라인) · [언어 안내](../guide/language.ko.md#구조체)

동기 `move` 클로저는 캡처를 소유하며 호출 중에는 공유 환경을 빌려 사용한다. `Arc`의 원래 핸들이 클로저에 남고, 각 호출은 `.clone()`으로 독립 핸들을 만들어 소유 퓨처로 옮길 수 있다. 동일 실행 문맥의 `Cell` 내부 가변성은 지원한다. 세 실행기에서 서로 다른 입력에 대해 콜백을 두 번 부르고, 두 퓨처를 역순으로 기다린 결과와 각 입력·마지막 공유 페이로드의 소멸 순서를 대조했다. 구체 인자·함수 결과 불일치, 콜백 탈출 및 계약에서의 콜백 출력도 거부했다. [CLI 회귀](../../tests/prototype/test_cli.py)

§5.2의 **136행** 콜백 식과 **137행** `fhir.clone()`을 기존 문서용 `Message`와 `Arc<Client>`를 받는 합성 동기 `Adapter.repeat`에 연결했다. 메서드는 메시지 두 개를 각각 넘기고 핸들러가 만든 소유 퓨처 두 개를 돌려준다. 핸들러가 `Message` 대신 `Client`를 받도록 바꾸면 `E_TYPE`이다. 축소 검사는 호출 중의 타입과 수명만 확인한다. 원래 `.on_message`는 서버가 장기간 저장하고 반복·동시 호출하는 핸들러이므로 이 대조로 등록 시그니처나 스레드 조건을 확정하지 않는다. 등록 문맥의 전체 원문은 여전히 **136행 21열** 인라인 `move` 인자의 `E_TYPE`에서 멈춘다. [§5.2 원문](../05-network-hl7.ko.md#mllp-서버와-자동-ack) · [축소 타입 대조](../../tests/doc/test_compiler_examples.py)

`f6cbf92`와 원문 98건의 해시·분류·진단이 같았다. 통과 58, 기대 진단 일치 4, 차단 29, 불일치 0, 유보 7이며 최초 구문 오류는 16건이다. 안내서를 포함한 설계 문법은 129/129다. [감사 명령](../../tools/doccheck/README.md)

## 식 위치의 return

`match`의 `other => return value`를 포함해 식 자리에서 `return`을 쓸 수 있다. 반환할 식은 가장 안쪽 함수나 소유 `async move` 퓨처의 결과 타입을 따르고, `return` 자체는 `Never`로 취급한다. `void`에서는 값을 생략할 수 있다. 기존 `return value;` 문장과 블록의 마지막 반환, 기존 사후조건 검사와 조기 반환 정리 경로를 공유한다. 선택하지 않은 분기와 반환 뒤의 인자는 실행하지 않는다. 소유 임시값을 역순으로 정리하면서 반환값을 보존하는 경로를 AST·MIR·네이티브로 대조했다. 일반 클로저, 인라인 태스크 본문, 계약, 기본식, REPL의 반환 제한은 유지한다. [설계 문법](../../spec/grammar.ebnf#L203) · [CLI 회귀](../../tests/prototype/test_cli.py)

영상 게이트웨이 **134행**을 같은 위치에 두고 합성 `Envelope`, `Ack`, `i32` 조건의 함수에서 선택 분기와 대체 분기를 실행했다. 원문의 `other => return Ok(…)`와 중괄호 안의 `return Ok(…);` 대조는 세 실행기에서 각각 `지원하지 않는 ORC-1 7`과 `accepted`를 같은 순서로 출력했다. 전체 원문에서는 **134행 30열**의 후속 `E_SYNTAX` 한 건이 없어졌다. 최초 진단은 **29행 1열** 모듈 속성의 `E_SYNTAX`로 유지된다. [게이트웨이 원문](../../examples/radiology_gateway.sal#L134) · [원문 위치 대조 시험](../../tests/doc/test_compiler_examples.py)

`696047b`와 원문 98건의 해시·분류가 같다. 통과 58, 기대 진단 일치 4, 차단 29, 불일치 0, 유보 7이고 첫 구문 오류는 16건이다. 설계 문법은 안내서 포함 129/129다. [문서 감사](../../tools/doccheck/README.md)

## for await 비동기 순회

시제품에서 비동기 반복은 `for await pattern in producer { … }`로 쓴다. 실행 계약은 소유한 명목 구조체에 선언한 `async fn next(&self) -> Option<T>`다. 설계 문법이 정한 반복문에 이 계약을 적용했다. 생산자 식을 한 번 평가해 반복문에 보관하고 `next`를 직접 기다린다. `Some`이면 기존 `for`의 전수 패턴으로 항목을 받아 실행한다. 본문이 끝나거나 `continue`하면 다음 호출을 시작하고, `None`·`break`·함수 반환·패닉·취소 뒤에는 호출하지 않는다. `Result` 항목의 전파는 본문의 `?`가 담당한다. 공유·배타 대여 생산자, `Arc`나 채널의 직접 순회, 인자나 타입 매개변수가 있는 `next`는 지원 범위 밖이다. [설계 문법](../../spec/grammar.ebnf#L221) · [실행·거부 대조](../../tests/prototype/test_cli.py)

타이머로 중단하는 합성 `Feed`를 같은 수명의 `while let Some(…) = feed.next().await`와 대조했다. 생산자 생성 1회, 네 번의 순차 호출, 세 항목과 생산자의 해제, 가상 시계 결과가 AST·MIR·네이티브에서 일치했다. `Result` 실패 전파, `break`, 반환, 대기 중 타임아웃과 되감기에서 다음 호출이 시작되지 않고 살아 있던 값만 해제되는 경로도 확인했다.

- **§2.10 292행** · 정확한 한 줄과 합성 `mllp_stream`을 문서 전용 검사에서 확인했다. 일반 검사에서 같은 행의 `...`는 구문 오류다. 전체 원문의 첫 진단은 **292:5**의 구문 오류에서 **282:29**의 `&PacsClient` 공유 인자 `E_BORROW`로 옮겨갔다. [§2.10 원문](../02-syntax.ko.md#210-비동기와-구조적-동시성)
- **§5.3 206행** · 정확한 반복 머리와 **207행**의 `obs?`를 합성 `Result<i32>` 항목으로 세 실행기에서 확인했다. 전체 원문의 **206:5** 후속 구문 오류가 사라졌고, 첫 **202:25** `loinc!` 구문 오류는 남아 있다. [§5.3 원문](../05-network-hl7.ko.md#rest-클라이언트)
- **영상 게이트웨이 180·366·425행** · 세 반복 머리를 합성 생산자에 연결해 세 실행기에서 실행했다. 전체 원문에서 세 줄의 **9열** 구문 오류가 없어졌다. 최초 **29:1** 모듈 속성의 구문 오류는 유지된다. 축소 대조에는 실제 MLLP, FHIR 검색, 워크플로 또는 감사 서비스 구현이 없다. [게이트웨이 원문](../../examples/radiology_gateway.sal) · [다섯 원문 위치 대조](../../tests/doc/test_compiler_examples.py)

`327d6ff`와 비교하면 원문 98건의 해시와 분류가 같다. 통과 58, 기대 진단 일치 4, 차단 29, 불일치 0, 유보 7이다. 첫 구문 오류는 16건에서 15건으로 줄었다. 안내서를 포함한 설계 문법은 129/129다. [문서 감사](../../tools/doccheck/README.md)

## 16진과 2진 정수 리터럴

`0x`와 `0b` 뒤에는 해당 진법의 자릿수가 하나 이상 온다. 첫 자릿수 뒤의 `_`는 값에 영향을 주지 않으며 연속·말미에도 쓸 수 있다. 같은 구분자 규칙은 10진수와 실수 가수의 각 자릿수 묶음에 적용한다. 10진 지수의 선택적 부호 뒤에는 숫자만 쓴다. 정수 문맥의 `i32`·`i64`·`u8`·`u16`·`u32`, 숫자 패턴과 정적 상수는 진법에 상관없이 실제 크기와 부호로 판정한다. 문맥 없는 수와 단위를 붙인 수는 기존 `f64` 규칙을 따른다. 튜플 필드 인덱스와 고정 배열 길이는 기존 10진 자릿수 표기를 쓴다. 포매터는 원문 철자를 보존한다. [설계 어휘 규칙](../../spec/grammar.ebnf#L240) · [리터럴 회귀](../../tests/prototype/test_cli.py)

§6.1의 **21행**을 같은 줄에 놓고, 그 호출의 값을 돌려주는 합성 `Dataset.get_private`에 `u16`과 `u8` 인자 문맥을 부여했다. `0x0029`는 41, `0x10`은 16으로 AST·MIR·네이티브에서 일치했다. 전체 원문의 첫 진단은 **21:54**의 16진수 `E_SYNTAX`에서 **14:8** `med.dicom` 선택 import의 `E_MODULE_UNSUPPORTED`로 이동했다. 합성 함수는 받은 두 정수만 반환한다. [§6.1 원문](../06-pacs-3d.ko.md#61-dicom-데이터-모델) · [원문 위치 대조 시험](../../tests/doc/test_compiler_examples.py)

`114572a`와 비교해 원문 98건의 해시와 분류가 같다. 통과 58, 기대 진단 일치 4, 차단 29, 불일치 0, 유보 7이다. 첫 구문 오류는 15건에서 14건으로 줄었다. 안내서를 포함한 설계 문법은 129/129다. HZ-P0-04의 기존 범위·오버플로·정수 문맥 검수도 유지된다. [문서 감사](../../tools/doccheck/README.md) · [HZ-P0-04 검수 대장](../../spec/p0-hazards.md)

## DICOM 문서 모듈 연결

§6.1의 **14행** 블록에 `med.dicom`과 공개 자식 `med.dicom.tag`를 원문 SHA-256에 묶어 등록했다. **16행**의 호출에서 `Dataset::read_file(path: str) -> Result<Dataset>`를 사용한다. 문서 픽스처의 본문은 생략되어 있으며 검사는 문자열 경로의 타입과 `?`가 꺼내는 명목 `Dataset`을 확인한다. `Tag`는 선택 import의 이름과 타입만 확인하는 비제네릭 표지다. 공개 자식 `tag`는 한정자를 제공하고 사전 항목을 정의하지 않는다. `Tag<PN>`이 `get`의 보호된 결과 타입을 결정하는 원문의 계약은 남아 있다. [§6.1 원문](../06-pacs-3d.ko.md#61-dicom-데이터-모델) · [블록별 등록](../../tests/doc/prelude/sections.json)

원문의 **14·16행**을 같은 위치에 놓은 축소 검사는 등록 문맥에서 통과했다. 문자열 대신 `bool`을 전달하거나 조회 결과에 `Tag`를 요구하면 `E_TYPE`이다. 공개 자식이 빠지거나 비공개이면 선택 import가 실패하고, `read_file`을 비공개로 바꾸면 16행을 거부한다. 파일 경로에 문서 선언 파일을 두어도 일반 검사·실행·빌드는 미등록 외부 모듈 진단을 유지한다. [원문 위치와 음성 대조](../../tests/doc/test_compiler_examples.py)

전체 원문의 첫 진단은 **14:8** `med.dicom` 선택 import의 `E_MODULE_UNSUPPORTED`에서 **18:23** `tag::PatientName`의 `E_SYNTAX`로 이동했다. 상수 선언이 없는 한정 경로를 함수로 읽어 인자 목록을 요구하는 진단이다. `5aea54d`와 비교해 원문 98건의 해시와 분류는 같다. 통과 58, 기대 진단 일치 4, 차단 29, 불일치 0, 유보 7이다. 처음에 구문 오류로 멈춘 원문은 14건에서 15건으로 바뀌었다. 안내서를 포함한 설계 문법은 129/129다. [문서 감사](../../tools/doccheck/README.md)

## 단위 별칭과 금지 약어

`mcg`는 단독과 복합 단위에서 정규 원자 `ug`로 저장한다. `f64[mcg]`와 `f64[ug]`는 같은 타입이고, `mcg/ug`는 단위 `1`로 약분된다. `mg`로의 환산은 기존 배율을 쓴다. 실행 중 수량 표시는 `ug`이고 포매터는 원래 철자를 유지한다. `cc`는 독립 원자일 때 금지 약어다. `E_UNIT`은 원본 행·열을 유지하고 `mL`을 제안한다. 메시지의 단위 내부 위치는 공백을 정리한 표시 기준이다. `[ug / cc / h]`는 `ug/cc/h`의 네 번째 문자를 가리킨다. 대소문자와 유사하지만 등록하지 않은 철자에는 기존 기호 검사를 적용한다. [§3.5 단위 규칙](../03-safety.ko.md#35-단위-타입ucum) · [세 실행기 대조](../../tests/prototype/test_cli.py)

동결된 두 원본을 그대로 사용했다. 성공 소스의 단언은 AST·MIR·네이티브에서 통과했고, 금지 약어 소스는 검사·두 인터프리터·빌드 모두 **5:18**에서 `E_UNIT`과 `mL` 안내를 냈다. `python3 -IB tools/verify.py --hazard HZ-P0-10`은 `unit-alias`, `forbidden-unit` 두 사례를 통과했다. 기본 검수 45/45와 위해 소스 문법 6/6이다. 위해 통제 23건 중 9건이 통과했고 14건은 설계 연결 상태다. [위해 통제와 검수 ID](../../spec/p0-hazards.ko.md#검증-id-읽기)

## Result와 퓨처의 명시 폐기

기존 `Result`와 독립 `async move { … }` 퓨처의 암묵 폐기 거부를 유지한다. 일반 비동기 함수, 소유 `self`를 받는 비동기 메서드, 비캡처 비동기 클로저의 직접 호출에도 `let _ = g(args);`를 쓸 수 있다. 명시 인자를 소스 순서로 평가하고 생략된 기본식을 이어 평가한다. 호출의 소유 인자와 소유 수신자는 이동하며, 임시값은 문장 끝에 역순으로 해제한다. 비동기 본문과 계약은 실행하지 않는다. 인자에서 패닉이나 `?`에 따른 반환이 발생하면 뒤의 인자는 실행하지 않고 일반 정리 경로를 따른다. 동기 `Result` 함수는 본문을 실행하고 그 결과를 정리한다. [§2.8 원문](../02-syntax.ko.md#28-오류와-옵셔널) · [실행 순서와 정리 대조](../../tests/prototype/test_cli.py)

공유 수신자의 비동기 호출은 계속 즉시 `.await`해야 한다. 소유자를 빌린 문자열도 비동기 인자로 넘길 수 없다. 소유자를 대여하지 않는 정적 문자열 리터럴은 기존 서명 규칙대로 받는다. 직접 호출을 별도의 퓨처 변수로 저장하거나 반환하는 범위는 그대로다. 캡처를 가진 일반 `async move |…|`와 시간·채널·스코프 내장 호출은 기존 제한을 따른다.

세 실행기에서 명시 폐기의 평가·해제 순서와 암묵 폐기의 세 진단을 대조했다. `python3 -IB tools/verify.py --hazard HZ-P0-09`는 등록한 네 사례를 모두 통과했다. 기본 검수 49/49, 위해 소스 문법 10/10이며 통제 23건 중 통과 10건, 설계 연결 13건이다. `cdd6d21`과 원문 98건의 해시·분류·진단이 같고, 안내서 포함 설계 문법은 129/129다. [위해 통제 검수 대장](../../spec/p0-hazards.ko.md#검증-id-읽기)

## f64의 NaN과 경계 선택

시제품에서 `f64::NAN`은 단위 없는 `f64`의 명시 NaN 값이다. 같은 타입의 모듈 상수 초기값으로도 쓸 수 있다. `a.min(b)`와 `a.max(b)`는 수신자와 인자를 왼쪽에서 오른쪽으로 각각 한 번 평가한다. 어느 쪽이 NaN이어도 정규 quiet NaN을 돌려준다. 부호가 다른 0 중 `min`은 음의 0, `max`는 양의 0을 고른다. `is_nan()`이 NaN을 확인하며 일반 비교는 IEEE 정책을 따른다. 단위 수량과 정수에 이 메서드를 제공하는 일, `min_num`과 FFI 부동소수점 환경은 후속 범위다. [§3.3 실수 정책](../03-safety.ko.md#33-c의-ub를-하나씩-없애기) · [부호비트 단위 시험](../../tests/unit/frontend.cpp)

일반 수치 리터럴, 이항 산술, 단위 환산과 상수 산술에서 비유한 결과를 계속 거부한다. 이 경계 선택 구현판에서는 명시 NaN의 `as f64`와 단위 부착도 기존 AST의 유한 검사에 맞춰 세 실행기 모두 `E_RUNTIME`으로 거부한다. 유한값의 항등 변환은 값과 부호를 유지한다. `--no-salus-runtime`으로 내리는 실행 파일에는 외부 `f64` 입력 경로가 없다. 연결된 전체 코드에 명시 NaN 생성이 없으면 항등 변환을 이전처럼 런타임 진단 호출 없이 내린다. 명시 NaN이 가능한 변환에는 검사와 무런타임 출력 거부를 유지한다. [형 검사와 실행 회귀](../../tests/prototype/test_cli.py)

HZ-P0-08의 동결 원본 여섯 단언을 세 실행기에서 통과했다. 기본 검수 50/50, 위해 소스 문법 10/10이며 통제 23건 중 통과 11건, 설계 연결 12건이다. `e5a3f8a`의 원문 98건 해시·분류·기본 진단과 안내서를 포함한 설계 문법 129/129가 유지된다. §7.3의 `RateError`를 합성 선언하고 오류 복구 한도를 높인 대조에서는 139행의 `f64::NAN` 구문 오류가 없어지고 같은 행 **46열**의 `Result.is_err()`에 `E_NAME`이 남는다. [검수 대장](../../spec/p0-hazards.ko.md#검증-id-읽기) · [동결 원본](../../tests/run/p0-nan-min-max.sal)

## 펌프 계약의 문서 타입 검사

§3.4의 82–85행 네 줄을 원문 SHA-256 `a6cab52590d44e5828a886222ec77ffd4e2137d5d950714dca98b343cb61e95a`로 고정했다. 검사 래퍼가 `Pump`와 `rate: f64[mL/h]`를 제공한다. 등록된 문서 모듈은 명목 표지 `PumpError`와 초기값을 생략한 `MAX_RATE: f64[mL/h]`를 내보낸다. 실제 펌프 상한값이나 생략된 메서드 본문은 이 검사에 포함되지 않는다. [§3.4 원문](../03-safety.ko.md#34-계약) · [등록 문맥](../../tests/doc/prelude/sections.json) · [문서 모듈](../../tests/doc/prelude/med/doc_pump.sal)

원문은 두 계약을 포함해 수락됐다. `rate`만 `f64[kg]`으로 바꾼 래퍼에서는 사후조건의 원문 **84:20**에 `E_UNIT`이 났다. 등록 해시를 통과하지 못하는 별도의 사전조건 대조 사본에서 매개변수 `r`만 `f64[kg]`으로 바꾸면 원문에 대응하는 **83:11**에 `E_UNIT`이 난다. 래퍼 필드의 잘못된 타입은 `wrapper` 4:11, 등록 모듈 상수의 잘못된 타입은 `linked` 4:24의 `E_TYPE`으로 구분된다. 등록하지 않은 원문은 **82:13**의 수신자 구문 진단을 유지한다. [원문과 음성 대조](../../tests/doc/test_compiler_examples.py)

`f03a237`의 감사와 대조하면 이 원문 한 건만 차단에서 수락으로 바뀌었다. 나머지 원문 97건과 안내서 31건의 검사 레코드는 동일하다. 새 원문 집계는 통과 59, 기대 진단 일치 4, 차단 28, 불일치 0, 유보 7이며, 첫 진단이 `E_SYNTAX`인 원문은 15건에서 14건으로 줄었다. 안내서를 포함한 설계 문법은 129/129다. [문서 감사](../../tools/doccheck/README.md)

## 환자 기록 열람 감사의 문서 타입 검사

§5.6 238–244행은 원문 SHA-256 `2d1165620970b262c49ae930a3bd31771eb9a2fb186c0829549e61e03a78333a`로 고정했다. 래퍼가 `med.audit` 한정자와 `Event`, `Action`, `Purpose`를 가져오고 `user`, `session`, `p`를 매개변수로 제공한다. `user.id()`와 `session.peer_addr()`의 반환형은 내부 표현이 없는 별개 명목 타입이며 `p.id`는 실제 내장 보호 타입 `PatientId`다. 문맥은 원문에 쓰이는 이벤트 변형과 `record(Event) -> Result<void>` 서명만 제공한다. 사용자 ID나 주소의 표현, 감사 전송과 저장은 이 검사의 범위 밖이다. [§5.6 원문](../05-network-hl7.ko.md#56-감사-로그) · [등록 문맥](../../tests/doc/prelude/sections.json) · [문서 모듈](../../tests/doc/prelude/med/doc_audit_access.sal)

등록 문맥에서 원문 전체가 통과했다. 문맥의 필드 타입을 하나씩 바꾼 대조에서 `who`는 원문 **239:19**, `from`은 **240:22**, `action`은 **242:14**, `purpose`는 **243:14**에 `E_TYPE`을 냈다. `patient`의 기대 타입을 사용자 ID로 바꾸면 보호 환자 ID를 넘기는 **241:19**에 `E_PHI`가 난다. `record`를 `void`나 다른 오류 타입의 `Result`로 바꾸면 **244:3**의 `?`에서 `E_TYPE`이 난다. 등록 없는 원문은 **238:1**의 `audit::record`에 `E_NAME`을 유지한다. [원문과 음성 대조](../../tests/doc/test_compiler_examples.py)

`b516ea3`의 감사와 대조하면 129개 중 이 레코드 한 건만 차단에서 수락으로 바뀌었다. 원문 98건 중 통과 60, 기대 진단 일치 4, 차단 27, 불일치 0, 유보 7이다. 첫 진단이 `E_SYNTAX`인 원문은 14건으로 유지됐고, 안내서를 포함한 설계 문법은 129/129다. [문서 감사](../../tools/doccheck/README.md)

## 단일 타입 인자를 받는 명목 구조체

모듈 수준의 `struct Box<T> { value: T; }`는 `Box<i32>`, `Box<String>`처럼 구체화한다. 필드 타입의 비매개변수 이름은 구조체를 선언한 모듈에서, 호출부의 타입 인자는 호출부의 범위에서 해석한다. 구조체 선언과 구체 타입 인자가 모두 같을 때 같은 인스턴스를 쓴다. 재수출 별칭은 선언을 보존한다. `struct State<T>;`처럼 필드에 나타나지 않는 상태 인자도 구별한다. 타입 인자와 공개 필드에는 일반 가시성 검사를 적용한다. [구현과 회귀](../../tests/prototype/test_cli.py)

`Box::<T> { … }` 리터럴, 같은 타입의 갱신, 함수 인자·반환, 공유 대여와 `Result<Box<T>>`를 세 실행기에서 대조했다. 이미 평가한 소유 필드는 `?`와 패닉 경로에서도 기존 순서로 정리된다. 타입 매개변수는 모듈의 구조체에 하나를 쓸 수 있으며 다중 인자, 제네릭 열거형, 제네릭 구조체 자신의 메서드와 소멸자는 후속 범위다.

§6.4의 원문 141–147행은 그대로다. 등록 문맥 없이 확인한 첫 진단은 **141:14** `ds`의 `E_NAME`이다. 원문이 요구하는 `Dataset<Pseudonymized>`의 정체성을 표현할 수 있게 됐으며, `deidentify` 수신자와 프로파일 체인의 문서 서명은 별도 단계에서 검사한다. `e3ebca6` 대비 원문 분류(60/4/27/0/7)와 첫 진단이 구문 오류인 14건은 유지됐다. §2.6의 `Map<AccessionNo, Order>` 보조 진단은 **192:25 → 192:39**로 이동했고, §3.6의 `Code<T>` 표기 뒤에는 **135:34**, **136:35**의 매크로와 **137:23**의 숫자 타입 인자 구문 진단이 남았다. 해당 블록의 첫 진단은 그대로다. 안내서를 포함한 설계 문법은 129/129다. [§6.4 원문](../06-pacs-3d.ko.md#64-비식별화) · [문서 감사](../../tools/doccheck/README.md)

## 제네릭 수신자와 비식별화 타입 상태

제네릭 구조체의 동기 메서드는 `&self`, `&mut self`, `self`를 지원한다. 수신자가 가진 구체 타입 인자를 매개변수·반환형·기본식과 본문에 적용한다. 한 번도 특수화하지 않은 메서드는 명시적 타입 인자 메서드와 같은 시험 특수화로 정의 지점에서 검사한다. 가져오기의 별칭과 재수출은 원래 선언에 연결된다. AST·MIR·네이티브에서 소유 `String` 전달, 배타 수신자의 소유 필드 교체, 값 수신자의 이동과 정리를 확인했다. 직접 프롬프트의 특수화 호출은 기존 경계를 따르며, 로드한 모듈의 래퍼는 AST 및 네이티브 REPL에서 실행했다. 제네릭 구조체와 메서드에 별도 타입 인자를 함께 쓰는 경우, 비동기 수신자, 연관 함수와 소멸자는 후속 범위다. [실행과 거부 대조](../../tests/prototype/test_cli.py)

§6.4 141–147행은 원문 SHA-256 `8fffd3c95b9be402fc73d989601a9821fc3d6d0c5f377cada743c3019313e281`로 고정했다. 문서 전용 `med.doc_deid`는 원본 수신자의 상태 이름을 `Original`로 정하고, `Dataset<Original>` 및 `UidMap`을 래퍼 입력으로 받는다. 세 옵션을 선언하고, `Profile::Basic`은 명목 열거형 변형으로 검사한다. 세 `.with` 호출은 같은 문서 모듈에서 선택해 가져온 `with(Profile, DeidOption) -> Profile`을 기존 문서 전용 확장 규칙으로 확인한다. `deidentify(&self, Profile, &UidMap) -> Result<Dataset<Pseudonymized>>`는 구조체의 일반 제네릭 수신자 메서드다. 문서 서명은 키를 보관한 사례의 타입 관계를 설명하며 UID 처리, 키 파기와 픽셀 처리는 범위 밖이다. [§6.4 원문](../06-pacs-3d.ko.md#64-비식별화) · [등록 문맥](../../tests/doc/prelude/sections.json) · [문서 모듈](../../tests/doc/prelude/med/doc_deid.sal)

원문 전체가 통과했다. 확장을 가져오지 않으면 **143:10**, `CleanPixelData` 선언을 빼면 **144:15**에 `E_NAME`이 난다. `with`의 옵션 타입을 바꾸면 **143:15**, `UidMap` 자리를 다른 대여 타입으로 바꾸면 **146:5**, `Result`를 빼거나 오류 타입을 바꾸면 **147:2**의 `?`에서 `E_TYPE`이 난다. 원문 뒤에 타입 주석을 붙인 별도 사본의 148행은 `Dataset<Pseudonymized>`만 수락했다. `Dataset<Original>`, `Dataset<Anonymized>`와 이름만 같은 지역 가명 상태는 `E_TYPE`으로 거부했다. 등록 없는 원문은 **141:14**의 `ds`에서 `E_NAME`을 유지한다. [원문 및 타입 대조](../../tests/doc/test_compiler_examples.py)

`9c0e7cc`의 감사와 대조하면 129개 검사 레코드 중 §6.4 원문 한 건만 차단에서 수락으로 바뀌었다. 원문 98건 중 통과 61, 기대 진단 일치 4, 차단 26, 불일치 0, 유보 7이다. 원문 첫 진단이 `E_SYNTAX`인 14건은 유지됐으며, 안내서를 포함한 설계 문법은 129/129다. [문서 감사](../../tools/doccheck/README.md)

## TLS 리스너의 문서 타입 검사

§5.1의 37–47행은 원문 SHA-256 `9de8b42e3d8cf7280e99d9b4740d1a96bff74813d0656c76bdaa3e80d9597d3a`로 고정했다. 등록된 `std.net`과 공개 자식 `std.net.tls`가 설정 빌더, 이름 있는 `ca: str` 인자를 받는 `ClientAuth::Required`, `bind`의 `tls` 인자와 `Result` 반환을 설명한다. `read_timeout`의 `f64[s]`와 `max_connections`의 `i32`는 원문 호출을 검사하기 위해 정한 타입이다. 이 문맥에는 TLS 전송, 인증서 읽기, 지속 시간이나 연결 수의 제품 정책이 포함되지 않는다. [§5.1 원문](../05-network-hl7.ko.md#51-network-보안이-기본값) · [등록 문맥](../../tests/doc/prelude/sections.json) · [리스너 선언](../../tests/doc/prelude/std/doc_tls_listener.sal) · [TLS 설정 선언](../../tests/doc/prelude/std/net/tls.sal)

문서 모드에서만 등록된 `std.net`의 공개 구조체 `TcpListener`를 같은 이름으로 직접 선택할 수 있다. 명목 타입의 한정 경로와 가져오기 별칭은 같은 선언에 연결된다. 일반 모드의 이름 예약, 명시 선택이 없는 내장 `TcpListener`, `tcp::*`의 라이브 핸들은 기존 의미를 유지한다. 두 타입의 상호 대입은 `E_TYPE`이다. `&mut TcpListener`로 적는 라이브 자원 매개변수와 명목 타입의 `&mut self`도 따로 검사했다. [예약·대입 대조](../../tests/doc/test_compiler_examples.py)

자식 모듈을 등록하고 공개 표지만 빼면 원문 **37:17**에 `E_MODULE_PRIVATE`가 난다. 자식의 등록을 빼면 상위 모듈의 import가 연결 위치 **2:8**에서 `E_MODULE_UNSUPPORTED`가 된다. 문서 서명 대조에서 `ca`는 **42:48**, `tls`는 **45:55**, 연결 수는 **47:22**에 `E_TYPE`을 냈다. 시간 대신 질량 단위를 요구하면 **46:19**에 `E_UNIT`이 난다. 빌더 또는 `bind`의 `Result`를 없애면 각 `?`에 `E_TYPE`이 난다. 미등록 원문의 첫 진단은 **37:8** `E_MODULE_UNSUPPORTED`다. [원문과 음성 대조](../../tests/doc/test_compiler_examples.py)

`86017b3`의 감사와 대조하면 등록에 따라 원문 검사 입력의 바이트는 같고 §5.1 레코드 한 건만 차단에서 수락으로 바뀌었다. 원문 98건 중 통과 62, 기대 진단 일치 4, 차단 25, 불일치 0, 유보 7이다. 원문 첫 `E_SYNTAX`는 14건이며 안내서를 포함한 설계 문법은 129/129다. [문서 감사](../../tools/doccheck/README.md)

## 손실 없는 i32 단위 환산

`i32[ms]`와 `i32[s]`는 무단위 `i32`와 구별된다. 정수 수량의 기대 타입이 있는 자리에서는 `1500[ms]`를 정확한 정수 리터럴로 읽는다. 기대 타입이 없으면 기존 `f64` 수량으로 읽는다. 같은 단위의 비교와 비율 단위의 덧셈·뺄셈은 단위를 보존한다. 무단위 정수에 단위를 부여하거나 같은 단위의 `f64`로 넓히려면 명시 `as`가 필요하다. 첨자와 범위의 경계에는 기존 무단위 정수를 요구한다. [§2.3 환산 규칙](../02-syntax.ko.md#23-바인딩과-기본-타입) · [타입과 실행 회귀](../../tests/prototype/test_cli.py)

환산을 검사할 때 UCUM 원자의 소인수 지수와 원점 유리수를 사용한다. 차원과 원점이 같고 기약 배율의 분모가 1인 경우만 `as`로 곱한다. 값에 나머지가 없는 때도 분모가 남으면 거부한다. 상수식의 넘침은 컴파일 시점에 `E_TYPE`, 동적 값의 넘침은 환산 위치의 `E_RUNTIME`이다. 양·음·0과 i32 양 끝의 항등 환산, 최대·최소 근처의 곱셈, 매우 큰 배율의 0을 AST·MIR·네이티브에서 대조했다. `checked_convert`, `round_convert`, 다른 정수 폭과 정수 수량의 곱셈·나눗셈은 후속 범위다. [정확한 2^31 경계 시험](../../tests/unit/frontend.cpp)

동결 HZ-P0-12 원본은 **3:30**의 구문 오류 대신 **5:13**의 `E_UNIT`으로 거부한다. `python3 -IB tools/verify.py --hazard HZ-P0-12`가 해당 사례를 통과했다. 기본 검수 51/51, 위해 소스 문법 10/10이며 통제 23건 중 실행 확인 12건, 설계 연결 11건이다. `1950e27` 대비 문서 98건의 분류와 첫 진단 위치는 유지됐다. 원문 집계는 62/4/25/0/7이고 안내서를 포함한 설계 문법은 129/129다. 지원 타입을 더한 진단 문구 두 건만 바뀌었으며 기존 `f64` 환산 398건은 독립 오라클과 일치했다. [검수 대장](../../spec/p0-hazards.ko.md#검증-id-읽기) · [오라클 재현](m1-unit-oracle.md)

## 단위 지수와 BMI

등록 원자의 접미사 지수는 십진수이며 `+`나 `-`를 붙일 수 있다. 원자와 지수 사이 공백은 허용하며 지수의 부호와 숫자는 붙여 쓴다. `kg/m2`는 `kg/m/m`, `/s-2`는 `s.s`, `m0`은 `1`과 같다. `mcg2`는 `ug.ug`로 정규화하고 `cc2`에는 여전히 `E_UNIT`과 `mL` 안내가 난다. `[degR]2`와 `mm[Hg]2`에는 대괄호까지 포함한 원자 전체의 지수를 적용한다. `Cel`과 `[degF]`는 단독 지수 1만 받아 원점을 유지한다. 중립 인자 `1`은 그대로 허용하고 다른 수치 배율 인자, 캐럿 표기, 괄호와 인접 원자의 암묵 곱셈은 거부한다. [단위 문법](../../spec/grammar.ebnf#L117) · [경계 시험](../../tests/unit/frontend.cpp)

지수 토큰과 원자별 누적 지수는 각각 ±64까지다. 공백과 주석을 정리해 단위 검사기에 전달한 문자열의 256바이트 한계와 64인자 한계도 유지한다. 출력은 기존 반복 표기를 유지하며 그대로 다시 읽을 수 없을 때만 `1/m64`, `mm[Hg]64`처럼 지수를 붙인다. 포매터는 소스의 철자를 유지한다. `i32[cm2]`의 양·음 3 제곱센티미터를 `i32[mm2]`로 환산하면 세 실행기에서 각각 `300 mm.mm`, `-300 mm.mm`를 얻는다. 반대 방향의 `as`는 나머지가 생길 수 있어 거부한다. [세 실행기와 포매터 대조](../../tests/prototype/test_cli.py)

§2.4의 BMI 함수 **114–116행**을 그대로 옮겨 `bmi(80[kg], 2[m])`를 실행했다. 원문 반환형은 `f64[kg/m2]`이고 AST·MIR·네이티브의 출력은 `20 kg/m/m`이다. 전체 블록은 **130:11** `constexpr fn`의 `E_SYNTAX`를 유지했다. `e5452fc`와 대조한 원문 분류·진단은 그대로이며, 안내서를 포함한 설계 문법은 129/129다. [§2.4 원문](../02-syntax.ko.md#24-함수) · [원문 재현 시험](../../tests/doc/test_compiler_examples.py)

## 상수 함수

모듈의 `const` 초기식에서 `constexpr fn` 호출을 검사할 때 실제 인자를 소스 순서로 평가하고 위치·이름 인자를 검사된 매개변수에 연결한다. 호출한 함수는 선언 위치의 모듈 이름으로 본문을 해석한다. 기존 상수 평가기가 타입 검사된 스칼라 본문을 읽어 값을 계산한다. 선택 import와 재수출 별칭은 원래 선언을 가리킨다. 호출 결과로 초기화한 상수는 AST·MIR·네이티브에서 동일한 값을 내며, 일반 함수 본문에서 같은 함수를 동적 인자로 호출할 수도 있다. 모듈의 상수 함수 본문이 바뀌면 리로드를 거부한다.

시제품은 동기 스칼라 매개변수와 결과, 불변 `let`, 블록·조건 분기·반환, 직접 상수 참조, 스칼라 연산과 비교, 기존 규칙의 `i32[단위]` 캐스트를 지원한다. 지역에서도 `constexpr fn`을 선언하며 기존 `u8`·`u16`·`u32` 및 `i32[단위]` 지역 `const`의 초기식에서 호출할 수 있다. 부호 있는 32비트 계산의 오버플로와 0 나눗셈은 상수 호출에서는 연산의 소스 위치에 `E_TYPE`으로 보고하고, 런타임에서는 그 위치에 기존 `E_RUNTIME`을 보고한다. 조건 분기와 논리 연산은 선택한 경로만 계산한다. 체커는 모든 분기에서 순수성을 검사하며 일반 함수나 효과 호출, 가변 지역 변수, 계약과 기본 인자, 구조체·배열 계산을 거부한다. 순환 호출과 64함수를 초과하는 호출 경로를 거부하고 각 상수 평가를 식 100,000개로 제한한다.

[§2.4 원문 130행](../02-syntax.ko.md#24-함수)의 `constexpr fn crc_table() -> [u32; 256] { ... }`는 행의 바이트를 그대로 두고 `check --library --doc-omissions --stdin docs/02-syntax.md`에서 반환 배열 서명을 검사했다. 일반 검사에서는 130행 42열 `E_SYNTAX`로 생략 표지를 거부하며, 문서 모드에서 상수 호출을 덧붙인 대조는 131행 17열 `E_TYPE`(생략된 상수 함수 본문에 컴파일 시 값이 없음)을 낸다. 이 검사는 원문 서명에 대한 것으로, 실제 CRC 계산 또는 컴파일 시 배열 결과의 근거는 없다.

`e804739`와 전체 원문 감사를 대조하면 §2.4의 첫 진단이 130행 11열 `E_SYNTAX`에서 119행 50열 `E_TYPE`(지원하지 않는 `Duration`)으로 이동했다. 다른 컴파일러 검사 레코드 128개는 동일하다. 설계 문법은 129/129이며 원문 98건의 일반 통과 62, 지정 진단 일치 4, 차단 25, 진단 불일치 0, 유보 7은 유지된다. 첫 진단이 `E_SYNTAX`인 원문은 14건에서 13건으로 줄었다. 재실행은 `python3 -IB -m unittest discover -s tests/prototype -p test_cli.py -k constexpr`와 `python3 -IB -m unittest discover -s tests/doc -p test_compiler_examples.py -k constexpr`를 사용한다.

## 64비트 정수 수량

`i64[단위]`는 단위가 타입의 일부인 부호 있는 64비트 값이다. 이 타입을 기대하는 자리에 정수 단위 리터럴을 쓰면 표기의 단위를 보존한다. `ns`는 `s`의 10⁻⁹ 배다. 예를 들어 `let elapsed: i64[s] = 2[s];`의 `elapsed as i64[ns]`는 `2000000000 ns`를 낸다. 소수 리터럴의 암시적 전달, 수량의 암시적 단위 제거, 정수 폭을 바꾸는 수량 변환은 거부한다. `i64` 수량은 동일 단위 비교를 지원하며 `i64` 산술과 네이티브 REPL의 `i64` 값 제한은 유지한다.

명시적 `as`는 차원과 원점이 같은 단위 간의 정확한 양의 정수 배율을 적용한다. `ns`에서 `s`로 바꾸는 등 분모가 남는 비율은 현재 값과 무관하게 거부한다. 값은 binary64를 거치지 않는다. AST와 MIR은 곱하기 전 부호별 허용 범위를 검사하며 네이티브는 정수 `i128` 곱의 결과가 `i64`로 표현되는지 검사한다. 배율이 2⁶³이면 −1은 최솟값으로 환산된다. 그보다 큰 배율에는 0만 통과한다. 상수 초기식·리터럴에서 넘치는 환산은 `E_TYPE`, 런타임 값에서는 환산 위치의 `E_RUNTIME`을 보고한다.

`python3 -IB -m unittest discover -s tests/prototype -p test_cli.py -k i64_quantity`는 세 실행기의 2⁵³+1·양 끝·정확한 초·밀리초 환산, 합성 단위 배율, 상수/동적 오버플로와 타입 경계를 검사한다. §2.4 원문은 그대로이며, 첫 진단은 119행 50열의 `E_TYPE`(`Duration`)이다. `Duration` 별칭의 리터럴 문맥과 실수 반올림, 문서의 `Conn`은 다음 단계에서 연결한다. `5a01d5a`와 비교한 원문 98건과 사용자 안내 예제 31건의 컴파일러 검사 레코드는 그대로이며 설계 문법 129/129를 유지한다.

## Duration 기본값과 초 변환

`Duration`과 `i64[ns]`는 인자·반환·상수와 합성 타입 안에서 같은 정규 타입이다. 이 타입을 기대하는 자리에는 `30[s]`와 `500[ms]` 같은 정수 리터럴을 값 손실 없이 넣을 수 있다. 리터럴의 단위는 같은 시간 차원과 정수 배율 규칙을 만족해야 한다. 이미 다른 단위로 타입이 정해진 값은 명시적으로 환산해야 한다. `0.5[s]` 같은 실수값을 암묵적으로 넣거나 단위를 생략할 수 없다.

`Duration::from_secs_f64(0.5, round: Nearest)`는 런타임에 `500000000 ns`를 낸다. 시제품은 단위 없는 binary64 초의 정확한 값에 10⁹을 곱한 뒤 가장 가까운 나노초로 한 번 반올림한다. 동점이면 0에서 먼 쪽을 택한다. `Nearest`는 명시하는 유일한 반올림 모드다. NaN·무한과 부호 있는 64비트 범위를 넘는 결과는 호출 위치의 `E_RUNTIME`으로 보고한다. 해당 생성자는 런타임에 평가하며 상수 초기식에서는 거부한다. [§2.4 함수](../02-syntax.ko.md#24-함수)

§8.6에 따라 `Conn`의 문서용 명목 선언만 [검사 문맥](../../tests/doc/prelude/sections.json)에 등록했다. 114–130행의 원문 바이트를 보존한 전체 검사에서 `connect`의 시그니처와 `30[s]` 기본값, 120행의 이름 인자와 결과 전파, `dilute`의 사전·사후조건 및 `crc_table`의 배열 반환 서명이 모두 타입 검사를 통과한다. 등록을 빼면 원문 119행 71열의 `Conn`에 `E_TYPE`이 난다. `connect`와 `crc_table`의 본문은 원문에서 생략되어 있다. 세 엔진의 실행 증거는 실제 본문을 가진 별도 시간 환산·인자 대조와 BMI에 해당한다.

`222ae08`과 비교한 원문 감사의 변경은 이 블록 한 건이다. 다른 컴파일러 기록 128개와 설계 문법 129/129는 동일하다. 원문 98건은 일반 통과 63, 지정 진단 일치 4, 차단 24, 불일치 0, 유보 7이다. 첫 진단이 `E_SYNTAX`인 원문은 13건을 유지한다. 재실행은 `python3 -IB -m unittest discover -s tests/prototype -p test_cli.py -k duration` 및 `python3 -IB -m unittest discover -s tests/doc -p test_compiler_examples.py -k bmi`를 사용한다.

## 정수 기반 명목 범위 타입

`type HeartRate = u16 in 0..=350;`은 기반 정수와 같은 값 표현을 쓰는 복사 가능한 명목 타입이다. 시제품의 범위 선언은 단위 없는 `u8`·`u16`·`u32`·`i32`·`i64`와 각 타입의 범위 안에 있는 정수 리터럴 경계를 지원한다. 하한은 포함되며 `..`는 상한을 제외하고 `..=`는 포함한다. 다른 선언의 범위 타입이나 원시 정수로 대입·캐스트해 검사를 우회할 수 없다. 모듈에서 선택하거나 재수출한 이름은 같은 선언을 가리킨다. 모듈 범위 정의의 변경은 리로드에서 거부한다.

값을 만들 때 위치 인자 하나를 받는 `new`와 `of`를 쓴다. `new(raw)`는 기반 타입의 인자를 한 번 읽은 뒤 범위 안의 값에 `Ok`, 밖에 `Err(Error::OutOfRange(file, line, column))`를 돌려준다. 오류 값의 세 `i64`는 검사 호출의 소스 파일 번호, 행, 열이다. `of`는 상수식의 값을 컴파일 시 확인하고 범위가 어긋나면 인자 위치에 `E_TYPE`을 낸다. 같은 명목 타입 값의 `==`와 `!=`를 지원한다. AST REPL은 범위 검사를 지원하고 네이티브 REPL의 직접 범위 값 표현은 아직 지원하지 않는다. 실수 기반 범위와 역직렬화, 코드 체계는 후속 범위다.

[§3.6](../03-safety.ko.md#36-범위-타입과-코드-체계-타입)의 129·132·133행을 원래 좌표에 놓고 `raw: u16` 합성 입력으로 실행했다. AST·MIR·네이티브에서 300은 상수와 같고 350은 상수와 다르지만 유효하며, 351은 원문 132행 10열의 `Error::OutOfRange`로 전파된다. 전체 원문에는 130행 18열의 `f32`와 135행부터의 코드 체계 관련 구문 오류가 남는다. `87310f3`과 비교한 감사에서 §3.6 한 레코드의 첫 진단만 129행 1열에서 130행 18열로 이동했고 나머지 128개 레코드와 원문 집계 63/4/24/0/7, 설계 문법 129/129는 동일했다.

[HZ-P0-11](../../spec/p0-hazards.md)은 `python3 -IB tools/verify.py --hazard HZ-P0-11`로 실행한다. 동적 범위 대조와 반열린 구간 상수 거부 2/2, 전체 기본 검수 53/53, 위해 문법 12/12를 통과했다. 위해 행 23건 가운데 13건은 실행 검수를 통과했고 10건은 설계 연결 상태다.

## binary32와 단위

`f32`를 기대하는 모듈 상수, 바인딩, 인자·반환 등의 숫자 리터럴은 원문에서 IEEE binary32로 바로 반올림한다. 중간에 binary64 값을 만들지 않는다. 문맥이 없는 숫자나 기존 `f64`의 경로는 유지한다. `f32[%]`, `f32[1]`, 무단위 `f32`는 서로 다른 타입이다. 같은 단위의 `f32`와 `f64`도 암시적으로 섞을 수 없다. `as`로 동일 단위의 `f32`를 `f64`로 정확히 확장할 수 있으며, 변수나 다른 계산의 `f64` 결과를 `f32`로 줄이거나 서로 다른 `f32` 단위로 환산하는 경로는 지원하지 않는다.

같은 폭과 단위를 비교하고 binary32로 사칙 연산한다. 비율 단위의 곱과 나눗셈에는 기존 단위 조합 규칙을 적용한다. `16_777_216 + 1`을 `f32`로 계산한 결과는 `16_777_216`이다. 비정규 값과 부호 있는 0을 보존하며, 화면에서는 양·음의 0을 모두 `0`으로 표시한다. 상수의 비유한 결과와 0 나눗셈은 `E_TYPE`, 같은 런타임 오류는 `E_RUNTIME`이다. AST·MIR·네이티브의 값 저장과 연산에 binary32를 사용한다. 네이티브 REPL의 직접 `f32` 값은 이번 검증 범위 밖이다.

[§3.6 원문](../03-safety.ko.md#36-범위-타입과-코드-체계-타입)의 전체 검사에서는 파서가 `f32[%]`를 읽어 첫 진단이 130행 18열에서 135행 34열 `E_SYNTAX`(`loinc!`의 `!`)로 이동했다. 당시 원래 좌표를 유지한 130행 단독 검사는 130행 18열 `E_TYPE`을 냈고 범위 타입은 단위 없는 정수 기저를 요구했다. `SpO2` 범위와 생성자, 코드 체계 구현은 당시 별도로 남아 있었다. `1c77c73`과 비교한 감사의 다른 128개 레코드, 원문 집계 63/4/24/0/7 및 설계 문법 129/129는 동일하다. 리터럴·런타임 대조는 `python3 -IB -m unittest discover -s tests/prototype -p test_cli.py -k binary32`로 실행한다.

## binary32 기반 명목 범위 타입

`type SpO2 = f32[%] in 0.0..=100.0;`의 비어 있지 않은 구간을 결정할 때 두 경계를 원문에서 binary32로 직접 읽는다. 단위가 없는 경계 리터럴은 기반 타입의 단위를 따르고, 단위를 쓰면 기반 단위와 일치해야 한다. 반올림된 두 경계가 같으면 포함 구간만 일점 범위가 된다. 반올림 결과를 포함해 비유한 경계와 빈 구간은 거부한다.

호출 인자는 기반 타입과 단위가 일치해야 한다. `new`는 인자를 한 번 평가하고 반올림된 값으로 하한과 포함·제외 상한을 비교한다. `of`도 같은 판정을 컴파일할 때 수행한다. 명목 타입은 복사 가능하며 다른 명목 타입이나 기반 실수와 바꿔 쓸 수 없다. 정수·binary32 모두 인자의 `return`이나 `?`로 먼저 나가면 범위 검사를 건너뛴다. 전파된 오류의 위치와 소유 지역값의 한 번 해제를 세 실행기에서 확인했다. `Error::OutOfRange`의 세 `i64`에는 `new`를 호출한 파일 번호, 행, 열이 들어간다. 양·음의 0, 최소 비정규 값, 100 바로 위의 중간점과 그보다 큰 소수, 명시적으로 단위를 붙인 `f32::NAN as f32[%]`를 대조했다. NaN의 `new`는 `Err`, `of`는 `E_TYPE`이다. ±무한을 만드는 리터럴이나 산술은 인자 평가 중 기존 `E_RUNTIME` 경로에서 멈춘다. 두 경계가 유한하며 순서 비교를 사용하므로 생성자에서도 비유한 값을 성공으로 돌려주지 않는다.

[§3.6 원문](../03-safety.ko.md#36-범위-타입과-코드-체계-타입)의 129·130·132·133행을 원래 좌표에 두었다. 세 실행기에서 정수 `HeartRate`와 함께 원문 `SpO2`의 100 성공과 NaN 거부를 확인했다. 당시 원문 전체의 첫 구문 차단은 135행 34열 `loinc!`의 `!`였다. `37920fe`와 비교한 전체 컴파일러 감사 129개 레코드와 설계 문법 129/129, 원문 분류 63/4/24/0/7은 동일하다. 코드 체계, `f64` 기반 범위와 역직렬화는 후속 범위다.

`python3 -IB tools/verify.py --hazard HZ-P0-11`에서 정수와 binary32의 네 사례를 통과했다. 기본 검수는 55/55, 위해 소스 문법은 14/14이며, 위해 23건 중 실행 확인 13건과 설계 연결 10건은 그대로다. [범위 시험](../../spec/p0-hazards.ko.md#검증-id-읽기)

## LOINC 리터럴과 명목 코드

숫자 LOINC 리터럴 `loinc!("2345-7")`는 ASCII 숫자 본체와 하이픈, 한 자리 체크 숫자를 검사한다. 본체의 오른쪽부터 한 자리씩 건너뛰며 두 배로 만든 값의 각 숫자와 나머지 자리를 더해, 체크 숫자를 포함한 합이 10의 배수인지 확인한다. 형식과 체크 숫자 오류는 문자열 리터럴 위치에 `E_TYPE`을 내며 진단에 문자열 값을 넣지 않는다. 특정 릴리스의 등재는 별도로 확인해야 한다. Regenstrief가 기록한 역사적 코드는 체크 숫자가 불일치해도 용어집에 등재된 사례다. 문자로 시작하는 식별자, 다른 코드 체계와 일반 매크로는 이번 검사의 범위 밖이다. [Regenstrief의 Mod 10 규칙](https://loinc.org/kb/users-guide/calculating-mod-10-check-digits) · [역사적 예외](https://loinc.org/kb/users-guide/calculating-mod-10-check-digits/terms-with-invalid-check-digits)

값은 문자열 리터럴을 해석한 뒤의 코드 철자(선행 0 포함)를 보존한다. `Code<Loinc>`는 일반 문자열이나 가져온 동명 명목 타입과 구별되며, 값을 복사하고 동등성을 비교하거나 함수 인자·반환 및 모듈 상수에 쓸 수 있다. AST·MIR·네이티브에서 `2345-7`과 공식 계산 예시 `12345-5`의 출력과 서로 다른 값을 확인했다. 원문 **§2.11 316행**, **§3.6 135행**, **§5.3 202행**을 각각 그대로 두고 세 실행기에서 `2345-7`을 출력했다. §5.3의 축소 입력에는 `Code<Loinc>`를 받는 합성 `.param` 메서드만 제공했다. [일반 실행 시험](../../tests/prototype/test_cli.py) · [원문 위치 시험](../../tests/doc/test_compiler_examples.py)

`1147ccd`와 대조한 전체 감사에서 §3.6의 첫 진단은 **135:34**의 `loinc!`에서 **136:35** `snomed!`의 `E_SYNTAX`로 이동했다. §5.3에서는 **202:25**의 `loinc!` 구문 오류가 없어지고 **197:12** `Client::connect`의 `E_NAME`이 처음이다. §2.11 전체 블록의 첫 진단은 **312:1** 속성의 `E_SYNTAX`로 그대로다. 나머지 127개 컴파일러 검사 레코드와 원문 분류 63/4/24/0/7은 같으며, 첫 진단이 구문인 원문은 13건에서 12건으로 줄었다. 설계 문법은 129/129다. [문서 감사](../../tools/doccheck/README.md)

## SNOMED CT 개념 리터럴

`snomed!("22298006")`는 전체 문자열이 선행 0 없는 ASCII 숫자 6–18자리인지 검사한다. 오른쪽 세 자리 중 처음 두 자리는 개념 partition `00`(국제) 또는 `10`(확장)이어야 한다. 확장 식별자에는 비어 있지 않은 항목 식별자와 ASCII 숫자 7자리의 네임스페이스가 필요하다. 네임스페이스 내부의 0 패딩은 허용한다. 마지막 숫자를 포함해 오른쪽부터 Verhoeff 검사를 수행한다. 검사에 실패하면 문자열 리터럴 위치에 `E_TYPE`을 내며 진단에 값 전문을 넣지 않는다. 네임스페이스 배정과 릴리스 등재·활성은 정적 형식 검사의 범위 밖이다. [SCTID 제약](https://docs.snomed.org/snomed-ct-specifications/snomed-ct-release-file-specification/snomed-ct-identifiers/6.3-sctid-constraints) · [Partition](https://docs.snomed.org/snomed-ct-specifications/snomed-ct-release-file-specification/snomed-ct-identifiers/6.5-partition-identifier) · [Namespace](https://docs.snomed.org/snomed-ct-specifications/snomed-ct-release-file-specification/snomed-ct-identifiers/6.6-namespace-identifier) · [Verhoeff 규칙](https://docs.snomed.org/snomed-ct-specifications/snomed-ct-release-file-specification/snomed-ct-identifiers/6.4-check-digit/6.4.2-check-digit-computation)

`Code<Snomed>`는 `Code<Loinc>`, 문자열 및 동명 사용자 명목 타입과 구별한다. 값은 18자리까지 그대로 저장되며 숫자 변환을 거치지 않는다. 국제 예제 `100005`, 확장 예제 `10989121108`, 18자리 예제 `999999990989121104`를 세 실행기에서 확인했다. 올바른 체크 숫자가 있더라도 설명·관계·표현 식별자는 거부한다. [공식 식별자 예제](https://docs.snomed.org/snomed-ct-specifications/snomed-ct-release-file-specification/snomed-ct-identifiers/6.8-example-snomed-ct-identifiers)

§3.6 원문 **136행**은 같은 위치에서 세 실행기 모두 `22298006`을 출력했다. KCD 선언을 제외한 축소 대조에서 원문 **139행**의 서명과 **140행**의 호출을 그대로 두면 **140:11**에 `E_TYPE`이 난다. 당시 전체 원문에서는 **137:23**의 숫자 타입 인자 `9`가 먼저 `E_SYNTAX`를 내므로 140행은 전체 감사에서 미관측이었다. `c858147` 대비 이 블록 외 128개 감사 레코드, 원문 분류 63/4/24/0/7과 최초 구문 진단 12건은 그대로다. 설계 문법은 129/129다. [원문](../03-safety.ko.md#36-범위-타입과-코드-체계-타입) · [실행기 및 원문 시험](../../tests/doc/test_compiler_examples.py)

## KCD 판 구분과 원문 타입 검사

`kcd!(문자열 리터럴, edition: 8)`과 `edition: 9`의 `Code<Kcd<8>>`와 `Code<Kcd<9>>`는 서로 다른 명목 타입이다. 판은 명시하며 십진 철자 `8` 또는 `9`를 사용한다. 통계청 본분류의 3–6단위 예시를 기준으로 ASCII 대문자 한 자와 숫자 두 자리, 선택적인 점과 숫자 1–3자리의 철자를 검사한다. 범위 표기, 기호를 붙인 표기, 신생물 형태분류는 이 형식의 범위 밖이다. 원문 `I21.9`와 예시 `H26`, `H26.0`, `H26.00`, `H26.000`의 점과 후행 0을 유지한다. 특정 판의 목록 등재나 판 간 대응은 개별 분류표를 사용한 별도 검증이다. [제8차 고시](https://mods.go.kr/board.es?act=view&bid=107&list_no=388059&mid=a10403040000) · [제9차 고시](https://mods.go.kr/boardDownload.es?bid=107&list_no=437419&seq=1) · [본분류 자릿수 예시](https://kostat.go.kr/boardDownload.es?bid=246&list_no=437418&seq=1#page=4)

§3.6 **137행**을 그대로 두고 AST, MIR, 네이티브에서 `I21.9`를 출력했다. 전체 **129–140행**에는 해시로 연결한 `raw: u16` 매개변수만 추가했다. 기존 문서 래퍼가 `?`에 필요한 `Result<void>`를 제공하고 139행의 생략된 함수는 문서 서명으로 검사한다. 원문에 표시한 **140:11**의 유일한 `E_TYPE`은 `Code<Loinc>` 인자와 `Code<Snomed>` 값의 불일치다. 문맥이 없으면 132행의 미선언 `raw`에서 `E_NAME`, `raw: i32`를 제공하면 그 줄에서 `E_TYPE`이다. [원문](../03-safety.ko.md#36-범위-타입과-코드-체계-타입) · [등록 문맥](../../tests/doc/prelude/sections.json) · [원문 대조 시험](../../tests/doc/test_compiler_examples.py)

`4e63c47`과 대조한 감사에서 §3.6은 **137:23** 구문 차단에서 **140:11** 지정 진단 일치로 이동했다. 원문 98건은 통과 63, 지정 진단 일치 5, 차단 23, 진단 불일치 0, 유보 7이다. 최초 진단이 구문 오류인 원문은 12건에서 11건으로 줄었다. 다른 컴파일러 레코드 128개는 같고 설계 문법은 안내서를 포함해 129/129다. [문서 감사](../../tools/doccheck/README.md)

## Association 소멸자의 문서 타입 검사

§2.5의 원문 **138–151행**에는 불투명 명목 타입 `TlsStream`, `PresentationContext`, `SocketAddr`, `AeTitle`을 연결했다. `Association`의 원문 필드·메서드와 소멸자는 그대로 두고 문서 서명 `fn abort_quietly(&self) -> void { ... }`만 구조체의 닫는 괄호 앞에 추가했다. 공유 수신자와 `void`는 원문의 소멸자 호출을 검사하는 문서 문맥이다. TLS, C-ECHO, A-RELEASE, A-ABORT의 실제 네트워크 동작과 생략된 본문은 이 검사의 범위 밖이다. [원문](../02-syntax.ko.md#25-구조체-소멸자-메서드) · [문서 문맥](../../tests/doc/prelude/sections.json)

원문의 바이트와 SHA-256을 고정하고 원문 밖의 합성 import·공유 메서드의 위치는 `wrapper`로 보고한다. 등록한 원문은 타입 검사를 통과한다. 문맥이 없으면 **139:11** `TlsStream`에서 `E_TYPE`, 메서드만 빼면 **150:27**에서 `E_NAME`, 공유 수신자를 `&mut self`로 바꾸면 **150:22**에서 `E_BORROW`가 난다. 세 음성 대조의 진단은 원문에 매핑된다. [원문 위치·대여 대조](../../tests/doc/test_compiler_examples.py)

`9aa943f` 대비 원문 98건은 일반 통과 64, 지정 진단 일치 5, 차단 22, 진단 불일치 0, 유보 7이다. 첫 진단이 구문 오류인 원문은 11건이며, §2.5 이외의 컴파일러 검사 레코드 128개는 같다. 안내서를 포함한 설계 문법은 129/129다. [문서 감사](../../tools/doccheck/README.md)

## 동기 소유 클로저의 식 본문과 호출 모드

동기 `move`는 식과 블록 본문을 받는다. 소유한 구조체·`Vec`를 캡처할 때 소유권을 클로저로 옮긴다. 본문이 캡처를 관찰하면 `Fn`, 필드나 배타 수신자 메서드로 변경하면 `FnMut`, 소유값을 소비하면 `FnOnce`가 된다. 원래 바인딩의 `let`과 `var`는 클로저에 옮긴 값을 바꿀 수 있는지 결정하지 않는다. `FnMut`는 새 클로저를 `var`로 받고 캡처가 호출 사이에 유지된다. 같은 가변 클로저를 호출 인자 안에서 다시 호출하거나 배타 예약 중 정지하는 경로는 거부한다. `FnOnce`는 인자 평가가 끝나 호출할 때 소유값을 넘긴다. 호출하지 않고 스코프를 벗어나거나 한 번 호출한 뒤 캡처와 전달된 인자의 소멸자가 각각 한 번만 실행되는지 세 실행기에서 검사했다.

결과 타입을 명시한 `move |…| -> T { … }`에서 조기 `return`을 사용할 수 있다. 원래 큐 이름 재사용과 `FnOnce`의 두 번째 호출은 `E_MOVE`다. 캡처 전체 재대입과 스칼라 복합 대입은 `E_TYPE`으로 거부하며, `Cell`과 `Arc`의 기존 캡처 경로를 유지한다. 제네릭 콜백 제약은 기존 `F: Fn`을 사용한다. [일반 실행과 정리 회귀](../../tests/prototype/test_cli.py)

[§2.9 원문](../02-syntax.ko.md#29-클로저와-파이프라인)의 **246행**을 같은 위치에 두고, 독립 예제로 만든 `Message`와 `Queue`에서 두 번 호출했다. 최초 큐는 `let`으로 준비하고 출력은 세 실행기에서 `3`, `8`이다. 이 클로저 구현판에서 전체 원문의 **246:35** 구문 오류가 사라졌으며 **250:5**의 파이프라인 `E_SYNTAX`가 첫 진단이었다. **256:5**의 파이프라인에도 당시 같은 코드가 남았다. `10e88df`와 대조하면 §2.9의 진단 위치가 바뀌고, §5.2 **136:21**의 인라인 클로저 `E_TYPE`은 같은 위치에서 지역 `let`과 `var`를 모두 안내한다. 나머지 127개 검사 레코드와 원문 분류 64/5/22/0/7, 첫 구문 진단 11건, 설계 문법 129/129는 같다. [원문 실행 대조](../../tests/doc/test_compiler_examples.py)

## 파이프 연산자와 직접 호출

`|>`는 왼쪽부터 묶이며 범위보다 약하고 대입보다 강하게 결합한다. 오른쪽의 마지막 후위 연산은 호출이어야 한다. `x |> f(a)`와 `x |> t.run(a)`는 각각 `f(x, a)`, `t.run(x, a)`의 인자 슬롯, 이름 해석, 효과·소유권 검사, 실행 순서를 사용한다. 옵셔널 수신자가 `None`이면 추가한 첫 인자도 평가하지 않는다. 호출 결과를 전파하려면 `(x |> f(a))?`로 묶는다. `task::timeout_at`의 첫 인자인 마감 시각과 `task::scope`의 한 인자인 인라인 `async |s| { … }` 본문도 파이프로 전달할 수 있다. 태스크 스코프 검사, 중단과 정리는 기존 직접 호출을 따른다. 문서 검사에서는 두 호출의 생략 블록도 같은 방식으로 검사한다. [설계 문법](../../spec/grammar.ebnf) · [검사·실행 회귀](../../tests/prototype/test_cli.py)

[§2.9 원문](../02-syntax.ko.md#29-클로저와-파이프라인)의 **249–252행** 바이트를 같은 좌표에 두고 합성 위치 배열 `[5[mm], 2[mm]]`를 정렬했다. 이름 있는 인자로 전달한 `0.1[mm]` 간격을 확인한 뒤 AST·MIR·네이티브 모두 `2 mm to 5 mm`를 출력했다. 전체 원문은 문법 검사를 지나 **245:15**의 미선언 `values`에서 `E_NAME`을 낸다. 원문 **255–258행**을 같은 좌표에서 별도로 검사하면 마지막 호출 `stream::sink`의 **258:8**에서 `E_NAME`을 낸다. 동시 스트림 API의 실행은 이 단계의 범위 밖이다. [원문 실행 대조](../../tests/doc/test_compiler_examples.py)

`5091165`와 대조한 129개 검사 레코드 중 §2.9 하나만 변했다. 원문 분류 64/5/22/0/7은 유지됐고, 첫 진단이 구문인 원문은 11건에서 10건으로 줄었다. 설계 문법은 129/129다. [문서 감사](../../tools/doccheck/README.md)


## f64 유한성 판정과 명시 특수값

시제품의 단위 없는 `f64`와 `f64` 수량에서 `is_finite()`는 수신자를 한 번 평가한다. 두 부호의 0, 최소 비정규 값과 최대 유한값을 포함해 유한값에는 참, NaN과 양·음의 무한에는 거짓이다. 음수라는 별도 조건은 원문의 비교식이 검사한다. `f64::INFINITY`는 양의 무한을 만들고 단항 `-`로 음의 무한을 만든다. 직접 쓴 `f64::NAN` 또는 `f64::INFINITY`와 그 단항 음수 표기에 `as f64[unit]`을 적용하면 수치 계산 없이 단위를 붙인다. 변수나 상수 이름을 거치는 부착, 기존 단위의 재변환, `as f64`, 일반 실수 리터럴과 산술은 기존 유한성 검사와 차원 규칙을 따른다. 직접 쓴 특수값의 단위 부착은 상수 초기식에서도 쓸 수 있다. `is_finite()` 호출은 현재 상수 평가 지원 범위 밖이다. [세 실행기와 진단 시험](../../tests/prototype/test_cli.py)

§7.3 **120·139·140행**과 주입 예제 **50·87·88행**의 바이트와 행 좌표를 각 축소 대조에 보존했다. 세 실행기에서 비유한 수량의 거부와 유한 수량의 사후조건을 확인했다. 축소 대조의 `is_err()`는 관측용 구조체의 불리언 필드를 읽는다. 예제의 `Result` 메서드, 주입량 계산, 임상 한계와 제품 위험 통제는 이 실행의 범위 밖이다. §7.3 전체 원문의 첫 진단은 여전히 **116:39**의 미선언 `RateError`에 대한 `E_TYPE`이다. 독립 주입 예제는 기존 문서 감사에서 유보이며, 일반 `check --library`의 첫 진단은 **9:1**의 모듈 속성 `E_SYNTAX`다. [§7.3 원문](../07-regulatory.ko.md#73-추적성) · [주입 예제](../../examples/infusion_rate.sal) · [축소 실행 시험](../../tests/doc/test_compiler_examples.py)

`0fcde27`과 비교해 설계 문법은 **129/129**, 컴파일러 감사의 129개 예제 레코드는 모두 동일하다. 원문 98건은 일반 통과 **64**, 지정 진단 일치 **5**, 차단 **22**, 불일치 **0**, 유보 **7**이다. 원문 최초 구문 진단은 **10건**이다. HZ-P0-08의 동결 시험 여섯 단언도 기존 소스에서 통과했다. [문서 감사 재현](../../tools/doccheck/README.md) · [위해 검수](../../spec/p0-hazards.md)

## DICOM 조회·전송 실습의 소스 추가

`examples/dicom/`에 Study Root 조회·전송 실습의 소스 9건(진입 파일 5건, 모듈 4건)을 더했다. 모두 설계 문법과 시제품 타입 검사를 통과한다. 설계 문법은 원문 107건과 안내서 43건을 합쳐 **150/150**이다. 원문 107건의 시제품 분류는 일반 통과 **73**, 지정 진단 일치 **5**, 차단 **22**, 불일치 **0**, 유보 **7**이다. 기존 98건의 분류와 차단 22건의 진단은 그대로이며, 늘어난 통과 9건이 새 소스다. 안내서 43건은 일반 통과 35건과 지정 진단 일치 8건이다. [문서 감사](../../tools/doccheck/README.md) · [실습 기록](dicom-network.ko.md#queryretrieve-루프백-실습)

## 직접 기다리는 비동기 공유 매개변수

§8.5의 1차 규칙("대여를 품은 퓨처는 만든 자리에서 곧바로 기다린다")을 수신자가 아닌 매개변수에 넓혔다. `async fn fetch(client: &Client, n: i32)`와 `async fn lookup(id: &PatientId)`를 선언할 수 있고, `fetch(&client, n).await`처럼 부른 자리에서 기다린다. 호출자는 공유 인자를 만든 때부터 호출이 반환·취소될 때까지 그 장소를 빌린다. 뒤 인자가 `.await`로 멈추는 동안에도 같은 장소나 겹치는 필드의 이동·변경은 `E_MOVE`다. 본문은 매개변수를 필드로 읽고, 다른 공유 매개변수에 이름만 써서 다시 빌려준다. 퓨처를 이름에 묶거나 반환하거나 `let _ =`로 버리거나 동기 `move` 클로저에서 만들면 `E_TYPE`이고, `s.spawn`으로 자식 태스크에 넘기면 인자 위치에서 `E_BORROW`다. 동기 호출의 공유 인자가 대기를 건너는 경우, `&Cell` 매개변수와 비동기 `&mut self`의 기존 거부는 그대로다. [§8.5 규칙](../08-roadmap.ko.md#85-p1a의-핵심-난제-대여-검사기) · [CLI 회귀](../../tests/prototype/test_cli.py)

AST·MIR·네이티브에서 다른 모듈의 `export async fn`, 이미 빌린 매개변수의 재전달, 구조체 필드의 대여, 뒤 인자의 대기를 대조했다. 피호출자의 대기 중 타임아웃과 뒤 인자의 대기 중 타임아웃 뒤에도 호출자가 값을 소유해 다시 쓰고, 인자 계산과 피호출자 본문에서 패닉하면 호출자와 피호출자의 소멸 순서가 같았다. AST REPL은 셀 사이에 소유자를 유지한다. 디버거는 매개변수를 `&Meter`에서 `Meter`로 바꾼 리로드와 살아 있는 호출의 본문 교체를 거부한다. 기존 시험 세 곳의 "비동기 함수의 공유 매개변수는 거부" 사례는 같은 위치에서 새 경계(보관한 퓨처의 `E_TYPE`, 빌린 매개변수 반환의 `E_BORROW`)를 확인하도록 바꿨다.

[§2.10 원문](../02-syntax.ko.md#210-비동기와-구조적-동시성)의 **282–283행**을 같은 좌표에 두고 원문에 없는 `PacsClient`·`Study`만 합성하면 문서 생략 모드에서 타입 검사를 통과한다. **284행**의 반복자 연쇄는 `Ok(studies)`로 바꿨다. 같은 문맥의 **287–290행**에서 **289행**은 표지대로 `E_BORROW`(`&ris`)다. **288행**은 대여보다 먼저 `fetch_priors`의 결과가 `void`가 아니라는 `E_TYPE`을 낸다. 시제품의 `spawn`은 값을 돌려주는 자식 태스크를 지원하지 않으므로, 이 표지는 그 기능이 생길 때까지 원문 전체에서 `wrong-code`가 될 수 있다. 전체 원문의 첫 진단은 **282:29** `E_BORROW`에서 같은 위치의 미선언 `PacsClient` `E_TYPE`으로 옮겨갔다. 영상 게이트웨이의 `async fn ingest(ctx: &Ctx, …)`와 `hold(var tx, job: &Job, …)` 등 11개 함수도 공유 참조 매개변수를 받는 이 형태지만 전체 원문은 **29:1** 모듈 속성에서 먼저 멈춘다. [원문 위치 대조](../../tests/doc/test_compiler_examples.py)

`b8fa5da`와 비교해 진단이 바뀐 원문은 §2.10 하나다. 원문 107건은 일반 통과 **73**, 지정 진단 일치 **5**, 차단 **22**, 불일치 **0**, 유보 **7**이고, 첫 진단이 구문 오류인 차단은 **10건**이다. 설계 문법은 안내서를 포함해 **156/156**이다.

차단 원문(작성 때 22건, 지금은 차단 20건과 진단 불일치 1건)의 첫 진단과 원인은 다음과 같다. (가)는 시제품에 구문·기능이 없는 경우, (나)는 아직 없는 표준·의료 라이브러리나 그 문서용 선언에 없는 멤버를 가정한 경우, (다)는 원문 블록이 선언하지 않은 이름·타입·import에 기대는 경우다. 앞의 원인을 풀어도 뒤의 원인이 남는 원문은 함께 적었다.

| 원문 | 첫 진단 | 분류와 원인 |
|---|---|---|
| §6.2 77 | 90:10 `accept_transfer_syntaxes` | (나) 문서용 `Scp`에 `accept` 뒤의 서버 구성 메서드가 없다 |
| §2.6 176 | 192:39 `Map<AccessionNo, Order>` | (가) 192행 두 인자 `Map<K, V>`, 183행 공유 열거형 매개변수. 185행 역참조는 [읽는다](#패턴-가드에서-대여한-필드의-역참조). 뒤에 (다) `AlarmPriority`·`Percent`·`Order` 미선언 |
| §2.7 201 | 209:33 `&[T]` 슬라이스 매개변수 | (가) 201행 `concept`·205행 `impl`은 [#34]에서 통과한다. 뒤에 (가) `&[T]` 슬라이스·`&dyn`·2인자 `Map<K, V>` |
| §2.9 245 | 245:26 `map`의 인라인 클로저 인자 | (가) 클로저를 인자로 넘기는 호출. 입력과 단계 서명은 문서 문맥으로 연결했다. 뒤에 (가)·(나) `stream::` |
| §2.10 281 | 284:16 `into_iter`, 288:13 값을 돌려주는 `spawn` | 진단 불일치(288행 표지가 다른 코드). (가) 반복자 연쇄와 값을 돌려주는 `spawn`. 외부 타입과 입력은 문서 문맥으로 연결했다 |
| §2.11 312 | `#[derive]` | (가) 본문 안 구조체의 속성·`derive`. 뒤에 (나) `fhirpath!` |
| §2.13 411 | `extern "C"` | (가) FFI·원시 포인터·`unsafe`·`derive` |
| §2.14 471 | `fixtures::ct_slices` | (다) 미선언 시험 자료와 `reconstruct` |
| §3.7 159 | 본문 안 `struct` | (가) 문장 위치 구조체, `Phi<PersonName>`. 뒤에 (나)·(다) `Secret`·`p` |
| §3.10 221 | `Supervisor::new` | (나) `std.task` 감독자 |
| §5.1 55 | `#[allow(…)] let` | (가) 문장 속성. 뒤에 (나) `TcpListener::bind_plaintext` |
| §5.2 88 | `Phi<Xpn>` | (가) `str` 밖의 `Phi<T>`, `derive`. 뒤에 (나) `med.hl7` 타입과 (다) `msg` |
| §5.2 121 | 144:21 `E_MATCH` (`other` 갈래 도달 불가) | (나) 문서용 `v251::Message`에 `AdtA01` 변형만 있다. 136행 인라인 `move` 인자는 문서용 `Server.on_message<F: Fn>`으로 통과한다([#9](#메서드-인자로-전달한-move-클로저의-캡처와-소유권)) |
| §5.2 165 | 167:42 `r4::Patient` | (나) 문서용 `med.fhir.r4`가 없다. `v251`은 등록 문맥의 합성 import로 연결했다 |
| §5.3 197 | `Client::connect` | (다) 블록에 import가 없다. 뒤에 (나) FHIR 클라이언트 |
| §6.1 14 | `tag::PatientName` | (나) 문서용 `med.dicom.tag`에 태그 상수와 `Tag<PN>`이 없다 |
| §6.1 45 | 46:3 `#[iod(CtImage)]` | (가) 45행 `#[derive(DicomIod)]`는 [#29]에서 파싱한다. 뒤에 (가) `#[iod]`·`#[tag]` 필드 속성과 (나) IOD 타입 |
| §6.2 110 | `Association::connect` | (나)·(다) import 없는 DIMSE 연결 |
| §6.3 129 | `dicomweb::Client` | (나) DICOMweb 클라이언트 |
| §7.3 114 | 117:32 `map_or`의 클로저 인자 | (가) 클로저 인자, `Result`의 `==`·`is_err`. `RateError`·`MAX_RATE`는 문서 문맥으로 연결했다 |
| 영상 게이트웨이 | 29:1 `#![safety_class(B)]` | (가) 모듈 속성(안전 등급 규칙은 P5), `derive`·`#[test_only]`·`var` 매개변수. 뒤에 (나) 라이브러리 별칭 import |

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k async_shared_structure -k async_shared_receiver
python3 -IB tests/doc/test_compiler_examples.py -k section_2_10
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## PACS 서버의 SOP 수락과 FHIR 변환 입력의 문서 문맥

README **47행** 블록과 §6.2 **77행** 블록의 `Scp`에 문서용 `accept`를 선언했다(이슈 #8). 시제품에는 오버로드, 슬라이스, 제약이 있는 제네릭이 없고 제네릭 메서드 `accept<T>`는 호출에서 타입 인자를 명시해야 한다(89:10 `E_TYPE`). 그래서 두 원문의 서로 다른 인자를 한 선언으로 받을 수 없다. 블록마다 등록하는 `med.pacs` 선언 파일을 나눴다. §6.2는 기존 [`med/pacs.sal`](../../tests/doc/prelude/med/pacs.sal)에 `fn accept(self, classes: StorageSopClasses) -> Scp`를, README는 새 [`med/doc_gateway_pacs.sal`](../../tests/doc/prelude/med/doc_gateway_pacs.sal)에 같은 `bind`와 `fn accept(self, classes: [SopClass; 2]) -> Scp`를 둔다. 두 선언 모두 값 수신자를 받아 `Scp`를 돌려준다. 연쇄 호출의 다음 메서드를 `Scp`에서 찾는다는 것은 §6.2에서는 전체 블록 감사의 90:10 진단(`Scp`에 `.accept_transfer_syntaxes()` 없음)으로 관측했다. README에서는 전체 감사가 65:19에서 멈춰 `accept`의 반환 타입이 결과에 영향을 주지 않는다(반환을 `Tls`로 바꾼 사본도 지정 진단 일치였다). README에 대해서는 아래 원문 줄 시험의 관측이다. 선언 파일을 블록마다 나눴으므로 두 문서의 `Scp.accept`를 한 제품 서명으로 받을 수 있는지(문서 사이의 일관성)는 검증하지 않는다. 두 파일의 `bind`는 같은 서명을 따로 적은 것이라 시험이 두 줄이 같은지 대조한다. README의 `bind`만 `ae: String`으로 바꾼 사본은 README 블록 감사를 그대로 통과했고 이 대조 시험만 실패했다. 제품 API가 SOP 목록을 어떤 타입으로 받는지, 목록의 길이, UID, 연결 협상의 동작은 정하지 않았다. README 선언의 길이 2는 원문 배열의 길이를 대조하기 위한 문서 문맥이다.

README 65행의 주석은 핸들러가 지역 값을 대여한다고 적고, 67행은 `quarantine.put(&inst).await?`를 부른다. 이 근거로 README와 §6.2가 함께 쓰는 [`med/pacs/store.sal`](../../tests/doc/prelude/med/pacs/store.sal)의 `Quarantine`에 공유 수신자 `async fn put(&self, instance: &Instance) -> Result<StoredInstance>`와 두 불투명 명목 타입을 더했다. §6.2의 `Archive`·`Index`는 바꾸지 않았다. 이 선언에서 검사에 실제로 쓰이는 것은 수신자가 공유 대여라는 점뿐이다. 검사는 65행 19열 클로저 머리의 캡처 진단에서 멈추므로 67행 호출의 인자 타입, 반환 타입, `async` 여부는 원문과 대조되지 않는다. 인자를 `i32`로 바꾸거나, 인자를 빼거나, 반환을 `i32`로, 동기 함수로 바꾼 사본도 같은 65:19 `E_BORROW`를 냈다. 수신자를 `self`로 바꾸면 65:19 소유 캡처 `E_TYPE`, `&mut self`로 바꾸면 선언 파일 8행 25열 `E_BORROW`(비동기 함수의 가변 수신자)다. 표지가 일치한 뒤 같은 블록의 나머지 본문(65행 `on_store` 호출 자체와 66–75행의 `parse_lenient`, `MatchKeys::of`, `journal.receive`, `Event`, `.serve()`)은 검사되지 않았다. 같은 클로저의 `journal.receive`는 선언되지 않았다. 그런데도 첫 진단이 `quarantine`의 `E_BORROW`인 것은 시제품이 한 비동기 클로저의 캡처 진단 가운데 공유 대여를 소유 캡처보다 먼저 보고하기 때문이다. 별도 탐침에서 사용 순서와 선언 순서를 바꿔도 같았다([ANO-011 재현](../anomalies.ko.md#ano-011-재현)). 이 순서는 처리계의 현재 동작이며 규칙으로 정한 것은 아니다.

`put`이 없을 때 65:19의 `E_TYPE`(``capturing owned value `quarantine` in an async closure is not supported``)은 대여 오류도 문서와 언어의 어긋남도 아니었다. 비동기 클로저 안에서 캡처한 값에 없는 메서드를 부르거나 없는 필드를 읽으면 시제품이 `E_NAME` 대신 소유 캡처 `E_TYPE`을 내던 진단 결함([ANO-011](../anomalies.md), 심각도 미분류, `kcenon` 판정 전)이었다. 2026-12-06에 처리계의 `closure_free_names`가 미해석 멤버를 소유 캡처로 분류하지 않고 호출·접근 위치의 `E_NAME`으로 보고하도록 고쳤고, `put`을 뺀 사본의 하위 시험도 67:37 `E_NAME`(`blocked`, 표지 `missing`)으로 기대값을 갱신했다.

§5.2 **165행** FHIR 변환 블록은 `med.fhir.r4`만 가져오고 `&v251::AdtA01`을 쓴다(이슈 #15). 기존 문서용 [`med.hl7.v2.v251`](../../tests/doc/prelude/med/hl7/v2/v251.sal)을 이 블록에 등록하고, 새 섹션 키 `module_imports`로 합성 `module` 머리 뒤에 `import med.hl7.v2.v251;` 한 줄만 더했다. 선택 import는 만들지 않으며 합성 줄의 위치는 `wrapper`다. 원문 해시 `4d457bf6…`는 그대로다. 문서용 `AdtA01`은 필드가 없는 명목 타입이라 본문의 `pid` 접근은 이번 검사에 들어오지 않았다. [문서 섹션 등록](../../tests/doc/prelude/sections.json) · [검사기 설명](../../tools/doccheck/README.md)

| 원문 | `3f45ee8`의 첫 진단 | 지금의 첫 진단 | `E_BORROW` 표지 |
|---|---|---|---|
| README | 64행 10열 `E_NAME`, `Scp`에 `.accept()` 없음 | **65행 19열** `E_BORROW`, 비동기 클로저가 `quarantine`의 대여를 캡처. 진단은 이 한 건이다 | 65행 표지 일치. 블록은 지정 진단 일치 |
| §6.2 | 89행 10열 `E_NAME`, `Scp`에 `.accept()` 없음 | **90행 10열** `E_NAME`, `Scp`에 `.accept_transfer_syntaxes()` 없음 | 92·97행 표지에 도달하지 못했다(`missing`) |
| §5.2 FHIR 변환 | 167행 24열 `E_NAME`, `v251::AdtA01` | **167행 42열** `E_NAME`, 등록하지 않은 `r4::Patient` | 표지 없음 |

다음에 필요한 것은 §6.2의 `accept_transfer_syntaxes`, `allow_callers`, `on_store`, `on_find`, `serve` 선언과 §5.2의 문서용 `med.fhir.r4`다. 이번에는 선언하지 않았다.

원문 줄 대조는 README 64행과 §6.2 89행의 `.accept(…)` 줄을 같은 행에 두고 `fn probe(scp: Scp) -> Scp`의 꼬리 식으로 검사한다. 원래 인자는 통과한다. README 선언에 `sop::STORAGE_ALL`이나 `["CT", "MR"]`, §6.2 선언에 README의 두 원소 배열이나 `ts::PREFERRED_LOSSLESS`, `"CT"`를 넘기면 원문 행에서 `E_TYPE`이다. README 블록에서 `Quarantine.put`만 뺀 사본을 등록하면 65:19 `E_TYPE`, 표지 `wrong-code`, 블록 진단 불일치로 돌아간다. FHIR 변환에서 `module_imports`를 빼면 167행 24열의 원래 `E_NAME`으로 돌아간다. 선언 이름을 `AdtA02`로 바꾼 사본을 등록하면 같은 자리에서 ``module `med.hl7.v2.v251` has no struct or enum `AdtA01` ``이 난다. 선언 파일에서 `accept`의 반환을 `void`나 `Query`로 바꾸거나, README가 §6.2의 선언 파일을 쓰게 바꾸거나, `put`을 빼거나 수신자를 `self`·`&mut self`로 바꾸거나, 검사기가 `module_imports`를 무시하게 바꾼 사본에서는 해당 시험이 실패했다. `put`의 인자 타입을 바꾼 사본에서는 실패하지 않는다(위의 대조되지 않는 범위). `module_imports`는 별도 시험이 등록되지 않은 이름, 중복, 빈 목록, 다른 문맥 키와의 조합, 모듈이 아닌 블록, 원문이 이미 가져오는 모듈을 거부하는지 확인한다. 등록한 선언 파일을 읽을 수 없으면 합성 import의 `E_MODULE_NOT_FOUND`가 `wrapper` 출처로 보고되는지도 확인한다. 합성 조각의 오프셋을 원문 시작(`0`)으로 바꾼 사본에서 이 시험이 실패했다. [원문 위치 대조](../../tests/doc/test_compiler_examples.py)

`3f45ee8`과 비교해 컴파일러 검사 레코드 157개 가운데 이 세 블록만 달라졌다. 원문 107건은 일반 통과 **73**, 지정 진단 일치 **6**, 차단 **21**, 진단 불일치 **0**, 유보 **7**이다. 원문의 진단 표지 21개는 일치 8, 미관측 7, 다른 코드 0, 유보 6이다. 첫 진단이 구문 오류인 차단은 **10건** 그대로다. 설계 문법은 안내서를 포함해 **157/157**이다.

```sh
make -C compiler/prototype
python3 -IB tests/doc/test_compiler_examples.py -k scp_accept -k pacs_servers -k fhir_conversion_resolves
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 클로저·비동기·주입 속도 예제의 입력 문맥

§2.9 **245행**, §2.10 **281행**, §7.3 **114행** 블록은 원문이 선언하지 않은 이름에서 막혀 그 뒤의 본문과 `expect-error` 표지가 검사되지 않았다(이슈 #93·#96·#98). 문서 검사용 선언 세 파일과 등록 문맥을 더했다. 원문과 처리계는 고치지 않았다. 선언은 문서 검사의 문맥이며 제품 API의 서명을 정하지 않는다. [문서 섹션 등록](../../tests/doc/prelude/sections.json)

| 원문 | 이전 첫 진단 | 지금 전체 원문의 진단 | 분류와 표지 |
|---|---|---|---|
| §2.9 245 | 245:15 `E_NAME` 미선언 `values` | **245:26** `E_TYPE` `map`에 넘긴 인라인 클로저(`call a closure directly or bind it to a local let`). 진단은 이 한 건이다 | 차단. 표지 없음 |
| §2.10 281 | 282:29 `E_TYPE` 미선언 `PacsClient` | **284:16** `E_NAME` `Vec<Study>`에 `.into_iter()` 없음, **288:13** `E_TYPE` 자식 태스크가 `void`가 아님(`fetch_priors`가 `Result<Vec<Study>>`를 반환) | **진단 불일치**. 288행 다른 코드, 289행 미관측 |
| §7.3 114 | 116:39 `E_TYPE` 미선언 `RateError` | **117:32** `E_TYPE` `map_or`에 넘긴 클로저, **132:40** `E_TYPE` 기대 `Result` 타입이 없는 `Err`, **139:46** `E_NAME` `Result`에 `.is_err()` 없음 | 차단. 표지 없음 |

**검사되지 않은 범위.** `check --library`는 `main`, 최상위 함수, 소멸자, 한 번도 특수화되지 않은 제네릭 메서드의 정의 검사를 하나씩 따로 수행한다(`compiler/prototype/engine.cpp`의 `independent`). 한 본문의 검사가 진단으로 끝나면 그 함수의 뒤 문장은 검사하지 않고 다음 함수로 넘어간다. 처리계에서 확인한 예외는 셋이다. 지역 함수 본문의 진단은 보존하고 다음 문장으로 진행한다([지역 함수 본문의 진단 복구](#지역-함수-본문의-진단-복구)). 읽지 않은 `Result`·소유 퓨처 바인딩의 진단도 보존하고 진행한다. 뒤 문장에서 진단이 나면 완전히 검사한 앞 문장에 이동 검사를 돌려 그 진단을 앞에 붙인다([공유 수신자 메서드와 앞 문장의 이동 검사](#공유-수신자-메서드와-앞-문장의-이동-검사)). 앞의 두 예외는 진단 상한(`--max-errors`)에 여유가 있을 때만 적용된다(`local_body_recovery_limit_`). 클로저 본문은 따로 복구하지 않는다(§2.10의 스코프 클로저 진단이 래퍼 본문을 끝냈다). 세 블록에서 관측한 것도 이와 같다. §7.3에서 132행을 비우면 133:36, 139행을 비우면 140:51이 새로 났다. 117행을 둔 채 126행을 `Ok(true)`로 바꾼 사본은 126행 진단이 없었고 117행을 비우면 126:8이 났다. §2.9에서 245행을 둔 채 250행의 단계를 바꾼 사본은 245:26 하나만 냈다. §2.10에서 `mllp_stream`을 `i32`로 등록해도 292행 진단이 없었다. 그래서 위 진단 뒤의 다음 범위는 전체 원문 감사에서 대조되지 않았다. 아래에서 줄을 비운 사본으로 확인한 것은 등록 문맥을 그대로 쓴 별도 관측이다.

- §2.9: 246–258행 전체(본문이 래퍼 함수 하나다).
- §2.10: 289행(288행과 같은 스코프 본문), 292행의 `for await`(래퍼 본문에서 스코프 문장 뒤).
- §7.3: `check_rate`의 118–127행 본문(117행 사후조건에서 멈춘다), 133행, 140–141행.

### §2.9 클로저와 파이프라인

[`med.doc_pipeline`](../../tests/doc/prelude/med/doc_pipeline.sal)을 등록하고 `parameters`로 `values: Vec<i32>`, `queue: Queue`, `instances: Vec<Instance>`를, `doc_imports`로 `Message`, `Queue`, `Instance`와 세 단계 함수를 연결했다. 기존 키(`parameters`·`doc_modules`·`doc_imports`)로 풀렸다.

- **245행**: `values`는 해석되지만 그 타입은 대조되지 않는다. `values: bool`로 바꾼 사본도 같은 245:26이다. 시제품은 메서드를 찾기 전에 인자 위치의 클로저를 거부한다. `Vec<i32>`는 `x * 2`를 근거로 한 문서 문맥이다. §7.3 탐침에서는 지역 이름에 묶은 클로저를 메서드 인자로 넘겨도 `a local closure can only be called by name`이었다. 클로저를 값으로 넘기는 기능이 없으므로 `map`이 있는지는 관측하지 못했다.
- **246행**(245행을 비운 사본): 통과한다. `var`를 `let`으로 바꾼 사본은 **246:1** `E_TYPE` `a FnMut closure must be bound with var`다. 주석의 "캡처한 값을 바꾸므로 FnMut"을 근거로 `Queue.push`를 `&mut self`로 선언했다. `&self`로 선언하면 `let` 사본도 통과하므로 이 대조는 그 선언에 기댄다. 원문은 "호출하려면 `var`로 받는다"(246행 주석, 270행 규칙)고 쓰지만 시제품은 호출이 없어도 `let` 바인딩 자체를 바인딩 위치에서 거부한다. 시제품이 원문보다 엄격한 이 차이는 [ANO-012](../anomalies.md)로 접수했다. 안내서의 클로저 표는 바인딩 규칙으로 적어 시제품과 같다. 매개변수로 받은 `queue`를 `move`로 가져가 바꾸는 것은 받아들인다.
- **249–252행**(245행을 비운 사본): 통과한다. 단계마다 다른 명목 타입(`Vec<Instance>`→`Series`→`SpacingCheck`→`Report`)으로 선언해 `|>` 왼쪽의 값이 오른쪽 호출의 인자로 타입 대조되는지 확인했다. 원문의 단계 호출에는 위치 인자가 없어(간격 단계의 `tolerance`는 이름 있는 인자) 왼쪽 값이 유일한 위치 인자가 된다. 그래서 왼쪽 값이 다른 위치가 아니라 첫 위치에 들어간다는 것은 이 대조로 구별하지 않았다. 정렬 단계가 `SpacingCheck`를 반환하면 **250:8**, 간격 단계가 `Series`를 반환하면 **251:8**에서 `E_TYPE`이 난다. 진단은 값을 낸 앞 단계의 호출 위치에 붙는다. `tolerance`를 `f64[s]`로 선언하면 **251:33** `E_UNIT`이다. 단계 타입의 이름은 원문에 없는 문서 문맥이다.
- **255–258행** 스트림: 지원하지 않는 API로 남긴다. 245행을 비운 사본은 **258:8** `E_NAME` `unknown function stream::sink`에서 멈춘다. 가장 바깥 호출부터 보고된다. 258행을 더 비우면 257:8 `stream::stage`, 257·258행을 비우면 256:8 `stream::filter`다. 해석되지 않은 함수의 인자는 검사되지 않으므로 `hl7_in`, `store`, `parse_results`, `Event`는 선언하지 않았다(`hl7_in` 없이도 같은 258:8이었다).

### §2.10 비동기와 구조적 동시성

[`med.doc_priors`](../../tests/doc/prelude/med/doc_priors.sal)를 등록하고 `parameters`로 `pacs`, `pid`, `ris`, `mllp_stream`을 연결했다. 기존 키로 풀렸다.

- **282–283행**: 전체 원문에서 통과한다. `find_studies`의 인자를 `&RisClient`로 바꾸면 **283:37** `E_PHI`다.
- **284행**: 반복자 연쇄(`into_iter`·`filter`·`collect`)가 시제품에 없다(가). `Study`의 필드와 `Modality`는 이 진단 뒤라 닿지 않으므로 선언하지 않았다.
- **288행** 표지 `E_BORROW` → 실제 **288:13** `E_TYPE`(다른 코드). 원인은 원문 282행이 선언한 `fetch_priors`의 반환 타입이며 합성 선언과 무관하다. 282행의 반환 타입을 지운 사본에서는 **288:26** `&pacs`에서 `E_BORROW` `a child task cannot capture a shared structure reference`로 표지와 일치한다. 1차 규칙은 이 대여를 거부한다. 원문 그대로 표지가 일치하려면 값을 돌려주는 `spawn`이 있어야 한다(가).
- **289행** 표지 `E_BORROW` → 전체 원문에서 미관측. 288행 진단 뒤라 검사되지 않으며, 이 결과는 `load_reports` 선언과 무관하다. 288행을 비운 사본에서는 선언에 달려 있다. 원문에 서명이 없어 이름과 이웃 줄의 `fetch_priors`를 따라 `Result<Vec<Report>>`를 반환하게 선언했고, 이때 **289:13** `E_TYPE`(다른 코드)이다. `void`로 선언하면 **289:26** `&ris`의 `E_BORROW`로 일치한다. 일치를 만들려고 `void`로 등록하지 않았다.
- **292행**: 스코프(287–290행)를 비운 사본에서 문서용 `MllpStream`으로 통과한다. `next`가 `Option`이 아닌 값을 돌려주면 **292:18** `E_TYPE`이다.
- 1차와 2차의 구분: 1차 규칙으로 확인한 것은 각 사본의 288·289행 `E_BORROW`(공유 구조체 대여를 자식 태스크에 넘김)다. 이 블록이 2차에서 통과한다는 원문의 주장(스코프 밖 대여 허용, [CL-15])은 #20의 2차 검사기가 있어야 검사할 수 있다. 대여 규칙과 무관하게 시제품 기능이 없어서 생기는 것은 값을 돌려주는 `spawn`(288·289행)과 284행의 반복자 연쇄다. 292행의 `for await … { ... }`는 문서 생략 검사에서 이미 지원된다.

블록 분류가 차단에서 진단 불일치로 바뀌었다. 문서의 288행 표지와 시제품의 진단 코드가 실제로 다르다. 표지는 그대로 두었다. `tools/verify.py`와 수치를 고정한 시험은 이 분류를 세지 않는다. `tools/quality.py`의 문서 예제 요약은 이 작업 전까지 진단 불일치를 출력하지 않아 이 블록이 요약에서 빠졌다. 요약과 상태 이름표에 진단 불일치를 더하고, 빠지면 실패하는 시험을 두었다. 로드맵·README·현황 문서의 "불일치 0"은 현황 수치라 맞춰 고쳤다. 로드맵·`verify.py`·시험을 검색한 범위에서 불일치 0건을 P1a 종료 조건으로 요구하는 문구는 찾지 못했다. 288행 표지가 일치하려면 값을 돌려주는 `spawn`이 필요하다.

### §7.3 주입 속도 계약

[`med.doc_rate`](../../tests/doc/prelude/med/doc_rate.sal)에 원문에 이름이 나오는 두 변형의 `RateError`와 값을 생략한 `MAX_RATE: f64[mL/h]`를 두었다. 이 블록은 선언만 있는 모듈 블록이고 원문은 두 이름을 한정자 없이 쓴다. 기존 키 가운데 `doc_imports`는 문장 본문의 래퍼에만, `module_imports`는 선택 import 없는 일반 import에만 쓸 수 있었다. 그래서 검사기가 `doc_imports`를 독립 모듈 블록에도 받게 했다. 합성 `module` 머리 뒤에 일반 import와 선택 import를 붙이고, 그 줄의 진단은 `wrapper`로 보고한다. `module_imports`와 같이 원문이 같은 모듈을 이미 가져오면 거부하고, `parameters`와 함께 쓰면 문장 본문이 필요하다는 오류를 낸다. [검사기 설명](../../tools/doccheck/README.md)

전체 원문에서 116행 서명은 통과한다. 그러나 오류 변형과 `MAX_RATE`의 타입은 대조되지 않는다. `RateError`를 필드 없는 구조체로, `MAX_RATE`를 `f64[mg]`로 바꾼 사본도 같은 세 진단을 냈다. 117행을 비운 사본에서는 118–127행 본문이 등록 선언으로 통과하고, `MAX_RATE`를 `f64[mg]`로 바꾸면 **123:10** `E_UNIT`, `AboveLimit`의 이름을 바꾸면 **124:20** `E_NAME`, 구조체로 바꾸면 **121:20** `E_NAME`이다.

원문 114–116행과 118–127행을 바이트와 행 그대로 둔 축소 실행에서 분기를 확인했다. 상한은 합성 값 `999.9 mL/h`다. 결과는 성공 값이 입력과 같은지와 오류 변형을 출력해 비교했다. AST·MIR·네이티브의 출력이 같았다.

| 입력 | 기대와 관측 | 놓칠 결함 |
|---|---|---|
| `5.0[mL/h]` | `Ok`(같은 값) | 정상 값 거부 |
| `MAX_RATE` | `Ok`(같은 값). 133행의 "경계값은 통과" | 경계를 배타로 처리 |
| `999.9000000000001[mL/h]`(상한 다음의 binary64 값), `1000.0[mL/h]` | `Err(AboveLimit)` | 상한 바로 위 구간을 상한으로 잘라 통과시키거나 상한을 느슨하게 둔 구현(이 예제가 막으려는 과주입) |
| `9999.0[mL/h]` | `Err(AboveLimit)` | 먼 값까지 모두 상한으로 잘라 통과시키는 구현. 상한 근처만 자르는 구현은 이 값으로 잡지 못한다 |
| `f64::NAN`·`f64::INFINITY`·`-f64::INFINITY`를 `as f64[mL/h]`로 | `Err(Invalid)` | 비유한 값이 비교를 빠져나감. 음의 무한대는 120행의 두 조건 어느 쪽으로도 거부되어 이 값만 가려내는 결함은 확인하지 않았다 |
| `-1.0e-9[mL/h]`(0 바로 아래), `-1.0[mL/h]` | `Err(Invalid)` | 음수 통과. 하한을 느슨하게 둔 구현(`r < -0.5[mL/h]` 등)은 `-1.0`만으로는 잡지 못한다 |
| `0.0[mL/h]`, `-0.0[mL/h]` | `Ok`(같은 값). 117행의 `v >= 0.0` | 하한을 배타로 처리, 음의 0을 부호로 판정해 거부 |

원문 파일을 잠깐 바꾼 사본에서 이 시험이 실패했다. 123행 `>`를 `>=`로 바꾸면 `MAX_RATE`가 `AboveLimit`, 124행을 `return Ok(MAX_RATE);`로 바꾸면 `9999`가 `Ok(999.9 mL/h)`, 120행의 `!r.is_finite() ||`를 빼면 NaN이 `Ok(nan mL/h)`, 무한대가 `AboveLimit`, `<`를 `<=`로 바꾸면 0이 `Invalid`였다. 교차 검증에서 상한 초과 입력이 `9999` 하나뿐이면 놓친다고 지적된 두 사본도 실패했다. 124행을 `if r < MAX_RATE * 2.0 { return Ok(MAX_RATE); } return Err(RateError::AboveLimit);`로 바꾸면 상한 바로 위 두 값이 `Ok(999.9 mL/h)`, 123행을 `r > MAX_RATE * 2.0`로 바꾸면 두 값이 `Ok`(같은 값)였다. 재확인에서 지적된 하한 쪽 사본도 실패했다. 120행을 `r < -0.5[mL/h]`로 바꾸면 `-1.0e-9`가 `Ok`(같은 값)였다. 원문은 되돌렸다.

전체 예제 검사와 축소 실행의 차이는 원문 위치별로 다음과 같다. 유한성 판정만 확인한 기존 축소 대조는 [f64 유한성 판정과 명시 특수값](#f64-유한성-판정과-명시-특수값)에 있다.

| 원문 위치 | 전체 원문 감사 | 축소 실행이 확인한 것 | 축소 실행이 원문과 다르게 둔 것 |
|---|---|---|---|
| 114–115행 `#[req]`·`#[risk_control]` | 진단 없음 | 같은 줄로 두었다 | 추적 연결(`salus trace`)과 요구사항·위해 ID는 확인하지 않았다 |
| 116행 서명 | 통과(`RateError` 해석). 변형과 상한은 대조되지 않는다 | 같은 줄 | `RateError`·`MAX_RATE`는 축소 소스의 지역 선언이고 상한 값은 합성 값이다 |
| 117행 사후조건 | **117:32** `E_TYPE`. 여기서 `check_rate` 검사가 멈춘다 | 없음 | 비웠다. 시제품에는 `map_or`에 클로저를 넘길 수단이 없고, `post`에서 `out`을 `match`로 읽으면 `E_MOVE`, `is_ok`는 `E_NAME`이다. 범위 주장은 출력 비교로 대신했다 |
| 118–127행 본문 | 검사되지 않음 | 바이트 그대로 실행, 위 표의 입력 12개, 세 실행기 | 없음 |
| 128–134행 상한 시험 | **132:40** `E_TYPE`(비교 오른쪽의 `Err`에 기대 `Result` 타입이 없다. 별도 탐침에서 `Result`의 `==`는 정의되지 않았다). 133행은 검사되지 않음 | 132·133행의 두 입력을 `match`로 출력해 변형과 값까지 비교 | `==` 대신 `match` 출력. 129–130행의 `#[test]`·`#[verifies]` 연결과 `salus test`·`salus verify` 실행은 확인하지 않았다 |
| 136–141행 비정상값 시험 | **139:46** `E_NAME`(`is_err` 없음). 140–141행은 검사되지 않음 | NaN·무한대·음수가 `Invalid`인지까지 | `is_err()` 대신 `match` 출력. 136–137행의 `#[test]`·`#[verifies]` 연결과 `salus test` 실행은 확인하지 않았다 |

다음에 필요한 것은 `Result`의 동등 비교와 `is_err`·`map_or` 같은 메서드, 클로저를 인자로 넘기는 호출, 사후조건에서 `Result` 결과를 읽는 방법이다.

### 집계

`4c66154`와 비교해 컴파일러 검사 레코드 157개 가운데 이 세 블록만 달라졌다. 원문 107건은 일반 통과 **73**, 지정 진단 일치 **6**, 차단 **20**, 진단 불일치 **1**, 유보 **7**이다. 원문의 진단 표지 21개는 일치 8, 미관측 6, 다른 코드 1, 유보 6이다. 첫 진단이 구문 오류인 차단은 **10건** 그대로다. 설계 문법은 안내서를 포함해 **157/157**이다.

```sh
make -C compiler/prototype
python3 -IB tests/doc/test_compiler_examples.py -k section_2_9_registered -k section_2_10_registered -k section_7_3 -k module_block
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## 패턴 가드에서 대여한 필드의 역참조

§2.6 **185행**의 가드 `*measured > *limit * 1.5`를 읽고 검사한다(이슈 #92). 전체 원문의 첫 진단은 **185:48** `E_SYNTAX`(단항 `*`)에서 **192:39** `E_SYNTAX`(두 인자 `Map<K, V>`)로 옮겨갔다. 원문은 바꾸지 않았다.

**규정과 해석.** 설계 문서에는 역참조의 규칙을 직접 적은 곳이 없다. [문법](../../spec/grammar.ebnf)은 `unary_expr`에 `*`를 둔다. [03 §3.2](../03-safety.ko.md#32-소유권과-borrow)의 1항은 대입과 인자 전달이 기본적으로 이동이고 복사는 `Copy` 타입이나 `.clone()`으로만 일어난다고, 2항은 공유 대여 `&T`를 적는다. 같은 절은 `Copy`를 정수·실수·`bool`·`char`, 기반 타입이 `Copy`인 단위·범위 타입으로 적는다. §2.6 예제는 대여한 `a: &Alarm`을 맞춘 패턴의 바인딩을 `*`로 읽으므로, 그 바인딩을 공유 참조로 본다. 여기서 가장 좁은 해석을 택했다.

- 받는 것: 공유 대여한 `Vec`의 원소(`for a in &alarms`)와 그 원소인 열거형을 맞춘 패턴이 묶은 `bool`·`i32`·`i64`·`f32`·`f64`(단위 수량 포함)의 `*name`. 결과는 바인딩과 타입·단위가 같은 사본이다. 가드, 갈래 본문, 문장 첫머리에서 같다.
- `*` 위치에서 거부하는 것: 참조가 아닌 값(지역 값, 소유한 대상을 맞춘 바인딩, 역참조의 결과, `*(n + 1)` 같은 식)은 `E_TYPE`이다. 대여한 바인딩이지만 받지 않는 타입(`u8`·`u16`·`u32` 같은 다른 정수, 범위 타입, `str`)도 `E_TYPE`이되, 참조가 아니라는 문구 대신 그 타입의 역참조를 아직 지원하지 않는다고 알린다. 복사 가능한 값이라 이동의 문제가 아니고 지원 범위의 문제이기 때문이다. 복사할 수 없는 대여 값(빌린 열거형·구조체 원소, 공유 구조체 매개변수, 빌린 `String`)은 대여에서 소유 값을 빼내는 이동이므로 `E_BORROW`다. `*r = v`는 `E_TYPE`이다.
- 범위 밖으로 남긴 것: 공유 열거형 매개변수(183행 `a: &Alarm`), 범위 타입 등 그 밖의 `Copy` 값, `&mut`을 통한 대입·원시 포인터·`Deref`, 소유한 스칼라를 맞춘 바인딩(`for v in &values { match v { n => … } }`의 `n`은 참조로 보지 않는다), 클로저 안의 역참조(`move || *n`은 `E_TYPE`, `|| *n`은 캡처 거부 `E_BORROW`).
- 바꾸지 않은 기존 동작: 시제품은 전부터 대여한 대상의 스칼라 바인딩을 사본으로 묶어 이름만으로 읽었다. 그래서 `measured > *limit * 1.5`처럼 섞어 써도 통과한다. 참조끼리만 비교하게 좁히지 않았다.

**구현.** 파서는 피연산자 자리의 `*`를 역참조로 읽는다. 곱셈의 `*`는 왼쪽 피연산자 뒤에서 먼저 소비되므로 `x * *y`는 `x * (*y)`, `*limit * 1.5`는 `(*limit) * 1.5`다. 검사기는 대여한 패턴이 묶은 복사 스칼라의 바인딩에 표시를 남기고 `*name`을 그 표시로만 받는다(`check_dereference`). 표시는 바인딩에만 붙으므로 `let y = *measured;`의 `y`는 참조가 아니다. 세 실행기에서 `*`는 바인딩의 값을 그대로 쓴다. AST는 피연산자의 값을, MIR 변환은 피연산자 슬롯을 돌려주고, 네이티브는 MIR을 따른다. 받는 피연산자가 복사 스칼라뿐이어서 이동 검사(`ownership.cpp`)는 바꾸지 않았다.

**시험.** 시험마다 가려내는 결함을 정하고, 처리계를 일부러 어긋나게 바꾼 사본에서 실패하는 것을 확인했다(소스는 되돌렸다).

| 시험 | 확인하는 것 | 놓칠 결함 | 어긋난 처리계 |
|---|---|---|---|
| [원문 대조](../../tests/doc/test_compiler_examples.py) 실행 | 176–189행을 같은 좌표에 두고 183행만 `for a in &alarms` 머리로 바꾼 소스. 한계 `100.0[mL/h]`에서 `150.0`(정확히 1.5배)·`149.99999999999997`·`50.0`은 `Medium`, `150.00000000000003`(binary64 다음 값)·`300.0`은 `High`. `Occlusion`은 `High`, `BatteryLow` 9·10은 `Medium`·`Low`. AST·MIR·네이티브 출력이 같다 | 비교 방향·경계 처리, `measured`와 `limit`를 바꿔 읽음, 가드 실패가 다른 갈래로 감, 한 실행기만 다른 분기 | AST의 `>`를 `>=`로: 150이 `High`. AST에서 `*measured`가 `limit`를 읽게: 위의 두 `High`가 `Medium`. MIR의 `*`를 부호 반전으로: AST는 통과하고 MIR에서 실패 |
| 같은 소스의 갈래 본문 | `*measured;` 문장과 `if *measured > *limit`로 센 수 `4` | 가드 밖이나 문장 첫머리에서 다르게 읽힘 | 위 두 사본에서 함께 실패 |
| 같은 시험의 185행 변형 | `*measured > 1.5`·`*measured > 150.0[mL]`은 **185:58** `E_UNIT`, `**measured`는 **185:48** `E_TYPE`, `*a == *a`는 **185:48** `E_BORROW`, 소유한 `Alarm`을 맞추면 **185:48** `E_TYPE` | 역참조가 단위를 버림, 아무 값이나 역참조, 빌린 열거형을 꺼냄, 모든 패턴 바인딩을 참조로 봄 | 단위를 버리게: 단위 없는 비교가 통과. 비참조 허용: `**measured`와 소유 대상이 통과. 비복사 허용: `*a`가 `E_TYPE`(비교 불가)로 바뀜 |
| [진단 카탈로그](../../tests/prototype/test_diagnostics_catalog.py) 5건 | 지역 수량의 `*`(`E_TYPE`), 소멸자가 있는 구조체 원소의 `*`(`E_BORROW`), 빌린 `String` 페이로드의 `*`(`E_BORROW`, 문구에 `String`), 빌린 `u8` 바인딩의 `*`(`E_TYPE`, 아직 지원하지 않는 타입), `*n = 2`(`E_TYPE`)의 문구·행·열이 `check`·AST·MIR·`build`에서 같다 | 실행기마다 다른 거부, 이중 해제로 이어지는 이동, 대여 값에 "참조가 아니다"라는 잘못된 원인을 알림 | 비참조 허용·비복사 허용에서 해당 사례 실패. 받지 않는 타입의 분기를 없애거나 `String` 표기를 빼면 새 두 사례가 실패 |
| [식 파서 표](../../tests/unit/frontend.cpp) 3행 | `*m > *l * 1.5`, `x * *y`, `-*x`의 트리 | 곱셈 식의 해석이 바뀌는 회귀 | `*`의 피연산자를 곱셈 식으로 읽게: 표와 원문 대조가 실패 |

수정 전 처리계(`5e47a62`의 빌드)는 원문 대조 소스를 **185:48** `E_SYNTAX`로 거부했다. 원문 대조 소스는 `--sanitize-native` 빌드에서도 같은 출력을 냈다(시험에는 넣지 않았다).

**집계.** `5e47a62`의 빌드와 비교해 문서 감사의 발견 21건 가운데 §2.6 한 건의 위치만 바뀌었다. 원문 107건은 일반 통과 **73**, 지정 진단 일치 **6**, 차단 **20**, 진단 불일치 **1**, 유보 **7** 그대로이고, 첫 진단이 구문 오류인 차단도 **10건** 그대로다. 설계 문법은 **157/157**이다.

```sh
make -C compiler/prototype
python3 -IB tests/doc/test_compiler_examples.py -k alarm_guard -k order_example
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus
```

## 메서드 인자로 전달한 `move` 클로저의 캡처와 소유권

§5.2 MLLP 서버 예제 **136행**의 `on_message(move |msg: Message| { … })`가 이전에 `136:21 E_TYPE`(`bind a move closure to a local let or var before calling it`)에서 막히던 원인과 동작을 검증했다(이슈 #9). 원문과 처리계 소스는 바꾸지 않았고, 문서용 [`med/hl7/v2/mllp.sal`](../../tests/doc/prelude/med/hl7/v2/mllp.sal)의 `Server`에 `export fn on_message<F: Fn>(self, handler: F) -> Server { ... }`를 더했다.

- **동등 실행 대조**: 의료 라이브러리 없는 독립 수신자(`Server`)에 소유 구조체(`Guard`, 소멸자 포함)와 `Arc<Client>`를 캡처한 `move |msg: Message|` 클로저를 인자로 직접 넘긴 소스와 지역 변수 `let handler = move …`에 묶어 넘긴 소스가 AST·MIR·LLVM 네이티브에서 모두 같은 출력(`2612`, `after`)과 같은 소멸 순서(`drop guard 10`, `drop client 7`)를 낸다.
- **소유권·타입 거부**: 호출 뒤나 같은 호출의 뒤 인자에서 이동한 `guard`를 다시 쓰면 `E_MOVE`(`use of moved value 'guard'`), 핸들러 매개변수 타입이 `Wrong`으로 어긋나면 `E_TYPE`, 캡처를 바꾸는 `FnMut` 인라인 `move` 클로저는 `E_TYPE`(`a Fn callback must not mutate or consume its captures`)로 거부된다.
- **MLLP 원문 대조**: 문서용 `on_message`를 연결하면 136행 인라인 `move` 클로저와 137–140행(`fhir.clone()`, `async move`, `msg.typed::<v251::Message>()?`)을 지나 **144:21 `E_MATCH`**(`unreachable match arm`, 문서용 `v251::Message`에 `AdtA01` 변형만 있음)에서 멈춘다. `on_message`를 뺀 사본에서는 기존 **136:21 `E_TYPE`**이 재현된다. 전체 집계(통과 114, 기대 진단 일치 15, 차단 20, 진단 불일치 1, 유보 7, 설계 문법 157/157)는 같다.

```sh
python3 -IB tests/doc/test_compiler_examples.py -k test_inline_move_closure_method_argument_matches_bound_closure_and_checks_ownership
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus
```

## 기준판(`eb01755`) 22개 차단 원문의 좌표·단계·기대 오류 대조 (이슈 #35)

2026-12-06 기준(`1bc26de`)에서 기준판 `eb01755`의 차단 원문 22건 각각의 최초 진단, 현재 좌표, 수정 이슈 또는 유보 단계, 그리고 가려진 `expect-error` 표지의 도달 여부를 전수 대조했다.

| # | 원문 블록 | `eb01755` 최초 진단 | `1bc26de` 현재 상태·좌표 | 담당 이슈 / 유보 단계 | 기대 오류(`expect-error`) 도달 여부 |
|---|---|---|---|---|---|
| 1 | `README.md` 47 | 64:10 `E_NAME` (`Scp.accept`) | **지정 진단 일치** (65:19 `E_BORROW`) | #8 (완료, PR #110) | 65행 `E_BORROW` **일치** |
| 2 | `docs/02-syntax.md` 176 (§2.6) | 185:48 `E_SYNTAX` (`*measured`) | 차단 192:39 `E_SYNTAX` (`Map<K, V>`) | #92 (완료, PR #112) → 후속 2인자 제네릭 | 표지 없음 |
| 3 | `docs/02-syntax.md` 201 (§2.7) | 201:1 `E_SYNTAX` (`concept`) | 차단 209:33 `E_SYNTAX` (`&[T]`) | #34 (완료, PR #118) → 후속 슬라이스·`&dyn` | 표지 없음 |
| 4 | `docs/02-syntax.md` 245 (§2.9) | 245:15 `E_NAME` (`values`) | 차단 245:26 `E_TYPE` (인라인 클로저 인자) | #93 (완료, PR #111) → 후속 비-`move` 클로저 인자·P3 스트림 | 표지 없음 |
| 5 | `docs/02-syntax.md` 281 (§2.10) | 282:19 `E_NAME` (`PacsClient`) | **진단 불일치** 284:16 `E_NAME` (`.into_iter()`), 288:13 `E_TYPE` | #96 (완료, PR #111) → 후속 값 반환 `spawn`·반복자 | 288행 `E_BORROW` **불일치**(`wrong-code`), 289행 `E_BORROW` **미도달**(`missing`) |
| 6 | `docs/02-syntax.md` 312 (§2.11) | 312:1 `E_SYNTAX` (식 블록 안 `#[derive]`) | 차단 312:1 `E_SYNTAX` | #29 (완료, PR #119, 최상위 `#[derive(Clone)]` 구현) → 후속 문장 위치 속성·P3 `fhirpath!` | 표지 없음 |
| 7 | `docs/02-syntax.md` 411 (§2.13) | 413:1 `E_SYNTAX` (`extern "C"`) | 차단 413:1 `E_SYNTAX` | #45 (P3 FFI) | 표지 없음 |
| 8 | `docs/02-syntax.md` 471 (§2.14) | 473:18 `E_NAME` (`fixtures::ct_slices`) | 차단 473:18 `E_NAME` | #103 (P1b 테스트 문맥) | 표지 없음 |
| 9 | `docs/03-safety.md` 159 (§3.7) | 159:1 `E_SYNTAX` (식 블록 안 `struct`) | 차단 159:1 `E_SYNTAX` | #46 (P3 `med.phi`·`Secret<T>`) | 166행 `E_PHI` **미도달**(`missing`) |
| 10 | `docs/03-safety.md` 221 (§3.10) | 221:1 `E_NAME` (`Supervisor::new`) | 차단 221:1 `E_NAME` | #18 (P1b 감독자) | 표지 없음 |
| 11 | `docs/05-network-hl7.md` 55 (§5.1) | 55:1 `E_SYNTAX` (문장 속성 `#[allow]`) | 차단 55:1 `E_SYNTAX` | #104 (P3 `std.net` 평문 채널) | 표지 없음 |
| 12 | `docs/05-network-hl7.md` 88 (§5.2) | 94:15 `E_SYNTAX` (`Phi<Xpn>`) | 차단 94:15 `E_SYNTAX` | #46 (P3 일반 `Phi<T>`) | 108행 `E_TYPE` **미도달**(`missing`) |
| 13 | `docs/05-network-hl7.md` 121 (§5.2) | 136:21 `E_TYPE` (`on_message` move 클로저) | 차단 144:21 `E_MATCH` (`other` 도달 불가) | #9 (완료, PR #114) → P3 HL7 메시지 변형 집합 | 표지 없음 |
| 14 | `docs/05-network-hl7.md` 165 (§5.2) | 167:24 `E_NAME` (`v251::AdtA01`) | 차단 167:42 `E_NAME` (`r4::Patient`) | #15 (완료, PR #110) → P3 `med.fhir.r4` | 표지 없음 |
| 15 | `docs/05-network-hl7.md` 197 (§5.3) | 197:12 `E_NAME` (`Client::connect`) | 차단 197:12 `E_NAME` | #51 (P3 FHIR REST 클라이언트) | 표지 없음 |
| 16 | `docs/06-pacs-3d.md` 14 (§6.1) | 18:23 `E_SYNTAX` (`tag::PatientName`) | 차단 18:23 `E_SYNTAX` | #58 (P3b DICOM 태그) | 표지 없음 |
| 17 | `docs/06-pacs-3d.md` 45 (§6.1) | 45:3 `E_SYNTAX` (`#[derive(DicomIod)]`) | 차단 46:3 `E_SYNTAX` (`#[iod(CtImage)]`) | #29 (완료, PR #119) → P3b DICOM IOD 속성·파생 | 표지 없음 |
| 18 | `docs/06-pacs-3d.md` 77 (§6.2) | 89:10 `E_NAME` (`Scp.accept`) | 차단 90:10 `E_NAME` (`accept_transfer_syntaxes`) | #8 (완료, PR #110) → P3b/P4 PACS SCP 빌더 | 92·97행 `E_BORROW` **미도달**(`missing`) |
| 19 | `docs/06-pacs-3d.md` 110 (§6.2) | 110:13 `E_NAME` (`Association::connect`) | 차단 110:13 `E_NAME` | #74 (P4 DIMSE SCU) | 표지 없음 |
| 20 | `docs/06-pacs-3d.md` 129 (§6.3) | 130:11 `E_NAME` (`dicomweb::Client::connect`) | 차단 130:11 `E_NAME` | #76 (P4 DICOMweb) | 표지 없음 |
| 21 | `docs/07-regulatory.md` 114 (§7.3) | 116:37 `E_NAME` (`RateError`) | 차단 117:32 `E_TYPE` (`map_or` 클로저 인자) | #98 (완료, PR #111) → 후속 비-`move` 클로저 인자·`Result` 메서드 | 표지 없음 |
| 22 | `examples/radiology_gateway.sal` | 29:1 `E_SYNTAX` (`#![safety_class(B)]`) | 차단 29:1 `E_SYNTAX` | #65 (P5 안전 등급 프로파일) | 표지 없음 |

집계(전체 157건 = 원문 107 + 안내서 50): `design syntax: 157/157 passed`, `accepted=114`, `expected-errors=15`, `blocked=20`, `diagnostic-mismatch=1`, `deferred=7`. 표지 30건 중 `matched=17`, `missing=6`(§2.10 289행, §3.7 166행, §5.2 108행, §6.2 92·97행 및 §2.6 외 별도 기대 1건), `wrong-code=1`(§2.10 288행), `deferred=6`이다.
