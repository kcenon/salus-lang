# `hospital_gateway` — `stdlib/salus/` 통합 병원 게이트웨이 예제

> **언어**: [English](README.md) | **한국어**

`stdlib/salus/` 표준 라이브러리를 사용하는 첫 공식 예제 프로젝트로, 순수 3개 실행 엔진(AST·MIR·LLVM 네이티브) 임상 게이트웨이 코어와 자동 링크 네이티브 FFI mTLS 1.3·SQLite WAL 멱등 저널·해시 체인 감사 로그를 함께 시연합니다.

## 구성 계층

1. **순수 3개 실행 엔진 계층 (`main.sal`, `gw/ingest.sal`, `gw/policy.sal`)**
   - **`gw/ingest.sal`**: `salus.hl7`로 인바운드 HL7 v2 메시지를 파싱하고 환자 식별자를 PHI 보호 값(`Phi<str>`)에 격리한 뒤 `salus.fhir`와 `salus.json`으로 비식별 FHIR R4 `Patient` JSON을 생성하며, PHI 없는 `trace::audit` 이벤트를 기록합니다(`#[req]`, `#[risk_control]`).
   - **`gw/policy.sal`**: `salus.workflow` 상태 전이(`Pending -> InFlight -> Delivered`), 길이 접두사 기반 멱등 키, 상한이 있는 지수 백오프를 `pre`/`post` 계약으로 검증합니다.
   - **`main.sal`**: AST·MIR·LLVM 네이티브 3개 실행 엔진에서 결정론적 요약을 출력하고 `#[verifies]` 단위 테스트로 모든 요구사항(`REQ-GW-*`)과 위험 통제(`RC-GW-*`) ID를 검증합니다.

2. **네이티브 FFI 라이브 게이트웨이 (`gateway_server.sal`, `gateway_client.sal`)**
   - **`gateway_server.sal`**: `salus build`가 `salus.tls`, `salus.http`, `salus.db`, `salus.audit`, `salus.crypto`, `salus.env`, `salus.fs`의 네이티브 shim을 자동 링크하는 구성을 시연합니다. `serve` 모드(TLS 1.3 mTLS 리스너, `POST /fhir/ingest`, SHA-256 해시 산출, SQLite WAL `open_wal_raii` -> `journal_append` -> `put` -> `journal_mark_done`, 파이프·PHI 없는 `audit::open_raii`)와 `recover` 모드(재시작 저널 복구 및 `audit::verify_chain` 변조 탐지)를 지원합니다.
   - **`gateway_client.sal`**: 신뢰하지 않는 CA에 대한 fail-closed 차단(`tls-rejected`)과 정상 mTLS 1.3 `POST /fhir/ingest` 요청(HTTP `201` 및 FHIR JSON SHA-256 해시 수신)을 검증합니다.

## 실행 및 검증

```sh
compiler/prototype/build/salus run examples/hospital_gateway/main.sal
compiler/prototype/build/salus verify examples/hospital_gateway/hospital_gateway.salproj
compiler/prototype/build/salus build -o /tmp/gw_srv examples/hospital_gateway/gateway_server.sal
compiler/prototype/build/salus build -o /tmp/gw_cli examples/hospital_gateway/gateway_client.sal
```
