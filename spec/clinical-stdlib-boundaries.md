# Clinical Standard Library & Runtime Boundary Specification

> **Language**: **English** | [한국어](clinical-stdlib-boundaries.ko.md)

This specification defines the exact functional, concurrency, fail-closed validation, and verification boundaries for the Salus clinical and systems standard library (`stdlib/salus/`) and its C ABI runtime implementations (`stdlib/salus/*_shim.c` and `runtime/adapters/kcenon_*.cpp`), established under Issue #526.

## 1. DICOM & PACS Bridge (`salus.dicom`)

| Area | Guaranteed Boundary | Out of Scope / Caller Responsibility |
|---|---|---|
| **SCP Network Bind** | `echo_scp_start_bind`, `store_scp_start_bind`, and `store_scp_start_tls_bind` accept explicit loopback or interface bind hosts (IPv4, bracketed IPv6 `[::1]`, or hostname), rejecting NUL bytes (`-7`) and invalid control/bracket syntax (`-1`). Legacy `*_start` wrappers bind `"127.0.0.1"`. | Zero-config wildcard exposure; callers intentionally enabling LAN/WAN binds must select appropriate hosts and TLS 1.3 mTLS certificates. |
| **Bounded SCP Concurrency** | Accept loops dispatch each incoming TCP/TLS association onto a detached worker bounded by `SALUS_PACS_MAX_SCP_CONCURRENCY` (`16`). Connections exceeding capacity are closed cleanly; `scp_stop` wakes blocked waits via `wake_fd`, joins the accept thread, and waits for all active workers before freeing `SSL_CTX` and descriptors. | Unbounded connection pools; deployments needing `> 16` simultaneous clinical associations require external load balancing or kcenon adapter scaling. |
| **C-STORE Encoding** | `scu_c_store_impl` negotiates the accepted Transfer Syntax first during A-ASSOCIATE and encodes the DICOM dataset in a single pass matching the negotiated syntax (Explicit VR LE or Implicit VR LE). | Double-encoding fallback or transcoding compressed Transfer Syntaxes inside the standalone C99 shim. |
| **Transfer Syntax & Pixel Codecs** | Both `pacs_bridge_shim.c` and `kcenon_pacs_bridge_adapter.cpp` implement Uncompressed Explicit VR Little Endian and Implicit VR Little Endian I/O, Part 10 meta-header validation, and PS3.15 Basic Profile de-identification. | Compressed pixel-data codecs (JPEG Baseline/Lossless, JPEG 2000, HTJ2K, RLE) are outside the standalone C99 shim scope and require external/kcenon codec pipelines. |
| **Fuzzing Coverage** | `tests/fuzz/pacs_bridge_fuzz.cc` exercises Part 10 parsing, PS3.15 de-identification, OpenSSL memory-BIO handshake/X.509 parsing, and in-memory Upper Layer `A-ASSOCIATE-AC` / dataset span parsers (`SALUS_ENABLE_PACS_FUZZ_HOOKS`). | Live TCP socket fuzzing inside libFuzzer targets. |

## 2. Database Journal & KV Concurrency (`salus.db`)

- **Per-Thread Fetch/Snapshot Isolation**: `salus_rt_db_kv_fetch` and `salus_rt_db_journal_snapshot_pending` store fetched value strings and snapshot rows in calling-thread-local state (`SalusDbTlsState` / `thread_local DbTlsState`) keyed by handle, preventing concurrent threads sharing a handle from overwriting each other's read buffers. Calling `salus_sqlite_close` clears matching cached handle state on the calling thread.
- **Per-Slot I/O Locking & Close Barrier**: Database handle slots synchronize operations with per-slot locks and track active operations so `close` waits cleanly while concurrent handle operations drain, preventing use-after-close on shared handles.
- **Empty String Presence (`DbHandle::get`)**: `DbHandle::get(&self, key)` delegates to `get_checked` and returns `Some("")` when a key is present with an empty string value, while collapsing missing keys (`Ok(None)`) and lookup/input errors (`Err(DbError)`) into `None`. Callers that must distinguish an absent key from a database or input failure must call `get_checked`.
- **Single-Process Exclusive WAL Lock (`open_wal_exclusive` / `open_wal_exclusive_raii`)**: `salus_rt_db_open_wal_exclusive` rejects `:memory:` / empty / NUL paths (`SALUS_DB_ERR_INVALID = -1` or `-7`), acquires a non-blocking POSIX `fcntl(F_SETLK, F_WRLCK)` advisory write lock on `<path>.lock`, and performs a `stat`-before-`open` intra-process active-slot device/inode check so duplicate opens inside the same process return `SALUS_DB_ERR_LOCKED` (`-9`) without dropping the active lock descriptor.

## 3. TLS, HTTP & Safety Class A TCP (`salus.tls`, `salus.http`, `salus.net`)

| Module | Contract Boundary | Rationale / Error Semantics |
|---|---|---|
| **`salus.net`** | Intentionally remains `#![safety_class(A)]`. | Exposes raw unencrypted plaintext TCP sockets and raw integer status codes; Class B medical modules must use `salus.tls`, `salus.http`, or `salus.dicom` rather than raw TCP. |
| **`salus.tls` Binary & Checked I/O** | `write_bytes` / `write_bytes_hex` transmit arbitrary byte sequences (`0..255`, including NUL). `read_bytes` returns `Result<Vec<i32>?, TlsError>` and `read_bytes_hex` returns `Result<str?, TlsError>`, preserving raw octets via hex-encoded per-thread storage. `read_str_checked` / `TlsStream::read_checked` distinguish `Ok(Some(text))`, `Ok(None)` (clean EOF), timeout (`-2`), invalid UTF-8 / truncated sequence at EOF (`SALUS_NET_ERR_UTF8 = -11`), and TLS/IO errors (`-6`). | Legacy `read_str` returns `""` uniformly on timeout/EOF/error and remains solely for backward compatibility. |
| **`salus.http` Keep-Alive Early Completion** | Client request loops (`http_request_impl` and `https_request_impl`) inspect framing incrementally via `http_response_framing_complete` and return immediately once headers plus declared `Content-Length`, chunked `0\r\n...\r\n` terminator, or bodyless status (`HEAD`/`204`/`304`) complete, without stalling for server EOF on HTTP/1.1 keep-alive connections. | Prevents artificial timeout stalls against persistent clinical FHIR/REST endpoints while preserving strict RFC 9112 smuggling and malformed-chunk rejection. |
| **`https_request_profile`** | Explicit `tls_profile` parameter selects `0` (TLS 1.3 minimum, default) or `1` (TLS 1.2 minimum for legacy clinical endpoints) with `has_nul` and header CTL/whitespace guards. | Allows opting into TLS 1.2 per endpoint without weakening `https_request` / `https_request_ex` TLS 1.3 defaults. |
| **`salus.http` RAII Wrappers** | Move-only `HttpResponse` (`~HttpResponse()` closing non-zero handles automatically on scope exit/unwind, `Result<HttpResponse, HttpError>` via `request_raii`, `https_request_raii`, `request_ex_raii`, `https_request_ex_raii`, `https_request_profile_raii`). Plaintext `request_raii` / `request_ex_raii` enforce Class B `[E_PHI]` gating identically to `request` / `request_ex`. | Eliminates leaked response buffers on early error returns while preserving raw handle helpers for compatibility. |

## 4. Clinical Parsing, Crypto & TUI Text Boundaries

- **`salus.fhir`**:
  - `validate_base_r4_resource` fails closed with `"ERR_BASE_UNSUPPORTED_RESOURCE_TYPE"` for any resource type outside the explicitly supported base set (`Patient`, `Observation`, `ImagingStudy`).
  - `FhirPatientPhi`, `patient_to_phi`, and `parse_patient_phi` wrap parsed patient identifiers and demographics (`id`, `family`, `given`, `birth_date`) in `Phi<str>` / `Phi<str>?` while rejecting `modifierExtension`.
  - `Unverified<T>` (`unverified<T>(value)`) keeps external payloads private (`inner: T`) until explicit `.verify(checked, reason)` succeeds (`Result<T, FhirError>`, returning `E_FHIR_UNVERIFIED` on false), and `WriteOutcome` (`Committed`, `Rejected`, `Uncertain`) with `classify_http_write` preserves ambiguity across 5xx/timeout/no-response paths (`CL-53`).
- **`salus.hl7`**:
  - `parse` accepts any printable non-space ASCII MSH-1 byte (`33..=126`) with 4 pairwise-distinct printable MSH-2 encoding characters distinct from MSH-1 and closed by `b8 == b3`; `build_ack_at` / `build_ack` reject inbound/header fields containing either standard delimiters or parsed custom MSH-1/MSH-2 delimiters.
  - `Hl7Message::charset()` extracts the first trimmed repetition of `MSH-18`; `is_utf8_compatible_charset()` accepts absent/empty `MSH-18`, `ASCII`, `UNICODE UTF-8`, `UTF-8`, and `UNICODE` (case-insensitive) while rejecting non-UTF-8 encodings such as `8859/1` or `KS X 1001`.
  - `Hl7Message::order_groups()` groups repeating `OBR` segments with their subsequent `OBX` observations and trailing `NTE` notes (`Hl7OrderGroup`), bounded by `OBR`, `ORC`, and `PID` segment transitions; pre-`OBR` `OBX` segments remain accessible via `observations()`.
  - `Hl7ErrDetail`, `is_valid_err_severity` (`E`/`W`/`I`/`F`), and `build_ack_with_err` / `build_ack_with_err_at` construct structured `ERR` segments (`ERR-2` location, `ERR-3` code, `ERR-4` severity, `ERR-8` escaped diagnostic) while rejecting invalid severities and delimiter/control injection.
- **`salus.tui`**:
  - `buffer_draw_text` attaches non-control zero-width combining marks, Hangul Jamo V/T (`U+1160..U+11FF`), and variation selectors onto the preceding cell (including after the final drawn column `x_limit`, bounded at `<= 32` bytes per cell) via `is_attachable_combining_cp`, while stripping C0/C1 controls, ZWSP/ZWJ/LRM/RLM (`U+200B..U+200F`), bidi embeddings/isolates (`U+202A..U+202E`, `U+2060..U+206F`), and BOM (`U+FEFF`).
- **`salus.workflow` & `salus.audit`**:
  - `salus.workflow` stays pure 3-engine (`#![safety_class(B)]`) and implements the 12-state `GatewayState` FSM, 10-event `GatewayEvent`, and `gateway_step` routing `VersionBump` (`Archiving`/`Sending`) via `redecide_flagged` to `PendingReceipt` per [`spec/gateway-transitions.md`](gateway-transitions.md) §2.
  - `salus.audit` exposes private-field linear non-Copy `DecisionRef` and `PendingDecisionRef` tokens constructed only via `decide` (which writes a PHI-free audit entry first) and `decide_emergency`, consumed by `apply_decision` / `apply_emergency_decision` (`CL-28` prototype boundary).

## 5. Verification & Coverage Boundaries

| Suite / Tool | Real Mechanism Exercised | Explicit Non-Claims |
|---|---|---|
| [`tests/dicom/test_mpps_acceptance.py`](../tests/dicom/test_mpps_acceptance.py) | Pure-Salus 3-engine MPPS N-CREATE / N-SET state machine oracle | No DIMSE network socket or disk I/O |
| [`tests/prototype/test_fhir_r5_acceptance.py`](../tests/prototype/test_fhir_r5_acceptance.py) | Pure-Salus 3-engine R4 vs R5 version negotiation and diff rules | No HTTP/TLS transport or FHIR server calls |
| [`tests/prototype/test_fhirpath_acceptance.py`](../tests/prototype/test_fhirpath_acceptance.py) | Pure-Salus 3-engine 3-valued logic and bounded FHIRPath evaluation | No remote terminology lookup or wire I/O |
| [`tests/prototype/test_volume_3d_acceptance.py`](../tests/prototype/test_volume_3d_acceptance.py) | Pure-Salus 3-engine 3D geometry and LPS/RAS orientation math | No compressed DICOM pixel decoding or file I/O |
| `tests/prototype/test_rt_{pacs_bridge,tls_http,db_crash_recovery}*.py` | Live loopback TCP/TLS/SQLite WAL and C ABI / kcenon parity | Synthetic loopback certs and synthetic payloads only |
| `tools/coverage.py --with-shims` / `--shims-only` | LLVM source-based line/branch coverage over the 5 C99 stdlib shims via `shim_sanitizer_harness.c` | Kept separate from compiler C++ totals unless `--with-shims` is passed |
