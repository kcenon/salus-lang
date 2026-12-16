# 현재 상태

> **언어**: [English](status.md) | **한국어**

이 문서는 **현재 시제품에서 동작하는 기능과 v1을 위해 남은 계획**을 한눈에 정리한다. 공식 검증 게이트 기준, 세부 검증 근거, 의사결정 기록은 [로드맵](../08-roadmap.ko.md)이 기준이며, 이 요약과 차이가 있으면 로드맵을 따른다.

## 한 줄 요약

Salus는 **언어 설계 초안(v0.1.6)과 실행 가능한 3-엔진 시제품** 단계다. 시제품으로 프로그램을 작성·검사·실행·디버깅·빌드할 수 있지만 v1 제품은 아니며 **의료기기 소프트웨어와 실제 환자 데이터에는 사용할 수 없다.**

- **공식 단계**: 트랙 L(언어) **P0** 및 **P1a(타입과 단순 대여)** 완료(2026-12-15 `kcenon` P1a 종료 승인, 결정 #20); P1b 착수 전 G1 검증 게이트 판정 대기 중.
- **통과한 관문**: **G0(착수)** 하나다. P1a 종료가 승인되어 **G1** 검증 게이트 판정(`#17`·`#36`·`#101`)을 앞두고 있으며 G1 이후 검증 게이트는 아직 통과 기록이 없다.
- **보장 명세표(Claim Ledger)**: 78개 항목(`spec/claims.ko.md`) 중 **23건이 시제품 범위에서 `Evidenced`로 승격**(단위 차원, 미사용 `Result`/퓨처, 좌표계, 완전 매칭(`match`), 이동·대여, 수치 변환, 계약, 모듈 경계, `Send`/`Sync`, 범위 역직렬화, 재현 빌드 등)되었으며 나머지 55건은 제품·임상 단계 대기 설계 항목이다. [시험한 주장](../prereg/claims-p1a-tested.ko.md)
- **외부/임상 검토**: 실제 참가자 실험과 의료·규제 전문가 검토는 0건이다. 현재 근거는 모두 자동 검증과 기술 리허설이다.

## 최근에 달라진 것

초기 P1a 시제품 기준선 이후 추가·강화된 주요 영역은 다음과 같다.

| 영역 | 시제품 구현 내용 | 안내 문서 |
|---|---|---|
| **언어와 타입** | 다중 파라미터 제네릭(`struct`/`enum`/`fn`, 교차 모듈 제네릭 호출), 제네릭 소멸자 및 `impl<T>`, 연관 타입(`type Item;`, `Self::Item`, `T::Item`)과 정의부 제약 검사를 갖춘 `concept`, 2차 대여 검사기(일반 `&mut T` 매개변수, NLL 기반 지역 `&T`/`&mut T`, 분리 필드 대여, 지역 `var` 구조체 필드 대입, 고정 배열 `[T; N]` 및 `&mut` Vec 첨자 대입, 댕글링 방지 `&T` 참조 반환), `#![safety_class(A\|B\|C)]` 정적 프로파일(`#[init]`, `#[bounded(N)]`, `#[req]`), 순수 `Phi::map`, `Option`/`Result`/`Vec` 콤비네이터(`map`, `filter`, `and_then`, `map_err`, `unwrap_or`, `is_some`/`is_ok`, `is_empty`, `pop`, `clear`, `fold`, `any`, `all`), `Quantity` 단위 다형성, 의미 단위(`Gy`/`Sv`, `Bq`/`Hz`, `HU`), `T::from_str`(정수·`f32` 범위), `Send`/`Sync` 검사 | [언어 둘러보기](language.ko.md) · [안전 타입](safety.ko.md) |
| **표준 라이브러리** | `stdlib/salus/` 23개 모듈: 순수 Salus 3-엔진 코어(`collections`, `strings`, `math`, `datetime`, `codec`, `json`, `path`, `cli`), 의료 도메인 시제품(`hl7`, `fhir`, `workflow`, RAII `dicom`), 런타임 연동 시스템(`env`, `fs`, `net`, `crypto`, `tls`, `http`, `framing`, `db`, `pool`, `audit`, `log`) | [표준 라이브러리](stdlib.ko.md) |
| **동시성과 복구** | `for await`, `async move`, `Arc<T>`, 3-엔진 `task::supervise` 재시작 예산, 우선순위 네이티브 CPU 워커 풀(`--job-worker-order`), 결정론적 스케줄 탐색 | [동시성](concurrency.ko.md) |
| **툴체인과 패키징** | `salus build --release`(PIE, stack-protector, 심볼 제거, 트레이스 훅 차단, C 심 하드닝), `salus pkg`(`salus.lock`, 벤더링), 다중 파일 MIR 디버거, 라이브 핫 리로드, 암호화 실행 기록/재생 | [도구 사용](tools.ko.md) · [CLI 사용법](../usage.ko.md) |
| **독립 런타임 심** | 평탄한 C ABI(`runtime/abi/salus_rt_*.h`) 아래 C99 심(`stdlib/salus/*_shim.c`): OpenSSL 3 TLS/HTTPS, SQLite3 WAL·내구 트랜잭션, DICOM Part 10 코덱·화이트리스트 PS3.15 비식별화, HL7 v2/MLLP 검증, 프레이밍, 분리 감사·로그 — ASan/UBSan 검증 완료 | [kcenon 런타임 ABI](../runtime/kcenon-runtime-abi.ko.md) |
| **kcenon 생태계 어댑터** | `thread`, `container`, `database`, `network`, `logger`, `monitoring`, `pacs`, `pacs_bridge`를 정적 링크하는 선택형 C++20 어댑터(`runtime/adapters/kcenon_*.cpp`, `tools/kcenon_deps.py`) — Linux x86-64·macOS arm64 실링크 CI 검증 완료 | [kcenon 런타임 ABI](../runtime/kcenon-runtime-abi.ko.md) |
| **예제와 TUI** | 다중 모듈 의료 `.salproj` 프로젝트 10종, 아키텍처 원형 6종, Tier-0 결정론적 TUI 앱 3종(ADR-011), DICOM 루프백 Q/R, DICOM/FHIR/3D 수용 예제 7종 | [예제 모음](../../examples/README.ko.md) · [TUI 아키텍처](../tui-architecture.ko.md) |

## 지금 동작하는 기능

### 언어

| 영역 | 구현 범위 |
|---|---|
| **기초** | 모듈, 함수, `let`/`var`, `i32`/`i64`/`u8`/`u16`/`u32`/`f32`/`f64`/`bool`/`str`/`String`, `if`/`return` 식, `while`/`for`/`loop`, `const`·`constexpr fn`, 정수 오버플로 검사 및 단위 수량 유한성 검사 |
| **데이터와 제네릭** | 구조체(`&self`, `&mut self`, `self`, `~T()` 소멸자), 다중 파라미터 제네릭 구조체·열거형·함수, 제네릭 구조체 소멸자, 제네릭 `impl<T>`, 연관 타입과 정의부 검사를 갖춘 `concept`, `#[derive(Clone)]`, 배열(`[T; N]` 첨자 대입 포함), 튜플, `Vec<T>`(`map`/`filter`/`retain`), `Bytes` |
| **패턴** | 완전 매칭(`match`)(리터럴, 범위, 문자열, 제네릭·일반 열거형, `\|`, 가드, 대여 스칼라 역참조), `if let`, `while let`, `let ... else` |
| **안전 타입** | UCUM 단위 수량(표준 단위 20종, 지수, `mcg` 별칭, `cc` 금지, `Quantity` 다형성, 의미 단위 `Gy`/`Sv`/`Bq`/`Hz`/`HU`), `Duration`, 명목 범위 타입(정수·`f32`) + `T::from_str`, `Code<Loinc\|Snomed\|Kcd<8\|9>>`, `Point3<Lps\|Ras>`, `Phi<T>`(순수 `Phi::map` + 감사 `reveal`), `#![safety_class(A\|B\|C)]` 정적 프로파일 |
| **소유권과 오류** | 이동 검사, 결정론적 해제 순서(정상 반환·패닉), NLL 기반 지역 `&T`/`&mut T`, 호출 지점 별칭 검사를 포함한 일반 `&mut T` 매개변수, 분리 필드 대여, 댕글링 차단 `&T` 참조 반환, `Result<T, E>` + `?` + `.map()`, `Option<T>` / `T?` + `.map()`, `pre`/`post`/`assert` 계약 |
| **동시성** | `async`/`.await`, `for await`, `async move`, `Arc<T>`, `AtomicI32`, 태스크 스코프, `Channel<i32>`, 우선순위 CPU 잡, 가상 시계·타임아웃, `task::supervise`, `Send`/`Sync` 검사 |

### 도구와 런타임

| 구성 요소 | 상태 |
|---|---|
| **3개 실행기** | AST 인터프리터, MIR 인터프리터, LLVM 네이티브 AOT 컴파일러(`salus build`, `--release`); `salus test --engines=both`로 3-엔진 동치 대조 |
| **테스트와 추적성** | `#[test]`, 요구사항 추적성(`salus trace`, `--impact`), 프로젝트 검증(`salus verify`), 패키지 잠금/벤더링(`salus pkg`) |
| **디버깅과 리플레이** | 다중 파일 MIR 소스 디버거(중단점, 조건식, 감시, 라이브 리로드), 스케줄 탐색, 암호화 실행 기록/재생 |
| **런타임 백엔드** | 독립 C99 심(외부 C++ 의존성 없음, ASan/UBSan 검증)과 선택형 `kcenon` C++20 정적 링크 어댑터(`runtime/abi/salus_rt_*.h`) |
| **VS Code 확장** | 진단, 실행/빌드, 테스트 탐색기, DAP 디버깅, 정의로 이동, 서식 지정, 스케줄 탐색, 실행 기록 재생(소스 0.39.0 / 설치본 검수 0.33.0) |

## 아직 없는 것

- **언어**: 구조체 내부 참조 저장, 비동기 `&mut self` 및 보관 가능한 대여 퓨처, 일반 컴파일 타임 매크로.
- **제품용 의료 라이브러리**: 인증된 제품 수준 `med.hl7`, `med.fhir`, `med.pacs`, `med.workflow` API. 현재의 독립 심과 `kcenon` 어댑터는 합성 데이터와 통합 검증을 위한 시제품 런타임 계층이다.
- **규제 도구**: 공식 P5 규제 등급 `audit`/`evidence` 패키지 밸리데이션, 컴파일러 툴 적격성 평가, 외부 침투 시험 및 규제 전문가 검토(시제품 `salus new`, `lsp`, `bindgen`, `lint`, `doc`, `sbom`, `provenance`, `verify-binary`, `seal`/`unseal`, `coverage-matrix`, `audit`/`evidence`, ECDSA P-256 릴리스 서명은 구현됨).
- **플랫폼**: 공식 v1 목표는 Linux x86-64이며 macOS arm64는 검증된 개발 환경, Windows는 미검증 상태다.

## 로드맵

```text
[G0 통과] ─┬─ 트랙 L: P0(완료) → P1a(완료) → [G1(대기)] → P1b → P2 → [G2] → P3(MVP) → [G3] → P3b → [G3b] → P5 → [G4] → v1
           └─ 트랙 M: M1 → M2·M3 → M4 …   (어느 언어에서나 쓸 의료 검증 자산)
```

| 단계 | 목표 | 상태 |
|---|---|---|
| **P0** 문법 실험 | 문법 확정, 문서 예제 파싱, AST 인터프리터 | 완료 |
| **P1a** 타입과 단순 대여 | 타입, 단위, 1차 대여 검사, MIR 인터프리터 | **완료** (2026-12-15 `kcenon` 종료 승인, `develop` @ `fbf59ad`) |
| **G1** 투자 결정 | 잔여 일정, 대안 비교, 제품 개발 절차 평가 | **다음 검증 게이트 — 소유자 판정 대기** (P1a 종료 승인 완료; 2026-12-06 결정으로 참가자 실험은 검증 게이트 조건에서 제외) |
| **P1b / P2** 디버거·네이티브 | REPL, DAP, 기록/재생, LLVM 백엔드, 하드닝 | 시제품 선행 구현 존재; 공식 단계 검증 게이트는 G1 이후 |
| **P3 / P3b** 의료 MVP·게이트웨이 | `std.net`, HL7 v2/MLLP, FHIR R4, DICOM SCP, 영상 게이트웨이, 2차 대여 검사 | 시제품 심·kcenon 어댑터 존재; 공식 제품 단계는 G2 이후 |
| **P5** 규제 도구 | 안전 등급 프로파일(A/B), 추적성, SBOM, 증거 패키지 | 예정 |
| **v1** | Class A/B 의료 소프트웨어용 툴체인(연동 엔진, PACS 게이트웨이) | P0~P3b 및 P5 완료 필요 |
| **v1 이후** | PACS 조회/전송·DICOMweb(P4), 3D 렌더링, GUI 기반, `import cpp`, Class C | 장기 로드맵(일정 미정) |

## 알려진 이상 항목과 품질 지표

미결 및 수정 확인 대기 이상 항목은 [이상 목록](../anomalies.ko.md)(`ANO-001`~`ANO-012`)에서 관리하며, 컴파일러 커버리지·변이 시험·수용 시나리오 지표는 [컴파일러 품질 지표](../prereg/toolchain-quality.ko.md)와 [P1a 종료 근거](../prereg/p1a-exit-evidence.ko.md)에 기록되어 있다.

## 보수적 품질 평가

시제품 성숙도를 과대평가하지 않기 위해 Salus는 보수적 기준의 외부 읽기 전용 교차 감사를 주기적으로 수행한다(런타임·툴체인 기준 `fb9aa79` v14 무조건 승인; Track O12–O15 반영 후 언어 코어 + 표준 라이브러리 `claude-opus-5-5` 12차 재감사 `f9d14a0`):

| 평가 항목 | 점수 (5.0 만점) | 근거 및 잔여 과제 |
|---|---|---|
| **언어 코어 성숙도** | **4.9 / 5.0** | `f9d14a0` 기준 `claude-opus-5-5` 12차 재감사에서 2회 연속(#11 `3cc0651`, #12 `f9d14a0`) **Critical 0 / High 0 / Medium 0 / Low 0** 확인. Track O12–O14에서 `concept` 정의부 스코프 처리, 제네릭 함수·메서드 불투명 concept-witness 검증, 제네릭 `impl<T>` 시그니처 검증, 독립 불투명 `Quantity` 차원, FFI `str` UTF-8 경계 불변식을 모두 해소했으며, 0.1점 보류는 읽기 전용 정적 감사 범위 한계에만 기인함. |
| **표준 라이브러리 성숙도** | **4.9 / 5.0** | `f9d14a0` 기준 `claude-opus-5-5` 12차 재감사에서 **Critical 0 / High 0 / Medium 0** 확인(8~11차 재감사 지적 전수 PASS: TLS/HTTP 논블로킹 CL-09 단일 단조 데드라인, 스트림별 직렬화, 감사·로그·DB/WAL/SHM 파일 `0600` 권한, UTF-8 스트리밍 carry 보존, 양 백엔드 SQLite WAL/`synchronous` 검증 및 스키마 통일, `tls_listen` IPv6·`-3` 오류 코드 파리티, 공유 핸들 용량 매크로 통일) 후, Track O16에서 남은 Low 2건 — IPv6 리터럴 `Host: [::1]:port` 대괄호 및 IP 리터럴 SNI 생략(N12-L1), SQLite `journal_state` 엄격 정수 저장 클래스 정규화(N12-L2) — 을 독립 C99 심과 `kcenon` C++20 어댑터 양쪽에서 전수 해소함(잔여 결함 0건; 0.1점 보류는 정적 감사 범위 한계에만 기인함). |
| **독립 C99 백엔드 + 컴파일러 시제품** | **5.0 / 5.0** | 3-엔진 동치(AST/MIR/LLVM), CMake 프리셋(`compiler/prototype/CMakePresets.json`), 12종 libFuzzer 하네스 + 야간 퍼징(`fuzz-nightly.yml`), TSan/MSan CI, 3종 차등 파리티 오라클, LLVM 커버리지 + `tools/quality.py --gate`, 이상치 12건(`ANO-001`–`ANO-012`) 전수 공식 종결(잔여 결함 0건). |
| **`kcenon` C++20 실링크 백엔드** | **5.0 / 5.0** | Linux x86-64·macOS arm64 CI(ASan/UBSan + TSan + Valgrind/ASan soak), 6개 어댑터 전수 `kcenon-fuzz-nightly.yml` 배선(Linux 5종 libFuzzer + macOS `network` ASan/UBSan 퍼징), `GenSlotTable` 100만 회 동시 ABA 스트레스, C99↔`kcenon` 크로스 백엔드 파리티 CI, 빌드 스탬프 v2(`salus.build_stamp.v2`) 및 실패 시 정리, `inputs.ref` 검증, `commit_sha` + `tree_sha`/`tree_sha256` 이중 락파일 검증 완료(잔여 결함 0건). |
| **시제품 범위 종합 품질** | **4.9 / 5.0** | 인프라·런타임 기준(`fb9aa79`) 5.0/5.0 검증 완료(이중 빌드 바이트 동일 재현 빌드 CI, ECDSA P-256 릴리스 서명·CycloneDX 1.5 SBOM·provenance, 멀티 컴파일러·Python CI 매트릭스, 100% 40-hex SHA 액션 핀, lint/typecheck 게이트); `claude-opus-5-5` 12차 재감사(`f9d14a0`) 및 Track O16 반영 기준 언어 코어 4.9/5.0(결함 0건), 표준 라이브러리 4.9/5.0(0C/0H/0M/0L). |
| **실제 의료기기 출시 준비도** | **1.5 / 5.0** | 별도 임상·규제 축: 공식 단계는 트랙 L **P1a**(`G0`만 통과)이며 인증된 제품용 `med.*` 라이브러리, 전체 P5 규제 수명주기 산출물, 컴파일러 툴 적격성 평가, 외부 임상·규제 전문가 검토가 미완료 상태. **임상·실환자 데이터 사용 불가.** |

## Salus를 시험해 볼 때 권장 사항

- 학습, 평가, 프로토타이핑 용도로 **합성 데이터만** 사용한다.
- 중요한 동작은 `salus test --engines=both`로 3개 실행기 동치를 확인한다.
- 문서의 `[CL-XX]` 태그는 제품 목표 보장이므로 현재 달성 여부는 [보장 명세표(Claim Ledger)](../../spec/claims.ko.md)에서 확인한다.

## 더 읽을거리

| 알고 싶은 내용 | 문서 |
|---|---|
| 세부 로드맵, 검증 게이트 기준, 인계 기록 | [08-roadmap.ko.md](../08-roadmap.ko.md) |
| 보장 조건, 한계, 검증 상태 | [spec/claims.ko.md](../../spec/claims.ko.md) |
| 보수적 재검토 및 의사결정 | [09-conservative-review.ko.md](../09-conservative-review.ko.md) |
| 독립 심 대 kcenon 런타임 아키텍처 | [kcenon-runtime-abi.ko.md](../runtime/kcenon-runtime-abi.ko.md) |
| 표준 라이브러리 목록 (`stdlib/salus/`) | [stdlib.ko.md](stdlib.ko.md) |
| 자주 묻는 질문과 용어 정의 | [자주 묻는 질문](faq.ko.md) · [용어집](glossary.ko.md) |
