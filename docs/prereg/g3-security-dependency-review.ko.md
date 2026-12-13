# G3 통신·운영 API 방어 검증 및 외부 의존성(SOUP) 검토 (이슈 #57)

> **언어**: [English](g3-security-dependency-review.md) | **한국어**

2026-12-10 기준 `develop`에서 G3 통신 파서(HL7·MLLP·FHIR), 네트워크(`std.net` TLS/mTLS), 운영자 경계 API(`med.ops`)의 데이터 흐름, 권한 경계, 외부 의존성(SOUP) 버전 및 결정적 퍼징·입력 검증 결과를 정리한다.

## 1. 데이터 흐름 및 신뢰 경계

| 구성 요소 | 진입 경로 | 검증·거부 경계 | 출력·부수 효과 |
|---|---|---|---|
| MLLP 프레이머 (`tools/med_hl7_fhir.py`, `review/m2-equivalence/salus_transport.py`) | 원시 바이트 스트림 (`\x0b...\x1c\r`) | 시작/종료 표지 누락(`E_MLLP_FRAME`), 1 MiB 초과 프레임, 제어 문자(`0x00`~`0x0c`, `0x0e`~`0x1f`, `0x7f`~`0x9f`), 미완성 프레임 즉시 거부 | UTF-8 HL7 페이로드 |
| HL7 v2 파서 (`tools/med_hl7_fhir.py`) | MLLP 언프레임 바이트 | 잘못된 UTF-8(`E_HL7_CHARSET`), `MSH` 누락·필드 12개 미만·`MSH-10` 빈 값(`E_HL7_MSH`) 즉시 거부 | 정규화 `Hl7Message`, ACK(`AA`/`AE`/`AR`·`CA`/`CE`/`CR`) |
| FHIR R4 클라이언트 (`tools/med_hl7_fhir.py`) | JSON 리소스·HTTP 응답 | 임의 깊이의 미등록 `modifierExtension` 재귀 거부(`E_FHIR_MODIFIER_EXT`, `CL-22`), 응답 유실 시 GET 재조회 복구 | 커밋된 `Patient` 리소스 |
| 네트워크·TLS 정책 (`tools/net_audit_policy.py`) | `TlsConfig`, 핸드셰이크 결과 | `SSLv3`/`TLSv1.0`/`TLSv1.1` 거부(`E_TLS_VERSION`), 양수 타임아웃 강제(`E_NET_TIMEOUT`, `CL-09`), 평문 예외 시 `RC-...` 토큰(`E_PLAINTEXT_RC`, `CL-49`) 및 PHI 평문 정책(`E_PHI_PLAINTEXT`) 강제, SOUP 식별자 필수(`E_TLS_SOUP`) | 인증된 TLS 1.3/1.2(mTLS) 연결 또는 명시 오류 |
| 운영자 경계 (`tools/med_core.py`, `tools/net_audit_policy.py`) | `OpsSession`, `MatchingConfig`, 텔레메트리 기록 | 세션 누락(`E_OPS_AUTH`), 만료(`E_OPS_EXPIRED`), RBAC 위반(`E_OPS_RBAC`), 미승인/버전 역행 설정 거부(`E_MATCH_*`), 감사·보안 채널 원시 PHI 거부(`E_PHI_CHANNEL`), SHA-256 해시 체인 변조 탐지 | 불변 감사 기록 및 승인된 구성 이력 |

## 2. 외부 의존성(SOUP) 및 TLS 구성 요소 목록

| 구성 요소 | 역할 | 기준 버전 / 식별자 | 검토 주기·보안 권고 SLA | 상세 근거 |
|---|---|---|---|---|
| TLS 구현 (선언 SOUP) | `std.net` TLS 1.3/1.2 및 mTLS | `rustls-0.23` (`TlsConfig.soup_library`) | 정기 90일 / 보안 권고 72시간 | `tools/net_audit_policy.py` (`tls_soup_inventory`) |
| 호스트 TLS 런타임 | 검증 환경 Python `ssl` 바인딩 | 실행 시 `ssl.OPENSSL_VERSION` 자동 기록 | CI 실행마다 JSON 아티팩트에 버전 기록 | `g3-defensive-fuzz.json` |
| AEAD 암호 (봉인 진단) | `salus seal`/`unseal` | Monocypher (저장소 내장, `docs/cpp-dependencies.md`) | 릴리스 전 버전·해시 고정 | [cpp-dependencies.md](../cpp-dependencies.md) |
| 로컬 영속 저널 | A01/게이트웨이 원자적 커밋 | SQLite 3 (표준 `sqlite3` 바인딩) | OS/런타임 보안 업데이트 추적 | [python-dependencies.md](../python-dependencies.md) |

## 3. 입력 검증·결정적 퍼징 실행 결과

- **실행 명령**:
  ```sh
  python3 -IB tests/prototype/test_g3_defensive_fuzz.py -v --report-json artifacts/g3-linux-x86-64/g3-defensive-fuzz.json
  ```
- **시드·규모**: 고정 시드 `20261210`, 파서당 무작위 변이 300회(MLLP 300회 + HL7 300회) + 구조적 적대 입력(1 MiB 초과 프레임, 제어 문자 5종, 1~7단계 중첩 FHIR `modifierExtension`, 금지 TLS 6종, 비양수 타임아웃, 위조 `RC-` 토큰, 만료·비인가 운영 세션, 감사 채널 PHI 주입 및 해시 변조).
- **결과**: 5/5 시험 스위트 통과, 처리되지 않은 예외·크래시·행 `0`건. `tools/verify.py`(`g3-defensive-fuzz` 빠른 검증 단계) 및 `.github/workflows/linux-x86-64-g3.yml`에 상시 연결해 모든 변경에서 재검증한다.
