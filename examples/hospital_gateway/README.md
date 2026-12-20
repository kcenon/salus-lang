# `hospital_gateway` — `stdlib/salus/` Clinical Integration Gateway Example

> **Language**: **English** | [한국어](README.ko.md)

The first official example project built on `stdlib/salus/`, combining a pure 3-engine (AST/MIR/native) clinical gateway core with auto-linked native FFI mTLS 1.3, SQLite WAL idempotency journaling, and tamper-evident audit logging.

## Architecture

1. **Pure 3-Engine Core (`main.sal`, `gw/ingest.sal`, `gw/policy.sal`)**
   - **`gw/ingest.sal`**: Parses inbound HL7 v2 messages with `salus.hl7`, isolates patient identifiers strictly in `Phi<str>`, pseudonymizes MRNs with keyed `salus.crypto::hmac_sha256_hex` (`>= 16`-byte key required), builds de-identified FHIR R4 `Patient` JSON with `salus.fhir` and `salus.json`, and emits PHI-free `trace::audit` events (`#[req]`, `#[risk_control]`).
   - **`gw/policy.sal`**: Wraps `salus.workflow` state transitions (`Pending -> InFlight -> Delivered`), length-prefixed idempotency keys, and bounded exponential retry backoff with explicit `pre`/`post` contracts.
   - **`main.sal`**: Runs deterministically across AST, MIR, and LLVM native engines and verifies all requirement (`REQ-GW-*`) and risk-control (`RC-GW-*`) IDs via `#[verifies]`.

2. **Native FFI Live Gateway (`gateway_server.sal`, `gateway_client.sal`)**
   - **`gateway_server.sal`**: Demonstrates `salus build` auto-linking against `salus.tls`, `salus.http`, `salus.db`, `salus.audit`, `salus.crypto`, `salus.env`, and `salus.fs`. Loads secrets strictly from environment variables or `*_FILE` secret files (never CLI `argv`: `SALUS_GW_MRN_KEY[_FILE]`, `SALUS_GW_BEARER_TOKEN[_FILE]`, `SALUS_GW_HMAC_KEY[_FILE]`). Supports bounded multi-request `serve <cert> <key> <ca> <db_path> <audit_path> <port_file> [max_requests] [checkpoint_path]` (TLS 1.3 mTLS listener, constant-time `crypto::constant_time_eq` Bearer token gate + `401` challenge, `GET /fhir/health`, `POST /fhir/ingest` returning `201` + `Location`/`ETag`, SHA-256 digesting, DB-first outbox ordering: Tx1 SQLite WAL `open_wal_raii` -> `journal_append` -> `put` -> `commit`, pipe-free and PHI-free `audit::open_raii` append, Tx2 `journal_mark_done` -> `commit`, optional HMAC-SHA256 `audit::write_checkpoint`), `recover <db_path> <audit_path> <idem_key> [checkpoint_path]`, and `recover-pending <db_path> <audit_path> [checkpoint_path]`.
   - **`gateway_client.sal`**: Usage `<port> <ca> <bad_ca|-> <client_cert> <client_key> <hl7_payload|@health> [--ext]` with Bearer token read from `SALUS_GW_BEARER_TOKEN_FILE` / `SALUS_GW_BEARER_TOKEN`. Verifies fail-closed rejection of an untrusted CA (`tls-rejected`, skippable with `"-"`), optional `GET /fhir/health` probe (`"@health"`), and mTLS 1.3 `POST /fhir/ingest` returning HTTP `201`, response headers (`Location`, `ETag`), and the FHIR JSON SHA-256 digest.

## Verification

```sh
compiler/prototype/build/salus run examples/hospital_gateway/main.sal
compiler/prototype/build/salus verify examples/hospital_gateway/hospital_gateway.salproj
compiler/prototype/build/salus build -o /tmp/gw_srv examples/hospital_gateway/gateway_server.sal
compiler/prototype/build/salus build -o /tmp/gw_cli examples/hospital_gateway/gateway_client.sal
```
