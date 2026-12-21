# G3b 영상 게이트웨이 권한 경계 및 DICOM 입력 방어 검토 (이슈 #64)

> **언어**: [English](g3b-security-review.md) | **한국어**

`#531` 반영 기준(2026-12-10 초안 갱신)에서 영상 게이트웨이의 UL·DICOM 입력 파서(`runtime/abi/salus_rt_ksx1001.h`, `stdlib/salus/pacs_bridge_shim.c`), 저장(`examples/dicom/dicom/storage.sal`), 좌표계 타입 안전성(`tests/ui/declarative/space_frame_mismatch.sal`) 및 `#101` Track M 참조 모델(`review/m1-hu/oracle.py`, `tools/quarantine_cli.py`)의 신뢰 경계, 거부 정책, 제품 libFuzzer/E2E 방어 검증 결과를 정리한다.

## 1. 신뢰 경계 및 거부 정책

| 경계 / 구성 요소 | 신뢰 수준 | 거부 정책 및 적용 통제 |
|---|---|---|
| DICOM 문자집합 디코더 (`runtime/abi/salus_rt_ksx1001.h`, `stdlib/salus/pacs_bridge_shim.c`) | 비신뢰 외부 입력 | 허용 집합(`""`, `ISO_IR 6`, `ISO_IR 192`, `ISO 2022 IR 149`) 외 즉시 거부(`tests/prototype/test_rt_pacs_bridge_abi.py`), 손상된 UTF-8·JIS 이스케이프 시퀀스 및 미지원 문자집합(`ISO 2022 IR 87`, `SHIFT_JIS`, `UTF-16`) 실패 안전(fail-closed) 거부 |
| C-STORE SCP 저장소 (`examples/dicom/dicom/storage.sal`) | 비신뢰 DICOM 송신자 | 경로 탐색(`/`·`\`·`..`) 및 빈/유효하지 않은 SOP UID 즉시 거부, 동일 UID 상이한 해시 충돌 시 덮어쓰기 금지 및 `0xC211` 충돌 상태 반환(`tests/prototype/test_examples_e2e.py`), `0o600` 원자적 저장 |
| 좌표계 연산 (`tests/ui/declarative/space_frame_mismatch.sal`) | 내부/외부 좌표 입력 | AST·MIR·네이티브 전 엔진에서 `Lps`와 `Ras` 암묵 혼용 컴파일 거부, 명시적 `to_ras()`/`to_lps()` 변환만 허용 |
| Track M 조정 참조 모델 (`tools/quarantine_cli.py`, `#101` 비제품 참조) | 인증된 운영자 참조 모델 | 허용 역할(`radiology_ops`, `admin`) 외 해제·검토 내보내기·사본 삭제 요청 거부(`E_OPS_FORGED`) 검증 모델 |
| 감사 장애 보류·응급 경로 (`CL-28`) | 장애 격리 경계 | 감사 장애(`audit_outage=True`) 중 해제·자동 재대조 전면 차단(`E_AUDIT_OUTAGE`), 보류 큐(`pending_audit_hold`) 적재 후 감사 복구 시 재생(`recover_audit_hold`) |
| Classic CT HU 메타데이터·픽셀 입력 (`review/m1-hu/oracle.py`) | 비신뢰 DICOM 태그·픽셀 | 범위 밖(`outside-scope`) 6종·부적합(`invalid`) 17종 전수 거부, 부분 HU 발행 금지 |

## 2. 방어 시험 및 제품 퍼징 실행 결과

- **실행 명령**:
  ```sh
  python3 -IB tests/prototype/test_g3b_product_fuzz.py -v --report-json artifacts/g3b-linux-x86-64/g3b-dicom-fuzz.json
  ```
- **시험 범위**: `tools/product_fuzz_evidence.py`로 실제 C99/Salus 제품 libFuzzer/드라이버(`pacs_bridge`, `framing`)를 실행하고, 문자집합/권한 부정 입력 시험(`tests/prototype/test_rt_pacs_bridge_abi.py`), `examples/dicom/store_scp.sal` E2E 충돌·경로 탐색 차단(`tests/prototype/test_examples_e2e.py`), LPS/RAS 컴파일 차단(`space_frame_mismatch.sal`), Classic CT HU 오라클 퍼징(`tests/m1/test_hu_oracle.py`)을 함께 검증한다.
- **결과**: 제품 퍼징 대상 전체가 크래시·행·새니타이저 결함 `0`건으로 통과한다. `tools/verify.py`(`g3b-product-fuzz`) 및 `.github/workflows/linux-x86-64-g3b.yml`에 상시 연결한다(레거시 `med_dicom.py` 시뮬레이션은 `#531`에서 제거됨: [model-sim-retirement.md](../verification/model-sim-retirement.md)).

## 3. G3b 도메인·사용적합성 검토자 판단 기록란

| 검토 항목 | 제출 근거 | 판정 |
|---|---|---|
| 도메인 검토자 (DICOM 입력·거부·격리 경계) | 본 문서, `g3b-dicom-fuzz.json`, `review/m4-gateway/diff_verify.py` | [ ] 승인 / [ ] 보완 |
| 사용적합성 검토자 (조정 CLI·검토 내보내기·잔여 사용 위험) | `test_g3b_reconcile_and_hu.py`, `g3b-decision-package.md` | [ ] 승인 / [ ] 보완 |
