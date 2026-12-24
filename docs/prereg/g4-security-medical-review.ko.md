# G4 독립 보안 침투 테스트 범위 및 의료 도메인 검토 책임 매트릭스 (이슈 #73)

> **언어**: [English](g4-security-medical-review.md) | **한국어**

## 1. 동결된 평가 기준선 및 `#71` 선행 의존성

- **이슈 및 검증 게이트 범위**: Track L / **G4 ③·④ 기준**(`#73`, 선행 **G4 ① 기준** `#71` 및 출시 증거 패키지 `#27` 기반, 상위 v1 추적 이슈 `#32` 차단 해제 전제 조건).
- **제출 전 기준선**: `#71` 보강 반영 후 `develop` 기준선(`tools/qualification_kit.py` 버전 결합 Class A/B 적격성 검증 키트, `docs/safety-manual.ko.md` §6, `spec/soup-inventory.ko.md`, `main` 고정 `runtime/adapters/kcenon.lock.json`) 및 `M14`(`examples/hospital_gateway/`).
- **외부 평가 상태**: **대기 중**(`external_ra_review: pending`, `external_pentest: pending`, `medical_domain_review: pending`). 프로토타입 자동화 훈련·검증은 통과했으며 **결정 #23**([08-roadmap.ko.md](../08-roadmap.ko.md#815-결정-기록))의 개인 프로젝트 LLM-대리 감사 기록(`review/g4-llm-proxy/{ra-review-71,pentest-73,medical-domain-73}.json`, `independent_human_reviewers: 0`)은 `personal_milestone_ready: true`만 충족합니다. 독립 외부 검토자의 서명 판정이 기록되기 전까지 Salus는 임상 승인 또는 침투 테스트 완료로 간주하지 않습니다(`clinical_regulatory_ready: false`, `v1_release_ready: false`).
- **참조 문서**: [G4 결정 패키지](g4-decision-package.ko.md) · [안전 매뉴얼](../safety-manual.ko.md) · [SOUP 목록](../../spec/soup-inventory.ko.md) · [SECURITY.md](../../SECURITY.md)

---

## 2. 독립 침투 테스트 범위 및 공격 표면 명세 (G4 ③, `#73`)

독립 보안 평가는 `x86_64-unknown-linux-gnu` 환경에서 컴파일된 릴리스 툴체인, 운영자 경계 API, 의료 프로토콜 수신기, 암호화 진단 및 공급망 무결성을 대상으로 수행합니다.

### 2.1 평가 대상 공격 표면 (In-Scope)

| ID | 공격 표면 | 대상 구성 요소 및 진입 경로 | 검증 대상 보안 속성 | 기준 증거 |
|---|---|---|---|---|
| `PT-01` | 릴리스 바이너리 및 출처 증명 | `salus build --release` 바이너리(`standalone` C99 및 `--backend kcenon`), `salus verify-binary`, `salus provenance` | 비릴리스 프로필 거부(`E_EVIDENCE_PROFILE`), 컴파일 강화 플래그, 디버그 계측 제거, 바이트 단위 호스트 재현 검증, GitHub OIDC/Sigstore 증명 및 SHA-256 출처 결합 | [qualification_kit.py](../../tools/qualification_kit.py) |
| `PT-02` | 운영자 경계 및 격리 도구 | `tools/quarantine_cli.py`, `salus audit`/`seal`, 게이트웨이 격리·롤백 규칙, 감사 장애 보류(`CL-28`) (비제품 Python `med.ops` 모형은 `#516`/`#531`에서 퇴역: [model-sim-retirement.ko.md](../verification/model-sim-retirement.ko.md)) | 위조 역할 거부(`E_OPS_FORGED`), 만료·미인증 거부(`E_OPS_EXPIRED`, `E_OPS_AUTH`), 단조 버전 역행 차단(`E_MATCH_*`), 감사 장애 시 실패 안전 보류 | [g3-security-dependency-review.ko.md](g3-security-dependency-review.ko.md) · [g3b-security-review.ko.md](g3b-security-review.ko.md) |
| `PT-03` | 임상 네트워크 수신기 및 파서 | HL7 v2 / MLLP(`examples/mllp_bridge/`), FHIR R4 HTTPS/mTLS 게이트웨이(`examples/hospital_gateway/`, `stdlib/salus/tls_http_shim.c`), DICOM UL·DIMSE·Part 10 비식별화·StgCmt(`examples/dicom/`, `examples/dicom_deid/`, `examples/dicom_stgcmt/`) | MLLP 프레이밍 request smuggling·초대형 프레임 드레인, 비신뢰 mTLS CA 거부, TLS 1.2 미만 차단, 중첩 `modifierExtension` 거부, PS3.15 허용 목록 비식별화 및 내장 PHI 차단, 경로 탈출·UID 충돌 거부 | [hospital_gateway](../../examples/hospital_gateway/README.ko.md) · [g3b-security-review.ko.md](g3b-security-review.ko.md) |
| `PT-04` | 봉인 진단 및 PHI 경계 | `salus seal` / `salus unseal`(Monocypher XChaCha20-Poly1305 AEAD), 동의 제어(`--consent`), TTL(`1..=90d`), `[E_PHI]` 로그·운영 채널 격리, 해시 체인 감사 로그 | 미동의 캡처 차단, `ops`/`diag` 채널 `[E_PHI]` 유출 거부, AEAD 변조·오류 키 거부, TTL 만료 차단, SHA-256 해시 체인 변조 격리 | `tools/sealed_diag_drill.py` · `tests/prototype/test_cli_seal_diagnostics.py` |
| `PT-05` | 공급망 및 패키지 무결성 | `salus pkg`(`salus.lock` 트리 해시), 로더 심볼릭 링크 거부, CycloneDX 1.5 SBOM(`salus sbom`), `runtime/adapters/kcenon.lock.json` | 트리 해시 변조 거부, 패키지·모듈 로더 심볼릭 링크 탈출 차단, 고정 SOUP 해시 및 EOL 메타데이터 추적 | [soup-inventory.ko.md](../../spec/soup-inventory.ko.md) · [kcenon.lock.json](../../runtime/adapters/kcenon.lock.json) |

### 2.2 평가 제외 범위 (Out-of-Scope)

`#71`([안전 매뉴얼](../safety-manual.ko.md) §1)과 동일하게 v1 G4 침투 테스트는 IEC 62304 Class C / 동적 할당 없는 임베디드 펌웨어(`#84`, `#86`), `wasm32` 웹 뷰어(`#81`), 3D GPU/WebGPU 렌더링(`#80`), 네이티브 GUI 프레임워크(`#79` 계획 없음), `spec/soup-inventory.ko.md` 범위 밖 외부 병원 미들웨어를 제외합니다.

### 2.3 차단 기준 및 수정·재검증 절차

- **차단 기준**: **미해결 치명(Critical) 또는 높음(High) 취약점 0건**을 충족해야 G4 ③ 기준(`#73`)을 통과합니다(CVSS v3.1 기본 점수 `>= 7.0` 또는 PHI 무단 유출, 비인가 운영자 조작, 안전 등급 우회, 무음 임상 데이터 손상 가능 결함 포함).
- **수정 및 재검증 워크플로**: 모든 치명·높음 발견사항은 (1) 검토된 PR을 통한 `develop` 수정 병합, (2) `tools/verify.py` 회귀·퍼징 테스트 추가, (3) 수정 커밋 기준 `tools/g4_review_dossier.py` 재실행 및 해시 갱신, (4) 아래 기록표의 외부 평가자 재검증 서명을 거쳐야 합니다.

### 2.4 독립 침투 테스트 발견사항 및 재검증 기록표 (`G4 ③`)

- **평가 대상 릴리스 태그 / 커밋**: `독립 평가 대기 중`
- **외부 평가자 / 수행 기관**: `배정 대기 중`
- **침투 테스트 종합 판정**: `[ ] 통과 (미해결 치명·높음 0건) / [ ] 보완 필요`

| 발견사항 ID | 공격 표면 (`PT-01..05`) | 심각도 (CVSS v3.1) | 영향 산출물 / SHA-256 | 수정 PR 및 회귀 테스트 | 평가자 재검증 |
|---|---|---|---|---|---|
| `_기록 없음_` | — | — | — | — | `[ ] 검증 완료 / [ ] 미해결` |

---

## 3. 기능별 의료 도메인 검토 책임 매트릭스 (G4 ④, G3 ④, G3b ①)

v1 범위의 모든 임상 기능은 합성 테스트 산출물과 잔여 위험 문서를 근거로 지정 도메인 전문가의 검토를 받아야 합니다.

| 기능 ID | 임상 기능 및 보장 항목 | 지정 검토자 역할 | 검증 근거 및 재현 범위 | 잔여 위험·경계 중점 검토 | 도메인 판정 |
|---|---|---|---|---|---|
| `MED-01` | UCUM 용량·단위 산술 및 nominal 타입 범위 (`CL-03`, `CL-12`, `Gy`/`Sv`/`Bq`/`Hz`/`HU`) | 임상 약사 / 환자안전 담당자 | `398/398` 단위 오라클 일치(AST·MIR·네이티브); `tests/prototype/test_semantic_units.py` | 명시적 단위 변환, 모호 약어(`cc`) 금지, 수치 오버플로·유한성 검증 | `[ ] 승인 / [ ] 조건부 승인 / [ ] 보완` |
| `MED-02` | `Phi<T>` 오염 전파 및 운영·감사 채널 격리 (`CL-04`, `CL-10`, `[E_PHI]`) | 의료 개인정보 및 정보보안 책임자 | `tests/prototype/test_phi_generic.py`, `salus seal` `[E_PHI]` 훈련 | 컴파일 단계 `Phi<T>` reveal 감사 추적, 운영·계측 로그와 PHI 감사 로그 분리 | `[ ] 승인 / [ ] 조건부 승인 / [ ] 보완` |
| `MED-03` | HL7 v2 / MLLP A01 입원, Original/Enhanced ACK 및 지연 제한 (`#12`, `#21`, `#50`) | 보건의료정보학 / HL7 연동 전문가 | `80/80` A01 시험 및 `360/360` ACK `<= 250 ms`; `examples/mllp_bridge/` 프레이밍·request smuggling E2E | 비정상·절단 프레임 거부(`MSA\|AE`), 환자 매칭 롤백 규칙, 멱등 저널 커밋 | `[ ] 승인 / [ ] 조건부 승인 / [ ] 보완` |
| `MED-04` | FHIR R4 클라이언트, `modifierExtension` 거부 및 `hospital_gateway` (`#51`, `M14`) | 임상 상호운용성 / FHIR 아키텍트 | `tests/prototype/test_stdlib_medical_modules.py`, `tests/m2/test_restart.py`, `examples/hospital_gateway/` mTLS/WAL E2E | 미등록 `modifierExtension` 재귀 거부, 응답 유실 시 GET 재조회 복구, mTLS CA 검증 | `[ ] 승인 / [ ] 조건부 승인 / [ ] 보완` |
| `MED-05` | DICOM C-ECHO/C-STORE SCP, 격리 조정(reconciliation) CLI 및 IEC 62366 인계 (`#24`, `#26`, `#59`) | 의공학 엔지니어 / IEC 62366 사용적합성 책임자 | `G3B-WALKTHROUGH-2026-001`, DCMTK `3.6.9`·`pynetdicom` 상호운용, [g3b-decision-package.ko.md](g3b-decision-package.ko.md) | 잔여 사용 오류 이관(`usability/handoff.json` 내 `formative_usability: "not measured"`), `0o600` 원자적 저장, 감사 장애 보류 | `[ ] 승인 / [ ] 조건부 승인 / [ ] 보완` |
| `MED-06` | 고전 CT HU 이중 경로 변환 및 M5 볼륨 재구성 테스트 세트(corpus) (`#25`, `#28`) | 영상의학과 전문의 / 의학물리학자 | `42/42` Linux x86-64 이중 경로 HU 오라클(`review/m1-hu/`), `tests/prototype/test_m5_and_evidence.py` | 잘못된 slope·intercept·픽셀 인코딩 시 부분 HU 출력 차단 및 합성 M5 기하 경계 | `[ ] 승인 / [ ] 조건부 승인 / [ ] 보완` |
| `MED-07` | Class A/B 안전 등급 프로파일, 봉인 진단 및 CVD·SOUP 수명주기 (`#65`, `#69`, `#72`) | 인허가(RA) 전문가 / 임상 위험 관리자 | `tools/qualification_kit.py`, `tools/cvd_drill.py`(`CVD-DRILL-2026-001`), `tools/sealed_diag_drill.py`(`G4-SEALED-DRILL-2026-001`) | 제조사 책임 분담([안전 매뉴얼](../safety-manual.ko.md)), 동의·TTL `1..=90d` 강제, 90일/72시간 SOUP 관리 | `[ ] 승인 / [ ] 조건부 승인 / [ ] 보완` |

---

## 4. 제출 전 통합 근거 패키지 자동 검증 (`tools/g4_review_dossier.py`)

컴파일된 프로토타입 툴체인에서 아래 명령을 실행하면 `#71` 및 `#73` 선행 요건을 단일 실패 안전(fail-closed) JSON 기록으로 결합해 검증할 수 있습니다:

```sh
make -C compiler/prototype all
python3 -IB tools/g4_review_dossier.py
python3 -IB tests/prototype/test_g4_review_dossier.py -v
```

- 모든 로컬 모의 훈련, `kcenon.lock.json` `main` 고정 무결성 및 문서 해시 검증이 통과하면 `technical_prerequisites_status`가 `"pass"`로 보고됩니다.
- **결정 #23**에 따라 세 건의 LLM-대리 검토 기록(`review/g4-llm-proxy/{ra-review-71,pentest-73,medical-domain-73}.json`, `independent_human_reviewers: 0`)까지 함께 검증되면 `personal_milestone_ready`만 `true`로 평가됩니다.
- 반면 세 독립 인력 기반 외부 검토 게이트(`external_ra_review`, `external_pentest`, 7개 기능 도메인 `MED-01..MED-07` 전체 `medical_domain_review`)가 실제 외부 승인을 기록하기 전까지 `clinical_regulatory_ready`와 `v1_release_ready`는 **항상 `false`**로 평가됩니다.
