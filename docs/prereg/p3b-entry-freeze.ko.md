# P3b 착수 전 동결: M3 영상 게이트웨이 위해 통제 및 M4 전이 대조 (이슈 #22, #60)

> **언어**: [English](p3b-entry-freeze.md) | **한국어**

2026-12-07 기준 커밋 `75098fd`에서 P3b 영상 게이트웨이 구현 착수 전에 고정해야 할 ① M2 FHIR `A08`/`A40` 반영(`#22`)과 ② `spec/gateway-transitions.md` 및 `review/gateway-model/gwmodel.py` 기반 M3·M4 대조 동결(`#60`)을 기록한다.

## 1. M2 `A08`/`A40` 반영 (`#22`)

- `tools/m2_adt_a08_a40.py` 및 `tests/prototype/test_m2_a08_a40.py`에서 `A08`(환자 정보 갱신 + 환자 판 `E5` 올림)과 `A40`(폐기 MRN 비활성화·생존 MRN 리다이렉트·중복 병합 멱등성·자기 병합 거부·감사 기록)을 검증했다.
- Rust M2 정식 경로 반영 및 통합 실행은 Rust 툴체인 환경(CI)에서 보완한다.

## 2. `spec/gateway-transitions.md` ↔ M3·M4 동결 대조표 (`#60`)

| 전이표 사건 / 규칙 | M3 게이트웨이 위해 통제 | M4 소형 모델(`review/gateway-model/gwmodel.py`) | P3b 구현 연결 |
|---|---|---|---|
| `E1`~`E4` 착수·성공·실패·불확실 | 응답 유실을 실패가 아니라 불확실로 기록(`CL-28`, `CL-29`) | `run-9.15`~`run-9.17` 모델 검증 완료 | `tools/gateway_journal.py` (`#24`) |
| `E5` 판 올림 (`A08`/`A40`/오더 변경) | 대조 완료 후 오더 변경·병합 시 자동 재대조 | `gwmodel.py` 판 올림 전이 고정 | `tools/quarantine_cli.py` (`#62`) |
| `E6` 작업자 시작(강제 종료 복구) | 단계 경계 강제 종료 후 마지막 커밋 상태에서 재개·중복 등록 0건 | `run-9.17` 재시작 경로 대조 | `tools/gateway_journal.py` (`#24`) |
| `E7` 감사 복구 | 감사 장애 중 수신 영상 격리 보존·결정 감사 없이 외부 효과 금지 | 감사 대기 전이 고정 | `tools/quarantine_cli.py` (`#63`) |
| `E8`·`E10` 사람의 결정·정정 과업 닫힘 | 격리 배정·해제·정정·폐기 RBAC 및 교착 없음 확인(`CL-30`) | `find-9.17` 교착 부재 탐색 완료 | `tools/quarantine_cli.py` (`#26`, `#61`) |

## 3. M4 독립 참조 구현 및 차등 검증 실행 (`#60`, `#24`)

- **독립 참조 구현**: `review/m4-gateway/m4_reference.py` (`M4-S01`~`M4-S08`, `HZ-GW-01`~`HZ-GW-08`, `spec/gateway-transitions.md` 전이 ID `E1`~`E8`·강제 종료 복구 `E6` 매핑).
- **차등 검증기**: `review/m4-gateway/diff_verify.py`가 `GatewayJournal`·`QuarantineController`와 독립 참조 결과를 8개 시나리오 전수 대조하며, 불일치 시 전이 ID·입력 순서·단일 재실행 명령(`--scenario M4-Sxx`)을 보고한다.
- **실행 명령**:
  ```sh
  python3 -IB review/m4-gateway/diff_verify.py
  python3 -IB tests/prototype/test_m4_gateway_differential.py -v
  ```
- **결과**: 8/8 시나리오 일치(불일치 `0`건), `tools/verify.py`(`m4-gateway-differential`) 및 `.github/workflows/linux-x86-64-g3b.yml` 상시 연결.
