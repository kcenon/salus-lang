# Salus IEC 62304 SOUP(Software of Unknown Provenance) 목록

> **언어**: [English](soup-inventory.md) | **한국어**

이 문서는 [G1 판정 패키지 §2.2](../docs/prereg/g1-decision-package.ko.md#22-누락-체크포인트-보완-항목)에 정의된 P3 착수 전 SOUP 목록 고정 체크포인트(이슈 `#36`)를 충족하기 위해 작성되었습니다. [docs/safety-manual.ko.md](../docs/safety-manual.ko.md) 및 [SECURITY.ko.md](../SECURITY.ko.md)에 명시된 **IEC 62304 §8.1.2** 및 **FD&C Act §524B** 수명주기 요건을 기준으로 Salus가 포함하거나 링크하는 모든 외부 구성 요소를 추적합니다.

> **적용 범위 구분**: Salus는 현재 적격성 평가 전 프로토타입 툴체인(`v0.2.0-alpha.4`, [`VERSION`](../VERSION) 기준)입니다. 아래 목록은 프로토타입 컴파일러, `libsalus_rt.a`(C++20 런타임 코어 `.cpp` 23개 + `monocypher.c`) 및 자동 링크되는 C99 런타임 shim 5종(`stdlib/salus/*_shim.c`), 선택형 `kcenon` C++20/C++23 어댑터(`--backend kcenon`), 검증 기준 도구가 사용하는 외부 구성 요소를 정리한 것이며, 실제 의료 소프트웨어 제조사는 배포 환경에서 최종 SOUP 적격성을 독립적으로 검증해야 합니다.

---

## 1. 저장소 내장(Vendored) C / C++ SOUP (`salus` 및 `libsalus_rt.a` 포함)

| 구성 요소 | 기준 버전 | 라이선스 | 저장소 경로 | 역할 및 안전 경계 | 알려진 이상 및 검증 현황 |
|---|---|---|---|---|---|
| **Monocypher** | `4.0.3` | `BSD-2-Clause OR CC0-1.0` | `compiler/prototype/third_party/monocypher/` | `.salrec` 실행 기록(`recording_file.cpp`)과 `salus seal` / `salus unseal` 봉인 진단(`cli_sbom.cpp`)을 위한 XChaCha20-Poly1305 AEAD 암호화, BLAKE2b, Argon2id(`19 MiB`, `t=3`, `p=1`, `SALDIAG3`) 키 파생 | `tests/prototype/test_cli_seal_diagnostics.py` 및 `tools/sealed_diag_drill.py`(`G4-SEALED-DRILL-2026-001`)로 검증하며 `docs/anomalies.ko.md` 기준 미해결 이상이 0건입니다. |
| **PicoSHA2** | `1.0.1` | `MIT` | `compiler/prototype/third_party/picosha2.h` | 리플레이 입력·소스 무결성 해시와 출처 메타데이터 계산을 위한 헤더 전용 SHA-256 구현(`replay_fingerprint.cpp`, `cli_sbom.cpp`) | 실행 기록 리플레이 테스트, `salus verify-binary`, `salus provenance`에서 교차 검증하며 미해결 이상이 0건입니다. |

---

## 2. 독립 C99 런타임 및 호스트 툴체인 SOUP (`기본값`)

| 구성 요소 | 기준 버전 | 라이선스 | 바인딩 / 경계 | 역할 및 안전 경계 | 통제 및 검증 참고 사항 |
|---|---|---|---|---|---|
| **OpenSSL** | `3.x` (호스트 런타임; `kcenon_network`용 정적 PIC `3.5.5` LTS) | `Apache-2.0` | `stdlib/salus/tls_http_shim.c` (`runtime/abi/salus_rt_net.h`), `kcenon` `network_system`·`logger_system` (`-lcrypto`) | `salus.tls`·`salus.http`를 위한 TLS 1.3(TLS 1.2 폴백), mTLS 피어 인증, HTTPS 전송 및 `logger_system` 관측 모듈이 링크하는 `libcrypto` (`_OPENSSL_cleanse`, `OSSL_PARAM`) | `SSLv3` / `TLSv1.0` / `TLSv1.1` 차단, 양수 타임아웃 강제(`CL-09`), 평문 예외 위험 통제 토큰 검증(`CL-49`)을 `tests/prototype/test_rt_tls_http_abi.py`에서 수행합니다. |
| **SQLite 3** | 호스트 OS `libsqlite3` (`3.x`) | `blessing` (`Public Domain`) | `stdlib/salus/sqlite_shim.c` (`runtime/abi/salus_rt_db.h`) | `salus.db` 및 `GatewayJournal`을 위한 트랜잭션 WAL(`PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL;`) 영속 저장 | 원시 SQLite WAL의 `SIGKILL` 크래시 복구를 `tests/prototype/test_rt_db_crash_recovery.py`에서 검증합니다(`CL-29` 주장은 C-STORE·격리·FHIR 종단 간 장애 주입 전까지 `spec/claims.ko.md`에서 `설계만` 유지). |
| **호스트 OS C/C++ 런타임 및 Clang/LLVM** | `glibc` / Darwin `libSystem`, `libstdc++` / `libc++`, Clang/LLVM `16+` | System / `Apache-2.0 WITH LLVM-exception` | `compiler/prototype/Makefile`, `compiler/prototype/codegen/native_build.cpp` | 네이티브 AOT IR 컴파일(`clang++`), 정적 링크(`libsalus_rt.a`), OS POSIX 소켓·스레드(`cpu_job_pool.cpp`, `live_io.cpp`) | 컴파일러 코어(`compiler/prototype/`)는 Python 및 외부 C++ 의존성 없이 표준 C++20으로 유지하며, CI는 `scripts/ci/pin_apt.sh` 및 `scripts/ci/pin_brew.sh`로 실행별 APT·Homebrew 패키지 버전 스냅샷을 기록하고 `--lockfile` 기반 APT 버전 고정을 선택 지원합니다. |

---

## 3. 선택형 `kcenon` C++20/C++23 런타임 어댑터 SOUP (`--backend kcenon`)

모든 `kcenon` 생태계 저장소는 `runtime/adapters/kcenon_ecosystem.json`에 중앙 선언되고 `runtime/adapters/kcenon.lock.json`에 SHA/트리가 고정되며, `runtime/abi/` 아래의 예외를 전파하지 않는 `extern "C"` 경계 뒤에서 정적 링크됩니다. 기본 추적 브랜치가 `develop`에서 `main`으로 전환되었으며(`#196`), `runtime/adapters/kcenon.lock.json`의 정확한 `commit_sha`·`tree_sha`·`tree_sha256`(`SHA-256(git_tree_sha1)`) 고정, `tools/kcenon_deps.py --verify-lock`의 작업 트리 청결(`git status --porcelain`) 확인, `compiler/prototype/frontend/project.cpp`의 엄격한 잠금 파일 검증, `salus sbom --kcenon-lock`·`salus provenance --kcenon-lock`으로 CycloneDX 1.5 SBOM 추적성을 확보합니다(`--ref develop` 또는 `SALUS_KCENON_REF=develop`는 상위 개발 브랜치 사전 검증 전용).

| 저장소 | 단계 | 라이선스 | 고정 브랜치 | 잠금 커밋 SHA (`kcenon.lock.json`) | 어댑터 / 헤더 경계 | 역할 및 상위 의존성 | 알려진 이상 |
|---|---|---|---|---|---|---|---|
| `common_system` | `R0` | `Apache-2.0 WITH LLVM-exception` | `main` | `8651ff632381e6b983f77718df803f41413beda1` | `runtime/adapters/CMakeLists.txt` | 모든 `kcenon` 어댑터가 공유하는 Tier-0 C++20 공통 유틸리티 계층 | `docs/anomalies.ko.md` 미해결 0건 |
| `thread_system` | `R1` | `Apache-2.0 WITH LLVM-exception` | `main` | `faf71e7adb9335bf74cb6eef8377527f75935dde` | `runtime/adapters/kcenon_thread_pool.cpp` (`runtime/abi/salus_rt_pool.h`) | 우선순위(`High`/`Normal`/`Low`) 기반 네이티브 CPU 워커 풀(`SALUS_USE_KCENON_THREAD=1`, `simdutf` 링크) | `docs/anomalies.ko.md` 미해결 0건 |
| `network_system` | `R2` | `Apache-2.0 WITH LLVM-exception` | `main` | `af72863806ee9d40ce3aac228f524e9aab748bcc` | `runtime/adapters/kcenon_network_adapter.cpp` (`runtime/abi/salus_rt_net.h`) | 비동기 TCP/IPv6, TLS 1.3/mTLS, HTTP/1.1 facade(`SALUS_USE_KCENON_NETWORK=1`, `OpenSSL >= 3.5` 필요) | `docs/anomalies.ko.md` 미해결 0건 |
| `container_system` | `R3` | `Apache-2.0 WITH LLVM-exception` | `main` | `5921120cacceff11dab382202d380711cfa08680` | `runtime/adapters/kcenon_container_adapter.cpp` (`runtime/abi/salus_rt_bytes.h`) | 유계 zero-copy/스트리밍 MLLP 및 DICOM UL PDU 바이너리 프레이밍(`SALUS_USE_KCENON_CONTAINER=1`) | `docs/anomalies.ko.md` 미해결 0건 |
| `database_system` | `R4` | `Apache-2.0 WITH LLVM-exception` | `main` | `c972d7daa0f912457b09463ad217c86ca2cb8363` | `runtime/adapters/kcenon_database_adapter.cpp` (`runtime/abi/salus_rt_db.h`) | SQLite WAL(`synchronous=FULL`) 기반 내구성 트랜잭션 저장소(`SALUS_USE_KCENON_DB=1`) | `docs/anomalies.ko.md` 미해결 0건 |
| `logger_system` | `R5` | `Apache-2.0 WITH LLVM-exception` | `main` | `f85813aa562beeaa5ec4d978b111ca023f6e8c60` | `runtime/adapters/kcenon_logger_monitoring_adapter.cpp` (`runtime/abi/salus_rt_observability.h`) | 해시 체인 감사 채널과 PHI 마스킹 운영 로그 분리 기록(`SALUS_USE_KCENON_LOGGER=1`, `OpenSSL` `libcrypto` 링크) | `docs/anomalies.ko.md` 미해결 0건 |
| `monitoring_system` | `R5` | `Apache-2.0 WITH LLVM-exception` | `main` | `71f0769bb309ad3be5d00505c57dbf954e03bce2` | `runtime/adapters/kcenon_logger_monitoring_adapter.cpp` (`runtime/abi/salus_rt_observability.h`) | 진단/PHI 로그와 분리된 지연 시간 히스토그램 및 지표 카운터(`SALUS_USE_KCENON_LOGGER=1`) | `docs/anomalies.ko.md` 미해결 0건 |
| `pacs_system` | `R6` | `Apache-2.0 WITH LLVM-exception` | `main` | `26cb90cc1ab8eeda2961f1b988aa7a684a7ff5d3` | `runtime/adapters/kcenon_pacs_bridge_adapter.cpp` (`runtime/abi/salus_rt_pacs.h`) | 스트리밍 DICOM Part 10 I/O, 한글 문자셋(`ISO_IR 192`), DIMSE, PS3.15 비식별화(`SALUS_USE_KCENON_PACS=1`, `ICU4C` 링크) | `docs/anomalies.ko.md` 미해결 0건 |
| `pacs_bridge` | `R6` | `Apache-2.0 WITH LLVM-exception` | `main` | `8c05d38c5dafc1e59d2e74dcdadd951b3a83797b` | `runtime/adapters/kcenon_pacs_bridge_adapter.cpp` (`runtime/abi/salus_rt_pacs.h`) | `C++23 (cxx_std_23)` HL7 `ORM^O01` to DICOM MWL workflow mapping (`SALUS_USE_KCENON_PACS=1`) | `docs/anomalies.ko.md` 미해결 0건 |

### 3.1 `--backend kcenon` 경로가 링크하는 전이 제3자 C/C++ SOUP

| 구성 요소 | 기준 버전 | 라이선스 | 바인딩 / 경계 | 역할 및 Fetch / 오프라인 통제 | 알려진 이상 |
|---|---|---|---|---|---|
| **ICU4C** | `74+` (호스트 `libicu-dev`) | `Unicode-3.0` | `pacs_system` / `salus_rt_kcenon_pacs` (`-licuuc -licudata`) | DICOM 문자셋 변환 및 다중 바이트 한글 문자열 처리(`ucnv_convert_*`). `SALUS_USE_KCENON_PACS=1` 활성 시에만 링크되는 호스트 시스템 라이브러리. | `docs/anomalies.ko.md` 미해결 0건 |
| **simdutf** | `5.2.5` (`kcenon.lock.json` `transitive_soup` 커밋 `81dab16` 고정 또는 `SALUS_ALLOW_SYSTEM_SIMDUTF=ON` 시 `find_package(simdutf 5.2.5 EXACT)` 호스트 패키지) | `Apache-2.0 OR MIT` | `thread_system` (`simdutf::validate_utf8`, `convert_utf32_to_utf8`) | `thread_system` 내부 UTF-8 / UTF-32 검증 및 변환. `runtime/adapters/CMakeLists.txt`는 시스템 패키지 사용 시 정확히 `5.2.5` 버전을 요구하며 `SALUS_ALLOW_FETCHCONTENT=OFF`(`FETCHCONTENT_FULLY_DISCONNECTED=ON`)를 기본값으로 적용해 명시적 허용 없이 비고정 원격 FetchContent 다운로드를 차단합니다. | `docs/anomalies.ko.md` 미해결 0건 |

---

## 4. 검증 및 정책 기준 구성 요소 (비런타임)

다음 구성 요소는 호스트 측 QA·검증 도구나 아키텍처 위협 모델에서만 사용하며, 독립 `libsalus_rt.a` 실행 파일에는 링크되지 않습니다:

| 구성 요소 | 기준 버전 | 역할 및 범위 | 위치 |
|---|---|---|---|
| **DCMTK / pynetdicom / pydicom** | DCMTK `3.6.9` | DICOM 상호운용성 교차 검증을 위한 독립 외부 SCU/SCP 및 데이터셋 검사 피어 | `tests/dicom/test_dcmtk.sh`, `tests/dicom/requirements.txt` |
| **simdutf (벤치마크 기준)** | `9.3.3` | 업스트림 `thread_system`과 함께 호스트 `review/thread-pool` 비교 측정 실행에서 링크되는 전이 의존성 | `review/thread-pool/CMakeLists.txt`, `docs/prereg/thread-pool-jobs.ko.md` |
| **CharLS (선택적 코덱 검증)** | `2.4.5+` | 무손실 JPEG-LS 디코더 선택 비교 바이너리(`CHARLS_SOURCE_DIR`, BSD-3-Clause); 명시적으로 제공한 구성에서만 링크 | `review/thread-pool/CMakeLists.txt`, `review/thread-pool/jpeg_ls_review.cpp` |

---

## 5. IEC 62304 §8.1.2 수명주기 및 이상 관리 규칙

| 거버넌스 통제 항목 | 활성 규칙 / 기준 근거 | 참조 문서 |
|---|---|---|
| **정기 검토 주기** | 목표 v1.x GA 정책: **90일**마다 SOUP 취약점·라이선스 검토 및 릴리스 태그 전 최신화. Pre-Alpha `develop`(bus factor = 1)에서는 **구속력 있는 SLA 없이 최선 노력(best-effort)** 으로 수행합니다. | [SECURITY.ko.md](../SECURITY.ko.md), [g3-security-dependency-review.ko.md](../docs/prereg/g3-security-dependency-review.ko.md) |
| **보안 권고 SLA** | 목표 v1.x GA 약정(v1.0 GA 인력 확보 조건): 취약점 접수 초기 확인 **48시간** 이내, SOUP 보안 권고 검토 **72시간** 이내, v1 최소 **3년** 보안 지원. 현재 Pre-Alpha `develop`에서는 **최선 노력 지원이며 구속력 있는 SLA가 없습니다**. | [SECURITY.ko.md](../SECURITY.ko.md), `tools/cvd_drill.py` |
| **SBOM 및 출처 결합** | 네이티브 `salus sbom --format cyclonedx\|spdx`(CycloneDX `1.5`·SPDX `2.3`) 단일 진실 원천(single source of truth)이 컴파일러·런타임·shim·SOUP의 SHA-256 해시, SPDX 라이선스, `salus:support_status`, `salus:eol_date`를 직접 기록합니다. | `compiler/prototype/cli/cli_sbom.cpp` |
| **알려진 이상 대장** | 컴파일러·런타임 이상 `ANO-001`–`ANO-012`는 이상 목록에 추적하며, `2026-12-13` 공식 종결 및 `2026-12-15` P1a 종료 승인 시 재확인을 완료했습니다. | [docs/anomalies.ko.md](../docs/anomalies.ko.md), [docs/prereg/p1a-exit-evidence.ko.md](../docs/prereg/p1a-exit-evidence.ko.md) |
| **현장 장애 및 봉인 진단 연습** | 동의(`--consent`) 강제, PHI 채널 차단(`[E_PHI]`), Monocypher AEAD 봉인, 변조·키 불일치 거부, 보관 만료(TTL) 차단을 `tools/sealed_diag_drill.py`(`G4-SEALED-DRILL-2026-001`)로 종단 간 검증합니다. | `tools/sealed_diag_drill.py`, [g4-decision-package.ko.md](../docs/prereg/g4-decision-package.ko.md) |
| **제품 제조사 검증 책임** | 도입 제조사는 `provenance.json`에 타깃 바이너리와 SOUP 해시를 고정하고, 배포 대상 환경에서 `tools/qualification_kit.py`를 실행하며, 자체 IEC 62304 / FD&C Act §524B 취약점 모니터링 체계를 유지해야 합니다. | [docs/safety-manual.ko.md](../docs/safety-manual.ko.md) §5 |
