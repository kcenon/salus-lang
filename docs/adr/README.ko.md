# 설계 결정 기록

> **언어**: [English](README.md) | **한국어**

2026-11-24에 P0 기록을 시작하며 기존에 내린 결정과 기준 리비전을 이 문서로 옮겼습니다. 표의 시점은 각 결정을 처음 내린 시점입니다. 당시 선택의 근거는 09에, 현재 적용 범위는 08과 이 표에서 연결한 문서에 있습니다. 결정을 변경할 때는 동일한 ID에 새 적용 기준과 사유를 연결하고 이전 결정의 근거를 보존합니다. [개발 기록](../08-roadmap.ko.md#개발-기록p0부터) · [판정 기록](../prereg/g0-review.md) · [문법 조항과 테스트](../../spec/grammar-conformance.md) · [이상 목록](../anomalies.md)

## 첫 설계 검토의 열 가지 결정

2026-11-17 검토와 처음 보존한 Git 리비전 `0a49604`를 출처로 삼았습니다. 현재 내용이 달라진 항목에는 적용 근거를 함께 연결했습니다. [원래 발견과 대안](../09-conservative-review.ko.md#90-결론)

| ID | 선택과 근거 | 현재 적용 |
| --- | --- | --- |
| ADR-001 | 릴리스 바이너리의 관찰 제한을 툴체인이 제공하는 수단의 제거로 한정했습니다. 외부 관찰까지 차단한다고 보장할 수 없으므로 디버거 부착 차단·자가 검증은 제품에서 위험을 따져 선택합니다. | [릴리스 경계](../04-dual-execution.ko.md#452-릴리스-바이너리의-관찰-차단-다섯-겹과-각각의-지위) |
| ADR-002 | 운영 기록을 감사·보안 이벤트·진단/운영 로그로 분리하고, 오프셋 기반 크래시 서명과 선택적 봉인 진단(sealed diagnostics)을 두었습니다. 기록 채널별 목적과 현장 재현을 함께 고려한 선택입니다. | [현장 대응](../04-dual-execution.ko.md#453-그래도-현장-문제는-풀어야-한다) |
| ADR-003 | borrow된 자식 태스크는 부모와 같은 스레드에서 폴링하고, 다른 스레드로 넘길 때는 소유 값으로 제한합니다. borrow 프레임이 이동하거나 취소 후 borrow가 사용되는 문제를 방지합니다. | [태스크와 취소](../02-syntax.ko.md#210-비동기와-구조적-동시성) |
| ADR-004 | 옵셔널 연산과 오류 전파를 구분하고, 버린 `Result`를 정적 오류로 처리하기로 했습니다. 초기 단위 환산은 `x × c`로 정의하고 정수의 `as` 변환은 곱셈 방향만 허용했습니다. 원점이 다른 아핀(affine) 환산에서 곱셈·덧셈 분리 반올림은 후속 결정입니다. | [수치 규칙](../02-syntax.ko.md#23-바인딩과-기본-타입) · [오류와 옵셔널](../02-syntax.ko.md#28-오류와-옵셔널) |
| ADR-005 | NaN 등에 범위 검사와 비정상값 테스트를 적용합니다. 최대값으로 보정(clamping)하면 잘못된 입력을 안전한 값으로 오인할 수 있습니다. 추적 도구는 테스트 연결을, 검토는 assert의 적절성을 확인합니다. | [범위 타입](../03-safety.ko.md#36-범위-타입과-코드-체계-타입) · [추적성](../07-regulatory.ko.md#73-추적성) |
| ADR-006 | Class C의 장기 설계에서 승인된 HAL과 신뢰 기반(trusted base)의 경계를 허용합니다. import 방향 제한과 실행 중 분리는 별도로 확인합니다. | [프로파일과 장기 범위](../07-regulatory.ko.md#72-안전-등급-프로파일) |
| ADR-007 | 오더 불일치 영상을 격리하고 환자 식별자의 발급 기관을 비교합니다. 영속 오더 대장은 ORC-1을 처리하고 FHIR 쓰기는 아웃박스에 둡니다. 환자·오더 리비전의 검증은 원본 유실과 잘못된 환자 등록을 줄이기 위한 후속 설계입니다. | [게이트웨이 작업 전이](../../spec/gateway-transitions.md) |
| ADR-008 | DICOM 저장값·단위·행/열, FHIR modifierExtension, 문자셋, 비식별화의 문맥을 각각 해석합니다. 단일 기본값이나 타입 이름만으로 의료적 의미를 단정할 수 없습니다. | [FHIR](../05-network-hl7.md#53-fhir) · [DICOM](../06-pacs-3d.ko.md#61-dicom-데이터-모델) |
| ADR-009 | 표준 판본과 법률 적용 범위, Salus 코딩 규칙, 제품 조직의 인허가 제출 판단을 분리합니다. | [표준과 책임](../07-regulatory.ko.md#71-관련-규격과-salus의-접점) · [G0 공개 근거](../prereg/g0-standards.md) |
| ADR-010 | 언어 독립 자산을 조기에 축적하고 단일 A01 MVP와 중단 규칙을 둡니다. 3D·정밀 모드·Class C·C++ 헤더 상호운용은 후속 단계로 배정합니다. | [단계와 검증 게이트](../08-roadmap.ko.md#83-두-트랙-단계-관문) · [투자 판정](../prereg/g1-investment.md) |
| ADR-011 | 장기 GUI 기반 착수 전에 결정적 UI 모델(Display List)과 Zero-SOUP 선형 리소스(`term::*`) 기반 TUI 아키텍처를 선행 도입합니다. 모델 계층은 3개 실행 엔진(`salus verify`)으로 검증하고, 터미널 제어는 `live_io`에 격리합니다. | [TUI 아키텍처 및 API 명세](../tui-architecture.md) · [GUI 경계](../08-roadmap.ko.md#814-gui-지원-계획) |
| ADR-012 | C-ABI 코어 임베딩을 1급으로 지원하는 안전 우선 의료 시스템 언어(선택지 A)를 채택했습니다: LLVM 값 언박싱, `#[repr(C)]` FFI, 반복형 drop, 침투형 `Arc<T>`, `--release` `-O3`(ThinLTO 유예), `bus factor = 1` 조건의 `#488`–`#490` 단계적 경계 수립. | [ADR-012](adr-012-systems-vs-domain-core.ko.md) · [현재 구현 상태](../guide/status.ko.md) |
| ADR-013 | v0.x/v1 POSIX 전용 타깃 경계(`x86_64-unknown-linux-gnu`, `aarch64-unknown-linux-gnu`, `aarch64-apple-darwin`)를 명문화하고, 미지원 Windows 호스트·트리플에 대한 CMake/C++/CLI `--target` fail-closed 차단(`#89` 이연) 및 Linux x86-64·macOS arm64·Linux arm64의 플랫폼별 CI 검증 범위를 명시했습니다. | [ADR-013](adr-013-posix-v1-platform-policy.ko.md) · [안전 매뉴얼](../safety-manual.ko.md) |
| ADR-014 | `compiler/prototype/`를 6개 계층(`frontend`, `typeck`, `mir`, `codegen`, `runtime`, `cli`)으로 분리하고 CMake `OBJECT` 라이브러리 및 표준 `GNUInstallDirs` `install()`/`CPack` 패키징을 도입했습니다. | [ADR-014](adr-014-compiler-layered-modularization.ko.md) · [Issue #525](https://github.com/kcenon/salus-lang/issues/525) |
| ADR-015 | 중립 `salus::rt::GenSlotTable`을 `runtime/abi/salus_rt_handle_table.hpp`로 추출하고 풀·실행기·DICOM SCP 프로세스 종료 정리와 `salus.pool` RAII `WorkerPool` 역할 재정립을 확정했습니다. | [ADR-015](adr-015-runtime-lifecycle-and-pool-boundary.ko.md) · [런타임 ABI](../runtime/kcenon-runtime-abi.ko.md) |
| ADR-016 | 비동기 코루틴 실행을 `CoroTasks`·`Scheduler`·`IoReactor`로, CPU 작업 풀을 `salus_rt_pool_*`로 표준화하고 미연결 `salus_rt_exec_*` C ABI 헤더와 shim을 폐기해 flat C ABI를 9종에서 8종으로 축소했습니다. | [ADR-016](adr-016-async-executor-and-coro-runtime.ko.md) · [런타임 ABI](../runtime/kcenon-runtime-abi.ko.md) |
| ADR-017 | AST 인터프리터(`engine_interpreter.cpp`) 호출 지점과 `salus repl` 이관 비용(`MirReplSession`, 600~900 LOC)을 실사한 뒤 `#611`에서 **제한적 선택지 B2**(`채택됨`)로 개정했습니다: `#590` 완료 기능 집합에서 AST 인터프리터를 **제거 일정 없이 동결**하고, 신규 기능은 `typeck`·`mir_lower`·`mir_vm`·`mir_llvm`에만 구현해 실행 전 `E_AST` 거부(기본 `salus repl`은 커밋 전 거부)를 적용하며, 신규 기능 테스트에 `// engines: mir, native` 및 손으로 계산한 기대 출력을 의무화하고 향후 제거 판단은 `#593`의 4개 필수 근거 조건에 맡깁니다. | [ADR-017](adr-017-execution-engine-consolidation.ko.md) · [04 §4.2](../04-dual-execution.ko.md#42-왜-mir에서-갈라지는가) |

## 프로젝트 결정의 인덱스

[08 §8.15 결정 기록](../08-roadmap.ko.md#815-결정-기록)에 적힌 번호를 그대로 유지합니다. 적용 조건이나 실제 검증 시점을 새로 정의하는 표가 아닙니다.

| 원래 번호 | 결정 | 근거 리비전 또는 적용 문서 |
| --- | --- | --- |
| 1 | 트랙 L·M 및 검증 게이트 G0~G4/G3b | 2026-11-17 계획 · [단계와 검증 게이트](../08-roadmap.ko.md#83-두-트랙-단계-관문) |
| 2 | Rust 참조 M2·M4와 G1 비교 구성 | 2026-11-24 G0 확인 `c5a1185` · [M2 실행 결과 일치](../prereg/m2-a01-equivalence.md) |
| 3 | 3D 렌더링을 장기 범위로 배정 | 2026-11-17 결정 · [장기 범위](../08-roadmap.ko.md#813-장기-로드맵) |
| 4 | v1 타깃을 Linux x86-64로 한정 | G0 `c5a1185` · [v1 범위](../08-roadmap.ko.md#812-v1의-범위) |
| 5 | P0·P1a·트랙 M은 상한 없음, P1b 이후는 별도 | `3af9f8e` · [투자 및 유예](../prereg/g1-investment.md) |
| 6 | G1 가설 A의 대조군, 분석·표본 등록 방법 | `024c0de`, G0 `c5a1185` · [사전 등록](../prereg/g1-hypothesis-a.md) · 2026-12-06 #19로 참가자 실험은 선택 사항 |
| 7 | 개인 개발·검증·판정과 별도 Sol 사전 검토 | `f1b086e`, 일회성 G0 위임 `c5a1185` · [역할](../08-roadmap.ko.md#811-역할-개발-기록-원문-확인) |
| 8 | 관찰 차단 4·5계층은 제품별 선택 | [릴리스 경계](../04-dual-execution.ko.md#452-릴리스-바이너리의-관찰-차단-다섯-겹과-각각의-지위) |
| 9 | 로컬 Git, 검토 리비전 식별 후 반영, 커밋 서명은 선택 | 첫 커밋 `0a49604`, G0 `c5a1185` · [버전 관리](../08-roadmap.ko.md#개발-기록p0부터) |
| 10 | 제품 UI는 외부 구현, GUI 기반은 장기 | G0 `c5a1185` · [GUI 경계](../08-roadmap.ko.md#814-gui-지원-계획) |
| 11 | P3b 이후 영상 게이트웨이 검증 게이트 | [G3b ①~⑪](../08-roadmap.ko.md#833-관문) |
| 12 | 조정 CLI는 제품 구성 요소, 지정 PHI 내보내기 | G0 `c5a1185` · [조정 CLI 형성 평가](../prereg/g3b-med-ops-formative.md) · 2026-12-06 #19로 대표 사용자의 형성 평가는 검증 게이트 조건에서 제외 |
| 13 | 환자·오더 리비전과 검사 단위 정정·불확실의 경계 | [외부 검토 2차](../09-conservative-review.ko.md#914-외부-검토-2차-반영2026-11-17) · [전이표](../../spec/gateway-transitions.md) |
| 14 | 발신자 관측 MLLP 루프백 ACK 250 ms | `bce65f1` · [계측과 현 관측 한계](../prereg/m2-a01-equivalence.ko.md#루프백-기술-리허설과-채택-기준) |
| 15 | G2 `f64` 단위 오라클 398건과 하위 구성 | `9dd771a` · [수치·정적 거부의 구성](../prereg/m1-unit-oracle.ko.md#g2-최소-사례와-채택-기준) |
| 16 | G0 자동 위임 판정과 P0 착수 | `c5a1185` · [판정과 남은 단계](../prereg/g0-review.md) |
| 17 | P0 완료(설계 EBNF 동결 및 1차 위해 검토) | [판정과 재현](../prereg/p0-completion.ko.md) |
| 18 | P1a 착수(선행 모델·UCUM 대조·최소 UI 기준선 동결) | [판정과 재현](../prereg/p1a-entry.ko.md) |
| 19 | 참가자·대표 사용자의 관측을 검증 게이트 조건과 중단 사유에서 제외. 사유: 개인 프로젝트이므로 외부 관측을 확보하기 어려움 | 2026-12-06 사용자 결정 · [결정 기록](../08-roadmap.ko.md#815-결정-기록) · [G1 판정](../prereg/g1-investment.md) · [G3b ⑨](../prereg/g3b-med-ops-formative.md) |
| 20 | P1a 종료 승인 | 2026-12-15 소유자 승인 (`develop` @ `fbf59ad`) · [종료 근거와 서명](../prereg/p1a-exit-evidence.ko.md) |
| 21 | G1 계속 및 #36 절차 승인 | 2026-12-17 소유자 승인 (`develop` @ `ed3b86b`) · [G1 판정 자료](../prereg/g1-decision-package.ko.md) · [P3 착수 동결 기록](../prereg/p3-entry-freeze.ko.md) |
| 22 | P1b/P2 종료 및 G2 의미 일치 통과 | 2026-12-17 소유자 승인 (`develop` @ `8cb8c74`) · [P1b 체크리스트](../prereg/p1b-tooling-checklist.ko.md) · [G2 동결 명세](../prereg/g2-native-freeze.ko.md) |
| 23 | 개인 프로젝트 2단계 LLM-대리 게이트 (`#71`, `#73`) | 2026-12-18 소유자 결정 · [결정 기록](../08-roadmap.ko.md#815-결정-기록) · [G4 판정 자료](../prereg/g4-decision-package.ko.md) |
| 24 | 보수적 재평가 기준선 및 단계별 개선 로드맵 (`#479`, `#480`) | 2026-12-19 소유자 결정 · [결정 기록](../08-roadmap.ko.md#815-결정-기록) · [단계별 로드맵](../08-roadmap.ko.md#83-두-트랙-단계-관문) |
