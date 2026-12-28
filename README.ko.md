<p align="center"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/images/brand/salus-logo-dark.svg"><source media="(prefers-color-scheme: light)" srcset="docs/images/brand/salus-logo-light.svg"><img alt="Salus — 안전 우선 시스템 프로그래밍 언어" src="docs/images/brand/salus-logo-light.svg" width="380"></picture></p>

# Salus 언어 설계와 프로토타입
> **언어**: [English](README.md) | **한국어**

> **Salus**(라틴어): *건강*이자 *안전*. 설계 모토: **Primum non nocere**(먼저, 해를 끼치지 말라).

Salus는 의료 시스템(Network, PACS, 3D View Rendering, HL7)을 1차 대상으로 삼는 **안전 우선 시스템 프로그래밍 언어**입니다.

> **현재 상태**: Pre-Alpha 연구용 프로토타입(`v0.3.0-alpha.1`, 트랙 L **P3**, **G0–G2** 단독 유지보수자 자체 검증 — 독립 인적 검토자 0명, **G3–G4** 대기, 보수적 감사 `#479`, `#32` 미결) 단계입니다. 합성 데이터를 활용한 학습·평가·프로토타이핑 용도이며 **의료기기 소프트웨어·실제 운영·실제 환자 데이터에는 사용할 수 없습니다**. [현재 상태](#4-현재-상태) · [로드맵](docs/08-roadmap.ko.md) · [버전 정책](docs/versioning-policy.ko.md) · [변경 이력](CHANGELOG.md) · [POSIX 플랫폼 정책 (ADR-013)](docs/adr/adr-013-posix-v1-platform-policy.ko.md)

[시스템 아키텍처](docs/architecture.ko.md) · [문서 허브](docs/README.ko.md) · [사용자 안내서](docs/guide/README.ko.md) · [현재 상태](docs/guide/status.ko.md) · [빠른 시작](#프로토타입-실행하기) · [예제 모음](examples/README.ko.md) · [CLI 사용법](docs/usage.ko.md) · [VS Code](editors/vscode/README.ko.md)

- **실행 모델**: C++ 값 의미론과 결정론적 RAII 수명(`~T()`)을 따르며, AST·MIR·LLVM 네이티브 전반에서 정상 종료와 패닉 시의 해제 순서를 검증합니다. Zero-cost 추상화와 `concept`을 핵심 목표로 합니다.
- **문법 설계**: C++ 개발자에게 친숙한 `이름: 타입` 선언 표기, 함수 경계의 명시적 타입, 지역 변수 타입 추론, 범위 기반 `for`, 명시적 `.await`, 호출부 작업 우선순위 지정을 지원합니다. [문법 기준](docs/02-syntax.ko.md#c-개발자에게-익숙한-문법인가)
- **AI 협업 친화성**: 파일 첫 줄의 `module 이름;` 선언으로 모듈 경계를 명확히 구분하여, AI가 작성한 함수도 `salus check`와 `salus test --engines=both`로 즉시 검증할 수 있습니다. [AI 코드 작성 안내](docs/usage.ko.md#ai에-salus-함수-작성을-맡기기)
- **안전성 모델**: 단일 소유권·NLL(Non-Lexical Lifetimes) 기반 borrow·`Result`·감사 가능한 `unsafe`/FFI 경계를 통해 safe 코드에서 정의되지 않은 동작(UB)을 제거하며 [CL-05] [CL-25], 물리 단위·좌표계·값 범위·의료 코드·`Phi<T>`를 컴파일 타임에 검증합니다.
- **개발 워크플로**: AST·MIR VM에서 DAP(Debug Adapter Protocol) 중단점 디버깅, 결정론적 태스크 스케줄 탐색, 암호화된 `.salrec` 리플레이를 통해 실행 흐름을 추적합니다.
- **배포 설계**: 네이티브 릴리스 바이너리의 IR 생성 단계에서 언어 차원의 디버그·트레이스 훅(hook)을 아예 생성하지 않으며 [CL-01], `--release` 보안 강화(hardening), `task::supervise`, `dev::` 경계 분리, 물리량 의미 단위를 지원합니다.

Salus의 개발 절차는 마츠모토 유키히로의 『まつもとゆきひろ 言語のしくみ』(日経BP, 2016) 구성을 참고하여 다음 네 단계로 진행합니다.

1. 언어 컨셉과 안전성 목표를 정의합니다.
2. 문법과 타입 시스템을 설계합니다.
3. 컴파일러(AST 인터프리터, MIR VM/디버거, LLVM 네이티브 백엔드)를 구현합니다.
4. 표준·의료·생태계 런타임 라이브러리로 확장합니다.

## 1. 요구사항과 설계 대응
아래 표는 Salus가 최종 제품 단계에서 도달하려는 목표입니다. 현재 실행 가능한 명령과 검증 수준은 [현재 상태](#4-현재-상태), [툴체인](#5-툴체인), [Claim Ledger](spec/claims.ko.md)에서 확인할 수 있습니다.

| 요구사항 | Salus의 답 | 문서 |
|---|---|---|
| 인터프리터 구동, 실시간 디버깅·트래킹 | 정적 검사를 통과한 **MIR(중간 표현)을 직접 실행**합니다. 중단점·스텝 디버깅, 소유권·PHI 흐름 추적, HL7/DICOM 프로토콜 디코딩 트레이스, DAP 연동을 제공합니다. 시간 여행 디버깅(time-travel debugging)과 PHI 동적 추적은 장기 로드맵의 정밀 모드 기능입니다 | [04](docs/04-dual-execution.ko.md) |
| 최종 컴파일 후 구동, 디버깅·트래킹 불가 | 동일한 MIR을 LLVM을 통해 기계어로 변환(lowering)합니다. 디버그 정보와 트레이스 훅은 **단순히 비활성화하는 것이 아니라 아예 생성하지 않습니다**(언어 차원의 보장) [CL-01]. 심볼 제거와 보안 강화(hardening)는 기본값이며, 디버거 부착 차단과 자가 무결성 검증은 위험 분석을 거쳐 활성화하는 선택 사항입니다. 다만 관리자 권한과 외부 분석 도구가 있으면 기계어 수준까지 관찰할 수 있다는 한계는 남습니다 | [04](docs/04-dual-execution.ko.md) |
| Modern C++ 기반 | `module`/`import`/`export`, 구조체 내부 메서드, `~T()` 소멸자(RAII), `concept`, `constexpr`, C++26 스타일의 `pre`/`post` 계약, 컴파일 타임 제네릭 특수화(monomorphization), C ABI 상호운용을 지원합니다(C++ 헤더 직접 상호운용은 장기 로드맵). 선언 문법은 Carbon·Cpp2와 마찬가지로 `이름: 타입` 표기를 사용합니다 | [02](docs/02-syntax.ko.md) |
| Rust 수준의 보안·안전성 강화 | 소유권·borrow(`&`/`&mut`), null 배제(`T?`), 예외 배제(`Result` + `?`), exhaustive `match` [CL-19], `unsafe` 격리, 데이터 경쟁 차단 [CL-07]을 적용합니다. 정수 오버플로 검사는 **릴리스 빌드에서도 유지**합니다 [CL-06] | [03](docs/03-safety.ko.md) |
| 의료: Network | TLS 1.3 우선(검증된 구현체를 사용하여 TLS 1.2 허용), 연결·쓰기·읽기 작업의 타임아웃 필수 지정(장시간 유휴 연결은 별도 규칙 적용) [CL-09], mTLS 노드 인증, MLLP·DICOM UL·HTTP 프레이밍을 내장합니다 | [05](docs/05-network-hl7.ko.md) |
| 의료: HL7 | v2.x 파서(식별·오더 필드는 엄격하게 검사 [CL-21])·버전별 타입 세그먼트·MLLP·ACK(AE/AR 구분), FHIR R4/R5 타입 리소스(`modifierExtension` 확인 [CL-22])·REST·SMART on FHIR을 다룹니다. v1 범위는 HL7 v2(ADT·ORM) 및 FHIR R4 클라이언트까지이며 FHIR R5와 CDA는 v1 이후 범위입니다 | [05](docs/05-network-hl7.ko.md) |
| 의료: PACS | 컴파일 타임 DICOM 사전(대부분의 태그가 반환 타입을 결정하며 다중 VR·사설 태그는 별도 처리), DIMSE SCU/SCP, DICOMweb, PS3.15 비식별화(가명화·익명화 구분), 한글 문자셋(`ISO 2022 IR 149`, `ISO_IR 192`)을 지원합니다. v1은 영상 게이트웨이의 수신(C-ECHO·C-STORE SCP)까지이며, 조회·전송(SCU), 미니 PACS(색인·C-FIND SCP), DICOMweb, 비식별화는 v1 이후(P4) 단계입니다 | [06](docs/06-pacs-3d.ko.md) |
| 의료: 3D View Rendering | **장기 로드맵**([08](docs/08-roadmap.ko.md) §8.13) 범위입니다. 좌표계 타입(Voxel/LPS/RAS), 볼륨 정합성 검증, MPR·MIP·볼륨 레이캐스팅을 단일 WebGPU API로 통합하는 설계입니다(데스크톱은 검증된 WebGPU 구현체 위에서, 웹은 WebAssembly로 실행). 좌표계 타입 자체는 DICOM 코어와 함께 v1에 포함됩니다 | [06](docs/06-pacs-3d.ko.md) |
| (요구사항 밖) GUI | v1 제품의 화면 UI는 Salus 외부(웹 UI 또는 기존 GUI 툴킷)에서 구축합니다. Salus는 화면과 맞닿는 경계 API—운영자 API(PHI 표시 정책, 인증·세션, 자동 잠금), 단위 표시·입력 정책, 기술 경보—를 담당합니다. 자체 GUI 기반(창 관리, 입력, 접근성)은 장기 로드맵 범위입니다 | [08](docs/08-roadmap.ko.md) §8.14 |

## 2. 맛보기
아래 영상 게이트웨이 코드와 `--trace`·`build --release` 명령은 제품용 컴파일러의 목표 설계 예시입니다. 현재 프로토타입에서 바로 실행할 수 있는 예제와 출력은 [5절](#프로토타입-실행하기)에서 확인할 수 있습니다.

```salus
// doc: requires borrowck-2
module radiology.gateway;

import std.env;
import std.net.Tls;
import med.pacs.{Scp, sop};
import med.pacs.store.Quarantine;
import med.audit.Event;
import med.workflow.{WorkflowDb, MatchKeys};

// CT/MR 영상을 받아 두고, 오더와 대조해 보관한 뒤, 검사 단위로 모아 FHIR 서버에 ImagingStudy로 등록한다.
// 대조, 격리, 보관, 등록은 작업 저널이 단계마다 커밋하며 진행한다. 전체 예제는 examples/radiology_gateway.sal에 있다.
export async fn main() -> Result<void> {
    let quarantine = Quarantine::open(env::get("QUARANTINE_DIR")?)?;   // 본 보관소와 분리한 저장소. 보관할 때까지(격리되면 조정이 끝날 때까지) 원본을 둔다
    let journal    = WorkflowDb::open(env::get("WORKFLOW_DB")?)?;      // 작업 저널. 재시작하면 끝나지 않은 작업부터 이어 간다

    Scp::bind("0.0.0.0:11112", ae: "SALUS_GW", tls: Tls::from_env()?)?
        .accept([sop::CT_IMAGE_STORAGE, sop::MR_IMAGE_STORAGE])
        .on_store(async |req| {                          // 요청마다 태스크 하나. 지역 값을 대여하므로 서버와 같은 스레드에서 병행으로 돈다 [CL-15] // expect-error: E_BORROW
            let (inst, _issues) = req.dataset().parse_lenient()?;   // 파싱할 수 없는 데이터만 거부한다
            let stored = quarantine.put(&inst).await?;   // 원본부터 쓴다. fsync까지 하고, 같은 인스턴스를 다시 받아도 한 번만 남는다
            let keys = MatchKeys::of(&inst);             // 대조 키(검사 번호, 환자 식별자). 실패하지 않고, 형식이 틀린 값은 격리 사유가 된다
            // 작업과 수신 감사를 한 트랜잭션으로 커밋한다. 이 뒤에 멈춰도 재시작하면 이어진다 [CL-29]
            journal.receive(&stored, keys, audit: Event::InstanceReceived { instance: stored.key(), source: req.calling_ae() }).await?;
            Ok(())
            // Ok이면 Success(0000)로 응답한다. 대조와 등록은 별도 태스크가 작업 저널에서 이어 간다.
            // Err이면 오류 종류에 맞는 DIMSE 실패 상태로 그 요청에만 응답한다.
        })
        .serve()
        .await
}
```

```text
$ salus run   gateway.sal --trace=net,phi      # 인터프리터: 실시간 추적, 중단점 사용 가능
$ salus test  --engines=both                   # AST·MIR·네이티브 실행 결과 대조
$ salus build --release
```

릴리스 설계에서는 네이티브 바이너리에 서명하고 언어 차원의 디버깅·트레이스 기능을 제거합니다. 제품이 활성화하는 봉인 진단 로그(sealed diagnostics)와 입력 캡처에는 Claim Ledger의 예외 조건이 적용됩니다 [CL-01].

![Salus 언어 및 의료 시스템 전체 스택](docs/images/diagrams/system-overview-layers.ko.svg)

> 심층 안내: [시스템 아키텍처 가이드](docs/architecture.ko.md) · [문서 허브](docs/README.ko.md)

| 툴체인 계층 | 주요 명령 · 구성 요소 | 아키텍처 역할 |
|---|---|---|
| **정적 검증 계층** | `salus check`, `salus fmt`, `salus lsp`, `salus trace` | 소유권·NLL borrow, UCUM 단위, `Point3<Lps/Ras>`, `Phi<T>`, 요구사항·`[CL-*]` 추적 검증 |
| **3-엔진 실행 구조** | `salus run` (MIR VM), `--engine ast` (AST), `salus build` (LLVM) | 빠른 편집·DAP 디버깅/리플레이·보안 강화 AOT 빌드 전반에서 동일한 정적·런타임 의미론 보장 |
| **런타임 경계** | `stdlib/salus/` (24개 모듈), `libsalus_rt.a` (`*_shim.c` / `kcenon`) | 예외 없는 flat C ABI(`9`종 헤더)를 통한 TLS/HTTPS, SQLite WAL, DICOM Part 10, HL7 v2/MLLP, 감사 로그, 암호 연산 |

## 3. 언어 차원의 의료 안전장치 5가지

| 안전장치 | 컴파일 타임 규칙 및 진단 | 프로토타입 및 v1 지원 범위 |
|---|---|---|
| **1. UCUM 단위 타입** | `5.0[mg]`, `f64[mL/h]`; 차원 불일치 연산·대입 시 컴파일 오류 [CL-03], 컴파일 이후 단위 메타데이터 소거 [CL-17] | 임상·표준 단위 31종, 닫힌 별칭(`mcg`/`mmHg`/`[hnsf'U]`), ISMP 금지 약어 가드(`cc`/`CC`/`U`/`u`/`IU`/`Iu`/`iu`), 의미 단위 `Gy`/`Sv`/`Bq`/`Hz`/`HU` |
| **2. PHI 보호 타입** | `Phi<T>`를 평문 출력·로그·송신 시 컴파일 오류 [CL-04]; `reveal` 호출 시 감사 로그 자동 기록 [CL-10] | 실수에 의한 평문 노출 차단(악의적 유출 제외), 순수 `Phi::map` 래퍼 보존 |
| **3. 환자 좌표계 타입** | `Point3<Lps>`와 `Point3<Ras>` 혼용 시 컴파일 오류 [CL-11]로 해부학적 좌우 반전 사고 방지 | 좌표계 경계에서 명시적 `Affine::<Ras, Lps>` 변환 강제 |
| **4. 범위·코드 체계** | 장치 허용 범위(`type HeartRate = u16 in 0..=350;`)와 구분된 `Code<Loinc>`/`Code<Snomed>` 타입 [CL-12] | 정수·`f32` 범위 역직렬화 및 `loinc!`·`snomed!`·`kcd!` 리터럴 |
| **5. 안전 등급 프로파일** | `#![safety_class(B)]`로 하위 등급 import(`E_PROFILE`) 등 규칙 검사 [CL-13]; Class C는 HAL 외 unsafe·패닉·동적 할당 금지 [CL-18] | v1은 IEC 62304 Class A/B 지원, 동적 할당 없는 Class C는 장기 로드맵 |

## 4. 현재 상태

Salus는 **언어 설계 초안**과 **실행 가능한 3-엔진 C++20/LLVM 프로토타입(`v0.3.0-alpha.1`)** 단계에서 개발되고 있습니다. 세부 게이트 기준, 보장 항목 상태, 버전 정책, 플랫폼 경계는 [현재 상태](docs/guide/status.ko.md), [로드맵](docs/08-roadmap.ko.md), [버전 정책](docs/versioning-policy.ko.md), [변경 이력](CHANGELOG.md), [ADR-013](docs/adr/adr-013-posix-v1-platform-policy.ko.md), [Claim Ledger](spec/claims.ko.md)에서 관리합니다.

| 아키텍처 영역 | 현재 상태 |
|---|---|
| **공식 트랙과 검증 게이트** | 트랙 L **P0**, **P1a**, **P1b**, **P2**를 완료해 **G0**, **G1**, **G2**를 자체 검증으로 통과(결정 #22)하고 **P3**에 진입했으나 공식 **G3–G4**와 독립 검토는 미완료(`#32`)입니다. Claim Ledger 78건 중 **증거 확보 19건**(프로토타입 범위), **시험함 9건**(범위 명시), **설계만 50건**입니다(Claim Ledger 기준 PHI/Secret 승격 3/8 — `#592`에서 `CL-04`·`CL-43`·`CL-72`를 범위 명시 `시험함`으로 승격했고, 나머지 임상 `med.phi` 감사·반출·동적 추적 항목은 `설계만` 유지; `#480`/`#489`/`#592`, 단독 유지보수자 자체 검증·독립 인적 검토자 0명). |
| **컴파일러와 3-엔진 구조** | 외부 의존성 없는 C++20 프론트엔드(`compiler/prototype`) 기반 **AST 인터프리터**, **MIR VM/디버거**, **LLVM 네이티브 AOT**(`new`, `check`, `run`, `build --release`, `pkg`, `fmt`, `lsp`, `trace`, `repl`, `replay`, `verify`, `sbom`); POSIX 전용 v0.x/v1 타깃(`ADR-013`: `x86_64-unknown-linux-gnu`, `aarch64-unknown-linux-gnu`, `aarch64-apple-darwin`)에서 언박싱 LLVM 집합체·스택리스 MIR 코루틴·`-O3` 릴리스 빌드를 지원합니다(`#483`–`#490`). |
| **언어 및 안전성 코어** | 모듈, 소유권·이동·해제, NLL borrow 및 개별 필드 borrow 분할(disjoint field borrow), 다중 파라미터 제네릭, `concept`/연관 타입, 일반 `type` 별칭, `#[test_only]`, `#[repr(C)]`, `Result`/`Option`, exhaustive `match`, `#![safety_class(A\|B\|C)]`, UCUM 단위, `Lps`/`Ras`, `Phi<T>`, `pre`/`post`, 구조적 비동기 태스크, `Mutex<T>`/`RwLock<T>`, 우선순위 CPU 워커 풀, `task::supervise`. |
| **표준·런타임 백엔드** | `stdlib/salus/` 24개 모듈(`23/24` Class B 표기, `salus.net` Class A; **3-엔진 16종** + AST/MIR에서 fail-closed 종료하는 **네이티브 FFI 8종**)과 9개 `extern "C"` 헤더 기반 `libsalus_rt.a`(C++20 런타임 코어 `.cpp` 23개 + `monocypher.c` + 자동 링크 `*_shim.c` C99 shim 5종) 및 선택형 `kcenon` C++20/C++23 어댑터(`kcenon.lock.json` **9개 저장소** + 고정 `simdutf` `5.2.5`). |
| **에디터 및 자동 검증** | VS Code / Antigravity 확장(`editors/vscode/`, `VERSION` `0.3.0-alpha.1`과 정합된 `0.3.0` 사전 릴리스 — LSP·DAP·테스트 탐색기·아이콘); Linux x86-64 전체 PR CI 회귀 + `main` PR 및 수동 `workflow_dispatch` 기준 macOS arm64 전체 회귀, 독립 C99 shim ASan/UBSan(및 로컬 `tools/coverage.py --with-shims` 측정 모드), 문서 정합성 검사, Python 없는 코어 경계 검증(`#485`–`#526`). |
| **성숙도 및 임상 준비도** | 보수적 개선 로드맵 `#479`(`#480`–`#490`), `#516` Phase A–C(`#517`–`#526`), `#585` Phase 1–4(`#586`–`#593`, `#598`, `#606`–`#611`) 반영 기준 **`v0.3.0-alpha.1` 사전 릴리스 연구 프로토타입(TRL 3–4)**입니다. **실제 운영 및 임상 환자 데이터에는 사용할 수 없습니다** — 외부 독립 검토 0건, G0 규격 미리보기 PDF 한계(`#32` 미결). [세부 품질 평가](docs/guide/status.ko.md#보수적-품질-평가) |

## 5. 툴체인

### 프로토타입 실행하기

저장소 루트에서 C++20 컴파일러(`clang++` 또는 `g++`)와 GNU Make로 프로토타입을 빌드하고 실행합니다.

```sh
make -C compiler/prototype -j
compiler/prototype/build/salus check examples/prototype.sal
compiler/prototype/build/salus run examples/prototype.sal
compiler/prototype/build/salus test --engines=both examples/logic.sal
```

자주 쓰는 작업 명령은 다음과 같습니다.

```sh
# 다중 파일 프로젝트 검사, 요구사항 추적, 3-엔진 테스트
compiler/prototype/build/salus verify examples/traceability.salproj

# 보안 강화가 적용된 네이티브 실행 파일 빌드 (clang++ 필요)
compiler/prototype/build/salus build --release -o /tmp/prototype examples/prototype.sal

# 저장소 검증 및 문서 문법·Claim 검사
python3 -IB tools/verify.py
python3 -B tools/doccheck/check.py --syntax
```

전체 CLI 옵션, 디버깅, 실행 기록·재생, CPU 워커 풀, VS Code 사용법은 [CLI 사용법](docs/usage.ko.md), [사용자 안내서](docs/guide/README.ko.md), [VS Code 확장 안내](editors/vscode/README.ko.md)를 참고하시기 바랍니다. 단일 파일 예제, 의료 도메인 `.salproj` 프로젝트 11종, 아키텍처 패턴 예제 6종, TUI·하이브리드 CLI/TUI 앱 4종, DICOM/FHIR 수용 예제는 [예제 모음](examples/README.ko.md)에 정리되어 있습니다.

### 제품 툴체인 설계

```text
salus new | run | repl | debug | replay | test [--engines=both] | build [--release]
      pkg | fmt | lint | doc | trace | verify | sbom | audit | evidence
```

## 6. 문서 지도

| 계층 | 문서 | 다루는 내용 |
|---|---|---|
| **아키텍처와 허브** | [문서 허브](docs/README.ko.md) · [시스템 아키텍처](docs/architecture.ko.md) | 저장소 탐색 지도, 4계층 스택, 3-엔진 실행 모델, 표준 라이브러리 계층, 의존성 경계 |
| **입문 (프로토타입 동작)** | [사용자 안내서](docs/guide/README.ko.md) · [시작하기](docs/guide/getting-started.ko.md) · [현재 상태](docs/guide/status.ko.md) | 검증된 기능 중심 가이드: [언어 둘러보기](docs/guide/language.ko.md), [안전 타입](docs/guide/safety.ko.md), [동시성](docs/guide/concurrency.ko.md), [도구](docs/guide/tools.ko.md), [디버깅](docs/guide/debugging.ko.md), [실습](docs/guide/tutorial.ko.md), [빠른 참조](docs/guide/cheatsheet.ko.md), [C++·Rust 대응](docs/guide/from-cpp-rust.ko.md), [FAQ](docs/guide/faq.ko.md), [용어집](docs/guide/glossary.ko.md) |
| **CLI · 예제 · IDE** | [CLI 사용법](docs/usage.ko.md) · [예제 모음](examples/README.ko.md) · [VS Code 확장](editors/vscode/README.ko.md) | 전체 CLI 레퍼런스, 11종 의료 프로젝트, 4종 TUI·하이브리드 CLI/TUI 앱, DICOM/FHIR 스위트, IDE VSIX 안내 |
| **런타임과 적격성 평가 전 가이드** | [kcenon 런타임 ABI](docs/runtime/kcenon-runtime-abi.ko.md) · [TUI 아키텍처](docs/tui-architecture.ko.md) · [안전 매뉴얼](docs/safety-manual.ko.md) | flat C ABI(`9`종 헤더, 독립 C99 shim vs `kcenon` C++20/C++23), 결정론적 TUI, TCB 경계 및 적격성 검증 키트 |
| **언어 설계 (v1)** | [01-concept](docs/01-concept.ko.md) · [02-syntax](docs/02-syntax.ko.md) · [03-safety](docs/03-safety.ko.md) · [04-dual-execution](docs/04-dual-execution.ko.md) | 설계 원칙, 문법, 소유권·안전 타입, MIR 이중 실행 모델, 릴리스 보안 강화(hardening) |
| **의료와 규제** | [05-network-hl7](docs/05-network-hl7.ko.md) · [06-pacs-3d](docs/06-pacs-3d.ko.md) · [07-regulatory](docs/07-regulatory.ko.md) | `std.net`, HL7 v2/FHIR, DICOM/PACS/3D 렌더링, IEC 62304 등급, 추적성, SBOM/증거 |
| **거버넌스와 명세** | [08-roadmap](docs/08-roadmap.ko.md) · [09-conservative-review](docs/09-conservative-review.ko.md) · [spec/claims.ko.md](spec/claims.ko.md) · [spec/grammar.ebnf](spec/grammar.ebnf) | 트랙 L/M, 검증 게이트 G0~G4, ADR, 이상 목록, EBNF 문법, 진단·위해 목록, [doccheck](tools/doccheck/README.ko.md) |

## 7. 라이선스

Salus(`salus-lang` 컴파일러·표준 라이브러리·`libsalus_rt.a`·`kcenon` 런타임 어댑터 포함)는 **Apache-2.0 WITH LLVM-exception** 라이선스에 따라 배포됩니다.

- 전체 라이선스 조문: [LICENSE](LICENSE)
- 저작권 및 내장 SOUP 고지: [NOTICE](NOTICE)
- 전체 SOUP 목록: [spec/soup-inventory.ko.md](spec/soup-inventory.ko.md)
- 상표권 및 적격성 주장 정책: [TRADEMARKS.md](TRADEMARKS.md)
- 기여 안내 및 DCO: [CONTRIBUTING.md](CONTRIBUTING.md)
