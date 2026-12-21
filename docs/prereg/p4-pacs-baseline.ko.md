# P4 설계 기준선: PACS 조회·전송·DICOMweb·비식별화·코덱 격리 (이슈 #31, #74~#78)

> **언어**: [English](p4-pacs-baseline.md) | **한국어**

v1 출시(G4 통과) 이후 착수할 P4 단계의 설계 기준선과 `examples/dicom/` 루프백 실습 대비 제품 인수 격차(`#31`)를 정리한다.

| 영역 / 이슈 | v1 제품 기준선 | P4 제품 인수 요구사항 (v1 이후) | 참조 / 제품 시험 |
|---|---|---|---|
| C-FIND/C-MOVE/C-GET SCU·SCP (`#74`, `#75`) | 루프백 C-ECHO/C-STORE 및 기본 Q/R (`examples/dicom/`, `tests/dicom/test_query_retrieve.py`) | 환자 대조·권한 검증·미니 PACS 색인·목적지 AE 검증 | v1 이후 계획 (`#74`, `#75`; 프로토타입 시뮬레이션은 `#516`/`#531`에서 제거됨: [model-sim-retirement.md](../verification/model-sim-retirement.md)) |
| DICOMweb (`#76`) | 없음 | QIDO-RS/WADO-RS/STOW-RS + TLS 1.3/mTLS·인증 연동 | v1 이후 계획 (`#76`) |
| PS3.15 비식별화 (`#77`) | PS3.15 기본 프로파일 및 burned-in 픽셀 차단 (`examples/dicom_deid/`, `tests/prototype/test_rt_pacs_bridge_abi.py`, `tests/prototype/test_examples_e2e.py`) | 가명화(키 기반 결정적 토큰) vs 익명화(비가역) 구분 | `#77` 이중 모드 확장은 v1 이후 계획; 기본 프로파일은 제품 시험으로 검증 |
| 외부 코덱 샌드박스 (`#78`) | v1에서는 비압축·허용 전송 구문 범위로 제한 | JPEG2000/HTJ2K 등 외부 C/C++ 코덱을 별도 프로세스로 격리해 크래시·메모리 오염 차단 + 침투 시험 | v1 이후 계획 (`#78`) |

- **P4 완료 관문 요건 (로드맵 §8.3.3)**: 도메인 검토, PS3.15 Annex E 프로파일·옵션 대조, 픽셀 데이터 Burned-in PHI 검토, 코덱 샌드박스 침투 시험, 이전 검사 조회의 환자 대조 시험.
