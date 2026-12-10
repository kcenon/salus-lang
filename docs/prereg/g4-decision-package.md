# G4 관문 v1 출시 규제 준비 패키지 및 전 단계 완료 추적표 (이슈 #27, #28, #71~#73, #32)

2026-12-07 기준 커밋 `75098fd`에서 P5 규제 툴링·M5 말뭉치·v1 출시 증거 패키지 및 G4 관문 통과 판단에 필요한 모든 근거와 외부 검토 양식을 정리한다. 최종 v1 출시 승인은 외부 RA·침투 시험·도메인 검토 완료 후 `kcenon`이 서명한다.

## 1. 안전 매뉴얼·도구 자격 키트(`#71`) 및 CVD·패치·지원 절차(`#72`)

- **안전 매뉴얼 및 도구 자격 키트 구성 (`#71`)**:
  - 신뢰 기반(`core`/런타임) 경계 및 Class A/B 정적 프로파일 규칙(`tools/salus_regulatory.py`, `#65`)
  - `unsafe` 전수 감사 목록 및 근거 검증(`#106`)
  - 요구사항–시험–MIR 결정 커버리지 추적 매트릭스(`#68`)
  - 조정 CLI 사용 사양·과업 점검 결과 및 대표 사용자 형성 평가 미수행("측정하지 않음") 잔여 사용 위험 이관서(`usability/handoff.json`)
- **CVD·패치·결함 통지 및 지원 기간 (`#72`, FD&C Act §524B 대응)**:
  - 공개 정책·접수 창구 안내: [SECURITY.md](../../SECURITY.md) (48시간 초기 확인, 치명·높음 긴급 패치, 일반 분기 패치, v1 최소 3년 보안 지원)
  - SBOM(`sbom.cdx.json`)에 모든 SOUP 구성 요소의 `support_status`와 `eol_date`를 포함(`tools/salus_sbom_provenance.py`, `#67`)
  - 모의 결함 접수·영향 버전 식별·통지·수정판 검증 연습 완료: `python3 -IB tools/cvd_drill.py` (`CVD-DRILL-2026-001`, 계약 시험 `tests/prototype/test_cvd_drill.py`)

## 2. 외부 검토 패키지 및 기록 양식 (`#73`, G4 ①·③·④)

| 외부 검토 항목 | 제출 산출물 (`evidence/`) | 통과 기준 (G4) | 판정 입력란 |
|---|---|---|---|
| 외부 규제 전문가(RA) 검토 (G4 ①) | 안전 매뉴얼, 자격 키트, `evidence-manifest.json`, `sbom.cdx.json` | Class A/B SOUP·도구 근거 차단 사항 0건 | [ ] 통과 / [ ] 보완 |
| 외부 침투 시험 (G4 ③) | `salus build --release` 바이너리, `med.ops` 운영자 경계 API, HL7/DICOM 수신기 | 미해결 치명·높음 취약점 0건 | [ ] 통과 / [ ] 보완 |
| 도메인 검토자 승인 (G4 ④) | A01 인터페이스 엔진·영상 게이트웨이 인수 근거, M5 볼륨 말뭉치(`#28`) | v1 의료 기능 전체 승인 | [ ] 통과 / [ ] 보완 |

## 3. P1a ~ v1 전 단계 완료 근거 추적표 (`#32`)

| 단계 / 관문 | 핵심 이슈 | 완료 근거 문서 / 구현 위치 | 상태 (`75098fd` 기준) |
|---|---|---|---|
| P1a | `#16`, `#100` | `docs/anomalies.md`, `docs/prereg/p1a-exit-evidence.md` | 기술 근거 완료 · `kcenon` 승인 대기 |
| G1 | `#17`, `#36`, `#101` | `docs/prereg/g1-decision-package.md` | 판정 자료 완료 · `kcenon` UTC 마감 및 판정 대기 |
| P1b | `#18`, `#37`, `#38`, `#39`, `#103` | 3-엔진 감독자·`dev::` 경계·P1b 인수 묶음·`Gy`/`Sv`/`HU` 종류 꼬리표 | 구현 및 macOS arm64 검증 완료 |
| P2·G2 | `#13`, `#19`, `#40`~`#43` | ASan 수명 시험·`--release` 하드닝·`release-symbols`·서명·Linux G2 CI | 로컬 완료 · Linux x86-64 CI 실행 대기(`#13`, `#19`) |
| P3·G3 | `#12`, `#20`, `#21`, `#23`, `#30`, `#44`~`#57`, `#104`, `#105` | `p3-entry-freeze.md`, `p3-borrowck2-and-vm.md`, `med.*`·`hl7`/`fhir`·`g3-decision-package.md` | 로컬 완료 · Linux x86-64/Rust CI 실행 대기(`#12`, `#21`) |
| P3b·G3b | `#22`, `#24`~`#26`, `#58`~`#64` | `p3b-entry-freeze.md`, `med_dicom.py`, `gateway_journal.py`, `quarantine_cli.py`, `g3b-decision-package.md` | 로컬 완료 · Linux x86-64 HU CI(`#25`)·외부 검토 대기 |
| P5·G4 | `#27`, `#28`, `#32`, `#65`~`#73`, `#106` | `salus_regulatory.py`, `salus_sbom_provenance.py`, `m5_volume_corpus.py`, `salus_evidence.py`, 본 문서 | 로컬 완료 · 외부 RA/침투/도메인 검토 및 `kcenon` G4 서명 대기 |

## 4. `kcenon` G4 최종 체크리스트

- [ ] G4 ① 외부 RA 검토 차단 사항 0건 확인
- [ ] G4 ② CVD·패치·결함 통지 절차 및 v1 지원 종료일 확정
- [ ] G4 ③ 외부 침투 시험 치명·높음 0건 확인
- [ ] G4 ④ 도메인 검토자 v1 전체 승인
- [ ] G4 ⑤ 봉인 진단(`#69`) 현장 장애 연습 통과
- [ ] G4 ⑥ `salus_evidence.py` 비릴리스 프로필 거부 확인 (완료)
- [ ] G4 ⑦ 장기 로드맵 재평가(Stage 9) 완료 및 v1 출시 서명
