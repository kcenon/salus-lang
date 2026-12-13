# G3b 영상 게이트웨이 권한 경계 및 DICOM 입력 방어 검토 (이슈 #64)

> **언어**: [English](g3b-security-review.md) | **한국어**

2026-12-10 기준 `develop`에서 영상 게이트웨이의 UL·DICOM 입력 파서(`tools/med_dicom.py`, `review/m1-hu/oracle.py`), 격리 조정 API·CLI(`tools/quarantine_cli.py`), 감사 장애 보류·응급 경로의 신뢰 경계, 거부 정책 및 결정적 방어 퍼징 결과를 정리한다.

## 1. 신뢰 경계 및 거부 정책

| 경계 / 구성 요소 | 신뢰 수준 | 거부 정책 및 적용 통제 |
|---|---|---|
| DICOM 문자집합 디코더 (`med_dicom.decode_dicom_text`) | 비신뢰 외부 입력 | 허용 집합(`""`, `ISO_IR 6`, `ISO_IR 192`, `ISO 2022 IR 149`) 외 즉시 거부(`E_DICOM_CHARSET`), 잘못된 바이트 시퀀스 엄격 거부(`E_DICOM_DECODE`) |
| C-STORE SCP 격리 저장소 (`med_dicom.QuarantineScp`) | 비신뢰 DICOM 송신자 | 경로 탐색(`/`·`\`·`..`) 및 빈 SOP UID 즉시 거부(`E_DICOM_UID`), 동일 UID 상이한 해시 충돌 시 덮어쓰기 금지 및 `0xC000` 실패 반환, `0o600` 권한 + `fsync` + 원자적 `os.replace` |
| 좌표계 연산 (`med_dicom.Point3`) | 내부/외부 좌표 입력 | `Lps`와 `Ras` 암묵 혼용 거부(`E_SPACE`), 명시적 `to_ras()`/`to_lps()` 변환만 허용 |
| 격리 조정 API·CLI (`quarantine_cli.QuarantineController`) | 인증된 운영자 경계 | 허용 역할(`radiology_ops`, `admin`) 외 모든 해제·검토 내보내기·사본 삭제 요청 거부(`E_OPS_FORGED`) |
| 감사 장애 보류·응급 경로 (`CL-28`) | 장애 격리 경계 | 감사 장애(`audit_outage=True`) 중 해제·자동 재대조 전면 차단(`E_AUDIT_OUTAGE`), 보류 큐(`pending_audit_hold`) 적재 후 감사 복구 시 재생(`recover_audit_hold`) |
| Classic CT HU 메타데이터·픽셀 입력 (`review/m1-hu/oracle.py`) | 비신뢰 DICOM 태그·픽셀 | 범위 밖(`outside-scope`) 6종·부적합(`invalid`) 17종 전수 거부, 부분 HU 발행 금지 |

## 2. 방어 시험 및 결정적 퍼징 실행 결과

- **실행 명령**:
  ```sh
  python3 -IB tests/prototype/test_g3b_dicom_defensive_fuzz.py -v --report-json artifacts/g3b-linux-x86-64/g3b-dicom-fuzz.json
  ```
- **시험 범위**: 시드 `20261210` 기준 문자집합 무작위 바이트 퍼징 400회 + Classic CT HU 메타데이터/픽셀 변이 퍼징 300회 + 경로 탐색·SOP UID 해시 충돌·`0o600` 권한·LPS/RAS 혼용·비인가 역할 5종·감사 장애 보류 및 복구.
- **결과**: 5/5 시험 스위트 통과, 미해결 결함 `0`건. `tools/verify.py`(`g3b-dicom-defensive-fuzz`) 및 `.github/workflows/linux-x86-64-g3b.yml`에 상시 연결.

## 3. G3b 도메인·사용적합성 검토자 판단 기록란

| 검토 항목 | 제출 근거 | 판정 |
|---|---|---|
| 도메인 검토자 (DICOM 입력·거부·격리 경계) | 본 문서, `g3b-dicom-fuzz.json`, `review/m4-gateway/diff_verify.py` | [ ] 승인 / [ ] 보완 |
| 사용적합성 검토자 (조정 CLI·검토 내보내기·잔여 사용 위험) | `test_g3b_reconcile_and_hu.py`, `g3b-decision-package.md` | [ ] 승인 / [ ] 보완 |
