# PACS 연동 워크플로우 오케스트레이터 (`pacs_router`)

> **언어**: [English](README.md) | **한국어**

병원 영상의학과에서 모달리티(CT/MR)로 촬영한 DICOM 검사(Study)를 Modality Worklist(MWL) 처방과 대조하고, AE Title 규칙에 따라 주 PACS(`PACS_MAIN`)·응급 뇌졸중 AI(`AI_STROKE`)·장기 보관 VNA(`VNA_ARCHIVE`)로 라우팅·재시도·병행 팬아웃 전송하는 Salus 다중 모듈 예제 프로젝트입니다.

## 시연하는 Salus 언어 기능

- **DICOM AE Title 검증 (`text::byte_len`, `text::contains_only`)**: DICOM PS3.5 AE VR 규칙(1~16바이트, 대문자 영문·숫자·`_`·`-` 허용, 공백/역슬래시 차단)을 정적·동적으로 검사하고 모달리티·응급도(`STAT`/`ROUTINE`)별 라우팅 대상을 결정합니다.
- **MWL(Modality Worklist) 대조 & `Phi` 격리**: PHI 보호 값(`Phi<str>`)에 담긴 환자 식별자를 노출하지 않은 채 예정 모달리티와 실제 촬영 모달리티의 일치 여부를 대조하고, 불일치 시 `WorklistError::ModalityMismatch`로 전송을 차단합니다.
- **장애 자동 복구(resilient) C-STORE 전송 (`task::supervise`, `AtomicI32`, RAII `~AssociationLease`)**: PACS 연결의 일시적 거절은 재시작 한도 안에서 자동 복구(`RECOVERED`)하고, 지속적인 장애는 한도 초과 시 안전하게 격상(`DEAD_LETTER`)하며, 중단 시에도 소멸자(`~AssociationLease`)가 연결 리스(lease)를 해제합니다.
- **병행 다중 목적지 팬아웃 (`task::scope`, `spawn`, `channel::bounded`, `task::timeout_at`, `time::now`)**: 응급 뇌졸중 CT 검사를 `AI_STROKE`와 `PACS_MAIN`으로 동시 전송하고, 제한 시간 예산(`timeout_at`)을 넘긴 느린 보관 목적지는 취소해 응급 판독 지연(SLA 위반)을 방지합니다.
- **ATNA 스타일 감사 로그 & 추적성 (`trace::audit`, `#[req]`, `#[risk_control]`, `#[verifies]`)**: 모든 라우팅·재시도·격상 이벤트를 PHI 없이 감사 스트림에 기록합니다.

## 파일 구성

| 파일 | 역할 |
| --- | --- |
| `pacs_router.salproj` | 프로젝트 진입점, 검사 디렉터리, 요구사항 목록 정의 |
| `pacs_router.requirements.txt` | 요구사항 ID 4건 (`REQ-PACS-AET`, `REQ-PACS-WORKLIST`, `REQ-PACS-RETRY`, `REQ-PACS-FANOUT`) |
| `pacs/aet.sal` | DICOM AE Title 검증 및 모달리티·응급도 기반 라우팅 정책 |
| `pacs/worklist.sal` | PHI 보호 값(`Phi<str>`)으로 격리된 MWL 처방 대조, 불일치 거부, `RoutingJob` 생성 |
| `pacs/forwarder.sal` | `task::supervise` C-STORE 재시도/격상, RAII 연결 리스(lease), `task::scope` 다중 목적지 팬아웃 |
| `main.sal` | AE Title·MWL·일시 복구·장애 격상·다중 팬아웃 시나리오 및 `#[verifies]` 단위 테스트 |

## 실행과 검증

```sh
# 1. 프로그램 실행 (AST / MIR / LLVM 네이티브)
compiler/prototype/build/salus run examples/pacs_router/main.sal
compiler/prototype/build/salus run --engine mir examples/pacs_router/main.sal

# 2. 세 실행기에서 단위 테스트 대조
compiler/prototype/build/salus test --engines=both examples/pacs_router

# 3. 프로젝트 구조 및 요구사항 추적성 검증
compiler/prototype/build/salus verify examples/pacs_router/pacs_router.salproj
```
