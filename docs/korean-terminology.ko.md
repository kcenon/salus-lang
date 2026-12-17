# 한국어 기술 용어집 및 번역 스타일 가이드

> **언어**: [English](korean-terminology.md) | **한국어**

이 문서는 Salus 저장소의 모든 한국어 문서(`*.ko.md`)와 한국어 SVG 다이어그램(`docs/images/diagrams/*.ko.svg`)에서 사용하는 공식 기술 용어와 문체 기준을 정의합니다. 기계 판독 가능한 단일 진실 공급원(SSOT)은 [용어 규칙 명세](../spec/korean-terminology.json)이며, 문서 검사기(`tools/doccheck`)가 두 문서의 규칙 ID(`KT-01`–`KT-40`) 동기화와 본문 위반 여부를 자동으로 검증합니다.

## 1. 번역 및 작성 원칙

1. **경어체 문체 통일**: 활성 한국어 문서의 설명 문장은 `~합니다` / `~입니다` 경어체로 일관되게 작성합니다. 다이어그램 라벨, 표 셀, 목록의 짧은 구는 간결한 명사형으로 통일합니다.
2. **문맥 중심 의역**: 일상어를 1차원적으로 대입한 직역(`대여`, `하강`, `감독자`, `원장`, `자격 키트`, `지문`, `말뭉치`) 대신 소프트웨어 공학과 의료 도메인 문맥에 맞는 정확한 표현을 사용합니다.
3. **정착된 영문 원어 유지**: 한국어권 개발 문서에 공식 표기가 정착되지 않았거나 번역 시 의미가 모호해지는 핵심 개념(`borrow`, `lowering`, `shim`, `Supervisor`, `Claim Ledger`, `Phantom`, `Zero-Cost`, `flat C ABI`, `unwinding`, `writer`)은 영문 표기를 그대로 유지합니다. 독자 이해를 돕기 위해 첫 등장 시 괄호로 보충 설명을 붙일 수 있습니다.
4. **SVG 다이어그램 라벨 원칙**: 다이어그램 노드와 배지에는 짧고 직관적인 라벨을 사용하고 영문 기술 키워드를 그대로 유지해 불필요한 줄바꿈이나 박스 넘침을 방지합니다.

## 2. 용어 표준 표

### 2.1 컴파일러·IR·백엔드

| ID | 영문 원어 | 권장 표기 | 피해야 할 직역 | 등급 | 비고 |
|---|---|---|---|---|---|
| `KT-01` | Lowering | `lowering` / `MIR lowering` / `LLVM IR 변환(lowering)` | `MIR 하강`, `LLVM IR 하강`, `IR 하강` | 오류(error) | 컴파일러 IR 변환은 lowering을 유지합니다. 표준 CS 용어인 `재귀 하강 파서`는 예외입니다. |
| `KT-02` | Monomorphization | `monomorphization` / `모노모피제이션(monomorphization)` | `단형화` | 오류(error) | 제네릭 특수화 단계는 원어 또는 음차 병기를 사용합니다. |
| `KT-03` | Three-Engine Execution Triad | `3개 실행 엔진` / `3-엔진 실행 구조` | `트라이어드`, `삼중 실행기` | 오류(error) | AST·MIR·LLVM 네이티브 구성은 역할을 드러내는 표현을 사용합니다. |
| `KT-04` | Zero-Cost Abstraction / Erasure | `Zero-Cost` / `런타임 오버헤드 없음` | `지연 없는`, `제로 비용`, `무비용` | 오류(error) | 타입 소거·추상화 비용 표현은 Zero-Cost를 유지하거나 풀어 씁니다. |
| `KT-34` | Prototype | `프로토타입` | `시제품` | 권고(advisory) | 소프트웨어 실험 구현체는 `프로토타입` 표기를 권장합니다. |
| `KT-35` | Implementation / Toolchain | `컴파일러·런타임` / `툴체인` | `처리계` | 권고(advisory) | 일본어 한자 투 `처리계` 대신 현대적 용어를 권장합니다(`언어 처리계의 구조` 등 서적 제목 인용은 예외). |

### 2.2 소유권·메모리·타입 시스템

| ID | 영문 원어 | 권장 표기 | 피해야 할 직역 | 등급 | 비고 |
|---|---|---|---|---|---|
| `KT-05` | Borrow / Borrow Checker | `borrow` / `borrow checker` / `공유 borrow` / `가변 borrow` | `대여 검사기`, `단순 대여`, `공유 대여`, `가변 대여`, `배타 대여`, `지역 대여`, `NLL 대여`, `대여 규칙` | 오류(error) | 메모리 안전 모델의 핵심 개념이므로 영문 `borrow`·`borrow checker`를 유지합니다. |
| `KT-06` | Non-Lexical Lifetimes (NLL) | `NLL` / `NLL(Non-Lexical Lifetimes)` | `비어휘적 수명` | 오류(error) | 약칭 `NLL`과 영문 원어를 함께 사용합니다. |
| `KT-07` | Disjoint Field Borrow | `개별 필드 borrow 분할(disjoint field borrow)` | `분리 필드 대여`, `분리 필드 borrow` | 오류(error) | 구조체 필드별 분할 접근 개념을 풀어서 설명합니다. |
| `KT-08` | Phantom Type / Marker | `Phantom` / `Phantom 타입` | `팬텀` | 오류(error) | 컴파일 타임 마커 타입은 영문 `Phantom`을 유지합니다. |
| `KT-09` | Nominal Type | `nominal 타입` | `명목형` | 오류(error) | 구조 기반(structural)과 대비되는 개념은 `nominal 타입`으로 적습니다. |
| `KT-10` | Destructor | `소멸자` | `파괴자` | 오류(error) | `~T()`는 표준 한국어 용어인 `소멸자`로 통일합니다. |
| `KT-11` | Memory Zeroization | `0으로 덮어쓰기(zeroization)` / `메모리 초기화(zeroization)` | `제로화` | 오류(error) | 민감 버퍼 정리는 동작 의미와 원어를 함께 적습니다. |
| `KT-37` | Method Receiver (`self`) | `리시버(self)` | `수신자` | 권고(advisory) | 메서드 `self`는 `리시버(self)`로 적습니다(네트워크·임상 메시지 `수신자`는 정상 용어입니다). |

### 2.3 동시성·런타임·ABI

| ID | 영문 원어 | 권장 표기 | 피해야 할 직역 | 등급 | 비고 |
|---|---|---|---|---|---|
| `KT-12` | Owned Future | `owned Future` | `소유 퓨처` | 오류(error) | 값을 소유하는 비동기 Future는 영문 표기를 유지합니다. |
| `KT-13` | Supervisor / Supervision Tree | `Supervisor` / `Supervisor 트리` | `감독자`, `감독자 트리` | 오류(error) | 장애 감시·복구 계층은 `Supervisor`를 그대로 사용합니다. |
| `KT-14` | Stack Unwinding | `unwinding` / `스택 unwinding` / `Unwinding` | `언와인드` | 오류(error) | 스택 정리 과정은 `unwinding`으로 표기합니다. |
| `KT-15` | C99 / C ABI Shim | `shim` / `독립 C99 shim` / `C ABI shim` | `C99 심`, `C ABI 심`, `독립 심`, `런타임 심` | 오류(error) | 일반 단어(`핵심`, `중심` 등)와 구별되도록 영문 `shim`을 유지합니다. |
| `KT-16` | Flat C ABI | `flat C ABI` | `평탄한 C ABI`, `평탄한 ABI` | 오류(error) | 중첩·예외 없는 C ABI 계층은 `flat C ABI`로 유지합니다. |
| `KT-17` | Writer (Single/Log/Audit Writer) | `writer` / `단일 writer` / `로그 writer` | `라이터` | 오류(error) | 쓰기 전담 컴포넌트는 `writer`로 적습니다. |
| `KT-18` | Virtual Clock Tick | `가상 시계 틱(tick)` | `가상 틱` | 오류(error) | 결정론적 시뮬레이션 시간 단위를 풀어서 적습니다. |
| `KT-36` | Execution Engine / Async Executor | `실행 엔진` / `async 런타임` | `실행기` | 권고(advisory) | 단순 직역 대신 실행 엔진·런타임 등 구체적 명칭을 권장합니다. |

### 2.4 검증·도구·워크플로

| ID | 영문 원어 | 권장 표기 | 피해야 할 직역 | 등급 | 비고 |
|---|---|---|---|---|---|
| `KT-19` | Claim Ledger / Register | `Claim Ledger` / `보장 항목(Claim)` | `Claim 원장`, `주장 원장`, `보장 명세표` | 오류(error) | 보장 규칙 등록표는 `Claim Ledger`를 사용합니다. |
| `KT-20` | Verification Gate | `검증 게이트` | `판정 관문` | 오류(error) | 단계 통과 판정 기준은 `검증 게이트`로 적습니다. |
| `KT-21` | Gate / Phase Exit Sign-Off | `완료 승인` / `종료 승인` | `출구 승인` | 오류(error) | 단계 마감 승인은 `완료 승인` 또는 `종료 승인`을 사용합니다. |
| `KT-22` | Differential Testing | `교차 검증(differential testing)` | `차등 테스트` | 오류(error) | 여러 실행 엔진 결과를 대조하는 테스트 기법입니다. |
| `KT-23` | Security Hardening | `보안 강화(hardening)` | `하드닝` | 오류(error) | 릴리스 빌드 보안 설정은 의미와 원어를 병기합니다. |
| `KT-24` | Test Corpus | `테스트 세트(corpus)` / `적합성 테스트 세트(corpus)` / `테스트 코퍼스(corpus)` | `말뭉치` | 오류(error) | 프로토콜·파일 입력 집합에는 언어학 용어 `말뭉치`를 피합니다. |
| `KT-25` | Revision Source Store | `리비전별 소스 저장소` / `소스 저장소` | `판별 원문`, `판별 원문 저장소` | 오류(error) | hot reload 리비전별 소스 저장소 문맥에 사용합니다. |
| `KT-26` | Content / Input Fingerprint | `해시(fingerprint)` / `입력 해시` / `콘텐츠 해시` | `입력 지문`, `소스 지문`, `지문을`, `지문이` | 오류(error) | 데이터 식별용 fingerprint는 `해시(fingerprint)`로 적습니다. |
| `KT-27` | Dead-Letter / Failure Queue | `실패 큐(dead-letter queue)` / `격리 큐` | `사후 큐` | 오류(error) | 실패 메시지 보관 큐는 `실패 큐(dead-letter queue)`를 사용합니다. |
| `KT-28` | Evidence Artifact / Bundle | `증거 산출물` / `증거 패키지` | `증거 부산물` | 오류(error) | 규제·릴리스 증적 파일 묶음은 `증거 산출물`로 적습니다. |
| `KT-38` | Gate | `검증 게이트` / `게이트` | `관문` | 권고(advisory) | 게이트(`G0`–`G4`)는 `검증 게이트` 또는 `게이트` 표기를 권장합니다. |

### 2.5 의료 도메인·규제·프로토콜

| ID | 영문 원어 | 권장 표기 | 피해야 할 직역 | 등급 | 비고 |
|---|---|---|---|---|---|
| `KT-29` | Qualification Kit | `적격성 검증 키트` / `적격성 평가 키트` | `자격 키트` | 오류(error) | 규제 적격성 검증용 도구 묶음입니다. |
| `KT-30` | Pre-Qualification | `적격성 평가 전` / `적격성 검증 준비` | `사전 적격성` | 오류(error) | 규제 적격성 평가 준비 단계를 뜻합니다. |
| `KT-31` | Reconciliation / Re-reconciliation | `조정(reconciliation)` / `정합성 재대조` | `대사 위험`, `재대사` | 오류(error) | 생체 대사로 오독되는 표현 대신 정합성 조정·재대조를 사용합니다. |
| `KT-32` | Check Digit | `체크 디지트(check digit)` / `검증 자릿수` | `체크 숫자` | 오류(error) | 코드 무결성 검증 자릿수입니다. |
| `KT-33` | HTTP Request Smuggling | `request smuggling` | `스머글링` | 오류(error) | HTTP 보안 취약점 명칭은 영문 원어를 유지합니다. |

### 2.6 다이어그램·문체 표현

| ID | 영문 원어 | 권장 표기 | 피해야 할 직역 | 등급 | 비고 |
|---|---|---|---|---|---|
| `KT-39` | Schedule Exploration | `스케줄 탐색` | `전수 탐색` | 권고(advisory) | 동시성 스케줄링 탐색에 권장합니다(정형 검증의 상태 공간 전수 탐색은 정상 용어입니다). |
| `KT-40` | Formatting | `포매팅` | `서식 지정` | 권고(advisory) | 코드 정리 기능은 `포매팅`을 권장합니다(VS Code 공식 UI 명칭 `문서 서식 지정` 인용은 예외). |

## 3. 자동 안전장치 사용법

저장소의 한국어 문서나 SVG 다이어그램을 수정한 뒤에는 커밋 전에 아래 명령으로 용어 일관성과 문서 무결성을 검사할 수 있습니다.

```sh
# 오류(error) 등급 용어 규칙과 가이드 ID 동기화 검사
python3 -IB tools/doccheck/terminology.py

# 권고(advisory) 등급 표현까지 함께 확인
python3 -IB tools/doccheck/terminology.py --advisory

# 앵커·Claim·문법·용어집 통합 검사
python3 -B tools/doccheck/check.py --syntax
```

이 검사는 다음 네 계층에서 자동으로 실행됩니다.

1. **`tools/doccheck/check.py`**: 모든 문서 검사 실행 시 `terminology.check()`를 함께 수행해 `awkward-terminology` 또는 `glossary-out-of-sync` 발견 시 실패합니다.
2. **Pre-commit 훅**: `.pre-commit-config.yaml`의 `korean-terminology` 훅이 `*.ko.md`, `*.ko.svg`, `spec/korean-terminology.json` 변경 시 자동 실행됩니다.
3. **`tools/verify.py`**: `doccheck` 및 `doc-tests` 단계가 한국어 문서·다이어그램·용어집 변경을 추적합니다.
4. **GitHub Actions CI**: `ci-matrix`와 `design-docs` 워크플로가 Pull Request마다 `check.py --syntax` 및 `tests/doc/test_doccheck.py`를 실행하고, `prototype-lint`가 `mypy` 타입 검사를 수행합니다.

## 4. 용어 추가 및 예외 허용 규칙

- **규칙 추가**: 새로운 직역 방지 규칙을 추가할 때는 [용어 규칙 명세](../spec/korean-terminology.json)의 `terms` 배열과 본 문서의 표준 표를 **동시에** 갱신해야 합니다. 두 문서의 `KT-*` ID 집합이 어긋나면 `glossary-out-of-sync` 오류가 발생합니다.
- **검사 제외 대상**: 과거 시점에 동결된 사전 등록 문서(`docs/prereg/`), 교차 검토 아카이브(`review/`), 명세/테스트 자산(`spec/`, `tests/`), 이상 목록·보수적 검토 기록 등은 오탐과 과거 근거 변조를 막기 위해 [용어 규칙 명세](../spec/korean-terminology.json)의 `scope.exclude_files` 및 `scope.exclude_prefixes`에 등록해 제외합니다.
- **라인 단위 예외 허용**: 동결 문서나 테스트에서 기존 `#anchor` 링크를 참조하고 있어 제목 문자열을 바꿀 수 없는 경우에만 해당 줄 바로 위 또는 같은 줄에 이유를 명시한 지시자를 둘 수 있습니다.

```markdown
<!-- terminology-allow: KT-05 (legacy anchor compatibility) -->
```

- **자동 무시 구간**: 펜스 코드 블록, 인라인 백틱 코드, Markdown 링크 대상 URL(`[텍스트](URL#앵커)`의 괄호 안), HTML/XML 주석, 영문 문서(`.md`)는 용어 검사에서 자동으로 제외됩니다.

## 관련 문서

- [용어집 (언어·도메인 개념 정의)](guide/glossary.ko.md) · [English Companion Guide](korean-terminology.md)
- [문서·Claim·용어 검사기 사용 안내](../tools/doccheck/README.ko.md)
