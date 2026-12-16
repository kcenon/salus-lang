# Salus 사용자 안내서

> **언어**: [English](README.md) | **한국어**

Salus 시제품으로 프로그램을 쓰고 실행해 보려는 사람을 위한 안내서다. **지금 실제로 동작하는 것**만 다루며, 여기 실린 Salus 예제 50건은 모두 자동 회귀 스위트를 통해 시제품에서 검증한다. 실행 예제 41건은 AST·MIR·네이티브 세 실행기의 결과가 같음을 확인했고, 오류 예제 9건은 표시한 줄에서 그 진단이 나는 것을 확인했다.

> **시제품 범위**: Salus는 설계 초안과 시제품 단계다. 의료기기 소프트웨어나 실제 환자 데이터에 쓸 수 없다. 현재 동작 범위는 [현재 상태](status.ko.md)에, 전체 시스템 구조는 [시스템 아키텍처](../architecture.ko.md)에 정리되어 있다.

![Salus 문서 구조 및 읽기 경로](../images/diagrams/docs-navigation-map.ko.svg)

## 읽는 순서

### 핵심 학습 트랙

| 순서 | 문서 | 내용 |
|---|---|---|
| 1 | [시작하기](getting-started.ko.md) | 빌드, 첫 프로그램, `check`·`run`·`test`·`build`, 오류 읽기 |
| 2 | [언어 둘러보기](language.ko.md) | 변수·상수와 타입, 제어 흐름, 구조체·열거형·`match`, 함수·파이프·계약, 입출력, 모듈 |
| 3 | [안전을 위한 타입](safety.ko.md) | UCUM 단위, 좌표계, 범위 타입, 코드 체계, `Phi<T>`, 소유권·NLL 대여, `Result`, 패닉 |
| 4 | [표준 라이브러리 (`stdlib/salus`)](stdlib.ko.md) | 순수 Salus, 의료 도메인, C ABI 런타임 연동 23개 표준 모듈 안내 |
| 5 | [동시성](concurrency.ko.md) | 태스크와 채널, 비동기 순회, 소유 퓨처와 `Arc`, CPU 잡, 가상 시계, 실행 순서 탐색 |
| 6 | [도구 사용하기](tools.ko.md) | 명령 요약, 테스트, 요구사항 추적, `.salproj` 파일, 서식, REPL |
| 7 | [디버깅과 실행 기록](debugging.ko.md) | 다중 파일 MIR 디버거, 라이브 리로드, 암호화된 실행 기록과 재생 |
| 8 | [실습: 수액 주입 점검기 만들기](tutorial.ko.md) | 프로그램 하나를 처음부터 만들며 단위·범위·`Result`·테스트·추적·디버거를 종합 실습한다 |

### 빠른 참조 및 평가 가이드

| 안내서 | 내용 |
|---|---|
| [진단 해결하기](diagnostics.ko.md) | 오류 코드(`E_*`)별 원인과 고치는 법 |
| [빠른 참조](cheatsheet.ko.md) | 문법·명령·진단 코드를 한 장에 모은 요약 |
| [C++·Rust 개발자를 위한 안내](from-cpp-rust.ko.md) | 두 언어와 같은 점, 다른 점, 처음에 걸리는 습관 |
| [자주 묻는 질문](faq.ko.md) | 쓸 수 있는 범위, 설치, 언어·의료 기능·도구 질문 |
| [용어집](glossary.ko.md) | 언어, 검증 관문, 런타임, 의료 정보 용어 |
| [현재 상태](status.ko.md) | 구현된 기능, 누락 범위, 품질 평가, 로드맵 |

## 이런 분은 여기부터

| 상황 | 시작할 곳 |
|---|---|
| 5분 안에 뭔가 실행해 보고 싶다 | [시작하기](getting-started.ko.md) |
| C++이나 Rust를 안다. 무엇이 다른지만 보고 싶다 | [C++·Rust 개발자를 위한 안내](from-cpp-rust.ko.md), 그다음 [안전을 위한 타입](safety.ko.md) |
| 설명보다 직접 만들어 보며 익히고 싶다 | [실습: 수액 주입 점검기 만들기](tutorial.ko.md) |
| 문법이나 명령의 철자만 빨리 확인하고 싶다 | [빠른 참조](cheatsheet.ko.md) |
| 문서의 용어(검증 게이트, 보장 명세표(Claim Ledger), MIR 등)가 낯설다 | [용어집](glossary.ko.md) |
| 오류 메시지를 만났다 | [진단 해결하기](diagnostics.ko.md) |
| 프로젝트를 믿고 써도 되는지 판단해야 한다 | [현재 상태](status.ko.md), [자주 묻는 질문](faq.ko.md#프로젝트에-대하여) |
| 전에 써 봤다. 무엇이 늘었는지만 보고 싶다 | [현재 상태: 최근에 달라진 것](status.ko.md#최근에-달라진-것) |
| 검사 코드·진단 코드나 측정값 범위를 타입으로 다루고 싶다 | [코드 체계](safety.ko.md#코드-체계), [범위를 가진 타입](safety.ko.md#범위를-가진-타입) |
| VS Code에서 쓰고 싶다 | [확장 설명서](../../editors/vscode/README.ko.md) |
| AI에게 Salus 코드를 맡기려 한다 | [도구 사용하기](tools.ko.md#ai에게-코드를-맡길-때) |

## 다른 문서와의 관계

이 저장소의 문서는 쓰임이 셋으로 나뉜다. 섞어 읽으면 "문서에는 있는데 안 된다"는 혼란이 생긴다.

| 종류 | 문서 | 성격 |
|---|---|---|
| **아키텍처와 허브** | [문서 허브](../README.ko.md), [시스템 아키텍처](../architecture.ko.md) | 4계층 스택, 3-엔진 실행 모델, 저장소 전체 탐색 지도 |
| **사용자 안내서** | 이 폴더 | 지금 동작하는 것을 과제 중심으로 설명한다 |
| **상세 사용법과 예제** | [usage.ko.md](../usage.ko.md), [예제 모음](../../examples/README.ko.md), [확장 설명서](../../editors/vscode/README.ko.md) | 시제품의 전체 CLI 옵션, 분류별 실행 프로젝트, VS Code / Antigravity 확장 사용법 |
| **런타임과 생태계** | [kcenon 런타임 ABI](../runtime/kcenon-runtime-abi.ko.md), [TUI 아키텍처](../tui-architecture.ko.md) | 네이티브 C ABI 경계, 독립 C99 심 대 선택형 `kcenon` C++20 어댑터, Tier-0 TUI 설계 |
| **설계 문서** | [01](../01-concept.ko.md)~[07](../07-regulatory.ko.md), [문법](../../spec/grammar.ebnf) | 제품이 도달할 목표. 구현되지 않은 내용이 많다 |
| **계획과 근거** | [로드맵](../08-roadmap.ko.md), [재검토](../09-conservative-review.ko.md), [보장 명세표(Claim Ledger)](../../spec/claims.ko.md), [사전 등록](../prereg/) | 무엇을 언제 어떻게 검증하는지 |

## 예제 찾기

| 익히려는 것 | 예제 |
|---|---|
| 첫 프로그램 | [`examples/hello.sal`](../../examples/hello.sal) |
| 작은 프로그램을 끝까지(입력, 실패 처리, 테스트, 추적) | [실습](tutorial.ko.md)의 완성본 |
| 단위·좌표계·보호 값을 한 번에 | [`examples/prototype.sal`](../../examples/prototype.sal) |
| 문법 실습 세 가지(포장 계획, 온도 기록, 입력 분류) | [`examples/language/`](../../examples/language/README.ko.md) |
| `match`, 열거형, 패턴 바인딩 | [`match.sal`](../../examples/match.sal), [`enum.sal`](../../examples/enum.sal), [`pattern_bindings.sal`](../../examples/pattern_bindings.sal) |
| 소유권과 해제 순서 | [`examples/guards.sal`](../../examples/guards.sal) |
| 계약, 배열 | [`contracts.sal`](../../examples/contracts.sal), [`arrays.sal`](../../examples/arrays.sal) |
| 선택 값, 범위 타입, 코드 체계, 튜플, 클로저 | [예제 모음](../../examples/README.ko.md)의 의료 도메인 프로젝트(`vital_monitor`, `lab_pipeline`, `med_coding` 등)와 [안전을 위한 타입](safety.ko.md)·[언어 둘러보기](language.ko.md)의 본문 예제 참고 |
| 채널, CPU 잡, 타임아웃 | [`channel.sal`](../../examples/channel.sal), [`cpu_jobs.sal`](../../examples/cpu_jobs.sal), [`timeout.sal`](../../examples/timeout.sal) |
| 여러 파일·의료 도메인 프로젝트 | [`examples/modules/`](../../examples/modules/), [`examples/bag_timer/`](../../examples/bag_timer/), [예제 모음](../../examples/README.ko.md)의 의료 `.salproj` 프로젝트 10종 |
| Tier-0 TUI 앱과 아키텍처 원형 | [`examples/med_ops_tui/`](../../examples/med_ops_tui/README.ko.md), [`examples/icu_dashboard_tui/`](../../examples/icu_dashboard_tui/README.ko.md), [`examples/embedded_pid/`](../../examples/embedded_pid/README.ko.md) 등([예제 모음](../../examples/README.ko.md)) |
| DICOM 통신(C-ECHO, C-STORE, 조회·전송) | [`examples/dicom/`](../../examples/dicom/README.ko.md). 루프백과 합성 데이터 전용 실습이다 |
| 요구사항 추적 | [`traceability.sal`](../../examples/traceability.sal), [`traceability.salproj`](../../examples/traceability.salproj) |

각 예제 파일의 끝 주석에 실행 명령과 기대 출력이 있다. `infusion_rate.sal`, `radiology_gateway.sal`, `viewer_4panel.sal` 세 파일은 제품 설계 예제이며 지금 실행되지 않는다.

## 안내서를 고칠 때

이 폴더의 `salus` 코드 블록은 문서 검사기(`.github/workflows/design-docs.yml`)의 검증 대상이다. 올리기 전에 로컬에서 같은 검사를 실행하려면 예제를 고친 뒤 저장소 루트에서 다음을 실행한다.

```sh
python3 -B tools/doccheck/check.py --syntax
```

위 명령은 문법과 표지를 본다. 예제가 문서에 적은 대로 동작하는지는 시제품을 빌드한 뒤 다음 시험으로 확인한다. `python3 tools/verify.py --full`의 `guide-examples` 단계도 같은 시험을 실행한다.

```sh
make -C compiler/prototype
python3 -IB tests/doc/test_guide_examples.py
```

이 시험이 읽는 규칙은 다음과 같다. [검사 규칙](../../tools/doccheck/README.ko.md) · [시험 소스](../../tests/doc/test_guide_examples.py)

| 예제에 쓰는 것 | 시험이 확인하는 것 |
|---|---|
| `module` 선언부터 시작하는 완전한 파일 | 모든 예제의 전제다 |
| `main`이 있는 실행 예제 | AST·MIR·네이티브에서 종료 코드와 출력이 기대와 같다. `clang++`가 없으면 AST·MIR만 대조하고 시험을 건너뜀으로 보고한다 |
| 예제 바로 뒤(빈 줄만 사이에 둔)의 `text` 블록 | 실행 예제의 기대 출력이다(표준 출력과 표준 오류를 합친 것). 없으면 출력이 없어야 한다 |
| `// expect-error: 코드` | 그 줄에서만 그 진단이 난다. 바로 뒤에 `text` 블록이 있으면 진단의 행·열·문구까지 대조한다 |
| `// stdin: ACK\nSTOP\n` | 실행할 때 줄 표준 입력. `\n`, `\r`, `\t`, `\\`만 해석한다 |
| `// exit: 1` | 기대 종료 코드. 적지 않으면 0이다. 기대 출력에서 소스 경로는 `example.sal`로 적는다 |
| 들여쓰지 않은 삼중 백틱 펜스 | 물결표·네 개 이상의 백틱·들여쓴 펜스는 시험이 기대 출력을 놓치게 하므로 거부한다 |
| 첫 문단의 예제 건수 | 전체·실행·오류 예제 수가 실제와 같아야 한다. 예제를 더하거나 빼면 함께 고친다 |
