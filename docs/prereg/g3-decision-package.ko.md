# G3 관문 판정 자료 모음: 의료 MVP·A01 인수·보안·장애 연습 (이슈 #50, #51, #12, #21, #56, #57)

> **언어**: [English](g3-decision-package.md) | **한국어**

2026-12-07 기준 커밋 `75098fd`에서 P3 구현 및 G3 관문 통과 판단에 필요한 근거를 정리한다. 최종 G3 판정은 `kcenon` 및 사용적합성 검토자 승인 후 확정한다.

## 1. P3·G3 구성 요소 검증 현황

| 영역 / 이슈 | 산출물 | 로컬 검증 (macOS arm64) | Linux x86-64 / Rust 보완 |
|---|---|---|---|
| `salus.hl7` (`#50`) | `stdlib/salus/{framing,hl7}.sal`, `tests/prototype/test_stdlib_medical_modules.py` | MLLP 프레이밍·ADT 파싱·원/강화 ACK(`AA`/`CA`/`AR`/`CE`/`CR`) 통과 | CI 포함 (`#531`: [model-sim-retirement.md](../verification/model-sim-retirement.md)) |
| `salus.fhir` (`#51`) | `stdlib/salus/fhir.sal`, `tests/prototype/test_stdlib_medical_modules.py` | `modifierExtension` 거부(`CL-22`)·응답 유실 재조회 복구 통과 | CI 포함 (`tests/m2/test_network.py`) |
| A01 장애 연습·시연 제한 (`#56`) | `tests/m2/test_restart.py`, 네이티브 `salus provenance`·`salus evidence`(`#42`) | 응답 유실 복구·비릴리스 프로필 차단 통과 | `tests/m2/test_restart.py` CI 실행 |
| 위협 모델·SOUP·API 방어 (`#57`) | `stdlib/salus/{tls,http,audit}.sal`, `tests/prototype/test_rt_tls_http_abi.py`, `tests/prototype/test_rt_observability_abi.py`, `tests/prototype/test_g3_product_fuzz.py`, `tools/product_fuzz_evidence.py`, [g3-security-dependency-review.ko.md](g3-security-dependency-review.ko.md) | TLS 1.3/1.2·mTLS·타임아웃·감사 `[E_PHI]` 차단 및 해시 체인·평문 PHI 정책·제품 C99/Salus libFuzzer 드라이버 통과 (참조 모델은 `#516`/`#531`에서 제거됨) | CI 포함 (`g3-defensive-fuzz.json` 아티팩트 + SOUP/TLS 버전 기록) |
| `ANO-003` 250 ms ACK (`#12`) | `review/m2-equivalence/measure_ack.py`, `.github/workflows/linux-x86-64-g3.yml` | 파이프라인 단위·연동 시험 통과 (`tests/m2/test_ack_measure_summary.py`) | **Linux x86-64 CI 완료** (run `48524009900`: 80/80 완료, ACK 360건 중 초과 `0`건, 네이티브 최대 `7.645 ms`·`6.791 ms`, [ack-summary.json](../../review/m2-equivalence/evidence/4b3ec05-linux-x86-64/ack-summary.json)) |
| M2 Rust vs Salus A01 대조 (`#21`) | `.github/workflows/linux-x86-64-g3.yml`, `tests/m2/test_g3_evidence_contract.py` | 로컬 계약 시험 통과 | **Linux x86-64 CI 완료** (run `48524009900`: `training-admission`·`retry-and-rejection` 4엔진 `equivalent`, `tests/m2/` 및 4개 종료 지점 재시작 회귀 전수 통과) |

## 2. `kcenon` G3 관문 최종 체크리스트

- [x] `.github/workflows/linux-x86-64-g3.yml` 실행 결과 확보 (`ANO-003` 250 ms 360건 0건 초과 및 `#21` Rust vs Salus A01 일치·재시작 회귀 확인, run `48524009900`)
- [ ] 가설 B(작성 인·시 ≤ 120%, 리뷰 결함 ≤ 100%) 실측 집계 완료 (`#105`) — *(미측정 — 2026-12-17 [p3-entry-freeze.ko.md](p3-entry-freeze.ko.md)에 사후 경계 기록 후 `#105` 미측정(사후 경계로 판정 유보) 종결)*
- [ ] 외부 사용적합성 검토자 승인 (G3 ④: `med.units` 표시·입력 정책 `#30` 및 `med.ops` 운영자 API `#52`)
- [ ] G3 통과 및 P3b(영상 게이트웨이) 착수 서명
