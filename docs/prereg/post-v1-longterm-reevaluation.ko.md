# G4 이후 장기·조건부 로드맵 18건 일괄 재평가 (Stage 9)

> **언어**: [English](post-v1-longterm-reevaluation.md) | **한국어**

2026-12-07 기준 커밋 `75098fd`에서 v1 출시(G4 통과) 이후 재평가 대상으로 분류된 장기·조건부 이슈 18건(`#79`~`#91`, `#94`, `#95`, `#97`, `#99`, `#102`)에 대해 ① 선행 관문 충족 여부, ② 의료 현장 수요 및 대안 대비 투자 효율, ③ v1 이후 로드맵 **편입 후보 / 보류 / 기각(외부 위임)** 권고안을 정리하고, 채택 후보에 대한 사전 등록(prereg) 초안을 작성한다. 최종 채택은 G4 ⑦에서 `kcenon`이 결정한다.

---

## 1. 장기·조건부 18건 일괄 재평가표

| 이슈 | 주제 | ① 선행 관문 조건 | ② 의료 수요 · 대안 대비 투자 효율 | ③ 권고안 |
|---|---|---|---|---|
| `#97` | DICOM MWL (Modality Worklist) | G3b·G4 통과 + P4 SCU/SCP 완료 | **매우 높음** — 영상 검사 오대조의 근본 예방(모달리티 사전 오더 조회). 기존 `med.dicom` 코어 재사용으로 효율 높음 | **편입 후보 (v1.1 1순위)** |
| `#102` | DICOM Storage Commitment | G3b·G4 통과 + P4 PACS 완료 | **높음** — 영상 유실 방지(모달리티 삭제 전 영속 보관 보증). 기존 `GatewayJournal`과 직접 연결 | **편입 후보 (v1.1 1순위)** |
| `#95` | FHIR IG 프로파일 검증 | G3·G4 통과 + `med.fhir` 완료 | **높음** — KR Core / US Core 등 국가별 FHIR 상호운용 인증 필수 요건. JSON Schema + StructureDefinition 검증기 확장 | **편입 후보 (v1.1 2순위)** |
| `#80` | 3D 렌더링 볼륨 구성·표시·측정 | G4 통과 + M5 말뭉치(`#28`) 완료 | **중~높음** — 방사선/외과 측정 정확성. M5 기하 검증 기반 위에 C ABI GPU/VTK 브리지 연계가 효율적 | **편입 후보 (v1.2, 측정·구성 우선)** |
| `#89` | 추가 네이티브 타깃 (Linux arm64, macOS arm64 정식) | G2·G4 통과 | **높음** — Apple Silicon 및 ARM64 병원 서버·엣지 기기 확산. LLVM 백엔드가 이미 다중 타깃 지원 | **편입 후보 (v1.1)** |
| `#99` | DICOM MPPS (Performed Procedure Step) | G3b·G4 + `#97` MWL | **중간** — 검사 진행 상태 보고. MWL 도입 후 병원 RIS 연동 수요에 따라 추가 ([재평가·오라클 근거](v1.2-dicom-mpps.md)) | **보류 (v1.2 조건부)** |
| `#90` | FHIR R5 지원 | G3·G4 통과 | **낮음~중간** — 현재 임상 현장 주력은 R4(4.0.1). R5 채택률 확인 후 착수 ([재평가·오라클 근거](v1.2-fhir-r5-compat.md)) | **보류** |
| `#94` | FHIRPath 평가기 | G3·G4 + `#95` IG 검증 | **중간** — `#95` IG 불변식(invariant) 평가에 부분 필요. 전체 스펙 대신 IG 필수 부분집합 검토 ([재평가·오라클 근거](v1.2-fhirpath-subset.md)) | **보류 (`#95` 연계 조건부)** |
| `#84` | Class C 무할당 실행·자격 근거 | G4 통과 + 정적 스택/SMT 연구 | **특화 수요** — 주입 펌프 등 Class C 임베디드. 단일 개발자 기준 자격 비용이 매우 큼 | **보류 (외부 파트너 확보 시)** |
| `#86` | Cortex-R/M 내장 타깃 | `#84` Class C + G4 | **특화 수요** — `#84`와 결합되어야 의미 있음 | **보류 (`#84` 종속)** |
| `#85` | 병렬 태스크 대여 수명 규칙 | G2·G4 + `#20` borrowck-2 | **낮음~중간** — `Arc<T>` 및 값 복사로 v1/v1.1 요구 충족 가능 | **보류** |
| `#83` | 정밀 실행 모드 메모리 모델·추적 | G2·G4 | **낮음~중간** — ASan/UBSan + MIR VM으로 대부분의 결함 탐지 가능 | **보류** |
| `#81` | wasm32 웹 뷰어 타깃 | G4 + `#80` | **중간** — 웹 뷰어는 기존 OHIF/Cornerstone.js 생태계가 강력해 직접 구현 효율 낮음 | **보류** |
| `#87` | safe Salus 영상 코덱 | G4 + `#78` 코덱 샌드박스 | **낮음** — `#78` 별도 프로세스 샌드박스 + OpenJPEG/libjpeg-turbo가 성능·검증 면에서 압도적 우위 | **기각 (샌드박스 위임 유지)** |
| `#82` | C++ 헤더 직접 가져오기 (`import cpp`) | G4 + `#45` C ABI | **효율 매우 낮음** — Swift/Rust도 수년 소요된 난제. C ABI 심(`#45`)으로 충분 | **기각 (C ABI 유지)** |
| `#79` | 자체 GUI 실행 모델·접근성 | G4 | **효율 매우 낮음** — 의료 UI는 웹/네이티브 프레임워크 + `med.ops` API 분리가 규제·유지보수에 유리 | **기각 (경계 API 분리 유지)** |
| `#91` | HL7 CDA 지원 | G3·G4 | **낮음** — 신규 연동은 FHIR R4/KR Core 중심. 레거시 CDA는 외부 변환기 위임 | **기각 (외부 변환기 위임)** |
| `#88` | 컴파일러 자기 호스팅 | G4 + 언어 문법 완전 안정 | **임상 가치 없음** — C++20/LLVM 처리계 유지가 안정성·자격 근거 관리에 유리 | **기각 (v1.x 범위 밖)** |

---

## 2. 채택 후보 5건 사전 등록(prereg) 초안

1. **`#97` DICOM MWL + `#102` Storage Commitment (v1.1 영상 워크플로 확장)**
   - **착수 관문**: G4 통과 및 P4 C-FIND/C-STORE SCP 인수 완료.
   - **목표 및 검증**: RIS 오더 대장 → MWL C-FIND SCP 응답(한글 `ISO_IR 192`/`ISO 2022 IR 149` 포함), `N-ACTION`/`N-EVENT-REPORT` Storage Commitment 영속 `fsync` 확인 후에만 성공 보고. `DCMTK`(`findscu`/`storescu`) 및 `pynetdicom` 2개 외부 구현 상호운용 0불일치.
   - **근거 자료**: `#97` 합성 워크리스트·환자 대조 오라클 시험 및 재평가 기록은 [v1.1-dicom-mwl.md](v1.1-dicom-mwl.md), `examples/dicom_mwl/`, `tests/dicom/test_mwl_acceptance.py`에, `#102` Storage Commitment 영속 `fsync`·응답 지연·부분 실패·재시작 복구 오라클 시험 및 재평가 기록은 [v1.1-dicom-stgcmt.md](v1.1-dicom-stgcmt.md), `examples/dicom_stgcmt/`, `tests/dicom/test_stgcmt_acceptance.py`에 고정했다.
2. **`#95` FHIR IG 프로파일 검증 (v1.1 상호운용 강화)**
   - **착수 관문**: G4 통과 및 `med.fhir` R4 클라이언트 완료.
   - **목표 및 검증**: 고정된 KR Core / US Core `StructureDefinition` 번들을 입력으로 필수 카디널리티, 바인딩 코드 체계(`#47`), `modifierExtension`(`#51`)을 정적·런타임 검증. 공식 HL7 FHIR Validator 출력과 100% 일치 대조.
   - **근거 자료**: `#95` 기본 R4 통과 vs KR Core IG 프로파일 위반 대조 오라클 시험 및 재평가 기록은 [v1.1-fhir-ig-validation.md](v1.1-fhir-ig-validation.md), `examples/fhir_ig_validator/`, `tests/prototype/test_fhir_ig_acceptance.py`에 고정했다.
3. **`#89` 추가 네이티브 타깃 승인 시험 (v1.1 Linux arm64 · macOS arm64 정식화)**
   - **착수 관문**: G2 Linux x86-64 통과 및 G4 통과.
   - **목표 및 검증**: 타깃별로 G2 16건 + ASan/UBSan 16건 + UCUM 단위 오라클 398건 + CT HU 오라클 42건 불일치 0건 확보.
   - **근거 자료**: `#89` `Darwin-arm64`(`macOS arm64`) 실측 4종 근거(`normal.json`, `sanitized.json`, `unit-oracle-398.json`, `hu-two-paths-42.json`)와 시제품 실행 환경 vs 승인 타깃 구분·ABI 배포 제한은 [v1.1-native-target-approval.md](v1.1-native-target-approval.md), `review/target-approval/macos-arm64/`, `tests/g2/test_target_approval_contract.py`에 고정했다.
4. **`#80` 3D 볼륨 구성·측정 인수 범위 (v1.2)**
   - **착수 관문**: G4 통과 및 M5 합성 슬라이스 말뭉치(`#28`) 기준값 확정.
   - **목표 및 검증**: IPP 정렬·간격 보정·갠트리 틸트 감지 후 3D 거리/부피 측정 오차 `≤ 0.1 mm`를 독립 기하 오라클과 대조(렌더링 표시는 C ABI 경계 분리).
   - **근거 자료**: `#80` 3D 볼륨 기하 검증·측정 오라클·뷰어 위해 분석·GPU/C ABI 경계 검토는 [v1.2-3d-volume-acceptance.md](v1.2-3d-volume-acceptance.md), `examples/volume_3d_measure/`, `tests/prototype/test_volume_3d_acceptance.py`에 고정했다.
