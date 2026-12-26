# Salus 사용자 안내서

> **언어**: [English](README.md) | **한국어**

Salus 프로토타입으로 프로그램을 작성하고 실행해 보려는 개발자를 위한 안내서입니다. **현재 실제로 동작하는 기능**만 다루며, 이 안내서에 수록된 Salus 예제 52건은 모두 자동 회귀 스위트를 통해 프로토타입 컴파일러에서 검증합니다. 실행 예제 43건은 AST·MIR·네이티브 3개 실행 엔진의 결과가 동일함을 확인했고, 오류 예제 9건은 표시된 줄에서 해당 진단이 발생하는 것을 확인했습니다.

> **프로토타입 범위**: Salus는 언어 설계 초안과 프로토타입 단계입니다. 의료기기 소프트웨어나 실제 환자 데이터에는 사용할 수 없습니다. 현재 동작 범위는 [현재 상태](status.ko.md)에, 전체 시스템 구조는 [시스템 아키텍처](../architecture.ko.md)에 정리되어 있습니다.

![Salus 문서 구조 및 읽기 경로](../images/diagrams/docs-navigation-map.ko.svg)

## 읽는 순서

### 핵심 학습 트랙

| 순서 | 문서 | 내용 |
|---|---|---|
| 1 | [시작하기](getting-started.ko.md) | 프로토타입 빌드, 첫 프로그램 작성, `check`·`run`·`test`·`build`, 오류 메시지 읽기 |
| 2 | [언어 둘러보기](language.ko.md) | 변수·상수와 타입, 제어 흐름, 구조체·열거형·`match`, 함수·파이프라인·계약, 입출력, 모듈 |
| 3 | [안전을 위한 타입](safety.ko.md) | UCUM 단위, 좌표계, 범위 타입, 코드 체계, `Phi<T>`, 소유권·NLL borrow, `Result`, 패닉 |
| 4 | [표준 라이브러리 (`stdlib/salus`)](stdlib.ko.md) | 순수 Salus, 의료 도메인, C ABI 런타임 연동 24개 표준 라이브러리 모듈 안내 |
| 5 | [동시성](concurrency.ko.md) | 태스크와 채널, `for await`, owned Future와 `Arc`, CPU 워커 풀(worker pool), 가상 시계, 스케줄 탐색 |
| 6 | [도구 사용하기](tools.ko.md) | CLI 명령 요약, 테스트, 요구사항 추적, `.salproj` 파일, 코드 포매팅, REPL |
| 7 | [디버깅과 실행 기록](debugging.ko.md) | 다중 파일 MIR 디버거, 라이브 핫 리로드, 암호화된 실행 기록과 재생 |
| 8 | [실습: 수액 주입 점검기 만들기](tutorial.ko.md) | 단위·범위 타입·`Result`·테스트·요구사항 추적·디버거를 종합 활용한 프로그램 완성 실습 |

### 빠른 참조 및 평가 가이드

| 안내서 | 내용 |
|---|---|
| [진단 해결하기](diagnostics.ko.md) | 오류 코드(`E_*`)별 원인과 해결 방법 |
| [빠른 참조](cheatsheet.ko.md) | 문법·CLI 명령·진단 코드를 한 장에 모은 요약 |
| [C++·Rust 개발자를 위한 안내](from-cpp-rust.ko.md) | 두 언어와의 공통점, 차이점, 초기 전환 시 주의할 점 |
| [자주 묻는 질문](faq.ko.md) | 사용 가능 범위, 설치, 설계 대 프로토타입 구분 안내 |
| [용어집](glossary.ko.md) | 언어, 검증 게이트, 런타임, 의료 정보 용어 |
| [현재 상태](status.ko.md) | 구현 범위, 미구현 항목, 품질 평가, 로드맵 |

## 이런 분은 여기부터

| 상황 | 시작할 곳 |
|---|---|
| 5분 안에 간단한 예제를 실행해 보고 싶습니다 | [시작하기](getting-started.ko.md) |
| C++이나 Rust를 알고 있어 다른 점만 빠르게 확인하고 싶습니다 | [C++·Rust 개발자를 위한 안내](from-cpp-rust.ko.md), 그다음 [안전을 위한 타입](safety.ko.md) |
| 설명보다 직접 만들면서 익히는 편이 좋습니다 | [실습: 수액 주입 점검기 만들기](tutorial.ko.md) |
| 문법이나 명령어 표기만 빠르게 확인하고 싶습니다 | [빠른 참조](cheatsheet.ko.md) |
| 문서의 용어(검증 게이트, Claim Ledger, MIR 등)가 낯섭니다 | [용어집](glossary.ko.md) |
| 오류 메시지를 만났습니다 | [진단 해결하기](diagnostics.ko.md) |
| 이 프로젝트를 신뢰하고 도입할 수 있는지 평가해야 합니다 | [현재 상태](status.ko.md), [자주 묻는 질문](faq.ko.md#프로젝트에-대하여) |
| 이전에 써 본 적이 있어 새로 추가된 기능만 확인하고 싶습니다 | [현재 상태: 최근에 달라진 것](status.ko.md#최근에-달라진-것) |
| 검사 코드·진단 코드나 측정값 범위를 타입으로 다루고 싶습니다 | [코드 체계](safety.ko.md#코드-체계), [범위를 가진 타입](safety.ko.md#범위를-가진-타입) |
| VS Code에서 Salus를 사용하고 싶습니다 | [확장 설명서](../../editors/vscode/README.ko.md) |
| AI에게 Salus 코드 작성을 맡기려고 합니다 | [도구 사용하기](tools.ko.md#ai에게-코드를-맡길-때) |

## 다른 문서와의 관계

이 저장소의 문서는 목적에 따라 세 범주로 나뉩니다. 성격을 구분하지 않고 섞어 읽으면 "문서에는 있는데 동작하지 않는다"는 혼란이 생길 수 있습니다.

| 종류 | 문서 | 성격 |
|---|---|---|
| **아키텍처와 허브** | [문서 허브](../README.ko.md), [시스템 아키텍처](../architecture.ko.md) | 4계층 스택, 3-엔진 실행 모델, 저장소 전체 탐색 지도 |
| **사용자 안내서** | 이 폴더 | 현재 프로토타입에서 동작하는 기능 중심의 과제별 안내 |
| **상세 사용법과 예제** | [usage.ko.md](../usage.ko.md), [예제 모음](../../examples/README.ko.md), [확장 설명서](../../editors/vscode/README.ko.md) | 프로토타입 전체 CLI 옵션, 분류별 실행 프로젝트, VS Code / Antigravity 확장 사용법 |
| **런타임과 생태계** | [kcenon 런타임 ABI](../runtime/kcenon-runtime-abi.ko.md), [TUI 아키텍처](../tui-architecture.ko.md) | 네이티브 C ABI 경계, 독립 C99 shim 대 선택형 `kcenon` C++20/C++23 어댑터, Tier-0 TUI 설계 |
| **설계 문서** | [01](../01-concept.ko.md)~[07](../07-regulatory.ko.md), [문법](../../spec/grammar.ebnf) | 최종 제품이 도달할 목표 설계(미구현 기능 다수 포함) |
| **계획과 근거** | [로드맵](../08-roadmap.ko.md), [재검토](../09-conservative-review.ko.md), [Claim Ledger](../../spec/claims.ko.md), [사전 등록](../prereg/) | 검증 대상, 시점, 검증 방식에 관한 계획과 근거 |

## 예제 찾기

| 익히려는 것 | 예제 |
|---|---|
| 첫 프로그램 | [`examples/hello.sal`](../../examples/hello.sal) |
| 작은 프로그램을 처음부터 끝까지(입력, 오류 처리, 테스트, 추적) | [실습](tutorial.ko.md)의 완성본 |
| 단위·좌표계·PHI 보호 값을 한 번에 | [`examples/prototype.sal`](../../examples/prototype.sal) |
| 문법 실습 세 가지(포장 계획, 온도 기록, 입력 분류) | [`examples/language/`](../../examples/language/README.ko.md) |
| `match`, 열거형, 패턴 바인딩 | [`match.sal`](../../examples/match.sal), [`enum.sal`](../../examples/enum.sal), [`pattern_bindings.sal`](../../examples/pattern_bindings.sal) |
| 소유권과 해제 순서 | [`examples/guards.sal`](../../examples/guards.sal) |
| 계약, 배열 | [`contracts.sal`](../../examples/contracts.sal), [`arrays.sal`](../../examples/arrays.sal) |
| 옵셔널(`T?`), 범위 타입, 코드 체계, 튜플, 클로저 | [예제 모음](../../examples/README.ko.md)의 의료 도메인 프로젝트(`vital_monitor`, `lab_pipeline`, `med_coding` 등)와 [안전을 위한 타입](safety.ko.md)·[언어 둘러보기](language.ko.md)의 본문 예제 참고 |
| 채널, CPU job, 타임아웃 | [`channel.sal`](../../examples/channel.sal), [`cpu_jobs.sal`](../../examples/cpu_jobs.sal), [`timeout.sal`](../../examples/timeout.sal) |
| 여러 파일·의료 도메인 프로젝트 | [`examples/modules/`](../../examples/modules/), [`examples/bag_timer/`](../../examples/bag_timer/), [예제 모음](../../examples/README.ko.md)의 의료 `.salproj` 프로젝트 11종 |
| TUI·하이브리드 CLI/TUI 및 아키텍처 패턴 예제 | [`examples/med_ops_tui/`](../../examples/med_ops_tui/README.ko.md), [`examples/icu_dashboard_tui/`](../../examples/icu_dashboard_tui/README.ko.md), [`examples/hybrid_tui/`](../../examples/hybrid_tui/README.ko.md), [`examples/embedded_pid/`](../../examples/embedded_pid/README.ko.md) 등([예제 모음](../../examples/README.ko.md)) |
| DICOM 통신(C-ECHO, C-STORE, 조회·전송) | [`examples/dicom/`](../../examples/dicom/README.ko.md) (루프백·합성 데이터 전용 실습) |
| 요구사항 추적 | [`traceability.sal`](../../examples/traceability.sal), [`traceability.salproj`](../../examples/traceability.salproj) |

각 예제 파일 끝의 주석에 실행 명령과 기대 출력이 적혀 있습니다. `infusion_rate.sal`, `radiology_gateway.sal`, `viewer_4panel.sal` 세 파일은 제품 목표 설계 예시이며 현재 프로토타입에서는 실행되지 않습니다.

## 안내서를 고칠 때

이 폴더의 `salus` 코드 블록은 문서 검사기(`.github/workflows/design-docs.yml`)의 검증 대상입니다. 변경 사항을 푸시하기 전에 로컬에서 동일한 검사를 실행하려면 예제를 수정한 뒤 저장소 루트에서 다음 명령을 실행합니다.

```sh
python3 -B tools/doccheck/check.py --syntax
```

위 명령은 문법과 doc 마커(marker)를 검사합니다. 예제가 문서에 적힌 대로 동작하는지는 프로토타입을 빌드한 뒤 다음 테스트로 확인합니다. `python3 tools/verify.py --full`의 `guide-examples` 단계도 같은 테스트를 실행합니다.

```sh
make -C compiler/prototype
python3 -IB tests/doc/test_guide_examples.py
```

이 테스트가 검증하는 규칙은 다음과 같습니다. [검사 규칙](../../tools/doccheck/README.ko.md) · [테스트 소스](../../tests/doc/test_guide_examples.py)

| 예제에 쓰는 것 | 테스트가 확인하는 것 |
|---|---|
| `module` 선언으로 시작하는 완전한 파일 | 모든 예제의 필수 전제입니다. |
| `main`이 포함된 실행 예제 | AST·MIR·네이티브 3개 실행 엔진에서 종료 코드와 출력이 기대값과 일치해야 합니다. `clang++`가 없으면 AST·MIR만 대조하고 네이티브 테스트는 건너뜀(skipped)으로 보고합니다. |
| 예제 바로 뒤(빈 줄만 사이에 둔)의 `text` 블록 | 실행 예제의 기대 출력(표준 출력과 표준 오류를 합친 결과)입니다. 생략하면 출력이 없어야 합니다. |
| `// expect-error: 코드` | 해당 줄에서만 지정한 진단이 발생해야 합니다. 바로 뒤에 `text` 블록이 있으면 진단의 행·열·메시지 문구까지 대조합니다. |
| `// stdin: ACK\nSTOP\n` | 실행 시 전달할 표준 입력입니다. `\n`, `\r`, `\t`, `\\` 이스케이프만 해석합니다. |
| `// exit: 1` | 기대 종료 코드입니다. 생략하면 기본값 0을 사용합니다. 기대 출력에서 소스 경로는 `example.sal`로 표기합니다. |
| 들여쓰지 않은 삼중 백틱 펜스 | 물결표(`~`), 네 개 이상의 백틱, 들여쓴 펜스는 테스트가 기대 출력을 놓칠 수 있으므로 허용하지 않습니다. |
| 첫 문단의 예제 건수 | 전체·실행·오류 예제 수가 실제 개수와 일치해야 합니다. 예제를 추가하거나 삭제할 때는 함께 수정합니다. |
