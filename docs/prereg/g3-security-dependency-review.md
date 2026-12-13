# G3 Communications & Operator API Defensive Verification and External Dependency (SOUP) Review (Issue #57)

> **Language**: **English** | [한국어](g3-security-dependency-review.ko.md)

As of 2026-12-10 on `develop`, this document summarizes data flows, authorization boundaries, external dependency (SOUP) versions, and deterministic fuzzing / input-validation results for the G3 communication parsers (HL7, MLLP, FHIR), networking (`std.net` TLS/mTLS), and operator boundary API (`med.ops`).

## 1. Data Flows and Trust Boundaries

| Component | Entry Path | Validation / Rejection Boundary | Output / Side Effects |
|---|---|---|---|
| MLLP framer (`tools/med_hl7_fhir.py`, `review/m2-equivalence/salus_transport.py`) | Raw byte stream (`\x0b...\x1c\r`) | Immediate rejection of missing start/end markers (`E_MLLP_FRAME`), frames > 1 MiB, control characters (`0x00`~`0x0c`, `0x0e`~`0x1f`, `0x7f`~`0x9f`), and incomplete frames | UTF-8 HL7 payload |
| HL7 v2 parser (`tools/med_hl7_fhir.py`) | MLLP-unframed bytes | Immediate rejection of invalid UTF-8 (`E_HL7_CHARSET`), missing `MSH`, fewer than 12 fields, or empty `MSH-10` (`E_HL7_MSH`) | Normalized `Hl7Message`, ACK (`AA`/`AE`/`AR` · `CA`/`CE`/`CR`) |
| FHIR R4 client (`tools/med_hl7_fhir.py`) | JSON resources & HTTP responses | Recursive rejection of unregistered `modifierExtension` at arbitrary depth (`E_FHIR_MODIFIER_EXT`, `CL-22`); GET re-query recovery on response loss | Committed `Patient` resource |
| Network & TLS policy (`tools/net_audit_policy.py`) | `TlsConfig`, handshake results | Rejects `SSLv3`/`TLSv1.0`/`TLSv1.1` (`E_TLS_VERSION`), enforces positive timeouts (`E_NET_TIMEOUT`, `CL-09`), requires `RC-...` token (`E_PLAINTEXT_RC`, `CL-49`) and PHI plaintext policy (`E_PHI_PLAINTEXT`) for plaintext exceptions, requires SOUP identifier (`E_TLS_SOUP`) | Authenticated TLS 1.3/1.2 (mTLS) connection or explicit error |
| Operator boundary (`tools/med_core.py`, `tools/net_audit_policy.py`) | `OpsSession`, `MatchingConfig`, telemetry records | Rejects missing session (`E_OPS_AUTH`), expired session (`E_OPS_EXPIRED`), RBAC violation (`E_OPS_RBAC`), unapproved or version-regressing configs (`E_MATCH_*`), raw PHI on audit/security channels (`E_PHI_CHANNEL`), and detects SHA-256 hash-chain tampering | Immutable audit records and approved configuration history |

## 2. External Dependency (SOUP) and TLS Component Inventory

| Component | Role | Baseline Version / Identifier | Review Cadence & Advisory SLA | Detailed Evidence |
|---|---|---|---|---|
| TLS implementation (declared SOUP) | `std.net` TLS 1.3/1.2 and mTLS | `rustls-0.23` (`TlsConfig.soup_library`) | Periodic 90 days / security advisory 72 hours | `tools/net_audit_policy.py` (`tls_soup_inventory`) |
| Host TLS runtime | Verification environment Python `ssl` binding | Automatically records `ssl.OPENSSL_VERSION` at runtime | Version recorded in JSON artifact on every CI run | `g3-defensive-fuzz.json` |
| AEAD cipher (sealed diagnostics) | `salus seal`/`unseal` | Monocypher (vendored in repo, `docs/cpp-dependencies.md`) | Version and hash pinned prior to release | [cpp-dependencies.md](../cpp-dependencies.md) |
| Local persistent journal | Atomic commits for A01/gateway | SQLite 3 (standard `sqlite3` binding) | Tracked via OS/runtime security updates | [python-dependencies.md](../python-dependencies.md) |

## 3. Input Validation & Deterministic Fuzzing Results

- **Execution command**:
  ```sh
  python3 -IB tests/prototype/test_g3_defensive_fuzz.py -v --report-json artifacts/g3-linux-x86-64/g3-defensive-fuzz.json
  ```
- **Seed & scale**: Fixed seed `20261210`, 300 random mutations per parser (300 MLLP + 300 HL7) plus structured adversarial inputs (frames > 1 MiB, 5 control-character classes, FHIR `modifierExtension` nested 1–7 levels deep, 6 prohibited TLS variants, non-positive timeouts, forged `RC-` tokens, expired/unauthorized operator sessions, and audit-channel PHI injection & hash tampering).
- **Result**: 5/5 test suites passed; `0` unhandled exceptions, crashes, or hangs. Permanently wired into `tools/verify.py` (`g3-defensive-fuzz` fast verification step) and `.github/workflows/linux-x86-64-g3.yml` to re-verify on every change.
