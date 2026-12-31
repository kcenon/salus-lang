# 도구 사용하기

> **언어**: [English](tools.md) | **한국어**

`salus` 명령 하나로 정적 검사, 실행, 테스트, 추적성 검증, 코드 포매팅, 빌드를 모두 수행합니다. 이 문서는 일상 개발에서 자주 쓰는 명령을 다룹니다. 디버거와 실행 기록은 [디버깅과 실행 기록](debugging.ko.md)에서 별도로 다룹니다. 전체 옵션은 `salus --help`와 [CLI 사용법](../usage.ko.md)에서 확인할 수 있습니다.

![Salus 개발 및 검증 워크플로](../images/diagrams/dev-workflow-lifecycle.ko.svg)

## 명령 한눈에 보기

| 명령 | 하는 일 |
|---|---|
| `salus new DIR` | 새 Salus 프로젝트 생성(`--template basic\|minimal\|service\|gateway`, `--backend standalone\|kcenon`) |
| `salus check FILE` | 정적 검사만 수행 (통과 시 출력 없이 종료 코드 0) |
| `salus run FILE` | 검사 후 `main` 실행 (`--engine mir`로 MIR 인터프리터 선택) |
| `salus build -o OUT FILE` | 네이티브 실행 파일 빌드 (`--release`로 `-O3`·PIE·stack-protector·심볼 제거·트레이스/기록 차단 적용; `clang++` 필요) |
| `salus emit-llvm FILE` | 검증된 MIR을 LLVM IR로 출력 (`--release`는 `CL-01`에 따라 디버그·트레이스·기록 훅 제거, `--no-salus-runtime`은 무런타임 코드 전용) |
| `salus pkg SUBCMD` | 패키지 의존성, `salus.lock`, 벤더링 관리 (`verify`, `lock`, `add`, `remove`, `update`, `install`, `tree`, `list`, `vendor`, 예: `salus pkg verify FILE.salproj`) |
| `salus test [FILE\|DIR]` | `#[test]` 함수 실행 |
| `salus trace [FILE\|DIR]` | 요구사항 ID와 구현·테스트 간의 연결 검사 |
| `salus verify FILE.salproj` | 검사 + 추적성 검증 + 3개 실행 엔진 테스트 일괄 실행 |
| `salus coverage-matrix FILE` | 함수별 MIR 판단 지점(`Op::Branch`) 수, 검증된 요구사항·위험 통제 연결, `mir_digest`(`--library` 사용 시 생략)를 담은 `salus.coverage_matrix.v1` JSON 출력(`--json` 명시 허용; 텍스트·라인 커버리지 모드 없음) |
| `salus fmt FILE` | 포매팅된 소스 코드 출력(`--write`로 제자리 수정, `--check`로 서식 차이 검사) |
| `salus doc FILE\|DIR` | 문서 주석 추출(`--json` \| `--markdown`) |
| `salus lint FILE` | 추가 정적 안전·스타일 린트 검사(`--json`, `--deny-warnings`) |
| `salus audit FILE` | `unsafe` 블록·`extern "C"`·평문 표기 감사(`--safety-class A\|B\|C`) |
| `salus bindgen HEADER.h` | 플랫 C FFI 헤더(스칼라 타입·단일 포인터·`struct`/`typedef struct`·`#` 지시어·주석·`\`-줄바꿈 이어붙이기)에서 Salus `extern "C"` FFI 바인딩 선언 생성 (미지원 C 확장이나 인라인 함수 정의를 포함한 헤더는 전처리 후 사용) |
| `salus units [SUBCMD]` | 임상 단위 표시 및 입력 파싱(`units format`, `units parse-entry`) |
| `salus repl [FILE]` | 대화형으로 식(expression) 평가 |
| `salus debug FILE` | MIR 소스 디버거 실행 |
| `salus replay REC.salrec` | 기록된 실행 재현(replay) |
| `salus sources DIR --keep REC.salrec` | 리플레이용 소스 저장소(source store)에서 어떤 기록에도 필요하지 않은 소스 탐색 (`--prune` 지정 시에만 삭제) |
| `salus inspect FILE` | 에디터용 심볼·타입·참조 정보를 JSON으로 출력 |
| `salus lsp [--stdio]` | 에디터용 Language Server Protocol(LSP) stdio 서버 시작 |
| `salus project FILE.salproj` | 프로젝트 파일에 지정된 시작 소스·검사 범위·요구사항 목록 경로를 JSON으로 출력 |
| `salus sbom FILE` | CycloneDX 1.5 또는 SPDX 2.3 SBOM 생성(`--format`, `--backend`, `--kcenon-adapters`, `--kcenon-lock`) |
| `salus provenance -b BIN FILE` | 소스·MIR·바이너리 해시를 묶은 `salus.provenance.v1` JSON 생성 |
| `salus verify-binary --provenance PROV BIN` | 빌드된 바이너리를 provenance 해시와 대조 검증(`fail-closed` / `degraded`) |
| `salus evidence --binary BIN ...` | 릴리스 적격성 평가 증거 매니페스트(`salus.evidence.v1`, Class `A\|B`) 생성 |
| `salus seal ... -o BUNDLE INPUT` | 동의된 진단 번들 암호화 봉인(AEAD) |
| `salus unseal ... BUNDLE` | 봉인된 진단 번들 복호화 및 무결성 검증(`--meta-only`로 헤더 확인) |

전체 옵션은 `salus --help`에서 확인할 수 있습니다.

`FILE` 인자에는 `.sal` 소스 파일이나 `.salproj` 프로젝트 파일을 전달할 수 있습니다.

종료 코드는 모든 명령에서 일관된 의미를 갖습니다.

| 코드 | 의미 |
|---|---|
| 0 | 성공 |
| 1 | 소스 코드 진단 오류, 테스트 실패, 런타임 패닉 |
| 2 | 잘못된 옵션, 파일 읽기 실패, 리플레이 불일치 등 도구·환경 문제 |
| 3 | 스케줄 탐색이 한도에 도달해 완료되지 못함 |

## 검사하기

```sh
salus check app.sal                     # 첫 오류 하나를 보고한다
salus check --max-errors 50 app.sal     # 서로 독립인 오류를 50개까지 보고한다
salus check --library units.sal         # main이 없는 모듈을 검사한다
```

`run`, `build`, `test`, `debug`는 모두 동일한 정적 검사를 먼저 수행합니다. 검사를 통과하지 못한 프로그램은 실행되지 않습니다.

## 수량 표시와 입력

`salus units format 30.0400 mg`는 `30.04 mg`를 출력합니다. 값 앞에 `--kind measurement`를 지정하면 끝자리 `0`을 포함한 소수 자릿수를 보존합니다. 기본값은 `dose`이며 종류는 최대 한 번만 지정할 수 있습니다.

`salus units parse-entry '30.0400 mg'`는 `dose_display`, `measurement_display`, `unit`을 JSON으로 반환합니다. 한 줄에 값과 단위를 명시해야 합니다. 연산자 앞뒤에는 공백을 사용할 수 있습니다. 지수는 `kg/m2`처럼 단위 기호에 붙여 씁니다. 단위가 비어 있거나 `mg 5`처럼 지수가 떨어져 있으면 `E_UNIT` 오류를 내고 종료 코드 1로 종료합니다.

`--allow-alias`는 파싱 전에 전체 단위가 일치할 때 사용할 표기법을 지정합니다. 예를 들어 `salus units parse-entry --allow-alias 'ml=mL,mmHg=mm[Hg]' '10.0 ml'`는 `mL`를 사용합니다. 지원하는 별칭(alias) 쌍은 `ml=mL`, `mmHg=mm[Hg]`, `mcg=ug` 세 가지뿐입니다. 파서는 이미 `mcg`를 인식하며, 마지막 쌍을 지정하면 출력 표기법도 `ug`로 바뀝니다.

**호환성 변경.** 이전 버전에서는 값을 환산하지 않고도 임의 치환으로 기존 단위를 바꿀 수 있었습니다. 이제 지원하지 않거나 중복되거나 형식이 잘못된 쌍은 입력에서 사용하지 않더라도 종료 코드 2를 반환하며 거부됩니다. 배율을 바꾸려면 [Salus 소스](safety.ko.md)에서 명시적으로 환산해야 합니다.

## 실행 방식 고르기

```sh
salus run app.sal                       # MIR 인터프리터 (기본값)
salus run --engine ast app.sal          # AST 인터프리터
salus run --input data.txt app.sal      # 표준 입력 대신 파일을 읽힌다
salus run --trace-tasks app.sal         # 태스크 스케줄 이벤트를 표준 오류에 쓴다
salus run --trace-result app.sal        # main의 반환값을 표준 오류에 쓴다
salus build -o app app.sal && ./app
```

네이티브 빌드에 사용할 컴파일러는 `SALUS_CLANGXX` 환경 변수로 변경할 수 있습니다. `salus build --sanitize-native`는 ASan과 UBSan을 활성화한 실행 파일을 빌드합니다(먼저 `make -C compiler/prototype all sanitized-runtime` 실행 필요).

## 테스트

테스트는 인자가 없는 함수에 `#[test]` 어트리뷰트를 붙여 작성합니다. 동기·비동기 함수 모두 지원합니다. 정상 반환하면 통과하고, `assert`나 계약 위반으로 패닉이 발생하면 실패합니다. 테스트만 포함된 파일에는 `main` 함수가 없어도 됩니다.

```sh
salus test examples/logic.sal                                   # MIR에서 실행 (기본값)
salus test --engines=both examples/logic.sal                    # AST·MIR·네이티브 대조
salus test --list examples/logic.sal                            # 이름과 위치만 본다
salus test --filter zero_groups_skip_division examples/logic.sal
salus test --json examples                                      # 디렉터리 아래를 모두 실행하고 JSON으로 낸다
```

```text
passed zero_groups_skip_division (examples/logic.sal:16)
passed group_size_boundary (examples/logic.sal:21)
2 passed, 0 failed, 0 errors
```

`--engines=both`는 동일한 테스트를 3개 실행 엔진에서 각각 실행해 표준 출력, 감사 기록, 반환값, 패닉 위치를 바이트 단위로 비교합니다. 하나라도 다르면 `E_TEST_DIFF`를 보고합니다. 이는 인터프리터에서 확인한 동작이 컴파일된 바이너리에서도 동일함을 검증하는 수단이므로, 커밋 전에 이 옵션으로 실행하는 것을 권장합니다.

각 테스트는 빈 입력과 새로운 스케줄에서 시작합니다. 입력이 필요하면 `--input FILE`을 전달합니다.

## 요구사항 추적

소스 코드에 요구사항 및 위험 통제 ID를 어트리뷰트로 지정하면 도구가 구현 함수와 검증 테스트의 위치를 찾아 줍니다.

```salus
module batch;

#[req("REQ-BATCH-SIZE")]
#[risk_control("RC-CAPACITY", hazard = "HZ-OVERFLOW")]
export fn accepts_count(count: i32) -> bool {
    count >= 1 && count <= 8
}

fn main() {
    io::println(accepts_count(8));
}

#[test]
#[verifies("REQ-BATCH-SIZE", "RC-CAPACITY")]
fn accepts_endpoints() {
    assert(accepts_count(1));
    assert(accepts_count(8));
}

#[test]
#[verifies("RC-CAPACITY")]
fn rejects_outside_range() {
    assert(!accepts_count(0));
    assert(!accepts_count(9));
}
```

```text
true
```

| 어트리뷰트 | 적용 대상 | 의미 |
|---|---|---|
| `#[req("ID")]` | 구현 함수 | 해당 요구사항을 구현하는 함수 |
| `#[risk_control("ID", hazard = "HZ-…")]` | 구현 함수 | 지정한 위해 요소(`hazard`)에 대한 위험 통제를 구현하는 함수 |
| `#[test]` / `#[test("TEST-ID")]` | 테스트 함수 | 테스트 함수를 표시하고 선택적으로 고유 테스트 케이스 ID를 부여 |
| `#[verifies("ID", …)]` | `#[test]` 함수 | 지정한 ID들을 검증하는 테스트 |

```sh
salus trace examples/traceability.sal                                        # ID별 구현과 테스트 위치
salus trace --requirements ids.txt examples/traceability.sal                 # 목록의 ID가 모두 구현·검증되었는지 확인
salus trace --evidence e2e.json examples/traceability.sal                    # 외부 E2E·CI 증적(salusEvidence: 1) 합산
salus test --verifies RC-CAPACITY --engines=both examples/traceability.sal   # 그 ID의 테스트만 실행
salus test --test-id UT-01 --engines=both examples/traceability.sal          # #[test("UT-01")]이 붙은 테스트만 실행
```

```text
RC-CAPACITY [risk_control, hazard=HZ-OVERFLOW]
  implementation examples/traceability.sal:5:11 accepts_count
  test examples/traceability.sal:15:4 accepts_endpoints
  test examples/traceability.sal:22:4 rejects_outside_range
REQ-BATCH-SIZE [requirement]
  implementation examples/traceability.sal:5:11 accepts_count
  test examples/traceability.sal:15:4 accepts_endpoints
2 IDs, 0 issues (static links)
```

요구사항 목록 파일은 ID를 한 줄에 하나씩 적은 UTF-8 텍스트 파일이며, `#` 주석 줄과 인라인 메타데이터(`# group=F-01,F-02`, `# parent=ID`, `# kind=external|requirement`)를 지원합니다. `kind=external`이 아닌 목록 ID의 구현이 없으면 `E_TRACE_IMPLEMENTATION`이, `#[test]`도 통과한 `--evidence` 증적도 없으면 `E_TRACE_TEST`가 보고되며 종료 코드는 1입니다. 중복된 테스트 ID는 `E_TRACE_DUPLICATE_TEST_ID`, 증적의 미등록 ID는 `E_TRACE_EVIDENCE_UNKNOWN_ID`, 잘못된 증적 JSON은 `E_TRACE_EVIDENCE`, 실패한 외부 증적은 `E_TRACE_EVIDENCE_FAILED`가 보고됩니다.

`trace`가 확인하는 것은 **정적 연결이 존재한다**는 사실뿐입니다. 테스트가 해당 요구사항을 충분히 검증하는지는 사람이 판단해야 합니다.

### 코드 변경에 따라 재실행할 테스트 찾기

```sh
salus trace --impact 970f286..b6912f6 examples/traceability.sal
```

두 Git 커밋 사이에 변경된 함수, 해당 함수에 연결된 ID, 재실행해야 할 테스트를 보고합니다. 호출 관계(계약식과 소멸자 포함)를 따라가며 추적하고, 주석이나 공백만 변경된 함수는 제외합니다. 커밋되지 않은 변경 사항은 비교하지 않습니다. 범위 표기는 `REV`, `BASE..TIP`, `BASE...TIP`을 지원합니다.

## 프로젝트 파일(.salproj)

시작 파일과 검증 범위를 팀·CI·에디터 간에 공유하려면 `.salproj` 파일에 정의합니다.

```salproj
entry "app.sal";                        // 필수. 실행할 시작 소스
checks ".";                             // 테스트와 추적에서 읽을 파일이나 폴더. 생략하면 entry
requirements "requirements.txt";        // 구현·검증되어야 할 요구사항 ID 목록
report "dist/report";                   // 선택. 빌드·검증 리포트 번들을 생성할 출력 디렉터리
report_format "both";                   // 선택. "json", "markdown", "html", "both"(기본값) 또는 "all"
```

경로는 `.salproj` 파일이 있는 디렉터리를 기준으로 해석합니다. `entry`가 위치한 디렉터리가 모듈 루트(root)가 됩니다.

```sh
salus run examples/traceability.salproj                                 # entry를 실행한다
salus build --release -o dist/app examples/traceability.salproj         # 네이티브 빌드 (report 지정 시 리포트 자동 생성)
salus build --report dist/report --report-format all examples/traceability.salproj  # build-report.{json,md,html} 및 동반 JSON 생성
salus verify examples/traceability.salproj                              # 검사 → 추적 → 세 실행기 테스트
salus verify --evidence e2e.json examples/traceability.salproj          # 외부 증적과 함께 검사 → 추적 → 테스트
salus verify --report dist/vrep --report-format all --binary dist/app examples/traceability.salproj  # verification-report.{json,md,html} 생성
salus project examples/traceability.salproj                             # 해석된 경로를 JSON으로 본다
```

`.salproj`에 `report`를 지정하거나 `--report DIR`을 전달하면 `salus build`가 `report_format`(`"json"`, `"markdown"`, `"html"`, 기본값 `"both"`[JSON+Markdown], 또는 `"all"`)에 따라 `build-report.json` / `build-report.md` 및 독립 실행형 오프라인 HTML(`build-report.html`)과 동반 파일(`audit.json`, `sbom.cdx.json`, `provenance.json`, `trace.json`)을 함께 생성합니다. 모든 기본·동반 산출물은 이식 가능한 상대 경로 및 `stdlib/salus/...` 표기와 프로젝트 대 표준 라이브러리 감사 카운트를 사용합니다(`--no-report`로 비활성화, `--verify-reproducible`로 호스트 `--release` 재현성 비교, `--strict-report`로 추적성·재현성 실패 시 빌드 실패 처리). `salus verify --report DIR`은 사례별로 실제로 실행된 엔진과 AST 비교 없이 실행된 사례 수를 기록한 테스트 결과(`tests.json`)와 동반 산출물을 묶어 `verification-report.{json,md,html}`을 생성합니다. `verify`는 CI에서 한 줄로 실행하기 좋은 명령입니다. 시작 소스를 검사하고, `requirements`가 설정되어 있으면 연결 상태를 확인한 뒤 각 사례가 지원하는 실행 엔진(기본 AST·MIR·네이티브) 간 테스트 결과를 비교합니다. 테스트가 하나도 없으면 `E_TEST_NONE` 오류로 실패합니다.

## 코드 포매팅

```sh
salus fmt app.sal                       # 서식을 맞춘 소스를 표준 출력에 쓴다
salus fmt --write app.sal               # 파일을 제자리에서 직접 포매팅해 덮어쓴다
salus fmt --check app.sal               # 바꿀 것이 있으면 종료 코드 1(CI용)
salus fmt --indent-width 2 --stdin < app.sal
```

기본 들여쓰기는 공백 4칸입니다. `--indent-width` (`1`~`16`) 또는 `--use-tabs`로 변경할 수 있습니다. 파일을 직접 덮어쓰려면 `--write` 옵션을 전달하고, 미리 보기만 하려면 생략해 표준 출력을 확인합니다.

## 대화형 인터프리터(REPL)

```sh
salus repl examples/prototype.sal
```

```text
salus> let mass = total(250[mg], 750[mg])
mass : f64[g]
salus> :type mass
f64[g]
salus> mass
1 g
salus> :own mass
mass : f64[g] (copy)
salus> :quit
```

| 입력 | 동작 |
|---|---|
| 식, `let 이름 = 식` | 식 평가 및 바인딩 유지 (끝에 `;`를 붙이면 결과 출력 생략) |
| `:type 식` | 실행 없이 타입만 확인 |
| `:own 이름` | 소유권 상태(`copy`, `owned`, `moved`, `partially moved`) 확인 |
| `:load 경로` | 모듈 검사 후 새 스코프 열기 |
| `:reset` | 바인딩 초기화 후 동일 모듈에서 재시작 |
| `:{` … `:}` | 여러 줄 입력 블록 |
| `:trace on` / `:trace off` | 태스크 스케줄 이벤트 출력 전환 |
| `:help`, `:quit` | 도움말 표시 또는 종료 |

기본 `salus repl`은 지속형 MIR VM(`--engine mir`)에서 실행되며, `--engine ast`를 전달하면 비교용 동결 AST 인터프리터를 사용할 수 있습니다. 타입이나 소유권 오류가 있는 입력은 실행하지 않습니다. 문자열과 PHI 보호 값(`Phi<T>`)의 결과는 `<masked>`로, `Secret<T>`는 `<secret>`으로 표시됩니다. `salus repl --engine native 모듈.sal`은 함수를 네이티브 코드로 컴파일한 뒤 호출하며, `:reload`로 함수 본문을 교체할 수 있습니다. [네이티브 REPL에서 함수 본문 교체하기](../usage.ko.md#네이티브-repl에서-함수-본문-교체하기)

## AI에게 코드를 맡길 때

AI에게 Salus 함수 작성을 요청할 때는 다음 세 가지를 함께 전달합니다.

1. 첫 줄에 작성할 모듈 선언 (예: `module study;`)
2. 함수 시그니처: 매개변수와 반환값의 타입 및 단위
3. 경계 조건: 끝점 포함 여부와 빈 입력 처리 방식

생성된 코드는 먼저 `salus check --library`로 검사하고, 경계값 테스트를 담은 `#[test]` 함수를 추가해 `salus test --engines=both`로 실행합니다. 프롬프트 예시와 측정 결과는 [CLI 사용법](../usage.ko.md#ai에-salus-함수-작성을-맡기기)에서 확인할 수 있습니다.
