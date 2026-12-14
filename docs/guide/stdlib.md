# Standard Library Reference (`stdlib/salus`)

> **Language**: **English** | [한국어](stdlib.ko.md)

The Salus prototype ships 23 standard library modules under `stdlib/salus/`, importable with `import salus.<module>;`. Pure-Salus modules run identically across all three execution engines (AST, MIR, Native LLVM AOT); runtime-backed modules link against either the standalone C99 shims (`stdlib/salus/*_shim.c`) or optional `kcenon` C++20 adapters (`runtime/adapters/kcenon_*.cpp`).

> [!IMPORTANT]
> Medical domain modules (`salus.hl7`, `salus.fhir`, `salus.dicom`, `salus.workflow`) are **prototype libraries for synthetic data and integration testing only**. They are not clinically certified product libraries.

## Core Data, Text & Math (Pure Salus — 3-Engine Verified)

| Module | Key Exports | Notes |
|---|---|---|
| `salus.collections` | `RingBuffer<T>`, `StringMap<V>`, `IntMap<V>`, `StrSet`, `IntSet`, `sort_i32`/`sort_i64`/`sort_f64`, `is_sorted_i32`, `binary_search_i32`/`binary_search_i64` | Deterministic, non-recursive algorithms (IEC 62304 Class B/C friendly). |
| `salus.strings` | `is_empty`, `len`, `trim`/`trim_start`/`trim_end`, `contains`, `starts_with`, `ends_with`, `index_of`/`last_index_of`, `replace`, `split`, `join`, `repeat`, `pad_left`/`pad_right`, `to_upper`/`to_lower`, `is_ascii_digit`/`is_ascii_alpha`, `parse_i32`/`parse_i64` | Returns `Option<T>` (`T?`) on fallible lookups and parses. |
| `salus.math` | `abs_*`, `min_*`, `max_*`, `clamp_*`, `gcd`, `lcm`, `pow_i64`, `sqrt_f64`, `lerp_f64`, `mean_f64`, `variance_f64`, `median_f64` | Deterministic Newton-Raphson `sqrt_f64` with non-finite/negative guards. |
| `salus.datetime` | `is_leap_year`, `days_in_month`, `days_from_civil`, `unix_ms`, `format_iso8601`, `format_dicom_da`/`tm`, `iso_date_to_dicom_da`, `iso_time_to_dicom_tm`, `iso_datetime_to_unix_ms` | Calendar and DICOM DA/TM conversion helpers. |
| `salus.codec` | `hex_encode_*`/`hex_decode_bytes`, `base64_encode_bytes`/`base64_decode_bytes`, `pack_be32`, `crc32_bytes` | Pure-Salus binary/text encoding. |
| `salus.json` | `get_str`/`get_i64`, `try_get_str`/`try_get_i64`, `is_str`/`is_i64`, `array_len`, `get_str_at`/`get_i64_at`, `escape`, `quote`, `kv_*`, `object1`/`object2`/`object3` | Bounded JSON extraction and serialization helpers. |
| `salus.path` | `is_absolute`, `join`, `basename`, `dirname`, `extension`, `stem`, `normalize` | POSIX path manipulation. |
| `salus.cli` | `has_flag`, `get_option`, `positional_count`, `positional_at`, `*_with_opts` | Command-line flag and option parsing. |

## Medical Domain & Clinical Gateway (Prototype — Synthetic Data Only)

| Module | Key Exports | Notes |
|---|---|---|
| `salus.hl7` | `Hl7Message`, `Hl7Error`, `parse`, `field` (MSH-1/MSH-2 aware), `component`, `message_type`, `control_id`, `version`, `patient_id`, `build_ack`, `is_valid_ack_code` | Pure Salus, 3-engine verified. |
| `salus.fhir` | `FhirPatient`, `FhirObservation`, `FhirError`, `validate_observation_status`, `validate_gender`, `validate_bundle_type`, `build_patient_json`, `build_observation_json`, `build_bundle_json`, `parse_resource_type`, `parse_patient`, `parse_observation_status` | Pure Salus built on `salus.json`, 3-engine verified. |
| `salus.workflow` | `DeliveryState` (`Pending`, `InFlight`, `Delivered`, `Uncertain`, `Failed`, `Quarantined`), `TransitionError`, `transition`, `is_terminal`, `state_name`, `retry_backoff_ms`, `idempotency_key` | Deterministic gateway delivery state machine, 3-engine verified. |
| `salus.dicom` | RAII `DicomDataset` (`~DicomDataset()`, `open_new`, `open_part10`, `set`, `get`, `write`, `deidentify`), standard tag constants (`tag_patient_id`, `tag_modality`, ...), plus low-level Part 10 / PS3.15 / HL7-to-MWL / DIMSE C-ECHO C ABI wrappers | Native runtime backed (`pacs_bridge_shim.c` or `kcenon` adapter). |

## Systems, Networking, Storage & Observability

| Module | Key Exports | Backend |
|---|---|---|
| `salus.env` | Process argument and environment access | Built-in runtime |
| `salus.fs` | File read/write and atomic publish helpers | Built-in runtime |
| `salus.net` | `listen`, `port`, `accept`, `connect`, `try_connect`, `read`, `write` | Built-in TCP runtime |
| `salus.crypto` | `blake2b_hex`, `hmac_blake2b_hex`, `sha256_hex`, `hmac_sha256_hex`, `constant_time_eq`, `random_bytes_hex`, `uuid_v4` | Built-in / Monocypher |
| `salus.tls` | `listen`, `accept`, `connect`, `read_str`, `write_str`, `protocol_version`, `close`, TLS 1.3/1.2 profiles | `tls_http_shim.c` / `kcenon` |
| `salus.http` | HTTP/1.1 client/server request/response framing and TLS integration | `tls_http_shim.c` / `kcenon` |
| `salus.framing` | MLLP and length-prefixed framing encode/decode | `framing_shim.c` / `kcenon` |
| `salus.db` | SQLite3 WAL `open_wal`, `put`/`get`/`count`, `begin`/`commit`/`rollback`, durable idempotency journal (`journal_*`) | `sqlite_shim.c` / `kcenon` |
| `salus.pool` | Prioritized native CPU worker pool (`create`, `run_i32`, `cancel_pending`, `destroy`) | Runtime / `kcenon` |
| `salus.audit` | Hash-chained tamper-evident audit log (`open`, `append`, `verify_chain`, `close`) | `observability_shim.c` / `kcenon` |
| `salus.log` | Separated operational logging & bounded metrics (`open`, `write`, `counter_*`, `hist_*`) | `observability_shim.c` / `kcenon` |

## Further Reading

- [Language Tour](language.md) · [Current Status](status.md) · [kcenon Runtime ABI](../runtime/kcenon-runtime-abi.md)
