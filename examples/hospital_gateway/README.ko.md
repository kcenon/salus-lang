# `hospital_gateway` — `stdlib/salus/` 통합 병원 게이트웨이 예제

> **언어**: [English](README.md) | **한국어**

`stdlib/salus/` 표준 라이브러리를 사용하는 첫 공식 예제 프로젝트로, 힙 고정 `Secret<str>` 키·정규화 `PatientId`·기본 `Phi<str>` 격리를 적용한 MIR·LLVM 결정론적 임상 게이트웨이 코어와 자동 링크 네이티브 FFI mTLS 1.3·SQLite WAL 멱등 저널·해시 체인 감사 로그를 함께 시연합니다.

## 구성 계층

1. **결정론적 코어 계층 (`main.sal`, `gw/ingest.sal`, `gw/policy.sal`)**
   - **`gw/ingest.sal`**: `salus.hl7`로 인바운드 HL7 v2 메시지를 파싱하고 환자 식별자를 `PatientId`, 마스킹 인적사항을 `Phi<str>`(`hl7::mask_phi_identifier`)에 격리해 `.reveal()` 없이 처리하며, `Secret<str>` 키로 `salus.fhir::deidentify_patient`(`salus-pid-v1:` 도메인 분리 HMAC-SHA256, `>= 16`바이트 키 필수) 기반 비식별 FHIR R4 `Patient` JSON을 생성하고 PHI 없는 `trace::audit` 이벤트를 기록합니다(`#[req]`, `#[risk_control]`).
   - **`gw/policy.sal`**: `salus.workflow` 상태 전이(`Pending -> InFlight -> Delivered`), 길이 접두사 기반 멱등 키, 상한이 있는 지수 백오프를 `pre`/`post` 계약으로 검증합니다.
   - **`main.sal`**: MIR VM과 LLVM 네이티브 엔진(`// engines: mir, native`)에서 결정론적 요약을 출력하고 `fhir::parse_observation`(`Code<Loinc>` + 타입 UCUM `ClinicalQuantity`) 및 `#[verifies]` 단위 테스트로 모든 요구사항(`REQ-GW-*`)과 위험 통제(`RC-GW-*`) ID를 검증합니다.

2. **네이티브 FFI 라이브 게이트웨이 (`gateway_server.sal`, `gateway_client.sal`)**
   - **`gateway_server.sal`**: `salus build`가 `salus.tls`, `salus.http`, `salus.db`, `salus.audit`, `salus.crypto`, `salus.env`, `salus.fs`의 네이티브 shim을 자동 링크하는 구성을 시연합니다. 비밀 키와 토큰은 CLI 인수가 아닌 환경 변수 또는 `*_FILE` 시크릿 파일에서 힙 고정 `Secret<str>`로 직접 로드합니다(`SALUS_GW_MRN_KEY[_FILE]`, `SALUS_GW_BEARER_TOKEN[_FILE]`, `SALUS_GW_HMAC_KEY[_FILE]`). 유한 다중 요청 `serve <cert> <key> <ca> <db_path> <audit_path> <port_file> [max_requests] [checkpoint_path]`(TLS 1.3 mTLS 리스너, `crypto::constant_time_eq_secret` 기반 Bearer 토큰 상수 시간 인증 및 `401` 거부, `GET /fhir/health`, `POST /fhir/ingest` `201` + `Location`/`ETag` 응답, SHA-256 해시 산출, DB 우선 아웃박스 순서: Tx1 SQLite WAL `open_wal_raii` -> `journal_append` -> `put` -> `commit`, 파이프·PHI 없는 `audit::open_raii` 기록, Tx2 `journal_mark_done` -> `commit`, 선택적 HMAC-SHA256 `audit::write_checkpoint_secret` / `audit::verify_with_checkpoint_secret`), `recover <db_path> <audit_path> <idem_key> [checkpoint_path]`, `recover-pending <db_path> <audit_path> [checkpoint_path]`를 지원합니다.
   - **`gateway_client.sal`**: 인수 `<port> <ca> <bad_ca|-> <client_cert> <client_key> <hl7_payload|@health> [--ext]` 및 `SALUS_GW_BEARER_TOKEN_FILE` / `SALUS_GW_BEARER_TOKEN` 환경 변수를 사용해 신뢰하지 않는 CA에 대한 fail-closed 차단(`tls-rejected`, `"-"`로 생략 가능), 선택적 `GET /fhir/health` 검사(`"@health"`), `http::https_request_ex`를 사용한 선택적 Bearer 인증 mTLS 1.3 `POST /fhir/ingest` 요청(HTTP `201`, `Location`/`ETag` 헤더, FHIR JSON SHA-256 해시 수신)을 검증합니다.

## 실행 및 검증

```sh
compiler/prototype/build/salus run examples/hospital_gateway/main.sal
compiler/prototype/build/salus verify examples/hospital_gateway/hospital_gateway.salproj
compiler/prototype/build/salus build -o /tmp/gw_srv examples/hospital_gateway/gateway_server.sal
compiler/prototype/build/salus build -o /tmp/gw_cli examples/hospital_gateway/gateway_client.sal
```
