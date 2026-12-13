# P4 설계 기준선: PACS 조회·전송·DICOMweb·비식별화·코덱 격리 (이슈 #31, #74~#78)

> **언어**: [English](p4-pacs-baseline.md) | **한국어**

v1 출시(G4 통과) 이후 착수할 P4 단계의 설계 기준선과 `examples/dicom/` 루프백 실습 대비 제품 인수 격차(`#31`)를 정리한다.

| 영역 / 이슈 | `examples/dicom/` 현행 실습 | P4 제품 인수 요구사항 | 구현 참조 / 시험 |
|---|---|---|---|
| C-FIND/C-MOVE/C-GET SCU·SCP (`#74`, `#75`) | 단일 루프백 C-ECHO/C-STORE | 환자 대조·권한 검증·미니 PACS 색인·목적지 AE 검증 | `tools/p4_pacs.py`, `tests/prototype/test_p4_pacs.py` |
| DICOMweb (`#76`) | 없음 | QIDO-RS/WADO-RS/STOW-RS + TLS 1.3/mTLS·인증 연동 | `tools/p4_pacs.py` |
| PS3.15 비식별화 (`#77`) | 없음 | 가명화(키 기반 결정적 토큰) vs 익명화(비가역) 구분 + Burned-in 픽셀 PHI 거부 | `deidentify_ps315` (`test_p4_pacs.py`) |
| 외부 코덱 샌드박스 (`#78`) | 없음 | JPEG2000/HTJ2K 등 외부 C/C++ 코덱을 별도 프로세스로 격리해 크래시·메모리 오염 차단 + 침투 시험 | `decode_in_sandbox` (`test_p4_pacs.py`) |

- **P4 완료 관문 요건 (로드맵 §8.3.3)**: 도메인 검토, PS3.15 Annex E 프로파일·옵션 대조, 픽셀 데이터 Burned-in PHI 검토, 코덱 샌드박스 침투 시험, 이전 검사 조회의 환자 대조 시험.
