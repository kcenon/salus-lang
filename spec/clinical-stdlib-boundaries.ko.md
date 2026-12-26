# 임상 표준 라이브러리 및 런타임 경계 명세

> **언어**: [English](clinical-stdlib-boundaries.md) | **한국어**

이 문서는 Issue #526에서 확정한 Salus 임상·시스템 표준 라이브러리(`stdlib/salus/`)와 C ABI 런타임 구현(`stdlib/salus/*_shim.c` 및 `runtime/adapters/kcenon_*.cpp`)의 기능·동시성·fail-closed 검증·테스트 경계를 정의합니다.

## 1. DICOM 및 PACS 브리지 (`salus.dicom`)

| 영역 | 보장 경계 | 범위 밖 / 호출자 책임 |
|---|---|---|
| **SCP 바인드 주소 지정** | `echo_scp_start_bind`, `store_scp_start_bind`, `store_scp_start_tls_bind`는 IPv4, 대괄호 IPv6(`[::1]`), 호스트명을 포함한 바인드 주소를 명시적으로 받으며, NUL 바이트(`-7`)와 제어문자·잘못된 대괄호 구문(`-1`)을 거부합니다. 기존 `*_start` 래퍼는 `"127.0.0.1"`에 바인드합니다. | 무설정 와일드카드 노출; LAN/WAN 바인드를 여는 호출자는 적절한 인터페이스 주소와 TLS 1.3 mTLS 인증서를 선택해야 합니다. |
| **상한이 있는(bounded) SCP 동시성** | 수락 루프는 들어오는 각 TCP/TLS 연결(association)을 `SALUS_PACS_MAX_SCP_CONCURRENCY`(`16`) 상한 내의 분리(detached) 워커 스레드로 분배합니다. 한도를 넘은 연결은 즉시 닫히며, `scp_stop`은 `wake_fd`로 대기 중인 소켓 폴링을 깨우고 accept 스레드를 join한 뒤 모든 활성 워커 종료를 기다린 다음 `SSL_CTX`와 디스크립터를 해제합니다. | 무제한 동시 연결 풀; 16개 이상의 동시 임상 연결이 필요한 배포는 외부 로드 밸런서나 kcenon 어댑터 확장을 사용해야 합니다. |
| **단일 패스 C-STORE 인코딩 및 비덮어쓰기 보관** | `scu_c_store_impl`은 먼저 A-ASSOCIATE로 수락된 Transfer Syntax를 협상한 뒤 협상 결과(Explicit VR LE 또는 Implicit VR LE)에 맞춰 데이터셋을 단일 패스로 인코딩합니다. `store_scp`는 임시 파일 `fsync`·원자적 하드 `link`·상위 디렉터리 `fsync`로 Part 10 파일을 저장하며, 동일 파일이 이미 있으면(`EEXIST`) SHA-256을 대조해 동일 재전송만 상위 디렉터리 `fsync` 후 멱등 성공으로 처리하고 내용이 다르면 기존 파일을 보존한 채 DIMSE `0xC001`(`status_error_unable_to_process`)로, 파일시스템·디렉터리 `fsync` 등 I/O 오류(하드 링크 미지원 저장소 포함)는 기존 보관 파일을 보존한 채 DIMSE `0xA700`(`status_refused_out_of_resources`)로 거부해 재시도가 안전하게 완료될 수 있게 합니다. | 독립 C99 shim 내부의 이중 인코딩 폴백, 하드 링크 미지원 파일시스템, 또는 압축 Transfer Syntax 변환(transcoding). |
| **Transfer Syntax 및 픽셀 코덱** | `pacs_bridge_shim.c`와 `kcenon_pacs_bridge_adapter.cpp`는 비압축 Explicit VR Little Endian 및 Implicit VR Little Endian 입출력, Part 10 메타 헤더 검증, PS3.15 Basic Profile 비식별화를 지원합니다. | 압축 픽셀 데이터 코덱(JPEG Baseline/Lossless, JPEG 2000, HTJ2K, RLE)은 독립 C99 shim 범위 밖이며 외부 또는 kcenon 코덱 파이프라인이 필요합니다. |
| **퍼징 적용 범위** | `tests/fuzz/pacs_bridge_fuzz.cc`는 Part 10 파싱, PS3.15 비식별화, OpenSSL 메모리 BIO 핸드셰이크/X.509 파싱, 메모리 내 Upper Layer `A-ASSOCIATE-AC` 및 데이터셋 span 파서(`SALUS_ENABLE_PACS_FUZZ_HOOKS`)를 함께 실행합니다. | libFuzzer 대상 내부에서의 실제 TCP 소켓 퍼징. |

## 2. 데이터베이스 저널 및 KV 동시성 (`salus.db`)

- **스레드별 fetch·snapshot 격리**: `salus_rt_db_kv_fetch`와 `salus_rt_db_journal_snapshot_pending`은 조회 값과 스냅샷 행을 핸들 키와 함께 호출 스레드 전용 상태(`SalusDbTlsState` / `thread_local DbTlsState`)에 저장해, 동일 핸들을 공유하는 스레드들이 서로의 읽기 버퍼를 덮어쓰지 않도록 격리합니다. `salus_sqlite_close` 호출 시 호출 스레드의 해당 핸들 캐시도 즉시 정리합니다.
- **슬롯 단위 I/O 락 및 close 장벽**: DB 핸들 슬롯은 슬롯별 락으로 I/O를 동기화하고 진행 중 연산 수를 추적해 `close`가 진행 중 호출이 끝날 때까지 대기하도록 하여 공유 핸들에서의 use-after-close를 방지합니다.
- **빈 문자열 존재 표현 (`DbHandle::get`)**: `DbHandle::get(&self, key)`는 `get_checked`로 위임하여 키가 존재하되 값이 빈 문자열인 경우 `Some("")`를 반환하지만, 키 부재(`Ok(None)`)와 조회·입력 오류(`Err(DbError)`)는 모두 `None`으로 반환합니다. 키 부재와 DB·입력 오류를 구분해야 하는 호출자는 `get_checked`를 사용해야 합니다.
- **단일 프로세스 배타 WAL 잠금 (`open_wal_exclusive` / `open_wal_exclusive_raii`)**: `salus_rt_db_open_wal_exclusive`는 `:memory:`·빈 경로·NUL 경로를 거부(`SALUS_DB_ERR_INVALID = -1` 또는 `-7`)하고, `<path>.lock`에 논블로킹 POSIX `fcntl(F_SETLK, F_WRLCK)` 쓰기 잠금을 획득하며, `open` 이전 `stat`으로 동일 프로세스 활성 슬롯의 device/inode를 먼저 검사해 기존 핸들의 `fcntl` 잠금을 풀지 않으면서 `SALUS_DB_ERR_LOCKED`(`-9`)를 반환합니다.

## 3. TLS · HTTP 및 Safety Class A TCP (`salus.tls`, `salus.http`, `salus.net`)

| 모듈 | 계약 경계 | 근거 / 오류 의미론 |
|---|---|---|
| **`salus.net`** | 의도적으로 `#![safety_class(A)]`를 유지합니다. | 암호화되지 않은 평문 TCP 소켓과 원시 정수 상태 코드를 노출하므로, Class B 의료 모듈은 raw TCP 대신 `salus.tls`, `salus.http`, `salus.dicom`을 사용해야 합니다. |
| **`salus.tls` 바이너리 및 검사 I/O** | `write_bytes` / `write_bytes_hex`는 NUL을 포함한 임의 바이트(`0..255`)를 전송합니다. 스레드별 16진수 버퍼로 원시 바이트를 보존하여 `read_bytes`는 `Result<Vec<i32>?, TlsError>`를, `read_bytes_hex`는 `Result<str?, TlsError>`를 반환합니다. `read_str_checked` / `TlsStream::read_checked`는 `Ok(Some(text))`, 정상 EOF(`Ok(None)`), 타임아웃(`-2`), 잘못된 UTF-8 / EOF 절단(`SALUS_NET_ERR_UTF8 = -11`), TLS/IO 오류(`-6`)를 구분합니다. | 기존 `read_str`은 타임아웃·EOF·오류를 모두 `""`로 돌려주며 하위 호환 용도로만 유지됩니다. |
| **`salus.http` keep-alive 조기 완료** | 클라이언트 요청 루프(`http_request_impl`, `https_request_impl`)는 `http_response_framing_complete`로 프레이밍을 점진 검사해 헤더와 선언된 `Content-Length`, chunked 종료자(`0\r\n...\r\n`), 또는 본문 없는 상태(`HEAD`/`204`/`304`)가 완료되면 HTTP/1.1 keep-alive 소켓의 서버측 EOF를 기다리지 않고 즉시 반환합니다. | 지속 연결 clinical FHIR/REST 서버에서 인위적인 타임아웃 지연을 막으면서 RFC 9112 smuggling 및 잘못된 chunk 차단을 유지합니다. |
| **`https_request_profile`** | 명시적 `tls_profile` 인자로 `0`(TLS 1.3 최소, 기본) 또는 `1`(레거시 임상 서버용 TLS 1.2 최소)을 선택하며 NUL 및 헤더 제어문자·공백 검사를 적용합니다. | `https_request` / `https_request_ex`의 TLS 1.3 기본값을 약화시키지 않고 엔드포인트별로만 TLS 1.2를 허용합니다. |
| **`salus.http` RAII 래퍼** | 이동 전용 `HttpResponse`(`~HttpResponse()` 소멸자가 스코프 종료·패닉 정리 시 0보다 큰 핸들을 자동 닫기, `request_raii`·`https_request_raii`·`request_ex_raii`·`https_request_ex_raii`·`https_request_profile_raii`의 `Result<HttpResponse, HttpError>` 반환). 평문 `request_raii` / `request_ex_raii`는 Class B `[E_PHI]` 차단을 동일하게 적용합니다. | 조기 오류 반환 시 응답 버퍼 누수를 방지하면서 하위 호환 원시 핸들 API를 함께 유지합니다. |

## 4. 임상 파싱 · 암호화 · TUI 텍스트 경계

- **`salus.fhir`**:
  - `validate_base_r4_resource`는 명시적으로 지원하는 기본 리소스(`Patient`, `Observation`, `ImagingStudy`) 외의 타입에 대해 `"ERR_BASE_UNSUPPORTED_RESOURCE_TYPE"`를 반환해 fail-closed로 동작합니다.
  - `FhirPatientPhi`, `patient_to_phi`, `parse_patient_phi`는 환자 식별자와 인적 정보(`id`, `family`, `given`, `birth_date`)를 `Phi<str>` / `Phi<str>?`로 감싸며 `modifierExtension`을 거부합니다.
  - `Unverified<T>`(`unverified<T>(value)`)는 `.verify(checked, reason)`을 명시적으로 통과할 때까지 외부 페이로드(`inner: T`)를 비공개로 격리하며(거짓 시 `E_FHIR_UNVERIFIED`), `WriteOutcome`(`Committed`·`Rejected`·`Uncertain`)과 `classify_http_write`는 5xx·타임아웃·무응답을 불확정 상태로 보존합니다(`CL-53`).
- **`salus.hl7`**:
  - `parse`는 출력 가능 공백 제외 ASCII MSH-1 바이트(`33..=126`), MSH-1과 구분되는 상호 상이한 MSH-2 4바이트, 닫힘 구분자(`b8 == b3`)를 검증하며, `build_ack_at`·`build_ack`는 기본 및 비기본(non-default) MSH-1/MSH-2 구분자가 라우팅·제어 필드에 혼입되면 fail-closed 거부합니다.
  - `Hl7Message::charset()`은 `MSH-18`의 첫 번째 반복 값을 공백 제거 후 추출하며, `is_utf8_compatible_charset()`은 비어 있거나 없는 `MSH-18`, `ASCII`, `UNICODE UTF-8`, `UTF-8`, `UNICODE`(대소문자 무관)를 허용하고 `8859/1`, `KS X 1001` 등 비-UTF-8 문자셋에 대해서는 `false`를 반환합니다.
  - `Hl7Message::order_groups()`는 반복 `OBR` 세그먼트를 후속 `OBX` 관찰 항목 및 뒤따르는 `NTE` 주석과 묶어 `Hl7OrderGroup` 목록으로 반환하며(`OBR`/`ORC`/`PID` 전환 시 그룹 분리), `OBR` 이전의 `OBX`는 기존 `observations()`로 계속 조회할 수 있습니다.
  - `Hl7ErrDetail`, `is_valid_err_severity`(`E`·`W`·`I`·`F`), `build_ack_with_err`·`build_ack_with_err_at`는 구조화된 `ERR` 세그먼트(`ERR-2` 위치, `ERR-3` 코드, `ERR-4` 심각도, `ERR-8` 이스케이프된 진단 메시지)를 생성하고 잘못된 심각도 및 구분자·제어문자 인젝션을 차단합니다.
- **`salus.tui`**:
  - `buffer_draw_text`는 `is_attachable_combining_cp`를 통해 비제어 결합 부호, NFD 한글 자모 중·종성(`U+1160..U+11FF`), 이형 선택자를 직전 셀(`x_limit` 마지막 열 직후 포함, 셀당 `<= 32`바이트 상한)에 결합하고, C0/C1 제어 문자와 ZWSP/ZWJ/LRM/RLM(`U+200B..U+200F`), 양방향 제어(`U+202A..U+202E`, `U+2060..U+206F`), BOM(`U+FEFF`)은 제거합니다.
- **`salus.workflow` 및 `salus.audit`**:
  - `salus.workflow`는 순수 3-엔진(`#![safety_class(B)]`)으로 유지되며 [`spec/gateway-transitions.ko.md`](gateway-transitions.ko.md) §2에 따라 `GatewayState`(기존 12개 상태 + 흡수(absorbing) 폐기 상태 `Done`의 13-상태 FSM; `is_gateway_terminal`은 `Withdrawn`·`Unarchivable`·`Done`을 종료로 판정하며, `DeadLetterQueue`·`Withdrawn`·`Unarchivable`에서의 `HumanDecision -> Done` 폐기는 `has_initiation_marker`와 무관하게 허용하고 `GatewayJob`에 보관소 반영 이력이 없어 택한 보수적 시제품 제한으로 `PendingReceipt`·`Quarantined`·`PendingAudit`·`Linked`·`NeedsCorrection`에서 `HumanDecision -> Done` 직접 전이는 `has_initiation_marker`가 설정된 경우 거부), `GatewayEvent`(10-이벤트), `gateway_step`(양방향 `redecide_flagged` 강제, 근거 없는 `Sending`의 `ResultSuccess -> Done` 직접 전이 거부, 그리고 `PendingAudit + HumanDecision` 직접 전이를 거부하여 `PendingDecisionRef` 기반 `salus.audit::apply_emergency_decision` 경로를 강제), 그리고 철회·보관 부재 확인 시 폐기 완료를 수행하는 `gateway_step_withdrawal_success(job, is_withdrawal_decision, archive_confirmed_none)`를 제공합니다([`spec/gateway-transitions.ko.md`](gateway-transitions.ko.md) §2 및 주석 ⑦·⑪·⑰).
  - `salus.audit`는 비공개 필드의 선형 비복사 `DecisionRef`와 `PendingDecisionRef`를 제공하며, `decide`(PHI 없는 감사 로그를 먼저 기록) 또는 응급 경로 `decide_emergency`(사용 불능 감사 로그에 선행 기록 없이 생성)로 발급해 `apply_decision`(응급 전용 `PendingAudit` 및 개시 마커가 있는 직접 `-> Done` 폐기 거부) / `apply_emergency_decision`에서 단 한 번 소비하도록 강제합니다(`CL-28` 시제품 경계).

## 5. 검증 및 커버리지 경계

| 스위트 / 도구 | 실제 검증 대상 | 명시적 비주장 범위 |
|---|---|---|
| [`tests/dicom/test_mpps_acceptance.py`](../tests/dicom/test_mpps_acceptance.py) | 순수 Salus 3-엔진 MPPS N-CREATE / N-SET 상태 머신 오라클 | DIMSE 네트워크 소켓 또는 디스크 I/O 없음 |
| [`tests/prototype/test_fhir_r5_acceptance.py`](../tests/prototype/test_fhir_r5_acceptance.py) | 순수 Salus 3-엔진 R4 대 R5 버전 협상 및 차이 규칙 | HTTP/TLS 전송 또는 외부 FHIR 서버 호출 없음 |
| [`tests/prototype/test_fhirpath_acceptance.py`](../tests/prototype/test_fhirpath_acceptance.py) | 순수 Salus 3-엔진 3값 논리 및 유계(bounded) FHIRPath 평가 | 원격 용어 서버 조회 또는 네트워크 I/O 없음 |
| [`tests/prototype/test_volume_3d_acceptance.py`](../tests/prototype/test_volume_3d_acceptance.py) | 순수 Salus 3-엔진 3D 기하 계산 및 LPS/RAS 방향 변환 | 압축 DICOM 픽셀 디코딩 또는 파일 I/O 없음 |
| `tests/prototype/test_rt_{pacs_bridge,tls_http,db_crash_recovery}*.py` | 실제 루프백 TCP/TLS/SQLite WAL 및 C ABI·kcenon 동등성 | 합성 루프백 인증서 및 합성 페이로드 전용 |
| `tools/coverage.py --with-shims` / `--shims-only` | `shim_sanitizer_harness.c`를 이용한 5개 C99 stdlib 심의 LLVM 소스 기반 줄·분기 커버리지 | `--with-shims` 미지정 시 컴파일러 C++ 합계와 분리 유지 |
