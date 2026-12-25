# Salus 문서 허브

> **언어**: [English](README.md) | **한국어**

> [!NOTE]
> **프로토타입 동작과 제품 목표의 구분**: Salus 문서는 **현재 프로토타입에서 바로 실행할 수 있는 기능**과 **v1 및 장기 제품 설계 목표**를 혼동하지 않도록 계층화되어 있습니다. Salus는 설계 초안이자 실험용 C++20/LLVM 프로토타입(`v0.2.0-alpha.4`)으로, 합성 데이터 기반의 학습·평가·프로토타이핑에만 사용해야 하며 **실제 의료기기나 환자 데이터에는 사용할 수 없습니다**.

![Salus 문서 구조 및 읽기 경로](images/diagrams/docs-navigation-map.ko.svg)

## 목적별 읽기 경로

| 독자 유형 | 권장 읽기 순서 | 핵심 목표 |
|---|---|---|
| **처음 시작하는 개발자** | [시작하기](guide/getting-started.ko.md) → [실습 튜토리얼](guide/tutorial.ko.md) → [예제 모음](../examples/README.ko.md) | `salus` 빌드 후 `check` · `run` · `test` 실행 및 11종 의료 프로젝트 탐색 |
| **C++ / Rust 경험자** | [C++·Rust 개발자 안내](guide/from-cpp-rust.ko.md) → [안전 타입](guide/safety.ko.md) → [언어 둘러보기](guide/language.ko.md) | 소유권·NLL borrow·RAII `~T()`·`Result`·물리 단위·`Phi<T>`·`Lps`/`Ras` 대응 이해 |
| **시스템 아키텍트** | [시스템 아키텍처 가이드](architecture.ko.md) → [kcenon 런타임 ABI](runtime/kcenon-runtime-abi.ko.md) → [이중 실행 모델](04-dual-execution.ko.md) | 4계층 스택, 3-엔진 실행 구조, Python 없는 코어 경계, flat C ABI 파악 |
| **안전성·품질·규제 평가자** | [현재 상태](guide/status.ko.md) → [안전 매뉴얼](safety-manual.ko.md) → [Claim Ledger](../spec/claims.ko.md) → [로드맵](08-roadmap.ko.md) | 검증 게이트(`G0`–`G2` 통과·`P3` 진입, `G3`–`G4` 대기), TCB 경계, 적격성 검증 키트, 교차 감사 근거 검토 |

---

## 문서 디렉터리 지도

### 1. 시스템 아키텍처 및 생태계 (`현재 동작 기준`)

| 문서 | 다루는 내용 |
|---|---|
| [시스템 아키텍처 가이드](architecture.ko.md) | 4계층 전체 스택, C++20 컴파일러 파이프라인, 3-엔진 실행 모델, 표준 라이브러리 계층, 상시 검증 레일 |
| [kcenon 런타임 C ABI](runtime/kcenon-runtime-abi.ko.md) | 예외 없는 9종 `extern "C"` ABI 헤더 기반의 독립 C99 shim과 선택형 `kcenon` C++20/C++23 정적 어댑터 비교 |
| [TUI 아키텍처 (`ADR-011`)](tui-architecture.ko.md) | 결정론적 Tier-0 ANSI 프레임버퍼와 패닉 시 터미널 복원 보장을 갖춘 Tier-1 `term::*` 선형 RAII 드라이버 |
| [저장소 언어·의존성 경계](python-dependencies.ko.md) | Python 없는(Zero-Python) 컴파일러·런타임 코어(0%)와 Python QA 도구·독립 검증 오라클을 분리하는 4계층 아키텍처 |
| [C 및 C++ 툴체인 의존성](cpp-dependencies.ko.md) | 외부 의존성 없는 C++20 컴파일러 빌드 요건, Clang 네이티브 링크 경로, 내장 암호 라이브러리 구성 |
| [컨테이너 및 Dev Container](container.ko.md) | CI 및 멀티 아키텍처 크로스 타깃 검증을 위한 Docker 및 Dev Container 환경 구성 |

### 2. 프로토타입 사용자 안내서 (`docs/guide/` 및 CLI 사용법)

[사용자 안내서](guide/README.ko.md)의 모든 코드 예제는 AST·MIR·LLVM 네이티브 3개 실행 엔진에서 자동으로 실행 결과 일치가 검증됩니다:

- **핵심 학습 트랙**: [시작하기](guide/getting-started.ko.md) · [언어 둘러보기](guide/language.ko.md) · [안전 타입](guide/safety.ko.md) · [표준 라이브러리(`stdlib/salus`)](guide/stdlib.ko.md) · [동시성과 가상 시계](guide/concurrency.ko.md) · [도구 사용하기](guide/tools.ko.md) · [디버깅과 실행 기록](guide/debugging.ko.md) · [실습 튜토리얼](guide/tutorial.ko.md)
- **빠른 참조**: [빠른 참조(Cheatsheet)](guide/cheatsheet.ko.md) · [C++·Rust 대응 안내](guide/from-cpp-rust.ko.md) · [진단 해결 가이드](guide/diagnostics.ko.md) · [자주 묻는 질문](guide/faq.ko.md) · [용어집](guide/glossary.ko.md) · [현재 상태](guide/status.ko.md)
- **전체 CLI, IDE 및 예제**: [전체 CLI 레퍼런스](usage.ko.md) · [예제 모음 색인](../examples/README.ko.md) · [VS Code 확장 안내](../editors/vscode/README.ko.md)

### 3. 제품 목표 언어 및 임상 설계 명세 (`01`–`07`)

v1(`Class A/B`) 및 장기(`Class C`, 3D 렌더링, GUI 기반) 목표 설계를 정의하는 규격 문서입니다:

| 규격 | 제목 | 핵심 내용 |
|---|---|---|
| [01-concept](01-concept.ko.md) | 컨셉과 설계 원칙 | 의료 소프트웨어 사고 원인, 7대 설계 원칙, 원칙 충돌 우선순위, 비목표(Non-Goals) |
| [02-syntax](02-syntax.ko.md) | 문법과 모듈 | C++ 친화적 `이름: 타입` 문법, `concept`, 파이프라인(`\|>`), `pre`/`post` 계약, 구조적 동시성 |
| [03-safety](03-safety.ko.md) | 안전 모델 | 소유권·NLL borrow, null/예외 배제, UCUM 단위, 좌표계, `Phi<T>`, Supervisor 장애 격리 |
| [04-dual-execution](04-dual-execution.ko.md) | 이중 실행과 보안 강화 | 단일 MIR 공유, 릴리스 트레이스 훅 원천 배제, 봉인 진단 로그, 교차 검증 기반 결과 일치 보장 |
| [05-network-hl7](05-network-hl7.ko.md) | 네트워크·HL7·FHIR | 의무 타임아웃, TLS 1.3/1.2, HL7 v2 엄격 검증, FHIR R4 리소스, 영상 게이트웨이 작업 저널 |
| [06-pacs-3d](06-pacs-3d.ko.md) | PACS와 3D 렌더링 | 컴파일 타임 DICOM 사전, PS3.15 비식별화, `Point3<Lps/Ras>`, WebGPU 장기 로드맵 |
| [07-regulatory](07-regulatory.ko.md) | 규제와 추적성 | IEC 62304 안전 등급(`A`/`B`/`C`), 코드 어트리뷰트 기반 `#[req]`/`#[risk_control]`, SBOM·증거 패키지 |

### 4. 거버넌스, 형식 명세 및 검증 근거

| 영역 | 주요 문서 |
|---|---|
| **적격성 평가 전 가이드 및 보안 정책** | [안전 매뉴얼 (IEC 62304 Class A/B)](safety-manual.ko.md) · [보안 정책 및 CVD](../SECURITY.ko.md) |
| **로드맵 및 의사결정** | [구현 로드맵](08-roadmap.ko.md) · [보수적 검토 기록](09-conservative-review.ko.md) · [저장소 종합 분석 (`b87359f`)](analysis-b87359f.ko.md) · [아키텍처 결정 기록(`adr/`)](adr/README.ko.md) · [버전 관리·호환성 정책](versioning-policy.ko.md) · [이상 목록](anomalies.ko.md) |
| **형식 명세** | [EBNF 핵심 문법](../spec/grammar.ebnf) · [문법 적합성](../spec/grammar-conformance.ko.md) · [Claim Ledger](../spec/claims.ko.md) · [임상 표준 라이브러리 경계](../spec/clinical-stdlib-boundaries.ko.md) · [진단 카탈로그](../spec/diagnostics.ko.md) · [게이트웨이 전이표](../spec/gateway-transitions.ko.md) · [P0 위해 분석](../spec/p0-hazards.ko.md) · [SOUP 목록](../spec/soup-inventory.ko.md) |
| **사전 등록 및 검증 도구** | [사전 등록·벤치마크(`prereg/`)](prereg/g1-comparison.ko.md) · [증거·문서 정합성 검증 (`#530`)](verification/evidence-parity-530.ko.md) · [비제품 모형·시뮬레이션 퇴역](verification/model-sim-retirement.ko.md) · [문서·Claim 검사기](../tools/doccheck/README.ko.md) · [한국어 기술 용어집](korean-terminology.ko.md) · [선언적 테스트 정책](../tests/ui/declarative/README.md) |
