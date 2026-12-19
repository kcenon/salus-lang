# 현재 상태

> **언어**: [English](status.md) | **한국어**

이 문서는 **현재 프로토타입에서 동작하는 기능과 v1 달성을 위해 남은 계획**을 한눈에 정리합니다. 공식 검증 게이트 기준, 세부 검증 근거, 의사결정 기록은 [로드맵](../08-roadmap.ko.md)을 기준으로 하며, 이 요약과 차이가 있을 경우 로드맵이 우선합니다.

## 한 줄 요약

Salus는 **언어 설계 초안(v0.1.6) 및 실행 가능한 3-엔진 프로토타입** 단계입니다. 프로토타입으로 프로그램을 작성·검사·실행·디버깅·테스트·빌드할 수 있지만 v1 정식 제품은 아니며, **의료기기 소프트웨어와 실제 환자 데이터에는 사용할 수 없습니다.**

- **공식 단계**: 트랙 L(언어) **P0**, **P1a**, **P1b**, **P2**를 완료해(2026-12-17 P1b/P2 종료 및 **G2 통과** 승인, 결정 #22) 공식적으로 **P3**에 진입했습니다.
- **통과한 검증 게이트**: **G0(착수)**, **G1(투자·IEC 62304 절차·트랙 M 기준선)**, **G2(의미 일치)** 통과를 완료했습니다. 다음 공식 판정 게이트는 **G3(의료 정확성·MVP)**이며, G3 이후 게이트는 아직 공식 통과 기록이 없습니다.
- **Claim Ledger**: 78개 항목(`spec/claims.ko.md`) 중 **23건이 프로토타입 범위에서 `Evidenced`로 승격**되었으며(단위 차원, 미사용 `Result`/Future, 좌표계, exhaustive `match`, 이동·borrow, 수치 변환, 계약, 모듈 경계, `Send`/`Sync`, 범위 역직렬화, 릴리스 재현 빌드 등), 나머지 55건은 제품·임상 단계 대기를 위한 설계 항목입니다. [검증된 보장 항목(Claim)](../prereg/claims-p1a-tested.ko.md)
- **외부/임상 검토**: 실제 참가자 실험과 의료·규제 전문가 검토는 0건입니다. 현재 근거는 모두 자동 검증과 사전 점검(dry run) 결과입니다.

## 최근에 달라진 것

초기 P1a 프로토타입 기준선 이후 추가·강화된 주요 아키텍처 역량은 다음과 같습니다.

| 하위 시스템 | 아키텍처 역량 요약 | 안내 문서 |
|---|---|---|
| **컴파일러와 3-엔진 코어** | 외부 C++ 의존성 없는 C++20 단일 프론트엔드 기반 AST·MIR VM·LLVM 네이티브 AOT 3-엔진 동작 일치(parity)(`--engines=both`), `#![safety_class(A\|B\|C)]` 정적 프로파일 규칙(`#[init]`, `#[bounded(N)]`, `#[req]`), `Send`/`Sync` 검사 | [시스템 아키텍처](../architecture.ko.md) · [언어 둘러보기](language.ko.md) |
| **제네릭·Concept·NLL borrow** | 교차 모듈 다중 파라미터 제네릭, 제네릭 소멸자 `~T()` 및 `impl<T>`, 연관 타입(`Self::Item`)과 정의부 제약을 갖춘 `concept`, 2차 NLL borrow 검사(일반 `&mut T`, 개별 필드 borrow 분할(disjoint field borrow), 고정 배열 `[T; N]` 및 `&mut Vec` 인덱스(index) 접근, 댕글링 차단 참조 반환) | [언어 둘러보기](language.ko.md) · [안전 타입](safety.ko.md) |
| **의료·combinator 타입** | `Quantity` 단위 다형성, 임상 의미 단위(`Gy`/`Sv`, `Bq`/`Hz`, `HU`), 정수·`f32` `T::from_str` 범위 타입, 순수 `Phi::map` + 감사 로그 기반 `reveal`, `Option`/`Result`/`Vec` 함수형 combinator | [안전 타입](safety.ko.md) |
| **표준 라이브러리 (23종)** | 3계층 `stdlib/salus/`: 순수 3-엔진 코어(8종), 합성 임상 프로토콜(`hl7`, `fhir`, `workflow`, RAII `dicom`), 런타임 연동 시스템(`env`, `fs`, `net`, `crypto`, `tls`, `http`, `framing`, `db`, `pool`, `audit`, `log`) | [표준 라이브러리](stdlib.ko.md) |
| **동시성과 결정론** | `for await`, `async move`, `Arc<T>`, 3-엔진 `task::supervise` 재시작 예산, 작업 우선순위 지원 네이티브 CPU 워커 풀(`--job-worker-order`), 가상 시계 타임아웃, 스케줄 탐색 | [동시성](concurrency.ko.md) |
| **툴체인·IDE·패키징** | `salus build --release` 보안 강화(hardening), `salus pkg`(`salus.lock`, 벤더링), 다중 파일 MIR 디버거와 라이브 핫 리로드, XChaCha20 실행 기록·재생, LSP, VS Code / Antigravity 확장(`0.39.0`) | [도구 사용](tools.ko.md) · [CLI 사용법](../usage.ko.md) |
| **이중 런타임 백엔드** | 외부 의존성 없는 독립 C99 shim(`libsalus_rt.a`) 대 선택형 `kcenon` C++20 어댑터(9개 생태계 저장소) — 6종 `extern "C"` C ABI 헤더와 Python 없는 네이티브 C++20 링크 지원 | [kcenon 런타임 ABI](../runtime/kcenon-runtime-abi.ko.md) |
| **임상 프로젝트와 TUI** | 다중 모듈 의료 `.salproj` 프로젝트 10종, 아키텍처 패턴 예제(archetype) 6종, Tier-0 결정론적 TUI 앱 3종(ADR-011), DICOM 루프백 Q/R, DICOM/FHIR/3D 수용 예제 7종 | [예제 모음](../../examples/README.ko.md) · [TUI 아키텍처](../tui-architecture.ko.md) |

## 지금 동작하는 기능

### 언어

| 영역 | 구현 범위 |
|---|---|
| **기초** | 모듈, 함수, `let`/`var`, `i32`/`i64`/`u8`/`u16`/`u32`/`f32`/`f64`/`bool`/`str`/`String`, `if`/`return` 표현식, `while`/`for`/`loop`, `const`·`constexpr fn`, 정수 오버플로 검사 및 단위 수량 유한성 검사 |
| **데이터와 제네릭** | 구조체(`&self`, `&mut self`, `self`, `~T()` 소멸자), 다중 파라미터 제네릭 구조체·열거형·함수, 제네릭 구조체 소멸자, 제네릭 `impl<T>`, 연관 타입과 정의부 검사를 갖춘 `concept`, `#[derive(Clone)]`, 배열(`[T; N]` 인덱스 대입 포함), 튜플, `Vec<T>`(`map`/`filter`/`retain`), `Bytes` |
| **패턴** | exhaustive `match`(리터럴, 범위, 문자열, 제네릭·일반 열거형, `\|`, 가드, borrow된 스칼라 역참조), `if let`, `while let`, `let ... else` |
| **안전 타입** | UCUM 단위 수량(표준 단위 20종, 지수, `mcg` 별칭(alias), `cc` 금지, `Quantity` 다형성, 의미 단위 `Gy`/`Sv`/`Bq`/`Hz`/`HU`), `Duration`, nominal 범위 타입(정수·`f32`) + `T::from_str`, `Code<Loinc\|Snomed\|Kcd<8\|9>>`, `Point3<Lps\|Ras>`, `Phi<T>`(순수 `Phi::map` + 감사 로그 기반 `reveal`), `#![safety_class(A\|B\|C)]` 정적 프로파일 |
| **소유권과 오류** | 이동 검사, 결정론적 해제 순서(정상 반환·패닉), NLL 기반 지역 `&T`/`&mut T`, 호출 지점 aliasing 검사를 포함한 일반 `&mut T` 매개변수, 개별 필드 borrow 분할(disjoint field borrow), 댕글링 차단 `&T` 참조 반환, `Result<T, E>` + `?` + `.map()`, `Option<T>` / `T?` + `.map()`, `pre`/`post`/`assert` 계약 |
| **동시성** | `async`/`.await`, `for await`, `async move`, `Arc<T>`, `AtomicI32`, 태스크 스코프, `Channel<i32>`, 우선순위 CPU job, 가상 시계·타임아웃, `task::supervise`, `Send`/`Sync` 검사 |

### 도구와 런타임

| 구성 요소 | 상태 |
|---|---|
| **3개 실행 엔진** | AST 인터프리터, MIR 인터프리터, LLVM 네이티브 AOT 컴파일러(`salus build`, `--release`); `salus test --engines=both`로 3-엔진 동작 일치(parity) 대조 |
| **테스트와 추적성** | `#[test]`, 요구사항 추적성(`salus trace`, `--impact`), 프로젝트 검증(`salus verify`), 패키지 잠금/벤더링(`salus pkg`) |
| **디버깅과 리플레이** | 다중 파일 MIR 소스 디버거(중단점, 조건식, 감시, 라이브 리로드), 스케줄 탐색, 암호화 실행 기록/재생 |
| **런타임 백엔드** | 독립 C99 shim(외부 C++ 의존성 없음, ASan/UBSan 검증 완료)과 선택형 `kcenon` C++20 정적 링크 어댑터(`runtime/abi/salus_rt_*.h`) |
| **VS Code 확장** | 진단, 실행/빌드, 테스트 탐색기, DAP 디버깅, 정의로 이동, 코드 포매팅, 스케줄 탐색, 실행 기록 재생(0.39.0 — `darwin-arm64`·`linux-x64` VSIX 검증 완료) |

## 아직 없는 것

- **언어**: 구조체 내부 참조 저장, 비동기 `&mut self` 및 보관 가능한 borrowed Future, 일반 컴파일 타임 매크로.
- **제품용 의료 라이브러리**: 인증된 제품 수준 `med.hl7`, `med.fhir`, `med.pacs`, `med.workflow` API. 현재의 독립 shim과 `kcenon` 어댑터는 합성 데이터와 통합 검증을 위한 프로토타입 런타임 계층입니다.
- **규제 도구**: 공식 P5 규제 등급 `audit`/`evidence` 패키지 밸리데이션, 컴파일러 툴 적격성 평가, 외부 침투 테스트 및 규제 전문가 검토(프로토타입 `salus new`, `lsp`, `bindgen`, `lint`, `doc`, `sbom`, `provenance`, `verify-binary`, `seal`/`unseal`, `coverage-matrix`, `audit`/`evidence`, ECDSA P-256 릴리스 서명은 구현되어 있습니다).
- **플랫폼**: 공식 v1 목표는 Linux x86-64이며, macOS arm64는 검증된 개발 환경, Windows는 미검증 상태입니다.

## 로드맵

![이중 트랙 로드맵 및 검증 게이트 (G0 → G4)](../images/diagrams/roadmap-tracks-gates.ko.svg)

| 단계 | 목표 | 상태 |
|---|---|---|
| **P0** 문법 실험 | 문법 확정, 문서 예제 파싱, AST 인터프리터 | 완료 |
| **P1a** 타입과 기본 borrow | 타입, 단위, 1차 borrow 검사, MIR 인터프리터 | **완료** (2026-12-15 P1a 종료 승인) |
| **G1** 투자 결정 | 잔여 일정, 대안 비교, 제품 개발 절차 평가 | **통과 — 계속 (P1b 진입)** (2026-12-17 승인, 결정 #21; `#17`·`#36`·`#101` 종결; 2026-12-06 결정으로 가설 A "측정하지 않음") |
| **P1b / P2** 디버거·네이티브 | REPL, DAP, 기록/재생, LLVM 백엔드, 보안 강화(hardening) | **완료 — G2 통과** (2026-12-17 승인, 결정 #22; `darwin-arm64`·`linux-x64` `0.39.0` `.vsix` 검증, Linux x86-64 `16/16`·`24/24`·`398/398` 및 `ANO-004` 종결) |
| **P3 / P3b** 의료 MVP·게이트웨이 | `std.net`, HL7 v2/MLLP, FHIR R4, DICOM SCP, 영상 게이트웨이, 2차 borrow 검사 | **공식 P3 진입** (프로토타입 shim·`kcenon` 어댑터 검증 완료; G3 사용적합성 승인 및 공식 판정 대기) |
| **P5** 규제 도구 | 안전 등급 프로파일(A/B), 추적성, SBOM, 증거 패키지 | 적격성 평가 전 단계용 CLI·적격성 검증 키트(Qualification Kit) 존재; 공식 밸리데이션은 P3b 이후 |
| **v1** | Class A/B 의료 소프트웨어용 툴체인(연동 엔진, PACS 게이트웨이) | P0~P3b 및 P5 완료 필요 |
| **v1 이후** | PACS 조회/전송·DICOMweb(P4), 3D 렌더링, GUI 기반, `import cpp`, Class C | 장기 로드맵(일정 미정) |

## 알려진 이상 항목과 품질 지표

이상 항목 대장은 [이상 목록](../anomalies.ko.md)(`ANO-001`~`ANO-012`, 전체 공식 종결)에서 관리하며, 컴파일러 커버리지·변이 시험·수용 시나리오 지표는 [컴파일러 품질 지표](../prereg/toolchain-quality.ko.md)와 [P1a 종료 근거](../prereg/p1a-exit-evidence.ko.md)에 기록되어 있습니다.

## 보수적 품질 평가

프로토타입 성숙도를 과대평가하지 않기 위해 Salus는 정적 교차 감사와 지속적 자동 검증 결과를 토대로 **프로토타입 공학 품질**과 **실제 의료기기 출시 준비도**를 엄격히 분리하여 평가합니다.

| 평가 항목 | 점수 (5.0 만점) | 근거 및 잔여 과제 |
|---|---|---|
| **언어 코어 성숙도** | **4.9 / 5.0** | 2회 연속 독립 읽기 전용 교차 감사에서 **Critical 0 / High 0 / Medium 0 / Low 0**을 확인했습니다(`concept` 정의부 스코프, opaque concept-witness 검증, 제네릭 `impl<T>`, 독립 opaque `Quantity` 차원, FFI UTF-8 경계 완결). 0.1점 보류는 읽기 전용 정적 감사의 범위 한계에 따른 것입니다. |
| **표준 라이브러리 성숙도** | **4.9 / 5.0** | 23개 모듈 전반에서 **0C / 0H / 0M / 0L**을 확인했습니다(TLS/HTTP 단일 단조 데드라인, 스트림별 직렬화, 감사·로그·DB/WAL `0600` 권한, UTF-8 스트리밍 carry 보존, 양 백엔드 SQLite WAL·정수 저장 클래스 통일, IPv6 리터럴 `Host`/SNI 규약, 핸들 용량 상수 통일). 0.1점 보류는 정적 감사 범위 한계에 따른 것입니다. |
| **독립 C99 백엔드 + 컴파일러 프로토타입** | **5.0 / 5.0** | 3-엔진 동작 일치(AST/MIR/LLVM), CMake 프리셋, 12종 libFuzzer 하네스 + 야간 퍼징, TSan/MSan/ASan/UBSan CI, M1/M2/HU 독립 교차 검증 오라클 3종, LLVM 커버리지·품질 게이트, 이상 항목 `ANO-001`~`ANO-012` 전체 종결을 완료했습니다(**잔여 결함 0건**). |
| **`kcenon` C++20 live-link(실제 링크) 백엔드** | **5.0 / 5.0** | Linux x86-64·macOS arm64 live-link CI(ASan/UBSan + TSan + 장시간 안정성 테스트(soak test)), 6종 C ABI 어댑터 야간 퍼징, 핸들 테이블 100만 회 동시 ABA 스트레스, C99 교차 동작 일치(parity), 빌드 스탬프 및 이중 해시 락파일 검증을 완료했습니다(**잔여 결함 0건**). |
| **프로토타입 범위 종합 품질** | **4.9 / 5.0** | 인프라·런타임 CI(이중 빌드 바이트 단위 동일 재현성, ECDSA P-256 릴리스 서명, CycloneDX 1.5 SBOM, 40-hex 액션 핀, Python 없는 코어 경계) 5.0/5.0과 언어 코어(4.9)·표준 라이브러리(4.9)를 종합한 수치입니다(**0C/0H/0M/0L**). |
| **실제 의료기기 출시 준비도** | **1.5 / 5.0** | 별도의 임상·규제 축입니다. 공식 단계는 트랙 L **P3**(`G0`~`G2` 통과, `G3`~`G4` 대기)이며, 인증된 제품용 `med.*` 라이브러리, 공식 P5 도구 적격성 평가, 독립 외부 인력에 의한 RA·침투 테스트·임상 승인이 아직 완료되지 않았습니다(**결정 #23**에 따라 개인 프로젝트 LLM-대리 마일스톤 완료 `personal_milestone_ready: true`와 임상·규제 준비 `clinical_regulatory_ready: false`를 분리합니다). **임상 및 실제 환자 데이터에는 사용할 수 없습니다.** |

## Salus를 시험해 볼 때 권장 사항

- 학습, 평가, 프로토타이핑 용도로 **합성 데이터만** 사용합니다.
- 중요한 동작은 `salus test --engines=both`로 3개 실행 엔진 간 동작 일치(parity)를 확인합니다.
- 문서의 `[CL-XX]` 태그는 제품 목표 보장이므로, 현재 달성 여부는 [Claim Ledger](../../spec/claims.ko.md)에서 확인합니다.

## 더 읽을거리

| 알고 싶은 내용 | 문서 |
|---|---|
| 세부 로드맵, 검증 게이트 기준, 인계 기록 | [08-roadmap.ko.md](../08-roadmap.ko.md) |
| 보장 조건, 한계, 검증 상태 | [spec/claims.ko.md](../../spec/claims.ko.md) |
| 보수적 재검토 및 의사결정 | [09-conservative-review.ko.md](../09-conservative-review.ko.md) |
| 독립 shim 대 kcenon 런타임 아키텍처 | [kcenon-runtime-abi.ko.md](../runtime/kcenon-runtime-abi.ko.md) |
| 표준 라이브러리 목록 (`stdlib/salus/`) | [stdlib.ko.md](stdlib.ko.md) |
| 자주 묻는 질문과 용어 정의 | [자주 묻는 질문](faq.ko.md) · [용어집](glossary.ko.md) |
