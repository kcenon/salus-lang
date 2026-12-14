# 표준 라이브러리 안내 (`stdlib/salus`)

> **언어**: [English](stdlib.md) | **한국어**

Salus 시제품은 `stdlib/salus/` 아래 23개 표준 라이브러리 모듈을 제공하며 `import salus.<모듈>;`으로 가져와 사용한다. 순수 Salus 모듈은 3개 실행기(AST, MIR, LLVM 네이티브 AOT)에서 동일하게 동작하고, 런타임 연동 모듈은 독립 C99 심(`stdlib/salus/*_shim.c`) 또는 선택형 `kcenon` C++20 어댑터(`runtime/adapters/kcenon_*.cpp`)와 링크된다.

> [!IMPORTANT]
> 의료 도메인 모듈(`salus.hl7`, `salus.fhir`, `salus.dicom`, `salus.workflow`)은 **합성 데이터와 통합 검증을 위한 시제품 라이브러리**이며, 임상 인허가를 받은 제품 라이브러리가 아니다.

## 핵심 자료구조 · 문자열 · 수학 (순수 Salus — 3-엔진 검증)

| 모듈 | 주요 제공 항목 | 비고 |
|---|---|---|
| `salus.collections` | `RingBuffer<T>`, `StringMap<V>`, `IntMap<V>`, `StrSet`, `IntSet`, `sort_i32`/`sort_i64`/`sort_f64`, `is_sorted_i32`, `binary_search_i32`/`binary_search_i64` | 결정론적 비재귀 알고리즘(IEC 62304 Class B/C 친화). |
| `salus.strings` | `is_empty`, `len`, `trim`/`trim_start`/`trim_end`, `contains`, `starts_with`, `ends_with`, `index_of`/`last_index_of`, `replace`, `split`, `join`, `repeat`, `pad_left`/`pad_right`, `to_upper`/`to_lower`, `is_ascii_digit`/`is_ascii_alpha`, `parse_i32`/`parse_i64` | 실패 가능한 탐색·파싱은 `Option<T>`(`T?`) 반환. |
| `salus.math` | `abs_*`, `min_*`, `max_*`, `clamp_*`, `gcd`, `lcm`, `pow_i64`, `sqrt_f64`, `lerp_f64`, `mean_f64`, `variance_f64`, `median_f64` | 음수·비유한 값 가드를 갖춘 결정론적 Newton-Raphson `sqrt_f64`. |
| `salus.datetime` | `is_leap_year`, `days_in_month`, `days_from_civil`, `unix_ms`, `format_iso8601`, `format_dicom_da`/`tm`, `iso_date_to_dicom_da`, `iso_time_to_dicom_tm`, `iso_datetime_to_unix_ms` | 달력 계산 및 DICOM DA/TM 변환. |
| `salus.codec` | `hex_encode_*`/`hex_decode_bytes`, `base64_encode_bytes`/`base64_decode_bytes`, `pack_be32`, `crc32_bytes` | 순수 Salus 바이너리/텍스트 인코딩. |
| `salus.json` | `get_str`/`get_i64`, `try_get_str`/`try_get_i64`, `is_str`/`is_i64`, `array_len`, `get_str_at`/`get_i64_at`, `escape`, `quote`, `kv_*`, `object1`/`object2`/`object3` | 유계 JSON 추출 및 직렬화 보조 함수. |
| `salus.path` | `is_absolute`, `join`, `basename`, `dirname`, `extension`, `stem`, `normalize` | POSIX 경로 조작. |
| `salus.cli` | `has_flag`, `get_option`, `positional_count`, `positional_at`, `*_with_opts` | CLI 플래그 및 옵션 파싱. |

## 의료 도메인 · 임상 게이트웨이 (시제품 — 합성 데이터 전용)

| 모듈 | 주요 제공 항목 | 비고 |
|---|---|---|
| `salus.hl7` | `Hl7Message`, `Hl7Error`, `parse`, `field`(MSH-1/MSH-2 처리), `component`, `message_type`, `control_id`, `version`, `patient_id`, `build_ack`, `is_valid_ack_code` | 순수 Salus, 3-엔진 검증. |
| `salus.fhir` | `FhirPatient`, `FhirObservation`, `FhirError`, `validate_observation_status`, `validate_gender`, `validate_bundle_type`, `build_patient_json`, `build_observation_json`, `build_bundle_json`, `parse_resource_type`, `parse_patient`, `parse_observation_status` | `salus.json` 기반 순수 Salus, 3-엔진 검증. |
| `salus.workflow` | `DeliveryState`(`Pending`, `InFlight`, `Delivered`, `Uncertain`, `Failed`, `Quarantined`), `TransitionError`, `transition`, `is_terminal`, `state_name`, `retry_backoff_ms`, `idempotency_key` | 결정론적 게이트웨이 전송 상태 머신, 3-엔진 검증. |
| `salus.dicom` | RAII `DicomDataset`(`~DicomDataset()`, `open_new`, `open_part10`, `set`, `get`, `write`, `deidentify`), 표준 태그 상수(`tag_patient_id`, `tag_modality` 등), 저수준 Part 10 / PS3.15 / HL7-to-MWL / DIMSE C-ECHO C ABI 래퍼 | 네이티브 런타임 연동(`pacs_bridge_shim.c` 또는 `kcenon` 어댑터). |

## 시스템 · 네트워크 · 저장소 · 관측성

| 모듈 | 주요 제공 항목 | 백엔드 |
|---|---|---|
| `salus.env` | 프로세스 인자 및 환경 접근 | 내장 런타임 |
| `salus.fs` | 파일 읽기/쓰기 및 원자적 발행 | 내장 런타임 |
| `salus.net` | `listen`, `port`, `accept`, `connect`, `try_connect`, `read`, `write` | 내장 TCP 런타임 |
| `salus.crypto` | `blake2b_hex`, `hmac_blake2b_hex`, `sha256_hex`, `hmac_sha256_hex`, `constant_time_eq`, `random_bytes_hex`, `uuid_v4` | 내장 / Monocypher |
| `salus.tls` | `listen`, `accept`, `connect`, `read_str`, `write_str`, `protocol_version`, `close`, TLS 1.3/1.2 프로파일 | `tls_http_shim.c` / `kcenon` |
| `salus.http` | HTTP/1.1 클라이언트/서버 프레이밍 및 TLS 연동 | `tls_http_shim.c` / `kcenon` |
| `salus.framing` | MLLP 및 길이 접두 프레이밍 인코딩/디코딩 | `framing_shim.c` / `kcenon` |
| `salus.db` | SQLite3 WAL `open_wal`, `put`/`get`/`count`, `begin`/`commit`/`rollback`, 내구 멱등 저널(`journal_*`) | `sqlite_shim.c` / `kcenon` |
| `salus.pool` | 우선순위 네이티브 CPU 워커 풀(`create`, `run_i32`, `cancel_pending`, `destroy`) | 런타임 / `kcenon` |
| `salus.audit` | 해시 체인 위변조 탐지 감사 로그(`open`, `append`, `verify_chain`, `close`) | `observability_shim.c` / `kcenon` |
| `salus.log` | 분리된 운영 로그 및 유계 메트릭(`open`, `write`, `counter_*`, `hist_*`) | `observability_shim.c` / `kcenon` |

## 더 읽을거리

- [언어 둘러보기](language.ko.md) · [현재 상태](status.ko.md) · [kcenon 런타임 ABI](../runtime/kcenon-runtime-abi.ko.md)
