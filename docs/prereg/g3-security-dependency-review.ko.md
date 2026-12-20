# G3 통신·운영 API 방어 검증 및 외부 의존성(SOUP) 검토 (이슈 #57)

> **언어**: [English](g3-security-dependency-review.md) | **한국어**

`#531` 반영 기준(2026-12-10 초안 갱신)에서 G3 통신 파서(`salus.framing`·`salus.hl7`·`salus.fhir`), TLS/HTTP 네트워크(`salus.tls`·`salus.http`), 관측성·감사 경계(`salus.audit`)의 데이터 흐름, 신뢰 경계, 외부 의존성(SOUP) 버전 및 제품 libFuzzer/ABI 입력 검증 결과를 정리한다. 비제품 `med.ops` RBAC·`med.alert`·환자 매칭 모델은 `#516`/`#531`에서 제거되었다([model-sim-retirement.md](../verification/model-sim-retirement.md)).

## 1. 데이터 흐름 및 신뢰 경계

| 구성 요소 | 진입 경로 | 검증·거부 경계 | 출력·부수 효과 |
|---|---|---|---|
| MLLP 프레이머 (`stdlib/salus/framing.sal`, `framing_shim.c`) | 원시 바이트 스트림 (`\x0b...\x1c\r`) | 시작/종료 표지 누락, 1 MiB 초과 프레임, 삽입된 `0x0B`/`0x1C` 및 내장 NUL(`0x00`), 제어 문자, 미완성 프레임 즉시 거부 | 검증된 UTF-8 HL7 페이로드 |
| HL7 v2 파서 (`stdlib/salus/hl7.sal`) | MLLP 언프레임 바이트 | 잘못된 UTF-8, `MSH` 누락·필드 수 오류·`MSH-10` 빈 값 즉시 거부 | 정규화 `Hl7Message`, ACK(`AA`/`AE`/`AR`·`CA`/`CE`/`CR`) |
| FHIR R4 클라이언트 (`stdlib/salus/fhir.sal`) | JSON 리소스·HTTP 응답 | 임의 깊이의 미등록 `modifierExtension` 재귀 거부(`CL-22`), 응답 유실 시 GET 재조회 복구 | 커밋된 `Patient` 리소스 |
| 네트워크·TLS 정책 (`stdlib/salus/tls.sal`, `tls_http_shim.c`) | `TlsConfig`, TLS 핸드셰이크 / HTTP 클라이언트 | TLS 1.2 미만(`profile_tls12_min` 및 TLS 1.0 ClientHello) 거부, 양수 타임아웃 강제(`CL-09`), mTLS 유효 CA·클라이언트 인증서 검증(`CL-49`), Class B 평문 금지 강제 | 인증된 TLS 1.3/1.2(mTLS) 연결 또는 명시 오류 |
| 감사·안전 경계 (`stdlib/salus/audit.sal`, `observability_shim.c`, 컴파일러 안전 등급 검사기) | 감사 기록 및 Salus 진단 | 디스크 기록 전 원시 PHI·비밀·제어 구분자(`[E_PHI]`) 거부, SHA-256 해시 체인 변조 탐지, Class B 소스 평문 우회 차단 | 불변 해시 체인 감사 기록 |

## 2. 외부 의존성(SOUP) 및 TLS 구성 요소 목록

| 구성 요소 | 역할 | 기준 버전 / 식별자 | 검토 주기·보안 권고 SLA | 상세 근거 |
|---|---|---|---|---|
| TLS 구현 | `salus.tls`·`salus.http` TLS 1.3/1.2 및 mTLS | OpenSSL `3.x` ([soup-inventory.ko.md](../../spec/soup-inventory.ko.md) 및 `salus sbom` 추적) | 정기 90일 / 보안 권고 72시간 | `stdlib/salus/tls_http_shim.c`, `tests/prototype/test_rt_tls_http_abi.py` |
| 호스트 TLS·런타임 출처 | 제품 퍼징 근거 및 빌드 SOUP 추적 | 빌드마다 `salus sbom` 및 `g3-defensive-fuzz.json`에 기록 | CI 실행마다 JSON 아티팩트에 버전 기록 | `g3-defensive-fuzz.json`, `tools/product_fuzz_evidence.py` |
| AEAD 암호 (봉인 진단) | `salus seal`/`unseal` | Monocypher (저장소 내장, `docs/cpp-dependencies.md`) | 릴리스 전 버전·해시 고정 | [cpp-dependencies.md](../cpp-dependencies.md) |
| 로컬 영속 저널 | A01/게이트웨이 원자적 커밋 | SQLite 3 (표준 `sqlite3` 바인딩) | OS/런타임 보안 업데이트 추적 | [python-dependencies.md](../python-dependencies.md) |

## 3. 제품 퍼징·입력 검증 실행 결과

- **실행 명령**:
  ```sh
  python3 -IB tests/prototype/test_g3_product_fuzz.py -v --report-json artifacts/g3-linux-x86-64/g3-defensive-fuzz.json
  ```
- **범위**: `tools/product_fuzz_evidence.py`를 통해 실제 C99/Salus 제품 libFuzzer/드라이버 대상(`framing`, `sal_framing`, `sal_hl7`, `sal_fhir`, `tls_http`, `observability`)을 실행하고, `tests/prototype/test_stdlib_medical_modules.py`·`tests/prototype/test_rt_tls_http_abi.py`·`tests/prototype/test_rt_framing_abi.py`·`tests/prototype/test_rt_observability_abi.py`의 구조적 적대 입력 검증을 함께 수행합니다.
- **결과**: 제품 퍼징 대상 전체가 미처리 예외·새니타이저 오류·크래시·행 `0`건으로 통과합니다. `tools/verify.py`(`g3-product-fuzz`) 및 `.github/workflows/linux-x86-64-g3.yml`에 상시 연결해 모든 변경에서 재검증한다.
