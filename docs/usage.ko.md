# Salus 프로토타입 사용법

> **언어**: [English](usage.md) | **한국어**

프로토타입은 `.sal` 소스나 `.salproj`가 지정하는 시작 파일을 검사하고 실행합니다. 빌드에는 C++20 컴파일러(`clang++` 또는 `g++`)와 GNU Make 3.81 이상이 필요합니다. 아래 명령은 `README.md`와 `compiler/`가 있는 저장소 루트에서 실행합니다. [빌드 설정](../compiler/prototype/Makefile)

이 문서는 명령과 옵션, 검증 절차를 작업별로 자세히 안내합니다. 언어를 처음 익히거나 핵심 요약을 먼저 보려면 [사용자 안내서](guide/README.ko.md)와 [예제 모음](../examples/README.ko.md)부터 확인하시기 바랍니다.

### 빠른 목차

- **검증과 품질**: [한 번에 검증하기](#한-번에-검증하기) · [올리기 전 로컬 확인](#올리기-전-로컬-확인) · [위해 통제 검증](#위해-통제-하나를-검증하기) · [커버리지](#컴파일러-소스-커버리지-측정하기) · [변이 테스트](#처리계-소스에-변이-넣어-보기) · [품질 지표](#컴파일러-품질-지표-수집하기)
- **핵심 CLI 작업**: [빌드하고 예제 실행하기](#빌드하고-예제-실행하기) · [단위 테스트](#salus-단위-테스트-실행하기) · [요구사항 추적](#요구사항과-테스트-연결-검사하기) · [커밋 변경 영향](#커밋-사이의-변경-영향-분석하기) · [코드 포매팅](#소스-서식-지정하기) · [REPL](#대화형-인터프리터에서-함수-시험하기)
- **디버깅·동시성·리플레이**: [MIR 디버거](#중단점에서-mir-실행-살펴보기) · [CPU job 우선순위](#cpu-잡의-우선순위와-결과-확인하기) · [스케줄 탐색](#태스크-스케줄을-탐색하고-실패를-재현하기) · [핫 리로드](#디버깅-중-함수-본문-바꾸기) · [실행 기록과 재생](#실행을-기록하고-중단점에서-다시-열기)

## 한 번에 검증하기

Python 3.9 이상에서 아래 명령을 실행하면 프로토타입을 빌드한 뒤 검증 사례별 실제 출력과 진단을 확인할 수 있습니다. 처음 검증할 때는 숫자 결과를 직접 예상해 보고, 세 가지 의료 진단에서 어떤 수정이 필요한지 읽어 보시기 바랍니다. [검증 스크립트](../tools/verify.py)

```sh
python3 tools/verify.py
```

| 검증할 동작 | 기대 결과 |
|---|---|
| 피보나치 재귀 | `match`로 기저 사례를 골라 연속 두 항을 구조체로 반환합니다. AST 실행 결과는 `fib(10) = 55`, `fib(46) = 1836311903`입니다. |
| 정수 문맥 | 정수 나눗셈, 소수점 실수 나눗셈, 오른쪽 피연산자가 `i32`인 덧셈이 차례로 `-3`, `-3.5`, `13`을 출력합니다. |
| 참·거짓 분기 | 같은 함수에 1과 0을 전달합니다. 각각 `then` 한 줄 뒤에 `return=1`, `else` 한 줄 뒤에 `return=-1`이 출력됩니다. |
| 논리 연산 | 그룹 수가 0이면 나눗셈을 건너뜁니다. 0, 3, 6을 차례로 전달하면 `false`, `true`, `false`가 각각 한 줄에 출력됩니다. |
| 패턴 분기 | 대기열 예제는 `empty`, `paused`, `ready`를 출력합니다. 마지막 패턴을 지운 사본에서는 `check`와 `run`이 4행 5열에서 누락값 `5`를 보고합니다. |
| 열거형 | `Job`의 3개 variant로 4개 결과를 출력합니다. 마지막 `Held` 분기를 지운 사본에서는 10행 5열에서 누락된 variant `Job::Held`를 보고합니다. |
| 패턴 바인딩 | 같은 필드를 담은 두 variant를 분해하고 대기 상태에서 일찍 반환합니다. 사본에서 `return`을 지우면 10행 68열에 `E_MATCH`가 발생합니다. |
| 함수 계약 | `pre` 위반은 본문 출력 전에, `post` 위반은 `body` 출력 뒤에 4행 5열에서 멈춥니다. |
| 배열 읽기 | 길이 2인 배열의 인덱스 0과 1은 각각 `5 mg`, `9 mg`을 반환합니다. 범위 오류 예제는 `before` 뒤에 5행 11열에서 멈춥니다. |
| 가드 해제 | 정상 종료와 assert 실패 모두 `body` 출력 뒤 안쪽 가드, 바깥 가드 순으로 감사 기록이 남습니다. assert 실패 예제는 그 뒤 13행 9열의 오류로 끝납니다. |
| 채널 수신 | 같은 예제가 두 스케줄에서 각각 `7`을 한 번 출력합니다. 부모의 첫 수신은 송신자 우선에서 즉시 완료되고 수신자 우선에서 대기합니다. |
| CPU job 우선순위 | `Low`, `High` 순서로 제출하면 기본 스케줄에서는 `High`가 먼저 시작합니다. 결과는 제출 순서대로 10, 100이고 채널로 받은 5를 더하면 115입니다. |
| 스코프 타임아웃 | 3틱에 자식의 가드가 `audit:drop-child`를 기록한 뒤 부모가 `timeout`을 출력합니다. 가상 시계가 5틱에 도달할 때까지 관찰되는 효과는 이 두 줄뿐입니다. |
| 원자적 저장과 읽기 | 두 태스크가 공유하는 셀의 초깃값은 0입니다. 저장을 먼저 실행하면 `main`이 1을, 읽기를 먼저 실행하면 0을 반환합니다. 두 실행 모두 표준 출력과 감사 기록은 비어 있습니다. |
| 정적 거부와 런타임 오류 | `2147483648`을 `i32`에 대입하면 `check`와 `run`이 모두 `E_TYPE`을 보고합니다. 0 나눗셈과 덧셈 오버플로는 `check`를 통과한 뒤 `run`에서 멈춥니다. 출력과 진단을 한 스트림으로도 받아 패닉 직전의 순서를 확인할 수 있습니다. |
| 단위·좌표계·환자 식별자 | 원본의 오류 위치와 `E_UNIT`, `E_SPACE`, `E_PHI`를 확인합니다. 임시 복사본에 문서의 수정을 적용하면 각각 `250 mg/s`, `0 mm`, `accepted`가 출력됩니다. |

전체 회귀 검증에는 ASan·UBSan을 지원하는 C++ 컴파일러와 `clang++`, `PATH`에 있는 Git·Cargo·rustc, 그리고 Node.js 22 이상이 필요합니다. Cargo는 첫 빌드에서 잠금 파일의 의존성을 내려받을 수 있습니다. `--full`은 기본 검증에 이어 컴파일러 C++의 clang++ 경고 검사(`lint`), CLI·CLI 계약·진단 카탈로그·예제·프런트엔드(골든 출력과 C++ 단위)·문서(안내서 예제와 설계 문서 예제의 실제 실행 포함)·M1(단위 오라클, HL7·FHIR·DICOM 테스트 세트(corpus)와 사전, HU 오라클, 시드 목록)·M2·G2 테스트, Claim Ledger 테스트와 그 변이 하네스, 위해 통제의 수용 시나리오, G1 사전 점검(dry run) 내보내기 경계, 테스트 파일 등록 검사, 새니타이저를 적용한 Salus 컴파일러의 CLI·진단 카탈로그·프런트엔드 단위·두 엔진 테스트, Rust 비교판, 자동 파일럿 사전 점검, 실제 MIR을 사용하는 디버거 어댑터, VS Code 린트와 Test Explorer 러너, 확장 모듈 단위 테스트, 검증 스크립트 자체 테스트를 실행합니다. M1에서는 프로토타입의 단위 환산·정적 거부 398건을 MIR과 네이티브 경로에서 오라클과 대조합니다. M2의 `m2-live`와 `m2-salus` 단계는 로컬 Rust와 Salus의 3개 실행 엔진에 단일 입원 및 재전송·거부 시나리오를 보내고 실제 ACK와 저장 결과를 대조합니다. `m2-network`는 로컬 TCP 연결과 테스트용 HTTP 서버로 저장 지연, 연결 중단, 응답 유실과 재전송을 재현합니다. `m2-restart`는 수신기를 강제로 종료하고 같은 SQLite 저널로 재시작해 ACK·Patient·감사를 확인합니다. G2에서는 16건을 일반 빌드와 네이티브 새니타이저 빌드로 각각 실행하고, 별도 수명 테스트에서 정상 반환·패닉 뒤의 할당 수도 검사합니다. `tests/`·`review/` 아래의 `test_*.py`는 모두 이 단계 가운데 하나이거나 `tools/verify.py`의 `UNSTAGED_SUITES`에 사유와 함께 있어야 하며, `suite-registry` 단계가 이를 확인합니다. 이 검사는 `tests/`와 `review/` 아래의 `test_*.py`만 봅니다. `.sh`·`.cpp`·`.sal` 테스트와 `editors/vscode/test/`의 `.cjs` 테스트는 대상이 아닙니다. `tests/dicom/test_dcmtk.sh`는 별도로 실행합니다. DICOM 피어 테스트(`tests/dicom/test_{echo,store,query_retrieve}.py`)는 `--full` 단계에 포함되며 `tests/dicom/requirements.txt`의 `pynetdicom`·`pydicom`이 없으면 빠짐(unavailable)으로 기록됩니다. 제외 목록에는 `review/` 아래 검토 기록의 모델 테스트 두 개만 남아 있습니다. [A01 단독 재현과 관측 파일 저장](prereg/m2-a01-equivalence.ko.md#rust와-salus의-실행-비교) · [HAPI FHIR 서버에서 확인하기](prereg/m2-a01-equivalence.ko.md#tcp와-fhir-r4로-재현하기) · [재시작 검증 명령](prereg/m2-a01-equivalence.ko.md#수신기-재시작과-재전송)

`--full`은 VS Code 확장의 `*.test.cjs` 파일 8개를 각각 한 번씩 실행합니다. 문법, 실행 설정, 탐색 테스트도 포함합니다. 처음 사용하거나 잠금 파일이 바뀌면 저장소 루트에서 아래 npm 명령으로 테스트 의존성을 설치합니다. 검증기는 편집기 단계를 선택했을 때 빌드 전에 설치 여부를 확인합니다.

```sh
npm --prefix editors/vscode ci --ignore-scripts
python3 tools/verify.py --full
python3 tools/verify.py --json > /tmp/salus-verify.json
```

`--json`은 `--full`과 함께 사용할 수 있습니다. 종료 코드 0은 요청한 자동 검증 통과, 1은 기대값 불일치 또는 회귀 명령 실패, 2는 인자·도구·빌드·입력 등 검증기가 확인한 검증 환경 오류를 뜻합니다.

`--full`은 기본적으로 필요한 도구가 없으면 오류(종료 코드 2)로 멈춥니다. 편집기 테스트를 선택했으면 빌드 전에 Node.js와 설치된 테스트 의존성을 확인합니다. Node.js 부재를 선언하면 이 검사를 건너뜁니다. Node.js가 설치된 환경에서는 누락된 npm 패키지를 설치해야 합니다. 해당 도구를 설치하지 않고 나머지 단계를 끝까지 돌려야 할 때(일상 확인, 품질 지표의 부분 기준선)는 `--allow-missing-tool 도구=사유`로 그 도구가 없다고 선언합니다. 선언할 수 있는 도구와 그 도구가 필요한 단계는 다음과 같습니다(`tools/verify.py`의 `STAGE_TOOLS`).

| 도구 | 필요한 단계 |
|---|---|
| `cargo` | `rust`, `comparison`, `pilot` |
| `rustc` | `rust`, `m2-live`, `m2-salus`, `m2-network`, `m2-restart`, `comparison`, `pilot` |
| `node` | `editor-lint`, `debug-adapter`, `test-explorer`, `editor-modules` |
| `clang++`(`SALUS_CLANGXX`) | 컴파일러 린트·헤더 검사, 네이티브 프로그램을 빌드하는 테스트, 두 새니타이저 빌드와 그 산출물을 쓰는 단계. 정확한 목록은 `tools/verify.py`의 `CLANG_STAGES`·`REGRESSION_SUITES`와 `STAGE_TOOLS`의 복수 도구 항목에 있습니다. |

```sh
python3 -IB tools/verify.py --full --json \
  --allow-missing-tool "cargo=이 기계에 Rust 도구 체인이 없다" \
  --allow-missing-tool "rustc=이 기계에 Rust 도구 체인이 없다" > /tmp/salus-verify.json
```

- 도구 부재를 선언하면 해당 단계는 사유와 함께 `unavailable`(빠짐)로 기록하고 다음 단계로 넘어갑니다. 그 산출물이 필요한 단계에는 빠진 선행 단계를 기록합니다. `native-runtime`은 `native-lifecycle-asan`과 `array-assign-and-float-range`가 쓸 새니타이저 런타임을 일반 컴파일러 옆에 만듭니다. `sanitizer-build`는 `sanitizer-*` 테스트 네 단계에서 쓸 새니타이저 컴파일러와 런타임을 별도 디렉터리에 만듭니다. 호출자가 `SALUS_BIN`을 지정해도 검증기에 등록된 Python 회귀 테스트와 자격 검증 키트는 검증 대상 빌드를 사용합니다.
- 한 단계에 필요한 도구 중 **없는 도구만 모두** 선언합니다. 가령 `m2-network`에는 `rustc`와 `clang++`가 필요합니다. `rustc`만 없으면 `rustc`만 선언합니다. 누락된 도구를 선언하지 않으면 오류로 멈춥니다.
- 성공한 Python 테스트의 건너뜀 수가 총 테스트 수 이상이면 실제로 실행한 테스트가 있는지 요약만으로 확인할 수 없습니다. 이 단계는 건수와 함께 `unavailable`로 기록합니다. 건너뜀이 총 테스트 수보다 적으면 통과 단계에 건너뜀 건수, 콘솔 `부분 건너뜀` 요약 및 JSON `partial_skip_stages`로 함께 남깁니다.
- 사유가 비었거나, 어느 단계도 요구하지 않는 도구이거나, 같은 도구를 두 번 선언했거나, 그 도구가 이 기계에 실제로 있거나, 단계를 도는 `--full`·`--fast`·`--changed`·`--ci-profile` 없이 쓰면 아무것도 빌드·실행하지 않고 `stages`의 `missing-tools` 오류(종료 코드 2)로 끝납니다. 도구가 있는 환경에서 단계를 피하는 데 이 옵션을 쓸 수 없게 하려는 것입니다.
- `--full`·`--fast`·`--changed`에서 실행한 단계가 모두 통과하고 빠진 단계가 있으면 종료 코드는 0이지만 `status`는 `incomplete`입니다(`--fast`·`--changed` 건너뜀이 함께 있으면 `selective`). 반면 명시적 `--ci-profile`(`safety-pr`·`safety-pr-sanitizers`·`track-m-reference`·`dicom-interop`·`kcenon-live`)은 필수 단계 중 하나라도 `unavailable`이면 실패 안전(fail-closed) 원칙에 따라 `status: "failed"`(종료 코드 1, `CI 프로필 실패`)로 종료합니다. `pynetdicom` 상호운용과 live `kcenon` 정적 링크 스위트는 의존성이 설치된 러너용 프로필(`dicom-interop`·`kcenon-live`)로 분리해 `safety-pr`의 `unavailable` 발생을 막습니다.
- 빠진 단계가 있는 실행은 일상 확인과 품질 지표의 부분 기준선에만 사용합니다. 검증 게이트 판정과 단계 종료 점검표의 `--full` 통과는 빠진 단계가 없는 실행(`status`가 `passed`)이어야 합니다. [결함과 변경의 처리](08-roadmap.ko.md#결함과-변경의-처리)

보고서의 `cases`에는 테스트 사례별 종료 코드와 출력, `stages`에는 실행한 단계, 테스트 건수 또는 실패 사유가 담깁니다. `git_head`는 체크아웃의 기준 커밋이며 Git 정보를 얻을 수 없으면 `null`입니다.

`recorded_technical_review`에는 시니어가 이미 승인한 테스트의 대상 커밋(`reviewed_commit`), 날짜, 기록 경로가 표시됩니다. 해당 기록을 읽을 수 없으면 값은 `null`입니다. 2026-11-18 승인은 `3ed62fa`의 결과에 적용합니다. 새 실행의 `status`는 그 실행의 테스트 결과로 정하며, 진단의 이해도와 파일럿 비교 조건에 대한 사람 판단은 `human_review: pending`으로 표시합니다. [기술 검증 승인 기록](prereg/prototype-diagnostics-pilot.ko.md#2026-11-18-시제품-기술-검증-승인)

## 올리기 전 로컬 확인

로컬 검증은 비용 순서로 세 단계로 나눠 실행합니다. 가벼운 검사는 수정할 때마다, 변경과 관련된 검사는 커밋할 때, 전체 검증은 pull request를 올리기 직전에 실행합니다.

```sh
python3 -IB tools/verify.py --fast                  # 수정할 때마다: 빌드, 검수 사례, 린트와 싼 시험
python3 -IB tools/verify.py --changed               # 커밋할 때: 바뀐 경로가 걸리는 단계만
python3 -IB tools/verify.py --changed --base main   # 비교 기준을 바꾼다(기본 origin/develop, 없으면 develop)
python3 -IB tools/verify.py --full                  # pull request 직전에 한 번: 모든 단계
```

- `--fast`는 기본 검증(빌드와 검증 사례)에 이어 `tools/verify.py`의 `FAST_STAGES`에 있는 `90`개 단계(전체 `152`개 중)만 실행합니다. 지금은 `lint`(컴파일러 C++의 clang++ 경고 검사), 프런트엔드 골든 출력·C++ 단위 테스트, 진단 카탈로그, CLI 계약, 문서 검사와 그 테스트, 설계 문법, 테스트 파일 등록 검사, M1의 테스트 세트(corpus)·사전, M2 대조, G2 감사·프로토타입 관찰, G1 사전 점검(dry run) 내보내기 경계, 도구 테스트 네 개(`coverage-tool`·`mutate-tool`·`acceptance-tool`·`quality-tool`)입니다. CLI 전체(`cli`), 예제, 안내서·설계 문서 예제의 실행, 단위 오라클, 두 엔진 대조, 주장·수용 시나리오, 새니타이저 단계, Rust 비교, M2 실행, 파일럿, 편집기 테스트, 검증 스크립트 자체 테스트는 빠지며, 빠진 단계는 출력의 `건너뜀 N개 · …` 줄과 JSON의 `skipped_stages`에 이름이 남습니다.
- `--changed`는 `기준...HEAD`의 차이, 커밋하지 않은 변경, 추적하지 않는 새 파일을 합친 경로 목록으로 단계를 고릅니다. 이름을 바꾼 파일은 옛 경로와 새 경로를 둘 다 봅니다. 단계마다 그 단계가 읽는 경로를 `tools/verify.py`의 `STAGE_INPUTS`에 적어 두었고, 바뀐 경로가 하나라도 걸리는 단계만 실행합니다. 예를 들어 `docs/` 아래의 Markdown만 바뀌면 저장소 문서를 훑는 단계(`doccheck`, `doc-tests`, `guide-examples`, `compiler-examples`)는 실행하고 컴파일러만 쓰는 단계(`cli`, 새니타이저 단계 등)는 건너뜁니다. `examples`는 `docs/usage.md`에 적힌 문구가 그대로 있는지와 그 문구의 줄·바이트 수치를 대조하므로 `docs/usage.md`나 `README.md`가 바뀌면 함께 실행됩니다.
- 불확실하면 더 많이 실행하는 쪽으로 정했습니다. `tools/verify.py`(단계 정의와 대응표가 이 파일에 있습니다), `compiler/prototype/Makefile`, Rust 비교 크레이트의 `Cargo.toml`·`Cargo.lock`, VS Code 확장의 `package.json`·`package-lock.json`이 바뀌었거나, 내용을 읽는 단계가 대응표에 없는 경로가 하나라도 있으면 아무것도 건너뛰지 않습니다. 테스트 파일의 이름만 훑는 `suite-registry`의 `tests/`·`review/`처럼 넓은 항목(`Broad`)에만 걸리는 경로도 여기에 듭니다. 그런 항목은 단계를 실행하기는 하지만 그 경로를 아는 경로로 치지 않습니다. 예를 들어 `tests/` 아래의 새 도우미, `review/` 아래의 새 디렉터리, `examples/` 아래의 `.sal`·`.md`·`.salproj`가 아닌 새 파일은 전체를 실행합니다. 그 사유는 출력의 `전체 실행 · …` 줄과 JSON의 `selection.full_reason`에 남습니다. 읽는 경로를 다 확인하지 못한 단계(`coverage-tool`·`mutate-tool`·`quality-tool`)는 늘 실행합니다. 대응표가 테스트 파일의 경로를 덮는지 보는 검사가 `verify-tests`에 있어, `tests/`·`review/`·`editors/vscode/`·`tools/` 아래가 바뀌면 `verify-tests`도 실행됩니다. 바뀐 경로가 없으면 늘 도는 단계만 실행하고, 비교 기준을 잘못 준 경우가 눈에 띄도록 출력에 `경고 · … 바뀐 경로가 없다`가, JSON에 `selection.warning`이 남습니다. 저장소 최상위의 `.vscode/`는 `.gitignore`에 넣어 편집기 설정 파일이 새 파일로 잡히지 않게 했습니다.
- `--fast`·`--changed`가 건너뛴 단계는 상태 `skipped`("건너뜀")와 사유로 남고 통과로 세지 않습니다. 실행한 단계가 모두 통과하면 종료 코드는 0이지만 `status`는 `passed`가 아니라 `selective`이고, 사람용 출력의 마지막 줄 가까이에 `선택 실행 · 건너뛴 단계 N개`가 나옵니다. 빠진 단계(`--allow-missing-tool`)도 함께 있으면 `status`는 `selective`이고 빠진 단계는 `unavailable_stages`에 따로 남습니다. `--changed`가 위 규칙으로 전체를 실행했으면 건너뛴 단계가 없어 `status`는 `--full`과 같은 `passed`·`incomplete`지만 `mode`는 `changed`입니다. `tools/quality.py`는 `mode`가 `full`인 결과만 단계 지표로 사용합니다.
- 첫 실패에서 멈추는 것, 도구 부재의 처리(`--allow-missing-tool`은 `--fast`·`--changed`에도 쓸 수 있습니다), 종료 코드는 `--full`과 같습니다. `--fast`·`--changed`·`--full`은 함께 쓰지 않고, `--hazard`는 `--full`과만 함께 씁니다. 단계를 동시에 돌리지는 않습니다. 실행 시간 상한으로 결과를 가르는 테스트가 있어 부하에 흔들리기 때문입니다.
- JSON의 단계마다 `seconds`(걸린 시간, 초)가, 최상위에 `seconds`(전체)와 `cases_seconds`(검증 사례)가 있습니다. 실행하지 않은 단계(빠짐·건너뜀)에는 `seconds`가 없습니다. 벽시계 시간이라 같은 기계의 다른 작업에 따라 달라집니다. 단계별 실측은 [컴파일러 품질 지표](prereg/toolchain-quality.ko.md#단계별-소요-시간과-단계-선택)에 있습니다.
- pull request를 올리기 직전의 마지막 확인은 `--full`입니다. `--fast`·`--changed`의 통과는 그 확인을 대신하지 않습니다. 그 밖에 `python3 -B tools/doccheck/check.py --syntax`를 실행하고, 문서나 검증 도구를 고쳤으면 `python3 -IB -m unittest discover -s tests/doc -p 'test_*.py'`와 `python3 -IB tests/verify/test_verify.py`도 실행합니다.

`lint` 단계는 `python3 -B tools/lint.py`를 실행합니다. `compiler/prototype/**/*.cpp`를 재귀적으로(`rglob("*.cpp")`) 파일마다 `clang++ -fsyntax-only`로 검사하며, Makefile의 `-Wall -Wextra -Wpedantic`에 지금 소스에서 한 건도 나오지 않는 경고를 더해 오류로 올립니다(`ENABLED`). 지금 소스가 내는 경고는 소스를 고치지 않고 보류했습니다(`WITHHELD`). `python3 -B tools/lint.py --withheld`가 보류한 경고마다 위치 수를 셉니다. 컴파일러는 `SALUS_CLANGXX`가 있으면 그 값, 없으면 `clang++`이며, 종료 코드는 경고 없음 0, 켠 경고가 나오면 1, 컴파일러 없음·컴파일 실패 2입니다. 컴파일 오류가 있는 파일은 켠 경고가 함께 나와도 2로 셉니다. 경고 목록은 Apple clang 21에서 정했습니다. 검사 전에 빈 입력을 한 번 컴파일해 컴파일러가 모르는 경고 이름을 찾고, 그 이름은 빼고 나머지로 검사하며 출력에 `이 컴파일러가 지원하지 않는 경고 N개(검사하지 않음): …`로 적습니다. `verify.py`의 `lint` 단계는 통과했을 때도 그 이름을 단계의 `unsupported_warnings`와 사람용 출력에 남깁니다. 기본 경고(`-Wall -Wextra -Wpedantic`)가 빠지거나 켠 경고 가운데 컴파일러가 아는 것이 하나도 없으면 검사하지 않은 통과 대신 종료 코드 2로 끝납니다. `tools/lint.py`는 `prototype-units`의 `tests/verify/test_verify.py`와 함께 Linux CI(`prototype-lint.yml`·`prototype-regression.yml`)에서도 실행됩니다. `clang-tidy`와 `cppcheck`는 이 기계에 두 도구가 없어 넣지 못했습니다(실행해 보지 못한 검사 구성은 넣지 않습니다).

## 위해 통제 하나를 검증하기

P0 표에서 확인하고 싶은 위해의 ID를 골라 저장소 루트에서 실행합니다. 아무 ID도 지정하지 않으면 기본 검증이 모든 테스트 사례를 실행하고 위해별로 결과를 묶습니다. [위해 분석표와 검증 ID](../spec/p0-hazards.ko.md)

```sh
python3 -IB tools/verify.py --hazard HZ-P0-06
python3 -IB tools/verify.py --hazard HZ-P0-08 --json
```

HZ-P0-06에는 3개 테스트 사례가 있습니다. `panic-cleanup`에서 작업 함수의 assert가 실패하면, `combined` 출력에는 `begin`, `audit:worker`, `audit:caller`와 10행 5열의 `E_RUNTIME`이 차례로 나옵니다. 뒤의 `after`가 나오거나 해제 순서가 바뀌면 이 통제의 결과가 `failed`가 됩니다. [패닉을 일으키는 소스](../tests/run/p0-panic-cleanup.sal)

HZ-P0-08의 JSON에서 `hazard_syntax.passed`는 1이고 `cases`에는 `nan-min-max`가 있습니다. 어느 쪽 피연산자가 NaN이든 전파되는지와 유한값 선택을 확인하는 6개 assert가 모두 성공하면 `status`는 `passed`입니다. [NaN 실행 테스트의 입력과 기대값](../tests/run/p0-nan-min-max.sal)

전체 JSON의 `hazards`에는 각 통제의 근거 주장, 테스트 파일, 실행 사례 ID와 결과가 있습니다. 연결된 테스트 사례가 통과해도 직접 실행할 사례가 없는 테스트 파일이 남으면 `partial`로 표시하고 해당 경로를 `planned_fixtures`에 담습니다. 빌드 실패로 사례를 실행하지 못하면 `not_run`, 실행 중 검증 환경 문제가 생기면 `error`입니다. 등록되지 않은 ID, 끊어진 연결, 테스트 소스의 문법 오류는 종료 코드 2와 함께 `stages`의 `hazard-links`에서 확인합니다. `--full --hazard ID`는 전체 테스트 사례와 회귀 단계를 실행하고 선택한 통제의 결과를 보여 줍니다. 사람 검토 상태는 `human_review`에 따로 기록합니다.

## 컴파일러 소스 커버리지 측정하기

컴파일러·런타임 개발 쪽의 품질 활동입니다(Salus 프로그램의 테스트 기능과는 별개입니다). clang과 같은 판의 `llvm-profdata`·`llvm-cov`가 필요하며, PATH, `xcrun -f`, macOS 명령줄 도구 경로 순으로 찾고 못 찾으면 종료 코드 2로 안내합니다. `LLVM_PROFDATA`·`LLVM_COV`로 경로를 지정할 수도 있습니다. [측정 정의와 기준선](prereg/toolchain-quality.ko.md#커버리지-측정)

```sh
python3 -B tools/coverage.py --list-suites
python3 -B tools/coverage.py --json /tmp/coverage.json
python3 -B tools/coverage.py --with-cli --exclude-test "cli:클래스.메서드=사유"
```

`compiler/prototype/build-coverage`에 계측 빌드를 만들고 기본 스위트 9개(`unit`, `golden`, `diagnostics`, `cli-contract`, `declarative-sal-runner`, `examples`, `claims`, `g2-engines`, `g2-parity`)를 실행한 뒤 스위트별 합계와 파일별 줄·분기 표를 출력합니다(약 5분). `--with-cli`는 `tests/prototype/test_cli.py`를 더해 약 7분이 더 걸립니다. 스위트가 하나라도 실패하면 수치 대신 실패한 테스트를 보여 주고 종료 코드 1로 끝납니다. 환경 때문에 실행할 수 없는 테스트는 `--exclude-test`로 사유와 함께 하나씩 빼며, 뺀 테스트는 보고서에 남습니다. 측정 대상이 아닌 파일(네이티브 런타임 전용 소스 등)은 표 아래에 사유와 함께 따로 나옵니다. 작업 디렉터리에 저장소 내용이 아닌 항목(`.gitignore`에 걸린 디렉터리 등)이 있으면 그 개수와 이름도 표 아래에 나옵니다. 디렉터리를 훑는 테스트의 수치가 그 항목에 따라 달라질 수 있기 때문입니다. `--compare 이전.json`은 수치가 이전 보고서와 같은지 보고 다르면 종료 코드 1입니다. `tools/verify.py`의 단계가 아니어서 `--full`에서는 실행되지 않습니다.

## 처리계 소스에 변이 넣어 보기

컴파일러·런타임 소스에 작은 변이(비교 연산자 바꾸기, 식 문장 지우기 등)를 하나씩 넣고 그 파일에 등록한 테스트 스위트가 잡는지 확인합니다. 작업 트리의 파일은 고치지 않고, 임시 디렉터리의 작업 공간 사본에서 변이·빌드·테스트를 수행합니다. [연산자·점수·판정 묶음](prereg/toolchain-quality.ko.md#변이-시험)

```sh
python3 -B tools/mutate.py --file ownership.cpp --list
python3 -B tools/mutate.py --file ownership.cpp --workers 4
python3 -B tools/mutate.py --file ownership.cpp --summary
```

판정 스위트가 등록된 파일(총 `8`종)은 `spatial.cpp`, `i32.cpp`, `units.cpp`, `ownership.cpp`, `cli_pkg.cpp`, `engine_checker_calls.cpp`, `mir_lower.cpp`, `mir_llvm.cpp`입니다. 결과는 `review/mutation/<파일>.json`에 변이마다 저장되고, 다시 실행하면 판정한 변이를 건너뜁니다. `--only ID`는 하나만, `--limit N`은 이번 실행의 상한, `--rerun survived`는 테스트를 더한 뒤 생존 변이만 다시 판정합니다. 환경 때문에 실행할 수 없는 테스트는 커버리지 도구와 같은 형식의 `--exclude-test 묶음:클래스.메서드=사유`로 빼며, 사유가 결과 파일에 남습니다. 스위트에 없는 테스트 이름을 주면 종료 코드 2로 멈춥니다. `--suites cli --results 다른파일.json`은 등록한 판정 스위트 대신 그 스위트 전체로 판정하는 진단용이며, 결과 파일에는 판정한 변이만 표본으로 남습니다. 잡힌 변이의 기록에는 실패한 테스트 ID가 함께 남습니다. 전수 실행은 작업자 4명으로 파일마다 약 35분 걸렸습니다. 동치 변이(equivalent mutant)로 판단한 생존 변이는 `review/mutation/equivalent.json`에 사유와 함께 적습니다. 종료 코드는 완료 0(생존 변이가 있어도 0), 원본에서 판정 스위트 실패 1, 도구·환경 문제 2, 중단(SIGINT) 130, 종료 요청(SIGTERM) 143입니다. 중단이나 종료 요청에도 작업 공간 사본의 변이를 되돌립니다. `tools/verify.py`의 단계가 아닙니다.

변이 컴파일러는 일부러 고장 낸 프로그램이므로, 테스트 중에 SIGSEGV나 SIGABRT로 종료될 수 있습니다. macOS에서는 그때마다 크래시 리포트가 `~/Library/Logs/DiagnosticReports`에 `.ips` 파일로 남고, 설정에 따라 대화 상자도 뜹니다. 변이의 판정은 테스트 결과로 하므로 이 리포트와 무관합니다. 자식 프로세스의 예외 포트를 비워 보고를 막는 방법이 알려져 있으나 이 도구는 그 방법을 쓰지 않고 리포트가 생기는 대로 둡니다. 대화 상자를 끄는 것은 사용자가 직접 정할 기계 설정입니다. 끄려면 `defaults write com.apple.CrashReporter DialogType none`, 되돌리려면 `defaults write com.apple.CrashReporter DialogType crashreport`를 실행합니다. 이 설정은 대화 상자만 바꾸며 `.ips` 파일은 계속 남습니다.

## 위해 통제의 수용 시나리오 실행하기

[P0 위해 분석](../spec/p0-hazards.ko.md)의 통제 문장을 구절로 나눠, 구절마다 컴파일러·런타임이 어떻게 거부·동작하는지를 `tests/acceptance/*.feature`의 시나리오로 3개 실행 엔진에서 실행합니다. 컴파일러·런타임 개발 쪽의 테스트이며 Salus 프로그램의 테스트 기능과는 별개입니다. 네이티브 실행에 `clang++`가 필요합니다. [지원 구문과 단계 정의](prereg/toolchain-quality.ko.md#수용-시나리오)

```sh
python3 -B tools/acceptance.py
python3 -B tools/acceptance.py --tags "@HZ-P0-07"
python3 -B tools/acceptance.py --list
```

출력은 시나리오마다 통과·실패·정의되지 않음과 실패한 단계의 실행 엔진별 실제 값, 그리고 통제별 구절의 상태입니다. 실행 근거가 없는 구절은 "근거 없음"과 사유로, 시나리오가 하나도 없는 통제는 목록으로 나옵니다. 어느 단계 정의에도 맞지 않는 문장은 실패로 셉니다. 태그에는 위해 표에 있는 `@HZ-P0-NN`만 쓸 수 있고, 없는 ID나 주장 ID(`@CL-`)는 종료 코드 2로 거부합니다. `--steps`는 단계 정의 목록, `--json 파일`은 JSON 보고서, `--salus 경로`는 다른 빌드로 실행합니다. 종료 코드는 통과 0, 실패 1, 입력·환경 문제 또는 실행한 시나리오 0건이면 2입니다. `python3 tools/verify.py --full`의 `acceptance` 단계가 같은 시나리오를 실행합니다.

## 컴파일러 품질 지표 수집하기

컴파일러·런타임 테스트 활동의 결과(스위트별 실패, 커버리지, 변이 점수, 미해결 이상, Claim 상태, 문서 예제, 수용 시나리오 등)를 한 표로 모읍니다. 커버리지·변이·전체 회귀는 다시 돌리지 않고 `review/quality/`·`review/mutation/`의 결과 파일과 주어진 `verify.py` 결과를 읽습니다. [지표 정의와 출처](prereg/toolchain-quality.ko.md#지표-정의와-수집-명령)

```sh
python3 -B tools/quality.py
python3 -IB tools/verify.py --full --json > /tmp/verify.json
python3 -B tools/quality.py --verify-json /tmp/verify.json --json /tmp/quality.json
python3 -IB tools/quality.py --gate --verify-json /tmp/verify.json
python3 -B tools/quality.py --compare review/quality/quality-<이전 커밋>.json
python3 -B tools/quality.py --verify-json /tmp/verify.json --save-baseline
```

`--gate`는 테스트 파일 등록, 문서 자체의 오류, 안내서 예제와 실행한 수용 시나리오를 검사합니다. 먼저 `make -C compiler/prototype`으로 최신 빌드를 준비합니다. `--verify-json` 또는 `--run-verify`를 함께 쓰면 HEAD의 전체 회귀 결과도 모든 단계와 테스트 사례가 빠짐없이 통과해야 합니다. 판정에 실패해도 요청한 보고서를 쓰고 종료 코드 1을 반환합니다. 잘못된 입력이나 출력 경로는 종료 코드 2로 처리합니다. 입력과 JSON·Markdown 출력에는 각각 다른 파일을 지정합니다. [품질 게이트 범위](prereg/toolchain-quality.ko.md#품질-게이트)를 참고하시기 바랍니다.

표의 상태 칸은 출처 커밋이 HEAD면 "측정", 오래된 결과 파일이면 "낡음", 출처가 없으면 "측정 없음"입니다. 이상 목록과 Claim Ledger의 표 형식이 어긋나면 일부만 세지 않고 종료 코드 2로 끝납니다. `--run-verify`는 전체 회귀를 지금 돌려 그 결과를 쓰고(시간이 오래 걸립니다), `--no-commands`는 문서 예제 검사·수용 시나리오·테스트 파일 등록 검사도 돌리지 않습니다. `--compare 이전.json`은 오르고 내린 값과 상태 변화를 보여 줄 뿐 판정은 하지 않습니다. 커밋 전 변경이 있으면 결과의 `dirty`와 표 머리에 적습니다. `--save-baseline`은 기준선을 `review/quality/quality-<커밋>.json`·`.md`로 저장하며, 작업 트리가 깨끗하고 HEAD의 verify 결과에 실패·오류가 없으며 그 단계 목록이 `tools/verify.py`의 단계 정의와 맞을 때만 받습니다(환경 제한으로 실패한 실행은 기준선으로 세지 않습니다). verify를 `--allow-missing-tool`로 돌려 빠진 단계가 있으면, 빠진 단계마다 사유가 있을 때 "부분 기준선"으로 받고 표 머리의 `부분 측정: 빠진 단계 N개(…)`와 JSON의 `partial`·`unavailable_stages`에 남깁니다. 빠진 단계에서 오는 지표(실행 엔진 간 비교, 새니타이저 등)는 측정 없음입니다. `--compare`는 두 결과의 빠진 단계 집합이 다르면 그렇게 적습니다. 기준선 1회차는 `8a85a6e`의 부분 기준선(`review/quality/quality-8a85a6e.md`)입니다. `tools/verify.py`의 단계가 아닙니다.

## 빌드하고 예제 실행하기

VS Code용 **Salus** 확장은 플랫폼별 VSIX에 인터프리터와 컴파일러를 포함합니다. 신뢰한 창에서 `examples/prototype.sal`을 열고 오른쪽 위 **▶ 현재 파일 실행**을 누르면 터미널에 `1 g`, `0 mm`, `accepted`가 표시됩니다. **… → 실행 방식 선택 후 실행**에서 이번 실행에 쓸 AST·MIR 인터프리터 또는 네이티브 컴파일러를 고릅니다. **네이티브 빌드**는 소스 옆 `.salus-build/`에 실행 파일을 만듭니다. 저장 전의 오류는 **문제** 패널에서 확인합니다. [확장 설치와 실행기 설정](../editors/vscode/README.ko.md)

편집기에서 **Ctrl+F5**는 설정의 `salus.run.engine`에 따라 AST·MIR 인터프리터 또는 네이티브 실행 파일로 프로그램을 시작합니다. 같은 예제를 반복해 실행할 때는 **… → 프로젝트 실행 구성에 추가**에서 엔진을 고릅니다. **실행 및 디버그** 목록에서 해당 구성을 선택하면 다른 파일을 편집하고 있어도 같은 예제를 시작합니다. 팀에서 공유할 시작 파일과 실행 방식은 `.vscode/launch.json`에 저장됩니다. [프로젝트 실행 구성 예제](../editors/vscode/README.ko.md#프로젝트의-시작-파일과-실행-방식-지정하기)

같은 예제를 터미널에서 실행하려면 저장소 루트에서 프로토타입을 빌드합니다.

```sh
make -C compiler/prototype
compiler/prototype/build/salus --help
compiler/prototype/build/salus check examples/prototype.sal
compiler/prototype/build/salus run examples/prototype.sal
```

`check`는 파일 전체를 정적으로 검사합니다. 성공하면 출력 없이 종료 코드 0을 반환합니다. 편집기처럼 표준 입력으로 소스를 전달할 때는 `salus check --stdin NAME`을 사용합니다. `NAME`은 진단에 표시할 이름입니다. `NAME`이 `dir/app.sal`이나 절대 경로처럼 디렉터리를 포함하면 표준 입력의 소스를 시작 소스로 삼고 로컬 import는 그 디렉터리에서 읽습니다([모듈](#여러-파일을-모듈로-나누어-호출하기)). `run`은 같은 검사를 거친 뒤 `main`을 실행합니다. 위 예제의 출력은 다음과 같습니다.

```text
1 g
0 mm
accepted
```

첫 줄은 250 mg과 750 mg을 더해 그램으로 환산한 값입니다. 둘째 줄은 RAS 점을 LPS 좌표계로 변환해 같은 위치의 두 점 사이에서 잰 거리입니다. 마지막 줄은 보호된 식별자를 담지 않은 로그 메시지입니다. [예제 소스](../examples/prototype.sal)

### .salproj로 프로그램과 검증 자료 공유하기

한 파일은 `salus run hello.sal`로 실행한다. 같은 진입점과 검증 범위를 팀·CI·VS Code에서 공유하려면 원하는 이름으로 `.salproj`를 만든다. 다음은 저장소의 실행 가능한 예제다. [배치 크기 프로젝트](../examples/traceability.salproj) · [구현과 테스트](../examples/traceability.sal)

```salproj
entry "traceability.sal"; // 프로젝트 파일의 폴더를 기준으로 시작 소스를 찾는다.
requirements "traceability.requirements.txt"; // 목록의 ID를 소스의 구현·테스트와 대조한다.
// checks를 생략했으므로 trace와 test는 위 시작 소스를 검사한다.
```

| 지시어 | 의미 |
|---|---|
| `entry` | 실행할 `.sal` 파일. 필수다. |
| `checks` | 테스트와 요구사항 추적에서 읽을 `.sal` 파일 또는 디렉터리. 생략하면 `entry`를 사용한다. 예를 들어 `checks ".";`는 프로젝트 폴더 아래의 소스를 검사한다. |
| `requirements` | 한 줄에 한 개씩 쓴 요구사항 ID 목록. 위험 통제 ID와 연결된 위해는 소스의 `#[risk_control]`에서 읽는다. |
| `runtime_backend` | 선택적 네이티브 런타임 백엔드(`"standalone"` 또는 `"kcenon"`). |
| `kcenon_adapters` | `runtime_backend "kcenon";` 사용 시 링크할 선택적 `kcenon` 어댑터 목록(예: `"pool,observability,network,pacs"`). |
| `report` | 빌드·검증 보고서 산출물(`build-report.{json,md,html}`)을 출력할 디렉터리. |
| `report_format` | 보고서 출력 형식(`"json"`, `"markdown"`, `"html"`, `"both"`, `"all"`). |

상대 경로의 기준은 `.salproj`가 있는 디렉터리다. 지시어는 순서에 관계없이 한 번씩 쓸 수 있고, 공백이나 한글이 포함된 경로는 큰따옴표 안에 쓴다. `salus project`는 해석된 경로를 JSON으로 출력한다. 다음 명령은 저장소 루트에서 실행한다.

```sh
compiler/prototype/build/salus project examples/traceability.salproj
compiler/prototype/build/salus run --engine mir examples/traceability.salproj
compiler/prototype/build/salus verify examples/traceability.salproj
```

실행 결과는 `true`다. `verify`는 진입점을 정적으로 검사하고, `requirements`가 있으면 구현·테스트의 연결을 확인한 뒤 AST·MIR·네이티브의 테스트 결과를 대조한다. 검증에는 하나 이상의 `#[test]`가 필요하며 실패한 단계의 종료 코드가 반환된다. 예제는 `2 IDs, 0 issues`와 `2 passed, 0 failed, 0 errors`를 보고한다. 네이티브 대조에는 `clang++`가 필요하다. `check`, `build -o 경로`, `test`, `trace`에도 같은 프로젝트 파일을 넘길 수 있다. `checks`의 각 소스는 독립된 프로그램으로 실행하되, 로컬 import는 모두 `entry`의 디렉터리에서 찾는다. [여러 파일을 모듈로 나누기](#여러-파일을-모듈로-나누어-호출하기)

같은 프로젝트에서 무엇을 확인할지에 따라 명령을 고른다.

| 확인할 내용 | `salus` 뒤에 쓸 인수 | 성공 결과 |
|---|---|---|
| 선언 자체가 문법에 맞는지 | `project --check examples/traceability.salproj` | 출력 없이 0. 대상 파일은 후속 소스 검사나 실행에서 연다. |
| 진입 소스가 타입 검사를 통과하는지 | `check examples/traceability.salproj` | 출력 없이 0 |
| 대상 테스트와 위치 | `test --list --json examples/traceability.salproj` | JSON의 `cases`에 두 함수 |
| ID별 구현과 검증 함수 | `trace --json examples/traceability.salproj` | `rows`에 요구사항과 위험 통제, 빈 `errors` |

알 수 없거나 중복된 지시어는 `E_PROJECT`로 표시된다. `run`이나 `verify`에서 `E_PROJECT_IO`가 나오면 프로젝트 파일 경로를 확인한다. `E_TRACE_IMPLEMENTATION`은 해당 요구사항 ID의 구현이 누락되었을 때, `E_TEST_NONE`은 선택한 범위에 테스트가 없을 때 나온다. 언어 저장소 전체의 회귀 결과는 `python3 -IB tools/verify.py --full --json`으로 생성한다. [진단과 종료 코드](../spec/diagnostics.ko.md#프로젝트-파일과-검증-진단)

### 여러 파일을 모듈로 나누어 호출하기

시작 소스가 `import dose.rate;`를 쓰면 시제품은 시작 소스가 있는 디렉터리(모듈 뿌리)에서 `dose/rate.sal`을 읽는다. 그 파일은 `module dose.rate;`를 선언해야 하고, 같은 뿌리에서 다른 모듈을 다시 가져올 수 있다. 저장소 예제는 시작 소스 하나와 `dose/` 아래 모듈 다섯 개로 이루어진다. `rate`와 `limit`가 함께 가져오는 `round`, 시작 소스와 `limit`가 함께 가져오는 `order`는 한 번만 읽는다. [시작 소스](../examples/modules/app.sal) · [프로젝트 파일](../examples/modules/infusion.salproj)

```text
examples/modules/
├── infusion.salproj         entry "app.sal"; checks "."; requirements …
├── app.sal                  module app;        import dose.rate; import dose.limit; import dose.order; import dose.pump;
└── dose/
    ├── rate.sal             module dose.rate;  import dose.round;
    ├── limit.sal            module dose.limit; import dose.round; import dose.rate; import dose.order;
    ├── order.sal            module dose.order; (공개 구조체 Order·Label, 공개 열거형 Verdict)
    ├── pump.sal             module dose.pump;  import dose.rate; (스코프·CPU 잡·채널·기한·원자 변수)
    └── round.sal            module dose.round;
```

```sh
compiler/prototype/build/salus run examples/modules/app.sal
compiler/prototype/build/salus run --engine mir examples/modules/app.sal
compiler/prototype/build/salus build -o /tmp/infusion examples/modules/infusion.salproj && /tmp/infusion
compiler/prototype/build/salus verify examples/modules/infusion.salproj
```

세 실행 방식이 같은 열세 줄을 출력하고, 표준 오류에는 `dose.pump`의 센서 두 개가 끝날 때 남긴 `audit:sensor 1 stopped`와 `audit:sensor 4 stopped`가 한 번씩 나온다. `verify`는 모듈에 나뉜 구현과 시작 소스의 테스트를 같은 요구사항 ID로 대조한 뒤 `5 IDs, 0 issues`와 `6 passed, 0 failed, 0 errors`를 보고한다.

```text
250 mL over 120 min
125 mL/h
within the pump limit
25
accepted at 125 mL/h
1000 mL/h exceeds 500 mL/h
nothing to infuse
17
true
segments 125, 1000 mL/h
pressure 40, 90 at tick 4
high pressure 1
true
```

예제는 모듈을 통째로 가져오므로 `rate::ml_per_hour(...)`처럼 import 이름의 마지막 성분을 붙여 부른다. 함수는 기본적으로 모듈 비공개이며, 다른 모듈에서는 `export fn`만 부를 수 있다. 이 예제의 한정자 없는 호출은 각 파일의 `describe`를 찾는다. 이름을 선택해 가져오는 법은 아래에 나온다. 진입점은 시작 소스의 `main`이며, 가져온 모듈의 `main`과 `#[test]`는 그 역할을 대신하지 않는다. `std`·`med`로 시작하는 import는 내장 라이브러리 이름이라 파일에서 찾지 않는다.

마지막 성분이 같은 두 로컬 모듈은 `import clinic.rate as clinic_rate;`와 `import lab.rate as lab_rate;`처럼 구별한다. 이 파일에서는 `clinic_rate::`와 `lab_rate::`를 쓰고, 파일 이름(`clinic/rate.sal`, `lab/rate.sal`)과 각 파일의 `module` 선언은 그대로다. 별칭을 붙인 import는 원래 마지막 성분을 한정자로 추가하지 않는다. 별칭은 같은 파일의 다른 import, 내장 이름 공간, 로컬 구조체·열거형 이름과 겹칠 수 없다. 한 모듈을 여러 별칭으로 가져와도 선언과 타입의 식별은 같다. 별칭의 이름을 바꾸면 디버거 세션을 다시 시작한다.

다른 모듈의 `export struct`·`export enum`도 같은 한정자로 쓴다. 예제의 `app.sal`은 `order::Order { volume_ml: 500, minutes: 30 }`로 처방을 만들어 `limit::judge`에 넘기고, 돌려받은 `order::Verdict`를 `order::Verdict::TooFast { rate, maximum }` 같은 패턴으로 나눈다. 두 파일이 각자 `dose.order`를 가져와도 `order::Verdict`는 `dose/order.sal`의 선언 하나다. 반대로 이름과 필드가 같아도 다른 모듈의 선언은 다른 타입이며, 섞어 쓰면 `E_TYPE` 진단이 두 정의 모듈과 행을 알려 준다. `order::Label`처럼 비공개 필드가 있는 타입은 그 모듈의 `order::label(17)`이 만들고, `app.sal`은 공개 필드 `order_id`만 읽은 뒤 값을 `order::genuine`에 넘긴다. 비공개 필드를 읽거나 리터럴로 채우거나, 비공개 타입이 드러나는 공개 함수·필드·변형 페이로드를 다른 모듈에서 쓰면 그 위치에서 `E_MODULE_PRIVATE`다. 다른 모듈을 거쳐 받은 값은 타입 모듈을 가져오지 않아도 다루지만, 타입 이름·리터럴·변형을 직접 쓰려면 그 모듈을 직접 가져와야 한다. [문법 규칙](02-syntax.ko.md#212-모듈-패키지-가시성)

진단은 원인이 있는 파일의 행·열을 가리키고, 정적 오류가 있으면 프로그램 출력 없이 종료 코드 1로 끝난다. 예를 들어 `app.sal`에서 `limit::maximum()`을 부르면 호출 위치에 `E_MODULE_PRIVATE`가, `dose/round.sal`의 타입 오류는 그 파일의 위치에 `E_TYPE`이 나온다. 가져온 모듈 안의 `pre` 위반이나 오버플로도 세 실행 방식에서 같은 모듈 경로로 보고한다. `test --json`의 실패 항목은 행·열을 테스트 함수에 두고 실제 위치를 `origin`에 담는다. [모듈 진단 목록](../spec/diagnostics.ko.md#로컬-모듈-진단)

`test`와 `trace`는 받은 범위에 따라 모듈 뿌리를 정한다. 파일을 주면 그 파일의 디렉터리, 디렉터리를 주면 그 디렉터리, `.salproj`를 주면 `entry`의 디렉터리다. 각 소스의 테스트와 추적 표지는 그 소스에서만 모으고, 가져온 모듈은 검사만 한다. 그래서 `test examples/modules`는 여섯 테스트를 찾지만, 다른 모듈을 가져오는 `dose/rate.sal`을 파일 하나로 주면 `dose/dose/round.sal`을 찾지 못해 `E_MODULE_NOT_FOUND`가 난다. `check --library --project examples/modules/infusion.salproj examples/modules/dose/rate.sal`처럼 `--project`를 주면 `check`도 프로젝트 `entry`의 디렉터리를 모듈 뿌리로 쓴다.

`test --project FILE.salproj 대상`은 실행 범위를 넓히지 않고 모듈 뿌리만 프로젝트에서 가져온다. `대상`은 그 프로젝트의 `entry`이거나 `checks` 범위 안의 파일·디렉터리여야 하며, 실행하는 소스와 `--filter`·`--verifies`로 고른 테스트는 `대상`의 것뿐이다. 예를 들어 `test --project examples/modules/infusion.salproj --filter rounds_half_up examples/modules/dose/round.sal`은 그 테스트 하나만 `examples/modules`를 뿌리로 실행한다. 같은 방식으로 `dose/rate.sal`처럼 다른 모듈을 가져오는 checks 파일도 하나만 골라 실행할 수 있고, 다른 checks 파일에 같은 이름의 테스트가 있어도 그 테스트는 실행하지 않는다. 프로젝트에 속하지 않는 대상, `.salproj` 대상과의 조합, `.salproj`가 아닌 `--project`는 실행 전에 종료 코드 2로 거부한다. 선언을 읽지 못하면 `E_PROJECT_IO`·`E_PROJECT`를 보고서의 `errors`에 담는다. `.salproj`를 대상으로 주는 기존 방식은 그대로 `checks` 전체를 실행한다.

저장하지 않은 편집 내용은 `check --stdin 저장경로`로 검사한다. 컴파일러는 표준 입력의 버퍼를 시작 소스로 쓰고 디스크의 시작 파일은 다시 읽지 않으며, 로컬 import는 `저장경로`의 디렉터리(또는 `--project`의 뿌리)에서 디스크의 파일을 읽는다. 가져온 모듈의 진단은 그 모듈의 경로와 행·열로 나온다. `--stdin editor.sal`처럼 디렉터리 없는 이름에는 모듈 뿌리가 없으므로, 현재 작업 디렉터리를 대신 쓰지 않고 로컬 import 행에서 `E_MODULE_UNSUPPORTED`로 거부한다.

```sh
compiler/prototype/build/salus check --stdin "$PWD/examples/modules/app.sal" < examples/modules/app.sal
compiler/prototype/build/salus check --library --project examples/modules/infusion.salproj \
  --stdin "$PWD/examples/modules/dose/rate.sal" < examples/modules/dose/rate.sal
```

가져온 모듈 안에서도 태스크 연산을 시작 소스와 같은 규칙으로 쓴다. `dose/pump.sal`의 `monitor`는 `task::scope`에서 `spawn_parallel`로 두 구간의 속도를 계산하고 `join_next`로 제출 순서대로 받는다. 이어서 `task::timeout_at(deadline, …)` 안에서 센서 태스크 두 개를 `spawn`하고, `channel::bounded(2)`로 값을 받으며, `time::now()`와 `AtomicI32`의 `load`·`store`를 쓴다. `monitor(5)`는 두 센서를 모두 받고, 시작 소스의 테스트가 부르는 `monitor(3)`은 시각 4의 센서를 기한에서 취소한다. 다섯 `--schedule` 순서, 네이티브 워커 수(`--job-workers 0`, `--job-workers 2`)와 워커별 선호 등급 순서(`--job-worker-order Low,High`)를 바꿔도 출력이 같고, 소멸자 감사는 센서마다 한 번이다. 효과 규칙도 모듈을 건너 그대로다. 채널 생성(`channel::bounded`), `AtomicI32`의 생성·`load`·`store`, `time::now()`는 그 자리에서 실행되므로 동기 함수와 소멸자에서도 쓸 수 있다. 예를 들어 가져온 모듈의 동기 `export fn`이 채널과 원자 변수를 만들고 7을 저장해 읽은 값에 `time::now()`를 더해 시각 0에 7을 돌려주며, 그 함수의 지역 값 소멸자가 `time::now()`를 읽어 `trace::audit`로 한 번 기록하는 것은 세 방식 모두 실행된다. 기다림이 필요한 연산, 곧 `task::scope`·`task::timeout_at` 열기, `s.spawn`·`s.spawn_parallel`, `.await`(채널 송수신, `time::sleep_until`, `s.join_next()`)는 `async fn` 본문에서만 쓸 수 있고 동기 함수와 소멸자에서는 `E_TYPE`이다. 계약식과 `assert` 술어는 채널을 만들거나 원자 변수·시계를 직접 읽을 수 없고, 이런 효과가 있는 함수를 다른 모듈을 거쳐 불러도 `E_TYPE`이다. CPU 잡으로 제출하는 함수도 출력·입력·태스크 효과가 직접이든 호출을 거쳐서든 없어야 하므로, 다른 모듈을 거쳐 시계를 읽으면 제출 위치에서 `E_TYPE`이다.

용량이 0인 채널, 음수 tick이나 기한, 수집할 잡이 없는 `join_next`, 자식 태스크와 CPU 잡의 실패, 교착 상태는 연산이 있는 모듈의 파일·행·열로 보고한다. 네이티브 실행 파일은 연결 순서의 경로 표를 담고 태스크 런타임에 (파일, 행, 열)을 넘기므로, 두 모듈의 대기 위치가 같은 행·열이어도 스케줄러가 고른 대기자의 파일을 쓴다. 실행 파일은 빌드할 때의 경로를 문자열로 담으므로 소스를 지운 뒤에도 같은 진단을 낸다. 예를 들어 `dose/pump.sal`의 `channel::bounded(2)`를 `channel::bounded(0)`으로 바꾸면 세 방식 모두 출력 열 줄 뒤에 다음 한 줄로 끝난다.

```text
examples/modules/dose/pump.sal:38:20: [E_RUNTIME] channel capacity must be positive
```

가져온 모듈은 서로 독립인 선언을 함께 둘 수 있다. 쓰지 않는 `export struct`·`export enum`이나 `async fn` 도우미가 있어도 같은 모듈의 스칼라 `export fn`은 세 실행 방식에서 실행되며, 모든 함수 본문은 쓰이지 않아도 타입 검사를 받는다. 다른 모듈의 `async fn`은 `util::fetch(1).await`처럼 부를 수 있다. 제한은 실제로 지원하지 않는 사용 위치에서만 보고한다.

#### 로컬 모듈의 공개 이름 재수출하기

`module dose.api;`의 파일 머리에 `export import dose.order.{Order, Verdict as Result};`를 쓰면, `import dose.api;`를 가진 파일에서 `api::Order`와 `api::Result`를 쓸 수 있다. `dose/order.sal`의 공개 함수·구조체·열거형을 이름으로 지정하며 `as`는 공개할 이름을 바꾼다. 재수출만 있는 파일도 라이브러리로 쓸 수 있다. 여러 단계에서 같은 이름을 다시 공개할 수 있고 어느 경로로 가져와도 원래 선언과 타입을 유지한다.

재수출은 이 모듈을 가져온 파일에 공개 이름을 제공한다. 현재 파일에서 선언을 쓰려면 `import dose.order;`로 모듈을 한정하거나, `import dose.order.{Order, Verdict as LocalVerdict};`로 그 이름만 가져온다. `import dose.order.*;`는 그 모듈의 공개 선언과 명시한 재수출을 현재 파일의 이름으로 가져온다. 선택 이름에는 자동 공개나 기본 모듈 한정자가 없다. 로컬 선언·가져온 이름·내장 이름과 충돌하면 검사에서 거부한다. 원래 모듈의 비공개 이름과 필드에는 기존 가시성 제한이 적용된다. 같은 공개 이름을 두 번 지정하거나 이 파일의 선언과 겹치면 `E_NAME`이다. 가져올 이름에 공개 함수와 공개 타입이 모두 있으면 이름이 모호해 `E_NAME`이 나온다. 와일드카드 공개 재수출(`export import p.*`)과 모듈 전체 재수출은 지원 범위 밖이다. 공개 이름이나 연결 대상을 편집하면 디버거를 다시 시작한다.

VS Code에서 **정의로 이동**은 직접 가져온 모듈의 재수출 이름을 연다. 그 이름이나 그 앞의 원래 이름에서 다시 실행하면 다음 모듈을 따라갈 수 있다. 정의 모듈도 직접 가져왔으면 함수·타입과 접근 가능한 구조체 필드의 정의를 그 파일에서 연다.

#### 연결한 프로그램의 MIR 적중 추적

`run`(또는 `run --engine mir`), `build`, `emit-llvm`의 `--trace-mir`는 로컬 모듈을 연결한 프로그램(직접 준 파일과 `.salproj` 모두)에서 적중마다 파일을 함께 적는다. 표준 오류의 한 줄은 `hit ` 뒤에 한 줄짜리 JSON 객체가 오는 형식이며, 필드는 `point`, `file`, `path`, `line`, `column` 순서다. `file`은 연결 순서의 번호로 시작 소스가 0이고, 가져온 모듈은 import를 깊이 우선으로 처음 만난 순서대로 1부터 센다. 이 순서는 탐색 보고서의 `linked.sources`와 같다. `path`는 같은 위치의 실행 오류 진단이 쓰는 경로 그대로다. 상대 경로로 실행하면 상대 경로, `.salproj`로 실행하면 프로젝트가 정한 절대 경로가 된다. 경로의 따옴표·역슬래시·줄바꿈 같은 제어 문자는 JSON 이스케이프로 쓰고, 콜론·공백과 그 밖의 UTF-8 문자는 문자열 안에 그대로 둔다. 다만 `path`의 U+0085·U+2028·U+2029는 `\u0085`·`\u2028`·`\u2029`로 쓴다. 디코드한 경로는 원래 이름과 같고, 이 문자를 줄 끝으로 보는 도구(Python `str.splitlines()` 등)도 적중 하나를 한 줄로 읽는다. 따라서 줄 자체는 JSON이 아니고, 앞의 `hit ` 네 글자를 뗀 나머지가 늘 유효한 JSON 객체 하나다. 적중은 LF로 끝나므로 표준 오류는 LF로 나누어 읽는다. 같은 경로를 담은 진단 같은 사람용 줄에는 세 문자가 그대로 남는다. 파일 시스템이 UTF-8이 아닌 경로 바이트를 허용하면 `path`에 바이트의 소문자 16진 표기를 넣고 `"pathEncoding":"hex"`를 덧붙인다. 이 필드는 그때만 나온다.

```sh
compiler/prototype/build/salus run --engine mir --trace-mir review/g2-coverage/linked/app.sal 2>&1 >/dev/null \
  | grep -E 'mir\.arithmetic.*"line":5|mir\.drop'
```

예제의 시작 소스와 두 모듈 `ward.left`·`ward.right`는 5행에 같은 `twice` 함수를 둔다. 세 덧셈은 지점·행·열이 모두 같고 파일 번호와 경로로만 구별된다. 소멸 적중은 값을 만든 위치를 가리킨다. `ward/left.sal`에서 만든 값을 `ward/right.sal`의 `keep`으로 옮기고 `app.sal`에서 해제해도 `file` 1의 7행 44열이다.

```text
hit {"point":"mir.arithmetic","file":0,"path":"review/g2-coverage/linked/app.sal","line":5,"column":18}
hit {"point":"mir.arithmetic","file":1,"path":"review/g2-coverage/linked/ward/left.sal","line":5,"column":18}
hit {"point":"mir.arithmetic","file":3,"path":"review/g2-coverage/linked/ward/right.sal","line":5,"column":18}
hit {"point":"mir.drop.normal","file":1,"path":"review/g2-coverage/linked/ward/left.sal","line":7,"column":44}
```

`unwind.sal`은 `ward/right.sal` 9행의 단언 적중, `ward/left.sal`에서 만든 값의 `mir.drop.unwind`, 소멸자 본문(`care/res.sal`)의 `mir.return`, 패닉 파일의 진단 `review/g2-coverage/linked/ward/right.sal:9:58: [E_RUNTIME] assertion failed` 순서로 끝난다. `tasks.sal`에서는 스케줄러가 고른 기한·잠들기·취소·원자 쓰기(`task.timer`, `task.cancel`, `task.seqcst-store`)가 `care/clock.sal`의 위치로, 시작 소스의 원자 읽기는 `file` 0으로 나온다. 생성된 네이티브 실행 파일은 같은 형식기로 바이트 단위까지 같은 줄을 쓰고, 경로를 실행 파일에 상수로 담으므로 소스를 옮기거나 지운 뒤에도 같다. `--trace-tasks`의 `task=` 줄, 감사, `--trace-result`, 표준 출력과 그 순서는 적중을 켜도 바뀌지 않는다. 적중을 켠 네이티브 실행 파일은 이전처럼 참조 실행기(`--job-workers 0`)만 받고, 적중 없이 빌드한 실행 파일은 기본 워커 수를 그대로 쓴다.

`--schedule-path 경로 --expect-replay 식별값`과 함께 쓰면 MIR 실행과 고정 경로 빌드가 같은 적중을 쓰고, 가져온 모듈이 바뀌었으면 적중을 쓰기 전에 거부한다. `--explore-schedules --trace-mir`는 탐색 보고서 JSON 하나를 표준 출력에, 시도한 모든 실행의 적중을 표준 오류에 따로 쓴다. 로컬 모듈이 없거나 `std.io`처럼 내장 모듈만 가져온 프로그램은 이전 형식 `hit mir.arithmetic 3:27`을 바이트 그대로 쓴다. AST 실행기(`--engine ast`)의 `--trace-mir`는 이전처럼 사용법 오류(종료 코드 2)다. 사전 등록한 단일 파일 16건(`measure.py`)과 별도로, 연결 사례 세 건은 `python3 -IB review/g2-coverage/linked.py`가 구분자 문자가 든 임시 디렉터리에서 두 엔진의 파일·지점·행·열·순서를 대조한다. [연결 사례](../review/g2-coverage/linked/app.sal) · [검사기](../review/g2-coverage/linked.py)

다음 경로는 아직 가져온 모듈의 파일을 구별하지 못하므로, 로컬 import가 있는 프로그램에 대해 `E_MODULE_UNSUPPORTED`로 거부한다. 다른 결과로 대신 실행하지 않는다.

| 경로 | 동작 |
|---|---|
| `repl`, `trace --impact` | 모듈을 읽지 않는다. 로컬 모듈의 함수 호출이나 타입·변형 표기(`order::Order`)가 있으면 그 위치에서 거부하며, 영향 분석 보고서는 완전하지 않은 것(`complete: false`)으로 표시한다. |
| `inspect`(편집기 탐색·호버) | 편집 중인 파일 하나만 본다. 서명이나 필드에 다른 모듈의 타입(`order::Order`)을 쓴 파일은 선언 정보만 보이고 검사된 타입 정보는 비어 있다. 진단은 `check --stdin 저장경로`가 모듈을 읽어 보고한다. |

로컬 모듈을 연결한 프로그램의 `run --explore-schedules` 보고서에는 `"linked":{"debugger":false,"sources":[…]}`가 붙고, 실패가 시작 소스에 있어도 `failure.file`에 실패한 파일을 적는다. `sources`는 적중의 `file` 번호 순서인 문자열 배열이다. 파일 시스템이 UTF-8이 아닌 경로 바이트를 허용하면 보고서도 엄격한 UTF-8 JSON으로 남도록 그 경로를 적중의 `pathEncoding`과 같은 소문자 16진 표기로 쓴다. 그런 `sources` 항목의 번호만 오름차순으로 `"hexSources":[1]`처럼 `linked`에 덧붙이고, `failure.file`이 16진이면 `"fileEncoding":"hex"`를 덧붙인다. 두 필드는 그때만 나오며, 유효한 UTF-8 경로만 있는 보고서와 단일 소스 보고서의 형식은 그대로다. VS Code의 탐색 목록은 16진 파일 이름을 원래 바이트로 되돌려 UTF-8이 아닌 바이트만 `\xff`처럼 보여 준다. 같은 경로와 식별값으로 MIR 실행을 재현하거나 네이티브 실행 파일에 고정하면 원래 파일의 위치로 같은 실패가 난다. 명령줄의 `salus debug`도 같은 경로·식별값을 받아 그 실패를 디버거에서 보여 준다([예제](#여러-파일-프로그램을-디버거로-따라가기)). 가져온 모듈이 바뀌면 식별값이 달라지므로 세 명령 모두 `salus: replay source has changed`로 거부한다.

협상하지 않은 보고서의 `"debugger":false`는 이전 버전과 바이트가 같다. 그 값을 보고 탐색 결과를 디버거 없이 재현하는 이전 편집기 확장을 위한 것이다. 소스 목록 판 1을 이해하는 클라이언트는 `--fingerprint --debug-sources 1`(순서 무관)을 덧붙여 묻고, 연결한 프로그램의 보고서에서 `"linked":{"debugger":true,…}`를 받는다. 바뀌는 바이트는 그 값 하나이고 실행 횟수·결과·해시(fingerprint)·`failure`·진단·종료 코드(0·1·3)와 탐색 중 프로그램 출력·감사의 억제는 같다. 단일 소스 보고서는 협상해도 바이트가 같다. `true`는 보고서의 경로·해시(fingerprint)를 `salus debug --schedule-path 경로 --expect-replay 식별값 [--input FILE]`이 로더가 읽은 파일 묶음으로 고정해 재생한다는 약속이므로 늘 `--fingerprint`와 함께 쓴다. MIR(기본 엔진)과 AST 탐색은 같은 경로 토큰·결합 fingerprint·보고서를 내므로 어느 엔진으로 탐색해도 같은 MIR 디버거가 재생한다. `--fingerprint`가 없으면 `--debug-sources requires --fingerprint`, 탐색이 아니면 `--debug-sources requires --explore-schedules`, 판이 1이 아니면 `unsupported --debug-sources protocol (this salus supports 1)`, 반복하거나 값이 없으면 `unknown, incomplete or repeated option '--debug-sources'`이고 모두 종료 코드 2다. `debug`·`build`·`emit-llvm`은 이 옵션을 받지 않는다. 기록 메타데이터의 `replay R.salrec --info --debug-sources 1`은 같은 판 번호를 쓰는 별개의 문법이다. 현재 버전 이전의 컴파일러는 이 옵션을 소스를 읽기 전에 `salus: unknown, incomplete or repeated option '--debug-sources'`와 사용법, 빈 표준 출력, 종료 코드 2로 거부한다. VS Code 확장은 이 협상을 먼저 묻고, 그 거부일 때만 이전 `--fingerprint` 탐색으로 돌아간다. [편집기에서 열고 저장하기](../editors/vscode/README.ko.md#여러-파일-프로그램의-탐색-결과-디버그하고-저장하기)

```sh
compiler/prototype/build/salus run --engine mir --schedule-path 경로 --expect-replay 식별값 app.sal
compiler/prototype/build/salus build -o pinned --schedule-path 경로 --expect-replay 식별값 app.sal && ./pinned
compiler/prototype/build/salus debug --schedule-path 경로 --expect-replay 식별값 app.sal
```

### AI에 Salus 함수 작성을 맡기기

AI에 함수 하나를 요청할 때도 파일 첫 줄에 쓸 모듈 선언을 예시로 준다. 데이터의 단위, 함수 경계의 타입, 끝점 포함 여부를 짧게 적으면 결과를 검수하기 쉽다. 예를 들어 다음과 같이 요청할 수 있다.

> 첫 줄에 `module study;`를 쓰고 모듈 전체를 반환하라. `fn late(samples: [f64[ms]; 5], limit: f64[ms]) -> i32`는 한도 이상인 샘플 수를 반환한다. 배열 원소를 `for`로 순회하고 `main`은 생략하라.

AI가 모듈 선언을 빠뜨렸다면 VS Code의 첫 `E_SYNTAX`에서 **빠른 수정 → 모듈 선언 추가**를 선택하고, 선택된 `demo` 위에 `study`를 입력한다. 함수 본문의 타입·단위 오류는 다음 린트 결과에서 확인할 수 있다.

함수만 있는 소스는 `check --library`로 검사한다. 아래 첫 명령은 실제 첫 초안 한 개의 타입을 확인한다. 두 번째 명령은 여덟 초안에 고정 호출부를 붙여 실행 결과와 단위 오류·잡 추적까지 대조한다. VS Code에서 직접 실행할 파일을 만들 때는 `sal-main` 스니펫으로 모듈과 진입점을 함께 입력할 수 있다. [측정 결과와 시니어 수정본 비교 방법](prereg/ai-authoring.ko.md)

```sh
compiler/prototype/build/salus check --library review/ai-authoring/observed/module-line/latency-for-1/draft.sal
python3 -IB review/ai-authoring/replay.py review/ai-authoring/observed/module-line --require-pass
```

## Salus 단위 테스트 실행하기

검사할 내용을 인자 없는 `#[test]` 함수에 쓴다. 동기·비동기 함수 모두 지원한다. `void` 함수는 정상 반환하면 통과하고, `i32` 함수는 0을 반환하면 통과한다. 단언이나 계약에서 패닉이 나면 해당 테스트가 실패하고 다음 테스트를 실행한다. 테스트 파일에는 `main`을 생략할 수 있다. `run`과 `build`의 시작점은 계속 `main`이다. [두 테스트가 있는 예제](../examples/logic.sal)

```sh
compiler/prototype/build/salus test --list examples/logic.sal
compiler/prototype/build/salus test --filter zero_groups_skip_division examples/logic.sal
compiler/prototype/build/salus test --engines=both examples/logic.sal
```

마지막 명령은 `2 passed, 0 failed, 0 errors`로 끝난다. `both`는 같은 테스트를 AST, MIR, 새로 빌드한 네이티브 실행 파일에서 각각 실행한다. 표준 출력과 감사·진단 스트림의 바이트, 반환값과 패닉 위치를 대조한다. 출력이나 결과가 다르면 `E_TEST_DIFF`, 같은 단언이 세 곳에서 모두 실패하면 `E_RUNTIME`을 보고한다. 테스트마다 새 태스크 스케줄과 입력에서 시작한다. 기본 입력은 비어 있고, `--input FILE`을 주면 모든 실행에서 같은 바이트를 처음부터 읽는다.

경로를 생략하면 현재 디렉터리 아래의 `.sal` 파일을 재귀적으로 검사한다. 각 파일이 가져온 로컬 모듈은 받은 디렉터리에서 찾는다. [모듈 뿌리 규칙](#여러-파일을-모듈로-나누어-호출하기) 파일 경로나 디렉터리를 지정해 범위를 줄이고 `--filter 이름`을 반복해 여러 테스트를 고를 수 있다. `--list`는 정적 검사 후 이름과 위치를 표시한다. `--json`으로 테스트별 상태와 오류 위치를 읽을 수 있다. 종료 코드는 통과 0, 테스트 실패·소스 오류·일치하는 테스트 없음 1, 도구나 인수 오류 2다. 목록 조회는 빈 목록도 반환한다. [VS Code에서 실행하기](../editors/vscode/README.ko.md#테스트-탐색기에서-실행하기)

`salus test`는 `#[test]` 래퍼 없이 단일 파일 및 `<case>.case/main.sal` 디렉터리 형식의 선언적 테스트 픽스처도 실행합니다. 정적 오류 검증은 해당 줄 끝·단독 주석·모듈 상대 위치(`// expect-error: E_CODE[:COL] [in <relpath>:<line>[:<col>]] [부분문자열]`)로, 실행·입출력·종료 코드·패닉·감사 기록 검증은 단독 주석 `// stdin: LINE`, `// stdin-file: RELPATH`, `// expect-exit: N`, `// expect-stdout: LINE`, `// expect-stderr: LINE`, `// expect-stderr-contains: SUBSTR`, `// forbid-output: SUBSTR`, `// expect-audit: LINE`, `// expect-panic: [부분문자열]`, `// engines: ast|mir|native|both|list`로 지정하며, `// forbid-output:`은 `expect-error:`와 함께 진단 누출 방지에도 쓸 수 있습니다. `// engines:`는 항상 CLI `--engines` 선택(기본값 `mir`)과 교집합을 취하므로 일반 `salus test`는 `// engines: mir, native`·`// engines: both` 파일에서 C++ 드라이버를 요구하지 않으며, 지시어로 제외된 사례는 `E_TEST_NONE` 대신 `unsupported`로 보고하고(실행된 사례가 하나도 없으면 종료 코드 1, 다른 사례가 통과하면 0), `--json`은 사례별로 실제로 실행된 엔진을 기록합니다. [선언적 테스트 안내 및 동결 정책](../tests/ui/declarative/README.md)

## 요구사항과 테스트 연결 검사하기

`#[req("REQ-BATCH-SIZE")]`는 요구사항을 구현하는 함수에 붙인다. 위험 통제를 구현하는 함수에는 `#[risk_control("RC-CAPACITY", hazard = "HZ-OVERFLOW")]`로 통제와 위험을 함께 기록한다. 테스트 함수에 `#[test]`(또는 요구사항과 분리된 테스트 케이스 ID를 부여하는 `#[test("UT-01")]`)와 `#[verifies("REQ-BATCH-SIZE", "RC-CAPACITY")]`를 붙이면 두 ID를 같은 테스트에서 추적할 수 있다. 속성 순서는 자유롭다. ID는 영문자 또는 숫자로 시작하고 이후에는 영문자·숫자·점·밑줄·붙임표를 쓸 수 있다. 대소문자를 구분한다. 중복된 `#[test("ID")]` 이름은 `E_TRACE_DUPLICATE_TEST_ID`, 요구사항·위험 통제 ID와 충돌하는 테스트 ID는 `E_TRACE_CONFLICT`를 내며, `salus test --test-id UT-01`로 특정 테스트 케이스만 골라 실행할 수 있다. [실행 가능한 배치 크기 예제](../examples/traceability.sal)

```sh
compiler/prototype/build/salus trace examples/traceability.sal
compiler/prototype/build/salus test --list --verifies REQ-BATCH-SIZE examples/traceability.sal
compiler/prototype/build/salus test --engines=both --verifies RC-CAPACITY --json examples/traceability.sal
```

`trace`는 선택한 소스를 정적으로 검사하고 각 ID에 연결된 구현과 테스트를 파일·행·열로 표시한다. 예제에서 `REQ-BATCH-SIZE`의 테스트는 `accepts_endpoints` 하나다. `RC-CAPACITY`에는 `rejects_outside_range`도 연결된다. 세 번째 명령은 연결된 두 테스트를 AST·MIR·네이티브에서 실제로 실행한다. JSON의 각 테스트에 `verifies`와 `status`(`test_id`가 있으면 함께 포함, `--junit` XML에는 `<properties>` 포함)가 들어가고, 실패하면 진단과 위치가 함께 나온다. 검사자가 예제의 경계값과 비정상값을 확인할 때는 해당 테스트의 단언과 실행 결과를 함께 검토한다.

외부 요구사항 목록은 UTF-8 텍스트에 ID를 한 줄에 하나씩 적는다. `#` 주석 줄·중복 행·빈 줄을 허용한다. `#` 뒤에는 선택적 메타데이터 `group=F-01,F-02`, `parent=ID`, `kind=requirement|external`을 적을 수 있으며, `kind=external`은 소스 `#[req]` 대신 외부 `--evidence` 보고서로 검증하는 비-Salus·CLI 요구사항을 뜻한다. 목록에는 프로젝트에서 반드시 구현할 요구사항을 넣고, 소스에는 다른 요구사항이나 위험 통제도 추가할 수 있다. 다음 명령은 임시 목록의 두 번째 요구사항을 의도적으로 누락한 예다.

```sh
ids=$(mktemp)
printf '%s\n' REQ-BATCH-SIZE REQ-NOT-IMPLEMENTED > "$ids"
compiler/prototype/build/salus trace --requirements "$ids" --json examples/traceability.sal
rm "$ids"
```

`REQ-NOT-IMPLEMENTED`에는 `E_TRACE_IMPLEMENTATION`과 `E_TRACE_TEST`가 나오며 추적 명령의 종료 코드는 1이다. `E_TRACE_PUBLIC`은 `#[req]`가 없는 공개 구현 함수를, `E_TRACE_CONFLICT`는 같은 ID에 붙인 서로 다른 종류·위험·상위 ID나 테스트 ID 충돌을 가리킨다. `--evidence FILE.json`(`salusEvidence: 1`과 `test_id`·`status`·`verifies[]`·선택적 `function`이 담긴 `results[]` 배열)을 `salus trace`나 `salus verify`에 여러 개 넘겨 외부 E2E·CI 게이트 증적을 합산할 수 있다. 미등록 ID 검증은 `E_TRACE_EVIDENCE_UNKNOWN_ID`, 잘못된 JSON은 `E_TRACE_EVIDENCE`, 실패한 외부 증적은 `E_TRACE_EVIDENCE_FAILED`를 낸다. 디렉터리를 지정하면 각 `.sal` 모듈을 그 디렉터리를 모듈 뿌리로 삼아 검사한 후 그 파일의 ID를 모은다. 숨김 하위 폴더·`node_modules`·심볼릭 링크 항목을 건너뛴다. 소스나 목록을 모두 검사해야 전체 범위의 누락을 판정할 수 있다. 입력 오류가 있으면 JSON의 `allInputsChecked`가 `false`가 된다. 종료 코드는 정상 0, 연결·소스·목록·증적 진단 1, 잘못된 옵션·파일 접근 오류 2다.

## 커밋 사이의 변경 영향 분석하기

`salus trace --impact`는 Git에 기록된 두 버전에서 변경된 함수, 그 변경에 영향을 받는 요구사항·위험 통제와 대상 커밋에서 다시 실행할 테스트를 찾는다. macOS와 Linux에서 `PATH`에 Git이 있어야 한다. 저장소 루트에서 다음 명령을 실행한다.

```sh
compiler/prototype/build/salus trace --impact 970f286..b6912f6 examples/traceability.sal
compiler/prototype/build/salus trace --impact b6912f6 --json examples/traceability.sal
```

두 명령은 같은 커밋 쌍을 읽는다. 예제에 추가된 함수 4개와 ID 2개가 나오고 재실행 목록에는 `accepts_endpoints`, `rejects_outside_range`가 한 번씩 들어간다. 작업 사본의 소스가 대상 커밋과 같으면 `salus test --engines=both --verifies RC-CAPACITY examples/traceability.sal`로 두 테스트를 실행할 수 있다. [예제와 단언](../examples/traceability.sal)

| 입력 | 비교 기준 |
|---|---|
| `REV` | 첫 부모와 해당 커밋. 최초 커밋은 빈 트리에서 시작한다. |
| `BASE..TIP` | 지정한 두 커밋. 한쪽 이름을 생략하면 그쪽은 `HEAD`다. |
| `BASE...TIP` | 공통 조상과 `TIP`. 공통 조상이 여러 개이면 원하는 기준을 두 점 범위로 지정한다. |

파일을 지정하면 해당 경로를, 디렉터리를 지정하면 그 아래의 커밋된 `.sal` 소스들을 함께 검사한다. 다른 파일에 있는 `#[verifies]`도 찾으려면 두 파일을 포함하는 폴더를 고른다. 검사 대상은 일반 소스 파일이며 숨김 하위 폴더와 `node_modules`는 건너뛴다. 커밋되지 않은 편집과 스테이징 영역은 비교에 사용하지 않는다. [Git 커밋 비교 방식](https://git-scm.com/docs/git-diff)

JSON의 `changes`에는 함수별 이전·이후 위치, 영향받는 `ids`, 해당 함수 때문에 다시 실행할 `retest`가 있다. 최상위 `ids`에서는 두 버전의 위험 ID와 테스트 연결 유무를 볼 수 있다. 최상위 `retest`는 대상 커밋의 파일·함수별로 중복을 제거한 목록이다. 삭제된 함수는 이전 위치로, Git이 감지한 이동은 양쪽 경로로 표시한다. 함수 이름을 바꾸면 삭제와 추가로 표시한다. UTF-8로 표현할 수 없는 Git 경로는 위치의 `fileEncoding`이 `hex`이며, `file`에서 원래 경로 바이트를 복원할 수 있다.

호출 관계에는 재귀, 계약식의 호출, 소멸자 호출이 포함된다. 주석·공백·선언 위치만 바뀌면 함수를 재시험 목록에 추가하지 않는다. 모듈 이름·가져오기·구조체 배치가 달라지면 해당 모듈의 함수들을 보수적으로 포함하며, 본문이 같은 함수에는 `module`을 표시한다. 분석이 끝나면 종료 코드 0이다. 변경을 분석하는 데 필요한 소스가 구문·타입 검사를 통과하지 못하면 종료 코드 1과 그 커밋의 진단을 돌려준다. Git·리비전·경로 오류는 2다. JSON의 `complete`가 `false`이면 오류를 해결한 뒤 다시 확인한다.

## 편집 중 선언과 타입 확인하기

VS Code에서 `examples/prototype.sal`을 열고 `main`이 호출하는 `total` 위에서 **F12**를 누른다. 함수 선언에서 **Shift+F12**로 사용 위치를 확인할 수 있다. `let mass = total(...)`의 `mass`를 가리키면 컴파일러가 추론한 `f64[g]`가 표시된다. 파일의 함수와 구조체를 훑어볼 때는 탐색기의 **개요**를 연다. [편집기 사용법](../editors/vscode/README.ko.md#정의와-타입-찾아보기)

실행 진입점 없이 함수만 담은 모듈은 `salus check --library 모듈.sal`로 검사한다. 편집기에서는 해당 작업 폴더의 `salus.lint.requireMain`을 `false`로 설정하면 같은 검사를 적용한다. `salus inspect FILE` 또는 `salus inspect --stdin [NAME]`은 편집기가 사용하는 선언, 타입과 참조 위치를 버전 1 JSON으로 출력한다. 구문 오류가 있어도 경계를 찾을 수 있는 다음 선언부터 탐색을 이어 간다. 코드의 유효성 판정에는 `check`를 사용한다.

`inspect FILE`은 그 파일의 디렉터리에서 로컬 모듈을 찾는다. `FILE`에 `.salproj`를 주면 지정한 시작 소스를 본다. 디렉터리를 포함한 `--stdin NAME`은 현재 버퍼를 읽으면서 `NAME`의 디렉터리에서 가져온 모듈을 찾는다. `inspect --project FILE.salproj --stdin NAME`처럼 `--project`를 앞에 두면 그 프로젝트 시작 소스의 디렉터리에서 찾는다. 이름이 없거나 디렉터리를 담지 않은 표준 입력은 기본으로 현재 버퍼만 본다. 가져온 모듈은 저장된 정규 파일에서 읽고, 연결할 수 없으면 현재 버퍼에서 얻을 수 있는 결과를 반환한다.

버전 1 JSON의 `symbols`와 `occurrences`에 있는 기본 범위는 검사한 파일이나 버퍼의 범위다. 직접 가져온 모듈에서 정의를 찾을 수 있는 사용 위치에는 `definition`을 더한다. 대상은 공개 함수 호출, 공개 명목 타입의 표기, 구조체 리터럴의 타입 이름과 접근 가능한 구조체 필드다. 열거형 변형 경로는 이 범위 밖이다. `definition.source`는 `definitionSources`의 항목을 고르고, `definition.range`는 그 항목의 파일에서 이름의 UTF-16 범위를 가리킨다. `definitionSources`의 `path`는 모듈 뿌리 기준의 상대 경로다. `sha256`과 범위는 선두 UTF-8 BOM을 제외하고 줄바꿈을 LF로 통일한 저장본을 기준으로 한다. 언어 서버는 같은 방식으로 열린 대상 버퍼의 해시를 대조하고, 버퍼가 선두 BOM을 문자로 보관하면 첫 줄 정의 범위의 열에 한 칸을 더한다.

## 소스 서식 지정하기

저장소 루트에서 다음 명령을 실행하면 서식을 적용한 소스가 표준 출력으로 나온다. 파일을 편집기에 열어 두었다면 **문서 서식 지정**으로 같은 결과를 적용할 수 있다. 명령줄 기본 들여쓰기는 공백 4개다. [VS Code 사용법](../editors/vscode/README.ko.md#salus-문서-포매팅)

```sh
compiler/prototype/build/salus fmt examples/prototype.sal
compiler/prototype/build/salus fmt --check examples/prototype.sal
compiler/prototype/build/salus fmt --indent-width 2 --stdin < examples/guards.sal
```

`--check`는 서식이 맞으면 종료 코드 0, 변경이 필요하면 출력 없이 1을 반환한다. 구문 오류는 1과 함께 표준 오류로 위치를 알리고, 잘못된 옵션이나 읽기 오류는 2를 반환한다. `--indent-width`에는 1~16을 지정할 수 있고, 탭을 쓰려면 `--use-tabs`를 선택한다. 진입점 없는 라이브러리와 타입 검사 중인 코드도 구문이 완성되어 있으면 정렬할 수 있다.

## 대화형 인터프리터에서 함수 시험하기

VS Code에서 `examples/prototype.sal`을 열고 명령 팔레트에서 **Salus: 대화형 인터프리터 열기 (REPL)**를 선택한다. 현재 편집 내용을 저장하고 통합 터미널에 `salus>`가 나타난다. 모듈은 검사 후 로드되며 `main()`을 입력하면 진입점을 실행한다. Salus 파일을 열지 않은 상태에서 같은 명령을 선택하면 빈 세션이 열린다.

저장소 루트의 터미널에서는 다음과 같이 같은 세션을 시작한다.

```sh
compiler/prototype/build/salus repl examples/prototype.sal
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

| 입력 | 세션 동작 |
|---|---|
| 식 또는 `let 이름 = 식` | 한 번 평가하고 바인딩을 유지한다. 식 끝에 `;`를 붙이면 결과 표시를 생략한다. |
| `:type 식` / `:own 이름` | 코드를 실행하지 않고 타입 또는 정적 소유권 상태(`copy`, `owned`, `moved`, `partially moved`)를 확인한다. |
| `:load 경로` | `.sal` 모듈을 검사하고 새 바인딩 범위를 연다. 공백이 있는 경로도 따옴표 없이 입력한다. 모듈 검사에 실패하면 이전 바인딩을 계속 사용할 수 있다. |
| `:reset` | 기존 모듈에서 새로 시작한다. 이전 범위의 소멸자가 실행된다. |
| `:trace on` / `:trace off` | 태스크 스케줄과 가상 시계 이벤트 표시를 전환한다. |
| `:{` / `:}` | 두 줄 사이에 식 하나를 여러 줄에 걸쳐 작성한다. 여러 문장은 Salus 블록 `{ ... }`으로 묶는다. |
| `:help` / `:quit` | 명령 목록을 보거나 세션을 끝낸다. EOF도 세션을 종료한다. |

REPL은 기본으로 지속형 MIR VM(`--engine mir`)을 사용하며, `--engine ast`를 지정하면 비교용 동결 AST 인터프리터를 사용할 수 있다. 타입·소유권 오류가 난 입력은 실행하지 않는다. 실행 중 패닉이 발생하면 현재 바인딩을 정리하고 같은 모듈에서 다음 입력을 받는다. 함수에서 이미 수행한 입출력은 한 번만 발생한다. `io::read_line()`의 기본 입력은 비어 있다. 텍스트 파일을 사용하려면 `salus repl --input 입력.txt 모듈.sal`로 시작한다. 파일의 읽기 위치는 타입 조회와 모듈 교체를 거쳐도 유지된다.

문자열과 보호 값의 평가 결과는 `<masked>`로(`Secret<T>`는 `<secret>`으로) 표시한다. 함수·자식 태스크의 문자열 출력과 감사 이벤트에도 마스킹을 적용하며, 구조체와 배열은 타입만 표시한다. 터미널에 직접 입력하는 명령은 화면에 보인다.

### 네이티브 REPL에서 함수 본문 교체하기

macOS 또는 Linux에서 LLVM 16 이상의 `clang++`로 작은 모듈을 네이티브 코드로 시험할 수 있다. `SALUS_CLANGXX`로 `clang++` 실행 파일을 지정할 수 있다. Linux에서 임시 디렉터리가 `noexec`로 마운트되어 있으면 실행 가능한 파일 매핑을 허용하는 디렉터리를 `TMPDIR`로 지정한다. 다음 내용을 `arithmetic.sal`에 저장한다.

```salus
module arithmetic;
fn adjust(n: i32, enabled: bool) -> i32 {
    if enabled { n + 10 } else { n }
}
```

```sh
compiler/prototype/build/salus repl --engine native arithmetic.sal
```

```text
salus> :type adjust(2, true)
i32
salus> adjust(2, true)
12
```

REPL을 열어 둔 채 `n + 10`을 `n * 10`으로 바꾸어 저장한다. 이어서 다음 명령을 입력한다.

```text
salus> :reload
Native module reloaded.
salus> adjust(2, true)
20
salus> :quit
```

모듈은 진입점 `main` 없이 열 수 있다. 네이티브 프롬프트는 호출, 산술과 불리언 연산, 비교, 보간 문자열(`f"…"`)을 포함하는 식을 받는다. 예를 들어 `adjust(1 + 1, !false) + adjust(4, false)`를 입력할 수 있다. 식은 모두 검사한 뒤 실행한다. `:type EXPR`은 현재 승인된 모듈과 프롬프트 바인딩을 기준으로 식을 검사하고 타입만 표시한다. 명령을 실행하거나 저장 파일을 다시 읽거나 Clang을 실행하지 않는다.

프롬프트는 `i32`, `f64`와 `f64[단위]`, `bool`, 문자열과 보호 값, 좌표와 변환, 고정 길이 배열, `unit`을 반환하는 식을 처리한다. 예를 들어 `:type 1 + 2`는 `i32`를, `1 + 2`는 `3`을 표시한다. `:type 20[Cel] + 5[K]`는 `f64[Cel]`을, 식을 실행하면 `25 Cel`을 표시한다. `f64[1]`은 타입에 단위 표기가 남고 값은 접미사 없이 표시한다. 문자열과 보호 값의 결과는 `<masked>`로 표시한다. `unit`이나 세미콜론으로 끝나는 식은 결과를 표시하지 않는다. 세미콜론은 이미 실행한 입출력을 숨기지 않는다. 점과 좌표 변환도 결과로 표시한다. 모듈 함수의 인수 타입은 `i32`, `f64`와 `f64[단위]`, `bool`, `str`, `Phi<str>`, `PatientId`, `Point3`, `Affine`과 이러한 값의 고정 길이 배열이다. 반환 타입에는 `unit`도 쓸 수 있다. 구조체·열거형과 그 배열도 함수의 인수와 반환값으로 쓸 수 있다. 정수 범위는 반복문에 쓸 수 있다. 태스크는 이 모드의 범위 밖이다.

`text::field`, `text::field_count`, `text::byte_len`, `text::contains_only`는 함수 본문과 프롬프트의 식에서 쓴다. [문자열 패턴으로 응답 분류하기](#문자열-패턴으로-응답-분류하기)

네이티브 REPL의 `io::println`과 `log::info`는 `i32`, `f64`와 `f64[단위]`, `bool`, 일반 `str`, 점, 좌표 변환을 표준 출력에 쓰고 줄바꿈을 덧붙인다. 보간 문자열에도 수량의 단위와 좌표계를 표시한다. UTF-8과 `\0`을 포함한 일반 문자열 바이트는 그대로 쓴다. `trace::audit(label)`은 일반 `str` 레이블 식을 한 번 실행하고, 앞의 표준 출력을 내보낸 다음 표준 오류에 `audit:<masked>` 한 줄을 쓴다. REPL의 안내와 진단도 표준 오류에 나온다.

`Phi::new(text)`로 일반 문자열을 `Phi<str>`로 감싼다. 보호 값은 프롬프트에 저장하거나, 복제하거나, 모듈 함수의 인수와 반환값으로 전달할 수 있다. 시제품의 `PatientId`에는 공개 생성자가 없다. 출력·로그·감사·보간·비교·문자열 도우미·패턴에는 일반 Salus와 같은 보호 검사를 적용한다. 검사에 실패한 셀은 실행에 들어가지 않는다.

`salus repl --engine native --input FILE MODULE.sal`은 `io::read_line()`에 별도 입력 파일을 준다. 입력 파일을 열 수 없으면 세션을 시작하지 않는다. `io::read_line()`은 직전 출력을 먼저 내보내고 UTF-8 한 줄을 읽으며, 있는 줄 끝은 그대로 반환한다. EOF에서는 빈 문자열을 반환한다. `--input`을 생략하면 처음부터 EOF다. `:type`과 `:reload`는 입력을 읽지 않는다. 실행이 중간에 취소되거나 패닉이 나도 이미 읽은 부분은 되감지 않는다. 잘못된 UTF-8 줄에서는 읽기 위치에 패닉을 보고하며, 이후 호출은 다음 줄에서 계속 읽을 수 있다.

시작 소스를 직접 주거나 `salus repl --engine native FILE.salproj`로 프로젝트의 시작 소스를 연다. 로컬 모듈은 보통의 모듈 로더와 같이 시작 소스의 디렉터리에서 찾는다. 시작 소스의 함수는 `adjust(2, true)`처럼 호출한다. `import lib.rules as rules;`로 가져온 모듈의 공개 함수는 `rules::adjust(2, true)`처럼 호출한다. 공개 이름을 재수출한 경우에도 같은 한정자 표기를 쓰며 원래 정의를 실행한다. 직접 가져오지 않은 모듈의 이름과 다른 모듈의 비공개 함수는 호출할 수 없다. 연결한 프로그램의 패닉은 원래 정의가 있는 파일과 위치를 표시한다.

호출 입력의 오류는 셀의 위치와 오류 범주를 표시하며 입력한 식을 되풀이하지 않는다. 프로그램과 매니페스트의 진단은 오류를 찾는 데 필요한 파일 경로와 선언 이름을 표시할 수 있다. 네이티브 라이브러리 컴파일러의 실패는 Salus가 요약해서 보고한다.

`:reload`는 저장한 시작 소스와 의존 파일을 다시 읽고 시작 파일, 연결한 파일의 목록·순서·이름, import 별칭과 재수출, 파일별 선언을 확인한다. 같은 구조에서 새 본문을 검사하고 컴파일한 뒤 새 라이브러리를 열고 호출 진입점까지 확인한다. 다음 호출부터 새 본문을 사용한다. 인터페이스나 모듈 그래프 변경, 매니페스트·소스 읽기·구문·검사·컴파일·로드 오류가 있으면 이전 모듈을 계속 쓴다. 검사된 나눗셈 오류나 계약 위반, 호출 깊이 제한에 이른 호출은 진단을 표시하고 다음 명령을 받는다. 각 컴파일이 끝나면 임시 빌드 파일을 정리한다. 이 기능은 개발용 REPL이며 일반 `salus build` 실행 파일에는 리로드 진입점이 없다.

#### 네이티브 REPL 세션 명령

| 명령 | 동작 |
|---|---|
| `:load 경로` | `.sal` 소스나 `.salproj` 프로젝트의 검사·컴파일·로드가 모두 성공하면 해당 경로에서 새 바인딩 범위를 열고 중단점을 지운다. 이후 `:reload`는 이 경로를 사용한다. 실패하면 기존 소스와 바인딩, 중단점을 계속 사용한다. 경로에 공백이 있어도 따옴표 없이 입력한다. |
| `:reset` | 저장된 바인딩을 정리한다. 승인된 모듈과 중단점은 유지하고 디스크의 변경을 다시 읽지 않는다. |
| `:own 이름` | 저장된 바인딩의 타입과 정적 소유권 상태를 표시한다(복사 가능한 스칼라·문자열 바인딩은 `copy`, `Phi<T>` 등 non-`Copy` 바인딩은 `owned` 또는 `moved`). |
| `:{` / `:}` | 두 구분자를 각각 한 줄에 써서 여러 줄을 하나의 셀로 제출한다. 여러 문장은 Salus 블록 `{ ... }`으로 묶는다. 닫기 전에 EOF에 도달하면 셀을 버린다. |

`:load`와 `:reset` 뒤에도 프로그램 입력 파일의 읽기 위치는 이어진다. 여러 줄 셀 안의 내용은 소스로 검사하며, 오류 위치의 행·열은 셀의 첫 줄부터 센다. 이 명령들은 일반 프롬프트에서 쓴다. 호출 직전 정지에서 쓸 수 있는 명령은 정지 상태의 `:help`로 확인한다.

#### 프롬프트에서 값 보관하기

한 줄 셀에서 `let name = EXPR;`은 불변 바인딩을, `var name = EXPR;`은 가변 바인딩을 만든다. 프롬프트에는 숫자, 불리언, 문자열, 보호 값, 좌표와 변환, 고정 길이 배열을 저장할 수 있다. 선언 뒤에는 이름과 타입을 표시한다. `var`는 `=`로 바꾸고 수치에는 `+=` 같은 복합 대입을 쓸 수 있다.

```text
salus> var count: i32 = 2;
count : i32
salus> count += 3;
salus> count
5
```

같은 프롬프트 이름을 다시 선언하면 오류다. 안쪽 블록에서 같은 이름의 지역 변수를 선언하면 블록 안에서만 기존 이름을 가린다. 패턴으로 여러 이름을 선언하는 프롬프트 셀은 이 모드의 범위 밖이다. 모듈 함수에는 프롬프트 값을 인수로 전달한다.

셀 실행이 끝나면 새 바인딩과 변경한 값이 함께 반영된다. 검사나 컴파일에 실패하거나, 실행이 패닉·취소로 끝나면 셀을 시작하기 전 값이 남고 새 이름은 생기지 않는다. 이미 쓴 출력과 읽은 입력은 되돌리지 않는다. `:reload`는 성공 여부에 관계없이 프롬프트의 기존 바인딩을 유지한다. 함수 인수나 반환값의 단위, 좌표계, 변환 방향 또는 배열 길이를 바꿨다면 `:load`로 새 바인딩 범위를 연다.

정지 중인 단언이나 계약에서 사용하는 함수가 입력·출력 효과를 얻는 리로드는 거부한다. 이전 버전의 호출이 이후에 단언이나 계약에 도달했고 최신 함수에 그런 효과가 있다면, 그 함수를 실행하기 전에 셀을 중단한다.

#### 프롬프트에서 배열 다루기

리터럴 `[5[mg], 9[mg]]`과 반복 초기화 `[value; 3]`으로 배열을 만든다. 배열은 다른 배열의 원소가 될 수 있다. `.len()`은 길이를 `i32`로 반환하며 첨자는 0부터 시작한다. `for value in values`는 처음 평가한 배열을 순서대로 읽는다. `var`로 저장한 배열은 같은 타입의 배열로 통째로 바꾼다. 복사한 바인딩은 이전 배열을 유지한다.

프롬프트에서 배열 결과를 평가하면 내용 대신 `<[f64[mg]; 2]>`처럼 타입을 표시한다. 첨자로 읽은 보호 값은 `<masked>`로 표시하며 출력과 보간에 쓰면 공통 보호 검사가 거부한다. 범위를 벗어난 첨자는 해당 위치에서 패닉을 일으키고 그 셀의 바인딩 변경을 취소한다. 연결한 함수에서 발생한 패닉에는 정의 파일 경로가 표시된다.

`salus repl --engine native examples/arrays.sal`을 열고 `main()`을 실행하면 `5 mg`와 `9 mg`이 나온다. [배열 예제](../examples/arrays.sal)

#### 네이티브 REPL에서 구조체와 열거형 다루기

구조체·열거형과 그 배열은 함수나 셀 안에서 만들고, 패턴으로 분해하거나, 다른 함수에 이동할 수 있다. 소유한 인수는 중단점에서 계속 진행해 실제로 함수에 들어갈 때 이동한다. 진입 전에 취소하거나 EOF에 도달하면 호출자가 인수를 정리한다. 프롬프트에서 평가한 구조체와 열거형은 `<Job>`처럼 타입만 표시하며 셀이 끝나면 해제한다. 여러 셀에서 사용하는 `let`과 `var`에는 이동 전용 값을 보관할 수 없다.

`salus repl --engine native examples/enum.sal`에서 `io::println(describe(Job::Queued(3)))`을 입력하면 `queued 3`을 출력한다. 모듈 사이에서 같은 이름의 타입은 정의별로 구분하며, 비공개 필드와 보호 값에는 공통 검사 규칙을 적용한다. 구조체 필드나 열거형 변형의 배치가 바뀌면 `:reload`는 이전 판을 유지한다. [열거형 예제](../examples/enum.sal) · [패턴 바인딩 예제](../examples/pattern_bindings.sal)

#### 네이티브 REPL에서 소멸자 실행하기

이동 전용 값이 수명을 마치면 정의한 모듈과 이름으로 최신 승인 판의 소멸자를 찾는다. 소멸자의 도우미도 같은 판에서 실행하며 정리 도중에는 호출 중단점에 멈추지 않는다. 부모의 소멸자를 실행한 뒤 자식을 선언 또는 배열 인덱스의 역순으로 정리한다. 프롬프트의 임시 결과에 소멸자가 있으면 타입을 표시하기 전에 실행한다. 네이티브 REPL의 감사 레이블은 소멸자에서도 마스킹된다.

취소, EOF, 패닉으로 호출을 되감아도 살아 있는 값의 소멸자는 한 번씩 실행된다. 취소가 시작한 정리에서 처음 패닉이 나면 위치를 보고하며, 평소와 같이 셀의 바인딩 변경을 되돌린다. EOF나 `:quit`로 세션을 끝내는 정리에서 패닉이 나면 위치를 보고하고 종료 코드 1을 반환한다. 이미 실행한 입출력은 유지된다. 패닉으로 정리하는 중 두 번째 패닉이 나면 두 번째 위치를 보고하고 남은 소멸자 실행을 멈춘 뒤 종료 코드 1로 끝난다. 실행 중인 판의 단언이나 계약에 필요한 소멸자에 입출력 효과를 추가하는 리로드는 거부한다. [소멸자 예제](../examples/guards.sal) · [이중 패닉 예제](../examples/cleanup_panic.sal)

#### 프롬프트에서 좌표 다루기

`Point3<Lps>`와 `Point3<Ras>`는 각 축에 `f64[mm]`를 받는다. `Affine<Lps,Ras>`와 `Affine<Ras,Lps>`의 `flip_xy()`를 점에 곱하면 X와 Y의 부호가 바뀌고 Z는 그대로 남는다. 프롬프트와 모듈 함수는 같은 좌표 변환과 거리 계산을 쓴다.

```text
salus> let p = Point3::<Lps>::new(3[mm], 4[mm], 12[mm]);
p : Point3<Lps>
salus> let q = Affine::<Lps,Ras>::flip_xy() * p;
q : Point3<Ras>
salus> q
Point3<Ras>(-3 mm, -4 mm, 12 mm)
salus> q.distance(Point3::<Ras>::new(0[mm], 0[mm], 0[mm]))
13 mm
```

다른 좌표계의 점 사이에서 바로 거리를 재거나 변환에 방향이 맞지 않는 점을 넣으면 `E_SPACE`가 발생한다. cm 단위로 쓴 좌표는 `as f64[mm]`로 먼저 환산한다. [RAS와 LPS를 맞춰 거리 계산하기](#ras와-lps를-맞춰-거리-계산하기)

#### 호출 직전에서 본문 교체하기

`:break NAME`은 함수 본문이나 콘솔 식에서 `NAME`으로 들어가기 직전에 멈추는 중단점을 추가한다. 예를 들어 `:break rules::adjust`는 직접 가져온 공개 함수나 재수출로 가리키는 원래 함수를 선택한다. `rules::adjust(1 + 1)`처럼 식 전체가 해당 함수의 직접 호출이면 그 호출은 중단점을 건너뛴다. `rules::adjust(2) + 1`의 호출이나 `wrapper(rules::adjust(2))`에서 인수로 실행하는 호출은 중단점에 멈춘다. 정지 안내에는 원래 모듈과 함수 이름, 호출 깊이가 나온다. 콘솔 식 자체는 깊이를 더하지 않으므로 콘솔 식에서 들어가는 함수의 깊이는 1이다.

여러 함수에 중단점을 걸 수 있다. 별칭이나 재수출이 같은 정의를 가리키면 중단점 하나를 공유한다. `:breaks`는 원래 모듈과 함수 이름을 표시하며, 중단점을 설정한 이름이 다르면 `:clear NAME`에 쓸 이름도 함께 표시한다. `:clear NAME`은 해당 함수의 중단점을 지우고, 이름 없는 `:clear`는 전부 지운다. 중단점은 `:reload` 뒤에도 유지된다. 정지 중에도 세 명령을 쓸 수 있으며, 대기 중인 함수에 들어가려면 `:continue`를 입력한다.

멈춘 동안 파일을 저장하고 `:reload`로 새 판을 로드할 수 있다. `:continue`를 입력하면 대기하던 호출에 가장 최근에 로드한 본문으로 한 번 들어간다. 이미 진입한 함수는 기존 본문과 지역 값을 유지하고, 그 함수와 현재 콘솔 식에서 이후에 새로 시작하는 호출에는 최신 판을 쓴다. 새 판을 로드하지 못하면 마지막으로 승인한 판에서 실행을 이어 간다. 실행 중인 셀의 `assert`가 호출할 수 있는 함수가 새 판에서 입출력 등 관찰 가능한 효과를 얻으면, 이전 버전에서 이미 진입한 함수의 호출 경로까지 확인하여 리로드를 거부한다. `:cancel`은 현재 콘솔 호출 전체를 끝내고 프롬프트로 돌아간다. 취소 전에 승인한 판은 이후 호출에서 사용할 수 있다. 정지 중 `:quit`이나 EOF는 호출을 끝내고 REPL도 종료한다.

호출 직전 정지나 패닉을 알리기 전에 그때까지의 프로그램 출력을 내보낸다. 리로드, 취소, 패닉 뒤에도 이미 쓴 줄은 남으며 해당 호출에서 한 번만 출력된다. 문자열은 값을 만든 네이티브 라이브러리가 해제된 뒤에도, 그 값을 가진 호출에서 계속 사용할 수 있다.

#### 새니타이저로 리로드 검사하기

`--sanitize-native`는 네이티브 REPL이 시작, 리로드, 콘솔 식 실행에 쓰는 공유 라이브러리에 AddressSanitizer 검사를 넣는다. 이 옵션을 쓰려면 Salus도 Clang의 AddressSanitizer를 켜고 빌드해야 한다. Salus 빌드의 `CXX`와 공유 라이브러리를 만드는 `SALUS_CLANGXX`는 같은 Clang을 사용한다.

```sh
make -C compiler/prototype BUILD_DIR=build-sanitize CXX=clang++ \
  CXXFLAGS='-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all' all
SALUS_CLANGXX=clang++ compiler/prototype/build-sanitize/salus repl --engine native --sanitize-native arithmetic.sal
```

위 빌드에서 Salus의 C++ 코드는 ASan과 UBSan으로, 리로드한 LLVM 코드는 ASan으로 검사한다. Salus 언어의 패닉은 REPL에서 보고하고 다음 명령을 받는다. 새니타이저가 감지한 오류는 검사 도구의 설정에 따라 보고한다. 기존 명령줄 시나리오 전체를 같은 모드에서 검사하려면 다음을 실행한다.

```sh
SALUS_CLANGXX=clang++ SALUS_TEST_NATIVE_REPL_SANITIZE=1 \
  python3 -IB tests/prototype/test_cli.py compiler/prototype/build-sanitize/salus -k repl_native
```

## 중단점에서 MIR 실행 살펴보기

VS Code에서 `examples/prototype.sal`의 9행에 중단점을 두고 **F5**를 누른다. **F11**로 `total`에 들어가 두 인수의 값을 확인하고 **Shift+F11**로 `main`으로 돌아온다. [편집기 디버그 사용법](../editors/vscode/README.ko.md#중단점에서-값-확인하기)

터미널에서는 같은 소스를 아래 명령으로 연다.

```sh
compiler/prototype/build/salus debug examples/prototype.sal
```

프롬프트에서 `b 9`, `c`를 차례로 입력해 9행에서 멈춘 뒤 `s`를 누르면 `total` 함수로 들어간다. `locals`는 현재 프레임의 지역 변수, `bt`는 호출 스택을 표시한다. `n`으로 다음 문장, `o`로 호출자, `c`로 다음 중단점까지 진행한다. `b 13`으로 13행에 중단점을 설정하고 `d 13`으로 해제한다. 종료 명령은 `q`다. 일반 문자열과 보호된 식별자는 변수 보기에서 가려진다.

`salus debug examples/branches.sal`에서 `b 4 hit 1 if n == 0`, `c`, `locals`를 차례로 입력하면 두 번째 `sign` 호출에서 `n: i32 = 0`을 확인할 수 있다. 문법은 `b LINE [hit N|>=N|%N] [if EXPR]`이다. 조건과 횟수를 함께 지정하면 조건이 참인 방문을 센다. 예를 들어 `b 4 hit %3 if n > 0`은 세션 전체에서 매 세 번째 양수 입력에 멈춘다. [VS Code에서 조건부 중단점 사용하기](../editors/vscode/README.ko.md#특정-값이나-적중-횟수에서-멈추기)

### 공유 셀의 값을 바꾼 태스크 확인하기

`compiler/prototype/build/salus debug examples/lost_update.sal`로 시작해 아래 명령을 입력한다.

```text
b 12
c
watch cell
d 12
c
bt
c
```

12행에서 선택한 `cell`을 두 자식 태스크가 공유한다. 기본 스케줄에서는 첫 번째 쓰기가 5행 10열에서 `0 -> 1`로, 두 번째 쓰기가 그 자리에서 `1 -> 2`로 표시된다. 각 중단에서 `bt`는 작성자 `increment`와 호출자 `update`를 보여 준다. `watch`로 감시 목록과 번호를 보고 `unwatch 1`로 1번 감시를 해제한다. `c`로 실행을 끝낸다.

감시는 쓰기가 반영된 직후에 멈춘다. `--schedule-path`로 두 태스크가 모두 0을 읽는 순서를 재현하면 첫 번째 `0 -> 1`에서만 멈춘다. 이어지는 쓰기도 1이므로 그대로 진행해 원래의 단언 실패에 도달한다. [스케줄 찾는 방법](#태스크-스케줄을-탐색하고-실패를-재현하기) · [VS Code 변수 창에서 설정하기](../editors/vscode/README.ko.md#공유-값이-바뀐-줄에서-멈추기)

### 패닉 직전의 호출과 변수 확인하기

```sh
compiler/prototype/build/salus debug review/g2-coverage/sources/div-zero.sal
```

프롬프트에서 `panic on`, `c`를 입력하면 `divide` 함수의 4행, 18열에 있는 `/`에서 멈춘다. `locals`는 `value = 7`, `divisor = 0`을, `bt`는 `divide`와 이를 호출한 `main`을 보여 준다. `c`로 계속하면 원래 런타임 진단을 출력하고 종료 코드 1로 끝난다. `panic`으로 현재 설정을 확인하고 `panic off`로 해제할 수 있다. VS Code에서는 **실행 및 디버그 → 중단점 → 런타임 패닉**을 선택한다. [나눗셈 예제](../review/g2-coverage/sources/div-zero.sal) · [편집기에서 따라 하기](../editors/vscode/README.ko.md#런타임-패닉이-발생한-위치에서-멈추기)

### 여러 파일 프로그램을 디버거로 따라가기

로컬 모듈을 가져온 프로그램도 `salus debug`로 연다. 시작 소스나 `.salproj`를 주면 로더가 읽고 검사한 파일 묶음 그대로를 디버깅하며, 디버거는 이 파일들을 다시 읽지 않는다. 저장소 루트에서 다음을 실행한다.

```sh
compiler/prototype/build/salus debug review/g2-coverage/linked/app.sal
```

`ward/left.sal`과 `ward/right.sal`은 5행 5열에 같은 문장 `if n > 0 { n + n } else { 0 }`이 있고, `app.sal`은 왼쪽에 2를, 오른쪽에 3을 넘긴다. 프롬프트에서 아래를 차례로 입력한다.

```text
sources
b 1:5 if n == 3
b 3:5 if n == 3
c
bt
locals
c
```

`sources`는 소스 번호를 보여 준다. 번호는 진단과 `--trace-mir`의 `file`과 같은 로더 순서이며 0번이 시작 소스다.

```text
0 review/g2-coverage/linked/app.sal (entry)
1 review/g2-coverage/linked/ward/left.sal (module ward.left)
2 review/g2-coverage/linked/care/res.sal (module care.res)
3 review/g2-coverage/linked/ward/right.sal (module ward.right)
```

`b 소스번호:줄`은 그 파일의 줄에 중단점을 걸고, 히트 횟수와 조건도 파일마다 따로 센다. 두 조건은 같은 글자이지만 왼쪽 모듈에서는 `n`이 2라서 지나가고, 오른쪽 모듈에서만 `[breakpoint] ward.right::twice at review/g2-coverage/linked/ward/right.sal:5:5`로 멈춘다. `bt`는 `#0 ward.right::twice …/ward/right.sal:5:5`와 `#1 main …/app.sal:11:5`를, `locals`는 `n: i32 = 3`을 보여 준다. 가져온 함수 이름에는 논리 모듈 이름이 붙는다. `b 줄`과 `d 줄`은 이전처럼 시작 소스의 줄이고, `d 3:5`로 오른쪽 중단점을 지운다. 조건은 그 파일의 그 줄에서 보이는 지역 변수만 쓴다. `b 2:5 if n == 3`처럼 `n`이 없는 줄이면 `a condition name is outside the scope of this line`이다. 단계 실행(`s`, `n`, `o`), `panic on`, `watch`도 파일을 건너 같은 프레임 규칙으로 동작한다. 예를 들어 `review/g2-coverage/linked/unwind.sal`에서 `panic on`, `c`를 입력하면 `ward.right::check at …/ward/right.sal:9:58`에서 정리 작업보다 먼저 멈춘다.

일반 디버그 세션에서는 시작 소스와 가져온 모듈의 함수 본문을 고쳐 저장한 뒤 `reload`로 한 리비전에 적용할 수 있다. 이미 시작한 호출은 원래 본문으로 끝나고 이후의 호출이 새 본문을 실행한다. [여러 파일 프로그램에서 함수 본문 바꾸기](#여러-파일-프로그램에서-함수-본문-바꾸기) 이 세션을 `debug --record`로 [기록](#여러-파일-프로그램의-디버그-세션-기록하기)할 수 있고, `run --record`나 적용한 리로드 없이 끝까지 실행한 디버그 세션으로 저장한 v2 기록은 같은 디버거로 [읽기 전용 재생](#저장한-v2-기록을-디버거로-재생하기)한다.

탐색한 스케줄도 디버거에 고정할 수 있다. 아래 명령은 새 임시 디렉터리에 시작 파일이 `.salproj` 옆이 아닌 `src/`에 있는 프로젝트를 만들고, 두 태스크가 같은 0을 읽는 경로를 탐색한 뒤 그 경로와 식별값으로 디버거를 연다. 저장소의 파일과 기존 경로는 바꾸지 않는다.

```sh
SALUS=./compiler/prototype/build/salus
DEMO="$(mktemp -d "${TMPDIR:-/tmp}/salus-linked.XXXXXX")"
mkdir -p "$DEMO/src/lib"
cat > "$DEMO/src/lib/race.sal" <<'EOF'
module lib.race;

export fn increment(cell: AtomicI32) {
    let previous = cell.load();
    cell.store(previous + 1);
}

export async fn update(cell: AtomicI32) { increment(cell); }
EOF
cat > "$DEMO/src/app.sal" <<'EOF'
module app;
import lib.race;

export async fn main() -> i32 {
    let cell = AtomicI32::new(0);
    task::scope(async |s| {
        s.spawn(race::update(cell));
        s.spawn(race::update(cell));
    }).await;
    let count = cell.load();
    assert(count == 2);
    count
}
EOF
printf 'entry "src/app.sal";\n' > "$DEMO/race.salproj"
"$SALUS" run --engine mir --explore-schedules --fingerprint "$DEMO/race.salproj" > "$DEMO/report.json"
PATH_TOKEN="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["failure"]["schedulePath"])' "$DEMO/report.json")"
FINGERPRINT="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["fingerprint"])' "$DEMO/report.json")"
printf 'b 1:5 hit 2\npanic on\nc\nbt\nlocals\nc\nlocals\nc\n' |
  "$SALUS" debug --schedule-path "$PATH_TOKEN" --expect-replay "$FINGERPRINT" "$DEMO/race.salproj"
```

탐색은 실패한 경로를 찾았으므로 `…/src/app.sal:11:5: [E_RUNTIME] assertion failed`를 먼저 보고한다. 디버거는 `b 1:5 hit 2`에 따라 두 번째 방문인 작업 3의 `lib.race::increment at …/src/lib/race.sal:5:5`에서 멈추고, `locals`는 `previous: i32 = 0`을 보여 준다. 이어서 `[panic] [E_RUNTIME] assert main at …/src/app.sal:11:5`에서 `count: i32 = 1`을 확인한 뒤 종료 코드 1로 끝난다. 태스크 순서는 `--schedule ORDER`로 직접 주거나 위처럼 `--schedule-path`로 고정한 경로를 주는 둘 중 하나다. 함께 주면 `select one of --schedule, --schedule-path and --explore-schedules`와 종료 코드 2로 끝난다. `--input FILE`과 `--trace-mir`는 어느 쪽에도 덧붙일 수 있다. 결합 지문은 디버거 배너와 첫 정지 전에 확인하므로, `"$DEMO/src/lib/race.sal"`을 고친 뒤 같은 명령을 다시 실행하면 `salus: replay source has changed`와 종료 코드 2로 끝난다. 같은 탐색에 `--debug-sources 1`을 덧붙이면 보고서의 `"linked"`만 `{"debugger":true,…}`가 되고 경로·식별값은 같다. `--engine mir`를 빼고 기본 AST 엔진으로 탐색해도 같은 경로·식별값이 나와 위 디버거 명령이 그대로 재현한다. VS Code에서는 `race.salproj`나 `src/app.sal`을 열고 **태스크 스케줄 탐색**에서 패닉 항목을 고르면 같은 경로로 `src/app.sal` 11행의 패닉에서 멈추고, 저장해 두었다가 다시 열 수 있다.

VS Code에서는 각 모듈 파일에 중단점을 두고 시작 파일이나 `.salproj`에서 **F5** 또는 **현재 파일 디버그**를 실행한다. 사용법은 [편집기 문서](../editors/vscode/README.ko.md#여러-파일-프로그램-디버그하기)에 있다.

## 실행 중 표준 입력에서 읽기

`io::read_line()`은 대기 전에 표준 출력을 비우고 UTF-8 한 줄을 동기적으로 읽는다. 읽은 LF와 그 앞의 CR을 문자열에 보존한다. 빈 줄은 `"\n"`, 마지막 개행이 없는 줄은 읽은 내용, 더 읽을 바이트가 없는 EOF는 `""`를 반환한다. 잘못된 UTF-8이나 읽기 오류는 호출 위치의 `E_RUNTIME`이다. 계약과 `assert`의 조건식에서 직접 또는 함수를 거쳐 입력을 읽으면 `E_TYPE`이 발생한다. [UTF-8 유효 범위](https://datatracker.ietf.org/doc/html/rfc3629#section-4)

아래 프로그램은 입력의 첫 필드인 `검체`를 출력한다. 저장소 루트에서 실행한다.

```sh
make -C compiler/prototype
workdir=$(mktemp -d)
cat > "$workdir/field.sal" <<'SAL'
module sample;
fn main() {
    let line = io::read_line();
    io::println(text::field(line, "|", 0));
}
SAL
printf '검체|A01\n' | compiler/prototype/build/salus run --engine mir "$workdir/field.sal"
```

| 연산 | 결과 |
|---|---|
| `text::field(value, separator, index)` | 리터럴 구분자로 나눈 0부터 시작하는 필드다. 빈 필드와 마지막 빈 필드를 보존한다. 음수 또는 범위 밖의 첨자는 빈 문자열을 반환한다. |
| `text::field_count(value, separator)` | 같은 분할의 필드 개수다. 빈 원문도 필드 하나이고 빈 구분자를 주면 원문 전체가 필드 하나다. |
| `text::byte_len(value)` | UTF-8 바이트 수다. 길이와 필드 수는 `i32` 최댓값에서 멈춘다. |
| `text::contains_only(value, alphabet)` | 원문의 유니코드 스칼라 각각이 허용 문자 집합에 있으면 참이다. 빈 원문은 참이다. |

문자열 연산에 보호된 `Phi<str>`나 `PatientId`를 넘기면 `E_PHI`가 발생한다. 같은 입력을 읽는 실제 프로그램으로는 합성 A01의 메시지 유형과 환자 식별자를 검사하고 ACK를 작성하는 Salus 처리기가 있다. [A01 소스](../review/m2-equivalence/admission.sal) · [네 실행 비교 방법](prereg/m2-a01-equivalence.ko.md#rust와-salus의-실행-비교)

## 같은 소스를 MIR과 네이티브로 실행하기

함수 계약 예제는 `7 - 3`의 사전·사후조건을 검사하고 `4`를 출력한다. 아래 두 실행은 공통 타입 검사와 MIR 변환을 거친다. 첫 명령은 MIR 명령을 해석하고, 두 번째는 LLVM으로 현재 컴퓨터에서 실행할 파일을 만든다. `build`의 링커 드라이버는 macOS와 Linux용이며, opaque pointer를 지원하는 Clang(LLVM 16 이상 권장)이 필요하다. 다른 위치의 컴파일러는 `SALUS_CLANGXX`에 실행 파일 경로를 지정한다. [예제 소스](../examples/contracts.sal)

```sh
make -C compiler/prototype
salus=compiler/prototype/build/salus
workdir=$(mktemp -d)
"$salus" run --engine mir examples/contracts.sal
"$salus" build -o "$workdir/contracts" examples/contracts.sal
"$workdir/contracts"
```

`run --engine mir`와 `build`는 동기 함수의 호출·분기·계약, `i32`, `f64`, 단위가 있는 수량, `bool`, 문자열, 보호 값, 고정 길이 배열과 구조체를 지원한다. 구조체를 인수나 반환값으로 이동할 수 있으며, 소멸자는 스코프를 벗어날 때 실행된다. RAS·LPS 좌표 변환과 거리 계산, 문자열 보간, 비동기 함수 호출, 범위가 정해진 태스크, 채널 송수신, 가상 시계와 타임아웃, `AtomicI32`의 순차 일관성 읽기·쓰기도 두 엔진에서 실행한다. 공통 검사를 통과한 소스가 MIR 구현 범위를 벗어나면 해당 위치에 `E_MIR`가 표시된다. [진단 목록](../spec/diagnostics.ko.md)

실행이 통과한 지점과 원래 소스의 행·열을 보려면 `--trace-mir`를 사용한다. 파일 하나인 프로그램은 `hit 지점 행:열`을 쓰고, 로컬 모듈을 연결한 프로그램은 파일 번호와 경로가 있는 JSON 줄을 쓴다. [연결한 프로그램의 적중](#연결한-프로그램의-mir-적중-추적) `--trace-result`는 패닉 없이 돌아온 `main`의 결과를 표준 오류에 쓴다. 네이티브는 빌드할 때 두 옵션을 선택한다. `emit-llvm`으로 같은 MIR에서 생성한 LLVM IR을 볼 수도 있다(`emit-llvm --release`는 `CL-01`에 따라 디버그·트레이스·기록 훅을 제거하며 `--sanitize-native`·`--trace-mir`·`--trace-tasks`·`--trace-result`와 함께 쓸 수 없고, `ADR-001`·B10에 따라 `--anti-attach`를 함께 주면 `ptrace(PT_DENY_ATTACH)` / `prctl(PR_SET_DUMPABLE, 0)`를 선택적으로 활성화한다). 그 IR을 `clang++ -pthread -Wno-override-module 파일.ll compiler/prototype/build/libsalus_rt.a -o 프로그램`으로 직접 링크한 실행 파일은 `build`의 결과와 같은 진입점(`@main(i32 %argc, ptr %argv)`)을 가지며 같은 기록을 남긴다. 출력·입력·패닉·태스크·추적을 쓰지 않아 런타임을 부르지 않는 프로그램만 `emit-llvm --no-salus-runtime`으로 아카이브 없이 링크되는 IR을 낼 수 있다. 그 실행 파일은 기록할 수 없으므로 `--record`·`--embed-input`을 받으면 운영체제 C 런타임만으로 이유를 쓰고 종료 코드 2로 끝난다. 런타임이 필요한 프로그램에 이 옵션을 주면 IR을 내지 않고 종료 코드 2다. [빌드한 실행 파일의 기록](#빌드한-실행-파일의-실행-기록)

```sh
"$salus" run --engine mir --trace-mir --trace-result examples/contracts.sal
"$salus" build --trace-mir --trace-result -o "$workdir/contracts-traced" examples/contracts.sal
"$workdir/contracts-traced"
"$salus" emit-llvm examples/contracts.sal > "$workdir/contracts.ll"
python3 -IB review/g2-coverage/measure.py
```

마지막 명령은 사전 등록한 16건을 두 엔진에서 실행한다. JSON의 `runs`에는 엔진별 효과·반환값 또는 패닉·실행 순서가 들어간다. `matched`는 두 엔진 모두 기대값을 충족한 사례 수다. `points`는 24개 지점마다 필요한 사례 또는 스케줄 수와 실측 인정 건수를 보여준다. `unmeasured`는 실행을 시도하지 않은 사례, `floor_failures`는 충족하지 못한 하한이다. 모든 사례와 하한이 일치하면 기존 보고서와 같은 `scalar-match`와 종료 코드 0을 반환한다. 불일치는 1, 도구나 입력 오류는 2다. [측정 결과와 판독법](prereg/g2-coverage.ko.md#가상-시간과-원자-연산까지-포함한-16건-실측)

## 진입점의 결과

동기·비동기 `main()`의 반환 타입은 `void`, `i32`, 내장 `Error`를 쓰는 `Result<void>` 중 하나다. 아래는 시제품의 실행·기록 정책이다.

| `main()`의 반환 결과 | 종료 코드 | `--trace-result`의 표준 오류 |
|---|---:|---|
| `void` | 0 | `result unit` |
| `i32` 값 (예를 들어 7) | 0 | `result i32:7` |
| 명시적 또는 암묵적 `Ok()` | 0 | `result Result<void>:ok` |
| 명시적 `Err` 또는 `?`로 전파된 `Err` | 1 | `result Result<void>:err` |

`Err`는 정리가 끝나면 추적 옵션과 관계없이 `salus: [E_MAIN_ERR] main returned Err`를 표준 오류에 쓴다. 이 줄은 오류 내용과 소스 위치를 내보내지 않는다. 패닉은 기존과 같이 위치가 있는 `E_RUNTIME`과 종료 코드 1을 내며 반환값 추적을 쓰지 않는다.

실행 기록에는 두 `Result<void>` 반환 결과가 구분되어 저장된다. `replay --info`와 그 요약은 해당 기록에만 `"mainResult":"ok"` 또는 `"mainResult":"err"`를 붙인다. 재생은 결과까지 대조하고 같은 종료 코드와 진단을 낸다. 이전 기록도 읽을 수 있다. 스케줄 탐색은 `"resultKind":"Result<void>"`와 `"result":0` 또는 `1`을 반환 경로에 함께 쓴다. 탐색이 모든 경로를 찾으면 `Err` 경로가 있어도 탐색 자체는 `"status":"complete"`와 코드 0으로 끝난다. 그 경로를 일반 실행으로 재현하면 `Err` 진단과 코드 1을 낸다. VS Code의 탐색 목록과 기록 재생 이름도 `Ok()`와 `Err`를 구별한다.

## 보간한 문자열을 세 실행기에서 출력하기

`f"안녕, {name}!"`은 중괄호 안의 식을 계산해 `str` 값을 만든다. 저장소의 첫 프로그램을 아래처럼 실행하면 세 번 모두 `안녕, Salus!`가 출력된다. [예제 소스](../examples/hello.sal)

```sh
make -C compiler/prototype
salus=compiler/prototype/build/salus
workdir=$(mktemp -d)
"$salus" run examples/hello.sal
"$salus" run --engine mir examples/hello.sal
"$salus" build -o "$workdir/hello" examples/hello.sal
"$workdir/hello"
```

문자열, 정수, 실수, 불리언, 단위가 붙은 수량, 점과 좌표 변환을 보간할 수 있다. 예를 들어 `f"투여량 {125[mg] as f64[g]}"`는 `투여량 0.125 g`을 만든다. 중괄호 자체는 `{{`와 `}}`로 쓴다. 보간 결과는 함수에서 반환하거나 배열에 저장하거나 태스크에 전달할 수 있다.

각 식은 왼쪽부터 한 번씩 평가한다. 중간 식에서 함수가 반환되거나 패닉·타임아웃으로 평가가 끝나면 뒤의 식은 실행하지 않는다. `Phi<str>`와 `PatientId`를 보간하면 공통 검사기가 해당 식의 위치에 `E_PHI`를 표시한다. [보호 값 오류 예제](../tests/prototype/cases/phi.sal) · [실행기 회귀 시험](../tests/g2/test_engines.py)

## RAS와 LPS를 맞춰 거리 계산하기

대표 예제는 LPS의 `(1, 2, 3) mm`와 RAS의 `(-1, -2, 3) mm`가 같은 위치인지 확인한다. `Affine::<Ras, Lps>::flip_xy() * other`가 RAS 점의 x와 y 부호를 바꾸고 z를 보존한다. 변환 결과와 LPS 점 사이의 거리는 `0 mm`다. 반대 방향에는 `Affine::<Lps, Ras>::flip_xy()`를 사용한다. [예제 소스](../examples/prototype.sal)

```sh
make -C compiler/prototype
salus=compiler/prototype/build/salus
workdir=$(mktemp -d)
"$salus" run --engine mir examples/prototype.sal
"$salus" build -o "$workdir/prototype" examples/prototype.sal
"$workdir/prototype"
```

두 실행 모두 `1 g`, `0 mm`, `accepted`를 한 줄씩 출력한다. `Point3::<Ras>::new(x, y, z)`는 각 축을 `f64[mm]`로 받는다. cm 값은 `1[cm] as f64[mm]`처럼 환산한다. 생성자에 cm를 그대로 전달하면 `E_UNIT`, 서로 다른 좌표계의 점에 `.distance()`를 호출하면 `E_SPACE`와 해당 소스 위치가 표시된다. 점을 배열이나 구조체에 담거나 함수와 태스크에 전달해도 좌표계가 보존된다.

`import med.geometry.{Lps, Ras};`로 두 표준 좌표계를 가져온다. 한정 이름과 선택 가져오기·재수출의 별칭은 같은 표준 좌표계를 가리키며, 이전 코드의 한정하지 않은 내장 `Lps`와 `Ras`도 대응하는 타입과 호환된다. `flip_xy()`는 이 두 표준 좌표계 사이에서 쓴다. `struct Scanner;`처럼 따로 선언한 마커도 밀리미터 점 `Point3<Scanner>`를 지정할 수 있다. 블록에서 선언하면 그 이름은 선언 뒤부터 블록 끝까지 보이며 바깥 이름을 가린다. 점을 블록 밖으로 전달해도 타입이 유지되고, 출력에는 선언 모듈과 이름에 행·열을 붙인다. [표준 좌표계와 별칭 대조](prereg/p1a-doc-typecheck.ko.md#표준-좌표계-가져오기와-66-원문-대조) · [지역 선언의 검사와 실행](prereg/p1a-doc-typecheck.ko.md#블록-지역-좌표계)

세 실행기는 각 축의 차이를 `f64`로 계산하고, 그 세 값의 유클리드 거리를 가장 가까운 `f64[mm]`로 반올림한다. 정확히 중간이면 유효숫자의 마지막 비트가 짝수인 쪽을 택한다. 축의 차이나 반올림한 거리가 유한한 `f64` 범위를 넘으면 `distance` 위치에 `E_RUNTIME`이 표시된다. [거리 검증 기록](prereg/g2-coverage.ko.md#2026-11-19-좌표-변환과-거리-반올림)

## 절대 온도와 온도 차이 계산하기

섭씨값은 `20[Cel]`, 화씨값은 `68[[degF]]`로 쓴다. 화씨의 안쪽 대괄호는 UCUM 기호의 일부다. 섭씨값 두 개를 빼면 차이의 단위는 `K`이고, 화씨값 두 개를 빼면 `[degR]`이다. 단위가 다른 두 값을 빼려면 먼저 같은 척도로 환산한다.

```sh
compiler/prototype/build/salus run examples/temperature.sal
```

예제는 20 °C에 5 K를 더한 뒤 `25 Cel`, `77 [degF]`, `5 K`, `0 Cel`을 출력한다. 네이티브 REPL에서 `salus repl --engine native examples/temperature.sal`로 열고 `main()`을 입력하면 같은 결과가 나온다. 절대 온도 두 개를 더하거나 `5[K] as f64[Cel]`을 쓰면 `E_UNIT`이 발생한다. 켈빈값이 절대 온도라는 사실을 알고 있을 때는 `Cel::from_absolute(value)` 또는 `DegF::from_absolute(value)`를 쓴다. 켈빈값을 받는 이 함수에서 절대 온도와 온도 차이의 구분은 호출자가 맡는다. [실행할 예제](../examples/temperature.sal) · [환산과 반올림 검증](prereg/m1-unit-oracle.ko.md#온도-환산과-반올림)

## 단위 환산과 네이티브 메모리 검사 재현하기

macOS 또는 Linux에서 아래 명령을 실행한다. 첫 줄은 컴파일러와 검사 전용 C++ 런타임을 빌드한다. 다른 Clang을 쓸 때는 `SALUS_CLANGXX`에 실행 파일 경로를 지정해 빌드와 측정에 같은 도구를 사용한다.

```sh
make -C compiler/prototype all sanitized-runtime
python3 -IB review/m1-units/rehearse.py --engines both
python3 -IB review/g2-coverage/measure.py --sanitize-native
```

두 번째 명령의 JSON에서 `passed`는 기대값과 엔진 간 대조를 모두 통과한 사례 수다. `engine_passed`는 MIR과 네이티브가 각각 오라클을 만족한 수다. 한 사례를 재현하려면 같은 명령에 `--case atom:mg:g` 또는 `--case small-factor-limit`를 붙인다. 전자는 1 mg을 g으로 환산하고, 후자는 정밀도 한계에 대한 `E_UNIT` 진단을 검사한다. [오라클과 판정 기준](prereg/m1-unit-oracle.ko.md)

세 번째 명령은 16건에 사용할 네이티브 프로그램을 `salus build --sanitize-native`로 만든다. 보고서의 `native_sanitizers.llvm`에 있는 `address`는 생성한 LLVM 코드의 메모리 접근에 적용한 ASan을 뜻한다. `native_sanitizers.runtime`에는 C++ 런타임에 적용한 `address`와 `undefined`가 표시된다. 측정기는 `nm`으로 런타임의 계측 심볼을 확인하고 `native_runtime_sha256`에 아카이브 해시를 기록한다. 일반 빌드는 두 새니타이저 목록이 비어 있다. `BUILD_DIR`를 바꿨다면 그 디렉터리에 `sanitized-runtime`도 빌드하고, 측정 명령의 `--salus`에 해당 컴파일러 경로를 지정한다. [G2 측정 도구](../review/g2-coverage/measure.py)

예제 하나만 검사할 때는 다음과 같이 실행한다. 배열에서 두 원소를 읽고 `5 mg`과 `9 mg`을 출력한다.

```sh
salus_dir=$(mktemp -d)
compiler/prototype/build/salus build --sanitize-native -o "$salus_dir/arrays" examples/arrays.sal
"$salus_dir/arrays"
```

## 첫 파일에서 단위 오류 고치기

실습 파일을 저장할 경로를 만든다. 이후 명령도 같은 터미널에서 실행한다.

```sh
salus_work=$(mktemp -d)
printf '%s\n' "$salus_work/mass.sal"
```

아래 코드를 편집기에 붙여 넣고 방금 출력된 경로에 저장한다.

```salus
module mass;
import std.io;

export fn main() {
    let total = 250.0[mg] + (0.75[g] as f64[mg]); // 오른쪽을 mg으로 맞춘 뒤 더한다.
    io::println(total as f64[g]);
}
```

```sh
compiler/prototype/build/salus check "$salus_work/mass.sal"
compiler/prototype/build/salus run "$salus_work/mass.sal"
```

출력은 `1 g`이다. 덧셈의 오른쪽에서 `0.75[g]`을 750 mg으로 환산했고, 출력할 때 합계를 다시 그램으로 바꿨다.

이제 편집기에서 덧셈을 `let total = 250.0[mg] + 0.75[g];`로 바꿔 저장하고 다음 두 줄을 실행한다.

```sh
compiler/prototype/build/salus check "$salus_work/mass.sal"
echo "$?"
```

첫 명령의 진단에는 `mass.sal:5:27: [E_UNIT]`이 나오고, 둘째 명령은 종료 코드 `1`을 출력한다. 시제품은 질량끼리 더할 때도 양쪽의 단위 표기를 맞추도록 요구한다. 오른쪽 항을 `(0.75[g] as f64[mg])`로 되돌려 저장하고 아래 명령을 실행하면 다시 `1 g`이 나온다.

```sh
compiler/prototype/build/salus run "$salus_work/mass.sal"
```

## 부호 있는 32비트 정수로 계산하기

함수의 매개변수와 반환 타입, `let` 타입, 또는 제약 없는 정수 리터럴로 10진 정수와 사칙연산을 정수로 계산한다. 아래 프로그램은 저장소에서 바로 실행할 수 있다. [정수 예제](../examples/integers.sal)

```salus
module integers;
fn half(n: i32) -> i32 { n / 2 }
fn main() {
    io::println(half(-7));
    io::println(-7.0 / 2.0); // 소수점 리터럴은 f64로 계산되어 -3.5가 출력된다.
    let n: i32 = 10;
    io::println((7 / 2) + n);
}
```

`compiler/prototype/build/salus run examples/integers.sal`을 실행하면 차례로 `-3`, `-3.5`, `13`이 나온다. 정수 나눗셈은 0 방향으로 절삭한다. 제약이 없는 맨 정수 리터럴의 기본 타입은 `i32`이며, 소수점이나 지수가 있는 리터럴은 `f64`로 계산한다.

이미 `i32`인 피연산자가 있으면 반대쪽 정수 리터럴 식도 같은 타입을 취한다. `let n: i32 = 10;` 뒤의 `(7 / 2) + n`은 `13`이다. `n as f64`는 값을 정확히 보존하고 `n as f64[mg]`는 그 값에 mg을 붙인다. 소수점 또는 지수가 있는 리터럴과 이미 `f64`로 바인딩한 값을 `i32`에 대입하면 `E_TYPE`이 나온다.

`i32`의 범위는 −2,147,483,648부터 2,147,483,647까지다. 범위를 벗어난 정수 리터럴은 `check`에서 거부한다. 유효한 피연산자로 계산하다 범위를 넘거나 0으로 나누면 `run`이 해당 연산자에서 `E_RUNTIME`으로 종료한다. 아래 사례는 검사에 성공하고, 실행하면 `first`와 `second` 뒤에 4행 18열의 오류를 보고한다. [두 정수 패닉의 소스와 기대 결과](prereg/g2-coverage.ko.md#정수-패닉-두-사례의-시제품-검증)

```sh
compiler/prototype/build/salus check review/g2-coverage/sources/div-zero.sal
compiler/prototype/build/salus run review/g2-coverage/sources/div-zero.sal
```

## 조건에 따라 다른 값 반환하기

`if`의 조건에는 `bool`을 쓴다. 예제의 `sign(n)`은 `n > 0`이 참이면 `then`을 출력하고 `1`을 반환한다. 거짓이면 `else`를 출력하고 `-1`을 반환한다. `main`에서 같은 함수에 1과 0을 차례로 전달한다. [분기 예제](../examples/branches.sal)

```sh
compiler/prototype/build/salus check examples/branches.sal
compiler/prototype/build/salus run examples/branches.sal
```

```text
then
return=1
else
return=-1
```

숫자에는 `==`, `!=`, `<`, `<=`, `>`, `>=`를 쓸 수 있다. 수량을 비교할 때는 양쪽의 단위를 맞춘다. 예를 들어 `500[mg] < (1[g] as f64[mg])`의 결과는 `true`다. 문자열과 불리언에는 `==`, `!=`를 쓰고, 조건을 뒤집을 때는 `!`를 쓴다.

분기를 값으로 쓸 때는 실행을 이어 가는 두 경로가 같은 타입을 내야 한다. `else if`로 조건을 더 연결할 수 있다. 출력만 하거나 함수에서 일찍 `return`하는 분기에는 `else`를 생략할 수 있다. 분기 안의 `let`은 그 블록 안에서만 보인다. `check`와 VS Code 린트는 양쪽 분기를 모두 검사하므로, `if false` 안에 있는 단위 오류나 보호된 식별자 출력도 편집할 때 찾을 수 있다.

### 여러 조건과 단락 평가

`a && b`는 `a`가 참일 때만, `a || b`는 `a`가 거짓일 때만 `b`를 실행한다. 두 피연산자는 `bool`이어야 한다. `!`, 비교, `&&`, `||` 순서로 우선순위가 낮아진다. `a || b && c`는 `a || (b && c)`로 평가한다. 실행을 건너뛰는 쪽의 타입·단위·이름도 `check`와 VS Code 린트가 검사한다.

`examples/logic.sal`에서 `groups > 0 && 12 / groups >= 3`은 12개를 나눌 때 그룹당 3개 이상인지 계산한다. 그룹 수가 0이면 바로 `false`를 반환한다. VS Code에서 예제를 열고 **▶ 현재 파일 실행**이나 **Salus: 네이티브 빌드 후 실행**을 선택한다. CLI에서는 다음 명령으로 같은 결과를 확인한다. [실행할 예제](../examples/logic.sal)

```sh
compiler/prototype/build/salus run examples/logic.sal
compiler/prototype/build/salus run --engine mir examples/logic.sal
compiler/prototype/build/salus build -o /tmp/salus-logic examples/logic.sal
/tmp/salus-logic
```

세 실행 방식 모두 `false`, `true`, `false`를 출력한다. VS Code의 조건부 중단점에도 같은 식을 사용할 수 있다. 예제 6행에 `groups != 0 && 12 / groups >= 3`을 지정하고 **F5**를 누르면 `groups`가 3인 호출에서 멈춘다.

## match로 대기열 상태 분류하기

`queue_state(count, paused)`는 음수와 0을 먼저 처리한 뒤, 1부터 8 사이에서는 대기열이 일시 정지됐는지 확인한다. `queue_state(8, true)`는 `paused`다. 같은 수에 `false`를 전달하면 다음 패턴인 `1..=4 | 8`이 선택되어 `ready`가 된다. [전체 예제와 경계값 테스트](../examples/match.sal)

```sh
compiler/prototype/build/salus run examples/match.sal
compiler/prototype/build/salus run --engine mir examples/match.sal
compiler/prototype/build/salus build -o /tmp/salus-match-queue examples/match.sal
/tmp/salus-match-queue
compiler/prototype/build/salus test --engines=both examples/match.sal
```

`match`는 대상 식을 한 번 평가한다. 위에서 아래로 패턴을 확인하며, 패턴이 맞을 때만 `if` 가드를 평가한다. 가드가 참이거나 가드가 없으면 해당 식의 값을 반환한다. `a..b`는 끝값을 제외하고 `a..=b`는 양 끝값을 포함한다. `|`의 대안은 같은 이름을 같은 타입으로 바인딩한다. `_`와 `other` 같은 이름 패턴은 모든 값에 맞으며, 이름 패턴은 해당 분기의 가드와 본문에 전체 값을 바인딩한다. `bool`은 `true`와 `false`를 모두 다루면 되고, `i32`는 범위들만으로도 모든 값을 처리할 수 있다.

예제의 마지막 `_ => "waiting",`을 지우면 `E_MATCH`가 처리되지 않은 첫 값 `5`를 알려 준다. 가드가 있는 범위는 가드가 거짓일 때를 위해 다시 처리해야 한다. 이미 모든 값이 처리된 뒤에 분기를 더 붙여도 `E_MATCH`가 발생한다. VS Code에서 `sal-match`를 입력해 두 불리언을 처리하는 식을 삽입할 수 있다.

## 문자열 패턴으로 응답 분류하기

문자열 패턴은 `str` 값을 따옴표 안의 코드와 비교한다. 예제의 `route`는 `let "REPLY" = … else { … };`로 응답 레코드를 고르고, `if let "" = code`로 빈 필드를 처리한다. 이어지는 `match`에서 `"BUSY" | "대기" if retry`는 재시도를 허용할 때 선택된다. 가드가 거짓이면 같은 코드를 받는 다음 분기가 `hold`를 반환한다. [실행할 예제](../examples/string_patterns.sal)

```sh
make -C compiler/prototype
compiler/prototype/build/salus run examples/string_patterns.sal
compiler/prototype/build/salus test --engines=both examples/string_patterns.sal
```

첫 실행은 `accepted`, `retry`, `hold`, `unknown`, `empty`, `skipped`를 한 줄씩 출력한다. 네이티브 REPL에서도 `salus repl --engine native examples/string_patterns.sal`로 열고 `main()`을 입력하면 같은 결과가 나온다. 패턴은 이스케이프를 해석한 뒤 UTF-8 바이트를 비교한다. `"A"`와 `"\u{41}"`는 같은 패턴이고, `"ACK"`와 `"ack"`는 서로 다른 패턴이다. 한글, 빈 문자열, 문자열 안의 `\0`도 같은 규칙을 따른다.

등록한 코드 이외의 입력은 가드 없는 `_` 분기로 처리한다. 마지막 분기를 지우면 CLI와 VS Code가 `E_MATCH`를 표시한다. 이미 처리한 리터럴을 뒤의 독립된 분기에서 다시 쓰면 그 분기도 `E_MATCH`가 된다. `Phi`·`PatientId`에 리터럴 패턴으로 접근하면 `E_PHI`가 발생한다.

## 열거형의 변형과 필드 꺼내기

하나의 작업이 여러 상태 중 하나이고 상태별로 보관할 값이 다를 때 `enum`을 쓴다. [실행할 예제](../examples/enum.sal)

| 상태 | 값 만들기 | 분기에서 값 꺼내기 |
|---|---|---|
| 대기 | `Job::Idle` | `Job::Idle => "idle"` |
| 대기열에 등록 | `Job::Queued(3)` | `Job::Queued(count)`가 `count`에 3을 바인딩한다. |
| 보류 | `Job::Held { count: 7, retry: true }` | `Job::Held { retry: again, .. } if again`이 재시도 여부를 읽는다. |

튜플형 변형은 위치로, 이름 있는 필드형 변형은 필드명으로 값을 꺼낸다. 후자에서 `{ count }`는 `{ count: count }`의 축약이고 `..`는 남은 필드를 건너뛴다. 한 자리를 건너뛰려면 `_`를 쓴다. `|`로 묶은 패턴은 같은 이름을 같은 타입으로 제공해야 하나의 가드와 본문을 공유할 수 있다.

`match job`은 열거형 값의 소유권을 가져온다. 가드는 바인딩한 전체 값이나 필드를 빌려 읽는다. 가드가 거짓이면 다음 분기가 원래 값을 검사하고, 선택된 분기의 본문에서 소유한 값을 이동할 수 있다. 바인딩한 이름은 그 분기의 가드와 본문에서만 보인다. 가드 없는 분기들이 모든 변형과 페이로드 조합을 처리해야 한다. 예를 들어 `Envelope::Pair(Flag::On, Flag::On)`과 `Envelope::Pair(Flag::Off, Flag::Off)`만 쓰면 두 필드의 값이 서로 다른 경우가 남는다. 복잡한 조합에서 검사 한도에 이르면 `cannot prove match covers …`를 표시한다. 가드 없는 `_`나 전체 값 바인딩을 추가해 남은 값을 처리한다.

튜플과 이름 있는 필드에 중첩 변형 패턴을 쓸 수 있다. `Envelope::Data { item: Reply::Queued(count), .. }`는 안쪽 변형도 일치할 때 `count`를 바인딩한다. `match`, `if let`, `let`, `while let`, `for`에서 같은 문법을 쓴다. 안쪽 패턴은 한정한 열거형 변형, 바인딩, `_`, `true`·`false`, 부호 있는 `i32` 리터럴과 `..`·`..=` 범위, 문자열 리터럴 및 `task::Priority` 상수를 받는다. 예를 들어 `Envelope::Data { item: Reply::Queued(1..=3), .. }`는 대기열 값이 1부터 3일 때만 일치한다. 문자열은 이스케이프를 해석한 바이트로 비교하므로 한정된 리터럴 목록으로는 모든 문자열을 처리할 수 없다. 한 경로에서 변형 패턴을 최대 200층까지 쓴다. `|`는 패턴 전체를 잇는다. 제네릭 사용자 정의 열거형(`enum Either<L, R>` 등)도 지원한다([지원 범위](guide/language.ko.md#열거형과-match)).

```sh
compiler/prototype/build/salus run examples/enum.sal
compiler/prototype/build/salus run --engine mir examples/enum.sal
compiler/prototype/build/salus build -o /tmp/salus-enum-queue examples/enum.sal
/tmp/salus-enum-queue
compiler/prototype/build/salus test --engines=both examples/enum.sal
```

세 실행 방식에서 `idle`, `queued 3`, `retry`, `held 7`이 차례로 나온다. VS Code에서 13행의 `Job::Queued(count)`에 중단점을 걸고 **F5**를 누르면 **변수** 창에 `count = 3`이 보인다. `Job::Queued(3)`의 `Queued`에서 **정의로 이동**을 누르면 선언으로 이동한다.

## 패턴이 맞을 때 변수 바인딩하기

`if let`은 패턴이 맞을 때만 블록을 실행한다. 그 안에서 꺼낸 필드는 성공 블록에서 쓸 수 있다. `let 패턴 = 값 else { … };`은 패턴이 맞으면 바인딩을 같은 블록의 다음 문장에 넘긴다. 실패 블록의 모든 경로는 다음 문장에 도달하기 전에 빠져나가야 한다. 함수에서는 `return`이나 패닉을 쓸 수 있고, 반복문 안에서는 `continue`나 `break`도 쓸 수 있다. 예를 들어 `assert(false);`는 항상 패닉을 일으키고, `assert(flag);`는 참일 때 계속 실행된다. 모든 값을 덮는 패턴에는 `else`를 생략할 수 있다. [실행 예제](../examples/pattern_bindings.sal)

예제의 `status`는 `Queued(count)`와 `Retry { count }`에서 꺼낸 같은 타입의 값을 `count`라는 이름으로 사용한다. `Idle`이면 `"idle"`을 즉시 반환한다. 다음 `if let`은 1부터 3까지를 포함하는 범위와 0을 차례로 시험한다. 11행의 `return`을 지워 `"idle";`만 남기면 실패 후 다음 문장이 실행될 수 있어 `E_MATCH`가 발생한다.

```sh
make -C compiler/prototype
compiler/prototype/build/salus run examples/pattern_bindings.sal
compiler/prototype/build/salus test --engines=both examples/pattern_bindings.sal
```

첫 실행에서 `idle`, `ready 2`, `empty`, `review`가 차례로 나온다. 마지막 명령은 두 테스트를 AST·MIR·네이티브로 실행해 대조한다. VS Code에서 13행에 `count == 2` 조건의 중단점을 걸면 대기 중인 항목을 건너뛰고 두 번째 호출에서 멈춘다.

패턴의 오른쪽 식은 한 번만 평가된다. 패턴이 실패하면 그 식이 만든 임시 소유 값을 해제한 뒤 `else`에 들어간다. 성공한 `let`은 선택된 필드를 다음 문장으로 이동시키고 남은 필드를 해제한다. 값 전체를 버리는 `let _ = 값;`은 이름을 만들지 않고 그 문장 끝에서 자원을 해제한다. 오른쪽 식이 `}`로 끝나는 레코드 생성식, `if`, `match`라면 괄호로 감싼다. 예를 들어 `let Entry::Retry { count } = (Entry::Retry { count: 2 }) else { return; };`로 쓴다.

## while로 여러 줄의 입력 처리하기

`while 조건 { … }`은 본문을 실행할 때마다 먼저 `bool` 조건을 평가한다. `while let 패턴 = 식 { … }`은 매번 식을 한 번 평가하고 패턴이 맞는 동안 반복한다. 패턴에서 꺼낸 변수는 그 회차의 본문에서 쓴다. `continue`는 가장 안쪽 반복문의 조건으로 돌아가고, `break`는 그 반복문 다음 문장으로 이동한다. [전체 예제](../examples/loops.sal)

예제에서 `read_record()`는 줄바꿈만 입력한 경우 빈 필드를 담은 `Record::Line`을 반환한다. EOF에서는 `Record::End`를 반환해 반복이 끝난다. 다음 명령은 같은 입력을 두 인터프리터와 네이티브 실행 파일에 제공한다.

```sh
make -C compiler/prototype
printf 'ACK\r\n\nBUSY\nSTOP\nOK\n' > /tmp/salus-replies.txt
compiler/prototype/build/salus run --input /tmp/salus-replies.txt examples/loops.sal
compiler/prototype/build/salus run --engine mir --input /tmp/salus-replies.txt examples/loops.sal
compiler/prototype/build/salus build -o /tmp/salus-while examples/loops.sal
/tmp/salus-while < /tmp/salus-replies.txt
```

태스크가 없는 실행 파일은 기록 옵션(`--record`, `--embed-input`)이 없으면 이전과 같이 인수를 읽지 않고 표준 입력을 읽으므로, 입력 파일은 리디렉션으로 준다. 세 실행 모두 `accepted`, `retry`, `done`을 출력한다. 마지막 `OK`에 도달하기 전에 `STOP`이 반복을 끝낸다. VS Code에서 25행에 중단점을 걸고 **F5**로 실행하면 빈 줄을 건너뛴 뒤 분류할 레코드에서 멈춘다. 25행의 `code`에서 **F12**를 누르면 18행의 바인딩으로 이동한다.

반복 전에 만든 이동 전용 값을 매회 소비하면 다음 회차에서 다시 이동할 수 있어 `E_MOVE`가 발생한다. 예제에서 `let record = read_record();`를 반복문 앞으로 옮기고 `while let Record::Line(code) = record`로 바꾸면 확인할 수 있다. 매번 새 값을 생산하거나 값을 이동한 경로에서 `break` 또는 `return`으로 빠져나가면 된다. 바인딩한 자원과 지역 변수는 해당 회차를 벗어날 때 해제된다. 쓰지 않은 페이로드는 본문에 들어가기 전에 해제된다.

## var로 배치의 지연 시간 집계하기

`examples/batch_latency.sal`은 100, 240, 50, 210 ms를 합산하고, 200 ms 이상인 응답 수를 센다. `var total = 0[ms];`로 선언한 합계에 `total += elapsed;`를 실행하면 합계의 단위는 ms로 유지된다. 정수 카운터는 `var slow: i32 = 0;`으로 선언한다. [예제 소스](../examples/batch_latency.sal)

```sh
make -C compiler/prototype
compiler/prototype/build/salus run examples/batch_latency.sal
compiler/prototype/build/salus run --engine mir examples/batch_latency.sal
compiler/prototype/build/salus build -o /tmp/salus-batch-latency examples/batch_latency.sal
/tmp/salus-batch-latency
compiler/prototype/build/salus test --engines=both examples/batch_latency.sal
```

각 실행에서 `total 600 ms, slow 2`가 출력된다. VS Code에서 `var slow`를 `let slow`로 바꾸면 `slow += 1`에 불변 바인딩 오류 `E_TYPE`이 표시된다. 선언을 복구한 뒤 `total += elapsed`를 `total += 1[kg]`로 바꾸면 시간과 질량을 더하는 줄에 `E_UNIT`이 표시된다. `slow += 1`에 중단점을 걸고 **F5**로 실행하면 두 번째로 멈췄을 때 지역 변수 `slow`의 값은 `1`이다.

시제품은 초기값이 있는 지역 이름에 `=`, `+=`, `-=`, `*=`, `/=`를 지원한다. 산술 복합 대입은 왼쪽 값을 먼저 읽고 오른쪽을 한 번 계산한 뒤 결과를 저장한다. 일반 대입은 오른쪽 계산을 마친 뒤 이전 값을 해제한다. 소유한 구조체를 이미 이동했어도 이름 전체에 새 값을 대입하면 다시 사용할 수 있다. `var Entry::Row(item) = entry else { return; };`처럼 패턴으로 선언하면 성공했을 때 꺼낸 이름도 갱신할 수 있다. 대입식의 결과 타입은 `void`다. 변경 가능한 구조체 필드와 고정 배열 원소에 직접 대입할 수 있다. 첨자는 한 번만 계산하며, 대입 중에 같은 위치를 가변 borrow하면 거부한다.

### for로 고정 길이 배열 순회하기

`for elapsed in samples`는 배열 식을 한 번 평가하고 첫 원소부터 차례로 읽는다. 위 예제의 `elapsed` 타입은 `f64[ms]`다. 배열이 비어 있으면 본문은 실행되지 않는다. `continue`는 다음 원소로 넘어가고 `break`는 가장 가까운 반복문을 끝낸다.

복사 가능한 원소의 배열은 순회 중에 원래 변수에 새 배열을 대입해도 처음 평가한 배열을 끝까지 읽는다. 소멸자가 있는 구조체처럼 이동 전용인 원소를 담은 배열은 순회가 소유권을 넘겨받는다. 본문 밖에서 그 배열을 다시 쓰면 `E_MOVE`가 발생한다. 조기 종료하면 아직 꺼내지 않은 원소는 배열의 뒤에서부터 해제된다. 열거형 패턴으로 값을 받을 때는 모든 변형을 처리한다. 특정 변형만 골라낼 때는 본문에서 `if let`을 쓴다. [세 실행 엔진의 순회·자원 해제 시험](../tests/g2/test_engines.py)

VS Code에서 `sal-for`를 입력해 원소와 배열 이름을 채울 수 있다. `total += elapsed;`에 중단점을 걸면 각 회차의 값과 단위를 확인할 수 있다. 같은 포매터로 측정한 배치 예제는 40줄·935바이트에서 37줄·848바이트, CPU 타일 예제는 40줄·1,196바이트에서 38줄·1,139바이트가 됐다. 각 예제에서 변경 전후의 누산기 타입과 실행 출력은 같다. [CPU 타일 예제](../examples/cpu_jobs.sal)

### 정수 범위로 작업 나누기

횟수가 정해진 작업에는 `for i in 0..jobs`를 쓴다. `0..3`의 값은 0, 1, 2이며, `0..=3`은 3도 포함한다. 인덱스가 필요 없는 자리는 `_`로 표시한다. 다음 코드를 `ranges.sal`로 저장하고 `compiler/prototype/build/salus run ranges.sal`을 실행하면 `12`가 출력된다.

```salus
module ranges;

fn sum(rows: Range<i32>) -> i32 {
    var total: i32 = 0;
    for row in rows { total += row; }
    total
}

fn main() {
    let rows = 0..=3; // 끝점 3까지 포함하므로 한 번 순회한 합은 6이다.
    io::println(sum(rows) + sum(rows));
}
```

양 끝점은 `i32` 문맥에서 왼쪽부터 한 번씩 평가한다. 끝값보다 시작값이 크면 본문이 실행되는 횟수는 0이다. `3..3`은 비고 `3..=3`은 한 번 실행된다. `2147483647..=2147483647`도 한 번 실행된 뒤 끝난다. REPL의 `:type 0..3`은 `Range<i32>`를 표시한다. VS Code에서는 `sal-for-range`로 범위 순회를 삽입하고 중단점에서 범위와 현재 인덱스를 확인할 수 있다.

영상 타일 예제에서 `let batches = 0..jobs;`는 제출과 회수 양쪽에 쓰인다. 각 잡은 자신의 행 범위와 너비를 값으로 받는다. `priority(i)`는 잡 등급을 정하고 `s.join_next().await`는 제출 순서로 결과를 회수한다. 실행한 워커 수가 달라져도 두 영상의 출력은 각각 50,918과 1,632,440이다. 아래 명령으로 영상 두 종류의 직접 계산과 16개·128개 잡을 대조할 수 있다. [실행 소스](../review/thread-pool/tile_jobs.sal) · [검증 스크립트](../review/thread-pool/measure_salus.py)

```sh
python3 -IB review/thread-pool/measure_salus.py --repeat 1
```

## 여러 진단을 한 번에 확인하기

`check --max-errors N`에 양의 정수를 주면 복구할 수 있는 위치에서 검사를 계속해 최대 N개의 진단을 표준 오류에 쓴다. 기본 `check`는 첫 오류에서 끝난다. 정상 파일은 출력 없이 종료 코드 0, 소스 진단은 1, 잘못된 옵션은 2다. 함수만 있는 라이브러리에는 `--library`를 함께 쓸 수 있다. [VS Code에서 편집 중 검사하기](../editors/vscode/README.ko.md#편집-중-오류-확인하기)

아래 명령은 예제 사본을 표준 입력으로 전달한다. 30행 17열과 31행 19열에서 각각 `E_SYNTAX`가 나오는지 확인한다. 원래 예제에서는 `fib_pair`가 직전 두 항을 한 번의 재귀 호출로 구한다. `fib`의 입력 계약은 0부터 46까지다. 47번째 항은 시제품의 부호 있는 32비트 정수 범위를 넘는다. [예제와 경계값 테스트](../examples/fibonacci.sal)

```sh
make -C compiler/prototype
sed -e 's/let small = fib(10);/let small = ;/' \
    -e 's/let largest = fib(46);/let largest = ;/' examples/fibonacci.sal |
  compiler/prototype/build/salus check --max-errors 50 --stdin fibonacci.sal
compiler/prototype/build/salus test --engines=both examples/fibonacci.sal
```

문법 오류를 먼저 고치면 다음 검사에서 함수별 정적 오류를 확인할 수 있다. 끝나지 않은 문자열·주석처럼 이후의 토큰 경계를 결정할 수 없는 경우에는 그 지점까지의 진단이 나온다.

## 함수에 계약 붙이기

함수 시그니처 뒤에 진입 조건 `pre(조건)`과 반환 조건 `post(결과이름: 조건)`을 적는다. 결과 이름은 해당 `post` 안에서만 보인다. 반환값을 참조할 필요가 없으면 `post(조건)`으로 쓴다. 본문에서는 `assert(조건)`으로 그 지점의 값을 검사한다. 세 조건 모두 `bool`이어야 한다. 조건식에서 출력하는 함수는 간접 호출도 정적 오류다. [실행 가능한 계약 예제](../examples/contracts.sal)

```sh
compiler/prototype/build/salus run examples/contracts.sal
compiler/prototype/build/salus run review/g2-coverage/sources/precondition.sal
compiler/prototype/build/salus run review/g2-coverage/sources/postcondition.sal
```

첫 프로그램은 `4`를 출력한다. 둘째 프로그램은 함수에 0을 전달해 본문에 들어가기 전에 `E_RUNTIME`으로 끝난다. 셋째 프로그램은 `body`를 출력하고 0을 반환하려는 순간 `E_RUNTIME`이 발생한다. 명시적인 `return`과 마지막 식으로 반환하는 경로 모두 `post`를 검사한다. `check`와 VS Code 린트에서는 실행 전에 조건의 타입과 부작용을 확인한다.

## 고정 길이 배열에서 원소 읽기

`[f64[mg]; 2]`는 질량 두 개를 담는 배열 타입이고, `[5[mg], 9[mg]]`는 그 타입의 값이다. `samples.len()`은 길이를 `i32`로 반환한다. 첫 원소의 첨자는 0이고 마지막 원소의 첨자는 `samples.len() - 1`이다. 원소를 꺼내면 단위·좌표계·보호 타입이 보존된다. [배열 예제](../examples/arrays.sal)

```sh
salus=compiler/prototype/build/salus
workdir=$(mktemp -d)
"$salus" run --engine mir examples/arrays.sal
"$salus" build -o "$workdir/arrays" examples/arrays.sal
"$workdir/arrays"
```

두 실행 모두 `5 mg`와 `9 mg`을 한 줄씩 출력한다. 경계 오류의 위치와 출력 순서는 다음 예제로 확인한다.

```sh
src=review/g2-coverage/sources/out-of-bounds.sal
"$salus" check "$src"
"$salus" run --engine mir --trace-mir "$src"
"$salus" build --trace-mir -o "$workdir/bounds" "$src"
"$workdir/bounds"
```

`check`는 성공한다. 실행 시 첨자 2는 길이 2인 배열의 끝을 벗어난다. 두 실행 모두 `before`를 출력한 뒤 `hit panic.index 5:11`과 `E_RUNTIME`을 기록하고 종료 코드 1을 반환한다. 5행 11열은 `values[index]`에서 여는 대괄호의 위치다. 음수 첨자도 같은 오류를 낸다. VS Code에서 `samples[true]`를 입력하면 저장 전 린트가 첨자 타입 오류를 표시한다.

같은 값으로 채우려면 `let zeros: [i32; 3] = [0; 3];`처럼 쓴다. 반복식의 초기값은 길이가 0이어도 한 번 평가한다. 빈 리터럴 `[]`은 `let empty: [i32; 0] = [];`처럼 원소 타입을 알 수 있는 곳에서 쓴다. 시제품에서 배열 길이는 0부터 2,147,483,647까지의 10진 정수 리터럴이다.

무차원 수량을 배열로 전달하거나 반환하는 함수는 원소 타입을 `f64[1]`로 선언한다. 예를 들어 `[0.25[1]]`를 받는 매개변수의 타입은 `[f64[1]; 1]`이다. 이 선언을 통해 함수 안에서 원소를 백분율로 환산하면 `25 %`를 얻는다.

## 구조체의 소유권과 해제 순서 확인하기

`struct Guard` 안에 `~Guard() { trace::audit(self.label); }`를 선언하면 가드가 해제될 때마다 해당 레이블을 볼 수 있다. `let owner = hand_off(first);`는 가드의 소유권을 함수로 넘긴 뒤 반환값을 `owner`에 둔다. 예제의 `io::println(owner.label)`을 `io::println(first.label)`로 바꾸면 `check`와 VS Code 린트가 이미 이동한 이름에 `E_MOVE`를 표시한다. [실행 가능한 예제](../examples/guards.sal)

```sh
salus=compiler/prototype/build/salus
workdir=$(mktemp -d)
"$salus" run --engine mir examples/guards.sal 2>&1
"$salus" build -o "$workdir/guards" examples/guards.sal
"$workdir/guards" 2>&1
```

```text
first
audit:first
audit:second
done
```

안쪽 블록에서는 `second` 뒤에 `owner`가 만들어진다. 블록을 벗어나면 `owner`가 넘겨받은 첫 가드가 먼저 해제되고 `second`가 이어진다. 이미 소유권을 넘긴 바깥의 `first`는 다시 해제되지 않는다. `trace::audit`는 시제품의 실행 순서를 관찰하는 내장 함수다. 일반 문자열을 받아 표준 오류에 `audit:`를 붙여 한 줄로 쓰며, 보호된 환자 식별자를 넘기면 정적 검사에서 `E_PHI`가 발생한다. 위 명령의 `2>&1`은 표준 출력과 감사를 발생 순서대로 보여 준다.

단언 실패 경로는 아래 명령으로 확인한다. `check`는 출력 없이 성공한다. 두 엔진 모두 `body`를 출력하고 `hit panic.assert 13:9`를 기록한 뒤 안쪽, 바깥쪽 가드 순서로 소멸자를 실행한다. `mir.drop.unwind` 옆의 11행 21열과 9행 17열은 각 가드를 만든 위치다. 마지막 줄에 최초 단언 위치의 `E_RUNTIME`이 나오고 종료 코드는 1이다. 같은 방식으로 `drop-normal.sal`을 실행하면 해제 지점이 `mir.drop.normal`로 표시된다. [패닉 예제](../review/g2-coverage/sources/unwind-assert.sal) · [정상 종료 예제](../review/g2-coverage/sources/drop-normal.sal)

```sh
src=review/g2-coverage/sources/unwind-assert.sal
"$salus" check "$src"
"$salus" run --engine mir --trace-mir "$src" 2>&1
"$salus" build --trace-mir -o "$workdir/unwind" "$src"
"$workdir/unwind" 2>&1
```

구조체 리터럴은 이름 있는 필드를 소스에 쓴 순서대로 초기화한다. 중간에 실패하면 그때까지 만든 값을 역순으로 해제한다. 완성된 구조체는 자신의 소멸자를 실행한 뒤 소유한 필드를 선언의 역순으로 해제한다. 소멸자가 있는 구조체의 필드와 배열 원소에 들어 있는 가드는 제자리에서 읽거나 소유한 구조체·배열 전체를 이동할 수 있다.

## 채널의 수신 순서 확인하기

채널 예제에서 부모는 용량 1의 빈 채널을 만들고 자식에게 `7`을 보내도록 한다. `ch.send(value).await`는 보낼 공간이 생길 때까지, `ch.recv().await`는 받을 값이 생길 때까지 기다린다. `task::scope(...).await`는 자식이 모두 끝나야 다음 문장으로 넘어간다. [실행할 소스](../examples/channel.sal)

```sh
make -C compiler/prototype
salus=compiler/prototype/build/salus
workdir=$(mktemp -d)
"$salus" check examples/channel.sal
"$salus" run --engine mir --schedule sender-first --trace-tasks examples/channel.sal
"$salus" run --engine mir --schedule receiver-first --trace-tasks examples/channel.sal
"$salus" build --trace-tasks --trace-mir -o "$workdir/channel" examples/channel.sal
"$workdir/channel" --schedule sender-first
"$workdir/channel" --schedule receiver-first
```

모든 실행이 표준 출력에 `7`을 한 번 쓴다. 표준 오류의 `task=0`은 부모, `task=1`은 자식이다. 네이티브 실행 파일은 한 번 빌드한 뒤 실행 시 `--schedule`로 순서를 바꿀 수 있다. 인수를 생략하면 빌드 시 선택한 스케줄을 쓰며 기본값은 `receiver-first`다. `--trace-mir`로 빌드한 예제에서는 `ch.recv()`가 있는 11행 27열의 실행 지점도 함께 나온다.

| 스케줄 | 부모(`task=0`)의 첫 수신 | 추적에서 확인할 순서 |
|---|---|---|
| `sender-first` | `await-ready op=receive` | 자식이 보내고 종료한 뒤 부모가 수신한다. |
| `receiver-first` | `await-suspend op=receive` | 부모가 대기하고 자식이 보내면 부모가 깨어나 수신한다. |

기본값인 `receiver-first`에서는 자식을 등록한 부모가 계속 실행한다. `sender-first`에서는 생성 직후 자식에게 실행 기회를 먼저 준다. 두 이름은 위 예제에서의 역할을 따르며, 모든 프로그램에서 부모와 자식이 실행 기회를 얻는 순서를 정한다. 모든 태스크가 대기하고 깨울 태스크가 없으면 `run`은 대기 위치와 함께 `E_RUNTIME`으로 종료한다.

현재 채널 타입은 `Channel<i32>`이고 용량은 양의 `i32`다. `async fn` 호출은 `.await`로 실행하거나 스코프의 `.spawn(...)`에 바로 넘긴다. `.spawn(...)`에는 반환값이 `void`인 함수와 복사 가능한 인수를 쓴다. 스코프 이름은 본문 안에서 자식을 생성할 때 사용한다. 바깥 함수에서 조기 반환하려면 `return`을 스코프의 `.await` 뒤에 둔다. [문법 설계](02-syntax.ko.md#210-비동기와-구조적-동시성)

## CPU 잡의 우선순위와 결과 확인하기

같은 계산 함수라도 호출마다 우선순위를 달리할 수 있다. `s.spawn_parallel(tile_total(tile), task::Priority::High)`는 이 타일을 높은 우선순위로 제출한다. 둘째 인수를 생략하면 `Normal`이며, 배경 계산에는 `task::Priority::Low`를 지정할 수 있다. `task::Priority` 타입의 변수나 함수 반환값도 인수로 쓸 수 있다. [타일 합계 예제](../examples/cpu_jobs.sal)

예제는 한 스코프에서 채널로 값을 보낼 태스크를 `s.spawn`으로 시작하고, 합계가 10인 타일을 `Low`, 합계가 100인 타일을 `High`로 제출한다. 기본 스케줄에서는 부모가 채널을 기다리기 시작할 때 두 잡이 모두 준비돼 있다. 저장소 루트에서 다음 명령을 실행한다.

```sh
make -C compiler/prototype
salus=compiler/prototype/build/salus
"$salus" run --trace-tasks examples/cpu_jobs.sal
"$salus" run --engine mir --trace-tasks examples/cpu_jobs.sal
"$salus" test --engines=both examples/cpu_jobs.sal
```

표준 오류에는 `task=3 job-start priority=High`가 `task=2 job-start priority=Low`보다 먼저 나온다. 반면 부모가 `s.join_next().await`를 두 번 호출하면 `collect child=2`, `collect child=3` 순서로 결과를 받는다. 채널에서 받은 5를 더한 표준 출력은 `tiles 10, 100, adjusted 115`다. VS Code에서는 예제를 열고 **Ctrl+F5**로 실행할 수 있다. [확장의 실행 방법](../editors/vscode/README.ko.md#편집기에서-실행하고-빌드하기)

- **어느 잡이 먼저 시작하는가.** 스케줄러는 실행을 기다리는 CPU 잡 중 유효 우선순위가 가장 높은 잡을 고른다. 동률이면 먼저 제출한 잡이 앞선다. 다른 CPU 잡이 8개 시작할 때마다 대기 중인 잡의 유효 우선순위가 한 단계 올라가며 상한은 `High`다. 이미 시작한 잡은 끝까지 실행한다.
- **어디까지가 한 잡인가.** 잡은 `i32`를 반환하는 동기 함수다. 인수는 제출할 때 한 번 평가한다. 값 타입과 이들로 구성한 고정 길이 배열을 전달할 수 있다. 문자열은 값 매개변수 `str`로 받는다. 대여 매개변수 `&str`, 이동 전용 구조체·열거형, 공유 채널·원자 셀을 캡처하면 정적 진단이 나온다. 호출한 도우미와 소멸자에도 같은 외부 효과 제한이 적용된다. 채널 대기와 출력은 부모나 `s.spawn` 태스크에서 처리한다.
- **언제 결과를 회수하는가.** `s.join_next().await`는 해당 스코프에서 아직 회수하지 않은 첫 잡을 기다린다. 스코프당 미회수 잡은 최대 256개다. 빈 상태에서 회수하거나 상한을 넘겨 제출하면 해당 호출 위치에서 `E_RUNTIME`이 발생한다. 스코프는 회수 호출이 없어도 자식 종료를 기다리며, 실패한 잡의 패닉은 원래 위치에서 보고한다.

AST·MIR은 이 정책으로 잡을 하나씩 실행한다. 일반 네이티브 실행은 같은 우선순위 규칙으로 빈 워커에 잡을 배정한다. [스케줄링 정책](prereg/thread-pool-jobs.ko.md#잡-우선순위의-참조-정책)

### 네이티브 워커 풀로 잡 실행하기

위의 타일 프로그램을 그대로 빌드한다. 평소에는 워커 수를 지정할 필요가 없다. 첫 CPU 잡을 배정할 때 호스트가 보고한 동시 실행 수를 1~4로 제한해 워커를 시작하고, 프로그램이 끝날 때 합류한다.

```sh
salus=compiler/prototype/build/salus
workdir=$(mktemp -d)
"$salus" build --trace-tasks -o "$workdir/tiles" examples/cpu_jobs.sal
"$workdir/tiles"
"$workdir/tiles" --job-workers 4 --job-stats
"$workdir/tiles" --job-workers 0
```

세 실행의 표준 출력은 모두 `tiles 10, 100, adjusted 115`다. `--job-workers auto`는 자동 선택, `0`은 참조 실행, `1`~`64`는 고정 워커 수다. `--trace-tasks`의 `job-start`는 참조 스케줄에서 각 잡의 차례를 보여준다. 여러 코어의 실제 계산은 겹칠 수 있다. 스케줄러는 각 잡의 차례에 결과나 패닉을 반영하고, 스코프는 제출 순서로 결과를 돌려준다. 저장한 `--schedule-path`는 기본으로 참조 실행을 사용한다. 같은 경로에 `--job-workers 4`를 지정하면 풀로도 재생할 수 있다. MIR 명령별 추적(`--trace-mir`)은 0워커로 실행한다.

`--job-stats`는 표준 오류에 잡별 `job-sample`과 전체 `job-pool`을 쓴다. `wait-ns`는 제출에서 워커의 계산 시작까지 걸린 시간이고, `peak-active`는 동시에 계산 중이었던 워커 수의 최댓값이다. 아주 짧은 잡 두 개는 워커가 네 개여도 한 워커가 모두 마칠 수 있다. 배정 시점별 검사와 실제 중첩 실행은 다음 명령으로 확인한다.

```sh
python3 -IB tests/g2/test_engines.py -k native_cpu_pool
python3 -IB review/thread-pool/measure_salus.py --repeat 11
```

풀은 모든 스코프를 합해 대기·실행 중인 잡 256개와 캡처 입력 64 MiB를 허용한다. 초과 제출은 해당 호출에서 `E_RUNTIME`을 낸다. 캡처 크기는 인수 상자, 배열의 실제 저장 칸, 문자열 헤더·바이트를 더한다. 여러 잡이 같은 입력을 공유하면 각 잡에 그 크기를 계산한다. 큰 배치는 잡을 나눠 제출하고 `join_next`로 회수해 여유를 확보할 수 있다. VS Code 설정 `salus.native.jobWorkers`에서 워커 수를 바꾸고 `salus.native.jobStats`를 켜면 실행 터미널에서 같은 수치를 볼 수 있다. [실측과 입력 크기별 결과](prereg/thread-pool-jobs.ko.md#salus-네이티브-잡의-실측)

### 워커별로 잡 등급 선택하기

위에서 빌드한 타일 프로그램에 워커 한 개와 두 개를 각각 지정한다.

```sh
"$workdir/tiles" --job-worker-order Low,High --job-stats
"$workdir/tiles" --job-worker-order High,Normal --job-worker-order Low,Normal --job-stats
```

첫 명령에서 워커 1은 대기 중인 Low 타일을 먼저 꺼낸 뒤 High 타일을 처리한다. 두 번째 명령에서 High 타일은 워커 1, Low 타일은 워커 2가 받는다. 각 워커는 선호하는 큐가 비면 차순위인 Normal을 가져간다. 선호 등급에 새 잡이 계속 대기하면 그 워커에서 차순위 잡의 배정은 늦어질 수 있다. 같은 등급 안에서는 시작할 수 있는 잡을 제출 순서로 꺼낸다. 모든 담당 큐가 비어 있는 워커는 새 잡 통지를 기다린다. 두 명령 모두 결과를 제출 순서로 받아 `tiles 10, 100, adjusted 115`를 출력한다.

첫 명령에서 실제로 얻은 두 행을 보면 `order=1`이 Low 타일에 붙는다.

```text
job-claim task=3 worker=1 priority=High order=2
job-claim task=2 worker=1 priority=Low order=1
```

`--job-stats`의 `job-claim`에서 `worker`는 1부터 매긴 실제 워커 번호, `order`는 각 잡을 최초로 꺼낸 순번이다. 각 행은 스케줄러가 잡을 정리할 때 출력하므로 순번으로 비교한다. `--trace-tasks`의 `job-start`와 대기 승급은 프로그램이 결과와 패닉을 반영하는 참조 스케줄을 따른다. 미리 시작한 순수 계산이 현재 필요한 잡의 담당 워커를 점유하면 계산을 보류하고 같은 선택 규칙으로 다른 잡을 가져갈 수 있다. 보류한 계산은 같은 입력으로 다시 실행한다. [실행 순서와 검수 사례](prereg/thread-pool-jobs.ko.md#salus의-워커별-배정)

`--job-worker-order` 한 번이 워커 하나이며 최대 64개다. 한 목록에는 `High`, `Normal`, `Low` 중 맡길 등급만 공백 없이 한 번씩 적는다. 워커 수를 생략하거나 `--job-workers auto`를 쓰면 목록 수로 정한다. 숫자를 함께 주면 목록 수와 같아야 한다. 어느 워커도 받지 않는 등급을 제출하면 해당 `spawn_parallel` 위치에서 `E_RUNTIME`을 보고한다. 등급을 생략한 잡은 Normal이므로 그 잡을 쓸 때는 적어도 한 목록에 Normal을 넣는다.

VS Code에서는 설정 JSON에 `"salus.native.workerPriorities": [["High", "Normal"], ["Low", "Normal"]]`을 넣으면 두 번째 명령과 같은 순서로 배정한다. `salus.native.jobStats`를 켜고 네이티브로 실행하면 터미널의 `job-claim` 행에서 각 잡을 가져간 워커와 배정 순번을 확인할 수 있다. [확장 실행 안내](../editors/vscode/README.ko.md)

실제 복호화에서 묶음 크기를 정할 때는 같은 JPEG-LS 프레임을 한 장씩 제출한 경우와 여덟 장씩 묶은 경우의 배치 시간과 등급별 시작 지연을 대조할 수 있다. 공개 압축 영상, 원본 픽셀, 실행 명령을 검토 문서에서 함께 제공한다. [JPEG-LS 프레임 복호화 비교](prereg/thread-pool-jobs.ko.md#jpeg-ls-프레임-복호화-비교)

### 큰 입력을 일정한 수의 잡으로 처리하기

한 스코프에서 결과를 회수하기 전에 257번째 잡을 제출하면 한도 오류가 난다. 스트림 예제는 제출했지만 결과를 회수하지 않은 잡 수를 `outstanding`에 기록한다. 여덟 번째 자리가 차면 `s.join_next().await`로 가장 먼저 제출한 잡의 값을 출력한다. 다음 입력 한 줄은 방금 확보한 자리에 들어간다. EOF에서는 남은 결과만 차례로 회수한다. 입력이 뜸하면 첫 결과는 8줄이 모이거나 EOF가 올 때까지 기다린다. 예제의 `window`를 1로 바꾸면 매번 한 줄을 읽고 그 결과를 출력한다. [실행할 소스](../examples/windowed_jobs.sal)

입력 형식은 `종류|내용`이다. `urgent`는 High, `batch`는 Low, 그 밖의 종류는 Normal 잡으로 제출한다. 각 잡은 두 번째 필드의 UTF-8 바이트 수를 반환한다. 아래 예시는 순서대로 `3`, `6`, `1`을 출력한다. 마지막 줄에는 개행이 없어도 된다.

```sh
make -C compiler/prototype
workdir=$(mktemp -d)
compiler/prototype/build/salus build -o "$workdir/stream" examples/windowed_jobs.sal
printf 'batch|ABC\nurgent|한글\nnormal|Z' |
  "$workdir/stream" --job-worker-order High,Normal --job-worker-order Low,Normal
python3 -IB tests/g2/test_engines.py -k windowed_stream
```

기본 검수 명령 `python3 -IB tools/verify.py`의 `windowed-cpu-jobs` 사례는 첫 결과를 회수한 뒤 아홉 번째 잡을 제출하는지 검사한다. 위 엔진 시험은 빈 입력과 7·8·9·519줄을 실행해 어느 순간에도 미회수 결과가 8개를 넘지 않는지, 입력을 열어 둔 채 8줄만 보냈을 때 첫 결과가 나오는지 확인한다. 예제의 8은 동시에 보관할 잡 수다. 워커 수는 실행 옵션으로 따로 정한다. 큰 문자열이나 배열을 보내는 프로그램은 풀의 전체 캡처 한도 64 MiB 안에서 한 번에 보낼 입력 크기도 정해야 한다. [엔진 대조 시험](../tests/g2/test_engines.py)

AI가 줄인 코드의 크기를 비교할 때는 양쪽을 같은 서식으로 출력한다. 이 예제에서 `wc -lc`는 이전 버전의 39줄·1,115바이트와 현재 버전의 37줄·1,045바이트를 보여 준다. 정수 검사가 필요한 `window`와 `outstanding`은 `i32`로 선언한다. 창의 크기, 결과 순서, 대기 위치는 위의 엔진 시험에서 확인할 수 있다. [AI와 함께 쓰는 문법 기준](02-syntax.ko.md#c-개발자에게-익숙한-문법인가)

```sh
git show 0c447df:examples/windowed_jobs.sal | compiler/prototype/build/salus fmt --stdin | wc -lc
compiler/prototype/build/salus fmt examples/windowed_jobs.sal | wc -lc
```

같은 실행 파일로 272 KiB 레코드 257건을 보내면 `results`에는 `278528`이 257줄 기록된다. 마지막 통계 행의 `peak-capture-bytes`에서 실행 중 동시에 잡이 보관한 최대 입력 크기를 읽을 수 있다.

```sh
python3 -c 'for _ in range(257): print("normal|" + "x" * (272 * 1024))' |
  "$workdir/stream" --job-worker-order High,Normal --job-worker-order Low,Normal --job-stats \
  > "$workdir/results" 2> "$workdir/pool.log"
wc -l "$workdir/results"
tail -1 "$workdir/pool.log"
```

## 가상 시계로 타임아웃 재현하기

`task::timeout_at(3, async |s| { ... }).await`는 본문과 그 안에서 생성한 자식이 3틱 전에 끝나면 `true`를 반환한다. 3틱에 아직 작업이 남았으면 그 스코프를 취소하고, 자식의 가드까지 해제한 뒤 `false`를 반환한다. 예제의 자식은 5틱까지 잠들고 부모의 기한은 3틱이다. [실행할 소스](../examples/timeout.sal)

```sh
make -C compiler/prototype
salus=compiler/prototype/build/salus
workdir=$(mktemp -d)
"$salus" run --engine mir --schedule deadline-first examples/timeout.sal 2>&1
"$salus" build --trace-mir --trace-tasks --trace-result -o "$workdir/timeout" examples/timeout.sal
"$workdir/timeout" --schedule deadline-first 2>&1
```

추적을 끈 실행은 다음 두 줄을 남긴다. `2>&1`은 가드가 표준 오류에 남긴 감사 기록과 부모가 표준 출력에 쓴 메시지를 실행 순서대로 보여준다.

```text
audit:drop-child
timeout
```

추적에서는 `clock tick=3` 뒤에 기한을 설정했던 14행 21열의 `task.cancel`이 나온다. 8행 17열에서 만든 가드의 `mir.drop.normal`과 감사가 기록되고 자식이 종료되면 부모가 `timeout`을 출력한다. 마지막으로 부모가 요청한 `clock tick=5`가 나오고 `result unit`으로 끝난다. `time::now()`는 현재 틱을 `i32`로 읽는다. `time::sleep_until(t).await`와 `task::timeout_at(t, ...)`에 주는 값은 실행 시작을 0으로 한 절대 틱이다. 같은 프로그램을 다시 실행하면 시계도 0부터 시작한다.

실행할 태스크가 모두 대기하면 스케줄러가 다음 기한이나 깨울 시각까지 가상 시계를 진행한다. 같은 틱에서는 기한 만료를 먼저 처리한다. `deadline-first`는 자식 생성 때 부모가 계속 실행하는 타임아웃 검증용 스케줄이다. 이미 지난 시각에 대한 수면은 즉시 끝나고, 기한이 이미 지난 스코프는 본문을 실행하기 전에 `false`를 반환한다. 음수 틱은 실행 오류다.

## 원자적 읽기의 반환값 확인하기

`AtomicI32::new(0)`으로 셀을 만들고 핸들을 두 자식에게 넘긴다. 작성자는 `cell.store(1)`을 한 번 호출하고, 독자는 `cell.load()`로 한 번 읽은 값을 채널로 부모에게 전달한다. `main() -> i32`는 그 값을 반환한다. 셀의 핸들을 복사하면 같은 저장소를 공유한다. [실행할 소스](../examples/atomic.sal)

```sh
make -C compiler/prototype
salus=compiler/prototype/build/salus
workdir=$(mktemp -d)
"$salus" run --engine mir --schedule store-first --trace-tasks --trace-result examples/atomic.sal
"$salus" run --engine mir --schedule load-first --trace-tasks --trace-result examples/atomic.sal
"$salus" build --trace-tasks --trace-result -o "$workdir/atomic" examples/atomic.sal
"$workdir/atomic" --schedule store-first
"$workdir/atomic" --schedule load-first
```

| 스케줄 | 추적에 나타나는 연산 순서 | 마지막 줄 |
|---|---|---|
| `store-first` | `task=1 seqcst-store` 뒤에 `task=2 seqcst-load` | `result i32:1` |
| `load-first` | `task=2 seqcst-load` 뒤에 `task=1 seqcst-store` | `result i32:0` |

두 스케줄 모두 자식을 등록한 부모가 합류할 때까지 계속 실행한다. 이 예제는 작성자부터 등록한다. `store-first`에서는 새 자식을 대기열 뒤에, `load-first`에서는 앞에 넣으므로 생성 순서가 같아도 서로 다른 태스크가 먼저 실행된다. 시제품의 안전한 원자 연산은 순차 일관성(SeqCst)을 사용한다. [메모리 순서 설계](03-safety.ko.md)

`--trace-result`는 패닉 없이 돌아온 `main`의 결과를 표준 오류에 쓴다. 반환 타입이 `void`이면 `result unit`이다. 예제의 두 실행 모두 프로세스 종료 코드는 0이고, 추적을 끄면 출력이 없다.

## 태스크 스케줄을 탐색하고 실패를 재현하기

`examples/lost_update.sal`에서는 두 태스크가 같은 셀을 읽고 1을 더해 저장한다. 각 읽기와 쓰기는 SeqCst 원자 연산이다. 둘 다 0을 읽은 후에 쓰면 최종값은 1이다. 다음 명령은 이 순서를 발견하면 종료 코드 1과 함께 표준 오류에 단언 진단을, 표준 출력에 JSON 보고서를 쓴다. [예제 소스](../examples/lost_update.sal)

```sh
salus=compiler/prototype/build/salus
"$salus" run --engine mir --explore-schedules examples/lost_update.sal
schedule_path='v1.0/2.0/3.0/3.1/2.1/2.2/2.2/2'
"$salus" debug --schedule-path "$schedule_path" examples/lost_update.sal
```

보고서의 `failure.schedulePath`가 위 경로다. 디버거에서 `panic on`, `c`, `locals`를 입력하면 `count: i32 = 1`을 확인할 수 있다. 일반 실행은 `run --engine ast|mir --schedule-path TOKEN`을 쓴다. 네이티브에서는 `build --schedule-path TOKEN -o OUTPUT FILE`로 경로를 실행 파일에 넣는다. 태스크 실행 파일은 시작할 때 `--schedule-path TOKEN`으로 다른 경로를 고를 수도 있다. [VS Code에서 결과 선택하기](../editors/vscode/README.ko.md#태스크-실행-순서에-따라-달라지는-오류-찾기)

| 보고서 상태 | 종료 코드 | 읽는 방법 |
|---|---|---|
| `complete` | 0 | 이 입력으로 해당 스케줄 모델의 모든 경로를 실행했다. `outcomes`에 반환값별 횟수와 재현 경로가 하나씩 있다. |
| `panic` | 1 | 첫 런타임 오류를 발견했다. `failure`에 소스 위치와 재현 경로가 있다. |
| `limited` | 3 | 아직 확인하지 않은 순서가 있다. `runLimit`과 `depthLimit`이 어느 한도에 도달했는지 알려 준다. |

`--max-schedules N`(기본 256)과 `--schedule-depth N`(기본 8)으로 범위를 조절한다. 예를 들어 `run --explore-schedules --max-schedules 500 --schedule-depth 64 examples/atomic.sal`은 280개 경로에서 반환값 0과 1을 모두 찾는다. 분기는 자식 생성, 채널·합류·가상 시계 대기, SeqCst 읽기·쓰기에서 실행 가능한 태스크가 여럿일 때 생긴다. 동기 소멸과 전역 패닉의 해제 순서를 지키며, 가상 시간은 실행 가능한 태스크가 모두 대기할 때 전진한다.

경로의 각 `TASK/WIDTH`는 선택한 태스크 ID와 당시 실행 가능한 태스크 수다. 적힌 선택을 모두 소비한 뒤에는 가장 작은 준비 태스크 ID를 고른다. 실행 중 선택이 맞지 않거나 경로를 다 소비하기 전에 프로그램이 끝나면 종료 코드 2로 알린다. 같은 소스·입력·스케줄 모델 버전을 사용해야 같은 실행을 재현할 수 있다.

탐색과 경로 재현의 기본 프로그램 입력은 빈 스트림이다. 입력 파일은 `--input FILE`로 지정한다. 탐색기는 그 내용을 한 번 읽고 매 실행에서 처음부터 제공한다. 같은 파일을 CLI 디버거나 네이티브 태스크 실행 파일에도 넘길 수 있다. 탐색 중 프로그램의 표준 출력과 감사 출력은 버리고, 경로를 단독 실행할 때 원래대로 출력한다.

같은 소스와 입력으로 재현했는지 확인하려면 탐색에 `--fingerprint`를 추가한다. 예를 들어 아래 명령은 갱신 누락을 발견해 종료 코드 1로 끝나며 보고서에 `failure.schedulePath`와 `fingerprint`를 남긴다.

```sh
"$salus" run --engine mir --explore-schedules --fingerprint examples/lost_update.sal > report.json
schedule_path=$(python3 -c 'import json; print(json.load(open("report.json"))["failure"]["schedulePath"])')
fingerprint=$(python3 -c 'import json; print(json.load(open("report.json"))["fingerprint"])')
"$salus" debug --schedule-path "$schedule_path" --expect-replay "$fingerprint" examples/lost_update.sal
```

같은 두 옵션을 `run --engine ast|mir`, `build -o OUTPUT`, `emit-llvm`에서도 쓴다. 파일 입력을 썼다면 인터프리터·디버거 또는 빌드된 프로그램을 실행할 때 `--input FILE`을 함께 준다. 소스가 달라지면 검사·빌드를 시작하기 전에, 입력이 달라지면 프로그램이 출력을 내기 전에 종료 코드 2로 멈춘다. 경로를 옮겨도 바이트가 같으면 검사에 통과한다. 소스 전체와 고정 입력 전체를 SHA-256으로 식별하며 입력 해시 계산에는 소스의 해시도 포함한다. 실제 실행을 기록한 파일의 재생은 다음 절에서 다룬다. [VS Code에서 결과 저장하기](../editors/vscode/README.ko.md#탐색한-결과를-저장하고-다시-열기)

## 디버깅 중 함수 본문 바꾸기

다음 소스를 `trial.sal`로 저장하고 `./compiler/prototype/build/salus debug --record trial.salrec trial.sal`로 연다.

```salus
module trial;
fn pick(x: i32) -> i32 {
    let n = x + 0; // 이 줄의 상수를 고쳐 현재 호출과 다음 호출에서 보이는 본문을 비교한다.
    n
}
fn main() {
    io::println(pick(3));
    io::println(pick(3));
}
```

1. 디버거에 `b 4`, `c`를 차례로 입력한다. 첫 번째 `pick` 호출이 멈추면 `locals`에서 `n = 3`을 확인한다.
2. 편집기에서 `x + 0`을 `x + 10`으로 고쳐 저장한다. 디버거에서 `reload`를 입력하면 리비전 2가 적용된다. `bt`는 진행 중인 첫 호출이 리비전 1임을 표시한다.
3. `c`로 계속한다. 첫 호출이 `3`을 출력한 뒤 두 번째 호출이 같은 중단점에 멈춘다. `locals`의 `n`은 `13`이다. 마지막 `c`를 입력하면 `13`을 출력하고 종료한다.

다른 터미널에서 `./compiler/prototype/build/salus replay trial.salrec --info`를 실행하면 `replayable`이 `false`이고 `reloads`에 교체한 지점이 하나 있다. 교체 없이 끝까지 실행한 디버그 기록은 일반 실행 기록처럼 재생할 수 있다. 강제로 프로세스를 종료하면 파일을 완성할 수 없다. [실행 기록과 키 위치](#실행을-기록하고-중단점에서-다시-열기)

구조체 필드의 순서·타입, 함수 매개변수·반환 타입, 계약이 달라지면 현재 코드가 계속 실행된다. 선언을 바꾼 프로그램을 실행하려면 재시작한다. 바뀐 비동기 함수의 퓨처가 생성되었거나 실행·대기 중일 때는 해당 퓨처가 끝난 뒤 다시 `reload`한다. 대기 중인 CPU 잡과 그 잡이 호출하는 도우미는 제출 당시 검사한 코드 판으로 끝까지 실행된다. VS Code 명령과 저장 시 자동 적용도 같은 검사기를 사용한다. [VS Code 핫 리로드](../editors/vscode/README.ko.md#디버깅-중-함수-본문-바꾸기)

### 여러 파일 프로그램에서 함수 본문 바꾸기

로컬 모듈을 가져온 프로그램도 일반 `salus debug`(직접 준 시작 소스나 `.salproj`)에서 함수 본문을 바꾼다. 아래 명령은 새 임시 디렉터리에 시작 파일이 `src/`에 있는 프로젝트를 만든다. 두 모듈은 같은 줄·열에 같은 함수 이름과 지역 이름을 쓴다. 디버거가 왼쪽 모듈 5행에서 멈춘 뒤 두 모듈을 함께 고쳐 저장하고 `reload`를 보낸다. 저장소의 파일은 바꾸지 않는다.

```sh
SALUS=./compiler/prototype/build/salus
DEMO="$(mktemp -d "${TMPDIR:-/tmp}/salus-reload.XXXXXX")"
mkdir -p "$DEMO/src/ward"
for side in left right; do
  cat > "$DEMO/src/ward/$side.sal" <<EOF
module ward.$side;

export fn twice(n: i32) -> i32 {
    let k: i32 = n + n;
    k
}
EOF
done
cat > "$DEMO/src/app.sal" <<'EOF'
module app;
import ward.left;
import ward.right;
fn main() {
    io::println(left::twice(1));
    io::println(right::twice(1));
    io::println(left::twice(2));
    io::println(right::twice(2));
}
EOF
printf 'entry "src/app.sal";\n' > "$DEMO/twins.salproj"
{
  printf 'b 1:5\nc\n'
  sleep 1
  sed -i.bak 's/n + n/n * 10/' "$DEMO/src/ward/left.sal"
  sed -i.bak 's/n + n/n * 100/' "$DEMO/src/ward/right.sal"
  printf 'reload\nbt\nlocals\nc\nlocals\nc\n'
} | "$SALUS" debug "$DEMO/twins.salproj"
```

`reload`는 `updated function bodies; existing calls keep their revision (revision 2)`로 답한다. `bt`는 `#0 ward.left::twice at …/src/ward/left.sal:5:5 (frame 2, revision 1)`과 `#1 main at …/src/app.sal:5:5 (frame 1, revision 1)`을, `locals`는 `k: i32 = 2`를 보여 준다. 멈춘 호출은 옛 본문으로 끝나 `2`를 출력하고, 그 뒤의 `right::twice(1)`은 새 본문의 `100`이다. 두 번째 정지는 새 판의 `left::twice(2)`이고 `k: i32 = 20`이다. 표준 출력은 `2`, `100`, `20`, `200`이고 종료 코드 0이다.

- **후보 묶음.** `reload`는 세션을 시작할 때 고른 시작 소스와 그 디렉터리(모듈 뿌리)에서, 현재 판의 파일 목록 경로를 한 번씩 읽는다. macOS·Linux에서는 정규 파일만 읽으며, FIFO나 장치 파일처럼 정규 파일이 아닌 경로는 작성자를 기다리지 않고 읽을 수 없는 파일과 같다(단일 소스의 `reload`도 같다. Windows는 이전 읽기 방식 그대로이고 이 동작을 검증하지 않았다). 일반 로더가 그 바이트만으로 import를 다시 따라가 연결하고, 일반 검사와 디버그 로워링을 거친 뒤 소스 표까지 만든 다음 한 번에 게시한다. `.salproj`를 다시 읽어 시작 파일을 바꾸지 않는다. 모든 파일의 바이트가 같으면 `source is unchanged`다.
- **새 리비전이 이어 받는 것.** 진행 중인 프레임, 이미 만든 구조체·열거형·배열, 표준 입출력의 읽은 위치, 가상 시계, 태스크, 감시 중인 `AtomicI32`의 셀 번호는 그대로다. 제출한 CPU 잡은 제출한 판의 커널과 도우미로 끝난다. 함수·명목 타입·소멸자는 (정의한 파일, 이름)으로 구별하므로 두 모듈의 같은 이름은 섞이지 않는다. 터미널 `bt`·정지 알림·패닉·감시·`--trace-mir`의 위치는 그 프레임이 실행하는 판과 파일이다.
- **재시작이 필요한 편집.** 파일별로 단일 파일과 같은 규칙을 쓴다. 서명·단위·계약·`export`·`#[test]`·추적 속성, 필드·변형의 순서와 타입, 소멸자의 유무, 함수 추가·삭제, 내장 라이브러리 import(`std.*`·`med.*`)가 바뀌면 `declarations, contracts or type layout changed; restart required`다. 가져온 파일의 모듈 선언을 바꾸면 로더의 `edited source failed checking [E_MODULE_NAME] at …/ward/left.sal:1:8`이다. 같은 파일 안에서 선언 순서만 바꾼 본문 편집은 적용한다. 새 모듈을 가져오거나 빼는 편집, 시작 소스의 모듈 선언, 파일 번호(읽는 순서)·경로·논리 이름의 변화는 `the linked source files, their module names, imports or load order changed; restart required`다.
- **오류에서 복구.** 시작 소스가 사라지면 편집기가 확인한 바이트와 해시(fingerprint)가 다르므로 `source changed while preparing the reload; retry`(stale)이고, 터미널이나 편집기도 시작 소스를 읽지 못한 경우에만 `cannot read the edited source`다. 구문·타입 오류는 `edited source failed checking [E_SYNTAX] at …/src/ward/right.sal:4:21`처럼 그 파일과 새 바이트의 행·열이다. 가져온 파일을 지우면 그 import 위치의 `[E_MODULE_NOT_FOUND]`, 시작 소스를 읽을 수 없으면 `cannot read the edited source`다. 파일이 FIFO 같은 특수 파일로 바뀐 경우도 지운 경우와 같은 답을 곧바로 낸다. 바뀐 비동기 함수(그 모듈의 함수)에 실행·대기 중인 퓨처가 있으면 `an edited async function has a live or queued future; retry after it finishes`이고, 다른 모듈의 같은 이름 비동기 함수는 영향을 주지 않는다. 어느 실패든 함께 고친 다른 파일까지 적용하지 않고 원래 코드·중단점·원문으로 계속하며, 고쳐 저장한 뒤 다시 `reload`한다.
- **기록하는 세션과 고정한 세션.** `debug --record`도 같은 규칙으로 본문을 바꾸고, 적용한 판마다 교체 지점을 기록에 남긴다. [아래 절](#기록하는-디버그-세션에서-함수-본문-바꾸기)을 본다. `replay --debug`는 `replay-linked` 사유로, `debug --schedule-path`는 `replay uses a fixed source`로 거부한다. 이 두 세션의 `ready`에는 `linkedReload`가 없고, 소스 목록 판 1만 승인한 편집기에는 이전 버전과 같은 `reloaded` 상태(경로 고정은 `linked`, 재생은 `replay-linked`)로 답한다. 거부는 기록의 바이트·사건·교체 지점·실행 결과를 바꾸지 않는다. 단일 소스의 핫 리로드는 이전과 같고, 그 기록·재생은 [단일 소스 절](#단일-소스-프로그램의-여러-판중단-디버그-기록-재생하기)을 본다. 여러 판 기록은 리비전별 소스 저장소로 결정적으로 재생한다([아래 절](#판별-원문을-저장하고-여러-판-기록을-재생하기)). 네이티브 실행 파일의 핫 리로드, 파일 묶음·타입 배치를 바꾸는 편집은 아직 지원하지 않는다.

VS Code에서는 같은 `.salproj`나 시작 소스로 F5를 누른 뒤 **수정한 함수 본문 적용**을 실행하거나, `salus.debug.reloadOnSave`가 켜진 상태에서 참여 파일을 저장한다. [VS Code 핫 리로드](../editors/vscode/README.ko.md#디버깅-중-함수-본문-바꾸기)

## 실행을 기록하고 중단점에서 다시 열기

저장소 루트에서 다음 명령으로 타임아웃을 한 번 실행하고 재생할 수 있다. 예제는 가상 시계 3에서 자식을 취소하고 `timeout`을 출력한다.

```sh
SALUS=./compiler/prototype/build/salus
"$SALUS" run --record timeout.salrec --schedule sender-first examples/timeout.sal
"$SALUS" replay timeout.salrec --info
"$SALUS" replay timeout.salrec --engine mir --trace-tasks
"$SALUS" replay timeout.salrec --debug
```

디버거에 `continue`를 입력하면 기록한 실행을 끝까지 진행한다. 소스를 옮겼다면 `--source 새경로.sal`을 준다. `--source`에 `.salproj`를 주면 그 프로젝트의 `entry`를 연다. MIR로 재생할 때 `--trace-mir`를 주면 `run --engine mir --trace-mir`와 같은 적중 줄을 표준 오류에 쓴다. AST로 재생하는 기록(`--engine ast` 또는 `--engine` 없이 AST로 기록한 파일)에 주면 사용법 오류(종료 코드 2)다. 재생기는 실행 전에 소스와 입력을 검사하고, 실행 중에는 경합 시 선택한 태스크와 가상 시계의 이동을 확인한다. 끝에서는 소비한 입력과 반환값 또는 런타임 패닉 위치를 대조한다. `Err`와 패닉을 재현하면 1, 그 밖의 일치하는 반환은 0, 키·소스·입력·재생 불일치는 2다. 한 기록을 AST와 MIR 양쪽에서 열 수 있으며, 중단점 디버깅은 MIR을 쓴다.

| 프로그램 입력 | 기록할 때 | 다시 열 때 |
|---|---|---|
| 입력을 읽지 않거나 빈 입력을 읽음 | `run --record R.salrec FILE.sal` | `replay R.salrec` |
| 터미널 또는 입력 파일 | `run --record R.salrec [--input 원본.txt] FILE.sal` | `replay R.salrec --input 원본.txt`. 터미널에 직접 입력했다면 같은 바이트를 담은 파일을 준다. |
| 함께 보관할 합성 테스트 입력 | `run --record R.salrec --embed-input --input 합성.txt FILE.sal` | `replay R.salrec`. 원래 입력 파일을 지운 뒤에도 재생할 수 있다. |

기본 기록에는 프로그램이 읽은 바이트의 길이와 해시를 넣는다. 줄 끝의 LF·CRLF도 해시에 반영한다. 읽지 않은 뒷부분은 재생에 영향을 주지 않는다. 재생은 기록의 종류(완주·중단·여러 판)와 상관없이 `--input`에서 기록이 소비한 바이트 수만큼만 버퍼 없이 읽으므로, FIFO·파이프·`/dev/stdin`에는 그 뒤의 바이트가 그대로 남는다. 소비한 바이트가 0이면 열 수 있는지만 보고(비차단) 기다리지 않는다. 정규 파일에서의 결과와 `cannot read replay input file`·`replay input has changed`는 이전 버전과 같다. `--embed-input`은 소비한 원문까지 암호화해 담으므로 합성 데이터에 사용한다. 빌드한 실행 파일도 같은 형식으로 스스로 기록한다. [아래 절](#빌드한-실행-파일의-실행-기록) 임상 데이터의 형식 보존 가명화와 외부 장치의 기록은 후속 범위다.

`.salrec`은 파일마다 새 난수를 사용해 XChaCha20-Poly1305로 인증·암호화한다. 사용자 키는 `$XDG_STATE_HOME/salus/record.key` 또는 `~/.local/state/salus/record.key`에 처음 기록할 때 생성된다. 재생에는 같은 키가 필요하다. macOS·Linux에서 기록과 키는 소유자만 읽고 쓸 수 있게 생성하며, 기존 목적지 파일은 보존한다. 한 실행에서 소비한 입력은 최대 16 MiB, 이벤트는 최대 100만 건이다. 외부 입력 이벤트의 형식 슬롯은 v1·v2에서 비워 둔다. [Monocypher 인증 암호화](https://monocypher.org/manual/aead)

### 로컬 모듈을 가져온 프로그램의 실행 기록

`import dose.rate;`처럼 로컬 모듈을 가져온 프로그램도 디버거 없이 기록하고 재생한다. 시작 소스 또는 `.salproj`를 주면 되고, `.salproj`가 다른 디렉터리에 있어도 프로젝트의 `entry`와 그 디렉터리(모듈 뿌리)를 쓴다. 저장소 루트에서 다음 명령을 실행한다. 기존 기록 파일은 덮어쓰지 않으므로, 기록과 적중 출력은 매번 `mktemp -d`로 만든 새 디렉터리에 둔다.

```sh
SALUS=./compiler/prototype/build/salus
WORK="$(mktemp -d)"
"$SALUS" run --engine mir --record "$WORK/infusion.salrec" examples/modules/infusion.salproj
"$SALUS" replay "$WORK/infusion.salrec" --info
"$SALUS" replay "$WORK/infusion.salrec" --engine ast
"$SALUS" replay "$WORK/infusion.salrec" --trace-mir 2> "$WORK/hits.txt"
```

`--info`는 `{"version":2,"engine":"mir","input":"empty","events":3,"sources":6,"debugger":false}`를 쓴다. `sources`는 연결한 파일 수다. 이 협상하지 않은 질의의 `debugger:false`는 이전 버전과 바이트가 같으며, v2를 디버거 없이 재생하는 이전 편집기 확장을 위한 값이다. 디버거로 여는지는 [협상 질의](#저장한-v2-기록을-디버거로-재생하기) `--info --debug-sources 1`이 알린다. 경로·모듈 이름·해시와 입력 원문은 보이지 않으며 소스나 입력 파일이 없어도 같은 결과다. AST로 재생해도 표준 출력·감사·종료 코드가 기록할 때와 같다. `"$WORK/hits.txt"`에는 `hit {"point":…,"file":0,"path":…}`처럼 파일 번호와 경로가 있는 적중 줄이 남는다.

| 경우 | 결과 |
|---|---|
| 같은 트리를 옮기거나 시작 소스 이름을 바꿈 | `replay R.salrec --source 새위치/새이름.sal` 또는 `--source 새위치/프로젝트.salproj`로 실행한다. 진단과 적중은 새로 읽은 경로를 쓴다. 기본 위치(기록할 때의 시작 소스 절대 경로)에 파일이 없으면 `use --source FILE`을 안내하고 종료 코드 2다. |
| 가져온 모듈을 고치거나(주석·공백 포함) 지우거나 이름을 바꿈, 새로 잘못된 소스 | 프로그램 입력을 읽거나 출력·감사를 내기 전에 `salus: replay source has changed`, 종료 코드 2다. 직접 가져오지 않고 다른 모듈을 거쳐 가져온 모듈도 같다. |
| 가져오지 않은 `.sal` 파일을 같은 디렉터리에 추가함 | 영향이 없다. 재생기도 일반 로더처럼 `import` 선언만 따라 읽는다. |
| `replay R.salrec --debug` | 로더가 다시 읽은 파일 묶음으로 읽기 전용 디버거를 연다. [아래 절](#저장한-v2-기록을-디버거로-재생하기)을 본다. |
| `debug --record` | 같은 v2 기록을 MIR 디버그 세션에서 만든다. 적용한 `reload` 없이 끝까지 실행하면 위와 같이 재생하고, 끝나기 전에 멈추면 [멈춘 자리까지 재생하는](#중단한-디버그-세션의-기록을-그-자리까지-재생하기) 중단 기록, `reload`로 본문을 바꾸면 리비전별 소스 저장소로 재생하는 여러 판 기록이다. [아래 절](#여러-파일-프로그램의-디버그-세션-기록하기)을 본다. |
| `--input`, `--embed-input`, 입력을 읽지 않는 프로그램 | 위 표와 같다. `--info`의 `input`이 `external`·`embedded`·`empty`다. |

다음 명령은 같은 트리를 위의 `"$WORK"` 안의 새 디렉터리로 복사해 재생하고, 복사본의 가져온 모듈을 바꾸면 거부되는 것을 보여 준다. 저장소의 `examples/modules`와 다른 위치의 파일은 바꾸지 않는다.

```sh
MOVED="$WORK/moved-modules"
cp -R examples/modules "$MOVED"
"$SALUS" replay "$WORK/infusion.salrec" --source "$MOVED/app.sal"
printf '\n' >> "$MOVED/dose/round.sal"
"$SALUS" replay "$WORK/infusion.salrec" --source "$MOVED/infusion.salproj"   # replay source has changed, 종료 코드 2
```

단일 소스이거나 `import std.io;`처럼 내장 라이브러리만 가져온 프로그램은 이전과 같은 v1 기록(`SALREC01`)을 만들고, 이전 판이 만든 v1 기록도 그대로 열며 디버거로 재생한다. 연결한 프로그램은 v2 기록(`SALREC02`)이다. 두 판 모두 자기 머리를 인증 데이터로 묶으므로 머리만 바꾼 파일은 `recording authentication failed`로 거부한다. v2는 암호화한 본문에 기본 시작 소스 위치, 로더가 읽은 순서의 파일 목록(0번 시작 소스와 모듈 뿌리에 대한 각 모듈의 논리 이름, 원래 바이트의 SHA-256), 모든 파일을 묶은 식별값과, 패닉이면 그 파일 번호·행·열을 담는다. 소스 원문은 어느 판에도 저장하지 않는다. 그래서 `ward/left.sal`과 `ward/right.sal`이 같은 4행 21열에서 실패해도 두 기록을 구별하고, 재생한 실패의 파일이 다르면 `outcome differs from the recording`(종료 코드 2)이다. 파일 목록은 비교에만 쓰며 그 이름으로 파일을 찾아 읽지 않는다. 목록의 개수(2–1024)·이름 모양·중복·해시 형식·실패 파일 번호가 맞지 않거나 잘린 기록은 `invalid or unsupported recording`이다. [회귀 자료](../tests/prototype/cases/recording/linked/app.sal)

#### 저장한 v2 기록을 디버거로 재생하기

`replay R.salrec --debug`는 AST·MIR 어느 엔진으로 저장한 v2 기록이든 적용한 리로드 없이 끝까지 실행한 기록이면 MIR 디버거 아래에서 다시 실행한다(디버그 세션의 중단 기록은 [멈춘 자리까지](#중단한-디버그-세션의-기록을-그-자리까지-재생하기) 열고, 여러 판 기록은 [`--sources-from`](#판별-원문을-저장하고-여러-판-기록을-재생하기)과 함께 연다). 디버거는 [일반 여러 파일 디버거](#여러-파일-프로그램을-디버거로-따라가기)와 같다. `sources`, `b FILE_ID:LINE [hit ...] [if ...]`, 단계 실행, `panic on`, `watch`, `bt`·`locals`를 쓸 수 있고, 위치는 다시 읽은 파일의 경로로 보인다. 프로그램 입력은 기록(포함한 입력) 또는 `--input`에서, 디버거 명령은 표준 입력에서 따로 읽는다. 위 절의 `"$SALUS"`와 `"$WORK"`(새 `mktemp -d` 디렉터리)를 그대로 쓴다.

```sh
"$SALUS" replay "$WORK/infusion.salrec" --info --debug-sources 1
printf 'sources\nb 2:8\nc\nbt\nlocals\nd 2:8\nc\n' | "$SALUS" replay "$WORK/infusion.salrec" --debug
```

첫 명령은 `{"version":2,"engine":"mir","input":"empty","events":3,"sources":6,"debugger":true}`를 쓴다. 두 번째 명령은 `sources`가 보여 준 2번 파일 `dose/round.sal`의 8행에서 `[breakpoint] dose.round::nearest at …/examples/modules/dose/round.sal:8:5`로 멈추고, `bt`는 `dose.rate::ml_per_hour`와 `main`을, `locals`는 `numerator: i32 = 15000`과 `denominator: i32 = 120`을 보여 준다. 이 함수는 뒤에서 한 번 더 불리므로 `d 2:8`로 중단점을 지운 뒤 `c`로 계속한다. 남은 실행을 기록한 태스크 배정·가상 시계 그대로 끝내고 결과를 대조한 뒤 `[program finished]`, 종료 코드 0이다. 중단점을 남긴 채 명령이 끝나면 두 번째 호출에서 다시 멈춘 뒤 명령 입력의 EOF로 `[session ended; program stopped]`를 쓰고, 대조하지 않은 채 역시 종료 코드 0으로 끝난다. 옮긴 사본은 `--source "$MOVED/infusion.salproj"`처럼 연다. 배너·정지 위치·진단도 그 사본의 경로를 쓴다.

| 질의·경우 | 결과 |
|---|---|
| `replay R.salrec --info` | 입력 경계가 있는 기록에만 `inputBoundaries`로 개수를 쓴다(세 질의 공통). 경계 없는 기록의 출력은 이전 버전과 같은 바이트다. v2는 `"debugger":false`이며, 이 값을 보고 v2를 디버거 없이 재생하는 이전 편집기 확장도 그대로 동작한다. |
| `replay R.salrec --info --debug-sources 1` | 소스 목록 판 1을 이해하는 클라이언트의 협상 질의다. 적용한 리로드 없이 완주한 v2이면 `"debugger":true`(`replay --debug`로 열 수 있음)다. v1의 출력은 `--info`와 같고, 리로드 뒤 완주했거나 끝나기 전에 멈춘 세션은 `--info`와 같이 `"debugger":false`(v2)와 `replayable`·`interrupted`·`reloads`를 쓰고, 현재 버전의 CLI가 쓴 중단 기록은 끝에 멈춘 자리 `end`를 더한다([아래 절](#중단한-디버그-세션의-기록을-그-자리까지-재생하기)). 두 질의 모두 기록을 인증해 메타데이터만 읽으며 소스·입력 파일이 필요 없고 프로그램을 실행하지 않는다. |
| `replay R.salrec --info --debug-sources 1 --summary` | 기록을 여는 방식만 정하는 클라이언트의 요약 질의다(옵션 순서 무관). 협상 질의와 같되 편집·중단한 세션은 교체 지점 목록 `reloads` 대신 그 수 `reloadCount`를 쓰므로, 응답이 교체 지점 수와 상관없이 161바이트 이하다. 교체 지점마다 실행 순번을 담은 여러 판 기록은 끝에 `sourcesFrom`이 붙어 177바이트 이하이고, 멈춘 자리를 담은 중단 기록은 끝에 `end`가 더 붙어 332바이트 이하다. 입력 경계 수는 최대 24바이트를 더해 전체 상한은 356바이트다. 재생할 수 있는 기록의 요약은 협상 질의와 바이트가 같다. 기록을 읽는 검사와 오류는 두 질의와 같다. |
| `--info --debug-sources 2`처럼 지원하지 않는 판(`unsupported --debug-sources protocol (this salus supports 1)`), `--info` 없이 `--debug-sources`를 줌(`--summary`가 함께 있어도 `--debug-sources requires --info`), `--debug-sources` 없이 `--summary`를 줌(`--info`가 있든 없든 `--summary requires --info --debug-sources 1`), `--info`에 다른 옵션을 섞거나 옵션을 반복함(`invalid or repeated replay option`) | 기록을 열기 전에 사용법 오류(종료 코드 2)다. 이 판보다 이전 CLI는 `--summary`를, 그보다 이전 CLI는 `--debug-sources` 자체를 `invalid or repeated replay option`으로 거부한다. |
| 디버거 배너 전 | 키 인증, 시작 소스의 해시, 로더가 읽은 모든 파일의 논리 이름·순서·해시와 결합 식별값, 포함하거나 `--input`으로 준 입력의 소비한 앞부분을 확인한다. 하나라도 다르면 배너·첫 정지·출력·감사 없이 기존 오류(`replay source has changed`, `replay input has changed`, `recording authentication failed` 등)와 종료 코드 2다. 기록의 이름으로 파일을 찾아 열지 않는다. |
| 자연 종료 | 남은 스케줄 사건과 소비한 입력, 반환값 또는 패닉의 파일 번호·행·열을 대조한다. 결과가 일치하면 `[program finished]`와 종료 코드 0, `Err`에서는 같은 완료 표시와 종료 코드 1이다. 패닉은 원래 진단과 코드 1을 낸다. 종료 코드 0만으로는 아래의 중간 종료와 구별되지 않으므로, 터미널에서는 `[program finished]`가 대조를 통과했다는 표시다. 다르면 이미 실행한 출력은 남지만 `[program finished]`를 쓰지 않고 `salus: Schedule replay …` 또는 `replay input consumption or outcome differs from the recording`과 종료 코드 2다. |
| `q`, 명령 입력의 EOF, 편집기 연결 종료 | 프로그램을 멈추고 종료 코드 0이다. 남은 사건과 결과는 확인하지 않았으며, 기록 파일은 쓰지 않으므로 같은 기록을 다시 열면 처음부터 재생한다. |
| `reload` | 기록한 파일 묶음은 읽기 전용 스냅숏이므로 `this replay debugs the recorded linked files as a fixed, read-only snapshot and cannot reload`라고 답한다. 단일 소스 v1 재생의 응답은 이전과 같다. |
| `--debug`와 `--engine`을 함께 줌 | `--debug selects the MIR debugger`, 종료 코드 2다. |

VS Code의 **실행 기록 재생**은 먼저 요약 질의를 보내고, `debugger:true`이면 첫 문장과 패닉에서 멈추는 디버거로 연다. 끝까지 실행한 여러 판 기록(`"sourcesFrom":true`)은 리비전별 소스 저장소 폴더를 고르게 한 뒤 같은 디버거로 연다([편집기 재생](#편집기에서-여러-판-기록을-재생하기)). 멈춘 자리(`end`)를 담은 중단 기록은 그 자리까지 같은 디버거로 연다(여러 판이면 저장소 폴더를 고른다, [아래 절](#중단한-디버그-세션의-기록을-그-자리까지-재생하기)). 실제 이전 CLI가 그 문법을 거부할 때(종료 코드 2, 빈 표준 출력, 첫 줄 `salus: invalid or repeated replay option`)만 협상 질의로, 그것도 거부하면 `--info`로 다시 묻고 이전처럼 디버거 없이 재생한다. 인증·읽기·형식 오류와 시간 초과는 그대로 알린다. 요약의 표준 출력과 모든 질의의 표준 오류는 356바이트까지만 받는다(더 긴 표준 오류는 읽고 버린다). 이전 CLI의 상세 응답은 교체 지점이 많으면 184 MiB 남짓까지 커지므로 모아 두지 않고 읽는 대로 해석한다. [VS Code 기록 재생](../editors/vscode/README.ko.md#실제-실행을-기록하고-다시-재생하기)

#### 여러 파일 프로그램의 디버그 세션 기록하기

`debug --record R.salrec`는 [일반 여러 파일 디버거](#여러-파일-프로그램을-디버거로-따라가기)의 세션을 그대로 v2 기록으로 저장한다. 기록하는 파일 묶음, 논리 이름과 해시는 디버거를 시작할 때 로더가 읽은 바이트다. 위 절의 `"$SALUS"`와 `"$WORK"`(새 `mktemp -d` 디렉터리)를 그대로 쓴다.

```sh
printf 'sources\nb 2:8\nc\nbt\nd 2:8\nc\n' | "$SALUS" debug --record "$WORK/session.salrec" examples/modules/infusion.salproj
"$SALUS" replay "$WORK/session.salrec" --info
"$SALUS" replay "$WORK/session.salrec" --engine ast
printf 'b 2:8\nc\nq\n' | "$SALUS" debug --record "$WORK/stopped.salrec" examples/modules/infusion.salproj
"$SALUS" replay "$WORK/stopped.salrec" --info
"$SALUS" replay "$WORK/stopped.salrec"   # 멈춘 자리까지 재생하고 한 줄로 알린다, 종료 코드 0
```

첫 세션은 `dose/round.sal` 8행에서 멈춘 뒤 끝까지 실행해 `[program finished]`, 종료 코드 0이다. 이 기록은 디버거 없는 `run --engine mir --record`와 같은 완주 기록이므로 `--info`가 `{"version":2,"engine":"mir","input":"empty","events":3,"sources":6,"debugger":false}`를 쓰고, AST·MIR·`replay --debug`에서 같은 출력으로 재생하며 이전 버전 CLI도 그대로 연다. 두 번째 세션은 같은 자리에서 `q`로 멈춰 `[session ended; program stopped]`, 종료 코드 0이다. `--info`는 협상 질의(`--debug-sources 1`)에서도 `{"version":2,"engine":"mir","input":"empty","events":0,"sources":6,"debugger":false,"replayable":false,"interrupted":true,"reloads":[],"end":{"kind":"site","task":"1","revision":1,"source":2,"line":8,"column":5,"sequence":"7"}}`이다. 끝의 `end`가 멈춘 자리(2번 파일 8행 5열, 실행 순번 7)이고, 재생은 그 자리까지 실행한 뒤 `salus: reached the end of the interrupted recording: the session stopped at …/examples/modules/dose/round.sal:8:5 (task 1)`을 쓰고 종료 코드 0이다. [아래 절](#중단한-디버그-세션의-기록을-그-자리까지-재생하기)

| 세션의 끝 | 기록 |
|---|---|
| 적용한 `reload` 없이 정상 반환(`unit`·음수 포함), 또는 패닉(`panic on`으로 멈춘 뒤 계속한 경우 포함) | 재생할 수 있는 완주 기록이다. 패닉이면 원래 진단과 종료 코드 1로 끝나며, 행·열이 같은 두 모듈의 실패도 파일 번호로 구별해 담는다. |
| 첫 프롬프트를 포함한 `q`, 명령 입력의 EOF, 편집기 명령 채널(FD 3)의 EOF | 끝나기 전에 멈춘 중단 기록이다. 실제로 관찰한 스케줄 사건과 소비한 입력의 앞부분만 담고 반환값·패닉은 쓰지 않는다. `panic on`으로 패닉에서 멈춘 뒤 `q`로 끝내면 패닉을 확정하지 않은 중단 기록이다. 종료 코드 0이다. 현재 버전의 CLI는 세션이 멈춘 자리(그 정지, 첫 go 전, 또는 입력을 기다리던 읽기)도 담아 [그 자리까지 재생한다](#중단한-디버그-세션의-기록을-그-자리까지-재생하기). 기록하는 편집기 세션은 프로그램이 `io::read_line()`에서 입력을 기다리는 동안에도 명령 채널을 함께 지켜보므로, 그때 채널이 닫혀도 강제 종료를 기다리지 않고 같은 중단 기록으로 끝난다. 이미 읽어 간 바이트(줄 끝 없는 앞부분 포함)만 담고, 채널이 닫힌 뒤에 온 입력은 읽지 않으며 그 뒤의 출력·감사·결과도 없다. 그동안 받은 명령은 버리지 않고 다음 정지에서 처리한다. 그동안 명령이 1 MiB를 넘게 쌓이거나 두 입력을 함께 기다릴 수 없으면, 감시 없이 입력을 읽지 않고 `salus: the debug session ended: …`로 이유를 알린 뒤 같은 중단 기록으로 끝낸다. |
| 명령 채널은 열린 채 프로그램 입력만 끝남 | 중지가 아니라 실제 입력의 EOF다. 빈 입력이나 줄 끝 없는 마지막 줄을 그대로 읽고 프로그램이 계속 실행한다. |
| `reload`로 본문을 바꿈 | 적용한 판마다 교체 지점을 담은 여러 판 기록이다. 끝까지 실행한 기록은 판마다의 원문을 공급하는 `replay --sources-from DIR`로만 재생하고, 위처럼 멈춘 기록도 같은 저장소로 멈춘 자리까지 재생한다. 디스크를 시작할 때의 바이트로 되돌려도 `--sources-from` 없는 `replay`는 소스를 읽기 전에 거부한다. [아래 절](#기록하는-디버그-세션에서-함수-본문-바꾸기)을 본다. 같은 바이트이거나 거부한 `reload`는 기록을 바꾸지 않는다. 그래서 적용한 리로드가 한 번도 없이 끝까지 실행한 세션의 완주 기록은 시작할 때의 해시를 담으므로, 그 뒤 디스크의 모듈을 고쳤다면 재생은 `replay source has changed`(종료 코드 2)이고 시작할 때의 바이트로 되돌리면 재생한다. |
| 프로세스를 강제로 끝냄 | 기록을 게시하지 않을 수 있다. 게시한 파일은 늘 완전하다. |

디버거 명령(`c`, `s`, `bt`, `locals`, `watch` 등)은 프로그램 입력이나 스케줄 사건이 되지 않는다. `--input`이 없으면 프로그램과 디버거가 표준 입력을 나눠 읽지만, 기록에는 프로그램이 소비한 바이트(CRLF 포함)만 들어가고 `--embed-input`도 그 바이트만 담는다. 이름 있는 `--schedule`, `--trace-mir`, `--trace-tasks`, `--trace-result`는 함께 쓸 수 있고, `--schedule-path`·`--expect-replay`와는 이전처럼 함께 쓸 수 없다(종료 코드 2).

기록은 세 단계로 나뉜다. 시작 전에 목적지가 없고(심볼릭 링크·디렉터리도 있는 것으로 본다) 그 디렉터리에 쓸 수 있는지, 입력 파일과 소스를 확인한다. 하나라도 틀리면 배너·프로그램 출력 없이 끝나고 기록을 만들지 않는다. 키는 터미널 세션이면 배너 전에, 편집기 세션이면 아래의 성립 시점에 준비한다. 세션이 끝나면 완성한 내용을 같은 디렉터리의 비공개 임시 파일에 쓰고 디스크에 내린 뒤 덮어쓰지 않는 링크로 게시한다. 같은 빈 목적지로 두 세션을 시작하면 먼저 게시한 세션만 이기고, 늦은 세션은 `recording already exists; choose a new filename`, 종료 코드 2로 끝나며 이긴 파일의 바이트·권한은 그대로다. 세션 도중 그 이름에 파일·심볼릭 링크·디렉터리가 생겨도 같다.

`--editor`로 기록하는 편집기는 `ready` 뒤에 `sources 1`로 소스 목록 판 1을 승인해야 한다. 목록을 모두 받은 때가 세션의 성립이며, 그 뒤 `go` 전후 어디서든 명령 채널이 닫히면 중단 기록을 게시한다. 승인하지 않은 이전 편집기가 `go`를 보내면 이전처럼 프로그램 효과 전에 `E_MODULE_UNSUPPORTED`(종료 코드 1)이고, 승인 전에 채널이 닫히면 `salus: no recording was saved: the editor closed the debug session before accepting linked source table 1`과 종료 코드 0이다. 어느 쪽도 기록 파일과 키를 만들지 않는다. 적용한 리로드도 중단도 없는 단일 소스 프로그램의 `debug --record`(v1 기록)는 이전과 바이트가 같다. 리로드하거나 중단한 단일 소스 기록은 순번과 판의 해시, 끝난 자리를 담는다([단일 소스 절](#단일-소스-프로그램의-여러-판중단-디버그-기록-재생하기)). [VS Code에서 기록하는 디버그 세션](../editors/vscode/README.ko.md#실제-실행을-기록하고-다시-재생하기)

#### 기록하는 디버그 세션에서 함수 본문 바꾸기

`debug --record`로 연 여러 파일 세션에서도 `reload`는 [기록 없는 세션](#여러-파일-프로그램에서-함수-본문-바꾸기)과 같은 후보·검사·거부 규칙으로 함수 본문을 바꾸고, 적용할 때마다 기록에 교체 지점 하나를 더한다. 아래 명령은 그 절의 `twins.salproj`를 새 `"$DEMO"`에 처음 상태로 다시 만든 뒤 실행한다. 위 절의 `"$SALUS"`와 `"$WORK"`를 그대로 쓴다.

```sh
DEMO="$(mktemp -d "${TMPDIR:-/tmp}/salus-reload.XXXXXX")"
mkdir -p "$DEMO/src/ward"
for side in left right; do
  printf 'module ward.%s;\n\nexport fn twice(n: i32) -> i32 {\n    let k: i32 = n + n;\n    k\n}\n' "$side" > "$DEMO/src/ward/$side.sal"
done
printf 'module app;\nimport ward.left;\nimport ward.right;\nfn main() {\n    io::println(left::twice(1));\n    io::println(right::twice(1));\n    io::println(left::twice(2));\n    io::println(right::twice(2));\n}\n' > "$DEMO/src/app.sal"
printf 'entry "src/app.sal";\n' > "$DEMO/twins.salproj"
{
  printf 'b 1:5\nc\n'
  sleep 1
  sed -i.bak 's/n + n/n * 10/' "$DEMO/src/ward/left.sal"
  printf 'reload\nc\n'
  sleep 1
  sed -i.bak 's/n + n/n * 100/' "$DEMO/src/ward/right.sal"
  printf 'reload\nd 1:5\nc\n'
} | "$SALUS" debug --record "$WORK/revised.salrec" "$DEMO/twins.salproj"
"$SALUS" replay "$WORK/revised.salrec" --info
"$SALUS" replay "$WORK/revised.salrec"   # --sources-from 없이는 재생하지 않는다, 종료 코드 2
```

첫 `reload`는 `ward.left::twice(1)`에서 멈춘 채 판 2를, 두 번째는 판 2로 시작한 `left::twice(2)`에서 판 3을 게시한다. 표준 출력은 `2`, `2`, `20`, `200`이고 `[program finished]`, 종료 코드 0이다. `--info`는 협상 질의(`--debug-sources 1`)에서도 다음과 같다.

```json
{"version":2,"engine":"mir","input":"empty","events":0,"sources":3,"debugger":false,"replayable":false,"interrupted":false,"reloads":[{"task":"1","revision":1,"source":1,"line":5,"column":5,"changed":[1],"sequence":"3"},{"task":"1","revision":2,"source":1,"line":5,"column":5,"changed":[2],"sequence":"9"}],"sourcesFrom":true}
```

요약 질의(`--info --debug-sources 1 --summary`)는 같은 기록에 `{"version":2,"engine":"mir","input":"empty","events":0,"sources":3,"debugger":false,"replayable":false,"interrupted":false,"reloadCount":2,"sourcesFrom":true}`를 쓴다. `reloads`의 항목 하나가 적용한 리로드 하나다. `task`·`revision`·`line`·`column`은 단일 소스 v1 기록과 같이 멈춘 태스크, 그 프레임의 리비전과 행·열이고, `source`는 멈춘 파일 번호(`sources`의 FILE_ID), `changed`는 그 판이 바로 앞 판에서 바이트를 바꾼 파일 번호, `sequence`는 그 정지의 실행 순번(10진 문자열)이다. 실행 순번은 프로그램을 시작한 뒤 디버거가 정지를 판단한 횟수(모든 문장·계약 앞의 사이트, 패닉, `AtomicI32` 값 변경을 모든 태스크에서 합산)이므로 중단점·단계 실행과 상관없이 그 순간 하나를 가리킨다. 위의 3은 `main` 5행, `left::twice` 4행에 이은 셋째 정지(`left::twice` 5행)이고, 9는 `left::twice`의 5행을 두 번째로 지나는 정지다. 같은 정지에서 연속으로 적용한 리로드는 같은 순번이다. 끝의 `"sourcesFrom":true`는 이 기록을 리비전별 소스 저장소로 재생할 수 있다는 뜻이다(`"replayable":false`는 추가 원문 없이 재생할 수 없다는 뜻 그대로다). 첫 프롬프트에서 `c` 전에 적용하면 정지 지점이 없으므로 `task`가 `"0"`이고 `source`·`line`·`column`·`sequence`가 0이며, 프로그램은 처음부터 새 판으로 실행한다.

| 경우 | 기록 |
|---|---|
| 기록에 담는 것 | 교체 지점마다 멈춘 태스크·프레임 리비전·파일 번호·행·열·실행 순번과, 새 판을 이루는 모든 파일의 결합 식별값(`modules::digest`)·파일별 SHA-256이다. 파일 수·논리 이름·순서는 판 1과 같으므로(바뀌면 `modules`로 거부한다) 다시 담지 않는다. 소스 원문은 어느 판에도 담지 않는다. `--info`는 파일 번호만 보이고 경로·모듈 이름·해시는 보이지 않는다. |
| 같은 바이트, 실패한 `reload` | `source is unchanged`, 구문·타입 오류, `interface`, `modules`, `async`, 편집기의 `stale`·`unreadable`은 판을 만들지 않으므로 기록·사건·교체 지점과 키를 바꾸지 않는다. 적용한 리로드가 하나도 없는 세션의 기록은 이전 버전과 평문까지 같은 완주·중단 기록이다. |
| 리로드한 뒤 `q`, 명령 입력의 EOF, 편집기 명령 채널의 EOF | 관찰한 앞부분과 그때까지의 교체 지점, 멈춘 자리(`end`)를 담은 중단 기록이다(`"interrupted":true`, 결과 없음, `"sourcesFrom":true`). `--sources-from DIR`로 [그 자리까지 재생한다](#중단한-디버그-세션의-기록을-그-자리까지-재생하기). 직전 버전 CLI가 쓴 같은 기록은 멈춘 자리가 없고 `"sourcesFrom":false`이며 재생하지 않는다. |
| 판 1의 바이트로 되돌린 편집 | 새 판이다. `changed`에 되돌린 파일 번호가 다시 나온다. |
| `--sources-from` 없는 `replay`(엔진·`--debug`·`--editor`·`--source`·`--input`과 관계없이) | 기록에는 이후 판의 원문이 없으므로 소스·입력을 읽거나 FD 이벤트를 쓰기 전에 거부한다(종료 코드 2). 끝까지 실행한 기록과 멈춘 자리를 담은 중단 기록은 `this session reloaded function bodies; replay it with --sources-from DIR holding the sources of every revision (salus debug --keep-sources DIR saves them)`이다. 멈춘 자리가 없는 이전 버전의 중단 기록은 `this interrupted recording was saved by an earlier salus and does not record where its session ended; record the session again with this salus to replay it up to that point`이고, 직전 판이 쓴 순번 없는 완주 기록은 이전과 같은 `session was reloaded or interrupted; deterministic replay unavailable (use --info)`다. 판마다의 해시는 그 기록이 실행한 코드를 식별하는 자료로 남는다. [재생](#판별-원문을-저장하고-여러-판-기록을-재생하기) |
| 이전 버전 CLI | 직전 버전은 순번 표지를 모르므로 이 판이 쓴 여러 판 기록을 `--info`와 재생 모두 `invalid or unsupported recording`, 종료 코드 2로 거부한다. 그보다 이전 버전은 v2의 리로드 표지부터 모른다. 직전 판이 쓴 순번 없는 여러 판 기록은 현재 버전에서도 이전과 같은 `--info`(순번·`sourcesFrom` 없음)와 거부 문구다. 적용한 리로드가 없는 기록은 이전 버전과 헤더, 복호화한 내용과 `--info` 출력이 같다(단일 소스의 교체 지점 기록은 이 단위에서는 그대로였고, 뒤의 [단일 소스 절](#단일-소스-프로그램의-여러-판중단-디버그-기록-재생하기)에서 순번을 담게 되었다)(저장할 때마다 무작위 nonce를 새로 쓰므로 암호화한 파일 전체는 같은 CLI로 다시 저장해도 같지 않다). 요약 질의는 그 질의를 모르는 판이 기록을 열기 전에 `invalid or repeated replay option`(종료 코드 2)으로 거부한다. |

편집기는 기록하는 연결 세션의 `ready`에서 `"recordReload":1`을 보고 `sources 1` 뒤에 `revisions 1`을 보내 판을 협상한다. 그 뒤의 명령·이벤트는 [일반 세션](#여러-파일-프로그램에서-함수-본문-바꾸기)과 같다. 이 필드를 모르는 이전 편집기는 협상하지 않으므로 이전과 같은 `linked` 상태를 받고 교체 지점을 남기지 않는다. 직전 버전 CLI는 이 세션에 `recordReload`를 알리지 않는다. VS Code의 기록하는 시작 구성은 `recordFile`과 함께 `keepSources`(리비전별 소스 저장소)를 받아 `--keep-sources`로 넘긴다. [VS Code에서 기록하는 디버그 세션](../editors/vscode/README.ko.md#실제-실행을-기록하고-다시-재생하기)

<!-- terminology-allow: KT-25 (legacy anchor compatibility) -->
#### 판별 원문을 저장하고 여러 판 기록을 재생하기

여러 판 기록에는 원문이 없으므로, 세션이 게시한 판마다의 바이트를 따로 둔 **리비전별 소스 저장소**로 재생한다. `debug --record R.salrec --keep-sources DIR`은 세션이 성립할 때 판 1의 모든 파일을, 리로드를 적용할 때마다 그 판에서 바뀐 파일을 `DIR/<소문자 16진 SHA-256>`(확장자 없음)로 쓴다. `replay R.salrec --sources-from DIR`은 기록한 판을 그 순번의 정지에서 다시 적용하며 실행한다. 아래 명령은 [위 절](#기록하는-디버그-세션에서-함수-본문-바꾸기)과 같은 세션을 저장소와 함께 기록한 뒤 재생한다. 위 절의 `"$SALUS"`와 `"$WORK"`를 그대로 쓴다.

```sh
DEMO="$(mktemp -d "${TMPDIR:-/tmp}/salus-reload.XXXXXX")"
mkdir -p "$DEMO/src/ward"
for side in left right; do
  printf 'module ward.%s;\n\nexport fn twice(n: i32) -> i32 {\n    let k: i32 = n + n;\n    k\n}\n' "$side" > "$DEMO/src/ward/$side.sal"
done
printf 'module app;\nimport ward.left;\nimport ward.right;\nfn main() {\n    io::println(left::twice(1));\n    io::println(right::twice(1));\n    io::println(left::twice(2));\n    io::println(right::twice(2));\n}\n' > "$DEMO/src/app.sal"
printf 'entry "src/app.sal";\n' > "$DEMO/twins.salproj"
{
  printf 'b 1:5\nc\n'
  sleep 1
  sed -i.bak 's/n + n/n * 10/' "$DEMO/src/ward/left.sal"
  printf 'reload\nc\n'
  sleep 1
  sed -i.bak 's/n + n/n * 100/' "$DEMO/src/ward/right.sal"
  printf 'reload\nd 1:5\nc\n'
} | "$SALUS" debug --record "$WORK/kept.salrec" --keep-sources "$WORK/kept" "$DEMO/twins.salproj"
ls "$WORK/kept"
"$SALUS" replay "$WORK/kept.salrec" --sources-from "$WORK/kept"
printf 'b 1:5\nc\nlocals\nc\nlocals\nbt\nc\n' | "$SALUS" replay "$WORK/kept.salrec" --sources-from "$WORK/kept" --debug
```

`ls`는 이름이 64자리 해시인 파일 다섯 개(판 1의 세 파일, 판 2의 `left.sal`, 판 3의 `right.sal`)를 보인다. 세션이 끝난 디스크는 마지막 판이므로 첫 재생은 판 1·판 2의 파일을 저장소에서, 판 3의 파일을 원래 경로에서 읽고 `2`, `2`, `20`, `200`을 출력한 뒤 종료 코드 0이다. 표준 오류는 비어 있다. 두 번째 재생은 디버거 아래에서 같은 실행을 따라간다. 첫 정지 `[breakpoint] ward.left::twice at …/src/ward/left.sal:5:5 (task 1, frame 2)`의 `locals`는 판 1의 `k: i32 = 2`이고, `c`를 받으면 기록한 순번에서 `[recorded reload] revision 2 applied at …/src/ward/left.sal:5:5 (task 1)`을 알린 뒤 계속한다. 둘째 정지는 판 2로 시작한 호출이라 `k: i32 = 20`이고 `bt`의 호출자는 `#1 main at …/src/app.sal:7:5 (frame 1, revision 1)`이다. 그 정지를 지나면 판 3을 같은 방식으로 알리고 `[program finished]`, 종료 코드 0이다.

저장소는 손으로도 만들 수 있다. 재생은 이름과 내용의 해시만 대조한다. 예를 들어 위 `sed -i.bak`이 남긴 판 1의 `left.sal`은 `cp "$DEMO/src/ward/left.sal.bak" "$WORK/kept/$(shasum -a 256 "$DEMO/src/ward/left.sal.bak" | cut -d' ' -f1)"`처럼 넣는다. 그 파일이 저장소에 없으면 재생은 `salus: replay source for revision 1, file 1 is neither at its path nor in the --sources-from directory`, 종료 코드 2다. 어느 기록에도 필요하지 않은 원문은 [`salus sources`](#원문-저장소를-정리하기)로 확인하고 지운다.

| 경우 | 동작 |
|---|---|
| 실행 순번 | 교체 지점마다 그 정지의 순번(`--info`의 `sequence`)을 기록한다. 프로그램을 시작한 뒤 MIR 인터프리터가 디버거에 정지를 물은 횟수다. 모든 문장·계약 앞의 사이트, 패닉(교착 포함), 값이 바뀐 `AtomicI32` 저장에서 하나씩, 모든 태스크를 합산해 센다. 디버거는 그 안에서 멈출지만 정하므로 중단점·조건·히트 횟수·단계 실행·`panic on`·`watch`와 상관없이 같은 순간이 같은 순번이다. 첫 `go` 전의 리로드는 0이다. |
| `--keep-sources DIR` | `debug --record`(터미널·`--editor`)에만 쓴다. 단일 소스 프로그램도 같다([단일 소스 절](#단일-소스-프로그램의-여러-판중단-디버그-기록-재생하기), 직전 버전까지는 사용법 오류였다). `--record` 없이, 다른 명령에 주면 사용법 오류(종료 코드 2)이고 아무것도 만들지 않는다. 목적지 검사 뒤, 키 준비·배너·프로그램 효과 전에 DIR을 확인한다. 없으면 0700으로 만들고(부모는 있어야 한다), 심볼릭 링크이거나 파일이면 `--keep-sources must name a directory that is not a symbolic link`, 만들 수 없으면 `cannot create the --keep-sources directory`다. DIR에는 이 사용자의 읽기·쓰기·검색 권한이 필요하며, 없으면 `cannot write in the --keep-sources directory`다(디렉터리를 읽기용으로 열어 세션 동안 쥔다). 모두 종료 코드 2다. 끝의 `/`는 떼고 확인하므로 `LINK/`처럼 써도 디렉터리를 가리키는 링크는 거부한다. 확인할 때 DIR을 마지막 이름의 심볼릭 링크를 따르지 않고 디렉터리로 한 번 열어 세션이 끝날 때까지 쥐고, 임시 파일·게시·기존 항목 확인을 모두 그 디렉터리 기준으로 한다. 그래서 세션 중 DIR 경로를 다른 디렉터리나 그 링크로 바꿔도 원문은 처음 연 디렉터리에 들어간다. |
| 저장하는 바이트 | 컴파일러가 읽어 그 판으로 게시한 바로 그 바이트다(디스크를 다시 읽지 않는다). 같은 디렉터리의 비공개 임시 파일에 쓰고 디스크에 내린 뒤 덮어쓰지 않는 링크로 게시하며, 권한은 0600이다. 같은 이름이 이미 있으면 링크를 따르지 않고 열어 정규 파일이고 그 내용의 해시가 이름과 같을 때만 통과한다. 같은 내용 파일의 심볼릭 링크, FIFO·디렉터리 같은 항목은 저장한 것으로 치지 않으므로 아래의 저장하지 못한 경우다(FIFO에서 기다리지 않는다). 같은 바이트이거나 실패한 `reload`는 판을 만들지 않으므로 저장소를 바꾸지 않는다. 기록 파일에는 여전히 원문이 없다. |
| 저장하지 못함 | 판 1을 쓰지 못하면 프로그램 효과 전에 `salus: cannot keep a source in the --keep-sources directory`, 종료 코드 2다(기록 파일을 만들지 않는다). 실행 중 리로드한 판을 쓰지 못하면 리로드와 실행은 그대로 두고, 세션 끝에 기록을 게시한 뒤 `salus: the recording was saved, but the sources of a reloaded revision could not be kept in the --keep-sources directory`, 종료 코드 2다(패닉으로 끝난 세션이면 그 진단을 먼저 쓴다). |
| 원문 공급 | 모든 판의 모든 파일에 대해, 일반 경로(기록의 시작 소스 경로 또는 `--source`의 시작 소스와 그 모듈 뿌리)의 디스크 바이트가 그 판의 해시와 같으면 그것을, 아니면 `DIR/<해시>`를 읽어 해시를 다시 확인한다. 일반 경로가 읽을 수 있는 정규 파일이 아니면(FIFO·디렉터리·소켓이거나 열 수 없으면) 기다리지 않고 저장소로 넘어간다. 저장소의 항목은 링크를 따라 읽는다(내용의 해시를 다시 확인한다). 원래 트리가 없어져도 저장소에 모든 판이 있으면 재생한다. 진단·적중·디버거의 경로 이름은 일반 경로다. |
| 효과 전 확인 | 출력·감사·디버거 배너 전에 두 단계로 확인하고, 틀리면 종료 코드 2다. **입력을 읽기 전:** 키 인증과 기록 형식, 위의 범위 밖 조합, 판 1의 원문(로더가 읽는 순서로 파일마다 고르며 파싱·연결한다)과 결합 식별값·논리 이름·순서, 판 2 이후의 원문, 판 1의 검사·디버그 로워링, 판 2 이후의 준비(판 순서로, 일반 로더·검사·디버그 로워링과 기록하는 세션과 같은 리로드 비교 `modules`·`interface`)다. 여기서 끝나면 `--input`의 파이프·표준 입력은 한 바이트도 읽지 않는다. 빠진 원문은 `replay source for revision R, file F is neither at its path nor in the --sources-from directory`, 해시가 다른 저장소 파일은 `replay source for revision R, file F in the --sources-from directory does not match the recording`이다(경로·모듈 이름·해시는 쓰지 않는다). 판 1을 포함해 어느 판이든 다시 만들지 못하면 `recorded revision N cannot be rebuilt: …`다. 파싱·검사·로워링 실패는 `its sources failed checking [E_TYPE]`처럼 진단 코드만, 리로드 비교의 실패는 그 사유(`interface`·`modules`의 문구)를 쓰고, 판 1의 로더가 기록한 소스 표보다 많은 파일을 요구하면 그 경로를 읽지 않고 `the loader read a different set of files`다. **입력을 읽은 뒤:** 외부 입력은 그다음에 열고 읽는다. 외부 입력을 소비한 기록에 `--input`이 없으면 아무것도 읽지 않고 `replay requires --input FILE …`이다. `--input FILE`을 주면 세 경우다. 파일을 열 수 없으면(디렉터리 포함) 읽기 전에 `cannot read replay input file`, 기록한 바이트 수를 채우기 전에 EOF가 오면 그때까지 읽은 뒤 `replay input has changed`, 기록한 바이트 수를 다 읽은 뒤 입력 해시가 다르면 역시 `replay input has changed`다. 뒤의 두 경우에 파이프·표준 입력에서 읽은 바이트는 돌아오지 않는다. 포함한 입력(`--embed-input`)은 파일을 읽지 않고 기록에서 꺼내 같은 해시(fingerprint)를 대조한다. 어느 단계의 거부든 종료 코드 2이고 프로그램 출력·감사·디버거 배너는 없다. |
| 실행 | 디버그 로워링한 MIR을 기록한 스케줄·입력으로 실행하며 순번이 교체 지점과 같아지는 정지에서 그 판을 적용한다(같은 정지의 연속 리로드는 기록 순서대로 모두). 그 정지의 태스크·프레임 리비전·파일·행·열이 다르면 `replay reached the stop of recorded revision N at a different place than the recording`, 순번에 이르기 전에 끝나면 `replay ended before reaching the stop of every recorded revision`, 종료 코드 2다. 자연 종료에서는 기존 재생과 같이 남은 사건·소비한 입력·결과를 대조한다. 디버거 없는 재생의 표준 출력·감사·종료 코드는 원래 세션의 프로그램과 같다(정상 0, 기록한 패닉은 원래 진단과 1). `--input`, `--trace-result`, `--trace-tasks`, `--trace-mir`(디버그 로워링의 적중)를 함께 쓸 수 있다. |
| `--debug --editor` | 편집기 브리지(명령 FD 3, 이벤트 FD 4)로 같은 재생을 연다. 위의 효과 전 확인을 모두 마친 뒤에야 `ready`를 쓰므로, 거부는 터미널 재생과 같은 문구·종료 코드 2이고 편집기 채널에는 아무 이벤트도 쓰지 않는다. 연결 `ready`에 `"replayReload":1`이 붙고, `sources 1` 뒤에 `revisions 1`을 보낸 클라이언트에게만 기록한 판을 알린다. 소스 목록만 승인하고 판을 협상하지 않은 채 `go`를 보내면 프로그램 출력·태스크 시작 전에(외부 입력은 `ready` 전의 효과 전 확인에서 이미 읽었다) `this editor debugger cannot show the recorded revisions of this replay; update the Salus extension, or run salus replay --sources-from DIR --debug in a terminal`, 종료 코드 2다(소스 목록도 승인하지 않은 이전 클라이언트는 이전과 같은 `E_MODULE_UNSUPPORTED`). 판마다 기록하는 편집기 세션의 판 게시와 같은 `reloaded`(`"status":"applied"`, 리비전별 소스 표 `sources`, `revision`·`hash`·`lines`)에 `"recorded"`를 더해 알린다. 값은 그 판을 적용한 정지의 `task`·`source`·`line`·`column`(열은 그 프레임의 판 원문으로 센 UTF-16)이고 첫 `go` 전의 판이면 `{}`이며, 이 필드를 빼면 기록 세션의 이벤트와 바이트가 같다. 터미널과 같이 정지의 판은 그 정지의 `go` 뒤, 첫 `go` 전의 판은 시작하는 `go` 뒤 프로그램 효과 전에 적용하고, 판마다 다음 `go`까지 명령을 받으므로 클라이언트는 다음 판을 설치하기 전에 그 판 기준으로 중단점을 다시 건다(새 판의 규칙은 비어 있다). 구독하지 않은 패닉·데이터 변경의 정지도 순번에 들므로 그 판도 같은 이벤트로 알린다. 프레임과 위치의 `revision`은 그 프레임이 시작한 판이다. 컴파일러는 판 2 이후의 원문을 보내지 않는다. 클라이언트는 리비전별 소스 표의 해시로 그 판의 바이트를 원래 경로(같은 해시일 때)나 `DIR/<해시>`에서 고른다. 클라이언트의 `reload`는 `replay-linked`, 명령 채널의 EOF는 대조 없이 종료 코드 0이다. [아래 예](#편집기에서-여러-판-기록을-재생하기) |
| `--debug` | [디버거 재생](#저장한-v2-기록을-디버거로-재생하기)과 같은 규칙이다. 기록한 리로드는 그 순번에서 자동으로 적용한다. 판 하나를 적용할 때마다 사용자의 중단점을 그 판에 다시 걸고(실행할 수 없는 줄이 된 중단점은 기록 세션의 `reload`처럼 `breakpoint on …: line has no executable statement`로 알린다) 표준 오류에 `[recorded reload] revision N applied at FILE:LINE:COLUMN (task T)`(첫 `go` 전이면 배너 앞에 `… applied before the program started`) 한 줄로 알린다. 같은 정지에서 여러 판을 적용하면 판마다 이 순서이므로 경고가 기록 세션과 같은 순서로 나온다. 사용자의 `reload`는 `replay-linked` 문구로 거부한다. 이전 버전의 프레임은 이전 버전의 원문·위치로 보인다. `q`와 명령 입력의 EOF는 대조 없이 종료 코드 0이다. |
| 범위 밖 | `--engine ast`(끝까지 실행한 여러 판 기록은 `a reloaded recording replays only with the MIR engine`, 멈춘 자리를 담은 여러 판 중단 기록은 `an interrupted recording replays only with the MIR engine`, 모두 종료 코드 2), 멈춘 자리가 없는 이전 버전의 중단 기록(v1·v2, `this interrupted recording was saved by an earlier salus …`), 이전 판이 쓴 순번 없는 여러 판 기록(`this recording does not number the stops of its reloads; …`), 여러 판이 아닌 기록(`--sources-from requires a recording of a linked debug session that reloaded function bodies`, 이전 버전과 같은 문구이며 단일 소스 기록에도 쓴다)은 소스·입력을 읽기 전에 종료 코드 2다. `--info`와 함께 쓰면 사용법 오류다. |
| `--info` | 순번을 담은 기록은 세 질의 모두 기존 필드를 그대로 두고 교체 지점마다 `sequence`를, 객체 끝에 `"sourcesFrom":true`(멈춘 자리가 없는 이전 버전의 중단 기록은 `false`)를 더한다. 현재 버전의 중단 기록은 그 뒤에 멈춘 자리 `end`를 더한다. 입력 경계가 없으면 요약 질의의 상한은 332바이트다(`end`가 없으면 177바이트). 입력 경계 수가 붙으면 최대 24바이트가 더해진다. 순번 없는 기록의 출력은 이전 버전과 바이트가 같다. VS Code 확장(0.35.0)은 `"sourcesFrom":true`인 기록을 리비전별 소스 저장소 폴더를 고르게 한 뒤 디버거로 열고(멈춘 자리를 담은 중단 기록은 [그 자리까지](#중단한-디버그-세션의-기록을-그-자리까지-재생하기)), 멈춘 자리가 없는 중단 기록과 순번 없는 기록은 열지 않고 알린다. |

#### 편집기에서 여러 판 기록을 재생하기

`replay R.salrec --sources-from DIR --debug --editor`는 같은 재생을 편집기 브리지로 연다. 위 절의 기록과 저장소를 그대로 쓰며, 아래 명령은 명령 채널(FD 3)에 소스 목록·판 협상과 `go`를 미리 넣고 이벤트(FD 4)를 파일에 받는다. 정지마다, 그리고 기록한 판을 알릴 때마다 `go` 하나를 읽는다.

```sh
"$SALUS" replay "$WORK/kept.salrec" --sources-from "$WORK/kept" --debug --editor \
  3< <(printf 'sources 1\nrevisions 1\n'; yes go | head -n 40) 4> "$WORK/events.jsonl"
grep -n '"recorded"' "$WORK/events.jsonl"
```

표준 출력은 터미널 재생과 같은 `2`, `2`, `20`, `200`이고 표준 오류는 비어 있으며 종료 코드 0이다. `ready`는 끝에 `"linkedSources":3,"replayReload":1`을 쓴다. 이벤트 파일은 `ready`, 소스 세 개, 사이트 12개, 두 `reloaded`, `taskEnd`의 19줄이다. `grep`은 8번째 줄(셋째 사이트 뒤)과 15번째 줄(아홉째 사이트 뒤)을 보이며, 각각 `--info`의 `sequence` 3과 9인 정지를 처리한 뒤다. 8번째 줄은 다음과 같다.

```json
{"event":"reloaded","status":"applied","recorded":{"task":1,"source":1,"line":5,"column":5},"sources":[{"id":0,"hash":"ac4bf4d0d8f010b77ac5b7912857e276f51bb4163b532b1b3a7fc9ef6e01c2e1","size":197,"lines":[5,6,7,8]},{"id":1,"hash":"1fdcdd735e2171f82f4724d8e04081a7d73c4ff2a5a605b6e5f59f20b8ab4299","size":85,"lines":[4,5]},{"id":2,"hash":"c5f612b42beb13b2544e7e816b8420eb0c1542590967db4f5c36af23455222e2","size":85,"lines":[4,5]}],"revision":2,"hash":"5d8fb74a89f5557df3d4b15119217761a2442bc17abe60a101ee4d96692da648","lines":[5,6,7,8]}
```

`"recorded"`를 빼면 기록하는 편집기 세션이 같은 판을 게시할 때의 이벤트와 바이트가 같다. 1번 파일의 해시는 판 2의 `left.sal`(`n * 10`)이다. 그 판의 원문은 컴파일러가 보내지 않으므로 클라이언트가 원래 경로(지금 디스크가 이 바이트이면)나 `$WORK/kept/1fdc…`에서 읽어 해시로 확인한다. 둘째 `reloaded`는 판 3이고 2번 파일이 `right.sal`의 `n * 100` 바이트다.

| 경우 | 동작 |
|---|---|
| 판 협상 | 협상은 `sources 1` 다음 `revisions 1`이다. 컴파일러는 시작하는 `go`를 받을 때 두 단계를 차례로 본다. 소스 목록을 승인하지 않았으면 다른 연결 세션과 같은(3363f6b부터의) `E_MODULE_UNSUPPORTED`, 종료 코드 1이다. 소스 목록은 승인했지만 판을 협상하지 않았으면 위 표의 판 거부, 종료 코드 2다. 소스 목록보다 먼저 보낸 `revisions 1`은 무시한다. 그래서 `revisions 1` → `go`는 1, `revisions 1` → `sources 1` → `go`는 2다. 어느 거부도 프로그램 출력이 없다. |
| 판을 알린 뒤 | 다음 `go`까지 `bp`·`delbp`·`panic`·`watch`·`text`·`reload`를 받는다. `stack`은 빈 목록, `reload`는 `replay-linked`(그 판의 `revision`·`hash`·`lines`)이고, 그 밖의 줄은 무시한다. 같은 정지의 여러 판은 판마다 이 순서다. 이 구간(첫 `go` 전의 판이든 정지의 판이든)에서 명령 채널을 닫으면 대조 없이 종료 코드 0이고, 그때까지의 프로그램 출력만 남는다. |
| 첫 `go` 전의 판 | 시작하는 `go`를 받은 뒤 첫 사이트 전에 판마다 `"recorded":{}`로 알린다. |
| 구독하지 않은 정지 | `panic on`을 보내지 않은 패닉, `watch`하지 않은 `AtomicI32` 변경의 정지도 순번에 든다. 이벤트 없이 지난 그 정지에서 판을 적용해 알린다. |
| 효과 전 거부 | 빠진 원문, 바뀐 저장소 파일, 다른 키, 다시 만들 수 없는 판, 멈춘 자리가 없는 이전 버전의 중단 기록, 순번 없는 기록, 여러 판이 아닌 기록은 터미널 재생과 같은 문구·종료 코드 2이고 `ready`를 쓰지 않는다. |
| 이전 CLI | 직전 버전 CLI는 이 조합을 `ready` 전에 `replay --debug --editor cannot replay a reloaded recording yet; use replay --debug in a terminal`(종료 코드 2)로 거부한다. |

VS Code의 **실행 기록 재생**은 저장소 폴더를 고르게 한 뒤 이 명령(`--source`·`--input`을 붙여)으로 연다. [VS Code의 여러 판 기록 재생](../editors/vscode/README.ko.md#실제-실행을-기록하고-다시-재생하기)

#### 중단한 디버그 세션의 기록을 그 자리까지 재생하기

끝나기 전에 멈춘 디버그 세션(`q`, 명령 입력의 EOF, 편집기 명령 채널의 EOF)의 v2 기록은 관찰한 앞부분과 함께 세션이 끝난 자리를 담는다. `replay`는 기록 세션과 같은 출력으로 그 자리까지 실행하고 더 실행하지 않는다. 아래 명령은 [기록하는 세션 절](#여러-파일-프로그램의-디버그-세션-기록하기)의 `"$SALUS"`, `"$WORK"`와 `stopped.salrec`(`dose/round.sal` 8행에서 `q`로 끝낸 세션)를 그대로 쓴다.

```sh
"$SALUS" replay "$WORK/stopped.salrec" --info
"$SALUS" replay "$WORK/stopped.salrec"
printf 'c\nbt\nlocals\nc\nq\n' | "$SALUS" replay "$WORK/stopped.salrec" --debug
"$SALUS" replay "$WORK/stopped.salrec" --debug --editor \
  3< <(printf 'sources 1\nends 1\n'; yes go | head -n 40) 4> "$WORK/stopped-events.jsonl"
tail -n 1 "$WORK/stopped-events.jsonl"
```

첫 명령은 다음을 쓴다. 끝의 `end`가 끝난 자리다. 종류 `site`(정지), 태스크 1, 그 프레임의 리비전 1, 2번 파일(`dose/round.sal`)의 8행 5열, 실행 순번 7(디버거가 정지를 판단한 일곱째 자리)이다.

```json
{"version":2,"engine":"mir","input":"empty","events":0,"sources":6,"debugger":false,"replayable":false,"interrupted":true,"reloads":[],"end":{"kind":"site","task":"1","revision":1,"source":2,"line":8,"column":5,"sequence":"7"}}
```

두 번째 명령은 그 정지까지 실행한다. 이 프로그램은 그 전에 아무것도 출력하지 않으므로 표준 출력은 비어 있고, 표준 오류에 `salus: reached the end of the interrupted recording: the session stopped at …/examples/modules/dose/round.sal:8:5 (task 1)` 한 줄을 쓴 뒤 종료 코드 0이다(기록 세션의 종료 코드와 같다). 세 번째 명령은 첫 `c` 뒤에 중단점과 상관없이 `[end of recording] dose.round::nearest at …/dose/round.sal:8:5 (task 1, frame 3)`으로 멈춘다. `bt`는 `dose.round::nearest`·`dose.rate::ml_per_hour`·`main`을, `locals`는 `numerator: i32 = 15000`과 `denominator: i32 = 120`을 보인다. 그 자리의 `c`는 기록에 없는 실행이므로 `the interrupted recording ends here; c, s, n and o would run the program past it (resume runs it on for real; q ends the replay)`로 거부하고 세션은 그대로이며, `q`는 `[session ended; program stopped]`와 종료 코드 0이다. 먼저 `resume`을 치면 그 자리에서 실제 실행으로 이어 간다([이어 가기 절](#중단-기록의-끝난-자리에서-실제-실행으로-이어-가기)).
네 번째 명령의 이벤트 파일은 `ready`(끝에 `"linkedSources":6,"replayEnd":1`), 소스 여섯 개, 사이트 여섯 개, 끝난 자리의 14줄이다. 마지막 줄은 기존 `site` 이벤트에 `"recordingEnd":"stop"`을 더한 것이다. 그 정지의 `go`는 두 번째 명령과 같은 한 줄과 종료 코드 0으로 세션을 끝낸다.

```json
{"event":"site","task":1,"frame":3,"depth":3,"source":2,"line":8,"column":5,"lineEntry":true,"recordingEnd":"stop"}
```

| 경우 | 동작 |
|---|---|
| 끝난 자리(기록) | 현재 버전의 `debug --record`가 쓰는 v2 중단 기록은 늘 담는다. 정지에서 끝나면 그 정지(`site`·`panic`·`data`)의 실행 순번·태스크·프레임 리비전·파일·행·열이다. 사용자가 본 정지(`q`·명령 EOF·편집기 명령 채널의 EOF)이거나, 편집기 이벤트 채널이 닫힌 뒤의 정지다. 컴파일러는 채널 폐쇄를 이벤트 전송이 실패할 때 알게 되므로, 이벤트를 보내지 않는 정지(구독하지 않은 `panic`·`data`)는 그대로 지나가고, 닫힌 뒤 처음 전송을 시도해 실패한 지점(`taskEnd` 같은 정지가 아닌 이벤트 포함) 다음에 처음 온 정지가 끝난 자리다. 예를 들어 자식 태스크의 `cell.store(5)` 직전 `site`에서 이벤트 채널만 닫으면 그 저장의 데이터 변경은 지나가고, 끝난 자리는 부모의 다음 `site`다. 첫 `go` 전에 끝나면 `start`이고 나머지가 0이다. 기록하는 편집기 세션이 `io::read_line()`에서 입력을 기다리는 동안 끝나면(명령 채널의 EOF, 1 MiB를 넘는 명령, 두 입력을 함께 기다릴 수 없음) `input`이다. 위치는 그 읽기 명령이고 순번은 그때까지의 정지 수다. 끝난 때까지 관찰한 스케줄 사건 수도 담는다(`--info`에는 내보내지 않는다). 단일 소스(v1)의 중단 기록도 다음 단위부터 같은 끝난 자리를 담아 재생한다([단일 소스 절](#단일-소스-프로그램의-여러-판중단-디버그-기록-재생하기)). |
| 재생(디버거 없음) | 디버그 로워링한 MIR을 디버그 세션의 VM 경로로 기록한 스케줄·입력 그대로 실행하고, 끝난 자리에서 프로그램을 더 실행하지 않는다. 표준 출력은 기록 세션의 프로그램 출력과 바이트가 같다. 표준 오류에 `salus: reached the end of the interrupted recording: ` 뒤에 `the session stopped at FILE:L:C (task T)`, `the session stopped at the panic at …`, `the session stopped at a data change at …`, `the program was waiting for input at …`, `the session ended before the program started` 중 하나를 쓰고 종료 코드 0이다. 경로의 LF·CR은 공백으로 바꿔 늘 한 줄이다(편집기의 `go`도 같은 줄이다). 패닉에서 끝난 기록은 그 패닉의 정리(소멸자·감사)를 하지 않는다. |
| `--debug` | 일반 디버거 재생과 같이 중단점·단계 실행을 쓴다. 끝난 정지에 이르면 중단점 설정과 상관없이 멈춘다. 그 정지에서 기록한 판이 있으면 먼저 적용해 알린 뒤(기록 세션의 사용자가 마지막에 본 판) `[end of recording]` 뒤에 정지 사유를 쓴다. 사유는 정지면 없고, 패닉은 `[panic] [E_RUNTIME] KIND`, 데이터 변경은 `[data change] (#CELL) P -> V`, 입력 대기는 `[waiting for input]`이다. 첫 `go` 전에 끝난 기록은 배너 바로 뒤에 `[end of recording] the session ended before the program started`다. 그 자리에서 `bt`·`locals`·`watch`·`b`·`sources`를 쓸 수 있다. `c`·`s`·`n`·`o`는 위의 문구로 거부하며 세션은 그대로다. 그 자리에서 `resume`을 치면 실제 실행으로 이어 가고 그 뒤의 `c`·`s`·`n`·`o`는 일반 정지와 같다([이어 가기 절](#중단-기록의-끝난-자리에서-실제-실행으로-이어-가기)). `reload`는 기존 읽기 전용 문구이고, `q`와 명령 입력의 EOF는 종료 코드 0이다. |
| `--debug --editor` | 연결 `ready`에 `"replayEnd":1`을 붙인다. `sources 1` 뒤에 `ends 1`을 보낸 클라이언트(여러 판 기록이면 `revisions 1`도)에게만 끝난 자리를 표시한다. 소스 목록보다 먼저 보낸 `ends 1`과, 끝난 자리에 이른 뒤(끝난 정지의 이벤트를 받은 뒤, 입력 대기의 끝에 이른 뒤) 보낸 `ends 1`은 무시한다. 늦게 보낸 클라이언트에게 그 정지는 협상하지 않은 클라이언트의 정지이므로 그 정지의 `go` 한 번으로 끝난다(같은 정지를 `recordingEnd`와 함께 다시 보내지 않는다). 협상한 클라이언트에는 끝난 정지에서 그 정지의 판을 알린 뒤(`reloaded`의 `recorded`), 구독과 상관없이(`panic on`·`watch` 없이도) 기존 `site`·`panic`·`data` 이벤트에 `"recordingEnd":"stop"`을 붙여 보내고 명령을 받는다. 입력을 기다리던 자리는 읽기 위치의 `site` 이벤트에 `"lineEntry":false,"recordingEnd":"input"`이다(`stack`은 읽는 중의 스택이고 `match`에는 답하지 않는다). 첫 `go` 전에 끝난 기록은 시작하는 `go`와 시작 전의 판 뒤에 `{"event":"recordingEnd","at":"start"}`를 보내고, 프로그램을 시작하지 않은 채 끝난다. `ends 1` 뒤에 `resumes 1`도 보낸 클라이언트에는 이 끝난 자리 이벤트들에 `"resumable":true`가 붙고, 그 자리의 `resume`으로 실제 실행으로 이어 갈 수 있다([이어 가기 절](#중단-기록의-끝난-자리에서-실제-실행으로-이어-가기)). |
| 편집기의 `go`와 협상하지 않은 클라이언트 | 끝난 자리의 `go`는 디버거 없는 재생과 같은 한 줄과 종료 코드 0으로 끝내고, 명령 채널의 EOF는 한 줄 없이 0이다. 협상하지 않은 클라이언트(확장 0.34.0의 어댑터 등)에는 이전과 같은 바이트의 이벤트를 보낸다. 끝난 정지의 `go`(구독하지 않은 패닉·데이터 변경과 입력 대기에서는 그 자리에 이른 때)에서 같은 한 줄과 종료 코드 0으로 끝낸다. 어느 쪽이든 `resume` 없이는 끝난 자리 뒤의 프로그램 효과가 없다. |
| 여러 판 중단 기록 | 교체 지점이 있으면 `"sourcesFrom":true`이고 `--sources-from DIR`로 재생한다(없으면 원문 저장소가 필요하다는 기존 문구, 종료 코드 2). 끝난 자리 전의 판은 기록한 순번에서 적용하고, 끝난 정지에서 적용한 판은 끝을 알리기 전에 적용한다. 그래서 끝난 정지의 현재 판은 기록 세션의 사용자가 마지막에 본 판이고, 그 전 판으로 시작한 프레임은 `bt`에 그 판 번호가 붙는다. |
| 대조 | 효과 전 확인(키 인증, 범위 밖 조합, 판 재구성, 입력)은 다른 재생과 같은 순서·문구다. 입력은 소비한 앞부분만 대조한다. `--input FILE`에서는 (다른 기록의 재생과 같이) 기록이 소비한 바이트 수만큼만 버퍼 없이 읽으므로(짧은 읽기·`EINTR`은 다시 읽는다) FIFO·파이프·`/dev/stdin`에 그 뒤의 바이트가 그대로 남는다. 정규 파일의 결과는 이전과 같고, 그 수에 못 미치면 `replay input has changed`다. `--input /dev/stdin --debug`이면 그 뒤의 바이트를 디버거 명령으로 읽는다. 내장 입력(`--embed-input`)을 담은 기록은 재생에서 `--input`을 생략하면 외부 입력을 읽지 않는다. `--input`을 주면 이전처럼 그 파일이 우선하고, 그 파일에서 소비한 바이트 수만큼만 읽는다(초과 소비 없음). 끝난 자리에서는 정지의 종류·순번·태스크·프레임 리비전·파일·행·열과, 그때까지 소비한 스케줄 사건 수·입력을 대조한다. 세션을 끝낸 뒤에는(다른 태스크의 되감기가 소비하는 사건 포함) 완주 기록과 같이 남은 사건이 없는지 본다. 다르면 `replay reached the end of the interrupted recording at a different place than the recording`, `replay ran past the end of the interrupted recording`(입력 대기 기록의 순번을 지남), `replay ended before reaching the end of the interrupted recording`(프로그램이 먼저 끝남), `replay input consumption differs from the interrupted recording at its end`, `Schedule replay …` 중 하나와 종료 코드 2다. 그 전까지의 출력은 남는다. |
| 범위 밖 | `--engine ast`는 교체 지점이 있어도(`--sources-from`과 함께, 첫 `go` 전의 리로드 포함) `an interrupted recording replays only with the MIR engine`(종료 코드 2, 소스·입력을 읽기 전), 교체 지점이 없는 중단 기록의 `--sources-from`은 기존 `--sources-from requires …` 문구다. 직전 판(8efb95b)과 그 이전 CLI가 쓴 v2 중단 기록은 끝난 자리가 없다. 그래서 `this interrupted recording was saved by an earlier salus and does not record where its session ended; record the session again with this salus to replay it up to that point`(종료 코드 2, 소스·입력을 읽기 전)이고, `--info`는 이전과 같은 바이트다. |
| 이전 CLI | 직전 버전과 그 이전 CLI는 중단 기록의 결과 바이트가 0이 아니면 거부한다. 그래서 현재 버전의 중단 기록을 `--info`와 재생 모두 `invalid or unsupported recording`(종료 코드 2)으로 거부한다. 완주 기록(리로드 유무와 관계없이)의 복호화한 내용과 `--info`, 완주 기록의 재생과 `debug`·`debug --editor`의 출력·채널 바이트는 직전 버전과 같다. 중단 기록을 만드는 세션의 출력·편집기 채널 바이트도 같다(기록 파일만 다르다). |
| 형식 | v2 중단 기록(표지 32)의 결과 바이트 3 뒤에 종류(1바이트, 0 `start`·1 `site`·2 `panic`·3 `data`·4 `input`), 순번(8), 태스크(8), 프레임 리비전(4), 파일 번호(4), 행(4), 열(4), 끝난 때까지 관찰한 사건 수(4)가 온다. 판독기는 인코더와 같은 규칙으로 본다. `start`는 나머지가 0이고 사건·입력이 없으며 교체 지점이 모두 첫 `go` 전의 것이다. 그 밖에는 값이 1 이상이고 범위 안이며, 교체 지점이 모두 끝난 자리 이전이고 순번 표지와 함께이며, 끝난 정지의 리로드는 그 정지와 같은 자리이고, 프레임 리비전은 그때의 판 이하다. |

정지가 아닌 곳에서 끝난 세션도 재생한다. 기록하는 편집기 세션이 `io::read_line()`에서 입력을 기다리는 동안 명령 채널이 닫히면, 기록에는 그때까지 읽어 간 바이트(줄 끝 없는 앞부분 포함)와 그 읽기의 위치가 남는다. 그 읽기는 캡처한 바이트를 다 읽은 뒤 한 바이트를 더 요구한 순간이다. 그래서 재생은 같은 바이트를 준 뒤 같은 순번의 그 요구에서 끝낸다(그 순번 전에 앞부분 끝에서 읽으면 기록 세션과 같은 EOF다). 아래 명령은 새 디렉터리에 그런 프로그램을 만들고, 두 바이트 `ha`를 보낸 뒤 1초 뒤에 명령 채널을 닫는다.

```sh
WAIT="$(mktemp -d "${TMPDIR:-/tmp}/salus-wait.XXXXXX")"
mkdir -p "$WAIT/care"
printf 'module care.reply;\nexport fn code(n: i32) -> i32 {\n    100 / (n - 5) - 25\n}\n' > "$WAIT/care/reply.sal"
printf 'module waiting;\nimport care.reply;\nfn main() -> i32 {\n    io::println("waiting");\n    let line = io::read_line();\n    io::println(line);\n    reply::code(text::byte_len(line))\n}\n' > "$WAIT/app.sal"
{ printf 'ha'; sleep 2; } | "$SALUS" debug --editor --record "$WORK/waited.salrec" --embed-input "$WAIT/app.sal" \
  3< <(printf 'sources 1\n'; yes go | head -n 3; sleep 1) 4> /dev/null
"$SALUS" replay "$WORK/waited.salrec" --info
"$SALUS" replay "$WORK/waited.salrec"
printf 'c\nbt\nn\nq\n' | "$SALUS" replay "$WORK/waited.salrec" --debug
```

기록 세션은 `waiting`을 쓰고 종료 코드 0이다. `--info`는 `"input":"embedded"`이고 끝에 `"end":{"kind":"input","task":"1","revision":1,"source":0,"line":5,"column":16,"sequence":"2"}`다. 5행 16열은 `io::read_line()`이고, 그 전의 정지는 4·5행의 두 사이트다. 재생은 `waiting`을 쓴 뒤 `salus: reached the end of the interrupted recording: the program was waiting for input at …/app.sal:5:16 (task 1)`과 종료 코드 0이다. `ha`를 읽은 줄도, 그 뒤의 출력도 없다. `--debug`는 `[end of recording] [waiting for input] main at …/app.sal:5:16 (task 1, frame 1)`에서 멈추고, `bt`는 그 읽기의 위치를 보이며 `resume` 없는 `n`은 거부한다.

여러 판 중단 기록도 리비전별 소스 저장소로 그 자리까지 재생한다. 아래 명령은 [여러 판 기록 절](#판별-원문을-저장하고-여러-판-기록을-재생하기)의 `twins.salproj`를 새 `"$DEMO"`에 처음 상태로 만든다. 그 뒤 `left::twice(1)`에서 판 2를 적용하고, 다음 정지(판 2로 시작한 `left::twice(2)`)에서 `q`로 끝낸다.

```sh
DEMO="$(mktemp -d "${TMPDIR:-/tmp}/salus-reload.XXXXXX")"
mkdir -p "$DEMO/src/ward"
for side in left right; do
  printf 'module ward.%s;\n\nexport fn twice(n: i32) -> i32 {\n    let k: i32 = n + n;\n    k\n}\n' "$side" > "$DEMO/src/ward/$side.sal"
done
printf 'module app;\nimport ward.left;\nimport ward.right;\nfn main() {\n    io::println(left::twice(1));\n    io::println(right::twice(1));\n    io::println(left::twice(2));\n    io::println(right::twice(2));\n}\n' > "$DEMO/src/app.sal"
printf 'entry "src/app.sal";\n' > "$DEMO/twins.salproj"
{
  printf 'b 1:5\nc\n'
  sleep 1
  sed -i.bak 's/n + n/n * 10/' "$DEMO/src/ward/left.sal"
  printf 'reload\nc\nq\n'
} | "$SALUS" debug --record "$WORK/cut.salrec" --keep-sources "$WORK/cut" "$DEMO/twins.salproj"
"$SALUS" replay "$WORK/cut.salrec" --sources-from "$WORK/cut"
printf 'c\nlocals\nbt\nq\n' | "$SALUS" replay "$WORK/cut.salrec" --sources-from "$WORK/cut" --debug
```

기록 세션과 두 재생의 표준 출력은 `2`, `2`다. `--info`는 교체 지점 하나(`"sequence":"3"`)와 `"sourcesFrom":true`, `"end":{"kind":"site","task":"1","revision":2,"source":1,"line":5,"column":5,"sequence":"9"}`를 쓴다. 첫 재생은 `salus: reached the end of the interrupted recording: the session stopped at …/src/ward/left.sal:5:5 (task 1)`과 종료 코드 0이다. 디버거 재생은 순번 3에서 `[recorded reload] revision 2 applied at …/left.sal:5:5 (task 1)`을 알리고, 순번 9에서 `[end of recording] ward.left::twice at …/left.sal:5:5 (task 1, frame 4)`로 멈춘다. `locals`는 판 2의 `k: i32 = 20`이고 `bt`의 호출자는 `#1 main at …/src/app.sal:7:5 (frame 1, revision 1)`이다. `--sources-from` 없이 재생하면 원문 저장소가 필요하다는 문구와 종료 코드 2다.

VS Code의 **실행 기록 재생**(확장 0.35.0)은 끝난 자리를 담은 중단 기록을 디버거로 연다. 여러 판 기록이면 저장소 폴더를 먼저 고르고, 취소하면 시작하지 않는다. 어댑터는 `ready`의 `replayEnd`를 보고 `ends 1`로 협상한다. 끝난 자리에서는 중단점과 상관없이 정지 사유 **기록의 끝**으로 멈추고 디버그 콘솔에 알린다. 그 자리의 계속·단계 실행은 거부 알림으로 답하고 세션은 멈춘 채 남는다(확장 0.37.0부터 재생 구성의 `resumeAfterEnd`를 켜면 실제 실행으로 이어 간다). 멈춘 자리가 없는 이전 버전의 중단 기록은 다시 기록하라는 문구로 알리고 열지 않는다(0.36.0부터 단일 소스 중단 기록도 같은 방식으로 연다). 확장 0.34.0은 이 기록의 요약이 그 확장의 한도(177바이트)를 넘으므로 **기록을 열 수 없습니다**로 알리고 열지 않는다. 그 확장의 어댑터에 손으로 쓴 구성으로 열면 협상하지 않으므로, 끝난 정지의 계속에서 컴파일러가 종료 코드 0으로 끝낸다. [VS Code 기록 재생](../editors/vscode/README.ko.md#실제-실행을-기록하고-다시-재생하기)

### 단일 소스 프로그램의 여러 판·중단 디버그 기록 재생하기

로컬 모듈을 가져오지 않는 프로그램(v1 기록, `SALREC01`)의 기록하는 디버그 세션도 [연결한 프로그램](#판별-원문을-저장하고-여러-판-기록을-재생하기)과 같이 본문을 바꾼 판과 끝나기 전에 멈춘 자리를 기록하고 그대로 재생한다. `--keep-sources DIR`도 같은 규칙으로 리비전별 소스를 저장한다. 아래 명령은 저장소 루트에서 새 디렉터리에 프로그램을 만들고, 두 번째 반복의 10행 정지에서 `step` 본문을 바꾼 세션을 기록한 뒤 재생한다.

```sh
SALUS=./compiler/prototype/build/salus
SOLO="$(mktemp -d "${TMPDIR:-/tmp}/salus-solo.XXXXXX")"
printf 'module solo;\nfn step(n: i32) -> i32 {\n    let k: i32 = n + 1;\n    k\n}\nfn main() {\n    var i: i32 = 0;\n    var total: i32 = 0;\n    while i < 3 {\n        total = total + step(i);\n        i = i + 1;\n    }\n    io::println(total);\n}\n' > "$SOLO/solo.sal"
{
  printf 'b 10\nc\nc\n'
  sleep 1
  sed -i.bak 's/n + 1/n \* 10/' "$SOLO/solo.sal"
  printf 'reload\nd 10\nc\n'
} | "$SALUS" debug --record "$SOLO/solo.salrec" --keep-sources "$SOLO/kept" "$SOLO/solo.sal"
ls "$SOLO/kept"
"$SALUS" replay "$SOLO/solo.salrec" --info
"$SALUS" replay "$SOLO/solo.salrec" --sources-from "$SOLO/kept"
printf 'b 3\nc\nc\nbt\nc\nc\n' | "$SALUS" replay "$SOLO/solo.salrec" --sources-from "$SOLO/kept" --debug
"$SALUS" replay "$SOLO/solo.salrec" --sources-from "$SOLO/kept" --debug --editor \
  3< <(printf 'revisions 1\n'; yes go | head -n 40) 4> "$SOLO/events.jsonl"
grep recorded "$SOLO/events.jsonl"
```

기록 세션은 `31`(1 + 10 + 20)을 출력한다. 저장소에는 판 1과 판 2의 원문 두 개(`a5be057a…`, `1a5b6de1…`)가 있다. `--info`는 다음을 쓴다. 교체 지점의 `sequence`는 10행을 두 번째로 지나는 정지의 실행 순번이고, 끝의 `"sourcesFrom":true`는 저장소로 재생할 수 있다는 뜻이다. v1의 교체 지점에는 파일 번호(`source`)와 바꾼 파일(`changed`)이 없다(파일이 하나다).

```json
{"version":1,"engine":"mir","input":"empty","events":0,"replayable":false,"interrupted":false,"reloads":[{"task":"1","revision":1,"line":10,"column":9,"sequence":"9"}],"sourcesFrom":true}
```

디버거 없는 재생은 `31`과 종료 코드 0이다. `--sources-from` 없이 재생하면 연결한 프로그램과 같은 `this session reloaded function bodies; replay it with --sources-from DIR …`(종료 코드 2)이다. 디버거 재생은 `step`의 첫 정지를 보인 뒤 `[recorded reload] revision 2 applied at …/solo.sal:10:9 (task 1)`을 쓰고, 다음 정지의 `bt`는 판 1로 시작한 `main`에 `(frame 1, revision 1)`을 붙인다. 편집기 재생의 `ready`는 단일 소스 `ready`의 끝에 `"replayReload":1`을 붙이고, 소스 목록 없이 `revisions 1`을 보낸 클라이언트에 기록한 판을 다음과 같이 알린다. 기록 세션이 그 판을 게시할 때 보낸 `reloaded`에 `"recorded"`(그 정지의 태스크·행·UTF-16 열, 첫 `go` 전이면 `{}`)만 더한 것이며, 판별 소스 표 대신 단일 소스 핫 리로드와 같이 그 판의 원래 바이트 SHA-256(`hash`)을 쓴다.

```json
{"event":"reloaded","status":"applied","recorded":{"task":1,"line":10,"column":9},"revision":2,"hash":"1a5b6de122787e07287c829e17df1ecd012523345715c9776f8ca624d73f7b51","lines":[3,4,7,8,9,10,11,13]}
```

끝나기 전에 멈춘 세션은 그 자리를 담는다. 위의 `solo.sal`(판 2의 바이트)로 같은 정지에서 `q`로 끝낸 세션을 기록해 재생한다.

```sh
printf 'b 10\nc\nc\nq\n' | "$SALUS" debug --record "$SOLO/stopped.salrec" "$SOLO/solo.sal"
"$SALUS" replay "$SOLO/stopped.salrec" --info
"$SALUS" replay "$SOLO/stopped.salrec"
printf 'c\nbt\nc\nq\n' | "$SALUS" replay "$SOLO/stopped.salrec" --debug
```

`--info`의 끝은 `"end":{"kind":"site","task":"1","revision":1,"source":0,"line":10,"column":9,"sequence":"9"}`다(단일 소스의 `source`는 늘 0이다). 디버거 없는 재생은 출력 없이 `salus: reached the end of the interrupted recording: the session stopped at …/solo.sal:10:9 (task 1)`과 종료 코드 0이고, `--debug`는 `[end of recording] main at …/solo.sal:10:9 (task 1, frame 1)`에서 멈춰 `resume` 전의 `c`를 거부한다. 편집기 재생의 `ready`는 `"replayEnd":1`을 붙이고, `ends 1`을 보낸 클라이언트에 끝난 정지를 `"recordingEnd":"stop"`(입력 대기는 `"input"`, 시작 전은 `{"event":"recordingEnd","at":"start"}`)으로 알린다. 위치에는 `source`가 없다.

| 경우 | 동작 |
|---|---|
| 기록 | 적용한 리로드마다 v1 교체 지점(태스크·프레임 리비전·행·열)에 그 정지의 실행 순번과 게시한 판의 원래 바이트 SHA-256을 더한다. 끝나기 전에 멈춘 세션(터미널의 `q`·명령 EOF, 편집기 명령 채널의 EOF)은 연결한 프로그램과 같은 끝난 자리(`start`·`site`·`panic`·`data`·`input`, 순번·태스크·프레임 리비전·행·열, 끝난 때까지의 사건 수)를 담는다. 적용한 리로드도 중단도 없는 단일 소스 디버그 기록, `run --record`의 단일 소스 기록과 모든 v2 기록의 복호화한 내용과 `--info`는 직전 버전과 같다. 기록하는 세션의 출력과 편집기 채널 바이트도 같다(기록 파일만 다르다). |
| `--keep-sources DIR` | 연결한 프로그램과 같은 규칙이다(세션이 성립할 때 판 1, 적용한 판마다 바뀐 바이트, 심볼릭 링크 거부, 처음 연 디렉터리에 쓰기). 단일 소스 프로그램의 사용법 오류(`--keep-sources requires a program that imports local modules`)는 없어졌다. |
| 원문 읽기 | `--sources-from` 없이 재생하는 기록(v1·v2, 완주·중단)의 시작 소스·가져온 모듈과, 모든 재생의 `--source FILE.salproj` 매니페스트는 `run`·`debug`와 같은 일반 읽기다. 그래서 `--source /dev/stdin`·프로세스 치환·작성자가 쓰는 FIFO로 준 원문도 읽는다. 없거나 읽을 수 없으면 `cannot read recorded source; use --source FILE`(가져온 모듈은 `replay source has changed`, 매니페스트는 `FILE.salproj:1:1: [E_PROJECT_IO] cannot read the project manifest`), 종료 코드 2다. 남긴 경계: 작성자 없는 FIFO에서는 그 작성자를 기다린다(파이프로 준 소스와 구분할 수 없다). `--sources-from` 재생은 원래 시작 소스·모듈 경로를 기다리지 않고 확인한 뒤 저장소로 넘어가므로, 원래 시작 소스나 모듈의 디렉터리가 통째로 없어도, 다른 작업 디렉터리에서도 같은 결과다(인수가 절대 경로이고 모듈 뿌리는 시작 소스의 경로로 정한다). |
| 재생 | `replay R [--sources-from DIR] [--source FILE] [--input FILE]`, `--debug`, `--debug --editor`는 연결한 프로그램의 여러 판 재생·중단 기록 재생과 같은 효과 전 확인(키 인증, 범위 밖 조합, 모든 판의 원문과 재구성, 그 뒤의 외부 입력)·문구·종료 코드다. 판의 원문은 원래 경로의 디스크 바이트(그 판의 해시일 때, 정규 파일이 아니면 기다리지 않고 건너뛴다)나 `DIR/<해시>`에서 얻고, 빠진 원문은 `replay source for revision N, file 0 …`이다. 판을 다시 만들지 못하면 `recorded revision N cannot be rebuilt: …`이고 파이프·표준 입력의 바이트를 소비하지 않는다. 완주·중단 기록 모두 `--input`에서 기록이 소비한 바이트 수만큼만 읽는다. |
| 편집기 협상 | 단일 소스 `ready`에 `"replayReload":1`(여러 판 재생)과 `"replayEnd":1`(중단 기록 재생)을 붙인다. 소스 목록이 없으므로 `sources 1` 없이 `revisions 1`·`ends 1`을 받는다. 판을 협상하지 않은 클라이언트(확장 0.35.0)의 시작하는 `go`는 프로그램 출력·태스크 시작 전에(외부 입력은 `ready` 전의 효과 전 확인에서 이미 읽었다) `this editor debugger cannot show the recorded revisions of this replay; …`(종료 코드 2)이고, 끝난 정지의 `go`는 협상과 상관없이 끝난 자리의 한 줄과 종료 코드 0이다. 끝난 자리에 이른 뒤의 `ends 1`은 무시한다. 사용자의 `reload`는 단일 소스 재생의 기존 문구(`replay uses a fixed source; …`)다. |
| `--info` | 기존 필드를 그대로 두고, 순번을 담은 기록은 교체 지점의 `sequence`와 끝의 `sourcesFrom`(리비전별 소스 저장소로 재생할 수 있다는 `true`. 이 판이 쓰는 여러 판 기록은 완주·중단 모두 `true`다)을, 끝난 자리를 담은 기록은 그 뒤에 `end`를 더한다(연결한 프로그램과 같은 뜻이다). 요약 질의의 바이트 상한은 v2 모양이 정한다. 입력 경계 수까지 담으면 356바이트, 경계가 없으면 332바이트다(가장 긴 v1 요약은 `sources`·`debugger`가 없어 그보다 짧다). |
| 이전 버전의 기록 | 직전 판(`b699fef`)과 그 이전 CLI가 쓴 단일 소스 중단 기록(끝난 자리 없음)은 `this interrupted recording was saved by an earlier salus and does not record where its session ended; record the session again with this salus to replay it up to that point`, 순번 없는 단일 소스 여러 판 기록은 `this recording does not number the stops of its reloads; record the session again with this salus to replay it with --sources-from`이다. 둘 다 소스·입력을 읽기 전에 종료 코드 2이고(`--sources-from`·`--debug`·`--editor`·`--engine ast`와 상관없이), `--info`는 이전과 같은 바이트다. |
| 이전 CLI | 직전 버전과 그 이전 판독기는 v1의 순번 표지(128)와 v1 중단 기록의 결과 바이트 3을 거부한다. 그래서 이 판이 쓴 단일 소스 여러 판·중단 기록을 `--info`와 재생 모두 `invalid or unsupported recording`(종료 코드 2)으로 거부하며, 다른 종류로 읽어 재생하지 않는다. |
| 형식 | 순번 표지(128)가 있는 v1 기록(리로드 표지 16·MIR 표지 4와 함께)의 교체 지점은 태스크(8), 프레임 리비전(4), 행(4), 열(4), 순번(8), 게시한 판의 SHA-256(소문자 16진 64자리) 92바이트다. 중단 기록의 결과 바이트 3 뒤의 끝난 자리 37바이트는 v2와 같고 파일 번호는 0이다. 판독기는 v2와 같은 규칙(순번 순서·같은 정지의 같은 자리·바로 앞 판과 다른 해시·끝난 자리와 교체 지점의 관계)으로 본다. |
| 범위 밖 | `--engine ast`(`a reloaded recording replays only with the MIR engine`, 중단 기록은 `an interrupted recording replays only with the MIR engine`), AST 엔진의 재생, 네이티브 실행 파일의 기록. 끝난 자리 뒤로 이어서 실행하기는 다음 절에서 연결했다. |

VS Code 확장 0.36.0의 **실행 기록 재생**은 이 기록들을 연결한 프로그램의 것과 같은 방식으로 연다(여러 판이면 저장소 폴더 선택, 끝난 자리 표시와 진행 요청 거부, 판의 원문은 `solo.sal (기록한 리비전 2)`처럼 읽기 전용). [VS Code 기록 재생](../editors/vscode/README.ko.md#함수-본문을-바꾼-세션을-판마다-다시-재생하기)

### 중단 기록의 끝난 자리에서 실제 실행으로 이어 가기

중단 기록의 디버거 재생(`replay R [--sources-from DIR] [--input FILE] --debug`, `--debug --editor`)은 사용자가 요청할 때만 끝난 자리에서 실제 실행으로 이어 간다. 멈춘 디버깅을 그 자리에서 다시 시작하는 용도다. 끝난 자리까지는 기존 재생과 같은 대조(스케줄 사건, 소비한 입력, 순번, 판)를 거치고, 그 뒤의 실행은 기록에 없으며 기록과 대조하지 않는다. 아래 명령은 저장소 루트에서 새 디렉터리에 두 줄을 읽는 프로그램을 만들고, 두 번째 반복의 12행 정지에서 `q`로 끝낸 세션을 기록한 뒤 그 자리에서 이어 간다. 마지막 명령은 비교용으로 같은 프로그램을 중단 없이 디버그한다.

```sh
SALUS=./compiler/prototype/build/salus
GO="$(mktemp -d "${TMPDIR:-/tmp}/salus-resume.XXXXXX")"
printf 'module twice;\nfn step(n: i32) -> i32 {\n    let k: i32 = n + 1;\n    k\n}\nfn main() {\n    let first = io::read_line();\n    io::println(first);\n    var i: i32 = 0;\n    var total: i32 = 0;\n    while i < 3 {\n        total = total + step(i);\n        i = i + 1;\n    }\n    let second = io::read_line();\n    io::println(second);\n    io::println(total);\n}\n' > "$GO/twice.sal"
printf 'alpha\nbeta\ngamma\n' > "$GO/input.txt"
printf 'b 12\nc\nc\nq\n' | "$SALUS" debug --record "$GO/stopped.salrec" --input "$GO/input.txt" "$GO/twice.sal"
printf 'c\nc\nresume\nbt\nc\n' | "$SALUS" replay "$GO/stopped.salrec" --input "$GO/input.txt" --debug
"$SALUS" replay "$GO/stopped.salrec" --input "$GO/input.txt" --debug --editor \
  3< <(printf 'ends 1\nresumes 1\n'; yes "$(printf 'resume\ngo')" | head -n 80) 4> "$GO/events.jsonl"
grep resum "$GO/events.jsonl"
printf 'c\n' | "$SALUS" debug --input "$GO/input.txt" "$GO/twice.sal"
```

기록 세션은 첫 줄 `alpha`(읽은 줄 끝 포함)만 쓰고 종료 코드 0이다. 기록은 소비한 6바이트 `alpha\n`의 해시(fingerprint)만 담는다. 두 번째 명령은 첫 `c`로 `[end of recording] main at …/twice.sal:12:9 (task 1, frame 1)`에 멈추고, 그 자리의 `c`를 `the interrupted recording ends here; c, s, n and o would run the program past it (resume runs it on for real; q ends the replay)`로 거부한다. `resume`은 다음 한 줄을 쓴 뒤 같은 정지에 머문다. `bt`는 그 자리의 스택(`#0 main at …/twice.sal:12:9 (frame 1)`)이다. 그 뒤의 `c`가 프로그램을 실제로 계속해 `beta`와 `6`을 쓰고 `[program finished]`와 종료 코드 0이다.

```text
[resumed] past the end of the recording the program runs for real: nothing from here on is replayed or checked against the recording
```

편집기 재생의 이벤트 파일에서 끝난 정지와 그 응답은 다음 두 줄이다. 끝난 자리 전의 정지에 보낸 `resume`은 무시하므로 같은 명령 줄을 반복해 보내도 된다. 마지막 명령(중단 없는 `debug`)의 표준 출력은 두 재생과 바이트가 같다.

```json
{"event":"site","task":1,"frame":1,"depth":1,"line":12,"column":9,"lineEntry":true,"recordingEnd":"stop","resumable":true}
{"event":"resumed"}
```

| 경우 | 동작 |
|---|---|
| 요청하지 않음 | `resume`(터미널)이나 `resumes 1`·`resume`(편집기)을 쓰지 않은 재생·디버그·기록의 프로그램 출력, 편집기 채널 바이트, `--info`, 기록 파일은 직전 판(`eca9b21`)과 같다. 중단 기록의 터미널 재생은 끝난 자리의 거부 문구와 이어 가기 전의 도움말에서 `resume`을 안내한다. 무음 재생(`--debug` 없음)에는 이어 가기가 없다. |
| 터미널 `resume` | 중단 기록을 재생하는 `--debug` 세션의 끝난 자리에서만 이어 간다. 그 자리는 정지(`site`), 패닉 정지, 데이터 변경 정지, 입력 대기, 시작 전(배너 뒤의 첫 프롬프트)의 다섯 종류 모두다. 끝난 자리에 이르기 전에는 `resume works only at the end of the interrupted recording`, 이어 간 뒤에는 `the replay already runs past the end of the recording`을 쓰고 아무것도 바꾸지 않는다. 중단 기록의 재생이 아닌 세션(일반 `debug`, 완주 기록의 재생)에서는 이전과 같이 `unknown command; type 'help'`다. 중단 기록을 재생할 때 `help`와 `h`는 실제 실행으로 이어 가기 전까지 끝난 자리에서 쓸 수 있는 `resume`을 목록에 표시한다. |
| 종류별 정의 | 정지·데이터 변경 정지는 그 정지에서 계속하고, 패닉 정지는 그 패닉을 실제로 되감아 일반 `debug`와 같은 진단(`FILE:L:C: [E_RUNTIME] …`)과 종료 코드 1로 끝난다. 입력 대기는 그 읽기가 아래 입력 규칙의 첫 바이트를 받는다. 시작 전은 기록한 시작 전 판을 적용한 상태로 프로그램을 처음부터 실행한다. 모든 태스크, 지역 변수, 적용한 판, 가상 시각은 끝난 자리 그대로이며 그 뒤의 스케줄은 같은 상태에서 일반 `debug`를 계속한 것과 같다(같은 `--schedule` 선택, 기록하지 않는 테이프). 끝난 정지(`site`)도 일반 정지와 같이 판을 적용하기 전에 중단점 방문으로 센다(`hit N`·`hit >=N`·`hit %N`과 조건). 그래서 이어 간 뒤의 적중은 같은 자리까지 일반 `debug`로 온 세션과 같다. 그 방문의 조건 오류(`condition error … skipped this visit`, 편집기는 디버그 콘솔의 조건 알림)는 이어 갈 때 쓴다. 이어 가지 않으면 이 계산은 보이지 않는다. 끝난 자리에서 준 진행 명령(`c`·`s`·`n`·`o`)이 그 뒤의 단계 실행 상태를 정하는 것도 일반 정지와 같다. 패닉·데이터 변경·입력 대기·시작 전의 끝에는 일반 `debug`에서도 세는 디버거 상태가 없다. 정의할 수 없어 거부하는 종류는 없다. |
| 입력 | 이어 간 뒤의 프로그램 입력은 `--input FILE`이면 그 파일에서 기록이 소비한 바이트 바로 뒤부터다(정규 파일·파이프·FIFO·`/dev/stdin` 모두 소비한 앞부분을 읽은 디스크립터를 그대로 이어 읽는다). `--input`이 없으면 내장 입력(`--embed-input`)이나 입력 없는 기록은 이어 간 뒤 곧바로 EOF다(소비한 바이트만 담은 파일을 준 것과 같다). 앞부분의 끝에서 읽기가 EOF를 보았어도(줄 끝 없이 끝난 앞부분, 앞부분을 다 읽은 읽기) 그 EOF는 앞부분의 끝일 뿐이므로 이어 간 뒤의 읽기는 나머지를 읽는다(이어 갈 때 입력 스트림의 EOF 상태를 지운다). 터미널의 표준 입력은 디버거 명령으로만 읽고 프로그램 입력으로 쓰지 않는다. `--input /dev/stdin --debug`이면 명령과 같은 스트림이므로 그 뒤의 바이트를 누가 읽는지는 정하지 않는다. |
| 경계 | 이어 간 뒤에는 스케줄 테이프가 기록과 대조하지 않고(`--record`가 없으면 새 사건도 남기지 않는다. [새 기록 절](#이어-간-세션을-새-기록으로-남기기)), 세션이 끝날 때 남은 사건·소비한 입력·결과를 대조하지 않는다. 끝난 자리의 한 줄(`salus: reached the end …`)도 쓰지 않는다. 정상 종료는 `[program finished]`와 종료 코드 0, 패닉은 진단과 1, `q`·명령 EOF는 `[session ended; program stopped]`와 0이다(시작 전의 끝에서 이어 간 뒤 프로그램을 시작하기 전이면 일반 시작 프롬프트와 같은 `[session ended]`와 0이다. 모두 일반 `debug`와 같다). |
| 핫 리로드 | 기록의 끝까지는 원문이 고정된다. 터미널에서 `resume`한 뒤에는 일반 디버그와 같은 `reload`를 쓴다. 입력을 기다리던 자리에서 이어 간 경우 그 읽기가 진행된 다음 디버거 정지에서 적용한다. 이미 실행 중인 호출은 기존 판을 유지한다. `--record`와 함께 적용하려면 `--keep-sources DIR`도 준다. |
| 끝난 자리 전의 불일치 | 이어 가기를 요청해도 끝난 자리에 이르기 전의 실행은 기존 재생과 같다. 그 자리를 대조하다 갈라지면(다른 자리, 사건 수, 소비한 입력, 프로그램이 먼저 끝남) 기존 문구와 종료 코드 2로 끝나고 이어 가지 않는다. |
| 편집기 협상 | 기존 `ends 1` 뒤에, 끝난 자리에 이르기 전에 `resumes 1`을 보낸다(늦거나 `ends 1` 없는 `resumes 1`은 무시한다). 컴파일러는 응답하지 않고, 끝난 자리 이벤트(`"recordingEnd":"stop"`·`"input"`을 붙인 정지 이벤트, `{"event":"recordingEnd","at":"start"}`)의 끝에 `"resumable":true`를 붙인다. 이 필드로 이 명령을 아는 컴파일러를 구별한다. 시작 전의 끝도 그 뒤에 명령을 받는다. |
| 편집기 `resume` | 협상한 클라이언트가 끝난 자리에서 보낸 `resume`에 `{"event":"resumed"}`로 답하고 `go`까지 명령을 더 받는다. 그 `go`가 프로그램을 계속한다(시작 전이면 처음부터 실행한다). 그 뒤의 정지·패닉·데이터 이벤트는 일반 디버그 세션과 같다. 협상한 클라이언트가 `resume` 없이 `go`를 보내면 이전과 같이 끝난 자리의 한 줄과 종료 코드 0이고, 명령 채널의 EOF는 한 줄 없이 0이다. 협상하지 않은 클라이언트(확장 0.36.0)의 `resume`·`resumes 1`은 모르는 줄로 무시하므로 바이트와 종료가 이전과 같다. |
| 편집기 핫 리로드 | `resumes 1` 바로 뒤에 선택적으로 `resumeload 1`을 보낸다. 컴파일러는 이어 간 뒤 본문 적용이 가능할 때만 `{"event":"resumed","hotReload":true}`로 응답한다. 그 뒤의 `reload DIGEST`와 리비전별 소스는 일반 디버거와 같다. 이전 컴파일러는 새 요청을 무시하고 기존 `{"event":"resumed"}`로 응답한다. |
| 범위 밖 | 무음 재생의 이어 가기, 네이티브 기록, AST 엔진, 완주 기록(끝난 자리가 없다). |

VS Code 확장 0.37.0은 재생 구성의 `resumeAfterEnd`(기본 `false`)로 이 기능을 쓴다. [VS Code 기록 재생](../editors/vscode/README.ko.md#실제-실행을-기록하고-다시-재생하기)

### 이어 간 세션을 새 기록으로 남기기

중단 기록의 디버거 재생에 `--record NEW.salrec`을 더하면(`replay R [--sources-from DIR] [--input FILE] --debug [--editor] --record NEW.salrec`) 끝난 자리에서 이어 간 세션 전체를 새 기록으로 남긴다. 멈춤 → 재개 → 다시 멈춤 → 재개를 끊기지 않게 이어 가는 용도다. 새 기록은 프로그램 시작부터 이어 간 세션의 끝까지를 담는다(v1·v2, 완주·중단·여러 판). 끝난 자리까지는 원 기록과 대조한 같은 스케줄 사건·입력을 옮기고, `resume` 뒤에는 실제 실행의 사건·입력을 이어 적는다. 프로그램이 EOF를 받은 뒤 이어 가서 입력을 더 소비했으면 그 위치에 입력 경계를 남긴다. 아래 명령은 [이어 가기 절](#중단-기록의-끝난-자리에서-실제-실행으로-이어-가기)의 `"$SALUS"`, `"$GO"`와 `stopped.salrec`(12행의 두 번째 정지에서 `q`로 끝낸 세션)을 그대로 쓴다.

```sh
printf 'b 12\nc\nc\nresume\nc\nq\n' | "$SALUS" replay "$GO/stopped.salrec" --input "$GO/input.txt" --debug --record "$GO/again.salrec"
"$SALUS" replay "$GO/again.salrec" --info
"$SALUS" replay "$GO/again.salrec" --input "$GO/input.txt"
printf 'c\nresume\nc\n' | "$SALUS" replay "$GO/again.salrec" --input "$GO/input.txt" --debug --record "$GO/whole.salrec"
"$SALUS" replay "$GO/whole.salrec" --info
"$SALUS" replay "$GO/whole.salrec" --input "$GO/input.txt"
printf 'c\nq\n' | "$SALUS" replay "$GO/stopped.salrec" --input "$GO/input.txt" --debug --record "$GO/unused.salrec"
```

첫 명령은 재생에서 건 중단점의 첫 정지를 지나 두 번째 정지(끝난 자리, `[end of recording]`)에서 `resume`으로 이어 가고, 세 번째 정지에서 `q`로 끝낸다. 표준 출력은 `alpha`(읽은 줄 끝 포함)와 빈 줄이고 종료 코드 0이다. `again.salrec`은 세 번째 정지를 끝난 자리로 담은 중단 기록이다. 둘째 명령은 다음을 쓴다(순번 16은 세션 처음부터 센 정지 수다).

```json
{"version":1,"engine":"mir","input":"external","events":0,"replayable":false,"interrupted":true,"reloads":[],"end":{"kind":"site","task":"1","revision":1,"source":0,"line":12,"column":9,"sequence":"16"}}
```

셋째 명령은 그 정지까지 재생해 같은 표준 출력과 `salus: reached the end of the interrupted recording: the session stopped at …/twice.sal:12:9 (task 1)`, 종료 코드 0이다. 넷째 명령은 그 기록을 재생해 끝난 자리에서 다시 이어 가며 끝까지 실행한다(`alpha`·`beta`·`6`, `[program finished]`, 종료 코드 0). `whole.salrec`은 완주 기록이므로 다섯째 명령은 `{"version":1,"engine":"mir","input":"external","events":0}`이고, 여섯째 명령(무음 재생)의 출력은 중단 없는 `debug`와 바이트가 같다. 편집기 재생도 같은 옵션을 받는다. 채널의 협상(`ends 1`, `resumes 1`)과 이벤트(`"resumable":true`, `{"event":"resumed"}`)는 이어 가기와 같고 새 이벤트가 없다. 마지막 명령은 이어 가지 않았으므로 아무것도 쓰지 않고 표준 오류 끝에 다음 한 줄을 더한다.

```text
salus: no recording was saved: the replay did not resume past the end of the interrupted recording
```

| 경우 | 동작 |
|---|---|
| 요청하지 않음 | `--record`를 주지 않은 재생·이어 가기·디버그·기록의 출력, 편집기 채널 바이트, `--info`, 기록 파일은 직전 판(`96f646e`)과 같다. 사용법 문구에 이 옵션의 두 줄과 설명 세 줄을 더했다. |
| 받는 조합 | 끝난 자리를 담은 중단 기록의 `--debug` 재생(터미널·편집기, `--sources-from`·`--input` 포함, v1·v2)에서만 받는다. `--debug` 없는 재생(무음, `--engine`)과 완주·여러 판 완주 기록은 소스·입력을 읽기 전에 `replay --record requires --debug and an interrupted recording that records where it ended`와 사용법(종료 코드 2)으로 거부한다. `--info`와 함께 주거나 두 번 주면 기존 `invalid or repeated replay option`이다. |
| 목적지·키·게시 | `debug --record`와 같다. 목적지는 프로그램 효과와 외부 입력 읽기 전에 검사해, 이미 있으면(원 기록 자신 포함) `recording already exists; choose a new filename`과 종료 코드 2로 시작하지 않는다. 키는 목적지를 검사할 때 사용자 키 파일이 있는지 보고(원 기록을 열었으므로 보통 있다. 없으면 `debug --record`와 같이 만든다) 게시할 때 그 파일을 다시 읽어 쓴다. 세션 도중 외부에서 키 파일을 바꾸면 새 기록은 바꾼 키로 쓰고, 원 기록은 이전 키로만 열린다. 게시는 세션이 끝난 뒤 같은 디렉터리의 비공개 임시 파일(`.salus-rec-*`)에 쓰고 덮어쓰지 않는 링크로 공개한다. 그 사이에 강제 종료되면 완성 전의 목적지는 보이지 않지만 임시 파일이 남을 수 있다. 원 기록 파일, 키, `--sources-from` 저장소는 읽기만 한다. `--keep-sources`에 같은 저장소를 지정하면 그 위치에 원문을 추가한다. |
| 세션 끝의 종류 | 이어 간 뒤 프로그램이 정상 반환하면 결과를 담은 완주 기록(무음 재생·`--debug`로 재생할 수 있다), E_RUNTIME 패닉이면 그 파일·행·열을 담은 완주 기록(재생은 같은 진단과 종료 코드 1)이다. `q`·명령 입력의 EOF·편집기 명령 채널의 EOF는 이어 간 뒤에 처음 끝난 자리(정지, 패닉 정지, 데이터 변경 정지, 입력 대기, 프로그램을 시작하기 전)를 담은 중단 기록이며, `debug --record`의 중단과 같은 규칙이다. 그래서 그 기록을 재생해 또 이어 가며 기록할 수 있다(사슬). 끝난 자리에서 이어 간 바로 그 자리에서 끝내면 새 기록은 원 기록과 평문이 같다(재생이 읽은 시작 소스의 절대 경로가 원 기록의 경로와 같을 때다. `--source`로 옮긴 소스를 읽었으면 그 경로만 다르다). |
| 입력 | 새 기록의 입력 해시와 바이트 수는 세션 전체에서 소비한 바이트 기준이다(끝난 자리까지 소비한 앞부분과 이어 간 뒤 읽은 바이트). 원 기록이 외부 입력이면 새 기록도 외부 입력이며 재생에 같은 내용의 `--input`이 필요하다. 원 기록이 입력을 담았으면(`--embed-input`) 새 기록도 소비한 바이트를 담는다. 원 기록이 담은 입력만으로 재생할 수 있었던 것처럼 새 기록도 `--input` 없이 재생하게 하기 위해서다. `--input` 없는 이어 간 읽기는 EOF이므로 담는 바이트가 원 기록과 같고, `--input`을 주면 그 나머지에서 읽은 바이트까지 담는다. 입력을 기다리던 자리에서 끝난 기록은 한 읽기가 이음매에 걸쳐도 그 읽기가 받은 바이트 전체가 한 번씩 담긴다. |
| 입력 경계 | 프로그램이 기록한 앞부분의 EOF를 본 뒤 이어 가서 바이트를 더 읽으면, 그 앞부분의 바이트 수와 이어 가기까지 시작한 읽기 수를 기록에 담는다. 재생은 그 위치에서 EOF를 보이고, 이어 가기 뒤 첫 읽기에서 다음 바이트를 내준다. 예전 경계도 새 기록에 옮긴다. 새 바이트를 소비하지 않았으면 이번에 본 EOF의 위치는 따로 담지 않는다. 이전 CLI는 경계가 있는 기록을 `invalid or unsupported recording`과 종료 코드 2로 거부한다. |
| 게시하지 않는 경우 | 이어 가지 않고 끝난 세션(끝난 자리 전의 `q`·EOF, 끝난 자리의 `q`·EOF, 편집기의 `resume` 없는 `go`나 채널 EOF, 끝난 자리 전에만 보낸 `resume`)은 새 기록을 남기지 않고 위의 한 줄을 표준 오류 끝에 더한다. 종료 코드·표준 출력과 그 밖의 표준 오류는 `--record` 없는 재생과 같다. 끝난 자리 전의 불일치도 같은 진단과 종료 코드 2이며, 그 한 줄을 진단 뒤의 마지막 줄로 쓴다(어떤 실패에 붙는지는 아래 표). |
| 여러 판 | 새 기록은 원 기록의 교체 지점(순번·판·해시)을 보존한다. `--keep-sources DIR`을 더하면 이어 가는 순간 판 1과 재생한 모든 판의 검증된 원문을 `DIR`에 담고, 이어 간 뒤 적용한 판의 새 교체 지점을 이어 쓴다. 기존 판을 보관할 수 없으면 진단과 종료 코드 2로 끝나며 새 기록을 게시하지 않는다. 새 원문을 저장하지 못하면 그 리로드는 적용되지 않는다. 이 옵션으로 남긴 여러 판 기록은 `replay NEW.salrec --sources-from DIR`로 재생한다. `--keep-sources`를 생략한 기록은 이어 간 뒤의 리로드를 거부하고, 물려받은 교체 지점은 기존 원문 저장소로 재생한다. |
| 편집기 | VS Code 확장 0.38.0은 재생 구성의 `resumeRecordFile`(`resumeAfterEnd`와 함께)로 이 옵션을 넘긴다. 이어 간 뒤의 중지는 명령 채널만 닫아 중단 기록으로 게시한다. 0.38.1부터 저장 여부는 컴파일러의 종료 코드로 알린다(세션 도중 다른 프로세스가 목적지를 먼저 만들면 저장하지 못했다고 알린다). 이어 가기를 요청한 뒤 컴파일러가 신호로 끝나면 저장 여부를 확인할 수 없다고 알린다. [VS Code 기록 재생](../editors/vscode/README.ko.md#이어-간-세션을-새-기록으로-남기기) |
| 범위 밖 | 무음 재생의 이어 가기, 완주 기록의 이어 가기, 네이티브 기록, AST 엔진, 저장소 키 인증. Windows 빌드는 기록을 지원하지 않는다. 저장소 정리는 다음 단위의 [`salus sources`](#원문-저장소를-정리하기)다. |

`--record`를 준 재생이 실패로 끝날 때 위의 미저장 한 줄(`salus: no recording was saved: the replay did not resume past the end of the interrupted recording`)이 붙는지는 다음과 같다. 붙으면 그 줄이 표준 오류의 마지막 줄이고, 그 밖의 바이트와 종료 코드는 `--record` 없는 같은 재생과 같다.

| 실패 | 한 줄 |
|---|---|
| 옵션 조합의 사용법 오류(`--debug` 없음, 완주 기록, `--info`와 함께, 반복) | 없음(사용법 오류 문구) |
| 기록 파일을 읽지 못함, 끝난 자리를 담지 않은 이전 버전 중단 기록 | 없음(기록의 종류를 승인하기 전) |
| 목적지가 이미 있음, 목적지 디렉터리에 쓸 수 없음 | 없음(그 문구가 이유다) |
| 시작 소스·가져온 모듈이 바뀜(`replay source has changed`), `--source` 매니페스트를 읽지 못함 | 있음 |
| `--sources-from`이 디렉터리가 아니거나 이 기록에 맞지 않음, 판을 다시 만들지 못함 | 있음 |
| 입력이 바뀜, 읽을 수 없음, 필요한 `--input`이 없음 | 있음 |
| 키를 준비하지 못함 | 있음(시험하지 않았다. 원 기록을 연 키가 있으므로 재현하지 못했다) |
| 끝난 자리 전의 불일치(스케줄·입력·위치·판, 프로그램이 먼저 끝남) | 있음 |
| 이어 가지 않고 끝남(종료 코드 0) | 있음 |
| 이어 간 뒤의 게시 실패(기록 크기·입력 경계 수 상한, 목적지 충돌 등) | 없음(그 문구가 이유다) |

#### EOF를 본 뒤 입력이 늘어난 세션

앞 예제에서 만든 `"$GO/twice.sal"`로, 줄 끝 없는 `alpha`를 읽고 멈춘 기록을 만든다. 같은 입력 파일에 `beta` 한 줄을 붙인 뒤 이어 간 세션을 새 기록으로 남긴다.

```sh
printf 'alpha' > "$GO/eof-input.txt"
printf 'b 12\nc\nc\nq\n' | "$SALUS" debug --record "$GO/eof-stopped.salrec" --input "$GO/eof-input.txt" "$GO/twice.sal"
printf 'beta\n' >> "$GO/eof-input.txt"
printf 'c\nresume\nc\n' | "$SALUS" replay "$GO/eof-stopped.salrec" --input "$GO/eof-input.txt" --debug --record "$GO/eof-whole.salrec"
"$SALUS" replay "$GO/eof-whole.salrec" --info
"$SALUS" replay "$GO/eof-whole.salrec" --input "$GO/eof-input.txt"
```

새 기록을 남긴 실행과 마지막 재생은 첫 읽기에서 `alpha`, 둘째 읽기에서 줄 끝을 포함한 `beta`를 받아 표준 출력에 `alpha\nbeta\n\n6\n`을 쓰고 0으로 끝난다. `--info`는 다음 한 줄을 쓴다.

```json
{"version":1,"engine":"mir","input":"external","events":0,"inputBoundaries":1}
```

외부 입력 재생은 기록이 소비한 바이트까지만 읽는다. 내장 입력으로 저장하려면 기록을 만드는 `debug` 명령에 `--embed-input`을 더한다. 이어 갈 때는 늘어난 파일을 `--input`으로 주고, 새 기록을 재생할 때는 `--input`을 생략할 수 있다. 경계 수 상한은 65,535개다. 터미널의 이어 가기 알림은 기존 `[resumed]` 한 줄이고, 편집기의 응답은 `{"event":"resumed"}`다(핫 리로드를 협상했으면 `"hotReload":true`가 붙는다). 일반 `debug --record`에서 입력 장치가 EOF 뒤 다시 데이터를 내주는 동작은 이 기능의 범위 밖이다.

### 실행 기록 키로 원문 저장소를 인증하기

새 디렉터리나 빈 디렉터리에 `--authenticate-sources`로 인증 저장소를 시작한다. 실행 기록 암호화와 같은 로컬 `record.key`를 쓴다. 기존 인증 저장소를 `--keep-sources`로 사용하면 이 옵션을 생략해도 인증을 유지한다. 원문이 있는 일반 저장소에서 인증 모드로 바꾸려면 새 디렉터리로 다시 기록한다.

```sh
printf 'c\n' | salus debug --record session.salrec --keep-sources kept-auth --authenticate-sources app.sal
salus replay session.salrec --info
salus replay session.salrec --sources-from kept-auth
salus sources kept-auth --keep session.salrec --require-source-auth
```

인증 저장소의 `.salus-source-auth`에는 임의의 저장소 ID와 인증 태그가 있다. 각 `DIR/<SHA-256>` 파일은 인증 태그와 평문 원문을 함께 저장한다. 파일 이름은 원문의 SHA-256이고, 읽을 때 인증 태그와 해시를 둘 다 확인한다. 태그는 실행 기록 키에서 별도로 파생한 키를 쓰며, 원문 해시를 저장소 ID에 결합한다. 저장소를 읽을 수 있는 사용자는 원문의 내용과 해시도 볼 수 있다. 파일 삭제나 유효한 저장소 복사본으로의 되돌리기는 방지 범위 밖이다. 같은 ID와 키를 가진 복사본을 다른 경로에서 열 수 있다.

인증 저장소에 쓴 세션은 실행 기록 안에 그 저장소 ID를 담는다. `--info`는 `"authenticatedSources":true`를 보고한다. 리로드 없는 기록도 `replay --sources-from DIR`로 그 저장소를 열어야 하며, 모든 원문을 인증 저장소에서 읽는다. 원래 경로의 파일이 그대로 있어도 인증된 원문이 없으면 실행하지 않는다. 저장소 ID가 없는 이전 기록에 대해서도 `--require-source-auth`로 저장소 인증을 요구할 수 있다. 저장소 표식이 없거나, 태그가 틀리거나, 기록에 든 ID와 다르면 거부한다. 이 옵션이나 기록의 ID가 없고 저장소 표식도 없으면 일반 저장소 규칙을 쓴다. 이전 Salus는 저장소 ID가 든 기록을 열 수 없다.

중단 기록을 `replay --debug --record NEW.salrec`으로 이어 가며 `--keep-sources`를 지정하면 출력 저장소에 기존 판과 이어 간 뒤의 판을 함께 쓴다. 입력이 인증 저장소이면 출력 저장소도 인증해야 한다. 같은 저장소를 사용하거나 새 인증 저장소를 만들 수 있다. 새 기록은 출력 저장소의 ID를 담는다. 출력 저장소를 생략하면 기존 인증 저장소에 묶인 새 기록을 쓰며, 기록하는 동안 새 판을 적용하려면 출력 `--keep-sources`가 필요하다. 필요한 판의 원문을 모두 보관하지 못하면 인증된 새 기록을 남기지 않는다. Linux에서 검색 권한만 있는 입력 저장소는 재생할 수 있다. 그 저장소를 새 기록에도 쓰려면 잠금용으로 디렉터리를 읽을 수 있어야 한다. 입력 저장소의 권한을 유지하려면 읽고 쓸 수 있는 별도 출력 저장소를 `--keep-sources`로 지정한다.

VS Code의 실행 구성은 `keepSources` 또는 `resumeKeepSources`와 `authenticateSources: true`로 인증 저장소를 만든다. 재생은 `sourcesFrom`과 `requireSourceAuth: true`로 저장소 인증을 요구할 수 있다. **실행 기록 재생** 명령은 인증 정보를 담은 기록에서 저장소 폴더를 자동으로 묻는다. 정리 명령의 `salus.sources.requireAuthentication` 설정은 모든 미리 보기와 정리에 인증 저장소를 요구한다. [VS Code 사용법](../editors/vscode/README.ko.md#리비전별-소스-저장소-정리하기)

### 원문 저장소를 정리하기

리비전별 소스 저장소(`--keep-sources DIR`)는 내용 주소이므로 여러 기록이 같은 원문을 함께 쓰고, 세션이 늘면 쌓이기만 한다. `salus sources DIR --keep R.salrec [--keep R2.salrec]… [--require-source-auth] [--prune]`은 남길 기록을 하나 이상 지정받아, 그 기록들이 `replay --sources-from DIR`로 읽을 수 있는 원문이 무엇인지와 어느 기록에도 필요하지 않은 원문이 무엇인지를 JSON 한 줄로 보고한다. 기본은 아무것도 지우지 않는다. `--prune`을 주면 보고한 후보만 지운다. 아래 명령은 [리비전별 소스 저장소 절](#판별-원문을-저장하고-여러-판-기록을-재생하기)의 `"$SALUS"`, `"$WORK"`, `kept.salrec`과 저장소 `"$WORK/kept"`를 그대로 쓴다.

```sh
"$SALUS" sources "$WORK/kept" --keep "$WORK/kept.salrec"
printf 'module extra;\nfn main() {\n    io::println(7);\n}\n' > "$WORK/extra.sal"
printf 'c\n' | "$SALUS" debug --record "$WORK/extra.salrec" --keep-sources "$WORK/kept" "$WORK/extra.sal"
"$SALUS" sources "$WORK/kept" --keep "$WORK/kept.salrec" --keep "$WORK/extra.salrec"
"$SALUS" sources "$WORK/kept" --keep "$WORK/kept.salrec"
printf 'notes\n' > "$WORK/kept/README"
"$SALUS" sources "$WORK/kept" --keep "$WORK/kept.salrec" --prune
"$SALUS" sources "$WORK/kept" --keep "$WORK/kept.salrec" --prune
"$SALUS" replay "$WORK/kept.salrec" --sources-from "$WORK/kept"
```

첫 명령은 `kept.salrec`이 다섯 원문(판 1의 세 파일, 판 2의 `left.sal`, 판 3의 `right.sal`)을 모두 쓰므로 지울 것이 없다고 보고한다. 종료 코드 0이다.

```json
{"recordings":[{"needed":5,"missing":[]}],"stored":5,"unneeded":[],"ignored":[]}
```

둘째·셋째 명령은 같은 저장소에 단일 소스 프로그램 하나를 더 기록한다. 두 기록을 남기면 `"stored":6`, `"unneeded":[]`이고, `kept.salrec`만 남기면 `extra.sal`의 원문 하나(이름은 `shasum -a 256 "$WORK/extra.sal"`의 해시)가 `"unneeded"`에 나온다. 여기까지 저장소는 바뀌지 않는다. `README`를 둔 뒤의 `--prune`은 그 후보만 지우고 `"removed"`에 같은 이름을 적으며, `README`는 지우지 않고 `"ignored":[{"name":"README","reason":"name"}]`로 보고한다. 같은 명령을 다시 실행하면 `"unneeded":[]`, `"removed":[]`이다(멱등). 마지막 재생은 정리 전과 같이 `2`, `2`, `20`, `200`과 종료 코드 0이다.

| 경우 | 동작 |
|---|---|
| 필요한 원문 | 기록을 `--sources-from`으로 재생할 때 저장소에서 읽을 수 있는 모든 해시다. 판 1의 모든 파일(시작 소스 포함. 원래 경로의 파일이 없어지면 저장소에서 읽는다)과 교체 지점마다 그 판의 모든 파일이다. v1·v2, 완주·중단, 이어 간 세션의 새 기록(`replay --record`)이 모두 같은 규칙이다. 여러 판이 아닌 기록(리로드 없는 완주·중단 기록, `run --record`, 빌드한 실행 파일의 기록)은 재생이 저장소를 읽지 않지만, 필요한 원문을 0개로 보지 않고 판 1의 해시를 필요한 것으로 본다. 그 기록을 남기겠다는 뜻에는 그 프로그램의 원문을 남기는 것이 맞고, 판 1이 같은 여러 판 기록과 원문을 함께 쓰기 때문이다. |
| 보고 | 표준 출력의 JSON 한 줄이다. `recordings`는 `--keep`의 순서대로 기록마다 필요한 원문 수(`needed`)와 그중 저장소에 없는 해시(`missing`)다. `stored`는 이 저장소가 만든 원문으로 판정한 항목 수, `unneeded`는 그중 어느 기록에도 필요하지 않은 해시(지울 후보, 이름 순)다. `ignored`는 지우지 않는 항목의 이름과 이유다. 이름이 출력할 수 있는 ASCII가 아니면 `name` 대신 바이트의 16진 `nameHex`다. `--prune`을 주면 끝에 지운 해시(`removed`)를 더한다. 경로·모듈 이름은 내보내지 않는다. |
| 이 저장소가 만든 원문 | 일반 저장소에서는 이름이 소문자 16진 64자리이고, 링크를 따르지 않고 본 종류가 정규 파일이며, 내용의 SHA-256이 이름과 같은 항목뿐이다. 나머지는 지우지 않는다. 이유는 `name`(해시가 아닌 이름. `.salus-src-*`·`.salus-prune-*` 임시 파일 포함), `link`, `directory`, `special`(FIFO·소켓 등), `content`(내용과 이름이 다르다), `unreadable`(읽을 수 없다)이다. 실제로 읽은 기록이나 키와 장치 번호·inode가 같은 항목은 하드 링크까지 제외하고 각각 `kept-recording`, `recording-key`로 보고한다. |
| 원문 가용성 | 일반 저장소의 `missing`에는 재생이 저장소에서 읽을 때 그 해시와 같은 바이트를 얻을 수 없는 해시만 넣는다. 재생과 같이 링크를 따라가되 FIFO의 입력을 기다리지 않고 정규 파일의 해시를 확인한다. 올바른 원문을 가리키는 링크는 `ignored`에만 나오고, 내용이 다른 파일이나 그 파일을 가리키는 링크, FIFO는 필요한 해시를 제공하지 못한다. |
| 인증 저장소 | `--require-source-auth`를 주거나 `--keep` 기록에 저장소 ID가 있으면 인증을 요구한다. 여러 기록에 저장소 ID가 있으면 서로 같아야 한다. 보고서에 `"authenticated":true`가 붙고 인증된 정규 파일만 삭제 후보다. 표식은 `authentication-marker`, 인증에 실패한 항목은 `authentication`으로 보고하고 보존한다. 인증 모드의 `missing`은 심볼릭 링크를 따라가지 않는다. |
| 읽을 수 없는 기록 | `--keep`의 기록 중 하나라도 읽을 수 없으면(키 없음, 손상, 모르는 형식, 없는 파일) 저장소를 열기 전에 `salus: cannot determine the sources --keep recording N needs: 이유; nothing was removed`와 종료 코드 2로 끝난다. N은 `--keep`의 순서(1부터)다. 키가 없어도 키를 만들지 않는다. 교체 지점의 해시를 담지 않은 이전 버전의 단일 소스 여러 판 기록(`b699fef`까지)은 판 2 이후를 정할 수 없으므로 같은 문구에 `it does not record the hashes of its reloaded revisions`다. |
| 저장소 | 만들지 않는다. 끝의 `/`를 떼고 마지막 이름의 심볼릭 링크를 따르지 않고 디렉터리로 한 번 열어(`debug --keep-sources`와 같다) 그 디스크립터 기준으로만 읽고 지운다. 링크이거나 디렉터리가 아니면 `sources requires a directory that is not a symbolic link`, 없거나 열 수 없으면 `cannot open the source store directory`, 종료 코드 2다. |
| 지우기 | `--prune`일 때 `unneeded` 순서로 후보를 같은 디렉터리의 무작위 임시 이름(`.salus-prune-*`)으로 덮어쓰지 않는 이름 변경을 한다(macOS의 `renameatx_np`와 `RENAME_EXCL`, Linux의 `renameat2`와 `RENAME_NOREPLACE`). 목적지가 이미 있으면 새 이름으로 다시 시도한다(최대 8회 시도). 옮긴 항목을 링크를 따르지 않고 열어 정규 파일인지, 기록·키와 같은 파일인지, SHA-256이 원래 이름과 같은지 확인한다. 조건을 통과하면 임시 이름으로 지운다. 확인이나 삭제가 실패하면 가능한 경우 `linkat`으로 기존 이름을 덮어쓰지 않고 되돌린 뒤 임시 이름을 지운다. 원래 이름이 이미 생겼거나 임시 이름을 정리할 수 없으면 그 임시 이름을 `isolated`에 보고한다. 실패 시 `removed`(그때까지 지운 것)와 `failed`(멈춘 항목)를 담은 보고를 쓴 뒤 `salus: cannot remove a source from the store; "removed" lists the sources removed before it`와 종료 코드 2다. 모든 시도가 이름 충돌로 실패하거나 플랫폼 또는 파일 시스템이 이 연산을 지원하지 않으면 후보를 그대로 두고 같은 방식으로 보고한다. 지원하지 않을 때는 오류 문구의 `store` 뒤에 `: exclusive rename is not supported`를 덧붙인다. |
| 사용법 오류 | 저장소나 `--keep`이 없으면 `sources requires a source store directory and at least one --keep SESSION.salrec`, 모르는 옵션·`--keep` 뒤의 빈자리·`--prune` 반복은 `invalid or repeated sources option`이며 사용법과 종료 코드 2다. 모든 항목을 지우는 형태는 없다. |
| 동시성 | `debug --record --keep-sources`와 `replay --debug --record --keep-sources`는 원문을 저장하기 전부터 새 기록을 게시하거나 세션을 끝낼 때까지 저장소 디렉터리에 공유 잠금(`flock`)을 유지한다. 같은 디렉터리에 여러 기록 세션을 열 수 있다. `--prune`은 읽을 수 있는 `--keep` 기록을 확인한 뒤 후보를 검사하기 전부터 삭제가 끝날 때까지 배타 잠금을 유지한다. 경로 표기가 달라도 같은 디렉터리에는 같은 잠금이 적용되고, 프로세스가 끝나면 잠금이 풀린다. 잠금이 겹치면 기다리지 않고 `source store is busy; retry after recording or pruning finishes`와 종료 코드 2를 반환한다. 정리가 잠금을 얻지 못하면 JSON을 쓰거나 원문을 지우지 않는다. 파일 시스템이 잠금을 제공하지 않으면 해당 기록 또는 정리는 `cannot lock the source store directory`로 중단한다. |
| 읽기와 외부 변경 | 미리 보기와 `replay --sources-from`은 잠금을 잡지 않는다. 미리 본 뒤 새로 게시된 기록도 남기려면 `--keep`에 추가한다. 잠금을 쓰지 않는 이전 Salus의 기록 세션이나 외부 도구와 정리를 동시에 실행하지 않는다. 외부 도구는 잠금과 무관하게 이름이나 내용을 바꿀 수 있다. 격리 중에는 원래 이름이 잠시 비고, 중단되면 임시 이름이 남을 수 있다. 다음 정리는 남은 임시 항목을 `ignored`로 보고한다. |
| VS Code | **Salus: 원문 저장소 정리**에서 저장소와 남길 기록 모두를 고른다. **다른 폴더에서 기록 더 선택…**으로 기록을 추가할 수 있다. **미리 보기**를 골라 출력 패널의 보고서를 확인한다. **정리 계속…**과 **원문 삭제**를 차례로 누르면 현재 저장소를 다시 검사해 선택한 기록에 필요하지 않은 원문을 지운다. 저장소가 사용 중이면 기록이나 정리가 끝난 뒤 다시 시도한다. 도중에 실패해도 출력 패널에 그때까지의 정리 결과와 진단을 표시한다. [VS Code에서 정리하기](../editors/vscode/README.ko.md#리비전별-소스-저장소-정리하기) |
| 범위 밖 | 여러 저장소의 병합, 기록 파일의 삭제, 네이티브 기록의 저장소 인증. Windows 빌드는 기록을 지원하지 않는다. |
| 기존 동작 | 이 명령을 쓰지 않은 기록·재생·디버그·`--info`·편집기 채널 바이트·기록 파일은 직전 판(`2ad45b1`)과 같다. 사용법 문구에 이 명령의 한 줄과 설명 여덟 줄을 더했다. |

### 빌드한 실행 파일의 실행 기록

`live_io` 바이너리 I/O를 쓰지 않는 프로그램은 비-`--release` `salus build`로 만든 실행 파일(또는 `emit-llvm` 출력을 `libsalus_rt.a`와 직접 링크한 실행 파일)에서 `--record R.salrec`으로 자기 실행을 기록할 수 있다. `--release` 실행 파일은 `CL-01`에 따라 기록 기능을 제거하고 `RLIMIT_CORE=0` 및 fail-closed `Phi::reveal` 감사 로그(`SALUS_AUDIT_LOG`)를 강제하며 `--record`나 `--embed-input`을 주면 종료 코드 2로 종료한다(`ADR-001`·B10에 따라 dump/attach 차단을 적용하려면 `--release --anti-attach`를 함께 사용한다). 기록 가능한 실행 파일은 인터프리터를 부르거나 실행을 흉내 내지 않으며 컴파일러와 소스가 없어도 되고, 실제로 소비한 입력, 스케줄러가 고른 태스크 배정과 가상 시계, 결과(반환값 또는 패닉의 파일·행·열)를 `run --record`와 같은 형식에 담는다. 저장소 루트에서 다음 명령을 실행한다. 기존 기록은 덮어쓰지 않으므로 매번 새 `mktemp -d` 디렉터리를 쓴다.

```sh
SALUS=./compiler/prototype/build/salus
WORK="$(mktemp -d)"
printf 'ACK\r\n\nBUSY\nSTOP\nOK\n' > "$WORK/replies.txt"
"$SALUS" build -o "$WORK/replies" examples/loops.sal
"$WORK/replies" --record "$WORK/replies.salrec" --input "$WORK/replies.txt" --embed-input
"$SALUS" replay "$WORK/replies.salrec" --info
"$SALUS" replay "$WORK/replies.salrec" --engine ast
"$SALUS" build -o "$WORK/infusion" examples/modules/infusion.salproj
"$WORK/infusion" --job-workers 2 --record "$WORK/infusion.salrec" < /dev/null
"$SALUS" replay "$WORK/infusion.salrec" --info --debug-sources 1
printf 'c\n' | "$SALUS" replay "$WORK/infusion.salrec" --debug
```

`replies`는 기록하지 않을 때와 같이 `accepted`, `retry`, `done`을 출력하고 종료 코드 0이다. `--info`는 `{"version":1,"engine":"native","input":"embedded","events":0}`이다. 재생은 기본으로 같은 MIR을 해석하는 MIR 인터프리터를 쓰며, `--engine ast`·`--engine mir`·`--debug`도 받는다. 연결한 프로그램 `infusion`은 실제 CPU 워커 2개로 실행해 v2 기록을 남기고, 협상 질의는 `{"version":2,"engine":"native","input":"empty","events":3,"sources":6,"debugger":true}`를 쓴다. 같은 기록에 협상하지 않은 `--info`를 보내면 다른 v2와 같이 `"debugger":false`다. 디버거 재생은 같은 출력 뒤 `[program finished]`, 종료 코드 0이다. 반환값·패닉·입력·태스크·여러 모듈·거부 경우별 예제는 [아래 소절](#반환값과-패닉을-기록하고-재생하기)부터 이어진다.

| 실행 파일의 옵션 | 뜻 |
|---|---|
| `--record R.salrec` | 프로그램 효과 전에 목적지(없고 심볼릭 링크도 아님, 쓸 수 있는 디렉터리)와 키를 준비하고, 끝나면 완성한 기록을 덮어쓰지 않는 링크로 게시한다. 기록하지 않는 실행과 표준 출력·감사·진단·종료 코드가 같다. |
| `--input FILE` | 프로그램 입력 파일이다. 없으면 표준 입력을 읽는다. 어느 쪽이든 프로그램이 실제로 읽은 바이트만(CRLF와 줄 끝 없는 마지막 줄 포함) EOF를 미리 기다리지 않고 기록한다. |
| `--embed-input` | 소비한 원문까지 암호화해 담는다(합성 데이터용). `--record` 없이 주면 종료 코드 2다. |
| `--schedule ORDER` | 이름 있는 스케줄이다. 빌드할 때 준 `--schedule`이 기본이다. |
| `--job-workers 0`·`N`·`auto`, `--job-worker-order …`, `--job-stats` | 태스크 실행 파일의 기존 규칙 그대로다. 기록은 실제 워커 수로 실행하며, 워커 수와 상관없이 같은 논리 배정·시계·결과(첫 논리 배정 잡의 패닉 포함)를 담는다. |

시작 소스의 기본 위치(절대 경로), 로더가 읽은 파일 묶음의 식별값과 v2의 파일별 논리 이름·SHA-256은 빌드할 때 실행 파일에 넣은 틀에서 온다. 소스 원문은 넣지 않는다. 그래서 빌드 뒤 소스를 옮기거나 지워도 기록하고, 재생할 때는 `--source 새위치.sal` 또는 `--source 프로젝트.salproj`로 같은 바이트의 트리를 준다. 빌드한 뒤 소스가 바뀌었다면 재생이 `replay source has changed`, 종료 코드 2다. 패닉 위치의 열은 다른 진단과 같이 유니코드 스칼라 값으로 센다. `    /* 한😀 */ 60 / n`의 `/`는 17열이다(UTF-8 바이트로는 22, VS Code가 쓰는 UTF-16 코드 단위로는 18이며 편집기 경계에서만 바꾼다). 같은 이름의 두 모듈 파일(`west/common.sal`, `east/common.sal`)이 같은 행·열에서 실패해도 파일 번호로 구별한다. 소멸자의 정리 중 두 번째 패닉이 나면 원래 정리가 낸 효과 뒤의 두 번째 위치를 한 번만 기록하고 종료 코드 1이다.

| 경우 | 결과 |
|---|---|
| 정상 반환(`unit`, 0, 음수 포함), 언어 패닉(`E_RUNTIME`, 교착·이중 패닉·취소 중 정리 포함) | 기록을 게시한다. 종료 코드는 기록하지 않을 때와 같은 0·1이다. |
| 이미 있는 목적지, 쓸 수 없는 디렉터리, 읽을 수 없는 입력 파일, 안전하지 않은 키 디렉터리, 잘못되었거나 반복한 옵션 | 프로그램 출력 없이 종료 코드 2다. 기록을 만들지 않고 기존 파일을 바꾸지 않는다. |
| 빌드나 실행에서 고정한 `--schedule-path`·`--expect-replay`와 함께 씀 | `--record requires an ordinary run with an optional named schedule`, 종료 코드 2다. 그 실행은 탐색 보고서가 재현한다. |
| CPU 워커 풀의 한계(받는 워커가 없는 잡 등급, 대기·실행 잡 256개, 캡처 64 MiB, 풀 시작 실패) | 기준 실행기(AST·MIR·`--job-workers 0`)에는 없는 한계이므로 재생할 수 있는 결과가 아니다. 원래 진단과 종료 코드 1을 그대로 두고 `salus: no recording was saved: the native CPU worker pool stopped this run at a limit that replay does not have; the same run with --job-workers 0 does not use the pool`을 덧붙이며 기록을 게시하지 않는다. 같은 실행을 `--job-workers 0`으로 하면 풀을 쓰지 않으므로 그 한계가 없다. |
| 태스크 스레드를 시작하지 못하는 등 워커 수와 상관없는 호스트의 실패 | 원래 진단과 종료 코드를 그대로 두고 `salus: no recording was saved: this run stopped at a limit or failure of the host that replay cannot reproduce`를 덧붙인다. `--job-workers 0`이 해결한다고 약속하지 않는다. |
| 소비한 입력 16 MiB 또는 사건 100만 건 초과, 게시 경합 | `run --record`와 같은 오류와 종료 코드 2다. |
| 기록 옵션 없는 실행, 빌드 | 키·기록 파일을 만들지 않는다. 태스크 없는 실행 파일은 이전과 같이 인수를 읽지 않는다. |

기록 파일은 `run --record`와 같은 `SALREC01`(소스 하나)·`SALREC02`(연결한 프로그램)이고, 암호화한 본문의 표지 바이트에 네이티브 생산자 표지 64를 둔다. 이 표지는 MIR(4)·리로드(16)·중단(32) 표지와 함께 오지 않으며, 그런 조합과 모르는 표지(128)는 `invalid or unsupported recording`이다. 네이티브 기록을 도입하기 전의 CLI는 이 표지를 모르므로 그 기록을 다른 종류로 오인하지 않고 같은 메시지로 거부한다. 인터프리터 기록(`run --record`, `debug --record`)과 그 `--info`는 이전과 바이트가 같다. 이전 판이 방출한 IR을 현재 버전의 런타임과 링크하면 이전 진입 래퍼를 그대로 쓰므로 `--record`를 받지 않는다(태스크 실행 파일은 사용법 오류, 스칼라 실행 파일은 인수를 읽지 않음). VS Code의 **실행 기록 재생**은 네이티브 v1을 디버거로 열고, 네이티브 v2는 다른 v2와 같이 질의가 받은 값에 따라 연다(협상한 `"debugger":true`는 디버거, 협상하지 않은 `"debugger":false`는 디버거 없는 재생). 실행 파일의 기록을 시작하는 편집기 메뉴, 실행 파일의 여러 판 기록과 핫 리로드는 후속 범위다. [VS Code 기록 재생](../editors/vscode/README.ko.md#실제-실행을-기록하고-다시-재생하기)

#### 반환값과 패닉을 기록하고 재생하기

`examples/reply_balance.sal`은 장치 응답을 `END` 줄이나 입력의 끝까지 읽어 `(ACK 수 - NAK 수) * 100 / 응답 수`를 `i32`로 돌려준다. 응답이 하나도 없으면 `balance`의 사전 조건 `pre(count >= 1)`이 실패한다. 아래 명령은 위 절의 `"$SALUS"`와 `"$WORK"`를 그대로 쓴다. 입력은 합성 데이터이므로 `--embed-input`으로 기록에 담는다. [응답 균형 예제](../examples/reply_balance.sal)

```sh
"$SALUS" build --trace-result -o "$WORK/balance" examples/reply_balance.sal
printf 'ACK\r\nNAK\nNAK\nEND\nACK\n' > "$WORK/negative.txt"
printf 'ACK\nNAK\nEND\n' > "$WORK/zero.txt"
printf 'END\n' > "$WORK/none.txt"
"$WORK/balance" --record "$WORK/negative.salrec" --input "$WORK/negative.txt" --embed-input
"$WORK/balance" --record "$WORK/zero.salrec" --input "$WORK/zero.txt" --embed-input
"$WORK/balance" --record "$WORK/none.salrec" --input "$WORK/none.txt" --embed-input   # 종료 코드 1
"$SALUS" replay "$WORK/negative.salrec" --info
"$SALUS" replay "$WORK/negative.salrec" --trace-result
"$SALUS" replay "$WORK/zero.salrec" --trace-result
"$SALUS" replay "$WORK/replies.salrec" --trace-result
"$SALUS" replay "$WORK/none.salrec" --engine ast   # 종료 코드 1
```

`--trace-result`로 빌드한 실행 파일은 성공한 `main`의 반환값을 표준 오류에 쓴다. 반환값은 프로세스의 종료 코드가 아니므로 음수를 돌려줘도 종료 코드는 0이다. 세 기록 실행의 결과는 기록하지 않는 실행과 같다.

| 입력 파일 | 표준 출력 | 표준 오류 | 종료 코드 |
|---|---|---|---|
| `negative.txt` | `replies 3, total -1` | `result i32:-33` | 0 |
| `zero.txt` | `replies 2, total 0` | `result i32:0` | 0 |
| `none.txt` | `replies 0, total 0` | ``examples/reply_balance.sal:29:5: [E_RUNTIME] precondition failed in `balance` `` | 1 |

세 기록의 `--info`는 모두 `{"version":1,"engine":"native","input":"embedded","events":0}`이다. 반환값과 패닉 위치는 `--info`에 나오지 않고 재생이 끝에서 대조한다. `replay --trace-result`는 기록한 실행 파일과 같은 `result i32:-33`, `result i32:0`을 쓰고, 위 절의 `replies.salrec`(반환 타입이 없는 `main`)은 `result unit`을 쓴다. 패닉 기록은 AST·MIR·`--debug` 어느 재생에서도 같은 출력과 진단, 종료 코드 1이다. 재생기는 기록한 시작 소스의 절대 경로를 다시 읽으므로 재생한 진단의 경로는 빌드할 때 준 상대 경로가 아니라 `…/examples/reply_balance.sal:29:5`다. 사전 조건은 29행 5열의 `pre`에서 실패한다. 29행을 빈 줄로 바꿔 이 계약을 없애면 같은 입력이 31행 17열의 `/`에서 `i32 division by zero`로 실패하고, 29행을 지우면 나눗셈이 한 줄 당겨져 30행 17열이다. `negative.txt`의 `END` 뒤 `ACK`는 읽지 않았으므로 기록에 들어가지 않는다.

소멸자가 되감는 도중에 다시 실패하는 이중 패닉도 같은 방법으로 기록한다. `examples/cleanup_panic.sal`은 입력의 줄 수를 야간 교대의 환자 수로 쓰고, 환자가 없으면 46행의 단언이 실패한다. 그 되감기에서 `night`의 소멸자가 환자 수 0으로 나누면 두 번째 패닉이다. [정리 중 패닉 예제](../examples/cleanup_panic.sal)

```sh
"$SALUS" build -o "$WORK/shift" examples/cleanup_panic.sal
printf 'bed 1\nbed 2\n' | "$WORK/shift" 2>&1
"$WORK/shift" --record "$WORK/shift.salrec" < /dev/null 2>&1   # 종료 코드 1
"$SALUS" replay "$WORK/shift.salrec" --info
"$SALUS" replay "$WORK/shift.salrec" 2>&1   # 종료 코드 1
```

첫 실행은 `night patients 2` 뒤에 나중에 만든 `night`부터 `audit:close night`, `audit:night checks per patient 6`, `audit:close day`, `audit:day checks per patient 4`를 쓰고 종료 코드 0이다. 빈 입력의 기록 실행은 `night patients 0`, `audit:close night` 뒤에 `examples/cleanup_panic.sal:25:30: [E_RUNTIME] double panic while unwinding: i32 division by zero`를 쓰고 종료 코드 1이다. 첫 패닉(46행의 단언) 위치는 진단에도 기록에도 남지 않고 두 번째 위치만 한 번 남으며, `day`의 소멸자는 실행하지 않는다. 프로그램이 EOF만 읽었으므로 `--info`는 `{"version":1,"engine":"native","input":"empty","events":0}`이고 재생에 `--input`이 필요 없다. 재생은 같은 출력·감사와 절대 경로의 같은 진단, 종료 코드 1이다. 46행의 단언을 지우면 소멸자의 실패가 첫 패닉이 되어 되감기가 이어지므로 `day`의 감사 두 줄까지 쓰고 이중 패닉이 아닌 `i32 division by zero`로 끝난다.

#### 입력을 기록하는 방식 고르기

위 절의 `replies`(`examples/loops.sal`)는 `STOP`에서 반복을 끝내므로 입력 파일의 마지막 `OK` 줄을 읽지 않는다. 같은 실행 파일을 표준 입력과 `--input`으로 기록하고, 재생에 준 입력에 따라 결과가 어떻게 달라지는지 확인한다.

```sh
"$WORK/replies" --record "$WORK/stdin.salrec" < "$WORK/replies.txt"
"$WORK/replies" --record "$WORK/file.salrec" --input "$WORK/replies.txt"
"$SALUS" replay "$WORK/stdin.salrec" --info
"$SALUS" replay "$WORK/stdin.salrec"   # 종료 코드 2
"$SALUS" replay "$WORK/stdin.salrec" --input "$WORK/replies.txt"
printf 'ACK\r\n\nBUSY\nSTOP\n' > "$WORK/no-tail.txt"
printf 'ACK\n\nBUSY\nSTOP\nOK\n' > "$WORK/lf.txt"
"$SALUS" replay "$WORK/file.salrec" --input "$WORK/no-tail.txt"
"$SALUS" replay "$WORK/file.salrec" --input "$WORK/lf.txt"   # 종료 코드 2
"$SALUS" replay "$WORK/replies.salrec" --input "$WORK/lf.txt"   # 종료 코드 2
```

두 기록 실행은 `accepted`, `retry`, `done`을 출력하고, `--info`는 둘 다 `{"version":1,"engine":"native","input":"external","events":0}`이다. 외부 입력의 기록은 소비한 바이트의 길이와 해시만 담으므로 `--input` 없이 재생하면 `salus: replay requires --input FILE with the original consumed bytes`, 종료 코드 2다. 원래 파일을 주면 같은 세 줄로 재생한다. 읽지 않은 `OK` 줄을 뺀 `no-tail.txt`도 같은 결과다. 첫 줄의 CRLF를 LF로 바꾼 `lf.txt`는 소비한 앞부분이 다르므로 프로그램 출력 전에 `salus: replay input has changed`, 종료 코드 2다. 원문을 포함한 기록(위 절의 `replies.salrec`)은 `--input` 없이 재생하며, `--input`을 주면 포함한 바이트와 대조해 다르면 같은 오류를 낸다.

| 기록할 때 | `--info`의 `input` | 재생할 때 |
|---|---|---|
| `--record R`, 입력은 표준 입력(리디렉션·파이프·터미널) | `external` | `replay R --input 같은바이트.txt`. 터미널에 직접 입력했다면 같은 바이트를 담은 파일을 만든다. |
| `--record R --input FILE` | `external` | `replay R --input FILE` |
| 위 두 방식에 `--embed-input`을 더함 | `embedded` | `replay R`. 원래 입력 파일이 없어도 된다. 읽은 바이트가 없어도 `embedded`다. |
| `--embed-input` 없이 기록했고 입력을 읽지 않거나 EOF만 읽음(`cpu_jobs`, 빈 입력의 `cleanup_panic`) | `empty` | `replay R` |

#### 태스크 실행 파일의 스케줄과 워커 수

`examples/cpu_jobs.sal`은 채널 태스크 하나와 등급이 다른 CPU 잡 두 개를 한 스코프에서 실행한다. 같은 실행 파일을 이름 있는 스케줄과 워커 수를 바꿔 기록한다. [타일 합계 예제](../examples/cpu_jobs.sal)

```sh
"$SALUS" build -o "$WORK/tiles" examples/cpu_jobs.sal
"$WORK/tiles" --record "$WORK/tiles.salrec"
"$WORK/tiles" --schedule sender-first --job-workers 0 --record "$WORK/tiles-0.salrec"
"$WORK/tiles" --schedule sender-first --job-workers 2 --record "$WORK/tiles-2.salrec"
"$WORK/tiles" --schedule sender-first --job-workers auto --record "$WORK/tiles-auto.salrec"
"$SALUS" replay "$WORK/tiles-2.salrec" --info
"$SALUS" replay "$WORK/tiles.salrec" --engine mir --trace-tasks 2>&1 | grep job-start
"$SALUS" replay "$WORK/tiles-2.salrec" --engine mir --trace-tasks 2>&1 | grep job-start
```

네 실행 모두 `tiles 10, 100, adjusted 115`, 종료 코드 0이다. 기본 스케줄(`receiver-first`) 기록의 `--info`는 `"events":2`이고, `sender-first`의 세 기록은 워커 수(0·2·자동)와 상관없이 모두 `{"version":1,"engine":"native","input":"empty","events":4}`이다. 기록은 실제 워커로 실행한 그대로이지만 담는 것은 스케줄러의 논리 배정·시계·결과이므로 워커 수가 달라도 같다. 재생은 기록한 배정을 따르므로 `--schedule`을 다시 주지 않는다. 기본 스케줄 기록의 추적은 `task=3 job-start priority=High`, `task=2 job-start priority=Low` 순서이고, `sender-first` 기록은 각 잡이 다음 제출 전에 시작하므로 `task=2 job-start priority=Low`, `task=3 job-start priority=High` 순서다.

스케줄에 따라 반환값이 달라지는 프로그램은 그 실행의 값을 기록한다. `examples/atomic.sal`은 읽기 태스크가 쓰기 전에 읽었는지에 따라 0 또는 1을 돌려준다. [원자 변수 예제](../examples/atomic.sal)

```sh
"$SALUS" build --trace-result -o "$WORK/atomic" examples/atomic.sal
"$WORK/atomic" --schedule store-first --record "$WORK/store.salrec"
"$WORK/atomic" --schedule load-first --record "$WORK/load.salrec"
"$SALUS" replay "$WORK/store.salrec" --trace-result
"$SALUS" replay "$WORK/load.salrec" --trace-result
```

두 기록 실행은 표준 오류에 각각 `result i32:1`, `result i32:0`을 쓰고 종료 코드 0이다. 두 기록의 `--info`는 `"events":1`이고, 재생은 `--schedule` 없이 기록한 배정을 따라 각각 같은 값을 쓴다.

CPU 워커 풀의 한계로 멈춘 실행은 게시하지 않는다. 받는 워커가 없는 등급은 옵션 하나로 재현된다.

```sh
"$WORK/tiles" --job-worker-order High --record "$WORK/limited.salrec"   # 종료 코드 1, 기록 없음
"$WORK/tiles" --job-workers 0 --record "$WORK/limited.salrec"
```

첫 명령은 High 잡만 받는 워커 하나로 실행하므로 Low 타일을 받을 워커가 없다. 기록하지 않는 실행과 같은 `examples/cpu_jobs.sal:20:11: [E_RUNTIME] no native worker accepts CPU job priority Low` 뒤에 `salus: no recording was saved: the native CPU worker pool stopped this run at a limit that replay does not have; the same run with --job-workers 0 does not use the pool`을 쓰고 종료 코드 1이며, `limited.salrec`을 만들지 않는다. 같은 목적지로 `--job-workers 0`을 주면 풀 없이 기준 실행기로 실행해 기록을 게시한다(`"events":2`). 두 옵션을 함께 주면 `salus: --job-workers must match the number of --job-worker-order lists`, 종료 코드 2다. 잡 256개와 캡처 64 MiB 한계도 같은 안내를 쓴다. [엔진 대조 시험](../tests/g2/test_engines.py)

#### 가져온 모듈의 패닉을 디버거로 재생하기

`examples/bag_timer/`는 펌프 상태 한 줄마다 400 mL 백의 남은 주입 시간을 출력하는 세 파일 프로젝트다. 로더는 시작 소스 `main.sal`을 0번, 먼저 가져온 `pump/settings.sal`을 1번, `pump/bag.sal`을 2번으로 매긴다. 속도가 0인 `PAUSE`는 2번 파일의 나눗셈에서 패닉을 낸다. [프로젝트 파일](../examples/bag_timer/bag_timer.salproj)

```sh
"$SALUS" build -o "$WORK/bag" examples/bag_timer/bag_timer.salproj
printf 'RUN\r\nPAUSE\nFAST\n' > "$WORK/states.txt"
"$WORK/bag" --record "$WORK/bag.salrec" --input "$WORK/states.txt"   # 종료 코드 1
"$SALUS" replay "$WORK/bag.salrec" --info --debug-sources 1
"$SALUS" replay "$WORK/bag.salrec" --input "$WORK/states.txt" --engine ast   # 종료 코드 1
printf 'sources\npanic on\nc\nbt\nlocals\nc\n' |
  "$SALUS" replay "$WORK/bag.salrec" --input "$WORK/states.txt" --debug
```

기록 실행은 `RUN 240 min` 뒤에 `…/examples/bag_timer/pump/bag.sal:8:23: [E_RUNTIME] i32 division by zero`를 쓰고 종료 코드 1이다. `.salproj`로 빌드한 실행 파일은 진단에 절대 경로를 쓴다. 기록은 v2이며 실패를 파일 번호 2와 8행 23열로 담는다. 패닉 뒤의 `FAST` 줄은 읽지 않았다. 협상 질의는 `{"version":2,"engine":"native","input":"external","events":0,"sources":3,"debugger":true}`이고, AST 재생도 같은 출력·진단·종료 코드다. 디버거 재생의 `sources`는 세 파일을 번호와 함께 보여 주고, `panic on` 뒤의 `c`는 `[panic] [E_RUNTIME] division pump.bag::minutes_left at …/pump/bag.sal:8:23`에서 멈춘다. `bt`는 `#0 pump.bag::minutes_left at …/pump/bag.sal:8:23`과 `#1 main at …/main.sal:25:23`을, `locals`는 `remaining_ml: i32 = 400`과 `rate_ml_per_hour: i32 = 0`을 보여 준다. 마지막 `c`는 기록과 같은 진단을 쓰고 종료 코드 1로 끝난다. 패닉 대신 `b 2:8 if rate_ml_per_hour == 0`처럼 모듈 파일에 조건 중단점을 걸면 `RUN` 줄의 호출은 지나가고 `PAUSE` 줄의 호출에서 8행 5열에 멈춘다.

#### 소스를 옮기거나 바꾼 뒤 재생하기

실행 파일에는 소스 원문이 없다. 재생기는 기록한 시작 소스의 절대 경로나 `--source`로 준 파일을 읽고, 로더가 읽은 모든 파일의 바이트가 빌드할 때와 같은지 확인한다.

```sh
MOVED_BAG="$WORK/moved-bag"
cp -R examples/bag_timer "$MOVED_BAG"
"$SALUS" replay "$WORK/bag.salrec" --input "$WORK/states.txt" --source "$MOVED_BAG/bag_timer.salproj"   # 종료 코드 1
printf '\n' >> "$MOVED_BAG/pump/settings.sal"
"$SALUS" replay "$WORK/bag.salrec" --input "$WORK/states.txt" --source "$MOVED_BAG/bag_timer.salproj"   # 종료 코드 2
mkdir "$WORK/src"
cp examples/reply_balance.sal "$WORK/src/"
"$SALUS" build -o "$WORK/shipped" "$WORK/src/reply_balance.sal"
rm "$WORK/src/reply_balance.sal"
"$WORK/shipped" --record "$WORK/shipped.salrec" --input "$WORK/zero.txt"
"$SALUS" replay "$WORK/shipped.salrec" --input "$WORK/zero.txt"   # 종료 코드 2
"$SALUS" replay "$WORK/shipped.salrec" --input "$WORK/zero.txt" --source examples/reply_balance.sal
```

옮긴 사본으로 연 첫 재생은 같은 출력 뒤 사본의 경로로 `…/moved-bag/pump/bag.sal:8:23`을 진단하고, 기록한 패닉이므로 종료 코드 1이다. 사본의 1번 파일 끝에 빈 줄 하나를 더하면 프로그램 입력을 읽기 전에 `salus: replay source has changed`, 종료 코드 2다. 패닉이 난 파일이 아니어도, 공백만 바꿔도 같다. 뒤의 명령은 소스 없이 배포한 실행 파일을 흉내 낸다. 빌드한 뒤 소스를 지워도 `shipped`는 `replies 2, total 0`을 출력하고 기록한다. 기록한 위치에 소스가 없으므로 재생은 `salus: cannot read recorded source; use --source FILE`, 종료 코드 2이고, 같은 바이트의 저장소 파일을 `--source`로 주면 같은 출력으로 재생한다(종료 코드 0).

#### 기록을 거부하는 경우

아래 명령은 위에서 만든 실행 파일과 이미 있는 `replies.salrec`을 쓴다. `examples/lost_update.sal`의 경로는 [스케줄 탐색](#태스크-스케줄을-탐색하고-실패를-재현하기)이 찾은 실패 경로다.

```sh
"$WORK/replies" --record "$WORK/replies.salrec" --input "$WORK/replies.txt"
"$WORK/replies" --embed-input --input "$WORK/replies.txt"
"$WORK/replies" --input --record "$WORK/value.salrec"
"$SALUS" build -o "$WORK/lost" examples/lost_update.sal
"$WORK/lost" --schedule-path 'v1.0/2.0/3.0/3.1/2.1/2.2/2.2/2' --record "$WORK/lost.salrec"
```

네 실행 파일 명령은 모두 프로그램 출력 없이 종료 코드 2로 끝나고, 기록 파일을 만들거나 기존 파일을 바꾸지 않는다.

| 명령 | 표준 오류 |
|---|---|
| 이미 있는 목적지 `replies.salrec` | `salus: recording already exists; choose a new filename` |
| `--record` 없이 `--embed-input`만 줌 | `salus: --embed-input requires --record` |
| `--record`가 `--input`의 값 자리에 옴 | `usage: …/replies [--record SESSION.salrec [--embed-input] [--input FILE] [--schedule ORDER]]`. 태스크 실행 파일(`tiles`)은 자기 사용법(`… [--record SESSION.salrec [--embed-input]]`)을 쓴다. |
| `--schedule-path`로 고정한 실행 | `salus: --record requires an ordinary run with an optional named schedule`. 같은 경로를 `--record` 없이 주면 `examples/lost_update.sal:17:5: [E_RUNTIME] assertion failed`(종료 코드 1)로 실패를 재현한다. 고정한 경로의 실행은 탐색 보고서와 `--expect-replay`가 재현하므로 기록하지 않는다. |

#### emit-llvm 출력을 직접 링크하기

`emit-llvm` 출력을 런타임 아카이브와 직접 링크한 실행 파일도 `build`의 결과와 같이 기록한다. 아카이브 없이 링크하는 `--no-salus-runtime` IR은 기록할 수 없다.

```sh
"$SALUS" emit-llvm examples/reply_balance.sal > "$WORK/balance.ll"
clang++ -pthread -Wno-override-module "$WORK/balance.ll" compiler/prototype/build/libsalus_rt.a -o "$WORK/balance-direct"
"$WORK/balance-direct" --record "$WORK/direct.salrec" --input "$WORK/negative.txt"
"$SALUS" replay "$WORK/direct.salrec" --input "$WORK/negative.txt" --trace-result
"$SALUS" emit-llvm --no-salus-runtime examples/reply_balance.sal   # 종료 코드 2
printf 'module quiet;\nfn main() -> i32 { -12 }\n' > "$WORK/quiet.sal"
"$SALUS" emit-llvm --no-salus-runtime "$WORK/quiet.sal" > "$WORK/quiet.ll"
clang++ -Wno-override-module "$WORK/quiet.ll" -o "$WORK/quiet"
"$WORK/quiet" --record "$WORK/quiet.salrec"   # 종료 코드 2
```

직접 링크한 `balance-direct`는 `replies 3, total -1`을 출력하고 기록한다. 빌드할 때 `--trace-result`를 주지 않았으므로 `result` 줄은 없고, `--info`는 `{"version":1,"engine":"native","input":"external","events":0}`, 재생의 `--trace-result`는 `result i32:-33`이다. 입출력을 쓰는 `reply_balance`에 `--no-salus-runtime`을 주면 IR을 내지 않고 `salus: --no-salus-runtime: this program calls the Salus runtime; link the ordinary emit-llvm output with libsalus_rt.a or use salus build`, 종료 코드 2다. 런타임을 부르지 않는 `quiet`는 아카이브 없이 링크된다. 그 진입점은 각 인수를 `--record`·`--embed-input`과 비교할 뿐이므로, 두 기록 옵션이 없으면 다른 인수(`anything`, `--input x`)는 무시하고 종료 코드 0이다. 어느 자리에든 `--record`나 `--embed-input`이 있으면 `salus: this executable was emitted with --no-salus-runtime and cannot record; build it with salus build, or link emit-llvm output without that option to libsalus_rt.a`, 종료 코드 2이고 기록 파일을 만들지 않는다. 같은 `quiet.sal`을 `salus build`로 빌드하면 기록하며, 재생의 `--trace-result`는 `result i32:-12`다.

## 추가 CLI 하위 명령 (프로젝트 생성·정적 감사·패키징·릴리스 증거)

`check`, `run`, `build`, `emit-llvm`, `test`, `trace`, `verify`, `fmt`, `repl`, `debug`, `replay`, `pkg`(`verify`, `lock`, `add`, `remove`, `update`, `install`, `tree`, `list`, `vendor`), 에디터 보조 명령(`inspect`, `lsp`, `project`, `sources`) 외에 다음 하위 명령을 지원합니다:

| 하위 명령 | 구문 및 역할 |
|---|---|
| `new` | `salus new [--template basic\|minimal\|service\|gateway] [--backend standalone\|kcenon] DIR` — 새 Salus 프로젝트 생성 |
| `doc` | `salus doc [--json \| --markdown] FILE\|DIR` — 문서 주석을 JSON 또는 Markdown으로 추출 |
| `lint` | `salus lint [--json] [--library] [--deny-warnings] [--include-stdlib] FILE` — 추가 정적 안전·스타일 린트 검사(`--include-stdlib`을 주지 않으면 가져온 `salus.*` 표준 라이브러리 모듈은 기본 제외되며, 표준 라이브러리 파일을 직접 지정하면 그대로 검사) |
| `audit` | `salus audit [--json] [--library] [--backend standalone\|kcenon] [--safety-class A\|B\|C] FILE` — `unsafe` 블록·`extern "C"`·평문 표기 요약 |
| `bindgen` | `salus bindgen [--json] HEADER.h` — 플랫 C FFI 헤더에서 Salus `extern "C"` FFI 바인딩 선언을 생성합니다(스칼라 C 타입, 단일 단계 포인터, 파일 스코프 `struct` 전방·정의 선언, `typedef struct`, `#` 전처리기 줄, `//`·`/* ... */` 주석, C11 `\`-줄바꿈 이어붙이기를 지원하며, `union`·가변 인자·함수 포인터·다중 포인터·값 전달 `struct`·일반 `char`·C11 트라이그래프·인라인 C 함수 정의·복합 선언자는 내장 스캐너 범위 밖이므로 선행 전처리나 플랫 C ABI 래퍼 헤더가 필요합니다). |
| `units` | `salus units format [--kind dose\|measurement] VALUE UNIT` / `salus units parse-entry [--allow-alias a=b,...] ENTRY` — 임상 단위 형식화 및 파싱 |
| `coverage-matrix` | `salus coverage-matrix [--json] [--library] FILE` — 함수별 MIR 판단 지점(`Op::Branch`) 수, 요구사항·위험 통제 검증 연결, `mir_digest`(`--library` 사용 시 생략)를 담은 `salus.coverage_matrix.v1` JSON 출력(`--json` 명시 허용; 텍스트·라인 커버리지 모드 없음) |
| `sbom` | `salus sbom [--json] [--format cyclonedx\|spdx] [--backend standalone\|kcenon] [--kcenon-adapters LIST] [--kcenon-lock FILE] FILE.salproj\|FILE.sal` — CycloneDX 1.5 / SPDX 2.3 SBOM 생성(`--kcenon-adapters`: `all\|pool\|container\|observability\|database\|network\|pacs`) |
| `provenance` | `salus provenance -b BINARY [--json] [--backend standalone\|kcenon] [--kcenon-prefix DIR] [--kcenon-adapters LIST] [--kcenon-lock FILE] FILE.salproj\|FILE.sal` — 소스·MIR·바이너리 해시를 묶은 `salus.provenance.v1` JSON 생성 |
| `verify-binary` | `salus verify-binary --provenance PROV.json [--policy fail-closed\|degraded] BINARY` — 빌드된 바이너리를 `salus.provenance.v1` 해시와 대조 검증 |
| `evidence` | `salus evidence --binary BIN --safety-class A\|B [--backend standalone\|kcenon] [--kcenon-prefix DIR] [--kcenon-adapters LIST] [--kcenon-lock FILE] [--usability-handoff FILE] -o OUT_DIR FILE.salproj\|FILE.sal` — `salus.evidence.v1` 릴리스 검증 번들 생성 |
| `seal` | `salus seal --consent ID [--retention 1..90] [--channel diag\|ops\|audit\|security] (--key-file FILE \| --key KEY \| SALUS_SEAL_KEY) -o BUNDLE INPUT` — 동의된 진단 번들 AEAD 암호화 봉인 |
| `unseal` | `salus unseal (--key-file FILE \| --key KEY \| SALUS_SEAL_KEY) [--meta-only] [--now-unix SECS] BUNDLE` — 봉인된 진단 번들 복호화 및 검증 |

## 진단의 위치를 읽고 예제 고치기

진단은 표준 오류에 `파일:행:열: [진단 ID] 설명` 형식으로 나온다. 종료 코드 0은 성공, 1은 언어 진단이나 실행 오류, 2는 명령 인수나 파일 읽기 오류다. [진단 ID와 구현 범위](../spec/diagnostics.ko.md)

세 오류 예제를 앞에서 만든 실습 디렉터리에 복사한다. 먼저 `frame.sal`을 검사해 `5:33: [E_SPACE]`가 표시되는 줄을 연다. 아래 표에 따라 복사본을 고친 뒤 같은 파일을 `run`으로 실행한다.

```sh
cp tests/prototype/cases/*.sal "$salus_work/"
compiler/prototype/build/salus check "$salus_work/frame.sal"
```

| 파일·행·열 | 진단 | 복사본에서 고칠 부분 | 고친 뒤 출력 |
|---|---|---|---|
| [unit.sal:5:22](../tests/prototype/cases/unit.sal) | `E_UNIT` | 질량과 시간을 더한 `mass + elapsed`를 `mass / elapsed`로 바꿔 초당 질량을 구한다. | `250 mg/s` |
| [frame.sal:5:33](../tests/prototype/cases/frame.sal) | `E_SPACE` | 출력 앞에 `let aligned = Affine::<Ras, Lps>::flip_xy() * other;`를 추가하고, 출력 식을 `origin.distance(aligned)`로 바꾼다. | `0 mm` |
| [phi.sal:4:26](../tests/prototype/cases/phi.sal) | `E_PHI` | 보호된 식별자 `id`를 보간하는 로그 행을 `log::info("accepted");`로 바꾼다. | `accepted` |

```sh
compiler/prototype/build/salus run "$salus_work/frame.sal"
```

## 더 실행해 보기

- 첫 프로그램의 `name` 값을 바꿔 보간 결과를 확인할 수 있다. [세 실행기로 인사말 실행하기](#보간한-문자열을-세-실행기에서-출력하기)
- 시제품을 변경한 뒤에는 Python 3가 있는 환경에서 `make -C compiler/prototype test`로 명령줄 회귀 시험을 실행한다. Rust 비교와 진단 파일럿의 준비물은 별도 안내에 있다. [회귀 시험](../tests/prototype/test_cli.py) · [파일럿 진행자 안내](prereg/prototype-diagnostics-pilot.ko.md#진행자-실행-방법)
- 함수 인수의 평가 순서와 런타임 오류 직전 출력을 확인하려면 빌드 후 `python3 -IB tests/g2/test_prototype.py -v`를 실행한다. [G2 사례와 기대 결과](prereg/g2-coverage.ko.md)
- 영상 게이트웨이·4패널 뷰어·주입 속도 예제와 `salus build --release`는 제품용 언어의 설계를 살펴볼 때 사용한다. [영상 게이트웨이](../examples/radiology_gateway.sal) · [뷰어](../examples/viewer_4panel.sal) · [주입 속도](../examples/infusion_rate.sal) · [제품 툴체인 설계](../README.ko.md#제품-툴체인-설계)
- 문서의 예제를 편집했다면 저장소 루트에서 `python3 -B tools/doccheck/check.py --syntax`를 실행한다. 예제 문법과 주장 태그·예상 진단 표지를 함께 확인하고, 문법 오류는 표시된 원본 행과 열에서 고친다. [문서 검사 사용법](../tools/doccheck/README.ko.md)
