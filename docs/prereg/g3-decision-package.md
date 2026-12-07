# G3 관문 판정 자료 모음: 의료 MVP·A01 인수·보안·장애 연습 (이슈 #50, #51, #12, #21, #56, #57)

2026-12-07 기준 커밋 `75098fd`에서 P3 구현 및 G3 관문 통과 판단에 필요한 근거를 정리한다. 최종 G3 판정은 `kcenon` 및 사용적합성 검토자 승인 후 확정한다.

## 1. P3·G3 구성 요소 검증 현황

| 영역 / 이슈 | 산출물 | 로컬 검증 (macOS arm64) | Linux x86-64 / Rust 보완 |
|---|---|---|---|
| `med.hl7` (`#50`) | `tools/med_hl7_fhir.py`, `tests/prototype/test_hl7_fhir_g3.py` | MLLP 프레이밍·ADT 파싱·원/강화 ACK(`AA`/`CA`/`AR`) 통과 | CI 포함 |
| `med.fhir` (`#51`) | `tools/med_hl7_fhir.py`, `tests/prototype/test_hl7_fhir_g3.py` | `modifierExtension` 거부(`CL-22`)·응답 유실 재조회 복구 통과 | CI 포함 |
| A01 장애 연습·시연 제한 (`#56`) | `tests/prototype/test_hl7_fhir_g3.py`, `tools/release_sign.py`(`#42`) | 응답 유실 복구·비릴리스 서명 거부 통과 | `tests/m2/test_restart.py` CI 실행 |
| 위협 모델·SOUP·API 방어 (`#57`) | `tools/net_audit_policy.py`(`#44`, `#48`, `#104`), `tools/med_core.py`(`#52`) | TLS 1.3/1.2·mTLS·타임아웃·RBAC/만료·평문 PHI 거부 통과 | SOUP(TLS) CVE 최신 점검 + 퍼징 CPU 예산 기록 필요 |
| `ANO-003` 250 ms ACK (`#12`) | `.github/workflows/linux-x86-64-g3.yml` | **미실행** (로컬 macOS arm64; Linux x86-64 정식 타깃 필요) | `linux-x86-64-g3.yml` CI에서 요청별·단계별 지연 측정 |
| M2 Rust vs Salus A01 대조 (`#21`) | `.github/workflows/linux-x86-64-g3.yml` | **미실행** (로컬에 `cargo`/`rustc` 없음) | `linux-x86-64-g3.yml` CI에서 `rehearse.py --engine all` 및 `tests/m2/` 전수 실행 |

## 2. `kcenon` G3 관문 최종 체크리스트

- [ ] `.github/workflows/linux-x86-64-g3.yml` 실행 결과 확보 (`ANO-003` 250 ms 원인 규명·통과 및 `#21` Rust vs Salus A01 일치 확인)
- [ ] 가설 B(작성 인·시 ≤ 120%, 리뷰 결함 ≤ 100%) 실측 집계 완료 (`#105`)
- [ ] 외부 사용적합성 검토자 승인 (G3 ④: `med.units` 표시·입력 정책 `#30` 및 `med.ops` 운영자 API `#52`)
- [ ] G3 통과 및 P3b(영상 게이트웨이) 착수 서명
