# G3 Communications & Operator API Defensive Verification and External Dependency (SOUP) Review (Issue #57)

> **Language**: **English** | [한국어](g3-security-dependency-review.ko.md)

As of `#531` (superseding the 2026-12-10 draft), this document summarizes data flows, trust boundaries, external dependency (SOUP) versions, and product libFuzzer/ABI validation results for the G3 communication parsers (`salus.framing`, `salus.hl7`, `salus.fhir`), TLS/HTTP networking (`salus.tls`, `salus.http`), and observability/audit boundary (`salus.audit`). Legacy Python `med.ops` RBAC, `med.alert`, and patient-matching models were retired in `#516`/`#531` ([model-sim-retirement.md](../verification/model-sim-retirement.md)).

## 1. Data Flows and Trust Boundaries

| Component | Entry Path | Validation / Rejection Boundary | Output / Side Effects |
|---|---|---|---|
| MLLP framer (`stdlib/salus/framing.sal`, `framing_shim.c`) | Raw byte stream (`\x0b...\x1c\r`) | Immediate rejection of missing start/end markers, frames > 1 MiB, smuggled `0x0B`/`0x1C` or embedded NUL (`0x00`), control characters, and incomplete frames | Validated UTF-8 HL7 payload |
| HL7 v2 parser (`stdlib/salus/hl7.sal`) | MLLP-unframed bytes | Immediate rejection of invalid UTF-8, missing `MSH`, malformed field count, or empty `MSH-10` | Normalized `Hl7Message`, ACK (`AA`/`AE`/`AR` · `CA`/`CE`/`CR`) |
| FHIR R4 client (`stdlib/salus/fhir.sal`) | JSON resources & HTTP responses | Recursive rejection of unregistered `modifierExtension` at arbitrary depth (`CL-22`); GET re-query recovery on response loss | Committed `Patient` resource |
| Network & TLS policy (`stdlib/salus/tls.sal`, `tls_http_shim.c`) | `TlsConfig`, TLS handshake / HTTP client | Rejects TLS < 1.2 (`profile_tls12_min` / TLS 1.0 ClientHello), enforces positive timeouts (`CL-09`), requires valid CA/client-cert mTLS identity (`CL-49`), enforces Class B plaintext prohibition | Authenticated TLS 1.3/1.2 (mTLS) connection or explicit error |
| Audit & safety boundary (`stdlib/salus/audit.sal`, `observability_shim.c`, compiler safety-class checker) | Audit records & Salus diagnostics | Rejects raw PHI/secrets/control delimiters (`[E_PHI]`) before disk persistence, verifies SHA-256 hash-chain tamper resistance, and enforces plaintext-bypass denial on Class B sources | Immutable hash-chained audit records |

## 2. External Dependency (SOUP) and TLS Component Inventory

| Component | Role | Baseline Version / Identifier | Review Cadence & Advisory SLA | Detailed Evidence |
|---|---|---|---|---|
| TLS implementation | `salus.tls` / `salus.http` TLS 1.3/1.2 and mTLS | OpenSSL `3.x` (tracked in [soup-inventory.md](../../spec/soup-inventory.md) and `salus sbom`) | Periodic 90 days / security advisory 72 hours | `stdlib/salus/tls_http_shim.c`, `tests/prototype/test_rt_tls_http_abi.py` |
| Host TLS / runtime provenance | Product fuzz evidence & build SOUP trace | Recorded per build via `salus sbom` and `g3-defensive-fuzz.json` | Version recorded in JSON artifact on every CI run | `g3-defensive-fuzz.json`, `tools/product_fuzz_evidence.py` |
| AEAD cipher (sealed diagnostics) | `salus seal`/`unseal` | Monocypher (vendored in repo, `docs/cpp-dependencies.md`) | Version and hash pinned prior to release | [cpp-dependencies.md](../cpp-dependencies.md) |
| Local persistent journal | Atomic commits for A01/gateway | SQLite 3 (standard `sqlite3` binding) | Tracked via OS/runtime security updates | [python-dependencies.md](../python-dependencies.md) |

## 3. Product Fuzzing & Input-Validation Results

- **Execution command**:
  ```sh
  python3 -IB tests/prototype/test_g3_product_fuzz.py -v --report-json artifacts/g3-linux-x86-64/g3-defensive-fuzz.json
  ```
- **Scope**: Exercises the real C99/Salus product libFuzzer/driver targets (`framing`, `sal_framing`, `sal_hl7`, `sal_fhir`, `tls_http`, `observability`) via `tools/product_fuzz_evidence.py`, alongside structured adversarial checks across `tests/prototype/test_stdlib_medical_modules.py`, `tests/prototype/test_rt_tls_http_abi.py`, `tests/prototype/test_rt_framing_abi.py`, and `tests/prototype/test_rt_observability_abi.py`.
- **Result**: Product fuzz targets pass with `0` unhandled exceptions, sanitizer errors, crashes, or hangs. Permanently wired into `tools/verify.py` (`g3-product-fuzz`) and `.github/workflows/linux-x86-64-g3.yml` to re-verify on every change.
