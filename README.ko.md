# Salus 언어 설계와 시제품

> **언어**: [English](README.md) | **한국어**

> **Salus**(라틴어): *건강*이자 *안전*.
> 설계 표어: **Primum non nocere**(먼저, 해를 끼치지 말라)

Salus는 의료 시스템(Network, PACS, 3D View Rendering, HL7)을 1차 대상으로 삼는 **안전 우선 시스템 프로그래밍 언어**다.

언어 설계 초안은 v0.1.6이다. VS Code 확장은 설치본을 검수한 판이 **0.33.0**이고 소스의 매니페스트는 0.39.0이다. 트랙 L의 공식 단계는 **P1a(타입과 단순 대여)**이며 통과한 관문은 G0 하나다. 로컬 프로젝트는 `.salproj`에 진입 소스와 검증 범위를 적어 실행한다. 이 문서의 제품 요구사항과 보장 대장에는 후속 구현도 포함된다. [현재 구현과 인계](docs/08-roadmap.ko.md#다음-세션에서-이어갈-위치)

[사용자 안내서](docs/guide/README.md) · [현재 상태와 로드맵 요약](docs/guide/status.md) · [시제품으로 첫 프로그램 실행하기](docs/usage.md) · [VS Code에서 Salus 실행·디버깅·빌드하기](editors/vscode/README.md) · [REPL에서 함수 시험하기](docs/usage.ko.md#대화형-인터프리터에서-함수-시험하기) · [문서 예제와 주장 검사하기](tools/doccheck/README.md)

- **실행 모델**은 C++의 값 의미론과 수명에 따른 자원 해제(RAII)를 따른다. 시제품은 정상 반환과 패닉에서 자원 해제 순서를 검증한다. 제로 비용 추상화와 템플릿·컨셉은 제품 설계 목표다.
- **작성 문법**은 C++ 개발자가 AI와 함께 쓰고 검수할 수 있는 짧은 표기를 택한다. 함수 경계에 타입을 쓰고 지역에서는 추론을 활용한다. 배열은 `for value in tile`, 인덱스는 `for i in 0..jobs`로 순회한다. 커밋 `15be51c`에서 측정한 영상 타일 예제는 수동 카운터 네 개를 없애 기본 서식 기준 1,803바이트에서 1,661바이트가 됐다. 잡 등급과 결과를 기다리는 `.await`는 호출부에서 읽을 수 있다. [작성 기준](docs/02-syntax.ko.md#c-개발자에게-익숙한-문법인가) · [범위 사용법](docs/usage.ko.md#정수-범위로-작업-나누기)
- **AI에 코드를 맡길 때**는 파일 첫 줄에 쓸 `module study;`처럼 모듈 선언 예시를 제공한다. Opus 리허설에서는 이 한 줄을 안내한 여덟 초안 모두 첫 검사와 실행 시험을 통과했다. 지연 집계와 잡 제출을 두 번씩 작성했을 때 `for` 소스는 `while`보다 네 쌍 합계 25.0% 짧았고 모델 출력 토큰은 29.3% 적었다. [요청 예시](docs/usage.ko.md#ai에-salus-함수-작성을-맡기기) · [첫 응답과 과제별 측정값](docs/prereg/ai-authoring.md)
- **안전 모델**은 소유권·대여·`Result`와 격리된 `unsafe`·FFI를 기반으로 safe 코드에서 UB를 제거하는 것을 목표로 한다 [CL-05] [CL-25]. 시제품에서는 소유 값의 이동·해제, 단위, 좌표계와 보호 문자열의 오용을 실행 사례로 검증한다.
- **개발 중에는** 인터프리터로 소스를 실행하고, MIR 디버거에서 중단점·변수·태스크 순서를 확인한다.
- **배포 설계**는 네이티브 릴리스 바이너리에서 언어 디버그·트레이스 훅을 제거하는 것을 목표로 한다 [CL-01]. 현재 `salus build -o`는 MIR을 LLVM으로 내려 호스트 실행 파일을 만들며, `--release`(PIE·stack-protector·심볼 제거·트레이스 훅 차단), 3-엔진 감독자(`task::supervise`), `dev::` 모듈 경계, 동차원 의미 단위(`Gy`/`Sv`, `Bq`/`Hz`, `HU`) 및 개발용 추적·새니타이저 시험을 지원한다.

설계는 마츠모토 유키히로의 『まつもとゆきひろ 言語のしくみ』(日経BP, 2016)를 참고했다. 요청에 나온 『마츠모토 유키히로의 프로그래밍 언어 만들기』를 이 책의 한국어판으로 보았지만, 한국어판의 서지는 확인하지 못했다. 원서 1장 「さあ、どんな言語を作ろう」와 2장 「新言語『Streem』の設計と実装」의 구성을 바탕으로, Salus는 다음 순서로 진행한다.

1. 무엇을 만들지 정한다(컨셉).
2. 문법을 설계한다.
3. 처리계를 구현한다(구문 트리, 인터프리터, VM).
4. 라이브러리로 넓힌다.

## 1. 요구사항과 설계 대응

아래 표는 제품이 도달할 목표다. 현재 실행할 수 있는 명령과 검증 수준은 [툴체인](#5-툴체인)과 [주장 대장](spec/claims.md)에서 확인할 수 있다.

| 요구사항 | Salus의 답 | 문서 |
|---|---|---|
| 인터프리터 구동, 실시간 디버깅·트래킹 | 정적 검사를 통과한 **MIR(중간 표현)을 직접 실행**한다. 중단점·스텝 디버깅, 소유권·PHI 흐름 추적, HL7/DICOM 프로토콜 디코딩 트레이스, DAP 연동을 제공한다. 시간 여행 디버깅과 PHI 동적 추적은 정밀 모드의 기능이며, 정밀 모드는 장기 로드맵에 있다 | [04](docs/04-dual-execution.md) |
| 최종 컴파일 후 구동, 디버깅·트래킹 불가 | 같은 MIR을 LLVM으로 기계어까지 내린다. 디버그 정보와 트레이스 훅은 **꺼 두는 게 아니라 아예 생성하지 않는다**(언어가 보장) [CL-01]. 심볼 제거와 하드닝은 보안 기본값이다. 디버거 부착 차단과 자가 검증은 위험 분석을 거쳐 켜는 선택 사항이다. 관리자 권한과 분석 도구가 있으면 기계어도 관찰할 수 있다는 한계는 남는다 | [04](docs/04-dual-execution.md) |
| Modern C++ 기반 | `module`/`import`/`export`, 구조체 안 메서드, `~T()` 소멸자(RAII), `concept`, `constexpr`, C++26식 `pre`/`post` 계약, 단형화 제네릭, C ABI 상호운용(C++ 헤더 상호운용은 장기 로드맵). 선언 문법은 Carbon·Cpp2처럼 "이름: 타입"을 쓴다 | [02](docs/02-syntax.md) |
| Rust 형식으로 보안·안전성 강화 | 소유권·대여(`&`/`&mut`), null 없음(`T?`), 예외 없음(`Result` + `?`), 전수 `match` [CL-19], `unsafe` 격리, 데이터 경쟁 금지 [CL-07]. 오버플로 검사는 **릴리스에서도 켜 둔다** [CL-06] | [03](docs/03-safety.md) |
| 의료: Network | TLS 1.3 우선(1.2 허용, TLS는 검증된 구현 사용), 연결·쓰기·읽기에 타임아웃 의무(유휴 연결은 별도 규칙) [CL-09], mTLS 노드 인증, MLLP·DICOM UL·HTTP 프레이밍 내장 | [05](docs/05-network-hl7.md) |
| 의료: HL7 | v2.x 파서(식별·오더 필드는 엄격하게 검사 [CL-21])·버전별 타입 세그먼트·MLLP·ACK(AE와 AR 구분), FHIR R4/R5 타입 리소스(modifierExtension 확인 [CL-22])·REST·SMART on FHIR. v1은 HL7 v2(ADT·ORM)와 FHIR R4 클라이언트까지이고, FHIR R5와 CDA는 v1 밖이다 | [05](docs/05-network-hl7.md) |
| 의료: PACS | 컴파일 타임 DICOM 사전(대부분 태그가 반환 타입을 결정하고, 다중 VR·사설 태그는 따로 다룬다), DIMSE SCU/SCP, DICOMweb, PS3.15 비식별화(가명·익명 구분), 한글 문자셋(`ISO 2022 IR 149`, `ISO_IR 192`). v1은 영상 게이트웨이의 수신(C-ECHO·C-STORE SCP)까지이고, 조회·전송(SCU), 미니 PACS(색인과 C-FIND SCP), DICOMweb, 비식별화는 v1 다음 단계(P4)다 | [06](docs/06-pacs-3d.md) |
| 의료: 3D View Rendering | **장기 로드맵**([08](docs/08-roadmap.md) 8.13). 설계: 좌표계 타입(Voxel/LPS/RAS), 볼륨 구성 검증, MPR·MIP·볼륨 레이캐스팅, WebGPU API 하나로 통일(데스크톱은 검증된 WebGPU 구현 위, 웹은 wasm). 좌표계 타입은 DICOM 코어와 함께 v1에 들어간다 | [06](docs/06-pacs-3d.md) |
| (요구사항 밖) GUI | v1 제품의 화면은 Salus 밖(웹 UI나 기존 툴킷)에서 만든다. Salus는 화면과 맞닿는 경계를 맡는다. 운영자 API(PHI 표시 정책, 인증·세션, 자동 잠금), 단위 표시·입력 정책, 기술 경보가 여기에 해당한다. GUI 기반(창, 입력, 접근성)은 장기 로드맵이다 | [08](docs/08-roadmap.md) 8.14 |

## 2. 맛보기

아래 영상 게이트웨이와 `--trace`·`build --release` 명령은 제품용 처리계의 설계 예시다. 현재 시제품으로 실행할 수 있는 예제와 출력은 [5절](#언어-실험-시제품-실행)에 있다.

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
$ salus test  --engines=both                   # 인터프리터와 네이티브의 결과가 같은지 비교
$ salus build --release
```

릴리스 설계에서는 네이티브 바이너리에 서명하고 언어의 디버깅·추적 수단을 제거한다. 제품이 켠 봉인 진단과 입력 캡처에는 대장의 예외 조건을 적용한다 [CL-01].

## 3. 언어 차원의 의료 안전장치 다섯 가지

1. **단위 타입**: `5.0[mg]`, `f64[mL/h]`. 차원이 다른 양을 더하거나 비교하거나 대입하면 컴파일 오류가 난다(UCUM 기반) [CL-03]. 컴파일 후에는 단위 정보가 사라져 비용이 없다 [CL-17].
2. **PHI 타입**: `Phi<T>`를 실수로 출력하거나 로그에 쓰거나 평문으로 보내는 코드는 컴파일되지 않는다 [CL-04]. 열람(`reveal`)하면 감사 로그에 자동으로 기록된다 [CL-10]. 막는 대상은 명시적인 흐름의 실수이며, 악의적인 유출까지 막지는 못한다.
3. **좌표계 타입**: `Point3<Lps>`와 `Point3<Ras>`를 섞으면 컴파일 오류가 난다 [CL-11]. 좌표계를 섞어서 생기는 좌우 반전을 막는다. 헤더 값이 잘못됐거나 표시 단계에서 뒤집히는 경우까지 막지는 못한다.
4. **범위·코드 체계 타입**: `type HeartRate = u16 in 0..=350;`처럼 값의 범위를 타입에 담는다. 범위는 장치가 낼 수 있는 값의 범위로 정하고, 임상 정상 범위로 정하지 않는다. `Code<Loinc>`와 `Code<Snomed>`는 서로 다른 타입이다 [CL-12].
5. **안전 등급 프로파일**: `#![safety_class(B)]`처럼 모듈의 등급을 선언하면, 등급별 코딩 규칙 가운데 컴파일러가 검사하는 것을 어긴 코드는 컴파일되지 않는다 [CL-13]. 예를 들어 Class C 프로파일은 승인된 HAL 밖의 unsafe, 명시적 패닉(`unwrap` 등), 초기화 이후의 동적 할당을 금지한다 [CL-18]. IEC 62304 개발을 돕기 위한 Salus의 규칙이며, 규격이 이런 코딩 규칙을 요구하지는 않는다. v1은 Class A/B 프로파일까지 다루고, Class C 프로파일은 장기 로드맵이다.

## 4. 문서 지도

| 문서 | 내용 |
|---|---|
| [사용자 안내서](docs/guide/README.md) | 지금 동작하는 기능의 입문서: 시작하기, 언어 둘러보기, 안전 타입, 동시성, 도구, 디버깅, [실습](docs/guide/tutorial.md), [빠른 참조](docs/guide/cheatsheet.md), [C++·Rust 대응](docs/guide/from-cpp-rust.md), 진단 해결, [자주 묻는 질문](docs/guide/faq.md), [용어집](docs/guide/glossary.md), 현재 상태. 예제 50건을 CI가 세 실행기에서 실행한다 |
| [01-concept](docs/01-concept.md) | 왜 만드는가, 설계 원칙과 우선순위, 책에서 가져온 것 |
| [02-syntax](docs/02-syntax.md) | 문법 투어, C++/Rust 대응표 |
| [03-safety](docs/03-safety.md) | 소유권, UB 제거, 계약, 단위·범위·PHI 타입, 실패 모델 |
| [04-dual-execution](docs/04-dual-execution.md) | 공통 MIR, 인터프리터·디버거·트레이서, 네이티브 컴파일·하드닝, 의미 일치 |
| [CPU 잡과 워커 풀 도입 검토](docs/prereg/thread-pool-jobs.md) | 개별 잡의 우선순위·대기 승급·결과 순서, `thread_system`의 큐 동작, 잡 크기별 실측과 재현 방법 |
| [05-network-hl7](docs/05-network-hl7.md) | `std.net`, HL7 v2, FHIR, 감사 로그 |
| [06-pacs-3d](docs/06-pacs-3d.md) | DICOM/PACS, 볼륨 구성, MPR·볼륨 렌더링 |
| [07-regulatory](docs/07-regulatory.md) | 안전 등급 프로파일, 추적성, SOUP/SBOM, 증거 패키지 |
| [08-roadmap](docs/08-roadmap.md) | 구현 계획: 원칙, 두 트랙과 관문(G0~G4, G3b), 단계와 구성 요소 배정, 검증 전략, v1 범위, 장기 로드맵, GUI 지원 계획, 리스크, MVP |
| [09-conservative-review](docs/09-conservative-review.md) | 보수적 재검토: 발견 사항, 심각도, 결정, 반영 내역, 다시 세운 계획의 재검증(9.12) |
| [spec/grammar.ebnf](spec/grammar.ebnf) | 핵심 문법(EBNF) 초안 |
| [spec/claims.md](spec/claims.md) | 주장 대장: 보장 문장, 조건과 한계, 검증 수단, 상태. 11개는 시험함, 67개는 설계만이다 |
| [spec/diagnostics.md](spec/diagnostics.md) | 예제에서 기대하는 진단 ID와 각 진단을 구현하는 단계 |
| [spec/gateway-transitions.md](spec/gateway-transitions.md) | 영상 게이트웨이 전이표: 상태 × 사건, 검사 반영 기록, 고정한 반례와 기대 결과 |
| [review/gateway-model/](review/gateway-model/README.md) | 전이표의 사전 점검 모델, 실행 스크립트, 원시 출력(시험이 아니다) |
| [examples/](examples/) | 실행 가능한 의료 진단·정수 계산·분기·함수 계약·배열·가드 해제 예제와 영상 게이트웨이·4패널 뷰어·주입 속도 계산의 설계 예제 |

개발 작업 하나를 완료할 때마다 루트 `README.md`의 해당 절에 변경 내용과 확인 방법을 함께 반영한다. 세부 사용법이나 검증 기록이 별도 문서에 있으면 그 위치를 연결한다.

문서나 예제를 고친 뒤 저장소 루트에서 `python3 -B tools/doccheck/check.py --syntax`를 실행한다. 이 명령은 주장 태그·예제 표지를 확인하고, `spec/grammar.ebnf`에서 생성한 파서로 Markdown의 Salus 블록과 `examples/**/*.sal`을 모두 읽는다. 2026-11-27 기준 블록 97개와 파일 60개의 통과 결과는 `design syntax: 157/157 passed`다. CI 정의(`.github/workflows/design-docs.yml`)에도 같은 명령이 있으나 원격 저장소를 두기 전이라 지금은 로컬 실행이 기준이다. `total += ;`처럼 피연산자가 빠지거나 수명 이름에 예약어를 쓰면 오류에 원본 경로·행·열이 표시된다. [검사 결과 읽기와 CI 오류 해결](tools/doccheck/README.md)

## 5. 툴체인

### VS Code에서 프로젝트 실행하기

Salus 프로젝트에는 `.salproj`를 쓴다. `entry "main.sal";` 한 줄로 시작하고, 요구사항 ID 목록을 지정하면 팀과 CI가 같은 자료로 검증할 수 있다. 아래 예제는 `true`를 출력하며, 검증에서는 요구사항·위험 통제 2건의 연결과 AST·MIR·네이티브 테스트 2건을 확인한다. VS Code에서 예제 프로젝트를 열면 **프로젝트 실행**과 **프로젝트 검증**을 선택할 수 있다. [프로젝트 파일](examples/traceability.salproj) · [지시어와 사용법](docs/usage.ko.md#salproj로-프로그램과-검증-자료-공유하기)

```sh
compiler/prototype/build/salus run examples/traceability.salproj
compiler/prototype/build/salus verify examples/traceability.salproj
```

### 여러 파일로 나눈 프로그램 실행하기

시작 소스의 `import dose.rate;`는 같은 디렉터리의 `dose/rate.sal`을 읽고, 호출은 `rate::ml_per_hour(...)`처럼 마지막 이름 성분을 붙여 쓴다. 다른 모듈에서는 `export fn`만 부를 수 있다. 공개 구조체·열거형은 `order::Order { ... }`, `order::Verdict::Accepted(r)`처럼 같은 한정자로 만들고 패턴으로 나누며, 이름이 같아도 정의 모듈이 다르면 다른 타입이다. 다른 모듈의 비공개 필드와 비공개 타입은 `E_MODULE_PRIVATE`로 막는다. 가져온 모듈 `dose.pump`는 자기 파일에서 태스크 스코프·CPU 잡·채널·가상 기한·원자 변수를 쓴다. 아래 예제는 세 실행 방식과 다섯 스케줄 순서에서 같은 열세 줄을 출력하며, 마지막 네 줄은 `segments 125, 1000 mL/h`, `pressure 40, 90 at tick 4`, `high pressure 1`, `true`다. 검증에서는 모듈에 나뉜 구현과 테스트의 요구사항 ID 5개와 테스트 6건을 확인한다. 누락된 모듈, 비공개 함수 호출, 가져온 모듈 안의 오류는 태스크 연산의 실패와 교착 상태를 포함해 원래 파일의 행·열로 보고한다. VS Code 린트는 저장하지 않은 버퍼를 디스크의 모듈과 함께 검사하고, 모듈의 진단은 그 모듈 파일에 표시한다. `--trace-mir`는 MIR 실행과 네이티브 빌드에서 적중마다 `hit ` 뒤에 `point`·`file`·`path`·`line`·`column`을 담은 JSON 객체가 오는 한 줄을 써서, 행·열이 같은 두 파일의 적중도 파일 번호(시작 소스는 0)와 경로로 구별한다. 파일 하나인 프로그램의 `hit 지점 행:열` 형식은 그대로다. 디버거 없는 실행 기록(`run --record`)과 재생(`replay`)은 연결한 모든 파일의 논리 이름과 해시를 v2 기록에 담아 AST·MIR에서 서로 바꿔 재생하고, 가져온 모듈이 바뀌면 실행 전에 거부한다. MIR 소스 디버거(`debug`, VS Code의 F5)는 로더가 읽은 파일 묶음을 판 1로 디버깅해, 파일마다 중단점·적중 횟수·조건을 따로 걸고 스택·패닉·데이터 중단점의 위치를 원래 파일로 보여 준다. 탐색한 스케줄도 `debug --schedule-path 경로 --expect-replay 식별값`으로 고정한다. VS Code에서는 **태스크 스케줄 탐색** 결과에서 고른 경로를 바로 MIR 디버거로 열거나, 소스·입력 지문과 함께 저장해 두었다가 창을 다시 연 뒤에도 **저장한 스케줄 재현**으로 다시 열 수 있다. 저장한 v2 기록은 같은 디버거로 읽기 전용 재생(`replay --debug`, VS Code의 **실행 기록 재생**)하며, 기록한 스케줄·가상 시계를 따르고 끝에서 결과를 대조한다. 디버그 세션 자체도 기록한다(`debug --record`, VS Code F5 구성의 `recordFile`). 적용한 리로드 없이 끝까지 실행한 세션은 디버거 없는 기록과 같은 v2 기록으로 재생하고, 끝나기 전에 멈춘 세션은 관찰한 앞부분과 멈춘 자리를 담은 중단 기록이 되고, 재생은 그 자리까지 실행한다(직전 판까지가 쓴 중단 기록과 단일 소스 중단 기록은 재생하지 않는다). 일반 디버그 세션과 기록하는 디버그 세션(터미널 `reload`, VS Code의 **수정한 함수 본문 적용**과 참여 파일의 저장 시 적용)에서는 시작 소스와 가져온 모듈의 함수 본문 편집을 한 리비전으로 적용하고, 이미 시작한 호출은 원래 본문으로 끝난다. 기록하는 세션은 적용한 판마다 교체 지점을 기록에 남긴다. 재생·경로 고정 세션은 시작할 때의 파일 묶음으로 고정한다. [여러 파일 핫 리로드](docs/usage.ko.md#여러-파일-프로그램에서-함수-본문-바꾸기) [여러 파일 디버깅](docs/usage.ko.md#여러-파일-프로그램을-디버거로-따라가기) · [여러 파일 실행 기록](docs/usage.ko.md#로컬-모듈을-가져온-프로그램의-실행-기록) · [v2 기록의 디버거 재생](docs/usage.ko.md#저장한-v2-기록을-디버거로-재생하기) · [디버그 세션 기록](docs/usage.ko.md#여러-파일-프로그램의-디버그-세션-기록하기) · [탐색 결과 디버그와 저장](editors/vscode/README.ko.md#여러-파일-프로그램의-탐색-결과-디버그하고-저장하기) [예제 프로젝트](examples/modules/infusion.salproj) · [규칙과 제한](docs/usage.ko.md#여러-파일을-모듈로-나누어-호출하기)

```sh
compiler/prototype/build/salus run examples/modules/app.sal
compiler/prototype/build/salus verify examples/modules/infusion.salproj
```

AI가 `fn`으로 시작하는 완전한 함수만 반환했을 때는 VS Code의 첫 문법 진단에서 **빠른 수정 → 모듈 선언 추가**를 선택한다. 선택된 `demo`를 프로젝트에서 사용할 모듈 이름으로 바꿀 수 있다. [편집 중 오류 수정](editors/vscode/README.ko.md#편집-중-오류-확인하기)

Salus 확장 0.33.0에는 AST·MIR 인터프리터와 CPU 잡 워커 풀을 지원하는 네이티브 컴파일러가 들어 있다. 폴더로 연 저장소에서 `examples/prototype.sal`을 열고 **▶ 현재 파일 실행**을 누르면 터미널에 `1 g`, `0 mm`, `accepted`가 차례로 표시된다. 네이티브 빌드에는 `clang++`가 필요하다. [확장 설치와 실행 예제](editors/vscode/README.ko.md#편집기에서-실행하고-빌드하기)

시작 파일을 고정하려면 편집기 **… → 프로젝트 실행 구성에 추가**에서 실행 방식을 고른다. **실행 및 디버그** 목록에서 추가한 구성을 선택하면 다른 파일을 편집하는 중에도 **Ctrl+F5**로 그 프로그램을 실행하고 **F5**로 디버깅한다. 저장한 태스크 스케줄도 같은 명령으로 `.vscode/launch.json`에 추가할 수 있다. [프로젝트 실행 구성](editors/vscode/README.ko.md#프로젝트의-시작-파일과-실행-방식-지정하기) · [스케줄 재현](editors/vscode/README.ko.md#탐색한-결과를-저장하고-다시-열기)

확장 회귀 시험은 저장소 루트에서 `make -C compiler/prototype`, `npm --prefix editors/vscode ci`, `npm --prefix editors/vscode test` 순서로 실행한다. 실제 편집기 시험은 창을 다시 열고 다른 실행 구성을 추가한 뒤에도 F5가 저장한 스케줄의 패닉에서 멈추는지 확인한다. [실제 VS Code에서 검증하기](editors/vscode/README.ko.md#소스에서-패키지-만들기)

### 편집 중 여러 오류 고치기

VS Code에서 `examples/fibonacci.sal`을 열고 `main`의 두 대입문에서 `fib(10)`과 `fib(46)`을 지워 세미콜론만 남긴다. **보기 → 문제**에 두 줄의 `E_SYNTAX`가 표시된다. 한 식을 복원하면 남은 오류만 보인다. 두 식을 모두 복원하고 **▶ 현재 파일 실행**을 누르면 `fib(10) = 55`와 `fib(46) = 1836311903`이 차례로 출력된다. 편집기는 한 번에 최대 50개의 진단을 요청한다. [피보나치 예제](examples/fibonacci.sal) · [린트 설정](editors/vscode/README.ko.md#편집-중-오류-확인하기)

`check --max-errors N`은 서명이 확정된 지역 함수의 본문에 오류가 있어도 뒤 문장을 검사한다. `python3 -IB tests/doc/test_compiler_examples.py`에서 §3.2 원문 전체의 37행 `E_MOVE`, 42행 `E_LIFETIME`, 48행 `E_BORROW`를 한 번에 확인한다. [원문 감사 결과](docs/prereg/p1a-doc-typecheck.ko.md#지역-함수-본문의-진단-복구)

저장소 루트에서 아래 명령으로 같은 파일을 검사하고 재귀 호출·구조체·`match`를 AST·MIR·네이티브에서 대조할 수 있다. 예제에 포함된 세 테스트의 기대 결과는 `3 passed, 0 failed, 0 errors`다. [터미널에서 오류 두 개 재현하기](docs/usage.ko.md#여러-진단을-한-번에-확인하기)

```sh
make -C compiler/prototype
compiler/prototype/build/salus check --max-errors 50 examples/fibonacci.sal
compiler/prototype/build/salus test --engines=both examples/fibonacci.sal
```

0.27.0의 구현 커밋 `250176f`에서 `python3 -IB tools/verify.py --full`의 기본 사례 38개와 전체 검증 24단계가 통과했다. 설치한 확장에서도 폴더와 단일 파일 창 양쪽에서 진단 두 개를 하나씩 고치는 동작을 확인했다.

### 패턴 분기 실행하기

`examples/match.sal`을 열고 **▶ 현재 파일 실행**을 누르면 대기열 상태 `empty`, `paused`, `ready`가 차례로 나온다. 이 예제는 `bool`과 `i32`를 리터럴, 정수 범위, `|`, `_`와 `if` 가드로 분류한다. 예제에서 마지막 `_ => "waiting",` 행을 지우면 VS Code의 **문제** 패널에 처리하지 않은 첫 값 `5`가 표시된다. [대기열 예제](examples/match.sal) · [패턴 문법과 실행 방법](docs/usage.ko.md#match로-대기열-상태-분류하기)

저장소 루트에서 다음 명령으로 경계값과 가드 동작을 AST·MIR·네이티브에서 대조한다. 예제에 포함된 두 테스트가 통과하면 `2 passed, 0 failed, 0 errors`가 나온다.

```sh
make -C compiler/prototype
compiler/prototype/build/salus test --engines=both examples/match.sal
```

### 열거형에서 값 꺼내기

`examples/enum.sal`의 `Job`은 대기 중인 `Idle`, 개수를 담는 `Queued(i32)`, 개수와 재시도 여부를 담는 `Held`를 구분한다. VS Code에서 **▶ 현재 파일 실행**을 누르면 `idle`, `queued 3`, `retry`, `held 7`이 출력된다. 마지막 `Job::Held` 분기를 지우면 린트가 누락된 변형을 이름으로 알려 준다. [예제 소스](examples/enum.sal) · [선언·분해·디버깅 실습](docs/usage.ko.md#열거형의-변형과-필드-꺼내기)

저장소 루트에서 `make -C compiler/prototype` 후 `compiler/prototype/build/salus test --engines=both examples/enum.sal`을 실행하면 AST·MIR·네이티브에서 음수 입력과 가드 분기를 대조한다. 두 테스트의 기대 결과는 `2 passed, 0 failed, 0 errors`다.

### 패턴이 맞으면 계속하고 실패하면 반환하기

`examples/pattern_bindings.sal`을 열고 **▶ 현재 파일 실행**을 누르면 `idle`, `ready 2`, `empty`, `review`가 차례로 나온다. `let … else`는 대기 중인 항목에서 일찍 반환하고, 두 다른 변형에서는 같은 이름 `count`를 다음 문장에 전달한다. 이어지는 `if let 1..=3 = count`는 해당 범위만 처리한다. 예제 11행의 `return`을 지우면 VS Code가 계속 진행할 수 있는 실패 블록을 `E_MATCH`로 표시한다. [예제 소스](examples/pattern_bindings.sal) · [패턴 바인딩 실습](docs/usage.ko.md#패턴이-맞을-때-변수-바인딩하기)

13행의 중단점 조건에 `if let 1..=3 = count { true } else { false }`를 넣으면 `ready 2`를 출력하기 직전에 멈춘다. 저장소 루트에서 빌드한 뒤 `compiler/prototype/build/salus test --engines=both examples/pattern_bindings.sal`로 같은 두 테스트를 AST·MIR·네이티브에서 대조할 수 있다. 기대 결과는 `2 passed, 0 failed, 0 errors`다.

### 문자열 코드로 응답 분류하기

VS Code에서 `examples/string_patterns.sal`을 열고 **▶ 현재 파일 실행**을 누른다. `REPLY|ACK`는 `accepted`, `REPLY|ack`는 `unknown`으로 분류된다. `match`의 마지막 `_ => "unknown",`을 지우면 린트가 나머지 문자열을 처리할 분기가 필요하다는 `E_MATCH`를 표시한다. 새 분기문은 `sal-match-str` 스니펫으로 시작할 수 있다. [실행 예제](examples/string_patterns.sal) · [예상 출력과 패턴 규칙](docs/usage.ko.md#문자열-패턴으로-응답-분류하기)

저장소 루트에서 `make -C compiler/prototype` 후 `compiler/prototype/build/salus test --engines=both examples/string_patterns.sal`을 실행하면 AST·MIR·네이티브에서 두 테스트를 대조한다. 기대 결과는 `2 passed, 0 failed, 0 errors`다.

### 응답을 한 줄씩 반복해서 읽기

VS Code에서 `examples/loops.sal`을 열고 **▶ 현재 파일 실행**을 누른다. 터미널에 `ACK`, 빈 줄, `BUSY`, `STOP`을 한 줄씩 입력하면 `accepted`, `retry`, `done`이 차례로 출력된다. `while let`은 매번 새 레코드를 읽고, 빈 줄에서는 `continue`로 다음 줄을 읽으며, `STOP`에서는 `break`로 끝난다. [실행 예제](examples/loops.sal) · [입력 파일·디버깅·소유권 실습](docs/usage.ko.md#while로-여러-줄의-입력-처리하기)

```sh
make -C compiler/prototype
printf 'ACK\n\nBUSY\nSTOP\n' | compiler/prototype/build/salus run examples/loops.sal
compiler/prototype/build/salus test --engines=both examples/loops.sal
```

마지막 명령은 조건을 매회 확인하는 경우와 입력이 처음부터 비어 있는 경우를 AST·MIR·네이티브에서 시험한다. 기대 결과는 `2 passed, 0 failed, 0 errors`다.

### 배치의 지연 시간 집계하기

`examples/batch_latency.sal`은 네 응답을 `for elapsed in samples`로 순회해 지연 시간을 합하고 200 ms 이상인 응답을 센다. `var total = 0[ms];`는 시간 단위를 유지하고, `var slow: i32 = 0;`는 조건을 만족할 때마다 `slow += 1;`로 갱신한다. VS Code에서 예제를 열고 **▶ 현재 파일 실행**을 누르면 `total 600 ms, slow 2`가 출력된다. [전체 예제](examples/batch_latency.sal) · [배열 순회와 소유권](docs/usage.ko.md#for로-고정-길이-배열-순회하기) · [재대입과 단위 오류 확인하기](docs/usage.ko.md#var로-배치의-지연-시간-집계하기)

```sh
make -C compiler/prototype
compiler/prototype/build/salus run examples/batch_latency.sal
compiler/prototype/build/salus test --engines=both examples/batch_latency.sal
```

마지막 명령은 경계값 200 ms를 포함하는 배치와 모든 값이 0 ms인 배치를 세 실행기에서 비교한다. 기대 결과는 `2 passed, 0 failed, 0 errors`다.

### 요구사항 ID로 구현을 찾고 테스트 실행하기

`examples/traceability.sal`을 열고 편집기 **… → 현재 파일 요구사항 추적**을 선택한다. 결과에는 배치 크기 요구사항 `REQ-BATCH-SIZE`와 용량 초과 통제 `RC-CAPACITY`를 구현한 함수, 각 ID에 연결한 테스트의 위치가 나온다. **… → ID로 테스트 실행**에서 `RC-CAPACITY`를 고르면 범위의 양 끝값과 범위 밖 값을 검사하는 두 테스트가 실행된다. [예제 소스](examples/traceability.sal) · [확장 사용법](editors/vscode/README.ko.md#요구사항별로-테스트하기)

저장소 루트에서 같은 연결을 확인하고 세 실행기의 실제 결과를 비교할 수 있다.

```sh
make -C compiler/prototype
compiler/prototype/build/salus trace examples/traceability.sal
compiler/prototype/build/salus test --verifies RC-CAPACITY --engines=both examples/traceability.sal
```

첫 명령으로 빌드한 뒤 추적 결과에서 `2 IDs, 0 issues (static links)`, 테스트 결과에서 `2 passed, 0 failed, 0 errors`를 확인한다. 여러 파일을 검사할 때는 디렉터리를 지정한다. 요구사항 목록과 대조하려면 `trace --requirements`를 사용한다. [목록 형식과 누락 진단](docs/usage.ko.md#요구사항과-테스트-연결-검사하기)

### 두 커밋 사이에 다시 실행할 테스트 찾기

저장소 루트에서 다음 명령을 실행하면 배치 크기 예제를 추가한 커밋을 그 부모와 비교한다. `accepts_count`에 연결된 요구사항과 위험 통제, 다시 실행할 `accepts_endpoints`와 `rejects_outside_range`가 나온다. 마지막 줄은 `4 changed functions, 2 IDs, 2 tests to rerun`이다.

```sh
make -C compiler/prototype
compiler/prototype/build/salus trace --impact 970f286..b6912f6 examples/traceability.sal
```

VS Code에서는 예제 파일의 **… → Git 변경 영향 분석**에서 같은 범위를 입력한다. **출력 → Salus 변경 영향**에 비교한 커밋의 소스 위치와 테스트 목록이 나온다. 저장 전 편집을 유지한 채 분석할 수 있다. 여러 파일의 연결을 확인하려면 탐색기에서 폴더를 우클릭해 같은 명령을 실행한다. [커밋 범위와 결과 판독](docs/usage.ko.md#커밋-사이의-변경-영향-분석하기) · [편집기에서 비교하기](editors/vscode/README.ko.md#git-변경-영향-분석하기)

### 위해 통제별로 검증하기

저장소 루트에서 위해 ID를 지정하면 연결된 시제품 사례와 관찰 결과를 확인할 수 있다. [P0 위해 분석표](spec/p0-hazards.md) · [보고서 읽는 법](docs/usage.ko.md#위해-통제-하나를-검증하기)

```sh
python3 -IB tools/verify.py --hazard HZ-P0-06
python3 -IB tools/verify.py --hazard HZ-P0-08 --json
```

첫 명령은 정상 종료와 패닉의 자원 해제 사례 3개를 실행한다. 작업 함수에서 패닉을 일으킨 사례는 `begin`, `audit:worker`, `audit:caller` 다음에 오류 위치를 출력해야 통과한다. 둘째 명령은 NaN이 양쪽 위치에서 전파되는지와 유한한 값의 경계를 확인한다. 여섯 단언을 모두 통과하면 `passed`다. 위해 통제에 대한 사람 검토 상태는 따로 표시한다.

### 잡만 구성하는 CPU 병렬 처리

채널을 기다리는 태스크는 `s.spawn`으로 실행하고 독립 계산은 `s.spawn_parallel`로 제출한다. 두 번째 인수로 개별 잡의 우선순위 `task::Priority::Low`, `Normal`, `High`를 선택한다. 기본값은 `Normal`이다. 참조 실행기는 준비된 CPU 잡에서 우선순위와 대기 순서로 다음 잡을 고른다. `s.join_next().await`는 제출 순서대로 결과를 돌려준다. [동작하는 예제](examples/cpu_jobs.sal) · [우선순위와 스코프 사용법](docs/usage.ko.md#cpu-잡의-우선순위와-결과-확인하기)

네이티브 실행 파일은 **워커마다 먼저 처리할 잡 등급과 차순위**를 받을 수 있다. `--job-worker-order High,Normal --job-worker-order Low,Normal`은 워커 두 개를 만든다. 첫 워커는 High, 둘째 워커는 Low를 먼저 꺼낸다. 각자 선호하는 큐가 비면 Normal을 처리한다. 잡이 도착하면 해당 등급을 맡은 유휴 워커가 깨어난다. [설정과 실제 배정 순서 확인](docs/usage.ko.md#워커별로-잡-등급-선택하기) · [원본 C++ 풀과의 비교](docs/prereg/thread-pool-jobs.ko.md#워커별-선호-등급과-차순위)

입력 길이를 미리 모를 때는 한 스코프에 제출하고 아직 회수하지 않은 잡 수를 제한할 수 있다. 스트림 예제는 입력 한 줄을 잡 하나로 제출하고 여덟 번째 제출 직후 가장 오래된 결과를 출력한다. 이후 한 자리씩 재사용하고 EOF에서 남은 결과를 회수하므로 256줄이 넘는 입력도 순서대로 처리한다. [스트림 예제](examples/windowed_jobs.sal) · [실행 및 검증 방법](docs/usage.ko.md#큰-입력을-일정한-수의-잡으로-처리하기)

JPEG-LS 무손실 프레임 65장을 한 장씩 맡긴 Apple M1 실험에서 배치 중앙값은 순차 67.66 ms, 등급별 Salus 4워커 19.32 ms, 원본 `thread_system` 4워커 19.02 ms였다. 9장을 8장과 1장으로 나누면 워커 두 개만 동시에 일할 수 있었다. 시제품은 자체 풀을 유지하며, 같은 코덱과 픽셀 정답으로 44개 구성을 다시 검증할 수 있다. [측정 조건·두 차례의 결과·재현 명령](docs/prereg/thread-pool-jobs.ko.md#jpeg-ls-프레임-복호화-비교)

```sh
make -C compiler/prototype
compiler/prototype/build/salus run --trace-tasks examples/cpu_jobs.sal
workdir=$(mktemp -d)
compiler/prototype/build/salus build --trace-tasks -o "$workdir/jobs" examples/cpu_jobs.sal
"$workdir/jobs" --job-stats
"$workdir/jobs" --job-worker-order Low,High --job-stats
```

일반 네이티브 실행 파일은 첫 CPU 잡에서 최대 4개의 워커를 자동으로 시작해 재사용한다. 첫 명령의 기본 배정에서는 합계가 100인 `High`를 먼저 워커에 보낸다. 둘째 명령의 단일 워커는 합계가 10인 `Low`를 먼저 꺼낸다. 프로그램은 먼저 제출한 10부터 받아 `tiles 10, 100, adjusted 115`를 출력한다. `--job-workers 0`은 순차 참조 실행을, `--job-workers 1`부터 `64`까지는 고정 크기 풀을 선택한다. VS Code의 **네이티브 빌드 후 실행**에도 같은 기본값이 적용된다. [워커 수 설정과 검수 방법](docs/usage.ko.md#네이티브-워커-풀로-잡-실행하기)

Apple M1에서 수동 카운터로 작성한 타일 예제(`beba0a6`)의 4096×1024 영상 집계 중앙값은 순차 직접 호출 33.64 ms, 256행씩 묶은 4워커 실행 12.59 ms였다. 512×256 영상을 4행씩 128개 잡으로 나눈 경우에는 순차 4.28 ms, 4워커 5.29 ms였다. 범위 순회로 바꾼 예제는 18개 구성에서 이전 버전과 픽셀 집계 결과가 일치했다. [측정 당시 소스와 재현 명령](docs/prereg/thread-pool-jobs.ko.md#salus-네이티브-잡의-실측)

외부 C++ 풀의 합성 16,384행 실험에서 전체 배치의 중앙값은 순차 2.117 ms, 워커 4개에 128행씩 제출하면 0.642 ms, 같은 워커에 한 행씩 제출하면 13.024 ms였다. 측정 프로그램은 매회 계산한 합을 순차 기대값과 직접 대조하고 용량 1인 큐의 초과 제출도 검사한다. CSV의 `checksum`은 두 실행에서 같은 기준 입력을 사용했는지 확인하는 값이다. [빌드·재현 명령](docs/prereg/thread-pool-jobs.ko.md#재현-방법) · [두 번 실행한 측정값](review/thread-pool/observed-macos-arm64.csv)

### 언어 실험 시제품 실행

[언어 실습](examples/language/README.md)에서는 포장 계획, 온도 기록, 입력 분류로 Salus 문법과 단위 타입을 익힌다.

[DICOM 루프백 실습](examples/dicom/README.md)은 Salus SCU와 SCP로 C-ECHO를 주고받고 로컬 CT 파일을 C-STORE로 전송하고 보관한다. 보관한 파일은 Study Root의 C-FIND로 조회하고 C-MOVE(별도 수신기로)나 C-GET(같은 연결로)으로 가져온다.

다중 모듈 `.salproj` 도메인 예제 프로젝트는 열 가지다. [생체신호 조기경보 모니터](examples/vital_monitor/README.md)는 범위 타입·온도·혈압·의료 코드(LOINC·SNOMED CT·KCD-9)·PHI 비노출 감사와 위험 통제를, [임상병리 검체 분석 파이프라인](examples/lab_pipeline/README.md)은 제네릭 구조체·`Vec` 필터링·파이프(`|>`)·튜플·선택 값(`T?`)·희석 농도 단위를, [CT/MRI 3D 좌표 정합 검증기](examples/ct_registration/README.md)는 `Point3<Lps>`/`Point3<Ras>` 명시 변환·슬라이스 촬영 범위·`loop` 기반 랜드마크 QC를, [HL7 응급실 메시지 라우터](examples/hl7_triage/README.md)는 파이프 구분 메시지 파싱·PHI 격리·병렬 CPU 잡·가상 시계 기한 취소(`timeout_at`)를, [의료기기 감시자 및 장애 복구](examples/device_supervisor/README.md)는 `task::supervise` 재시작 예산·`Arc<T>` 설정 공유·`AtomicI32`·RAII 인터록 소멸자를, [임상 용어 코드 검증 및 컨셉 다형성 평가기](examples/med_coding/README.md)는 런타임 `loinc::parse`/`snomed::parse`/`kcd8::parse`/`kcd9::parse`·`concept`/`impl` 제네릭 제약·`#[derive(Clone)]`을, [이진 생체신호 패킷 인코더·디코더](examples/telemetry_frame/README.md)는 선형 소유 `Bytes` 버퍼·빅엔디언 코덱·체크섬 무결성 검증·고정 배열(`[i32; 4]`) 파형 통계를, [스마트 주입 펌프 상태 머신 및 약물 용량 가드레일](examples/infusion_pump/README.md)은 복합 UCUM 단위(`kg`·`mg/kg`·`mg/mL`·`mL/h`)·DERS 연성/경성 한도·완전 일치 상태 머신 전이표와 RAII 밸브 클램프를, [DICOM 메타데이터 비식별화 및 Part 10 인제스트 검증기](examples/dicom_deid/README.md)는 PS3.15 `Phi` 비노출 비식별화·UID/SOP Class/Transfer Syntax 화이트리스트·Part 10 `128B+"DICM"` 프리앰블 검증을, [PACS 연동 워크플로우 오케스트레이터](examples/pacs_router/README.md)는 DICOM AE Title 검증·`Phi` 격리 MWL 처방 대조·`task::supervise` C-STORE 재시도/격상·다중 PACS 병행 팬아웃(`timeout_at`)을 세 실행기(`salus verify`)로 검증한다.

사용 가능한 다양한 프로젝트 형태 예제 여섯 가지도 제공한다. [임베디드 무런타임 PID 온도 제어 커널](examples/embedded_pid/README.md)은 `salus emit-llvm --no-salus-runtime`으로 `libsalus_rt.a` 없이 단독 링크되는 임베디드 워치독과 PID 제어기를, [임상 약동학 라이브러리 패키지](examples/clinical_math_lib/README.md)는 `main()` 없는 라이브러리 모듈(`salus check --library`)과 대화형 `salus repl` 워크플로를, [표준입력 감사 스트림 CLI](examples/audit_stream_cli/README.md)는 `io::read_line()` 파이프 처리와 `--record --embed-input`/`salus replay` 결정적 재생을, [HL7 v2 MLLP 루프백 TCP 브리지](examples/mllp_bridge/README.md)는 `tcp::listen_loopback_plaintext`/`tcp::connect_loopback_plaintext` 기반 실소켓 서버·클라이언트를, [원자적 파일 발행 리포트 보관함](examples/report_vault/README.md)은 `file::publish_new`(덮어쓰기 금지)와 `file::read` 무결성 검증 CLI를, [병렬 CPU 워커 풀 생체신호 배치 엔진](examples/signal_batch/README.md)은 `s.spawn_parallel` 우선순위 잡·네이티브 `--job-workers auto`·`--explore-schedules` 스케줄 탐색을 다룬다.

[TUI 아키텍처(ADR-011)](docs/tui-architecture.md) Phase 1(Tier 0) 결정적 TUI 예제 세 가지도 제공한다. [`med.ops` 격리 영상 조정 대시보드 TUI](examples/med_ops_tui/README.md)는 `Phi<str>` 비노출 대리 식별자·좌우 대조 확인 게이트·와일드카드 금지·유휴 잠금을, [중환자실 다중 베드 바이탈 모니터 TUI](examples/icu_dashboard_tui/README.md)는 경보 우선순위·확인 후 악화 재경보·한글(CJK) 표시 폭 계산·ANSI/텍스트 배지 병기를, [4패널 영상 뷰어 상태 모델 TUI](examples/viewer_state_tui/README.md)는 공유 `Point3<Lps>`/`Point3<Ras>` 명시 변환·Window/Level 프리셋·환자 맥락 전환 시 즉시 가림을 세 실행기(`salus verify`)로 검증한다.

v1.1/v1.2 후보 평가 예제로 [DICOM Modality Worklist(MWL) 인수 평가 예제](examples/dicom_mwl/README.md)(`#97`), [DICOM Storage Commitment 인수 평가 예제](examples/dicom_stgcmt/README.md)(`#102`), [DICOM MPPS 인수 평가 예제](examples/dicom_mpps/README.md)(`#99`), [FHIR R4 vs IG 프로파일 검증 인수 평가 예제](examples/fhir_ig_validator/README.md)(`#95`), [FHIRPath IG 불변식 부분집합 예제](examples/fhirpath_subset/README.md)(`#94`), [FHIR R4 vs R5 호환 경계 예제](examples/fhir_r5_compat/README.md)(`#90`), [3D 볼륨 구성·측정 인수 평가 예제](examples/volume_3d_measure/README.md)(`#80`)를 제공한다. MWL은 Scheduled Procedure Step 매칭 키·한글 문자셋(`ISO_IR 192`/`ISO 2022 IR 149`)·와일드카드 과노출 차단·동명이인 생년월일 대조를, Storage Commitment는 영속 `fsync` 판정·응답 지연·부분 실패·재시작 저널 복구·로컬 삭제 게이트를, MPPS는 `N-CREATE`/`N-SET` 상태 전이·중복 생성(`0x0111`)·순서 오류(`0x0112`)·종결 불변성(`0x0110`)·완료/중단 게이트를, FHIR IG 검증은 기본 R4 통과 vs KR Core 카디널리티·LOINC 바인딩 위반 분리 및 `modifierExtension` 차단을, FHIRPath 부분집합은 3치 논리·빈 컬렉션 전파·미지원 연산(`resolve`/`memberOf`/`matches`) fail-closed 진단·깊이 상한을, FHIR R5 호환 경계는 `fhirVersion` 협상·`MedicationRequest`/`DiagnosticReport`/`Observation` 차이·무음 변환 차단을, 3D 볼륨 측정은 IPP 단조 정렬·간격 균일성·갠트리 틸트 차단·`Point3<Lps>`/`Point3<Ras>` 명시 변환·3D 거리(`≤ 0.1 mm`) 및 병변 부피 계산을 독립 Python 오라클(`tests/dicom/test_mwl_acceptance.py`, `tests/dicom/test_stgcmt_acceptance.py`, `tests/dicom/test_mpps_acceptance.py`, `tests/prototype/test_fhir_ig_acceptance.py`, `tests/prototype/test_fhirpath_acceptance.py`, `tests/prototype/test_fhir_r5_acceptance.py`, `tests/prototype/test_volume_3d_acceptance.py`)과 세 실행기에서 검증한다.

직접 작성한 예제·구현·테스트의 설명 주석과 문서 문자열은 한국어로 쓴다. 함수명, 명령줄 옵션, 진단 코드는 소스와 실행 결과에서 같은 표기로 찾을 수 있게 원문을 쓴다.

`examples/` 바로 아래의 Salus 소스 28개 중 25개는 시제품에서 실행한다. 소스의 한국어 주석에서 단위, 입력 경계, 잡의 배정·회수 순서와 기대 결과를 확인할 수 있다. 예를 들어 `salus test --engines=both examples/integers.sal`은 음수 정수 나눗셈을, 같은 명령에 `examples/windowed_jobs.sal`을 주면 한글·빈 필드의 바이트 수를 세 실행기에서 검증한다. [정수 예제](examples/integers.sal) · [입력 창을 둔 잡 예제](examples/windowed_jobs.sal)

주입 속도, 영상 게이트웨이, 4분할 뷰어는 제품 설계 예제다. 세 파일의 첫 주석에는 검증 방법이 있다. 저장소 루트에서 `python3 -IB tools/doccheck/check.py --syntax`를 실행하면 문서 예제와 함께 문법을 검사한다. [주입 속도](examples/infusion_rate.sal) · [영상 게이트웨이](examples/radiology_gateway.sal) · [4분할 뷰어](examples/viewer_4panel.sal)

검수할 때는 저장소 루트에서 `python3 tools/verify.py`를 실행한다. 정수 문맥, 조건 분기의 출력과 반환값, 오류 발생 시점, 의료 진단과 수정 결과를 확인한다. `--full`로 Rust 비교와 자동 파일럿까지 실행할 수 있다. [준비물과 결과 읽는 법](docs/usage.ko.md#한-번에-검증하기)

C++20 컴파일러와 GNU Make가 있으면 저장소 루트에서 시제품을 빌드할 수 있다. 예제는 질량을 더해 g으로 환산하고, RAS 좌표를 LPS로 변환해 거리를 구한 뒤 일반 로그를 남긴다.

```sh
make -C compiler/prototype
compiler/prototype/build/salus check examples/prototype.sal
compiler/prototype/build/salus run examples/prototype.sal
```

예상 출력은 차례로 `1 g`, `0 mm`, `accepted`다. 같은 파일을 `run --engine mir` 또는 `build`로도 실행할 수 있다. `check`는 성공하면 조용히 끝난다. 진단을 보려면 `compiler/prototype/build/salus check tests/prototype/cases/frame.sal`을 실행한다. 좌표 변환을 생략한 줄에 `E_SPACE`가 나온다. [MIR과 네이티브에서 좌표 예제 실행하기](docs/usage.ko.md#ras와-lps를-맞춰-거리-계산하기) · [정상 예제](examples/prototype.sal) · [세 가지 오류 예제](tests/prototype/cases)

Salus에서 작성한 단위 테스트는 `compiler/prototype/build/salus test --engines=both examples/logic.sal`로 실행한다. VS Code의 **테스트** 보기에서는 함수 하나만 선택하거나 같은 테스트를 세 실행기에서 비교할 수 있다. [단위 테스트 사용법](docs/usage.ko.md#salus-단위-테스트-실행하기)

단위 환산을 검증하려면 빌드 후 `python3 -B review/m1-units/rehearse.py`를 실행한다. UCUM 정의에서 분수로 구한 값과 시제품 출력을 대조하고, 차원이 다른 식에는 예상 진단이 나오는지 확인한다. [환산 사례와 결과 판독](docs/prereg/m1-unit-oracle.md)

독립 CLI 시험은 `make -C compiler/prototype test`로 실행한다(Python 3). 메모리 오류와 정의되지 않은 동작을 검사하려면 아래의 새니타이저 빌드를 사용한다. Rust와의 비교에는 Cargo와 rustc가 필요하다.

```sh
make -C compiler/prototype BUILD_DIR=build-sanitize CXXFLAGS='-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined' test
cargo test --locked --manifest-path review/prototype-rust/Cargo.toml
python3 tests/prototype/test_comparison.py
```

진단 비교 파일럿에서는 두 언어로 결함을 고치는 과제를 실행하고, 수정 시간과 결과를 로컬에 기록할 수 있다. 리허설을 재현하려면 저장소 루트에서 `python3 tests/prototype/test_pilot.py`를 실행한다. [진행 절차](docs/prereg/prototype-diagnostics-pilot.md) · [참가자용 안내](review/prototype-pilot/participant.md)

M2의 A01 리허설은 `make -C compiler/prototype` 후 `python3 -IB review/m2-equivalence/rehearse.py --engine all`로 실행한다. 같은 합성 메시지 8건을 Rust와 Salus의 AST·MIR·네이티브 처리기에 보내고, 실제 ACK·최종 FHIR Patient·감사 기록을 기대값과 대조한다. 로컬 FHIR R4 서버 주소를 `--fhir-base`로 지정하면 실제 TCP로 메시지를 보내고 서버에서 Patient를 다시 읽는다. [실행 방법과 종료 코드](docs/prereg/m2-a01-equivalence.ko.md#rust와-salus의-실행-비교) · [HAPI FHIR로 재현하기](docs/prereg/m2-a01-equivalence.ko.md#tcp와-fhir-r4로-재현하기) · [수신기 재시작과 재전송](docs/prereg/m2-a01-equivalence.ko.md#수신기-재시작과-재전송)

G2 계획의 관측 지점별 사례 수는 `python3 -B review/g2-coverage/audit.py plan review/g2-coverage/plan.json`으로 확인한다. 시제품은 함수 호출·분기, 정수·계약·배열 경계 오류, 자원 해제와 동시성 사례를 실행한다. 채널 수신과 원자적 읽기는 같은 소스에서 스케줄만 바꿔 비교할 수 있다. [채널 실행과 추적](docs/usage.ko.md#채널의-수신-순서-확인하기) · [가상 시계와 타임아웃](docs/usage.ko.md#가상-시계로-타임아웃-재현하기) · [원자 연산과 반환값](docs/usage.ko.md#원자적-읽기의-반환값-확인하기) · [G2 실행 기록](docs/prereg/g2-coverage.md)

MIR 인터프리터와 네이티브 실행 파일에서 G2 사전 등록 16건을 모두 실행할 수 있다. `make -C compiler/prototype` 후 `python3 -IB review/g2-coverage/measure.py`를 실행하면 사례별 출력·반환값·패닉 위치와 24개 관측 지점의 커버리지 하한을 확인한다. 타임아웃 사례는 자식의 가드 해제부터 부모의 재개까지 대조한다. 원자적 읽기 두 사례는 같은 네이티브 실행 파일에 스케줄만 바꿔 각각 1과 0을 얻는다. [두 엔진 사용법](docs/usage.ko.md#같은-소스를-mir과-네이티브로-실행하기) · [16건 실측 결과](docs/prereg/g2-coverage.ko.md#가상-시간과-원자-연산까지-포함한-16건-실측)

온도 환산과 정적 거부를 포함한 시제품 단위 시험 398건을 두 엔진 경로에서 오라클과 대조하려면 `python3 -IB review/m1-units/rehearse.py --engines both`를 실행한다. G2의 네이티브 메모리 검사는 `make -C compiler/prototype all sanitized-runtime`으로 준비하고 `python3 -IB review/g2-coverage/measure.py --sanitize-native`로 실행한다. [재현 방법과 JSON 판독법](docs/usage.ko.md#단위-환산과-네이티브-메모리-검사-재현하기)

### 제품 툴체인 설계

```text
salus new | run | repl | debug | replay | test [--engines=both] | build [--release]
      fmt | lint | doc | trace | sbom | audit | evidence
```

## 6. 상태

개발 작업을 하나 마칠 때마다 같은 커밋에서 루트 `README.md`를 갱신한다. 달라진 동작과 직접 확인할 명령이나 예제, 기대 결과를 해당 절에 적는다.

결정론적 성능 보장 시험(`tests/perf/test_perf_guarantees.py` 14건)을 `tools/verify.py --fast`의 `perf-guarantees` 단계로 연결하고, 컴파일러·런타임 핫 경로 최적화(`mir_llvm.cpp` `@salus_fail`/`@salus_raise` `cold noreturn`, `mir_vm.cpp` `run_frames` `try/catch` 루프 외부화·`checked_i32` 인라인 빠른 경로·프레임 슬롯 풀링)와 3-엔진·병렬 워커 풀·컴파일러 처리량 벤치마크 하네스(`tools/bench.py`, `tests/bench/*.sal`)를 추가했다(이슈 #123). `call_loop` 50,000회 호출 MIR 중앙값이 19.40 ms에서 15.94 ms(-17.8%)로 단축되었으며, 4워커 네이티브 병렬 잡은 1워커 대비 3.55배(256.13 ms→72.16 ms) 확장을 확인했다. [성능 보장 시험·벤치마크 기록](docs/prereg/perf-guarantees-and-benchmarks.md)

P1a 종료 판정에 필요한 동결 UI 세트 결과(`DiagnosticsCatalog.test_p1a_ui_baseline`), `#8`~`#11`·`#29`·`#33`~`#35`·`#92`·`#100` 완료 근거, 위해 통제 23건(실행 검수 13건 통과, 후속 단계 설계 연결 10건)의 검증 ID, 그리고 남은 미달 기준과 판정자(`kcenon`)를 정리했다(이슈 #16). 소유자 최종 승인 전까지 P1a 종료 판정은 "대기"로 둔다. [P1a 종료 판정 근거 모음](docs/prereg/p1a-exit-evidence.md)

기준판(`eb01755`)의 설계 예제 차단 원문 22건을 현재 기준(`1bc26de`) 좌표·담당 이슈/유보 단계·가려진 기대 오류 도달 여부로 전수 대조해 기록했다(이슈 #35). README 64행은 지정 진단 일치(65:19 `E_BORROW`)로 해소됐고, §2.6(185→192), §2.7(201→209), §5.2 MLLP(136→144), §6.1(45→46) 등 9건이 다음 차단점으로 전진했다. 전체 집계는 설계 문법 `157/157`, 컴파일러 검사 `accepted=114`, `expected-errors=15`, `blocked=20`, `diagnostic-mismatch=1`, `deferred=7`이며 `python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus`로 확인한다. [22건 전수 대조표](docs/prereg/p1a-doc-typecheck.ko.md#기준판eb01755-22개-차단-원문의-좌표단계기대-오류-대조-이슈-35)

수정 확인 대기 중인 처리계 이상 9건(`ANO-001`·`002`·`005`~`011`)의 수정 커밋·회귀 명령·`e8904c9`(macOS arm64) 재실행 결과와 남은 종결 요건(별도 세션 재확인 및 `kcenon` 종결 판정)을 대조표로 정리했다(이슈 #100). 9건 모두 현재 회귀 시험을 통과하며, 소유자 종결 기록 전까지 상태는 "수정 확인 대기"를 유지한다. [종결 근거 대조표](docs/anomalies.ko.md#수정-확인-대기-항목의-종결-근거-대조-2026-12-06-이슈-100)

`#[derive(Clone)]`의 최소 실행 경로와 컴파일 시점 격리를 구현했다(이슈 #29). 구조체 앞의 `#[derive(...)]` 속성을 파싱해 파일·네트워크 I/O 없는 컴파일러 내부 순수 AST 변환기(최대 256필드 한도)로 `&self -> Self` 복제 메서드를 결정적으로 생성하며, 확장된 본문의 오류는 원래 필드 선언 위치에 보고한다. 미지원 파생(`DicomIod` 등)은 `#[derive(...)]` 원문 위치에서 `E_TYPE`으로 거부한다. 설계서 §6.1 DICOM 원문(`docs/06-pacs-3d.md`)은 이제 45행 `#[derive(DicomIod)]`를 지나 46행 `#[iod(CtImage)]` 속성에서 멈추며, `#[iod]`·`#[tag]` 필드 속성과 DICOM IOD 코드 생성은 P3b 과제로 남는다. `make -C compiler/prototype` 뒤 `python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus -k derive`와 `python3 -IB tests/unit/test_frontend.py`로 확인한다.

`concept` 선언과 `impl Concept for Type` 블록을 파서·타입 검사기와 자유 함수 제네릭 제약(`<T: Concept>`)에 연결했다(이슈 #34). `impl` 블록은 요구 메서드의 누락을 `impl` 선언 위치에, 수신자·매개변수·반환 타입 불일치를 원래 메서드 선언 위치에 `E_TYPE`으로 진단하며, 제약을 만족하는 호출은 AST·MIR·네이티브에서 단형화되어 실행되고 미구현 타입은 호출 인자 위치에서 `E_TYPE`으로 거부된다. 설계서 §2.7 원문(`docs/02-syntax.md`)의 첫 진단은 201행 `concept` 구문 오류에서 209행 슬라이스 매개변수 구문으로 옮겨갔다. `make -C compiler/prototype` 뒤 `python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus -k concept`로 확인한다.

단위 다형 함수의 반환 단위 추론 대안을 P1a 폴백 규칙(`Quantity` 컨셉과 같은 단위를 받는 시그니처, 로드맵 8.10)으로 판정하고, 시제품에 `fn f<Q: Quantity>(...)` 자유 함수 선언·호출 단형화를 구현했다(이슈 #33). `scale<Q: Quantity>(a: Q, k: f64) -> Q`, `approx_eq<Q: Quantity>(a: Q, b: Q, tol: Q) -> bool`, `ratio<Q: Quantity>(a: Q, b: Q) -> f64[1]`이 서로 다른 단위(`f64[mg]`, `f64[mL/h]`)에 대해 단형화되어 AST·MIR·네이티브에서 실행되며, 단위 없는 스칼라 전달은 `E_TYPE`, 서로 다른 차원 인자 혼용·반환 단위 불일치 대입은 `E_UNIT`으로 거부된다. `make -C compiler/prototype` 뒤 `python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus -k quantity_poly`로 확인한다. [로드맵 8.10](docs/08-roadmap.ko.md#810-연구-과제의-기한과-폴백)

네이티브 워커 경계(`s.spawn_parallel`)에 소유 이동(`Send`)과 공유 참조(`Sync`)의 재귀적 정적 판정(`is_send_type`·`is_sync_type`)을 연결하고 CL-07 UI 사례를 추가했다(이슈 #11). `!Sync`인 `Cell<i32>` 참조와 `!Sync` 필드를 품은 구조체 참조는 `E_TYPE`으로, `!Sync`를 감싼 `Arc<Cell<i32>>`는 `!Send` `E_TYPE`으로, `Sync` 구조체 참조는 `E_BORROW`로, 이동 전용 소유 값은 `E_MOVE`로 거부하며, 단일 스레드 `s.spawn`의 `Channel<i32>`·`AtomicI32` 공유와 네이티브 워커의 복사 스칼라·단위 수량·문자열·배열 전달을 대조한다. `tests/claims/CL-07/`(허용 1건·거부 5건)을 `OBSERVED`로 등록했고 `make -C compiler/prototype` 뒤 `python3 -IB tests/claims/test_claims.py`로 확인한다. [동시성 검사 기록](docs/prereg/claims-p1a-tested.ko.md#2026-12-06-cl-07-sendsync-검사)

정수 기반 범위 타입(`u8`·`u16`·`u32`·`i32`·`i64`)에 외부 스칼라 문자열 역직렬화 경로 `T::from_str(text: str) -> Result<T, ParseError>`를 세 실행기에 더했다(이슈 #10, CL-12). 엄격한 10진 정수 문자열만 파싱해 기존 범위 경계 검사(`lo..=hi`, `lo..hi`)를 통과시키고, 형식 오류·기반 타입 범위 초과는 `Err(ParseError::InvalidScalar)`, 선언 범위 초과는 `Err(ParseError::OutOfRange)`로 돌려주며 상수 문맥에서는 `E_TYPE`으로 거부한다. `tests/claims/CL-12/`에 포함 경계·제외 경계·범위 안팎·잘못된 입력 8종·`?` 전파의 허용 사례와 상수 `of` 초과·리터럴 우회·상수 `from_str`·코드 체계 혼용의 거부 사례 4건을 추가해 `OBSERVED`로 등록했다. `make -C compiler/prototype` 뒤 `python3 -IB tests/claims/test_claims.py`로 AST·MIR·네이티브 대조를 확인한다. [역직렬화 기록](docs/prereg/claims-p1a-tested.ko.md#2026-12-06-cl-12-역직렬화-경로)

메서드 인자로 직접 전달한 `move` 클로저의 캡처·소유권·소멸 순서를 검증하고 MLLP 원문의 136행 차단을 해소했다(이슈 #9). 문서용 `med/hl7/v2/mllp.sal`의 `Server`에 `export fn on_message<F: Fn>(self, handler: F) -> Server { ... }`를 더해, §5.2 MLLP 원문의 첫 진단이 136:21 `E_TYPE`에서 144:21 `E_MATCH`(문서용 `v251::Message`의 단일 변형으로 인한 `other` 갈래 도달 불가)로 옮겨갔다. 의료 라이브러리 없는 독립 수신자에서 인라인 `move` 클로저와 지역 `let` 바인딩 클로저가 소유 구조체 소멸자와 `Arc<Client>` 캡처까지 AST·MIR·네이티브에서 같은 출력·소멸 순서를 내고, 이동 후 재사용(`E_MOVE`)·매개변수 타입 불일치(`E_TYPE`)·`FnMut` 전달(`E_TYPE`)이 거부됨을 확인했다. `python3 -IB tests/doc/test_compiler_examples.py -k test_inline_move_closure_method_argument_matches_bound_closure_and_checks_ownership`으로 확인한다. [기록](docs/prereg/p1a-doc-typecheck.ko.md#메서드-인자로-전달한-move-클로저의-캡처와-소유권)

비동기 클로저 안에서 캡처한 지역 값에 선언되지 않은 메서드를 부르거나 없는 필드를 읽을 때 소유 캡처 `E_TYPE` 대신 호출·접근 위치의 `E_NAME`을 내도록 고쳤다([ANO-011](docs/anomalies.md)). `closure_free_names`가 미해석 멤버를 소유 캡처로 분류하지 않고 `check_field`·`check_method`와 같은 위치·진단을 모으며, 같은 클로저에 실제 공유 대여 캡처가 있으면 `E_BORROW`를 먼저 보고한다. `put`을 뺀 README 사본은 이제 65:19 `E_TYPE` 대신 67:37 `E_NAME`(`med.pacs.store::Quarantine has no method \`.put()\``)으로 막힌다. `python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus -k async_closure_missing`과 `python3 -IB tests/doc/test_compiler_examples.py -k test_original_pacs_servers_pass_accept_and_record_whether_borrow_markers_are_reached`로 확인한다.

패턴 가드에서 대여한 필드를 역참조한다(이슈 #92). 설계 예제 §2.6의 185행 `*measured > *limit * 1.5`가 이제 읽히고 검사된다. 공유 대여한 `Vec`의 원소(`for a in &alarms`)를 `match`한 패턴이 묶은 `bool`·`i32`·`i64`·`f32`·`f64`(단위 수량 포함)만 `*name`으로 읽으며, 결과는 단위를 유지한 사본이다. 참조가 아닌 값의 `*`는 그 위치에서 `E_TYPE`, 빌린 열거형·구조체·문자열처럼 복사할 수 없는 대여 값의 `*`는 `E_BORROW`, `*r = v`와 대여한 바인딩이지만 아직 받지 않는 타입(`u8` 등 다른 정수, 범위 타입, `str`)의 `*`는 `E_TYPE`이다. 원문 176–189행을 같은 좌표에 두고 183행만 `for` 머리로 바꾼 소스에서, 한계 100 mL/h의 정확히 1.5배(150)와 그 binary64 바로 아래 값은 다음 갈래, 바로 위 값은 가드 갈래를 고르는 것을 AST·MIR·네이티브에서 대조했다. 단위 없는 실수나 다른 차원과의 비교는 185행에서 `E_UNIT`이다. 전체 원문의 첫 진단은 185:48에서 192:39(두 인자 `Map<K, V>`)로 옮겨갔고, 문서 감사 수치는 그대로다. 183행의 공유 열거형 매개변수 `a: &Alarm`, 범위 타입 등 그 밖의 `Copy` 값, `&mut`을 통한 대입은 아직 없다. `python3 -IB tests/doc/test_compiler_examples.py -k alarm_guard`로 확인한다. [기록](docs/prereg/p1a-doc-typecheck.ko.md#패턴-가드에서-대여한-필드의-역참조)

문서 검사에서 §2.9 클로저·파이프라인, §2.10 비동기 스코프, §7.3 주입 속도 계약 예제의 입력 문맥을 연결했다(이슈 #93·#96·#98). 원문과 처리계는 바꾸지 않았고 문서 검사용 선언 세 파일과 등록 문맥만 더했다. 제품 API의 서명은 정하지 않았다. §2.9는 미선언 `values` 대신 같은 행의 **245:26** `map`에 넘긴 인라인 클로저에서 멈춘다. 본문 전체가 래퍼 함수 하나이고 시제품은 함수 본문 검사가 진단으로 끝나면 그 뒤 문장을 검사하지 않으므로, 246–258행은 전체 감사에서 검사되지 않는다. 246행의 `var`를 `let`으로 바꾼 사본은 호출이 없어도 거부되는데, 문서는 "호출하려면 `var`로 받는다"고 적어 [ANO-012](docs/anomalies.md)로 접수했다. 245행만 비운 사본에서는 파이프라인의 각 단계가 앞 단계의 반환을 인자로 타입 대조하고(단계 반환을 어긋나게 선언하면 250·251행에서 `E_TYPE`), 미지원 `stream::sink`에서 멈춘다. §2.10은 `PacsClient`를 지나 284행 반복자 연쇄와 **288:13** `E_TYPE`(자식 태스크가 값을 돌려준다)에서 멈춘다. 288행 표지 `E_BORROW`와 코드가 달라 블록이 **진단 불일치**가 됐다. 표지가 일치하려면 값을 돌려주는 `spawn`이 필요하며, 반환을 지운 사본에서는 `&pacs`의 `E_BORROW`로 일치한다. 289행은 그 뒤라 미관측이다. §7.3은 검사기가 선언만 있는 모듈 블록에도 `doc_imports`를 받게 해 `RateError`·`MAX_RATE`를 연결했고, 117행 `map_or`의 클로저, 132행 `Result` 비교, 139행 `is_err`에서 멈춘다. 검사되지 않는 118–127행 본문은 원문 그대로 세 실행기에서 실행해, 상한 초과(상한 바로 위 값 포함)를 잘라 내지 않고 `AboveLimit`로, NaN·무한대·음수를 `Invalid`로 거부하고 경계값을 통과시키는 것을 확인했다. 품질 지표 요약(`tools/quality.py`)도 진단 불일치를 따로 적는다. 원문 107건은 통과 73, 지정 진단 일치 6, 차단 20, 진단 불일치 1, 유보 7이다. `python3 -IB tests/doc/test_compiler_examples.py -k section_2_9_registered -k section_2_10_registered -k section_7_3 -k module_block`와 `python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus`로 확인한다. [원문 대조 기록](docs/prereg/p1a-doc-typecheck.ko.md#클로저비동기주입-속도-예제의-입력-문맥)

문서 검사에서 두 PACS 예제의 `Scp.accept`와 §5.2 FHIR 변환의 `v251::AdtA01`을 해석한다(이슈 #8·#15). 원문은 바꾸지 않았고 문서 검사용 선언과 등록 문맥만 더했다. 문서용 `Scp.accept`는 README에서 `[SopClass; 2]`, §6.2에서 `StorageSopClasses`를 받아 `Scp`를 돌려준다. 시제품에는 두 형태를 한 서명으로 받을 수단이 없어 블록마다 선언 파일을 나눴고, 다른 타입(문자열, 전송 구문 상수, 상대 문서의 인자)은 원문 행에서 `E_TYPE`으로 거부된다. README에는 65행 주석과 67행 호출을 근거로 문서용 `Quarantine`에 공유 수신자 `put`을 더해, 65행의 `E_BORROW` 표지가 실제 진단과 일치한다(블록은 지정 진단 일치). 이 선언에서 대조되는 것은 수신자가 공유 대여라는 점뿐이고, 인자·반환 타입과 그 뒤의 본문은 검사되지 않는다. `put`을 빼면 같은 자리에서 소유 캡처의 `E_TYPE`이 나는데, 이는 비동기 클로저 안의 없는 메서드를 `E_NAME`으로 보고하지 않는 처리계의 진단 결함이라 [ANO-011](docs/anomalies.md)로 접수했다(처리계는 고치지 않았다). FHIR 변환 블록에는 기존 문서용 `med.hl7.v2.v251`을 등록하고, 검사기의 새 섹션 키 `module_imports`로 합성 import 한 줄을 더했다. 이 연결을 빼면 167행 24열의 `E_NAME`이 다시 나고, 선언 이름을 바꾸면 같은 자리에서 "`AdtA01`이 없다"는 `E_NAME`이 난다. 다음에 막히는 자리는 §6.2가 **90:10** `accept_transfer_syntaxes`(92·97행의 `E_BORROW` 표지에는 닿지 못한다), FHIR 변환이 **167:42** 등록하지 않은 `r4::Patient`다. 원문 107건은 통과 73, 지정 진단 일치 6, 차단 21, 진단 불일치 0, 유보 7이다. 제품 API의 서명은 정하지 않았다. `python3 -IB tests/doc/test_compiler_examples.py -k scp_accept -k pacs_servers -k fhir_conversion_resolves`와 `python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus`로 확인한다. [원문 대조 기록](docs/prereg/p1a-doc-typecheck.ko.md#pacs-서버의-sop-수락과-fhir-변환-입력의-문서-문맥)

읽지 않은 `Result`를 담은 `var`에 다시 대입하면 첫 값의 실패가 진단 없이 사라지던 구멍을 막았다(이슈 #14, ANO-010, CL-08·HZ-P0-09). `var pending = store(300); pending = store(7); pending?;`는 이제 둘째 문장(재대입)에서 ``E_TYPE unused Result in `pending` is overwritten``으로 거부된다. 전에는 마지막 `pending?`이 선언 전체를 읽은 것으로 쳐서 `success`로 끝났다. 지역 `var`에 담긴 `Result`·소유 퓨처는 덮어쓰기 전에 모든 경로에서 읽어야 하고(한 갈래에서만 처리하거나 반복문의 앞 바퀴 값을 읽지 않고 덮어쓰면 거부), 마지막으로 대입한 값도 그 `var`를 선언한 스코프의 끝까지(`return`·`break`·`continue`로 떠나기 전까지 포함) 읽어야 한다(``unused Result assigned to …``). 처리한 뒤의 재대입, `let _ = pending;`으로 버린 뒤의 재대입, `pending = retry(pending);`, 읽고 다시 대입하는 반복, 반복문 밖의 `var`를 본문에서 다시 대입하고 `break`로 나와 밖에서 읽는 재시도는 받는다. 선언 단위의 기존 규칙은 그대로이고 실행기는 바꾸지 않았다. `python3 -IB tests/claims/test_claims.py`가 CL-08의 새 거부 사례 여덟 건과 허용 사례 하나를 AST·MIR·네이티브에서 대조한다. 남은 경계는 `?` 전파·패닉으로 떠나는 경로, 선언에서 넣은 첫 값이 탈출 경로에서 읽히지 않는 것(선언 단위 규칙의 한계), 튜플·필드 안쪽의 `Result`와 매개변수, REPL 셀 사이의 `var`, `move` 클로저로 옮기고 부르지 않는 것이다. [이상 목록](docs/anomalies.ko.md#ano-010-재현) · [주장 시험의 범위](docs/prereg/claims-p1a-tested.md)

2026-12-06 사용자 결정으로 실험 참가자와 대표 사용자의 관측이 없거나 모자란 것을 관문의 미통과와 중단 사유에서 뺐다(로드맵 8.15 #19). 혼자 개발하는 프로젝트라 외부 관측을 얻기 어렵기 때문이다. G1은 가설 A의 참가자 실험 없이 남은 일정의 추정, 대안 비교와 개발 절차로 판정할 수 있고, 참가자 관측이 없거나 모자라다는 이유로 트랙 L을 멈추지 않는다. 관측이 없으면 "측정하지 않음", 정한 인원을 채우지 못했으면 "판정 불가"로 적고 얻은 관측을 보존한다. 실험을 해서 얻은 가설 A의 미충족은 지금처럼 중단 사유이고, G1의 자료 준비 유예는 실험을 하기로 했을 때만 쓴다. G3b ⑨의 대표 사용자 형성 평가는 `kcenon`의 과업 점검으로 바꿨고, 결과는 과업 점검과 형성 평가를 나눠 적는다. 새 언어의 진단이 더 읽기 쉽다는 가치와 조정 CLI의 사용적합성은 사람에게서 확인되지 않은 채 남으며, 형성 평가를 하지 않은 사실과 남는 사용 위험은 안전 매뉴얼로 넘긴다. 전문가 검토와 외부 시험을 요구하는 조건(G3 ④, G3b ①, G4 ①·③·④)은 바꾸지 않았다. 사전 등록한 실험과 형성 평가의 방법은 하게 될 때 쓰도록 남겼다. 문서만 바꿨다. [결정 기록](docs/08-roadmap.ko.md#815-결정-기록) · [G1 판정 규칙](docs/08-roadmap.ko.md#88-대안-검토-꼭-새-언어여야-하나) · [현재 상태](docs/guide/status.ko.md#로드맵)

처리계 품질 지표의 기준선 2회차를 `eb01755`에서 쟀다(`review/quality/quality-eb01755.md`·`.json`, 2026-12-06). 1회차와 같은 명령으로 샌드박스 밖에서 전체 회귀를 돌려(약 35분) 같은 7단계를 빼고 나머지 47단계가 모두 통과했다(1회차 뒤에 `lint` 단계가 더해져 46에서 47이 됐다). 새니타이저 지적 0, 실행기 대조 실패 0, 단계별 건너뜀 29, 미해결 이상 8(열림 1, 수정 확인 대기 7), 주장은 설계만 67·시험함 11, 문서 예제 통과 114·기대 진단 일치 14·차단 22·유보 7, 수용 시나리오 160건 통과다. 같은 커밋에서 커버리지 3회차를 재서 기본 묶음 줄 73.1%·분기 59.5%, `cli`까지 줄 95.2%·분기 85.4%를 얻었다(`review/quality/coverage-eb01755-*.json`). 2회차 뒤에 처리계 소스가 바뀌어 분모가 줄 29,273에서 29,455로 늘었다. 변이 시험은 다시 돌리지 않아 `08cacaa`의 결과가 "낡음"으로 남는다. 2026-11-25 기준이던 [저장소 분석](review/repository-analysis.md)도 이 커밋 기준으로 다시 썼다. [기준선 표](docs/prereg/toolchain-quality.ko.md#기준선)

소유자가 2026-11-29에 관제의 권고대로 진행을 지시한 세 항목을 문서에 반영했다. 처리계 소스는 바꾸지 않았다. 첫째, ANO-007(`f64`를 0으로 나누면 세 실행기가 멈추는 것)은 설계 문서를 시제품에 맞췄다. [03 §3.3](docs/03-safety.ko.md#33-c의-ub를-하나씩-없애기)의 "실수는 IEEE 754를 따른다"를 "실수 나눗셈도 제수가 0이면(`-0.0`과 `0.0 / 0.0` 포함) 무한대나 NaN을 돌려주지 않고 패닉하고, 결과가 무한대나 NaN이 되는 사칙연산도 그 연산자에서 패닉한다"로 바꾸고, 무한대·NaN이 조용히 계산에 흘러드는 것보다 그 자리에서 멈추는 쪽이 안전하다는 이유와 시제품에서 확인한 범위를 적었다. 언어·안전·진단 안내서도 맞췄다. ANO-007은 "수정 확인 대기"이고 심각도는 미분류 그대로다. 같은 날 커밋 전에 별도 세션이 재현 표의 모든 행을 다시 실행해 같은 결과를 얻었다. 03 §3.3의 새 실수 규칙은 주장 ID가 없는 보장 문장이며, 새 주장으로 등록할지는 소유자가 정할 일이라 등록하지 않았다. CL-70의 조건은 "실수 나눗셈은 이 주장의 범위 밖이다(03 3.3이 따로 정한다)"로 고쳤다. [이상 목록의 재현](docs/anomalies.ko.md#ano-007-재현)에 연산 × 실행기 결과를 더했고, 진단 카탈로그에 `0.0 / 0.0`이 NaN이 아니라 같은 `division by zero`로 멈추는 `E_RUNTIME-f64-zero-over-zero`를 더했다. 둘째, ANO-006의 심각도 "치명, 잠정"을 "치명"으로 확정했다. 셋째, CL-11(좌표계 혼용), CL-35(계약), CL-70(범위 밖 첨자와 정수 0 나눗셈의 패닉)을 범위를 적은 "시험함"으로 올렸다. 시험 단계가 P1a 밖까지 걸친 주장도 P1a의 몫을 시험했으면 범위를 적어 올릴 수 있게 판정 기준을 바꾼 것이며, DICOM 코어의 좌표 값, 릴리스 비교, 옵티마이저 구성, `i32` 밖의 정수 같은 뒤 단계의 몫은 시험하지 않았다고 상태 열에 적었다. 좁은 재확인 없이 올렸고, 같은 날 커밋 전에 별도 세션이 재확인했다. 사례 30건의 기대값 출처와 상태 열 범위를 대조했고, 처리계 사본에 넣은 변이 22건이 모두 해당 사례에서 실패했다. 차단 지적은 없었다. 주장 대장은 시험함 11개, 설계만 67개가 되었다. [바뀐 기준과 이 셋만 올린 이유](docs/prereg/claims-p1a-tested.ko.md#2026-11-30-판정-기준을-바꿔-올린-주장) `make -C compiler/prototype` 뒤 `python3 -IB tests/claims/test_claims.py`(4개 통과), `python3 -IB tests/claims/test_claims_harness.py`(17개 통과), `python3 -IB tests/prototype/test_diagnostics_catalog.py`(20개 통과), `python3 -IB tools/quality.py`의 주장 상태 분포(설계만 67 · 시험함 11 · 증거 있음 0)로 확인한다.

2026-11-30에 로컬 검증을 비용 순서로 나눴다. `python3 -IB tools/verify.py --fast`는 빌드, 검수 사례, 처리계 C++ 린트(`lint`)와 약 20초 안에 끝나는 24단계만 돌며 이 기계에서 약 1분 반~2분 걸렸다. `--changed`는 `기준...HEAD`의 차이, 커밋하지 않은 변경, 새 파일이 입력에 걸리는 단계만 돈다(기준은 `--base`, 기본 `origin/develop`, 없으면 `develop`). 검증 도구·빌드 정의가 바뀌거나, 내용을 읽는 단계가 대응표에 없는 경로(이름만 훑는 넓은 항목에만 걸리는 경로 포함)가 바뀌면 전체를 돈다. 두 옵션이 건너뛴 단계는 "건너뜀"으로 남고 통과로 세지 않으며, 그 실행의 `status`는 `selective`다. pull request 직전의 확인은 지금처럼 `--full` 한 번이다. 보고서에는 단계마다 걸린 시간(`seconds`)이 남는다. `docs/usage.md`만 고친 사본에서 `--changed`는 8단계를 110초에 돌았고, 처리계 소스를 고치면 39단계(약 37분, 전체와 거의 같다)를 고른다. 대응표는 `tests/verify/test_verify.py`가 단계 시험 파일의 경로 문자열과 대조한다. `lint` 단계(`tools/lint.py`)는 지금 소스가 깨끗한 clang++ 경고 59개를 오류로 올리고, 경고가 나오는 13개(458건)는 소스를 고치지 않고 보류했다. 컴파일러가 모르는 경고 이름은 빼고 검사하며 뺀 이름을 보고에 남긴다. Linux의 clang에서는 확인하지 못했다. 이 기계에 없는 `clang-tidy`·`cppcheck`는 넣지 못했다. [올리기 전 로컬 확인](docs/usage.ko.md#올리기-전-로컬-확인) · [단계별 실측](docs/prereg/toolchain-quality.ko.md#단계별-소요-시간과-단계-선택)

ANO-008과 ANO-009를 처리계에서 고쳤다(둘 다 "수정 확인 대기"). 한 번도 부르지 않은 제네릭 메서드(명시 타입 인자 메서드와 제네릭 구조체의 메서드)를 모든 본문 검사 뒤에 시험 타입 `i32`·`bool`·`String`으로 하나씩 특수화해 보고, 실패한 곳이 타입 매개변수에 닿지 않는 문장이면 정의 지점의 오류로 보고한다. 그래서 [재현](docs/anomalies.ko.md#ano-008-재현)의 소스는 이제 `check`에서 5행 17열의 `E_NAME`으로 끝난다. 판정하는 문장은 `T`·`T` 타입 매개변수와 그것에 닿은 문장의 낱말을 하나도 적지 않은 문장으로 좁다. 교차검증이 찾은 거짓 거부 형태(`Result<i32, E>` 서명, `&T` 매개변수, 명시 타입 인자나 수신자의 구체 타입으로의 재특수화, 추론 결과 `Result<_>`)는 부르지 않아도 거부하지 않는다. 판정 규칙이 어떤 `T`로든 성립하는 본문을 거부하지 않는다는 것은 코드 읽기와 대조로 확인했고 증명하지는 않았다. 시험 특수화는 버리는 분석에서 만들어 실행기와 MIR 변환에는 닿지 않는다. `T`에 닿는 문장(`v + 1` 등), 서명·진입 조건, 효과 검사와 부르지 않은 `F: Fn` 콜백 메서드는 여전히 특수화 시점에만 검사한다. 출발 좌표계가 점과 다른 변환의 `E_SPACE`는 같은 위치에서 나고, 안내만 "점이 이미 목적 좌표계에 있으니 변환을 빼거나, 점의 좌표계에서 출발하는 `Affine::<Lps,Ras>::flip_xy()`를 쓰라"는 내용으로 바꿨다. 두 안내를 따른 소스는 모두 검사를 통과한다. `python3 -IB tests/prototype/test_diagnostics_catalog.py`의 새 사례가 거부·수용·진단 한 번과 남은 범위를 고정한다.

변이 시험 측정 1에서 미처리로 남았던 생존 변이 99건(`ownership.cpp` 74건, `units.cpp` 25건)을 하나씩 갈랐다. 원본과 변이 처리계의 판정이 갈리는 가장 작은 입력을 찾아 `tests/unit/frontend.cpp`의 `ownership` 표에 45행, `units` 쪽에 12개(표 10행과 검사 2개), CL-31에 거부 사례 3건을 더했다. 예를 들어 `return;` 문 뒤의 재사용은 도달하지 못하므로 받고, `task::timeout_at` 본문 안에서 다시 대입한 값도 본문이 건너뛰어질 수 있어 뒤에서 옮긴 값으로 보며, 2⁵³과 같은 단위 배율(`f64[h53.[degR]53.g53]`→`f64[s53.K53.kg53]`)은 한도를 넘지 않아 받는다. 동치 13건은 이유와 함께 `review/mutation/equivalent.json`에 적었다. 판정 묶음의 `cli` 선택 밖 시험만 잡는 `ownership.cpp` 12건은 새 시험을 쓰지 않고 `cli` 전체 진단 결과(`review/mutation/*-cli-unprocessed.json`)와 선택을 넓히는 제안으로 남겼다. 생존 변이만 다시 판정한 처리 뒤 점수는 `ownership.cpp` 97.7%(334/342), `units.cpp` 97.9%(228/233)이다. 남은 생존은 선택 밖에서만 잡히는 8건과, 배열 범위 밖 접근처럼 원본에 없는 미정의 동작을 만들어 시험으로 고정하지 않은 `units.cpp` 5건이다. 처리계가 끝나지 않는 변이 3건은 CL-31 사례의 시간 상한으로 잡혔는데 묶음 상한과의 여유가 6~11초여서, 부하로 시간 초과로 뒤집히면 `ownership.cpp` 점수는 97.6%(331/339)가 된다. 처리계 소스는 바꾸지 않았고 원본의 결함은 찾지 못했다. `python3 -B tools/mutate.py --file ownership.cpp --summary`와 `--file units.cpp --summary`가 이 수치와 남은 생존 목록을 보이고, `python3 -IB tests/unit/test_frontend.py`와 `python3 -IB tests/claims/test_claims.py`가 통과한다. 다시 판정하려면 `python3 -B tools/mutate.py --file units.cpp --rerun survived --workers 3`처럼 실행한다(파일마다 수 분). [생존 변이 처리](docs/prereg/toolchain-quality.ko.md#측정-1의-생존-변이-처리)

실행 사례가 연결된 위해 통제 가운데 수용 시나리오가 빠져 있던 7개(HZ-P0-02 좌표계, 05 `match`의 전수 분기, 08 실수 `min`·`max`의 NaN, 09 `Result`와 퓨처의 버림, 10 단위 별칭, 11 범위 타입, 13 옵셔널 체인)에 `tests/acceptance`의 `.feature` 7개를 더했다. 통제 문장을 구절 19개로 나눠 모두 실행 근거를 만들었고, 시나리오 정의는 31개(펼치면 114건)다. 거부 사례마다 짝이 되는 허용 사례를 두고 진단은 코드와 행·열까지 단언하며, 실행 사례는 AST·MIR·네이티브의 결과가 같은지도 본다. 예를 들어 좌표계가 섞인 두 점의 `p - q`는 `E_SPACE`, 같은 좌표계의 `p - q`는 `E_TYPE`이어서 좌표계 비교가 빠진 처리계를 가르고(이 `E_TYPE`은 점에 뺄셈을 정의하지 않은 시제품의 현재 동작이라 점 연산이 생기면 바뀐다. 대조의 목적은 좌표계를 섞은 경우만 `E_SPACE`라는 것이다), `limit.min(reading)`처럼 NaN이 인자 쪽에 오는 자르기도 `nan`을 내야 통과한다. 합치면 통제 13개, 구절 35개 중 33개, 펼친 시나리오 160건이 통과하며, 시나리오가 빠진 통제는 연결된 실행 사례가 0건인 `design_only` 행 HZ-P0-14~23의 10개다. 단계 정의와 처리계 소스는 그대로 두었다. 시나리오를 쓰다 찾은 차이 하나를 ANO-009(열림, 심각도 미분류)로 접수했다. 출발 좌표계가 점과 다른 `flip_xy` 변환의 `E_SPACE` 진단이 `Affine::<Lps,Lps>::flip_xy()`를 고치는 방법으로 제시하는데, 그 변환은 같은 처리계가 다시 `E_SPACE`로 거부한다. 좌표계를 섞은 연산의 거부 자체는 통제대로여서 근거 없음으로 돌린 구절은 0개다. `make -C compiler/prototype` 뒤 `python3 -IB tools/acceptance.py`가 `합계: 통과 160 · 실패 0`으로 시작하는 마지막 줄과 `시나리오가 없는 위해 통제 10건`을 내고, `python3 -IB tests/acceptance/test_acceptance.py`(기대값을 한 곳 바꾼 사본이 실패하는지까지 보는 4개 시험, 약 2분)가 통과하는지로 확인한다. [통제별 구절과 구별력](docs/prereg/toolchain-quality.ko.md#수용-시나리오) · [ANO-009 재현](docs/anomalies.ko.md#ano-009-재현)

2026-11-27에 저장소를 GitHub의 비공개 원격 저장소에 올렸다. 작업은 `develop` 브랜치에서 하고 pull request로 합친다. `.github/workflows/`의 두 워크플로는 `main`으로 가는 pull request에서만 실행되고, 작업 브랜치에서 `develop`으로 가는 변경은 올리기 전에 로컬에서 검증한다. 올린 뒤 push로 CI가 처음 실제로 실행됐다. 첫 실행(`8a85a6e`)에서 `design-docs`는 통과했고, `prototype-units`의 `conversions` 작업은 Linux 새니타이저 단계(`make -C compiler/prototype BUILD_DIR=build-sanitize CXXFLAGS='… -fsanitize=address,undefined …' test sanitized-runtime`)에서 `tests/prototype/test_cli.py`의 `sources --prune` 시험 3개(실패 6건)가 실패했다. 이 시험들은 `renameat`·`renameat2`·`unlinkat`을 가로채는 대역 공유 라이브러리를 `LD_PRELOAD`로 끼운다. 러너의 기본 컴파일러 gcc는 `-fsanitize=address`에서 ASan 런타임(`libasan.so`)을 공유 라이브러리로 링크하므로, 대역이 그 런타임보다 앞에 놓여 ASan이 `ASan runtime does not come first in initial library list`로 시작을 거부했다. 시험이 `ldd`로 처리계가 실제로 링크한 ASan 런타임을 찾아 대역 앞에 preload 하게 고쳤다. ASan은 이 세 함수를 가로채지 않으므로 런타임이 앞에 있어도 대역의 정의가 처리계의 호출에 잡힌다. 새니타이저 없는 빌드와 ASan 런타임을 정적으로 링크한 빌드(clang 기본)에서 `LD_PRELOAD`는 이전과 같다. 처리계 소스는 바꾸지 않았다. macOS에서는 이 시험들이 `DYLD_INSERT_LIBRARIES`로 건너뛰지 않고 돌아 통과한다(`python3 -IB tests/prototype/test_cli.py -k sources_prune`, 6개). 이 수정은 macOS에서 재현할 수 없어 Linux에서는 아직 확인되지 않았다. CI를 `main`으로 가는 pull request에서만 돌리게 바꾸면서 그 뒤의 push 실행을 끝나기 전에 취소했으므로, `main`으로 가는 pull request의 CI에서 처음 확인된다. 첫 실행에서 이 단계는 `test_cli.py`에서 멈춰, 뒤의 묶음(`make test`의 나머지, `sanitized-runtime`, 다음 단계의 새니타이저 G2 측정)도 그 CI에서 처음 돈다. 같은 변경에서 `tools/quality.py --save-baseline`이 verify 결과의 단계 목록을 `tools/verify.py`의 단계 정의와 대조해, 단계를 잘라 낸 결과와 통과·빠짐 밖의 상태가 있는 결과, 단계 정의를 읽지 않은 `--no-commands` 실행을 거부하게 했다(`python3 -IB tests/verify/test_quality_tool.py`). verify 결과에 작업 트리가 깨끗했는지가 담기지 않는 한계는 [기준선 저장 규칙](docs/prereg/toolchain-quality.ko.md#수집-명령과-출처-표시)에 적었다. 변이 처리계가 죽을 때 macOS가 남기는 크래시 보고의 안내를 [사용법](docs/usage.ko.md#처리계-소스에-변이-넣어-보기)과 FAQ에 더했다. [버전 관리와 개발 기록](docs/08-roadmap.ko.md#개발-기록p0부터)

처리계 품질 지표의 기준선 1회차를 `8a85a6e`에서 쟀다(`review/quality/quality-8a85a6e.md`·`.json`). 샌드박스 밖에서 `python3 -B tools/verify.py --full --json --allow-missing-tool "cargo=사유" --allow-missing-tool "rustc=사유"`를 돌려(약 34분) Rust 도구 체인이 필요한 7단계(`rust`, M2 네 단계, `comparison`, `pilot`)를 빼고 나머지 46단계가 모두 통과했으며, 그 결과로 `python3 -B tools/quality.py --verify-json 결과 --save-baseline`을 실행했다. 표 머리에 `부분 측정: 빠진 단계 7개`가 남는다. 새니타이저 지적 0, 실행기 대조 실패 0, 단계별 건너뜀 29, 미해결 이상 7, 문서 예제 통과 114·기대 진단 일치 14·차단 22·유보 7, 수용 시나리오 46건 통과다. 같은 커밋에서 커버리지 2회차를 `python3 -B tools/coverage.py`(기본 묶음)와 `--with-cli`(pty 시험 1건 제외)로 재서 기본 묶음 줄 71.7%·분기 58.0%, `cli`까지 줄 95.2%·분기 85.3%를 얻었다. 변이 결과는 `803997e`의 것이라 "낡음"으로 남는다. [기준선 표](docs/prereg/toolchain-quality.ko.md#기준선)

`python3 -IB tools/verify.py --full`에 `--allow-missing-tool 도구=사유`를 더했다. 이 기계에 설치되지 않은 도구(`cargo`·`rustc`·`node`·`clang++`)가 필요한 단계를 사유와 함께 "빠짐"(`unavailable`)으로 남기고 나머지 단계를 끝까지 돈다. 옵션을 주지 않으면 지금과 같이 도구 부재에서 종료 코드 2로 멈춘다. 사유가 빈 선언, 어느 단계도 요구하지 않는 도구, 이 기계에 실제로 있는 도구의 선언, `--full` 밖의 사용은 아무것도 실행하기 전에 종료 코드 2로 거부한다. 빠진 단계가 있는 실행은 종료 코드가 0이어도 `status`가 `incomplete`이고, JSON 최상위의 `unavailable_stages`와 사람용 출력의 마지막 줄(`부분 실행 · 빠진 단계 N개(…)`)에 드러난다. 빠진 단계의 산출물을 쓰는 단계는 "선행 단계 없음"으로 함께 빠진다. `rust` 뒤의 단계를 조사하니 M2 네 단계는 rustc, `comparison`·`pilot`은 cargo와 rustc, 편집기 네 단계는 Node.js가 필요했고, 모두 `rust` 단계의 산출물이 아니라 자기 도구로 직접 빌드한다. `tools/quality.py`는 빠진 단계를 통과로 세지 않고 사유와 함께 내며, `--save-baseline`은 실패·오류가 0이고 빠진 단계마다 사유가 있으면 "부분 기준선"으로 받아 표 머리와 JSON에 빠진 단계를 남긴다. 관문 판정과 단계 종료 점검표의 `--full` 통과에는 빠진 단계가 하나도 생기지 않은 실행만 쓴다. 확인은 `python3 -IB tests/verify/test_verify.py`(옵션 없는 멈춤, 사유 없는 선언과 있는 도구의 선언 거부, 빠짐이 통과로 세어지지 않음, 가짜 단계로 본 선행 단계 전파)와 `python3 -IB tests/verify/test_quality_tool.py`(부분 기준선의 표시와 거부)다. 이 변경과 아래 ANO-008 접수(커밋 `f11ac10`)는 지표 기준선을 커밋된 깨끗한 트리에서 재야 해서 별도 세션의 교차 검증보다 먼저 커밋했고, 교차 검증은 그 뒤에 해 차단할 문제 없이 끝났다. 08 §8.11의 변경 완료 정의(교차 검증 뒤 커밋)와 다른 순서였으므로, 같은 사정에서의 순서를 그 정의에 적었다. [사용법](docs/usage.ko.md#한-번에-검증하기) · [부분 기준선 규칙](docs/prereg/toolchain-quality.ko.md#기준선)

제네릭 메서드 본문의 검사 시점 차이를 ANO-008(열림, 심각도 미분류)로 접수했다. 한 번도 부르지 않은 제네릭 메서드 본문의 미선언 이름이 `salus check`를 통과하고, 같은 본문을 한 번 부르거나 타입 매개변수를 지우면 그 행에서 `E_NAME`이 난다. 02 §2.7은 제네릭 본문을 정의하는 지점에서 검사한다고 적는다. 설계와 구현 중 어느 쪽을 고칠지는 소유자가 정한다. 처리계 소스는 바꾸지 않았다. [재현](docs/anomalies.ko.md#ano-008-재현)

주장 대장의 CL-11(좌표계 혼용), CL-35(계약), CL-70(범위 밖 첨자와 0 나눗셈의 패닉)에 시험 사례를 더했다. 처리계 소스는 바꾸지 않았다. CL-11은 거리·선언·재대입·인자·반환·필드·배열 원소·변환 입력·`as` 재표기·선언 마커에서 LPS·RAS와 사용자 마커를 섞는 10개 거부 사례와 명시 변환의 허용 사례, CL-35는 거짓 `pre`·`post`(꼬리 식과 `return`)·`assert`와 `&mut self` 메서드의 `post`가 그 위치에서 패닉하는 5개 사례와 출력·감사·입력·`Cell` 변경을 부르거나 바깥 바인딩에 대입하는 계약식의 5개 거부 사례, CL-70은 배열과 `Vec`의 -1·길이 첨자와 `i32`의 `/`·`%`·`/=` 0 나눗셈이 세 실행기에서 패닉하는 7개 사례와 양끝 첨자·음수 제수의 허용 사례다. 기대값은 주장과 설계 문서에서 먼저 정했다. 어긋난 두 곳 가운데 타입 없는 배열 리터럴이 `f64`라는 것은 사례의 전제를 고쳤고, `f64`를 0으로 나누면 세 실행기가 `division by zero`로 멈추는 것은 03 §3.3의 IEEE 754 서술과 시제품의 차이여서 ANO-007(열림, 심각도 미분류)로 접수했다. 정수 나눗셈의 버림 방향과 `Cell`·감사·대입 계약식의 `E_TYPE`은 설계 문서에 적혀 있지 않아 안내서와 진단 목록에서 유추했다고 기록에 밝혔다. 세 주장은 시험 단계가 P1a 밖까지 걸치고 교차 검토가 끝나지 않아(첫 검토의 지적을 고쳤고 그때는 재확인 전이었다) 상태를 "설계만"으로 두었다(대장은 시험함 8개, 설계만 70개 그대로다). 첫 검토에서 CL-35의 시험하지 못한 범위(부작용 종류, 메서드·비동기·제네릭·CPU 잡의 호출 경로, 릴리스 비교)가 빠졌다는 지적을 받아 범위를 적고 사례 두 개를 더했다. 시험은 주장마다 요구하는 사례 종류(정적 거부, 실행 중 실패, 허용)를 `REQUIRED`에 적게 바꿔 CL-35·CL-62는 셋을, CL-70은 실행 중 실패와 허용을 요구하며, 하네스에는 그 요구와 패닉을 숨기는 가짜 처리계를 보는 변이 5건을 더했다. 세 주장을 구현하는 자리의 소스 변이 13건(`tools/mutate.py --suites claims --only …`)은 모두 새 사례로만 잡혔다. 거리 전용 좌표계 검사를 지운 변이는 살아남았는데, 바로 뒤의 공통 대입 검사가 같은 줄에 같은 `E_SPACE`를 내는 중복 때문이어서 `reject-distance`의 규칙 문구를 사실에 맞게 고쳤다. `make -C compiler/prototype` 뒤 `python3 -IB tests/claims/test_claims.py`(4개 통과)와 `python3 -IB tests/claims/test_claims_harness.py`(17개 통과)로 확인한다. [판정과 범위](docs/prereg/claims-p1a-tested.ko.md#2026-11-27-사례를-더하고-올리지-않은-주장) · [시험 묶음](tests/claims/README.md)

처리계 품질 지표를 모으는 `python3 -B tools/quality.py`를 더했다. 묶음별 실패·오류, 단계별·사유별 건너뜀, 등록되지 않은 시험 파일, 실행기 대조 불일치, 파일별·전체 줄·분기 커버리지, 변이 점수와 생존·미처리·동치, 미해결 이상 건수와 나이, 주장 상태 분포, 문서 예제의 통과·차단·유보, 새니타이저 지적, 수용 시나리오를 JSON과 Markdown 표로 낸다. 커버리지·변이·전체 회귀는 다시 돌리지 않고 결과 파일을 읽으며, 지표마다 출처(파일이나 명령, 커밋, 날짜)를 붙여 출처가 HEAD보다 오래되면 "낡음", 출처가 비면 "측정 없음"으로 적는다. 가벼운 것(문서 표 파싱, 시험 파일 등록 검사, 문서 예제의 시제품 검사, 수용 시나리오)은 지금 실행해 약 10초에 모은다. 이상 목록과 주장 대장의 표 형식이 어긋나면 종료 코드 2로 끝난다. 이상의 나이는 목록에 접수일 열이 아직 마련되지 않아 그 행을 처음 넣은 커밋의 날짜로 추정하고 "추정"으로 표시한다. `tools/verify.py`는 단계별 건너뜀 수와 측정일을 JSON에 더해 남긴다(사유는 `tools/suite_runner.py`로 돈 묶음의 보고서에서만 얻는다). 문서 예제 지표의 모집단은 doccheck가 시제품으로 검사하는 157건이며, 2026-11-27의 doccheck 출력으로는 README·설계 문서의 코드 블록 47건과 `examples/`의 예제 파일 60건을 합한 107건(통과 73, 기대 진단 일치 5, 차단 22, 유보 7)과 안내서 예제 50건(통과 41, 기대 진단 일치 9)으로 나뉜다. 지표의 기준선 1회차는 아직 재지 않았다. 이 도구를 더한 커밋에서 샌드박스 밖의 `python3 -IB tools/verify.py --full --json` 결과를 `--verify-json`으로 주고 `--save-baseline`으로 잰다. `--save-baseline`은 작업 트리가 깨끗하고 HEAD의 verify 결과가 통과일 때만 `review/quality/quality-<커밋>.json`·`.md`를 쓰며, 커밋 전 변경이 있는 측정은 결과의 `dirty`와 표 머리에 그 사실을 적는다. `--compare 이전.json`은 오르고 내린 값을 보여 주고, 임계값 판정은 넣지 않았다. 도구의 파서·출처 표시·비교는 `tests/verify/test_quality_tool.py`(`verify.py --full`의 `quality-tool` 단계)가 가짜 결과 파일로 시험한다. [지표 정의, 출처, 기준선](docs/prereg/toolchain-quality.ko.md#지표-정의와-수집-명령)

위해 통제의 수용 시나리오를 실행하는 `python3 -B tools/acceptance.py`를 더했다. [P0 위해 분석](spec/p0-hazards.md)의 통제 문장을 구절로 나눠 `tests/acceptance/*.feature`(한국어 거킨)에 적고, 구절마다 처리계가 어떻게 거부·동작하는지를 검사와 세 실행기 실행으로 확인한다. 기능 설명의 `통제:` 줄은 위해 표의 문장과 같아야 하고, 구절마다 시나리오나 "근거 없음"의 사유가 있어야 한다. 첫 시나리오는 통제 6개(HZ-P0-01·03·04·06·07·12)의 구절 16개 가운데 14개를 다루며, 시나리오 정의 20개(펼치면 46건)가 통과했다. 근거 없음은 HZ-P0-04의 "i32 사례로 확인"(동작이 아니라 범위를 정하는 문장)과 HZ-P0-12의 "호출자가 검사 환산이나 반올림 방식을 선택"(시제품에 그 환산 함수가 아직 빠져 있다) 두 구절이다. 어느 단계 정의에도 맞지 않는 문장은 실패로 센다. 마지막 `만일` 뒤에 `그러면` 단계가 하나도 오지 않는 시나리오, 정의와 종류가 다른 키워드로 쓴 단계, 예 표와 맞지 않는 자리 표시자, 매체 형식을 붙인 문서 문자열은 실행 전에 형식 오류(종료 코드 2)로 거부한다. 처리계나 빌드한 실행 파일이 신호로 끝나거나 시간 상한을 넘기면 기대값 불일치(1)와 나눠 실행 오류(2)로 센다. 태그로는 위해 표에 있는 ID만 받으며 주장 ID 태그는 거부한다. 처리계 자체의 요구사항·위험 통제 ID를 둔 문서는 아직 마련되지 않아 `@REQ-`·`@RC-`는 읽는 기능만 두고 거부한다. `verify.py --full`의 `acceptance` 단계(약 27초)가 시나리오를 돌리면서 기대값을 한 곳 바꾼 사본의 시나리오가 모두 실패하는지도 확인하고, `acceptance-tool` 단계가 실행기의 파서·태그 검사·집계를 가짜 처리계로 시험한다. `i32.cpp`에 변이 두 개를 넣은 처리계에서도 시나리오가 실패했다. 시나리오를 쓰면서 처리계의 결함은 찾지 못했다. [지원 구문, 단계 정의, 첫 시나리오](docs/prereg/toolchain-quality.ko.md#수용-시나리오)

처리계 소스에 변이를 하나씩 넣고 시험이 잡는지 보는 `python3 -B tools/mutate.py`를 더했다. 비교(`<`↔`<=`, `>`↔`>=`), 동등(`==`↔`!=`), 논리(`&&`↔`||`), 식 문장 삭제를 함수 본문 안에서 고르고, 작업 트리 대신 임시 작업 공간의 사본에서 다시 빌드해 파일마다 등록한 판정 묶음(단위 시험 → 주장 시험 → 관련 CLI 시험)을 돌린다. 1회차(처리계 소스 `803997e`)는 `ownership.cpp` 356건에서 잡힘 261·생존 93·시간 초과 2로 점수 73.7%, `units.cpp` 239건에서 잡힘 191·생존 47·시간 초과 1로 80.3%였다. 생존 변이를 보고 단위 시험 18행과 CL-31 사례 2건(else 갈래와 뒤쪽 `match` 갈래에서만 옮긴 값의 재사용)을 더해 `ownership.cpp` 17건·`units.cpp` 20건을 잡았고, 4건은 사유를 적어 동치로 기록했다. 처음 동치로 적은 6건 가운데 2건은 교차 검증에서 구별 입력이 나와 단위 행으로 옮겼다. 처리 뒤 점수는 79.0%(278/352)와 89.4%(211/236)이며, 생존 변이만 지금 시험으로 다시 판정하고 동치를 뺀 값이다(전수 재실행 값은 측정 2에서 잰다).  남은 생존 변이(`ownership.cpp` 74건, `units.cpp` 25건)는 미처리 목록으로 남겼다(2026-11-28에 처리했다. 이 절 맨 위 문단 참고). 원본 처리계의 결함은 찾지 못했다. 도구의 자리 찾기(주석·문자열·템플릿 꺾쇠 제외, 결정적 ID), 분류, 원본 불변과 중단 뒤 재개는 `tests/verify/test_mutate_tool.py`(`verify.py --full`의 `mutate-tool` 단계)가 임시 저장소로 시험한다. 결과는 `review/mutation/`, 판정 묶음과 처리 내역은 [처리계 품질 지표](docs/prereg/toolchain-quality.ko.md#변이-시험)에 있다.

처리계 C++ 소스의 줄·분기 커버리지를 재는 `python3 -B tools/coverage.py`를 더했다. `compiler/prototype/build-coverage`에 clang 소스 기반 계측으로 빌드하고, 실행 파일 경로를 받는 시험 묶음 8개(단위, 골든, 진단 카탈로그, CLI 계약, 예제, 주장, G2 두 개)를 돌린 뒤 파일별 표와 JSON을 낸다. 묶음이 하나라도 실패하면 수치 대신 실패한 시험을 보고하고 종료 코드 1로 끝난다. `--with-cli`는 `tests/prototype/test_cli.py`를 더하며, 샌드박스에서 `os.openpty`가 막히는 시험 1건은 `--exclude-test`로 사유를 적어 뺐다. 1회차(`803997e`)는 기본 묶음 줄 71.3%·분기 57.7%, `cli` 포함 줄 95.1%·분기 85.3%였고, 기본 묶음을 두 번 돌려 수치가 같았다. 네이티브 런타임 전용 소스 6개는 `-O2` 고정 빌드라 계측 대상 밖이고, `cpu_job_pool.cpp`는 계측 빌드에 들어가지만 이 묶음들에서 호출되는 일이 없어(이 파일은 별도 실행 파일이 시험한다) 둘 다 합계에서 빼고 사유와 함께 적었다. 이 값은 줄이 실행된 비율이며, 빈 곳을 고르는 데 쓴다. 도구의 요약·분류 로직은 `tests/verify/test_coverage_tool.py`(`verify.py --full`의 `coverage-tool` 단계)가 가짜 `llvm-cov` 출력으로 시험한다. 결과는 `review/quality/`, 측정 정의와 기준선은 [처리계 품질 지표](docs/prereg/toolchain-quality.ko.md#커버리지-측정)에 있다.

처리계 자체의 품질 활동을 계획 문서로 정리했다. [로드맵 8.6](docs/08-roadmap.ko.md#처리계-자체의-시험)에 단위 시험의 대상, 층 1 커버리지, 소스 변이 시험, 위해 통제의 수용 시나리오(거킨), 품질 지표의 소절을 더했고, [8.11](docs/08-roadmap.ko.md#결함과-변경의-처리)에는 결함의 접수·심각도·상태·종결과 변경 완료 정의, 단계 종료 점검표를 지금의 관례대로 적었다. 지표 정의, 비어 있는 기준선 표, 임계값을 등록할 시점, 변이 연산자와 점수 정의는 [처리계 품질 지표 사전 등록](docs/prereg/toolchain-quality.md)에 있다. 커버리지(`tools/coverage.py`)·변이(`tools/mutate.py`)·수용 시나리오 실행기·지표 수집(`tools/quality.py`)은 그 문서의 작업 묶음 3~6에서 더할 계획이다. [이상 목록](docs/anomalies.md)에는 심각도 열과 상태의 첫 낱말 규약(열림·수정 확인 대기·종결·환경 제한)을 더해 여섯 항목을 소급 분류했다. ANO-006은 치명, 나머지 다섯은 사유를 적은 미분류다. 종결 기록이 있는 항목은 0건이어서 고친 네 항목(ANO-001·002·005·006)은 수정 확인 대기다. 새 문장은 절차와 측정 방법이라 주장 대장에 등록하지 않았다. `python3 -B tools/doccheck/check.py --syntax`가 OK이고, `--json`의 주장 후보 문장(`claims.candidates`)은 변경 전과 같은 226건이다.

`python3 tools/verify.py --full`이 돌리지 않던 시험 파일 13개를 단계로 더했다. 안내서 예제(`guide-examples`), 설계 문서 예제의 시제품 검사(`compiler-examples`), 주장 대장 시험(`claims`)과 그 변이 하네스(`claims-harness`), M1의 HL7·FHIR·DICOM 말뭉치와 사전, UCUM 사전, HU 오라클, 시드 목록(`m1-…` 8개), G1 리허설 내보내기 경계(`g1-comparison`)다. 모두 `rust` 단계 앞에 두어 Cargo가 없는 기계에서도 돈다. pynetdicom·pydicom 가상 환경이 필요한 `tests/dicom/`의 세 파일과 `review/` 아래 검토 기록의 모델 시험 두 개는 `tools/verify.py`의 `UNSTAGED_SUITES`에 사유와 함께 두었다. 새 `suite-registry` 단계(`tests/verify/test_suite_registry.py`)는 `tests/`·`review/` 아래의 모든 `test_*.py`가 단계와 제외 목록 가운데 한 곳에만 있는지, 제외 목록이 지워진 파일을 가리키는지 확인한다. 등록하지 않은 `test_*.py`를 임시로 두면 그 경로를 들며 실패한다. `tests/m1/test_seed_catalog.py`에는 격리 모드(`-IB`)로 직접 실행할 진입점을 더했다. 원격 저장소를 두기 전이라 CI 정의(`.github/workflows/`)가 지금은 돌지 않는데, 안내서·의존성 문서·문서 검사기 안내가 CI가 실행한다고 적던 곳을 사실대로 고쳤다. 확인: `python3 -IB tests/verify/test_suite_registry.py`, `python3 -IB tests/verify/test_verify.py`(24건), `python3 -B tools/verify.py --full`(검수 사례 55/55 통과. 이 기계의 샌드박스에서는 `cli` 단계가 `os.openpty` 권한 오류 1건으로 멈춰, 새 14단계는 같은 명령으로 따로 실행해 모두 통과했다. 오래 걸리는 단계는 `claims-harness` 56초, `compiler-examples` 23초, `guide-examples` 15초, `claims` 5초이고 나머지는 1초 안팎이다).

나머지 연산자 `%`, `Vec`의 첨자 읽기 `v[i]`, `loop`를 세 실행기에 더했다. `%`는 단위 없는 `i32` 두 개에만 쓰고 `/`와 같은 버림 나눗셈의 나머지라 부호가 왼쪽을 따른다(`-7 % 3`은 `-1`). 오른쪽이 0이면 `i32 division by zero`, `-2147483648 % -1`이면 ``i32 overflow in `%` ``로 그 연산자에서 멈춘다. 설계 문서는 문법(`mul_expr`, `%=`)만 정하고 실수·단위 수량의 나머지를 정하지 않아 둘 다 거부한다(`E_TYPE`, 정수 수량은 `E_UNIT`). `v[i]`는 배열 첨자처럼 원소를 빌려 읽고, 범위 밖이면 여는 대괄호에서 `Vec index out of bounds`로 멈춘다. 이동 전용 원소를 첨자로 꺼내면 `E_MOVE`이고, 첨자 대입 `v[i] = x`는 배열과 같이 아직 없다. MIR에는 범위를 검사하는 `VecIndex` 명령을 더했다. `loop`는 `break`로만 끝나고, 문법의 `break [expr]`대로 값 있는 `break`가 `loop` 식의 값을 정한다. `while`·`for` 안의 값 있는 `break`와 값 유무를 섞은 `loop`는 `E_TYPE`이다. 포매터·AST REPL·디버거(조건 `n % 2 == 0`과 `loop`의 역방향 간선)도 새 구문을 처리한다. `make -C compiler/prototype` 뒤 `python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k remainder_truncates -k vec_index_borrows -k loop_break_values -k loop_remainder_and_vec_index`가 부호 격자와 최솟값 경계, 0 나머지·`MIN % -1` 패닉의 정리 순서, 길이·음수·최솟값·빈 `Vec` 첨자, 안쪽 `loop`만 끝내는 `break`, 값을 옮긴 뒤의 정리와 정리 중 패닉을 AST·MIR·네이티브에서 대조한다. 안내서 예제는 50건(실행 41, 오류 9)이 됐고 `python3 -IB tests/doc/test_guide_examples.py`가 [제어 흐름 예제](docs/guide/language.ko.md#제어-흐름)의 출력 `95 1 -1`을 세 실행기에서 확인한다. 교차검증에서 나온 결함도 고쳤다. AST 인터프리터는 전파 중인 `break` 값을 실행기마다 한 칸에만 두어, 값 있는 `break`가 블록을 빠져나가며 돌린 소멸자(또는 소멸자가 부른 함수) 안의 `loop`가 그 값을 가져갔다. 그래서 `14` 대신 `0`, 문자열 대신 빈 줄을 냈고, 소멸자 있는 결과는 일찍 해제되어 필드 접근에서 SEGV로 끝났다. 이제 소멸자를 실행하는 동안 전파 중인 값을 치워 두었다가 되돌린다. 반환값은 호출마다 따로 보관하고 `continue`는 예외 값이라 같은 문제가 없음을 확인했다. `break loop {…}`·`return loop {…}`의 `E_SYNTAX`, `loop { break return 1; }`의 `E_TYPE`(이제 발산하는 식이다), `Vec` 원소의 필드를 옮길 때 배열이라고 적던 `E_MOVE` 문구도 고쳤다. `-k loop_break_value_survives -k loop_as_break_and_return`이 이를 세 실행기에서 대조한다. 값 없는 `break`가 첫 값 있는 `break`의 값 식 안에 있으면(`break { if c { break; } 5 }`, `break break;`) 값 있는 쪽을 값 식 검사 뒤에야 기록해 혼용 검사를 빠져나가 SEGV·MIR 내부 오류를 내던 것도, 값 식보다 먼저 기록해 `E_TYPE`으로 고쳤다(`-k bare_break_inside_the_first_break_value`). 남은 제한이 둘 있다. `(loop { break 2; }) + n`처럼 `loop`가 왼쪽 피연산자이면 `loop` 식의 타입을 다시 매기지 않아 리터럴이 `f64`로 굳고 `E_TYPE`이다(`n + loop {…}`와 `let r: i32 = loop {…}`는 통과한다). 값 있는 `loop`를 문장으로 쓰면 값은 오류 없이 버려진다.

비동기 공유 매개변수 작업의 후속을 정리했다. [G2 MIR 명령 대조표](docs/prereg/g2-mir-inventory.md)에 빠져 있던 연산 코드 19개(`ExplicitNonfinite`, `FloatMin`·`FloatMax`·`FloatIsNan`·`FloatIsFinite`, `ScaleI32`·`ScaleI64`, `DurationFromSeconds`, `StoreField`, `ArcWrap`·`ArcClone`·`ArcBorrow`, `VecLen`·`VecPush`·`VecElement`·`VecRemove`·`VecRetainKeep`·`VecRetainReject`·`VecRetainFinish`)를 실제 로워링·VM·네이티브 생성기와 대조해 채웠다. 등록 16건은 이 명령들을 실행하지 않으므로 모두 "없음"이고, 같은 적중 ID를 쓰는 경우와 별도 회귀 시험을 행마다 적었다. 공유 구조체 참조의 위치 진단은 이제 "only allowed as a function or method parameter"(반환 타입·필드)와 "only allowed as an argument for a shared parameter"(`let r = &s;`)라고 쓴다. 비동기 함수도 이 매개변수를 받으므로 "synchronous"를 뺐다. 비동기 함수의 `&Vec<T>`·`&Arc<T>` 매개변수와 수신자 있는 비동기 메서드의 공유 매개변수·뒤 인자 대기를 회귀 시험에 더했다. `make -C compiler/prototype` 뒤 `python3 -IB tests/g2/test_coverage.py`가 20건을 통과하고, `python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k async_shared_vector -k async_method_with_shared -k shared_structure -k patient_id_shared`가 세 실행기의 출력 `42 136 9 8 7`, `3 123 4 114 5 215`, 감사 순서 `first dropped` 뒤 `counter released`와 거부 진단을 대조한다.

비동기 함수가 공유 구조체와 `&PatientId` 매개변수를 받는다. `async fn fetch(client: &Client, n: i32)`는 `fetch(&client, n).await`처럼 부른 자리에서 기다리며, 기다리는 동안 호출자가 `client`를 소유하고 옮기거나 바꿀 수 없다. 퓨처를 이름에 묶거나 반환·폐기하면 `E_TYPE`, `s.spawn`으로 자식 태스크에 넘기면 `E_BORROW`다(로드맵 8.5의 1차 규칙). `make -C compiler/prototype` 뒤 `python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k async_shared_structure`가 세 실행기의 출력·취소·패닉 정리와 거부 진단을 대조하고, `python3 -IB tests/doc/test_compiler_examples.py -k section_2_10`이 §2.10 282–283행의 통과와 289행의 `E_BORROW`를 확인한다. 설계 문서 예제 107건의 분류는 통과 73, 지정 진단 일치 5, 차단 22, 불일치 0, 유보 7 그대로이며, §2.10의 첫 진단만 대여 제한에서 원문이 선언하지 않은 `PacsClient`로 옮겨갔다. 차단 22건의 원인 분류는 [문서 타입 검사 기록](docs/prereg/p1a-doc-typecheck.ko.md#직접-기다리는-비동기-공유-매개변수)에 있다.

사용자 안내서에 다섯 문서를 더했다. [실습](docs/guide/tutorial.md)은 수액 주입 점검기 하나를 처음부터 만들며 단위, 범위 타입, `Result`, 입력 처리, 테스트, 요구사항 추적, 프로젝트 파일, 디버거를 차례로 쓴다. [C++·Rust 개발자를 위한 안내](docs/guide/from-cpp-rust.md)는 두 언어의 습관이 시제품에서 어떻게 달라지는지를 실측한 동작으로 적었고, [빠른 참조](docs/guide/cheatsheet.md)는 문법·명령·진단 코드를 한 장에 모았다. [자주 묻는 질문](docs/guide/faq.md)과 [용어집](docs/guide/glossary.md)은 쓸 수 있는 범위와 문서의 용어를 정리한다. 새 예제 6건을 더해 안내서 예제는 49건(실행 40, 오류 9)이다. `make -C compiler/prototype` 뒤 `python3 -IB tests/doc/test_guide_examples.py`가 실습 완성본의 출력 `1 of 4 accepted`와 오버플로 예제의 종료 코드 1을 AST·MIR·네이티브에서 대조하고, `python3 -B tools/doccheck/check.py --syntax`는 `design syntax: 156/156 passed`를 낸다.

DICOM 루프백 실습에 Study Root 조회·전송을 더했다. `qr_scp.sal`이 보관 파일의 경로 목록을 색인해 C-FIND·C-MOVE·C-GET 요청을 처리하고, `find_scu.sal`·`move_scu.sal`·`get_scu.sal`이 요청을 보낸다. `make -C compiler/prototype` 뒤 `compiler/prototype/build/salus test --engines=both examples/dicom`이 식별자 코덱·매칭·명령 인코딩과 소켓 없는 프로토콜 왕복을 세 실행기에서 확인한다. 실제 통신은 `tests/dicom`이 Salus끼리와 pynetdicom 3.0.4 양방향으로 확인하고(가상 환경 준비는 실습 안내에 있다), `tests/dicom/test_dcmtk.sh`가 `kcenon/dcmtk-docker`의 DCMTK 3.6.9와 Linux 컨테이너에서 세 실행기 양방향으로 확인한다. DCMTK와 붙였을 때 나온 C-GET 연결 협상의 두 문제(16,384바이트를 넘는 연결 요청의 거절, 중복된 Role Selection 응답의 거절)를 고쳤다. 꺼진 목적지로의 C-MOVE는 `failed-uids …`와 `status 49153`(`C001H`)을 출력하고 수신기는 계속 동작한다. 이를 위해 연결 실패를 값으로 받는 내장 `tcp::try_connect_loopback_plaintext`와 `tcp::connect_status`를 더했다. 제품의 미니 PACS는 P4 범위이며 이것은 합성 데이터와 평문 루프백 전용의 선행 실습이다. [실행 방법과 지원 프로필](examples/dicom/README.ko.md#queryretrieve-지원-프로필) · [표준 원문 확인과 검증 기록](docs/prereg/dicom-network.ko.md#queryretrieve-루프백-실습)

주장 대장의 보장 여덟 개(CL-03 단위 차원, CL-08 버린 `Result`·퓨처, CL-19 null·예외 없음과 전수 `match`, CL-27 온도의 점과 차이, CL-31 이동과 대여, CL-32 수치 변환, CL-41 모듈 경계, CL-62 검사한 프로그램만 실행)를 범위를 적은 "시험함"으로 올렸다. `make -C compiler/prototype` 뒤 `python3 -IB tests/claims/test_claims.py`가 거부 사례의 진단 ID와 행을 `check`·`run`·`build`에서 대조하고, 허용 사례가 프로그램 안에서 비교한 값을 AST·MIR·네이티브에서 확인한다. 기대값은 주장과 규칙에서 먼저 정했고, 별도 세션의 교차 검토에서 나온 지적으로 사례와 시험을 고쳤다. 그 검토에서 드러난 두 차이는 `32f4230`에서 처리계를 고쳤다. 실패한 `Result`나 소유 퓨처를 `let saved = store();`처럼 이름에 묶고 읽지 않으면 이제 `E_TYPE`이고(일부러 버리는 표기는 `let _ = …;` 하나다), `u8`·`u16`에서 `f32`로처럼 모든 값이 정확히 드는 변환은 `as`로 쓸 수 있다. [판정과 범위](docs/prereg/claims-p1a-tested.md) · [주장 대장](spec/claims.md) · [이상 목록](docs/anomalies.md)

2026-11-26에 사용자 안내서를 `f8a1582`의 시제품에 맞췄다. 그동안 산문으로만 적었던 튜플, 상수와 `constexpr fn`, 구조체 갱신과 타입 매개변수, `move` 클로저와 파이프, 정수 수량과 `Duration`, 범위 타입, 코드 체계, 선택 값, `for await`, `Arc`에 실행 예제를 붙여 안내서 예제가 31건에서 43건(실행 35, 오류 8)이 됐다. `make -C compiler/prototype` 뒤 `python3 -IB tests/doc/test_guide_examples.py`가 실행 예제의 출력을 AST·MIR·네이티브에서, 오류 예제의 진단을 표시한 줄에서 대조한다. 같은 날 `python3 -IB tools/verify.py`는 검수 사례 55/55, 위해 통제 실행 확인 13건·설계 연결 10건이었다. [무엇이 늘었나](docs/guide/status.ko.md#최근에-달라진-것) · [안내서](docs/guide/README.md)

`Ok(value)`와 `Err(error)`는 반환식이나 인자의 기대 타입이 `Result`일 때 바로 쓸 수 있다. 같은 이름의 사용자 함수가 있으면 그 함수를 호출한다. 패턴은 대상의 `Result` 타입에서 변형을 고른다. `Result<void, E>`의 성공은 `Ok(())`로 생성하고 분해할 수 있다. `make -C compiler/prototype` 뒤 `python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k bare_result_constructors -k result_patterns`로 세 실행기의 결과를 대조한다. [사용 예제](docs/guide/safety.ko.md#실패를-값으로-result와-)

`Option<T>`와 `T?`는 같은 타입이다. `Some(…)`와 `None`으로 생성하고 분해한다. `make -C compiler/prototype` 뒤 `python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k test_option_`를 실행하면 세 실행기가 `Result<String?>`에서 오류, 값 없는 성공, 문자열이 있는 성공을 구별하는지 확인한다. [선택 값 안내](docs/guide/safety.ko.md#값이-있을-수도-있을-때)

`option ?? fallback`은 값이 없을 때만 기본값을 계산한다. 같은 빌드에서 `python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k test_coalesce_`를 실행하면 기본값 평가 횟수, 후위 `?` 전파와의 결합, 소유 값 이동·해제를 세 실행기에서 대조한다. [기본값과 오류 전파](docs/guide/safety.ko.md#값이-있을-수도-있을-때)

`packet?.payload.values[index()]`는 패킷이 없으면 첨자 인자까지 건너뛴다. `python3 -IB tools/verify.py --hazard HZ-P0-13`은 `None` 경로에서 첨자 단언을 건너뛰고 `Some` 경로에서 값 7을 읽는지 확인한다. [위해 통제와 시험](spec/p0-hazards.md)

`String.clone()`과 기대 타입이 `String`인 `str.into()`는 원본을 읽어 별도 소유 값을 만든다. `python3 -IB tests/doc/test_compiler_examples.py -k original_optional`은 실제 `&PatientId`와 문서용 조회 서명을 연결해 §2.8 전체 원문의 타입 검사를 확인한다. [보호 인자와 원문 대조](docs/prereg/p1a-doc-typecheck.ko.md#보호-환자-식별자의-공유-인자)

`Result<T, E>`는 선언한 구조체·열거형을 오류로 담고, `?`는 같은 오류 타입을 돌려주는 함수에 값을 넘긴다. `make -C compiler/prototype` 뒤 `python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k custom_result_error`로 기본 `Error`와 사용자 정의 오류, 오류의 이동·소멸을 AST·MIR·네이티브에서 확인할 수 있다. [실행 예제](docs/guide/safety.ko.md#실패를-값으로-result와-)

M1의 말뭉치, 정상 시드, 사전 생성기, 시뮬레이터와 독립 오라클을 고정 입력으로 재현했다. `python3 -IB review/m1-hu/oracle.py`는 합성 입력 42개를 고정 기대값과 대조한다. CT 전송 시험에서는 세 Salus 실행기의 모달리티 SCU가 합성 Part 10 파일 네 개를 독립 Storage SCP로 보냈고 12회 모두 이름 문자셋·픽셀과 성공 응답이 일치했다. [M1 산출물과 재현 명령](docs/prereg/m1-readiness.ko.md#2026-11-25-g1-전-산출물-재현)

G1의 Salus·Rust 비교용 A·B 후보를 각각 네 범주로 구성했다. `python3 -IB review/g1-comparison/prepare.py verify`는 현재 Salus와 잠근 Rust 비교판으로 시작 진단, 참조 수정과 공개 입력만 맞히는 오수정을 검사한다. 이 리허설에서는 과제·언어 조합 16개 모두 참조 수정이 두 입력 단계를 통과했고 오수정이 비공개에서 걸렸다. 실제 참가자 시험 전에는 비교 구성과 채점 환경의 동결을 확인한다. [검토 및 개별 과제 배포](docs/prereg/g1-comparison.md)

비동기 `&self` 메서드는 `item.read().await`처럼 직접 기다린다. 메서드가 중단되어도 호출자가 수신자를 소유하며, 정상 반환이나 취소 뒤 다시 쓸 수 있다. `make -C compiler/prototype` 뒤 `python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k async_shared_receiver`로 AST·MIR·네이티브의 대기·취소 후 정리와 수신자 이동 거부를 확인할 수 있다. [대여와 호출 범위](docs/guide/safety.ko.md#빌려주기)

동기와 비동기 메서드는 값 수신자 `self`로 구조체를 넘겨받는다. 비동기 메서드는 `item.close().await`처럼 부른다. `make -C compiler/prototype` 뒤 `python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k owned_receiver`를 실행하면 세 실행기의 수신자 이동과 타임아웃 뒤 소멸이 일치하는지 확인할 수 있다. [구조체 예제](docs/guide/language.ko.md#구조체)

동기 `&mut self` 메서드는 `var`로 선언한 구조체와 그 필드에서 부른다. 인자를 계산하는 동안 수신자와 겹치는 경로를 사용하면 `E_BORROW`다. `make -C compiler/prototype` 뒤 `python3 -IB tests/doc/test_guide_examples.py`로 `Order.expedite()`가 주문 8의 표시를 `urgent`로 바꾸는지 세 실행기에서 확인할 수 있다. [구조체 예제](docs/guide/language.ko.md#구조체)

`for sample in &samples`는 `Vec` 원소를 앞에서부터 읽고 컬렉션에 소유권을 남긴다. `remove(index)`는 그 위치의 원소를 꺼내고, `retain(|sample| …)`은 조건을 만족하는 원소만 기존 순서대로 남긴다. 공유 순회 중 같은 컬렉션을 변경하면 `E_BORROW`다. `make -C compiler/prototype` 뒤 `python3 -IB tests/doc/test_guide_examples.py`로 원소 `a`, `b`, `c`를 읽은 뒤 `audit:b`, `audit:c`, 길이 `1`, `audit:a`가 같은 순서로 나오는지 세 실행기에서 확인한다. [공유 순회와 삭제 예제](docs/guide/safety.ko.md#소유하는-컬렉션-vec)

2026-11-20 기능 기준 커밋은 `55d3840`이다. CLI와 확장에서 예제 프로젝트를 실행하고, 요구사항·위험 통제의 연결과 세 엔진의 테스트를 대조했다. macOS arm64 설치본은 폴더와 단일 파일 창에서 시험했고, Linux x86-64 VSIX에 담긴 `salus`는 QEMU에서 실행했다. [프로젝트 예제](examples/traceability.salproj) · [전체 검수 방법](docs/usage.ko.md#한-번에-검증하기)

세 실행 엔진과 `.salproj` 검증은 모듈 간 공개 함수 호출과 공개 구조체·열거형 값의 전달을 지원한다. 가져온 모듈에서도 `async fn`·`.await`, 태스크 스코프와 `spawn`, CPU 잡, 채널·가상 시계·원자 연산을 쓸 수 있고, 그 실패는 세 엔진에서 연산이 있는 파일의 위치로 보고한다. `salus trace`는 실행 엔진을 고르지 않고 여러 파일 프로젝트의 요구사항 연결을 정적으로 검사한다. 파일 번호·경로를 담은 동적 적중 추적(`--trace-mir`)은 MIR 실행과 네이티브 빌드에서 나온다. 디버거 없는 실행 기록·재생과 일반 MIR 디버거(터미널과 DAP)도 여러 파일 프로그램을 지원한다. 저장한 v2 기록의 디버거 재생과 여러 파일 디버그 세션의 기록(완주·중단), 일반 디버그 세션과 기록하는 디버그 세션의 여러 파일 핫 리로드도 지원한다. 기록하는 세션은 적용한 판마다 정지 위치·실행 순번과 그 판의 파일별 해시를 v2 기록에 남긴다. `debug --record R.salrec --keep-sources DIR`이 판마다의 원문을 해시 이름으로 저장하면 `salus replay R.salrec --sources-from DIR [--debug]`가 기록한 순번의 정지에서 같은 판을 다시 적용하며 결정적으로 재생한다. 예제 세션의 재생은 세션 뒤의 디스크가 마지막 판이어도 `2`, `2`, `20`, `200`과 종료 코드 0이다. 같은 재생을 `--debug --editor`로 열면 편집기 채널에 기록한 판마다 그 판별 소스 표를 알리고, VS Code(확장 0.34.0)는 기록하는 시작 구성의 `keepSources`로 원문을 저장한 뒤 **실행 기록 재생**에서 그 저장소 폴더를 골라 같은 판을 같은 정지에서 다시 적용한다. 호출 스택의 프레임은 그 프레임이 시작한 판의 원문으로 열리며, 디스크와 다른 판은 읽기 전용 리비전 원문이다. 디버거와 확장은 리로드·호출 스택에서 소스를 정규 파일만 기다리지 않고 읽으므로, 소스가 FIFO 같은 특수 파일로 바뀌면 지운 파일과 같이 답하고 시작 파일이 특수 파일이면 디버그를 시작하지 않는다. [기록하는 세션의 본문 교체](docs/usage.ko.md#기록하는-디버그-세션에서-함수-본문-바꾸기) · [여러 판 기록의 재생](docs/usage.ko.md#판별-원문을-저장하고-여러-판-기록을-재생하기) · [편집기 재생](docs/usage.ko.md#편집기에서-여러-판-기록을-재생하기) 끝나기 전에 멈춘 디버그 세션의 기록은 멈춘 자리(정지, 프로그램 시작 전, 입력을 기다리던 읽기)도 담는다. `salus replay`(여러 판이면 `--sources-from DIR`)는 기록 세션과 같은 출력으로 그 자리까지 실행한 뒤 한 줄로 알리고 종료 코드 0으로 끝난다. 외부 입력(`--input`)은 어느 기록의 재생이든 기록이 소비한 바이트만 읽으므로 파이프·FIFO에는 그 뒤가 남는다. `--debug`와 VS Code(확장 0.35.0)는 그 자리에서 멈춰 변수와 스택을 보이고, 기록에 없는 실행이 되는 계속·단계 실행은 거부한다. 사용자가 명시적으로 요청하면(터미널 재생의 `resume`, VS Code 확장 0.37.0 재생 구성의 `resumeAfterEnd`) 그 자리의 상태에서 기록에 없는 실제 실행으로 이어 가고, 넘어가는 경계를 터미널의 한 줄과 디버그 콘솔로 알린다. 그 뒤의 프로그램 입력은 `--input` 파일에서 기록이 소비한 뒤의 바이트이고, 출력·종료 코드는 같은 프로그램을 중단 없이 디버그한 것과 같다. [끝난 자리에서 이어 가기](docs/usage.ko.md#중단-기록의-끝난-자리에서-실제-실행으로-이어-가기) 그 재생에 `--record NEW.salrec`(VS Code 확장 0.38.0은 재생 구성의 `resumeRecordFile`)을 주면 이어 간 세션 전체를 새 기록으로 남긴다. 끝까지 가면 완주 기록, 다시 멈추면 그 자리까지 재생해 또 이어 갈 수 있는 중단 기록이다. 이미 EOF를 본 뒤 이어 가서 입력을 더 읽으면 새 기록에 입력 경계를 담으므로 재생에서도 각 읽기가 같은 바이트를 받는다. 이어 가지 않은 세션은 아무것도 남기지 않는다. [이어 간 세션의 새 기록](docs/usage.ko.md#이어-간-세션을-새-기록으로-남기기) 여러 기록이 함께 쓰는 원문 저장소는 `salus sources DIR --keep R.salrec [--keep …] [--prune]`으로 정리한다. 남길 기록들이 `--sources-from`으로 읽을 수 있는 모든 판의 원문은 지우지 않고, 어느 기록에도 필요하지 않은 원문을 JSON으로 보고하며 `--prune`을 줄 때만 그것을 지운다. 기록 하나라도 읽을 수 없으면 아무것도 지우지 않는다. VS Code 확장 0.38.1은 이어 간 세션의 새 기록을 저장했는지 처리계의 종료 코드로 알린다. [원문 저장소 정리](docs/usage.ko.md#원문-저장소를-정리하기) [중단한 세션의 재생](docs/usage.ko.md#중단한-디버그-세션의-기록을-그-자리까지-재생하기) `salus build`로 만든 실행 파일은 컴파일러와 소스 없이 `./프로그램 --record R.salrec [--input FILE] [--embed-input]`으로 실제 실행(소비한 입력, 실제 워커 수로 실행한 스케줄, 반환값 또는 패닉의 파일·행·열)을 같은 형식에 기록하고, `salus replay`가 MIR·AST·디버거로 재생한다. CPU 워커 풀에만 있는 한계로 멈춘 실행은 기록하지 않고 그 이유를 알린다. [빌드한 실행 파일의 기록](docs/usage.ko.md#빌드한-실행-파일의-실행-기록) 로컬 모듈이 없는 단일 소스 프로그램(v1 기록)의 기록하는 디버그 세션도 같은 방식이다. 적용한 판마다 정지의 실행 순번과 그 판의 해시를, 끝나기 전에 멈춘 세션은 멈춘 자리를 담고, `--keep-sources`·`--sources-from`과 VS Code(확장 0.36.0)의 **실행 기록 재생**으로 같은 판을 같은 정지에서 다시 적용하거나 그 자리까지 재생한다. 이전 판이 쓴 단일 소스 중단·여러 판 기록은 이 판으로 다시 기록하라고 알린다. 저장소로 재생하면 원래 시작 소스·모듈이 없거나 특수 파일이어도, 그 디렉터리가 없어도 CLI와 확장 모두 저장소의 원문으로 재생한다. 저장소 없는 재생의 소스 읽기는 `run`과 같은 일반 읽기여서 파이프로 준 소스를 읽고, 작성자 없는 FIFO에서는 기다린다. [단일 소스 기록의 재생](docs/usage.ko.md#단일-소스-프로그램의-여러-판중단-디버그-기록-재생하기) 네이티브 핫 리로드는 후속 작업이다. 현재 검증 범위, 수용 조건과 과거 승인 버전은 로드맵에 모았다. 의료 제품 착수 관문 G0는 2026-11-24에 통과로 기록했고, 참가자 비교 실험으로 판정하는 G1은 별도의 판단 단계다. [다음 세션 인계](docs/08-roadmap.ko.md#다음-세션에서-이어갈-위치) · [보수적 검토와 게이트웨이 전이표 이력](docs/09-conservative-review.md)
