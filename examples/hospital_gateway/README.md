# `hospital_gateway` — `stdlib/salus/` Clinical Integration Gateway Example

> **Language**: **English** | [한국어](README.ko.md)

The first official example project built on `stdlib/salus/`, combining a deterministic MIR/LLVM clinical gateway core using pinned `Secret<str>` keys, normalized `PatientId`, and default `Phi<str>` protection with auto-linked native FFI mTLS 1.3, SQLite WAL idempotency journaling, and tamper-evident audit logging.

## Architecture

1. **Deterministic Core (`main.sal`, `gw/ingest.sal`, `gw/policy.sal`)**
   - **`gw/ingest.sal`**: Parses inbound HL7 v2 messages with `salus.hl7`, keeps patient identifiers strictly in `PatientId` and masked demographics in `Phi<str>` (`hl7::mask_phi_identifier`) without calling `.reveal()`, pseudonymizes MRNs with pinned `Secret<str>` via `salus.fhir::deidentify_patient` (`salus-pid-v1:` domain-separated HMAC-SHA256, `>= 16`-byte key required), builds de-identified FHIR R4 `Patient` JSON with `salus.fhir` and `salus.json`, and emits PHI-free `trace::audit` events (`#[req]`, `#[risk_control]`).
   - **`gw/policy.sal`**: Wraps `salus.workflow` state transitions (`Pending -> InFlight -> Delivered`), length-prefixed idempotency keys, and bounded exponential retry backoff with explicit `pre`/`post` contracts.
   - **`main.sal`**: Runs deterministically across MIR VM and LLVM native engines (`// engines: mir, native`), validates `fhir::parse_observation` (`Code<Loinc>` + typed UCUM `ClinicalQuantity`), and verifies all requirement (`REQ-GW-*`) and risk-control (`RC-GW-*`) IDs via `#[verifies]`.

2. **Native FFI Live Gateway (`gateway_server.sal`, `gateway_client.sal`)**
   - **`gateway_server.sal`**: Demonstrates `salus build` auto-linking against `salus.tls`, `salus.http`, `salus.db`, `salus.audit`, `salus.crypto`, `salus.env`, and `salus.fs`. Loads secrets strictly from environment variables or `*_FILE` secret files directly into pinned `Secret<str>` handles (never CLI `argv`: `SALUS_GW_MRN_KEY[_FILE]`, `SALUS_GW_BEARER_TOKEN[_FILE]`, `SALUS_GW_HMAC_KEY[_FILE]`). Supports bounded multi-request `serve <cert> <key> <ca> <db_path> <audit_path> <port_file> [max_requests] [checkpoint_path]` (TLS 1.3 mTLS listener, constant-time `crypto::constant_time_eq_secret` Bearer token gate + `401` challenge, `GET /fhir/health`, `POST /fhir/ingest` returning `201` + `Location`/`ETag`, SHA-256 digesting, DB-first outbox ordering: Tx1 SQLite WAL `open_wal_raii` -> `journal_append` -> `put` -> `commit`, pipe-free and PHI-free `audit::open_raii` append, Tx2 `journal_mark_done` -> `commit`, optional HMAC-SHA256 `audit::write_checkpoint_secret` / `audit::verify_with_checkpoint_secret`), `recover <db_path> <audit_path> <idem_key> [checkpoint_path]`, and `recover-pending <db_path> <audit_path> [checkpoint_path]`.
   - **`gateway_client.sal`**: Usage `<port> <ca> <bad_ca|-> <client_cert> <client_key> <hl7_payload|@health> [--ext]` with Bearer token read from `SALUS_GW_BEARER_TOKEN_FILE` / `SALUS_GW_BEARER_TOKEN`. Verifies fail-closed rejection of an untrusted CA (`tls-rejected`, skippable with `"-"`), optional `GET /fhir/health` probe (`"@health"`), and mTLS 1.3 `POST /fhir/ingest` returning HTTP `201`, response headers (`Location`, `ETag`), and the FHIR JSON SHA-256 digest.

## Verification

```sh
compiler/prototype/build/salus run examples/hospital_gateway/main.sal
compiler/prototype/build/salus verify examples/hospital_gateway/hospital_gateway.salproj
compiler/prototype/build/salus build -o /tmp/gw_srv examples/hospital_gateway/gateway_server.sal
compiler/prototype/build/salus build -o /tmp/gw_cli examples/hospital_gateway/gateway_client.sal
```

## Reproduce a candidate from two clean checkouts

Use the same commit on each machine. Install Git, a C++20 compiler, Clang, GNU Make, Python 3, and the OpenSSL and SQLite development headers. Work from the repository root with synthetic data only.

1. The user builds the CLI, runs the release installer in a temporary prefix, and saves the result. The script runs a copy of this example outside the checkout with a fresh cache.
2. The maintainer builds independently, receives the user's JSON, and compares the commit, version, requirement coverage, cases, and engines. The maintainer also runs the imaging recovery tests. Keep each original report alongside the operator's own observations.

```sh
# User
make -C compiler/prototype -j2 all
python3 -IB tools/reproduce_gateway.py --role user > /tmp/gateway-user.json

# Maintainer, with the user's report at the indicated path
make -C compiler/prototype -j2 all
python3 -IB tools/reproduce_gateway.py --role maintainer \
    --compare-user /tmp/gateway-user.json > /tmp/gateway-maintainer.json
```

Check for `user_results_match: true` and `imaging_recovery: passed` in the maintainer report. Both runs check seven requirement and risk-control IDs, the three gateway cases, and three asynchronous ownership cases with hand-derived results on MIR and native. Binary hashes are recorded per host. The Linux dual-build workflow also requires byte-identical binaries and publishes both reports in `reproducible-build-provenance`.

The separate [imaging fixture](../../tests/prototype/support/imaging_recovery.sal) receives one synthetic CT over loopback C-STORE. It retains the quarantine file, checks archive bytes, and registers an ImagingStudy with a local HTTP test peer. The [recovery tests](../../tests/prototype/test_rt_db_crash_recovery.py) interrupt the receiver before delivery, after durable publication and after acknowledgement, then stop the worker across WAL, archive and registration boundaries. They check exclusive startup, rollback, repeated restart, duplicate delivery, lost responses and conflicting records. The test peer preserves the submitted JSON verbatim. Multi-instance studies, sustained outages and the full `med.workflow` guarantee remain outside this test.

CI rehearses both roles. Only independent people can supply external review observations. These reports record zero independent reviewers and confer no clinical approval.
