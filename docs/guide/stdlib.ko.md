# 표준 라이브러리 안내 (`stdlib/salus`)

> **언어**: [English](stdlib.md) | **한국어**

Salus 프로토타입은 `stdlib/salus/` 아래 24개 표준 라이브러리 모듈을 제공하며 `import salus.<모듈>;` 구문으로 import하여 사용합니다. 순수 Salus 모듈은 3개 실행 엔진(AST, MIR, LLVM 네이티브 AOT)에서 동일하게 동작하며, 런타임 연동 모듈은 독립 C99 shim(`stdlib/salus/*_shim.c`) 또는 선택형 `kcenon` C++20/C++23 어댑터(`runtime/adapters/kcenon_*.cpp`)와 링크됩니다.

> [!IMPORTANT]
> 의료 도메인 모듈(`salus.hl7`, `salus.fhir`, `salus.dicom`, `salus.workflow`)은 **합성 데이터와 통합 검증을 위한 프로토타입 라이브러리**이며, 임상 인허가를 받은 제품용 라이브러리가 아닙니다.

## 아키텍처 개요

![Salus 표준 라이브러리 3계층 아키텍처 (24개 모듈)](../images/diagrams/stdlib-module-architecture.ko.svg)

9개 `runtime/abi/salus_rt_*.h` 헤더 뒤에서 기본 독립 런타임·C99 shim과 선택형 `kcenon` C++20/C++23 정적 어댑터가 어떻게 교체되는지는 [kcenon 런타임 ABI 가이드](../runtime/kcenon-runtime-abi.ko.md)를, fail-closed 검증·동시성·코덱/테스트 범위 경계는 [임상 표준 라이브러리 및 런타임 경계 명세](../../spec/clinical-stdlib-boundaries.ko.md)를 참고합니다.

## 핵심 자료구조 · 문자열 · 수학 (3-엔진 지원: 순수 Salus 및 내장)

| 모듈 | 주요 제공 항목 | 비고 |
|---|---|---|
| `salus.collections` | `RingBuffer<T>`(고정 크기(bounded) FIFO; 이중 스택 큐 기반 `try_push` O(1)·`pop_front`/`push_overwrite` 분할 상환 O(1), 교체 시 즉시 소멸), `StringMap<V>`/`IntMap<V>`(개방 주소법 해시 테이블, 평균 O(1) 탐색·삽입·교체·삭제; `get()`은 Copy `V` 필요, 변경 연산은 소유 `V` 지원), `StrSet`, `IntSet`, `sort_i32`/`sort_i64`/`sort_f64`(NaN 안전 전순서), `is_sorted_i32`/`is_sorted_i64`/`is_sorted_f64`, `binary_search_i32`/`binary_search_i64` | 결정론적 비재귀 알고리즘(IEC 62304 Class B (스크래치 `Vec` 할당)) |
| `salus.strings` | `is_empty`, `len`, `char_len`(UTF-8 코드포인트), `trim`/`trim_start`/`trim_end`, `contains`, `starts_with`, `ends_with`, `index_of`/`last_index_of`, `replace`, `split`, `join`, `repeat`, `pad_left`/`pad_right`(코드포인트 폭), `to_upper`/`to_lower`(UTF-8 보존), `is_ascii_digit`/`is_ascii_alpha`, `parse_i32`/`parse_i64` | 실패 가능한 탐색·파싱 시 `Option<T>`(`T?`) 반환 |
| `salus.math` | `abs_i32`/`abs_i64`(saturating 연산), `abs_f64`(`-0.0 -> +0.0`), `min_*`/`max_*`/`clamp_*`, `gcd`(`i64::MIN` 안전), `lcm`(`i64?`), `pow_i64`(`i64?`), `sqrt_f64`(정확한 `2^(±2k)` 범위 축소), `lerp_f64`, `mean_f64`/`variance_f64`/`median_f64`(오버플로·NaN 안전) | 전체 `f64` 동적 범위 정밀도 지원(비유한·오버플로 시 `None` 반환) |
| `salus.datetime` | `is_leap_year`, `days_in_month`, `days_from_civil`, `unix_ms`, `try_unix_ms`, `format_iso8601`(검증), `format_dicom_da`/`tm`, `iso_date_to_dicom_da`, `iso_time_to_dicom_tm`, `iso_datetime_to_unix_ms`(고정 폭 엄격 파싱) | 달력 유효성 검증 및 DICOM DA/TM 변환 |
| `salus.codec` | `hex_encode_*`, `hex_decode_bytes`, `hex_decode_bytes_strict`(`Vec<i32>?`), `base64_encode_bytes`, `base64_decode_bytes`, `base64_decode_bytes_strict`(RFC 4648 패딩 비트 검증), `pack_be32`, `crc32_bytes` | 엄격·관용 디코더를 함께 제공하는 순수 Salus 인코딩 |
| `salus.json` | `is_valid`(중복 키·단독 surrogate·`\u0000` 거부), `get_str`/`get_i64`, `try_get_str`/`try_get_i64`/`try_get_num_str`, `is_str`/`is_i64`, `array_len`(단일 패스 네이티브), `get_str_at`/`get_i64_at`, `escape`, `quote`, `kv_*`, `object1`/`object2`/`object3` | 내장 단일 패스 네이티브 JSON 추출 및 직렬화 보조 함수(3-엔진) |
| `salus.path` | `is_absolute`, `join`, `basename`, `dirname`, `extension`, `stem`, `normalize` | POSIX 경로 조작(끝점 `.`에 대해 `stem`/`extension` 일관성 유지) |
| `salus.cli` | `has_flag`, `get_option`, `positional_count`, `positional_at`, `*_with_opts` | CLI 플래그 및 옵션 파싱 |
| `salus.tui` | `UiMode`/`resolve_mode`, `TerminalCaps`/`detect_caps`/`caps_from_env`, 4단계 색상 다운샘플링(`Mono`/`16`/`256`/`TrueColor`, `italic`/`strikethrough`; `NO_COLOR` / `Mono` `depth <= 0`에서는 `sgr_for_cell`이 `""`를 반환해 SGR 이스케이프 출력 억제), `Event`/`EventKind`/`poll_event`, `Buffer`, `Screen`/`screen_commit`/`present`(cell-diff, `DECSET 2026`, `buffer_draw_text`의 결합 문자/자모 부착 및 제어/bidi 문자 제거), `format_hyperlink`(`OSC 8`), `Rect`/`split_chrome`/`split_responsive`/`centered_rect`, `BorderStyle::Ascii`/`border_for_caps`, `draw_box`/`draw_picker`/`draw_text_input`/`draw_keymap_bar`/`draw_status_bar`/`draw_gauge`/`draw_sparkline`/`draw_paragraph`/`draw_tabs`/`draw_table`/`draw_dialog`/`draw_scrollbar`, `TestInput` | 내장 `term::*`·`env::*`·`salus.cli`·`salus.strings` 위에 구현한 터미널 기능 탐지, 셀 차이(cell-diff) TUI, 하이브리드 CLI/TUI 분기, 헤드리스 UI 테스트 모듈 |

## 의료 도메인 · 임상 게이트웨이 (프로토타입 — 합성 데이터 전용)

| 모듈 | 주요 제공 항목 | 비고 |
|---|---|---|
| `salus.hl7` | `Hl7Message`, `Hl7OrderGroup`, `Hl7ErrDetail`, `Hl7Error`, `parse`(동적 출력 가능 ASCII `33..=126` MSH-1·쌍별 상이 MSH-2 검증), `field`, `repetitions`, `component`, `subcomponent`, `message_type`, `control_id`, `version`, `charset`/`is_utf8_compatible_charset`, `order_groups`(`OBR`->`OBX`+`NTE`), `patient_id`, `patient_id_phi`, `patient_name_phi`, `patient_family_name_phi`, `patient_given_name_phi`, `patient_birth_date_phi`, `patient_address_phi`, `patient_account_phi`, `patient_demographics`, `escape_text`, `unescape_text`, `build_ack`, `build_ack_at`, `build_ack_with_err`, `build_ack_with_err_at`, `is_valid_ack_code`, `is_valid_err_severity` | 순수 Salus 3-엔진 검증; MSH-7..12 정렬, HD 안전·인젝션 차단 |
| `salus.fhir` | `FhirPatient`, `FhirPatientDisplay`, `FhirPatientPhi`, `FhirObservation`, `FhirError`, `FhirIgReport`, `Unverified<T>`, `unverified`, `unverified_patient_display`, `WriteOutcome`(`Committed`/`Rejected`/`Uncertain`), `classify_http_write`, `classify_http_write_attempt`, `classify_conditional_create`, `validate_fhir_id`, `validate_fhir_date`, `validate_observation_status`, `validate_gender`, `validate_bundle_type`, `build_patient_json`, `build_observation_json`, `build_bundle_json`(엔트리 검증), `parse_resource_type`, `parse_patient`, `parse_patient_unverified`, `parse_patient_phi`/`patient_to_phi`, `parse_observation_status`, `validate_against_structure_definition`(미지원 `resourceType` fail-closed 거부), `validate_against_profile_bundle` | `salus.json` 기반 순수 Salus 3-엔진 검증 |
| `salus.workflow` | `DeliveryState`(`Pending`, `InFlight`, `Delivered`, `Uncertain`, `Failed`, `Quarantined`), `TransitionError`, `transition`, `is_terminal`, `state_name`, `state_code`, `state_from_code`, `GatewayState`(`spec/gateway-transitions.md` §2의 기존 12개 상태 + 흡수 폐기 상태 `Done` 13-상태 FSM; `is_gateway_terminal`은 `Withdrawn`·`Unarchivable`·`Done` 판정), `GatewayEvent`(`WorkerProcess`..`CorrectionClosed`), `GatewayJob`, `gateway_state_code`, `gateway_state_name`, `gateway_state_from_code`, `is_gateway_terminal`, `gateway_can_transition`, `gateway_can_transition_by_code`, `gateway_step`(양방향 `redecide_flagged`, `PendingAudit` 응급 경로 전용 제한, 보수적 개시 마커 검증), `gateway_step_withdrawal_success`(검증된 `Sending + ResultSuccess -> Done` 철회 폐기), `retry_backoff_ms`, `idempotency_key`(길이 접두, 충돌 방지) | 결정론적 게이트웨이 전송 및 13-상태 작업 상태 머신(§2 `Done` 흡수 폐기 포함), 3-엔진 검증 |
| `salus.dicom` | RAII `DicomDataset`(`~DicomDataset()`, `open_new`, `open_part10`, `set`, `get`, `attr`, `get_raw`, `has_nonempty_tag`, `patient_name_phi`, `patient_id_phi`, `write`, `deidentify`, NUL 차단), 표준 태그 상수(`tag_patient_id`, `tag_modality` 등), 바인드 호스트 지정 SCP(`echo_scp_start_bind`, `store_scp_start_bind`, `store_scp_start_tls_bind`, 상한 `16`개 동시 연결, 콘텐츠 충돌 시 덮어쓰기 거부하는 원자적 비덮어쓰기 C-STORE SCP), 단일 패스 C-STORE(`c_store`, `c_store_tls`), Part 10 / PS3.15 / HL7-to-MWL C ABI 래퍼 | 네이티브 런타임 연동(`pacs_bridge_shim.c` 또는 `kcenon` 어댑터); Explicit/Implicit VR LE 범위 |

## 시스템 · 네트워크 · 저장소 · 관측성

| 모듈 | 주요 제공 항목 | 백엔드 |
|---|---|---|
| `salus.env` | 프로세스 인자 및 환경 변수 접근 | 내장 런타임 |
| `salus.fs` | `FsError`, `try_read_text`/`try_read_text_auto`, `write_text`(`0600` 소유자 전용 원자 쓰기), `append_text`, `exists`/`size`/`mkdir_all`/`remove`/`list_dir`, 통합 `path_join`/`basename`/`dirname` | 내장 런타임 |
| `salus.net` | `listen`, `port`, `accept`, `connect`, `try_connect`, `read`, `write` (의도적으로 `#![safety_class(A)]` 평문 raw TCP 유지; Class B 의료 모듈은 `salus.tls`/`salus.http`/`salus.dicom` 사용) | 내장 TCP 런타임 |
| `salus.crypto` | `blake2b_hex`, `keyed_blake2b_hex`(별칭(alias) `hmac_blake2b_hex`), `sha256_hex`, `hmac_sha256_hex`, `constant_time_eq`, `random_bytes_hex`(CSPRNG 버퍼 소거), `uuid_v4`, `CryptoError`, `aead_seal_hex`, `aead_open_str`, `aead_seal_bytes_hex`, `aead_open_bytes_hex`(예외 차단 C ABI 및 스레드 로컬 버퍼 소거) | 내장 런타임(3-엔진) / Monocypher |
| `salus.tls` | RAII `TlsListener`/`TlsStream`(`listen_raii`, `connect_raii`, `TlsError`, `write_bytes`/`read_bytes`/`read_checked`, NUL 차단), `read_str_checked`(`SALUS_NET_ERR_UTF8 = -11`) 및 저수준 TLS 1.3/1.2 핸들 API | `tls_http_shim.c` / `kcenon` |
| `salus.http` | RAII `HttpResponse`(`~HttpResponse()`, `HttpError`, `request_raii`, `https_request_raii`, `request_ex_raii`, `https_request_ex_raii`, `https_request_profile_raii`), RFC 9112 §6.3 `parse_body_framed`(엄격 CRLF, 청크 디코딩, request smuggling 차단), `parse_header`(엄격 CRLF, obs-fold 차단), `format_response`(상태코드 `100..599` 및 RFC 9110 §15 본문 없는(bodyless) 응답 규칙), keep-alive 조기 프레이밍 완료, `https_request_profile`(TLS 1.3/1.2 프로파일), NUL 차단 TLS 클라이언트/서버 보조 함수 | `tls_http_shim.c` / `kcenon` |
| `salus.framing` | 순수 Salus `mllp_wrap_str`/`mllp_unwrap_str`, RAII `FrameBuf`(`new_buf_raii`, `FramingError`, NUL 차단), 스레드 안전 MLLP/DICOM PDU C ABI | `framing_shim.c` / `kcenon` |
| `salus.db` | RAII `DbHandle`(`open_wal_raii`, `open_wal_exclusive_raii`, 빈 문자열 `Some("")`을 반환하는 `get`, `count`, `begin`, `commit`, `rollback`, 스레드별 TLS fetch·snapshot 격리, `DbError`, NUL 차단), 단일 프로세스 배타 POSIX WAL 잠금(`open_wal_exclusive`, `err_locked` = `-9`), SQLite3 WAL 트랜잭션·내구 멱등 저널(`journal_*`) | `sqlite_shim.c` / `kcenon` |
| `salus.pool` | RAII `WorkerPool`(`create_raii`, `PoolError`), 우선순위 네이티브 CPU 워커 풀 핸들 API | 런타임 / `kcenon` |
| `salus.audit` | RAII `AuditLog`(`open_raii`, `AuditError`, NUL 차단 `-7`), 선형 비복사 `DecisionRef` / `PendingDecisionRef`(`decide`, `decide_emergency`, `PendingAudit` 응급 경로 전용 제한을 강제하는 `apply_decision`, `apply_emergency_decision`, `CL-28` 게이트), SHA-256 롤링 해시 체인(`#SALUS_AUDIT_V2`), 외부 HMAC-SHA256 체크포인트 서명·검증(`write_checkpoint`, `verify_with_checkpoint`, `CL-54`) | `observability_shim.c` / `kcenon` |
| `salus.log` | RAII `OpLog`(`open_raii`, `LogError`, NUL 차단 `-7`), 분리된 운영 로그 및 상한이 있는(bounded) 메트릭(`counter_*`, `try_counter_get`, `hist_*`) | `observability_shim.c` / `kcenon` |

## 실행 엔진 호환성 매트릭스 (3-엔진 16종 vs. 네이티브 FFI 8종)

3-엔진 동등성 검증(`salus test --engines=both`) 기준으로 `stdlib/salus/`의 24개 모듈은 다음 두 실행 클래스로 정확히 나뉩니다:

| 구분 | 모듈 수 | 대상 모듈 | AST / MIR 인터프리터 동작 |
|---|---|---|---|
| **3-엔진 지원 (순수 Salus + 내장 런타임·`LiveIo`)** | **16종** | **순수 Salus (9종)**: `codec`, `collections`, `datetime`, `fhir`, `hl7`, `math`, `path`, `strings`, `workflow`<br>**내장 런타임 / `LiveIo` (7종)**: `cli`, `crypto`, `env`, `fs`, `json`, `net`, `tui` | AST(`salus run`), MIR VM(`salus run --engine mir`), LLVM 네이티브(`salus build`)에서 모두 동일하게 실행됩니다. `salus.crypto`와 `salus.json` 내장 훅은 컴파일러·네이티브 런타임(`Monocypher`·`SHA-256`, 단일 패스 네이티브 JSON 파서)에서 직접 동작합니다. |
| **네이티브 FFI (`extern "C"`) 기반** | **8종** | `audit`, `db`, `dicom`, `framing`, `http`, `log`, `pool`, `tls` | `salus build`(독립 C99 shim 또는 `--backend kcenon`)가 필요합니다. AST/MIR 인터프리터에서 `extern "C"` 함수를 호출하면 인자를 평가한 뒤 `[E_RUNTIME] extern "C" call ... requires native compilation (salus build)` 진단으로 fail-closed 종료합니다. 단 `framing`(`mllp_wrap_str`/`mllp_unwrap_str`)과 `http`(`parse_body_framed`/`parse_header`/`format_response`)의 순수 Salus 헬퍼는 3개 엔진에서 모두 동작합니다. |

## 더 읽을거리

- [언어 둘러보기](language.ko.md) · [현재 상태](status.ko.md) · [kcenon 런타임 ABI](../runtime/kcenon-runtime-abi.ko.md) · [임상 표준 라이브러리 경계 명세](../../spec/clinical-stdlib-boundaries.ko.md)
