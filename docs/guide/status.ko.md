# 현재 상태

> **언어**: [English](status.md) | **한국어**

이 문서는 **현재 프로토타입에서 동작하는 기능과 v1 달성을 위해 남은 계획**을 한눈에 정리합니다. 공식 검증 게이트 기준, 세부 검증 근거, 의사결정 기록은 [로드맵](../08-roadmap.ko.md)을 기준으로 하며, 이 요약과 차이가 있을 경우 로드맵이 우선합니다.

## 한 줄 요약

Salus는 현재 **언어 설계 초안이자 실행 가능한 3-엔진 프로토타입(`v0.3.0-alpha.1`, [`VERSION`](../../VERSION))** 단계입니다. POSIX 지원 타깃(`ADR-013`)에서 프로그램을 작성·검사·실행·디버깅·테스트·빌드할 수 있지만 v1 정식 제품은 아니며, **의료기기 소프트웨어와 실제 환자 데이터에는 사용할 수 없습니다.** [버전 정책](../versioning-policy.ko.md) · [변경 이력](../../CHANGELOG.md) · [POSIX 플랫폼 정책 (ADR-013)](../adr/adr-013-posix-v1-platform-policy.ko.md)

- **공식 단계**: 트랙 L(언어) **P0**, **P1a**, **P1b**, **P2**를 완료해(2026-12-17 P1b/P2 종료 및 **G2 통과** 승인, 결정 #22) 공식적으로 **P3**에 진입했습니다.
- **통과한 검증 게이트**: **G0(착수)**, **G1(투자·IEC 62304 절차·트랙 M 기준선)**, **G2(의미 일치)** 통과를 완료했습니다. 다음 공식 판정 게이트는 **G3(의료 정확성·MVP)**이며, G3 이후 게이트는 아직 공식 통과 기록이 없습니다.
- **Claim Ledger**: 78개 항목(`spec/claims.ko.md`) 중 프로토타입 범위 **19건 `증거 확보`**, **59건 `시험함`**(범위 명시: `CL-02`·`CL-05`·`CL-07` 표본 상한, `CL-50`·`CL-52`·`CL-54` `#489` 프로토타입 검증, `CL-04`·`CL-43`·`CL-72` `#592` 프로토타입 검증, MIR `--precise` 정밀 모드 `CL-16`·`CL-25` 및 후속 프로토타입 검증), **0건 `설계만`**입니다(PHI/Secret 항목 8/8과 `CL-29`·`CL-56`이 모두 범위 명시 `시험함`으로 검증 완료). [검증된 보장 항목(Claim)](../prereg/claims-p1a-tested.ko.md)
- **외부·임상 검토 및 규격 원문 한계**: 실제 참가자 실험과 의료·규제·보안 전문가 검토는 **0건**이며(단독 유지관리자 `kcenon`, bus factor = 1), IEC 62304·ISO 14971·IEC 62366-1의 G0 설계 확인은 전문 미확보로 인해 **12~39쪽 공개 미리보기 PDF**에 의존했습니다([G0 설계 근거](../prereg/g0-standards.ko.md)). 현재 근거는 모두 자동 검증과 사전 점검(dry run) 결과입니다.

## 최근에 달라진 것

초기 P1a 프로토타입 기준선 이후 추가·강화된 주요 아키텍처 역량은 다음과 같습니다.

| 하위 시스템 | 아키텍처 역량 요약 | 안내 문서 |
|---|---|---|
| **컴파일러와 3-엔진 코어** | 외부 C++ 의존성 없는 C++20 단일 프론트엔드 기반 AST·MIR VM·LLVM 네이티브 AOT 3-엔진 동작 일치(parity)(`--engines=both`), `#![safety_class(A\|B\|C)]` 정적 프로파일 규칙(`#[init]`, 박싱 배열·객체 및 힙 복제까지 차단하는 정적 Class C `no_alloc` 검사, `#[bounded(N)]`, `#[req]`), `Send`/`Sync` 검사 | [시스템 아키텍처](../architecture.ko.md) · [언어 둘러보기](language.ko.md) |
| **제네릭·Concept·NLL borrow** | 교차 모듈 중첩 다중 파라미터 제네릭, 제네릭 소멸자 `~T()`, 구체·제네릭 `impl<T>`(교차 모듈 `impl Concept for mod::Target` 포함), 타입 바인딩 기반 `Self::Assoc`/`T::Assoc` 해석과 순환 검사를 갖춘 `concept`, `#[derive(Clone)]`(`Vec`/`Arc`/`Option`/중첩/제네릭), CFG NLL borrow 검사(일반/전달 `&mut T`, 개별 필드 borrow 분할(disjoint field borrow), 고정 배열 `[T; N]` 및 `&mut Vec` 인덱스(index) 접근, 댕글링 차단 참조 반환) | [언어 둘러보기](language.ko.md) · [안전 타입](safety.ko.md) |
| **의료·combinator 타입** | `Quantity` 단위 다형성, 임상 의미 단위(`Gy`/`Sv`, `Bq`/`Hz`, `HU`), UCUM 별칭(`mcg`, `mmHg`, `[hnsf'U]`) 및 ISMP 금지 약어 차단(`cc`/`CC`/`U`/`u`/`IU`/`Iu`/`iu`), 정수·`f32` `T::from_str` 범위 타입, 순수 `Phi::map` + 감사 로그 기반 `reveal`, `Option`/`Result`/`Vec` 함수형 combinator | [안전 타입](safety.ko.md) |
| **표준 라이브러리 (24종)** | 3계층 `stdlib/salus/`: **3-엔진 모듈 16종**(순수 `codec`, `collections`, `datetime`, `fhir`, `hl7`, `math`, `path`, `strings`, `Done` 흡수 폐기 상태를 포함한 `workflow` **9종** + 내장 런타임·`LiveIo` `cli`, 평문 소거 및 예외 차단 AEAD 포함 `crypto`, `env`, `fs`, `json`, `net`, `tui` **7종**)과 **네이티브 FFI(`extern "C"`) 모듈 8종**(`DecisionRef` 및 `PendingAudit` 응급 경로 전용 게이팅 포함 `audit`, `db`, 비덮어쓰기 C-STORE SCP 충돌 거부 포함 `dicom`, `framing`, RAII `HttpResponse` 포함 `http`, `log`, `pool`, `tls`; AST/MIR에서는 `E_RUNTIME`으로 fail-closed 종료) | [표준 라이브러리](stdlib.ko.md) |
| **동시성과 결정론** | `for await`, `async move`, `Arc<T>`, `Mutex<T>`/`RwLock<T>`, 스택리스 MIR 코루틴 실행기, `s.spawn`/`task::supervise` 비-`Arc` `Send` 검사, 3-엔진 `task::supervise` 재시작 예산, 작업 우선순위 지원 네이티브 CPU 워커 풀(`--job-worker-order`), 스레드별 캐시 `kqueue`/`epoll` 대기 핸들, 가상 시계 타임아웃, 스케줄 탐색 | [동시성](concurrency.ko.md) |
| **툴체인·IDE·패키징** | `salus build --release`(`-O3`) 프로세스 보안 강화(hardening)(기본 `RLIMIT_CORE=0`·fail-closed `Phi::reveal` 감사, `ADR-001`·B10에 따른 선택형 `--anti-attach` dump/attach 차단), `salus pkg`(`salus.lock`, 벤더링), 다중 파일 MIR 디버거와 라이브 핫 리로드, XChaCha20 실행 기록·재생, `salus lsp [--stdio]`, VS Code / Antigravity 확장(`VERSION` `0.3.0-alpha.1`과 정합된 `0.3.0` 사전 릴리스) | [도구 사용](tools.ko.md) · [CLI 사용법](../usage.ko.md) |
| **이중 런타임 백엔드** | `libsalus_rt.a`(C++20 런타임 코어 `.cpp` 23개 + `monocypher.c` + 독립 C99 `*_shim.c` 5종) 대 선택형 `kcenon` C++20/C++23 어댑터(결정론적 `ADR-015` 종료 정리 및 유계 풀 future 회수 포함, **9개 생태계 저장소**) — 9종 `extern "C"` C ABI 헤더와 Python 없는 네이티브 C++20 링크 지원 | [kcenon 런타임 ABI](../runtime/kcenon-runtime-abi.ko.md) |
| **임상 프로젝트와 TUI** | 다중 모듈 의료 `.salproj` 프로젝트 11종, 아키텍처 패턴 예제(archetype) 6종, TUI·하이브리드 CLI/TUI 앱 4종(ADR-011 / `salus.tui`), 실행 가능 예제 85종(`run` 58 + `network` 27), DICOM 루프백 Q/R, DICOM/FHIR/3D 수용 예제 7종 | [예제 모음](../../examples/README.ko.md) · [TUI 아키텍처](../tui-architecture.ko.md) |

## 지금 동작하는 기능

### 언어

| 영역 | 구현 범위 |
|---|---|
| **기초** | 모듈, 함수, `let`/`var`, `i8`/`i16`/`i32`/`i64`/`u8`/`u16`/`u32`/`u64`/`usize`/`f32`/`f64`/`bool`/`char`/`str`/`String`, 부호·무부호 정수 비트 연산·시프트, 일반 `type` 별칭(`type Alias = TargetType;`, 모듈·지역 스코프), `if`/`return` 표현식, `while`/`for`/`loop`, `const`·`constexpr fn`, 정수 오버플로 검사 및 단위 수량 유한성 검사 |
| **데이터와 제네릭** | 구조체(`&self`, `&mut self`, `self`, `~T()` 소멸자), 중첩 다중 파라미터 제네릭 구조체·열거형·함수, 제네릭 소멸자, 구체·제네릭·교차 파일 `impl`, 타입 기반 연관 타입과 순환 검사를 갖춘 `concept`, `#[derive(Clone)]`(원시 타입·`String`·`Vec`·`Arc`·`Option`·중첩·제네릭) 및 `Vec::clone()`/`Option::clone()`, 배열(`[T; N]` 인덱스 대입 포함), 튜플, `Vec<T>`(`map`/`filter`/`retain`/`clone`), `Bytes` |
| **패턴** | exhaustive `match`(리터럴, 범위, 문자열, 제네릭·일반 열거형, `\|`, 가드, borrow된 스칼라 역참조), `if let`, `while let`, `let ... else` |
| **안전 타입** | UCUM 단위 수량(임상·표준 단위 33종, 지수, `mcg`/`mmHg`/`[hnsf'U]` 별칭(alias), `cc`/`CC`/`U`/`u`/`IU`/`Iu`/`iu` ISMP 금지, `Quantity` 다형성, 의미 단위 `Gy`/`Sv`/`Bq`/`Hz`/`HU`/`SUV`/`Z_EFF`), `Duration`, nominal 범위 타입(정수·`f32`) + `T::from_str`, `Code<Loinc\|Snomed\|Kcd<8\|9>>`, `Point3<Lps\|Ras>`, `Phi<T>`(non-`Copy` 소유권, 순수 `.clone()`, 순수 `Phi::map`, 감사 로그 기반 `reveal`), `#![safety_class(A\|B\|C)]` 정적 프로파일 |
| **소유권과 오류** | 이동 검사, 결정론적 해제 순서(정상 반환·패닉), CFG NLL 기반 지역 `&T`/`&mut T`, 호출 지점 aliasing 검사를 포함한 일반·전달 `&mut T` 매개변수, 개별 필드 borrow 분할(disjoint field borrow), 구별되는 FFI 원시 포인터 타입(`*const T`/`*mut U`), 댕글링 차단 `&T` 참조 반환, `Result<T, E>` + `?` + `.map()`, `Option<T>` / `T?` + `.map()` + `.clone()`, `pre`/`post`/`assert` 계약 |
| **동시성** | `async`/`.await`, `for await`, `async move`, `Arc<T>`, `Mutex<T>`/`RwLock<T>`, `AtomicI32`, 태스크 스코프, `Channel<T>`, 우선순위 CPU job, 가상 시계·타임아웃, `task::supervise`, `Send`/`Sync` 검사 |

### 도구와 런타임

| 구성 요소 | 상태 |
|---|---|
| **3개 실행 엔진** | AST 인터프리터, MIR 인터프리터, LLVM 네이티브 AOT 컴파일러(`salus build`, 기본 `RLIMIT_CORE=0`·fail-closed `Phi::reveal` 감사 및 선택형 `--anti-attach` dump/attach 차단을 적용하는 `--release`); `salus test --engines=both`로 3-엔진 동작 일치(parity) 대조 |
| **테스트와 추적성** | `#[test]`, `#[test_only]`(`fn`/`struct`/`enum`/`type`/`const`/메서드; `--release` IR에서 제거), 요구사항 추적성(`salus trace`, `--impact`), 프로젝트 검증(`salus verify`), 패키지 잠금/벤더링(`salus pkg`) |
| **디버깅과 리플레이** | 다중 파일 MIR 소스 디버거(중단점, 조건식, 감시, 라이브 리로드), 스케줄 탐색, 암호화 실행 기록/재생 |
| **런타임 백엔드** | `libsalus_rt.a`(C++20 런타임 코어 `.cpp` 23개 + `monocypher.c` + 독립 C99 `*_shim.c` 5종)와 선택형 `kcenon` C++20/C++23 정적 링크 어댑터(**9개 저장소**, 9종 `runtime/abi/salus_rt_*.h`) |
| **VS Code 확장** | 진단, 실행/빌드, 테스트 탐색기, DAP 디버깅, 정의로 이동, 코드 포매팅, 스케줄 탐색, 실행 기록 재생(`VERSION` `0.3.0-alpha.1`과 정합된 `0.3.0` 사전 릴리스 — `darwin-arm64`·`linux-x64` VSIX 검증 완료) |

## 아직 없는 것

- **언어**:
  - **v1 이전 완료**: **P0**·**P1** 타입 및 소유권 정합성(FFI 너비 `usize`, 좁은 원시 타입 `i8`·`i16`·`char`, 무복사 `&[T]` / `&mut [T]` 슬라이스(slice), 순수 `.clone()` 기반 non-`Copy` `Phi<T>`·`PatientId` 소유권 정합성 구현 완료).
  - **v1 이후/보류**: `i128`, `u128`, `isize`, 구조체 내부 참조 저장, 비동기 `&mut self` 및 보관 가능한 borrowed Future, 일반 컴파일 타임 매크로.
- **제품용 의료 라이브러리**: 인증된 제품 수준 `med.hl7`, `med.fhir`, `med.pacs`, `med.workflow` API. 현재의 독립 shim과 `kcenon` 어댑터는 합성 데이터와 통합 검증을 위한 프로토타입 런타임 계층입니다.
- **규제 도구**: 공식 P5 규제 등급 `audit`/`evidence` 패키지 밸리데이션, 컴파일러 툴 적격성 평가, 외부 침투 테스트 및 규제 전문가 검토(프로토타입 `salus new`, `lsp`, `bindgen`, `lint`, `doc`, `sbom`, `provenance`, `verify-binary`, `seal`/`unseal`, `coverage-matrix`, `audit`/`evidence`, GitHub OIDC/Sigstore 릴리스 아티팩트 증명은 구현되어 있습니다).
- **플랫폼**: v0.x/v1 공식 지원 POSIX 타깃은 `x86_64-unknown-linux-gnu`(1차 CI·적격성 목표), `aarch64-unknown-linux-gnu`(Docker·릴리스 CI), `aarch64-apple-darwin`(같은 저장소 PR의 로컬 회귀 검사와 태그 릴리스 빌드)입니다. 네이티브 Windows 호스트·트리플(`*-windows-*`, MSVC, MinGW)은 [ADR-013](../adr/adr-013-posix-v1-platform-policy.ko.md)에 따라 공식 미지원이며 fail-closed 차단됩니다(`#89` 이연).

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

`develop` @ `fa01656a` / `main` @ `11cb1e0b` 기준 보수적 재평가(`#479`·`#480`)를 통해 이전 스냅샷의 과대평가(`4.9 / 5.0`, 런타임 `5.0 / 5.0`, 잔여 결함 `0건`, 출시 준비도 `1.5 / 5.0`)를 대체합니다. 현재 Salus는 **Pre-Alpha 연구용 프로토타입(`2.5 / 5.0`, TRL 3–4)**이자 **운영·임상 사용 불가(`0.8 / 5.0`)** 상태입니다.

| 평가 항목 | 점수 (5.0 만점) | 실측 근거 및 주요 개선 과제 |
|---|---:|---|
| **언어·타입·안전 코어** | **2.8 / 5.0** | `UCUM`(33종)·`Lps`/`Ras`·`Phi<T>`·exhaustive `match` 설계와 함께 `#481`–`#521`에서 `stdlib/salus/` 23/24종 `#![safety_class(B)]` 표기(`salus.net` Class A), `CL-13` 혼합 등급 린트, LSP/REPL 등급 검사 일치, `Phi.reveal` 공백 사유 차단(`CL-10` 한계 명시), 중첩 제네릭 파싱(`Phi<Vec<i32>>`), 구별되는 `*const T`/`*mut U` 원시 포인터, 완전한 `#[derive(Clone)]`, 구체·교차 파일 `impl` 및 타입 기반 연관 타입 해석, CFG NLL borrow·전달 `&mut`, 일반 `type` 별칭, `#[test_only]`, `i8`/`i16`/`u8`/`u16`/`u32`/`u64`/`usize` 비트 연산, UTF-8 스칼라 `char`, 무복사 `&[T]`/`&mut [T]` 슬라이스(slice) 및 non-`Copy` `Phi<T>`/`PatientId` 소유권과 순수 `.clone()`을 반영했습니다. |
| **네이티브 컴파일러·런타임 아키텍처** | **2.0 / 5.0** | `libsalus_rt.a`는 **C++20 `.cpp` 23개** + `monocypher.c` 조합이며 자동 링크 C99 `stdlib/salus/*_shim.c` 5종과 함께 동작합니다(순수 C99 아님). 후속 보완에서 언박싱 LLVM 구조체·열거형·배열, 스택리스 MIR 코루틴, `-O3` 릴리스 빌드가 반영되었으며, 최신 클린 트리 전체 TCB 스냅샷([quality-760534c.ko.md](../../review/quality/quality-760534c.ko.md))은 36개 스위트 + C99 shim 게이트 기준 전체 130개 TCB 파일(컴파일러·`libsalus_rt_cov.a` `RT_SOURCES` 23종 `83.23% / 64.39%` 포함 C++20 119개 + 실행 C99 shim 11개 `77.92% / 61.06%`; 누락 `.cpp`/`.c` 0건)에서 **줄 `83.30%`(`85735/102929`) · 분기 `66.97%`(`54970/82084`)**을 기록해 19개 파일별 커버리지 하한을 모두 통과했습니다(이전 스냅샷: [quality-8390517.ko.md](../../review/quality/quality-8390517.ko.md) `75.38% / 59.81%`, 126개 파일, [quality-d7163dc.ko.md](../../review/quality/quality-d7163dc.ko.md) `75.34% / 59.77%`, 126개 파일, 컴파일러 단독 [quality-bd0cb19.ko.md](../../review/quality/quality-bd0cb19.ko.md) `73.02% / 59.68%`, 79개 파일, [quality-9310a8e.ko.md](../../review/quality/quality-9310a8e.ko.md) `72.01% / 59.27%`, 78개 파일, [quality-c2097b6.ko.md](../../review/quality/quality-c2097b6.ko.md) `70.88% / 58.88%`, 79개 파일 및 [quality-d41e7d1.ko.md](../../review/quality/quality-d41e7d1.ko.md) 기본 `62.88% / 51.87%`, CLI 포함 `77.03% / 68.80%`, 75개 파일). |
| **표준 라이브러리·의료 도메인 깊이** | **2.2 / 5.0** | `stdlib/salus/` **24개 모듈**(`3-엔진` 16종 + `네이티브 FFI` 8종)이 **9개 C ABI 헤더**(`runtime/abi/salus_rt_*.h`) 뒤에서 동작하며, Stage A–C와 `#489`에서 `hospital_gateway`(TLS 1.3 mTLS·SQLite WAL·SHA-256 감사), 실 `.dcm` 비식별화, 스트리밍 MLLP, `Phi<str>` 접근자, R4 왕복·`salus.tui`(실행 가능 예제 85종 = `run` 58 + `network` 27)가 추가되었습니다. 정식 FHIR R5·공식 IG 검증·전체 PS3.6 생성 사전·제품용 `med.workflow` 조정 계층은 남아 있습니다. |
| **테스트·CI·퍼징 무결성** | **2.9 / 5.0** | Wave 5B(`#485`·`#486`), `#529`–`#531`, Phase 4(`#593`), `#631`–`#636`을 거쳐 순수 Python 모델 시뮬레이션 스위트를 폐기하고 제품 경계 검증(`tools/check_boundary.py`), CI(24개 워크플로), `tools/verify.py`, 전체 TCB·19개 파일별 커버리지 게이트(`줄 >= 78%`·`분기 >= 62%`), 선언적 변이 검증 주장 스위트(`63/78`종, `.sal` `267`건), 실제 libFuzzer 타깃을 정비했습니다. [quality-760534c.ko.md](../../review/quality/quality-760534c.ko.md) 기준 전체 문서 예제 `276`건 중 `239`건 통과·`17`건 기대 진단 일치·`13`건 차단·`0`건 진단 불일치·`7`건 유보(안내서 `52/52` 통과), 수용 시나리오 `240/240` 통과(64개 구절 중 62개 통과, `23/23` P0 위해요인 기준 시나리오 없는 통제 0건)를 기록했습니다. |
| **개발 도구·크로스 플랫폼** | **2.0 / 5.0** -> **개선 반영 (`#484`, `#490`, `#522`)** | `#484`에서 `format.cpp` 시프트·비트 연산 구문 파손 수정, 네이티브 LSP(`. ` 자동 완성·시그니처 도움말) 고도화, VS Code 현대적 기본값을 반영했고, `#490`에서 POSIX 전용 v1 정책(`ADR-013` 및 Windows fail-closed 차단), macOS arm64 회귀·C99 shim 새니타이저 CI 구축, 루트 `VERSION`(`0.3.0-alpha.1`) 및 호환성 정책 수립을 완료했으며, `#522`에서 `.vscode/launch.json`·DAP·LSP `.salproj`·영/한 i18n 정합성을 보완했습니다. |
| **임상·규제 준비도** | **0.8 / 5.0** | 78개 Claim 중 **0건 `설계만`**(PHI/Secret 항목 8/8 `시험함`, `증거 확보` 19건, `시험함` 59건), G0 규격 검토는 **12~39쪽 미리보기 PDF** 기반([g0-standards.ko.md](../prereg/g0-standards.ko.md))이며, `#482`에서 Python XOR(`PT-F15`) 폐기·OWASP Argon2id 업그레이드(`PT-F16`)·SBOM(`CycloneDX`/`SPDX`) 및 `salus audit` `LiveIo` 권한 추출을 반영했으나 **외부 독립 검토자 0명**, 비임상 `v0.3.0-alpha.1` 알파 태그 단계, bus factor = 1입니다(`#32`). |
| **종합 평가** | **PoC 2.5 / 운영 0.8 (Pre-Alpha -> Alpha 개선 `#480`–`#593` 반영)** | [로드맵 #479](https://github.com/kcenon/salus-lang/issues/479) Wave `0`–`5B`, [로드맵 #516](https://github.com/kcenon/salus-lang/issues/516) Phase A–C(`#517`–`#526`), [로드맵 #585](https://github.com/kcenon/salus-lang/issues/585) Phase 1–4(`#586`–`#593`, `#598`, `#606`–`#611`)가 반영된 **`v0.3.0-alpha.1` 사전 릴리스 연구용 프로토타입(TRL 3–4)**입니다. 외부 인적 검토(`#32`) 완료 전까지 **임상 및 실제 환자 데이터에는 사용할 수 없습니다.** |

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
