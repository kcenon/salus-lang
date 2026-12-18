# G3b 관문 판정 자료 모음: 영상 게이트웨이·HU·격리 조정·장애 연습 (이슈 #25, #26, #61~#64)

> **언어**: [English](g3b-decision-package.md) | **한국어**

2026-12-07 기준 커밋 `75098fd`에서 P3b 영상 게이트웨이 완료 및 G3b 관문 통과 판정에 필요한 근거를 정리한다.

## 1. G3b 검증 현황

| 이슈 | 내용 | 로컬 검증 (macOS arm64) | Linux x86-64 / 외부 검토 보완 |
|---|---|---|---|
| `#25` | Classic CT HU 42건 두 경로(MIR·네이티브) 독립 오라클 대조 | `review/m1-hu/oracle.py` `42/42` + `compare_engines.py` MIR `42/42`·네이티브 `42/42` 통과 | **Linux x86-64 CI 완료** (run `48532459621`: MIR `42/42`·네이티브 `42/42` 불일치 `0`건, [hu-two-paths-42.json](../../review/m1-hu/evidence/5fd1439-linux-x86-64/hu-two-paths-42.json)) |
| `#24`, `#60` | 영상 게이트웨이 영속 처리·장애 복구 및 M4 독립 참조 차등 검증 | `review/m4-gateway/diff_verify.py` 8/8 일치 (`tests/prototype/test_m4_gateway_differential.py`) | CI 포함 (`m4-gateway-diff.json` 아티팩트) |
| `#26`, `#61` | 격리 조정 CLI·검토용 내보내기·사본 삭제·과업 점검 | `tools/quarantine_cli.py` Python 컨트롤러 모델 대상 `test_g3b_reconcile_and_hu.py` 통과 | 2026-12-06 결정(#19)에 따라 대표 사용자 형성 평가는 **"측정하지 않음"** 기록, 남는 사용 위험(`usability/reconciliation-cli-handoff.json` -> `usability/handoff.json`)을 안전 매뉴얼로 이관 |
| `#62` | 오더 변경·`A40` 병합 뒤 검사 단위 자동 재대조 | `test_study_auto_rematch_after_a40_merge_and_late_order` 통과 | `spec/gateway-transitions.md` 전이표 대조 완료 |
| `#63`, `#64` | 감사 장애 보류·복구, 권한 경계·위조 해제 거부, DICOM 방어 퍼징 | 감사 장애 중 해제 차단(`CL-28`), 비인가 역할 거부, DICOM/HU 결정적 퍼징 5/5 통과 ([g3b-security-review.md](g3b-security-review.md)) | CI 포함 (`g3b-dicom-fuzz.json` 아티팩트); 외부 `pynetdicom`·`DCMTK` 상호운용은 `prototype-units.yml`에서 실행 |

## 2. `kcenon` G3b 최종 체크리스트

- [x] `.github/workflows/linux-x86-64-g3b.yml` 실행 원자료 확보 (`#25` MIR·네이티브 42/42 불일치 0건, run `48532459621`; `#24`·`#60` M4 차등 8/8)
- [x] `kcenon` 합성 환경 조정 CLI 과업 점검 완료 및 잔여 사용 위험의 안전 매뉴얼 이관 확인 (G3b ⑨ — `python3 -IB tools/g3b_reconcile_walkthrough.py`, `G3B-WALKTHROUGH-2026-001`: 대화형 실제 CLI 빌드가 아닌 `tools/quarantine_cli.py` Python 컨트롤러 모델 실행 기준, 계약 시험 `tests/prototype/test_g3b_reconcile_and_hu.py`; 결정 `#19`에 따라 대표 사용자 형성 평가는 `"측정하지 않음"`으로 분리 기록하고 잔여 사용 위험을 `usability/reconciliation-cli-handoff.json`, [docs/safety-manual.ko.md](../safety-manual.ko.md) 및 `evidence/usability/handoff.json`에 이관함)
- [x] 외부 DICOM 두 구현 상호운용 CI 확인 완료 (G3b ⑤ — `.github/workflows/prototype-units.yml`에서 `tests/dicom/test_echo.py`·`test_store.py`·`test_query_retrieve.py`의 `pynetdicom` 3.0.4 및 `tests/dicom/test_dcmtk.sh`의 `DCMTK` 3.6.9 검증)
- [ ] 도메인 검토자·사용적합성 검토자 승인 (G3b ①)
- [ ] G3b 통과 및 P5(규제 툴링·v1 출시 근거) 착수 서명
