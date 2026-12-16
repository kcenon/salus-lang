<p align="center"><picture><source media="(prefers-color-scheme: dark)" srcset="docs/images/brand/salus-logo-dark.svg"><source media="(prefers-color-scheme: light)" srcset="docs/images/brand/salus-logo-light.svg"><img alt="Salus — 안전 우선 시스템 프로그래밍 언어" src="docs/images/brand/salus-logo-light.svg" width="380"></picture></p>

# Salus 언어 설계와 시제품
> **언어**: [English](README.md) | **한국어**

> **Salus**(라틴어): *건강*이자 *안전*. 설계 표어: **Primum non nocere**(먼저, 해를 끼치지 말라).

Salus는 의료 시스템(Network, PACS, 3D View Rendering, HL7)을 1차 대상으로 삼는 **안전 우선 시스템 프로그래밍 언어**다.

> **현재 상태**: 언어 설계 초안 v0.1.6 및 실험용 시제품(트랙 L **P1a**, 검증 게이트 **G0** 통과). 합성 데이터를 이용한 학습·평가·프로토타이핑 용도이며 **의료기기 소프트웨어와 실제 환자 데이터에는 사용할 수 없다**. [현재 상태](#4-현재-상태) · [로드맵](docs/08-roadmap.ko.md)

[사용자 안내서](docs/guide/README.ko.md) · [현재 상태](docs/guide/status.ko.md) · [빠른 시작](#언어-실험-시제품-실행) · [예제 모음](examples/README.ko.md) · [CLI 사용법](docs/usage.ko.md) · [VS Code 확장](editors/vscode/README.ko.md) · [kcenon 런타임 ABI](docs/runtime/kcenon-runtime-abi.ko.md)

- **실행 모델**: C++ 값 의미론과 수명 기반 자원 해제(RAII)를 따르며, 시제품에서 정상 반환과 패닉 시의 자원 해제 순서를 검증한다. 제로 비용 추상화와 컨셉은 핵심 설계 목표다.
- **작성 문법**: C++ 개발자에게 익숙한 간결한 `이름: 타입` 표기를 택하고, 함수 경계에 타입을 명시하며 지역 추론, `for` 범위/컬렉션 순회, 명시적 `.await`, 호출부 잡 우선순위 표시를 지원한다. [작성 기준](docs/02-syntax.ko.md#c-개발자에게-익숙한-문법인가)
- **AI 협업 작성**: 파일 첫 줄에 `module 이름;` 선언을 두어 모듈 경계를 명확히 하고, `salus check`와 `salus test --engines=both`로 생성된 함수를 즉시 검증한다. [AI 작성 안내](docs/usage.ko.md#ai에-salus-함수-작성을-맡기기)
- **안전 모델**: 소유권·대여·`Result`와 격리된 `unsafe`·FFI를 기반으로 safe 코드에서 UB를 제거하는 것을 목표로 한다 [CL-05] [CL-25]. 시제품은 소유 값 이동/해제, 단위, 좌표계, 범위/코드 타입, 보호 문자열(`Phi`) 오용을 실행 사례로 검증한다.
- **개발 워크플로**: AST 또는 MIR 인터프리터로 소스를 실행하고, MIR 디버거와 결정론적 리플레이에서 중단점·변수·태스크 스케줄을 확인한다.
- **배포 설계**: 네이티브 릴리스 바이너리에서 언어 디버그·트레이스 훅을 제거하는 것을 목표로 한다 [CL-01]. 현재 `salus build -o`는 MIR을 LLVM IR로 변환(lowering)해 호스트 실행 파일을 생성하며, `--release`(PIE·stack-protector·심볼 제거·트레이스 훅 차단), `task::supervise`, `dev::` 모듈 경계, 동차원 의미 단위(`Gy`/`Sv`, `Bq`/`Hz`, `HU`)를 지원한다.

Salus의 개발 절차는 마츠모토 유키히로의 『まつもとゆきひろ 言語のしくみ』(日経BP, 2016) 구성을 참고해 다음 네 단계로 진행한다.

1. 컨셉과 안전 목표를 정한다.
2. 문법과 타입 시스템을 설계한다.
3. 컴파일러(AST, MIR 인터프리터/디버거, LLVM 네이티브 백엔드)를 구현한다.
4. 표준·의료·생태계 런타임 라이브러리로 확장한다.

## 1. 요구사항과 설계 대응
아래 표는 제품이 도달할 목표다. 현재 실행 가능한 명령과 검증 수준은 [현재 상태](#4-현재-상태), [툴체인](#5-툴체인), [보장 명세표(Claim Ledger)](spec/claims.ko.md)에서 확인할 수 있다.

| 요구사항 | Salus의 답 | 문서 |
|---|---|---|
| 인터프리터 구동, 실시간 디버깅·트래킹 | 정적 검사를 통과한 **MIR(중간 표현)을 직접 실행**한다. 중단점·스텝 디버깅, 소유권·PHI 흐름 추적, HL7/DICOM 프로토콜 디코딩 트레이스, DAP 연동을 제공한다. 시간 여행 디버깅과 PHI 동적 추적은 정밀 모드의 기능이며, 정밀 모드는 장기 로드맵에 있다 | [04](docs/04-dual-execution.ko.md) |
| 최종 컴파일 후 구동, 디버깅·트래킹 불가 | 같은 MIR을 LLVM을 거쳐 기계어로 변환(lowering)한다. 디버그 정보와 트레이스 훅은 **꺼 두는 게 아니라 아예 생성하지 않는다**(언어가 보장) [CL-01]. 심볼 제거와 하드닝은 보안 기본값이다. 디버거 부착 차단과 자가 검증은 위험 분석을 거쳐 켜는 선택 사항이다. 관리자 권한과 분석 도구가 있으면 기계어도 관찰할 수 있다는 한계는 남는다 | [04](docs/04-dual-execution.ko.md) |
| Modern C++ 기반 | `module`/`import`/`export`, 구조체 안 메서드, `~T()` 소멸자(RAII), `concept`, `constexpr`, C++26식 `pre`/`post` 계약, 컴파일 타임 특수화(단형화) 제네릭, C ABI 상호운용(C++ 헤더 상호운용은 장기 로드맵). 선언 문법은 Carbon·Cpp2처럼 `이름: 타입`을 쓴다 | [02](docs/02-syntax.ko.md) |
| Rust 형식으로 보안·안전성 강화 | 소유권·대여(`&`/`&mut`), null 없음(`T?`), 예외 없음(`Result` + `?`), 완전 매칭(`match`) [CL-19], `unsafe` 격리, 데이터 경쟁 금지 [CL-07]. 오버플로 검사는 **릴리스에서도 켜 둔다** [CL-06] | [03](docs/03-safety.ko.md) |
| 의료: Network | TLS 1.3 우선(1.2 허용, TLS는 검증된 구현 사용), 연결·쓰기·읽기에 타임아웃 의무(유휴 연결은 별도 규칙) [CL-09], mTLS 노드 인증, MLLP·DICOM UL·HTTP 프레이밍 내장 | [05](docs/05-network-hl7.ko.md) |
| 의료: HL7 | v2.x 파서(식별·오더 필드는 엄격하게 검사 [CL-21])·버전별 타입 세그먼트·MLLP·ACK(AE와 AR 구분), FHIR R4/R5 타입 리소스(modifierExtension 확인 [CL-22])·REST·SMART on FHIR. v1은 HL7 v2(ADT·ORM)와 FHIR R4 클라이언트까지이고, FHIR R5와 CDA는 v1 밖이다 | [05](docs/05-network-hl7.ko.md) |
| 의료: PACS | 컴파일 타임 DICOM 사전(대부분의 태그가 반환 타입을 결정하며, 다중 VR·사설 태그는 따로 다룬다), DIMSE SCU/SCP, DICOMweb, PS3.15 비식별화(가명·익명 구분), 한글 문자셋(`ISO 2022 IR 149`, `ISO_IR 192`). v1은 영상 게이트웨이의 수신(C-ECHO·C-STORE SCP)까지이고, 조회·전송(SCU), 미니 PACS(색인과 C-FIND SCP), DICOMweb, 비식별화는 v1 다음 단계(P4)다 | [06](docs/06-pacs-3d.ko.md) |
| 의료: 3D View Rendering | **장기 로드맵**([08](docs/08-roadmap.ko.md) 8.13). 설계: 좌표계 타입(Voxel/LPS/RAS), 볼륨 구성 검증, MPR·MIP·볼륨 레이캐스팅, WebGPU API 하나로 통일(데스크톱은 검증된 WebGPU 구현 위, 웹은 wasm). 좌표계 타입은 DICOM 코어와 함께 v1에 들어간다 | [06](docs/06-pacs-3d.ko.md) |
| (요구사항 밖) GUI | v1 제품의 화면은 Salus 밖(웹 UI나 기존 툴킷)에서 만든다. Salus는 화면과 맞닿는 경계를 맡는다. 운영자 API(PHI 표시 정책, 인증·세션, 자동 잠금), 단위 표시·입력 정책, 기술 경보가 여기에 해당한다. GUI 기반(창, 입력, 접근성)은 장기 로드맵이다 | [08](docs/08-roadmap.ko.md) 8.14 |

## 2. 맛보기
아래 영상 게이트웨이와 `--trace`·`build --release` 명령은 제품용 컴파일러의 설계 예시다. 현재 시제품으로 실행할 수 있는 예제와 출력은 [5절](#언어-실험-시제품-실행)에 있다.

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

릴리스 설계에서는 네이티브 바이너리에 서명하고 언어의 디버깅·추적 수단을 제거한다. 제품이 켠 봉인 진단과 입력 캡처에는 보장 명세표(Claim Ledger)의 예외 조건을 적용한다 [CL-01].

![Salus 언어 및 툴체인 아키텍처](docs/images/diagrams/salus-architecture.svg)

| 툴체인 계층 | 주요 명령 · 구성 요소 | 역할 |
|---|---|---|
| 정적 검증 계층 | `salus check`, `salus fmt`, `salus lsp`, `salus trace` | 소유권·NLL 대여, UCUM 단위, `Point3<Lps/Ras>`, `Phi<T>`, 요구사항·`[CL-*]` 추적 검증 |
| 3중 실행 엔진 | `salus run` (AST), `--engine mir` (MIR VM), `salus build` (LLVM) | 빠른 편집·디버깅/재생·AOT 빌드 전역에서 동일한 런타임 계약 및 경계·오버플로 동작 보장 |
| 런타임 경계 | `stdlib/salus/` (23개 모듈), `libsalus_rt.a` (`*_shim.c` / `kcenon`) | 예외 없는 단순한 C ABI를 통한 TLS/HTTPS, SQLite WAL, DICOM Part 10, HL7 v2/MLLP, 감사 로그 제공 |

## 3. 언어 차원의 의료 안전장치 다섯 가지

1. **단위 타입**: `5.0[mg]`, `f64[mL/h]`. 차원이 다른 양을 더하거나 비교하거나 대입하면 컴파일 오류가 난다(UCUM 기반) [CL-03]. 컴파일 후에는 단위 정보가 사라져 비용이 없다 [CL-17].
2. **PHI 타입**: `Phi<T>`를 실수로 출력하거나 로그에 쓰거나 평문으로 보내는 코드는 컴파일되지 않는다 [CL-04]. 열람(`reveal`)하면 감사 로그에 자동으로 기록된다 [CL-10]. 막는 대상은 명시적인 흐름의 실수이며, 악의적인 유출까지 막지는 못한다.
3. **좌표계 타입**: `Point3<Lps>`와 `Point3<Ras>`를 섞으면 컴파일 오류가 난다 [CL-11]. 좌표계를 섞어서 생기는 좌우 반전을 막는다. 헤더 값이 잘못됐거나 표시 단계에서 뒤집히는 경우까지 막지는 못한다.
4. **범위·코드 체계 타입**: `type HeartRate = u16 in 0..=350;`처럼 값의 범위를 타입에 담는다. 범위는 장치가 낼 수 있는 값의 범위로 정하고, 임상 정상 범위로 정하지 않는다. `Code<Loinc>`와 `Code<Snomed>`는 서로 다른 타입이다 [CL-12].
5. **안전 등급 프로파일**: `#![safety_class(B)]`처럼 모듈의 등급을 선언하면, 등급별 코딩 규칙 가운데 컴파일러가 검사하는 것을 어긴 코드는 컴파일되지 않는다 [CL-13]. 예를 들어 Class C 프로파일은 승인된 HAL 밖의 unsafe, 명시적 패닉(`unwrap` 등), 초기화 이후의 동적 할당을 금지한다 [CL-18]. IEC 62304 개발을 돕기 위한 Salus의 규칙이며, 규격이 이런 코딩 규칙을 요구하지는 않는다. v1은 Class A/B 프로파일까지 다루고, Class C 프로파일은 장기 로드맵이다.

## 4. 현재 상태

Salus는 **언어 설계 초안(v0.1.6)**과 **실행 가능한 3-엔진 시제품** 단계에서 개발 중이다. 세부 마일스톤, 보장 명세표(Claim Ledger) 상태, 이상 항목은 [현재 상태](docs/guide/status.ko.md), [로드맵](docs/08-roadmap.ko.md), [보장 명세표(Claim Ledger)](spec/claims.ko.md)에서 관리한다.

| 영역 | 현재 상태 |
|---|---|
| **공식 트랙과 관문** | 트랙 L은 **P0**와 **P1a**를 완료했으며(2026-12-15 `kcenon` P1a 종료 승인), **G0** 통과 후 **G1** 검증 게이트 판정(`#17`, `#36`, `#101`)을 앞두고 있다. 보장 명세표(Claim Ledger)는 78개 항목(시제품 범위 **23건 `Evidenced`**, 나머지 55건 설계만)을 추적한다. |
| **컴파일러와 3개 실행기** | 외부 의존성 없는 C++20 컴파일러(`compiler/prototype`)로 **AST 인터프리터**, **MIR 인터프리터/디버거**, **LLVM 네이티브 AOT 컴파일러**를 제공한다(`salus new`, `salus build`, `--release` 하드닝, `.salproj`, `salus pkg`, `salus fmt`, `salus lsp`, `salus trace`, `salus repl`, `salus replay`, `salus verify`, `salus sbom`). |
| **구현된 언어 기능** | 모듈, 소유권·이동·해제 검사, NLL 기반 `&T`/`&mut T` 및 분리 필드 대여, 다중 파라미터 제네릭, `Result`/`Option`, 완전 매칭(`match`), 연관 타입을 갖춘 `concept`/`impl`, `#[derive(Clone)]`, `#![safety_class(A\|B\|C)]`, `Quantity` 단위 다형성, 동차원 의미 단위(`Gy`/`Sv`, `Bq`/`Hz`, `HU`), 좌표계(`Lps`/`Ras`), `Phi<T>`, 범위 타입(`T::from_str`), LOINC/SNOMED/KCD 코드, `pre`/`post` 계약, 비동기 태스크·채널·가상 시계, CPU 잡 워커 풀, `task::supervise`, `stdlib/salus/` 23개 모듈. |
| **독립 런타임 심(Standalone)** | 평탄한 C ABI(`runtime/abi/salus_rt_*.h`) 아래 C99 심(`stdlib/salus/*_shim.c`)으로 OpenSSL 3 TLS/HTTPS, SQLite3 WAL 및 내구 트랜잭션, DICOM Part 10 코덱·화이트리스트 PS3.15 비식별화, HL7 v2/MLLP 검증, 프레이밍, 분리 감사·로그를 제공하며 ASan/UBSan으로 검증한다. |
| **kcenon 생태계 어댑터** | 동일한 C ABI 뒤에서 `thread_system`, `container_system`, `database_system`, `network_system`, `logger_system`, `monitoring_system`, `pacs_system`, `pacs_bridge`를 정적 링크하는 선택형 C++20 어댑터(`runtime/adapters/kcenon_*.cpp`, `tools/kcenon_deps.py`)를 제공하며 Linux x86-64·macOS arm64 실링크 CI로 검증한다. |
| **편집기와 자동 검증** | VS Code 확장(`editors/vscode/`, 소스 0.39.0 / 설치본 검수 0.33.0)이 진단·DAP 디버깅·테스트 탐색기·스케줄 탐색·실행 기록 재생을 지원한다. CI에서 멀티 플랫폼 빌드, 문서 문법/주장 검사, G2/G3/G3b 동치, kcenon 실링크를 검증한다. |
| **보수적 교차 감사 점수** | 외부 읽기 전용 교차 감사(`fb9aa79` 런타임·툴체인 v14 무조건 승인; `claude-opus-5-5` 12차 재감사 `f9d14a0` + Track O16 반영): 언어 코어 **4.9/5.0**, 표준 라이브러리 **4.9/5.0**(O16 반영 후 잔여 결함 0건), 독립 C99 + 컴파일러 **5.0/5.0**, `kcenon` C++20 실링크 **5.0/5.0**, 시제품 범위 종합 **4.9/5.0**, 실제 의료기기 출시 준비도 **1.5/5.0** (**Critical 0 / High 0 / Medium 0 / Low 0**). [세부 점수 판단](docs/guide/status.ko.md#보수적-품질-평가) |

## 5. 툴체인

### 언어 실험 시제품 실행

저장소 루트에서 C++20 컴파일러(`clang++` 또는 `g++`)와 GNU Make로 시제품을 빌드하고 실행한다.

```sh
make -C compiler/prototype -j
compiler/prototype/build/salus check examples/prototype.sal
compiler/prototype/build/salus run examples/prototype.sal
compiler/prototype/build/salus test --engines=both examples/logic.sal
```

자주 쓰는 작업 명령:

```sh
# 다중 파일 프로젝트 검사, 요구사항 추적, 3-엔진 테스트
compiler/prototype/build/salus verify examples/traceability.salproj

# 하드닝 적용 네이티브 실행 파일 빌드 (clang++ 필요)
compiler/prototype/build/salus build --release -o /tmp/prototype examples/prototype.sal

# 저장소 검증 및 문서 문법·주장 검사
python3 -IB tools/verify.py
python3 -B tools/doccheck/check.py --syntax
```

전체 CLI 옵션, 디버깅, 실행 기록/재생, CPU 워커 풀, VS Code 사용법은 [CLI 사용법](docs/usage.ko.md), [사용자 안내서](docs/guide/README.ko.md), [VS Code 확장 안내](editors/vscode/README.ko.md)를 참고한다. 단일 파일 예제, 의료 도메인 `.salproj` 프로젝트 10종, 아키텍처 원형 6종, Tier-0 TUI 앱 3종, DICOM/FHIR 수용 예제는 [예제 모음](examples/README.ko.md)에 정리되어 있다.

### 제품 툴체인 설계

```text
salus new | run | repl | debug | replay | test [--engines=both] | build [--release]
      pkg | fmt | lint | doc | trace | verify | sbom | audit | evidence
```

## 6. 문서 지도

| 분류 | 문서 | 내용 |
|---|---|---|
| **입문** | [사용자 안내서](docs/guide/README.ko.md) | 현재 동작하는 기능 중심 안내서: [시작하기](docs/guide/getting-started.ko.md), [언어 둘러보기](docs/guide/language.ko.md), [안전 타입](docs/guide/safety.ko.md), [동시성](docs/guide/concurrency.ko.md), [도구](docs/guide/tools.ko.md), [디버깅](docs/guide/debugging.ko.md), [실습](docs/guide/tutorial.ko.md), [빠른 참조](docs/guide/cheatsheet.ko.md), [C++·Rust 대응](docs/guide/from-cpp-rust.ko.md), [자주 묻는 질문](docs/guide/faq.ko.md), [용어집](docs/guide/glossary.ko.md), [현재 상태](docs/guide/status.ko.md) |
| **사용법과 예제** | [CLI 사용법](docs/usage.ko.md) · [예제 모음](examples/README.ko.md) · [VS Code 확장](editors/vscode/README.ko.md) | 시제품 전체 CLI 레퍼런스, 분류별 실행 예제 색인, VS Code 확장 가이드 |
| **런타임과 생태계** | [kcenon 런타임 ABI](docs/runtime/kcenon-runtime-abi.ko.md) · [TUI 아키텍처](docs/tui-architecture.ko.md) | 네이티브 C ABI 경계, 독립 C99 심 대 선택형 `kcenon` C++20 정적 링크 어댑터, Tier-0 결정론적 TUI 설계 |
| **언어 설계** | [01-concept](docs/01-concept.ko.md) · [02-syntax](docs/02-syntax.ko.md) · [03-safety](docs/03-safety.ko.md) · [04-dual-execution](docs/04-dual-execution.ko.md) | 설계 원칙, 문법, 소유권·안전 타입, MIR 이중 실행 모델, 네이티브 하드닝 |
| **의료와 규제** | [05-network-hl7](docs/05-network-hl7.ko.md) · [06-pacs-3d](docs/06-pacs-3d.ko.md) · [07-regulatory](docs/07-regulatory.ko.md) | `std.net`, HL7 v2/FHIR, DICOM/PACS/3D 렌더링, IEC 62304 안전 등급 프로파일, 추적성, SBOM/증거 |
| **계획과 검토** | [08-roadmap](docs/08-roadmap.ko.md) · [09-conservative-review](docs/09-conservative-review.ko.md) · [이상 목록](docs/anomalies.ko.md) | 2트랙 로드맵(트랙 L / 트랙 M), 검증 게이트 G0~G4, 보수적 재검토 결정, 이상 대장 |
| **형식 명세와 검사** | [spec/grammar.ebnf](spec/grammar.ebnf) · [spec/claims.md](spec/claims.ko.md) · [spec/diagnostics.md](spec/diagnostics.ko.md) · [doccheck](tools/doccheck/README.ko.md) | 핵심 EBNF 문법, 보장 명세표(Claim Ledger), 진단 ID 목록, 게이트웨이 전이표, 문서·주장 검사기 |
