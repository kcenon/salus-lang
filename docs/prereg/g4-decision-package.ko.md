# G4 관문 v1 출시 규제 준비 패키지 및 전 단계 완료 추적표 (이슈 #27, #28, #71~#73, #32)

> **언어**: [English](g4-decision-package.md) | **한국어**

2026-12-18 기준(`M14` 이후 기준선, 2026-12-07 `75098fd` 패키지 갱신)에서 P5 규제 툴링·M5 테스트 세트(corpus)·v1 출시 증거 패키지 및 G4 검증 게이트 통과 판단에 필요한 모든 근거와 외부 검토 양식을 정리한다. 최종 v1 출시 승인은 외부 RA(`#71`)·침투 시험·도메인 검토(`#73`) 완료 후 `kcenon`이 서명한다.

## 1. 안전 매뉴얼·도구 자격 키트(`#71`) 및 CVD·패치·지원 절차(`#72`)

- **안전 매뉴얼 및 도구 자격 키트 구성 (`#71`)**:
  - 안전 매뉴얼: [docs/safety-manual.ko.md](../safety-manual.ko.md) (Class A/B 적용 범위, TCB 경계, 알려진 제한, 잔여 사용 위험 이관, 제품 제조사 책임 및 §6 외부 RA 절차)
  - 실행형 도구 적격성 검증 키트: `python3 -IB tools/qualification_kit.py` (`tests/prototype/test_qualification_kit.py`, 샘플 Class B 제품 대상 `#65`·`#106`·`#68`·`#66`·`#67`·`#27` 일괄 검증, `docs/safety-manual.md`·`spec/soup-inventory.md`·`runtime/adapters/kcenon.lock.json` 해시 결합 및 비릴리스 프로필 거부 확인)
  - 조정 CLI 사용 사양·과업 점검 결과 및 대표 사용자 형성 평가 미수행("측정하지 않음") 잔여 사용 위험 이관서(`usability/reconciliation-cli-handoff.json`, 패키지 내 `usability/handoff.json`)
- **CVD·패치·결함 통지 및 지원 기간 (`#72`, FD&C Act §524B 대응)**:
  - 공개 정책·접수 창구 안내: [SECURITY.ko.md](../../SECURITY.ko.md) (v1.0 GA 인력 확보 시 목표 GA 약정: 48시간 초기 확인, 치명·높음 긴급 패치, 일반 분기 패치, v1 최소 3년 보안 지원; 현재 Pre-Alpha `develop`은 bus factor = 1 최선 노력 지원으로 구속력 있는 SLA 없음)
  - SOUP 목록 및 SBOM 추적성 (`#36`, `#67`): [spec/soup-inventory.ko.md](../../spec/soup-inventory.ko.md)가 내장·C99 시스템·`kcenon.lock.json` 고정 SOUP 구성을 관리하며, SBOM(`sbom.cdx.json`)에 모든 SOUP 구성 요소의 `support_status`와 `eol_date`를 포함합니다(네이티브 `salus sbom --format cyclonedx`, `#67`).
  - 모의 결함 접수·영향 버전 식별·통지·수정판 검증 연습 완료: `python3 -IB tools/cvd_drill.py` (`CVD-DRILL-2026-001`, 계약 시험 `tests/prototype/test_cvd_drill.py`)
- **봉인 진단 현장 장애 모의 연습 (`#69`, G4 ⑤)**:
  - 네이티브 `salus` CLI(`salus seal` / `salus unseal`)와 보관 만료(TTL) 정책을 대상으로 동의 검증, `ops`/`diag` 채널 `[E_PHI]` 차단, Monocypher AEAD 봉인, 변조·잘못된 키 거부, `1..=90`일 만료 차단, 해시 체인 감사 기록을 검증하는 현장 장애 연습을 완료했습니다: `python3 -IB tools/sealed_diag_drill.py` (`G4-SEALED-DRILL-2026-001`, 계약 시험 `tests/prototype/test_cli_seal_diagnostics.py`).

## 2. 외부 검토 패키지 및 기록 양식 (`#73`, G4 ①·③·④)

- **상세 범위·공격 표면·도메인 책임 매트릭스**: [g4-security-medical-review.ko.md](g4-security-medical-review.ko.md) (`PT-01..PT-05` 독립 침투 테스트 범위, `MED-01..MED-07` 임상 도메인 검토 책임 매트릭스, `python3 -IB tools/g4_review_dossier.py` 실패 안전(fail-closed) 근거 생성기)
- **결정 #23 2단계 LLM-대리 게이트 (개인 마일스톤 대 임상·규제 승인)**: 적대적 LLM-대리 감사 및 시정 기록(`review/g4-llm-proxy/{ra-review-71,pentest-73,medical-domain-73}.json`, `independent_human_reviewers: 0`)은 `#71`·`#73` 개인 마일스톤 범위에서 `personal_milestone_ready: true`만 충족하며, 아래 외부 인간 서명 체크박스는 모두 미체크(`clinical_regulatory_ready: false`, `v1_release_ready: false`, `#32` 열림)로 유지합니다.

| 외부 검토 항목 | 제출 산출물 (`evidence/`) | 통과 기준 (G4) | 판정 입력란 |
|---|---|---|---|
| 외부 규제 전문가(RA) 검토 (G4 ①) | 안전 매뉴얼, 적격성 검증 키트(`tools/qualification_kit.py`), `manifest.json`, `sbom.cdx.json` | Class A/B SOUP·도구 근거 차단 사항 0건 | [ ] 통과 / [ ] 보완 |
| 외부 침투 시험 (G4 ③) | [g4-security-medical-review.ko.md](g4-security-medical-review.ko.md) §2 (`PT-01..PT-05`), `salus build --release` 바이너리, `tools/quarantine_cli.py`, `salus audit`/`seal` 경계, HL7/FHIR/DICOM 수신기(비제품 Python `med.ops` 모형은 `#516`/`#531`에서 퇴역) | 미해결 치명·높음 취약점 0건 | [ ] 통과 / [ ] 보완 |
| 도메인 검토자 승인 (G4 ④) | [g4-security-medical-review.ko.md](g4-security-medical-review.ko.md) §3 (`MED-01..MED-07`), A01 인터페이스 엔진·영상 게이트웨이 인수 근거, M5 볼륨 테스트 세트(`#28`) | v1 의료 기능 전체 승인 | [ ] 통과 / [ ] 보완 |

## 3. P1a ~ v1 전 단계 완료 근거 추적표 (`#32`)

| 단계 / 관문 | 핵심 이슈 | 완료 근거 문서 / 구현 위치 | 상태 (2026-12-17 `develop` 기준) |
|---|---|---|---|
| P1a | `#16`(닫힘), `#100`(닫힘) | `docs/anomalies.md`, `docs/prereg/p1a-exit-evidence.md`, `linux-x86-64-g2.yml` (`ANO-001` Linux Clang 포함) | **완료 — `kcenon` P1a 종료 승인 (`2026-12-15`, `develop` @ `fbf59ad`)** |
| G1 | `#17`(닫힘), `#36`(닫힘), `#101`(닫힘) | `docs/prereg/g1-decision-package.ko.md`, `spec/soup-inventory.ko.md`, `tests/m1/test_track_m_reproducibility.py` | **완료 — `kcenon` G1 계속 승인 (`2026-12-17`, `develop` @ `ed3b86b`, 결정 #21)** |
| P1b | `#18`(닫힘), `#37`(닫힘), `#38`(닫힘), `#39`(닫힘), `#103`(닫힘) | 3-엔진 감독자·`dev::` 경계·P1b 인수 묶음·`Gy`/`Sv`/`HU` 종류 꼬리표·`0.39.0` VSIX (`PR #450`, `darwin-arm64`·`linux-x64`) | **완료 — `kcenon` P1b 종료 승인 (`2026-12-17`, `develop` @ `8cb8c74`, 결정 #22)** |
| P2·G2 | `#13`(닫힘), `#19`(닫힘), `#40`~`#43` | `review/g2-coverage/evidence/e6a359b-linux-x86-64/`, `tests/g2/test_g2_evidence_contract.py`, `g2-native-freeze.ko.md` | **완료 — `kcenon` P2 종료·G2 통과 승인 (`2026-12-17`, `develop` @ `8cb8c74`, 결정 #22; Linux x86-64 `16/16`·`24/24`·`398/398`·`ANO-004` 종결)** |
| P3·G3 | `#12`(닫힘), `#21`(닫힘), `#57`(닫힘), `#105`(닫힘), `#20`, `#23`, `#30`, `#44`~`#56`, `#104` | `review/m2-equivalence/evidence/4b3ec05-linux-x86-64/`, `measure_ack.py`, `test_g3_product_fuzz.py`, `g3-security-dependency-review.ko.md`, `p3-entry-freeze.ko.md` | **Linux x86-64 CI 80/80·360/360 ACK·방어 퍼징 완료** (`#12`, `#21`, `#57` 닫힘; `#531`에서 제품 libFuzzer 대상으로 전환) · 가설 B 미측정 사후 경계 기록(`#105` 닫힘) · 사용적합성 승인 대기 |
| P3b·G3b | `#24`(닫힘), `#25`(닫힘), `#60`(닫힘), `#64`(닫힘), `#22`, `#26`, `#58`~`#63` | `review/m1-hu/evidence/5fd1439-linux-x86-64/`, `review/m4-gateway/`, `tools/g3b_reconcile_walkthrough.py`, `test_g3b_product_fuzz.py`, `g3b-security-review.ko.md` | **Linux x86-64 HU 42/42 두 경로·M4 차등 8/8·DICOM 방어 퍼징·G3b ⑨ 과업 점검 완료 (`G3B-WALKTHROUGH-2026-001` · 형성 평가 미측정 · `#531`에서 제품 퍼저로 전환)** (`#24`, `#25`, `#60`, `#64` 닫힘) · 외부 도메인·사용적합성 승인 대기 |
| P5·G4 | `#72`(닫힘), `#71`(`review:llm-proxy-verified`), `#73`(`review:llm-proxy-verified`), `#27`, `#28`, `#32`, `#65`~`#70`, `#106` | `SECURITY.ko.md`, `tools/cvd_drill.py`, `docs/safety-manual.ko.md`, `tools/qualification_kit.py`, 네이티브 `salus evidence`, `review/g4-llm-proxy/`, 본 문서 | **CVD 연습(`#72` 닫힘)·안전 매뉴얼·자격 키트 및 결정 #23 LLM-대리 감사(`#71`/`#73` 개인 마일스톤) 완료** · 독립 외부 임상·규제 최종 승인(`#32`, `clinical_regulatory_ready: false`)은 별도 대기 |

## 4. `kcenon` G4 최종 체크리스트

- [ ] G4 ① 외부 RA 검토 차단 사항 0건 확인 (`docs/safety-manual.md`, `tools/qualification_kit.py`)
- [x] G4 ② CVD·패치·결함 통지 절차 확정 및 모의 결함 연습 완료 (`SECURITY.md`, `tools/cvd_drill.py`, `#72`)
- [ ] G4 ③ 외부 침투 시험 치명·높음 0건 확인 (`#73`)
- [ ] G4 ④ 도메인 검토자 v1 전체 승인 (`#73`)
- [x] G4 ⑤ 봉인 진단(`#69`) 현장 장애 연습 통과 (`tools/sealed_diag_drill.py`, `G4-SEALED-DRILL-2026-001`)
- [x] G4 ⑥ 네이티브 `salus evidence` 비릴리스 프로필 거부 확인 (`tools/qualification_kit.py`)
- [ ] G4 ⑦ 장기 로드맵 재평가(Stage 9) 완료 및 v1 출시 서명
