# Standard Library Reference (`stdlib/salus`)

> **Language**: **English** | [한국어](stdlib.ko.md)

The Salus prototype ships 24 standard library modules under `stdlib/salus/`, importable with `import salus.<module>;`. Pure-Salus modules run identically across all three execution engines (AST, MIR, Native LLVM AOT); runtime-backed modules link against either the standalone C99 shims (`stdlib/salus/*_shim.c`) or optional `kcenon` C++20/C++23 adapters (`runtime/adapters/kcenon_*.cpp`).

> [!IMPORTANT]
> Medical domain modules (`salus.hl7`, `salus.fhir`, `salus.dicom`, `salus.workflow`) are **prototype libraries for synthetic data and integration testing only**. They are not clinically certified product libraries.

## Architecture Overview

![Standard Library Architecture (24 Modules Across 3 Tiers)](../images/diagrams/stdlib-module-architecture.svg)

See the [kcenon Runtime ABI Guide](../runtime/kcenon-runtime-abi.md) for how the nine `runtime/abi/salus_rt_*.h` headers swap cleanly between default standalone runtime/C99 shims and opt-in `kcenon` C++20/C++23 static adapters, and [Clinical Standard Library & Runtime Boundary Specification](../../spec/clinical-stdlib-boundaries.md) for fail-closed validation, concurrency, and codec/test scope limits.

## Core Data, Text & Math (Pure Salus — 3-Engine Verified)

| Module | Key Exports | Notes |
|---|---|---|
| `salus.collections` | `RingBuffer<T>` (bounded FIFO; two-stack queue with strict O(1) `try_push`, amortized O(1) `pop_front`/`push_overwrite`, immediate drop on eviction), `StringMap<V>` / `IntMap<V>` (open-addressing hash tables with expected O(1) lookup/insert/replace/remove; `get()` requires Copy `V` while mutators accept owned `V`), `StrSet`, `IntSet`, `sort_i32`/`sort_i64`/`sort_f64` (NaN-safe total order), `is_sorted_i32`/`is_sorted_i64`/`is_sorted_f64`, `binary_search_i32`/`binary_search_i64` | Deterministic, non-recursive algorithms (IEC 62304 Class B (allocates scratch `Vec`)). |
| `salus.strings` | `is_empty`, `len`, `char_len` (UTF-8 codepoints), `trim`/`trim_start`/`trim_end`, `contains`, `starts_with`, `ends_with`, `index_of`/`last_index_of`, `replace`, `split`, `join`, `repeat`, `pad_left`/`pad_right` (codepoint width), `to_upper`/`to_lower` (UTF-8 preserving), `is_ascii_digit`/`is_ascii_alpha`, `parse_i32`/`parse_i64` | Returns `Option<T>` (`T?`) on fallible lookups and parses. |
| `salus.math` | `abs_i32`/`abs_i64` (saturating), `abs_f64` (`-0.0 -> +0.0`), `min_*`/`max_*`/`clamp_*`, `gcd` (`i64::MIN`-safe), `lcm` (`i64?`), `pow_i64` (`i64?`), `sqrt_f64` (exact `2^(±2k)` range reduction), `lerp_f64`, `mean_f64`/`variance_f64`/`median_f64` (overflow- & NaN-safe) | Full `f64` dynamic range precision; non-finite/overflow cases return `None`. |
| `salus.datetime` | `is_leap_year`, `days_in_month`, `days_from_civil`, `unix_ms`, `try_unix_ms`, `format_iso8601` (validated), `format_dicom_da`/`tm`, `iso_date_to_dicom_da`, `iso_time_to_dicom_tm`, `iso_datetime_to_unix_ms` (strict fixed-width) | Calendar validation and DICOM DA/TM conversion helpers. |
| `salus.codec` | `hex_encode_*`, `hex_decode_bytes`, `hex_decode_bytes_strict` (`Vec<i32>?`), `base64_encode_bytes`, `base64_decode_bytes`, `base64_decode_bytes_strict` (RFC 4648 canonical padding), `pack_be32`, `crc32_bytes` | Pure-Salus binary/text encoding with strict and lenient decoders. |
| `salus.json` | `is_valid` (rejects duplicate keys, unpaired UTF-16 surrogates, `\u0000`), `get_str`/`get_i64`, `try_get_str`/`try_get_i64`/`try_get_num_str`, `is_str`/`is_i64`, `array_len` (single-pass native), `get_str_at`/`get_i64_at`, `escape`, `quote`, `kv_*`, `object1`/`object2`/`object3` | Single-pass native JSON extraction and serialization helpers. |
| `salus.path` | `is_absolute`, `join`, `basename`, `dirname`, `extension`, `stem`, `normalize` | POSIX path manipulation (`stem`/`extension` consistent on trailing dots). |
| `salus.cli` | `has_flag`, `get_option`, `positional_count`, `positional_at`, `*_with_opts` | Command-line flag and option parsing. |
| `salus.tui` | `UiMode`/`resolve_mode`, `TerminalCaps`/`detect_caps`/`caps_from_env`, 4-tier color downsampling (`Mono`/`16`/`256`/`TrueColor`, `italic`/`strikethrough`), `Event`/`EventKind`/`poll_event`, `Buffer`, `Screen`/`screen_commit`/`present` (cell-diff, `DECSET 2026`, combining/Jamo attachment in `buffer_draw_text` with control/bidi stripping), `format_hyperlink` (`OSC 8`), `Rect`/`split_chrome`/`split_responsive`/`centered_rect`, `BorderStyle::Ascii`/`border_for_caps`, `draw_box`/`draw_picker`/`draw_text_input`/`draw_keymap_bar`/`draw_status_bar`/`draw_gauge`/`draw_sparkline`/`draw_paragraph`/`draw_tabs`/`draw_table`/`draw_dialog`/`draw_scrollbar`, `TestInput` | Pure-Salus cell-diff TUI, capability probing, hybrid CLI/TUI mode resolver, and headless UI testing built on built-in `term::*`, `env::*`, `salus.cli`, and `salus.strings`. |

## Medical Domain & Clinical Gateway (Prototype — Synthetic Data Only)

| Module | Key Exports | Notes |
|---|---|---|
| `salus.hl7` | `Hl7Message`, `Hl7OrderGroup`, `Hl7ErrDetail`, `Hl7Error`, `parse` (validates dynamic MSH-1 printable ASCII 33..=126 / pairwise distinct MSH-2), `field`, `repetitions`, `component`, `subcomponent`, `message_type`, `control_id`, `version`, `charset`/`is_utf8_compatible_charset`, `order_groups` (`OBR`->`OBX`+`NTE`), `patient_id`, `escape_text`, `unescape_text`, `build_ack`, `build_ack_at`, `build_ack_with_err`, `build_ack_with_err_at`, `is_valid_ack_code`, `is_valid_err_severity` | Pure Salus, 3-engine verified; MSH-7..12 aligned, HD-safe & injection-safe. |
| `salus.fhir` | `FhirPatient`, `FhirPatientPhi`, `FhirObservation`, `FhirError`, `FhirIgReport`, `Unverified<T>`, `unverified`, `WriteOutcome` (`Committed`/`Rejected`/`Uncertain`), `classify_http_write`, `validate_fhir_id`, `validate_fhir_date`, `validate_observation_status`, `validate_gender`, `validate_bundle_type`, `build_patient_json`, `build_observation_json`, `build_bundle_json` (validates entries), `parse_resource_type`, `parse_patient`, `parse_patient_phi`/`patient_to_phi`, `parse_observation_status`, `validate_against_structure_definition` (fail-closed on unsupported `resourceType`), `validate_against_profile_bundle` | Pure Salus built on `salus.json`, 3-engine verified. |
| `salus.workflow` | `DeliveryState` (`Pending`, `InFlight`, `Delivered`, `Uncertain`, `Failed`, `Quarantined`), `TransitionError`, `transition`, `is_terminal`, `state_name`, `state_code`, `state_from_code`, `GatewayState` (13-state FSM: 12 original states plus absorbing `Done` discard state per `spec/gateway-transitions.md` §2; `is_gateway_terminal` matches `Withdrawn`, `Unarchivable`, `Done`), `GatewayEvent` (`WorkerProcess`..`CorrectionClosed`), `GatewayJob`, `gateway_state_code`, `gateway_state_name`, `gateway_state_from_code`, `is_gateway_terminal`, `gateway_can_transition`, `gateway_can_transition_by_code`, `gateway_step` (bidirectional `redecide_flagged`, `PendingAudit` emergency-only gating, and conservative initiation-marker checks), `gateway_step_withdrawal_success` (validated `Sending + ResultSuccess -> Done` withdrawal discard), `retry_backoff_ms`, `idempotency_key` (length-prefixed, collision-free) | Deterministic gateway delivery & 13-state job FSM (`Done` absorbing discard state per §2), 3-engine verified. |
| `salus.dicom` | RAII `DicomDataset` (`~DicomDataset()`, `open_new`, `open_part10`, `set`, `get`, `get_raw`, `has_nonempty_tag`, `write`, `deidentify`, NUL-guarded), standard tag constants (`tag_patient_id`, `tag_modality`, ...), configurable SCP bind (`echo_scp_start_bind`, `store_scp_start_bind`, `store_scp_start_tls_bind`, bounded `16` concurrent associations, atomic non-overwriting C-STORE SCP rejecting content conflicts), single-pass C-STORE (`c_store`, `c_store_tls`), Part 10 / PS3.15 / HL7-to-MWL C ABI wrappers | Native runtime backed (`pacs_bridge_shim.c` or `kcenon` adapter); Explicit/Implicit VR LE scope. |

## Systems, Networking, Storage & Observability

| Module | Key Exports | Backend |
|---|---|---|
| `salus.env` | Process argument and environment access | Built-in runtime |
| `salus.fs` | `FsError`, `try_read_text`/`try_read_text_auto`, `write_text` (`0600` owner-only atomic), `append_text`, `exists`/`size`/`mkdir_all`/`remove`/`list_dir`, unified `path_join`/`basename`/`dirname` | Built-in runtime |
| `salus.net` | `listen`, `port`, `accept`, `connect`, `try_connect`, `read`, `write` (intentionally `#![safety_class(A)]` raw plaintext TCP; Class B medical modules use `salus.tls`/`salus.http`/`salus.dicom`) | Built-in TCP runtime |
| `salus.crypto` | `blake2b_hex`, `keyed_blake2b_hex` (alias `hmac_blake2b_hex`), `sha256_hex`, `hmac_sha256_hex`, `constant_time_eq`, `random_bytes_hex` (wiped CSPRNG), `uuid_v4`, `CryptoError`, `aead_seal_hex`, `aead_open_str`, `aead_seal_bytes_hex`, `aead_open_bytes_hex` (exception-free C ABI with wiped thread-local buffers) | Built-in runtime (3-engine) / Monocypher |
| `salus.tls` | RAII `TlsListener`/`TlsStream` (`listen_raii`, `connect_raii`, `TlsError`, `write_bytes`/`read_bytes`/`read_checked`, NUL-guarded), `read_str_checked` (`SALUS_NET_ERR_UTF8 = -11`), plus low-level TLS 1.3/1.2 handle API | `tls_http_shim.c` / `kcenon` |
| `salus.http` | RAII `HttpResponse` (`~HttpResponse()`, `HttpError`, `request_raii`, `https_request_raii`, `request_ex_raii`, `https_request_ex_raii`, `https_request_profile_raii`), RFC 9112 §6.3 `parse_body_framed` (strict CRLF, chunked decode, smuggling rejection), `parse_header` (strict CRLF, obs-fold safe), `format_response` (status `100..599` & RFC 9110 §15 bodyless rules), keep-alive early framing completion, `https_request_profile` (TLS 1.3/1.2 profile), NUL-guarded client/server TLS helpers | `tls_http_shim.c` / `kcenon` |
| `salus.framing` | Pure-Salus `mllp_wrap_str`/`mllp_unwrap_str`, RAII `FrameBuf` (`new_buf_raii`, `FramingError`, NUL-guarded), plus low-level thread-safe MLLP/DICOM PDU C ABI | `framing_shim.c` / `kcenon` |
| `salus.db` | RAII `DbHandle` (`open_wal_raii`, `open_wal_exclusive_raii`, `get` returning `Some("")` on empty values, per-thread TLS fetch/snapshot isolation, `DbError`, NUL-guarded), single-process exclusive POSIX WAL lock (`open_wal_exclusive`, `err_locked` = `-9`), plus SQLite3 WAL transactions & durable idempotency journal (`journal_*`) | `sqlite_shim.c` / `kcenon` |
| `salus.pool` | RAII `WorkerPool` (`create_raii`, `PoolError`), plus prioritized native CPU worker pool handle API | Runtime / `kcenon` |
| `salus.audit` | RAII `AuditLog` (`open_raii`, `AuditError`, NUL-guarded `-7`), linear non-Copy `DecisionRef` / `PendingDecisionRef` (`decide`, `decide_emergency`, `apply_decision` enforcing emergency-only `PendingAudit`, `apply_emergency_decision`, `CL-28` gate), SHA-256 rolling hash chain (`#SALUS_AUDIT_V2`), plus external HMAC-SHA256 checkpoint signing/verification (`write_checkpoint`, `verify_with_checkpoint`, `CL-54`) | `observability_shim.c` / `kcenon` |
| `salus.log` | RAII `OpLog` (`open_raii`, `LogError`, NUL-guarded `-7`), plus separated operational logging & bounded metrics (`counter_*`, `try_counter_get`, `hist_*`) | `observability_shim.c` / `kcenon` |

## Execution Engine Compatibility Matrix (16 3-Engine vs. 8 Native-FFI Modules)

When evaluating cross-engine parity (`salus test --engines=both`), the 24 modules in `stdlib/salus/` divide into two exact runtime compatibility classes:

| Class | Count | Modules | Behavior in AST / MIR Interpreters |
|---|---|---|---|
| **3-Engine Verified (Pure Salus + Built-in Runtime / `LiveIo`)** | **16** | **Pure Salus (10)**: `codec`, `collections`, `datetime`, `fhir`, `hl7`, `json`, `math`, `path`, `strings`, `workflow`<br>**Built-in Runtime / `LiveIo` (6)**: `cli`, `crypto`, `env`, `fs`, `net`, `tui` | Supported identically across AST (`salus run`), MIR VM (`salus run --engine mir`), and LLVM native (`salus build`). `salus.crypto` hooks run directly via the built-in compiler/native runtime (`Monocypher` / `SHA-256`). |
| **Native-FFI (`extern "C"`) Backed** | **8** | `audit`, `db`, `dicom`, `framing`, `http`, `log`, `pool`, `tls` | Require `salus build` (standalone C99 shim or `--backend kcenon`). Calling an `extern "C"` entry point under `salus run` / `--engine mir` fails closed at runtime with `[E_RUNTIME] extern "C" call ... requires native compilation (salus build)` after evaluating arguments. Pure-Salus protocol helpers inside `framing` (`mllp_wrap_str`/`mllp_unwrap_str`) and `http` (`parse_body_framed`/`parse_header`/`format_response`) run on all 3 engines. |

## Further Reading

- [Language Tour](language.md) · [Current Status](status.md) · [kcenon Runtime ABI](../runtime/kcenon-runtime-abi.md) · [Clinical Stdlib Boundaries](../../spec/clinical-stdlib-boundaries.md)
