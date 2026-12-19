# `hospital_gateway` — `stdlib/salus/` Clinical Integration Gateway Example

> **Language**: **English** | [한국어](README.ko.md)

The first official example project built on `stdlib/salus/`, combining a pure 3-engine (AST/MIR/native) clinical gateway core with auto-linked native FFI mTLS 1.3, SQLite WAL idempotency journaling, and tamper-evident audit logging.

## Architecture

1. **Pure 3-Engine Core (`main.sal`, `gw/ingest.sal`, `gw/policy.sal`)**
   - **`gw/ingest.sal`**: Parses inbound HL7 v2 messages with `salus.hl7`, isolates patient identifiers strictly in `Phi<str>`, builds de-identified FHIR R4 `Patient` JSON with `salus.fhir` and `salus.json`, and emits PHI-free `trace::audit` events (`#[req]`, `#[risk_control]`).
   - **`gw/policy.sal`**: Wraps `salus.workflow` state transitions (`Pending -> InFlight -> Delivered`), length-prefixed idempotency keys, and bounded exponential retry backoff with explicit `pre`/`post` contracts.
   - **`main.sal`**: Runs deterministically across AST, MIR, and LLVM native engines and verifies all requirement (`REQ-GW-*`) and risk-control (`RC-GW-*`) IDs via `#[verifies]`.

2. **Native FFI Live Gateway (`gateway_server.sal`, `gateway_client.sal`)**
   - **`gateway_server.sal`**: Demonstrates `salus build` auto-linking against `salus.tls`, `salus.http`, `salus.db`, `salus.audit`, `salus.crypto`, `salus.env`, and `salus.fs`. Supports bounded multi-request `serve <cert> <key> <ca> <db_path> <audit_path> <port_file> [max_requests] [bearer_token] [checkpoint_path] [hmac_key_hex]` (TLS 1.3 mTLS listener, optional Bearer token gate + `401` challenge, `GET /fhir/health`, `POST /fhir/ingest` returning `201` + `Location`/`ETag`, SHA-256 digesting, SQLite WAL `open_wal_raii` -> `journal_append` -> `put` -> `journal_mark_done`, pipe-free and PHI-free `audit::open_raii`, optional HMAC-SHA256 `audit::write_checkpoint`), `recover` (with `dbh.get_checked` and optional checkpoint verification), and `recover-pending` (unknown-key WAL crash recovery via `dbh.journal_list_pending()`).
   - **`gateway_client.sal`**: Verifies fail-closed rejection of an untrusted CA (`tls-rejected`, skippable with `"-"`), optional `GET /fhir/health` probe (`"@health"`), and mTLS 1.3 `POST /fhir/ingest` (with optional `Authorization: Bearer` header via `http::https_request_ex`) returning HTTP `201`, response headers (`Location`, `ETag`), and the FHIR JSON SHA-256 digest.

## Verification

```sh
compiler/prototype/build/salus run examples/hospital_gateway/main.sal
compiler/prototype/build/salus verify examples/hospital_gateway/hospital_gateway.salproj
compiler/prototype/build/salus build -o /tmp/gw_srv examples/hospital_gateway/gateway_server.sal
compiler/prototype/build/salus build -o /tmp/gw_cli examples/hospital_gateway/gateway_client.sal
```
