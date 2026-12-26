# Salus 네이티브 런타임 C ABI 및 `kcenon` 생태계 통합

> **언어**: [English](kcenon-runtime-abi.md) | **한국어**

이 문서는 Salus 언어 툴체인(`compiler/prototype`)과 `kcenon` C++20/C++23 생태계 사이의 런타임 통합 경계를 정의합니다.

## 아키텍처 경계

Salus 컴파일러 코어(`parse`, `engine`, `ownership`, `mir_*`, 결정론적 리플레이)는 외부 의존성이 전혀 없는 표준 C++20 기반의 독립 구성을 유지합니다. 모든 외부 런타임 백엔드는 `runtime/abi/` 아래의 flat하고 예외를 전파하지 않는(exception-free) C ABI 헤더 뒤에 위치합니다:

![런타임 브리지 아키텍처: 독립 C99 shim vs 선택형 kcenon C++20 어댑터](../images/diagrams/runtime-abi-layers.ko.svg)

| 비교 기준 | 독립 C99 shim (`기본값`) | 선택형 `kcenon` C++20/C++23 어댑터 (`--backend kcenon`) |
|---|---|---|
| **정적 아카이브** | `libsalus_rt.a`(C++20 런타임 코어 소스 23개 + `monocypher.c`) + 자동 컴파일 `stdlib/salus/*_shim.c` 5종 | 정적 어댑터 아카이브 6종(`libsalus_rt_kcenon_{pool,container,observability,db,net,pacs}.a`) + 생태계 아카이브(`runtime/adapters/kcenon_*.cpp`, 전역 C++20 + `pacs_bridge` C++23) |
| **외부 C++ 의존성** | 외부 C++ 의존성 0개 (OpenSSL `3.0+` / SQLite3 C 라이브러리만 사용) | `kcenon` 9개 저장소 (`common`, `thread`, `container`, `database`, `network`, `logger`, `monitoring`, `pacs_system`, `pacs_bridge`, `network`는 OpenSSL `>= 3.5` 필요) |
| **빌드·링크 방식** | `make -C compiler/prototype` 시 자동 빌드 | Python 호출 없는 C++20 프리픽스 자동 해석(`--kcenon-prefix` / `SALUS_KCENON_PREFIX` / `.salus-build/kcenon-build`) |
| **적합 용도** | 오프라인 CI 재현 빌드, 크로스 컴파일, 결정론적 `.salrec` 리플레이 | `kcenon` C++20 스레드 풀·로거·DB·PACS 브리지와의 정적 통합 배포 |

## 런타임 C ABI 표면 (`runtime/abi/` 헤더 9종)

| 단계 | C ABI 헤더 | Salus 표준 라이브러리 / 역할 | 독립 기본 구현 | 선택형 `kcenon` 어댑터 |
| --- | --- | --- | --- | --- |
| R1 | `runtime/abi/salus_rt_pool.h` | `stdlib/salus/pool.sal` | `compiler/prototype/runtime/native_rt_pool.cpp` | `runtime/adapters/kcenon_thread_pool.cpp` (`SALUS_USE_KCENON_THREAD=1`) |
| R2 | `runtime/abi/salus_rt_net.h` | `stdlib/salus/tls.sal`, `stdlib/salus/http.sal` | `stdlib/salus/tls_http_shim.c` (OpenSSL `3.0+`) | `runtime/adapters/kcenon_network_adapter.cpp` (`SALUS_USE_KCENON_NETWORK=1`, OpenSSL `>= 3.5`) |
| R3 | `runtime/abi/salus_rt_bytes.h` | `stdlib/salus/framing.sal` | `stdlib/salus/framing_shim.c` | `runtime/adapters/kcenon_container_adapter.cpp` (`SALUS_USE_KCENON_CONTAINER=1`) |
| R4 | `runtime/abi/salus_rt_db.h` | `stdlib/salus/db.sal` (`salus_rt_db_open_wal_exclusive` · `SALUS_DB_ERR_LOCKED = -9` 포함) | `stdlib/salus/sqlite_shim.c` (SQLite3 WAL + POSIX `fcntl` 잠금) | `runtime/adapters/kcenon_database_adapter.cpp` (`SALUS_USE_KCENON_DB=1`) |
| R5 | `runtime/abi/salus_rt_observability.h` | `stdlib/salus/audit.sal`, `stdlib/salus/log.sal` | `stdlib/salus/observability_shim.c` | `runtime/adapters/kcenon_logger_monitoring_adapter.cpp` (`SALUS_USE_KCENON_LOGGER=1`) |
| R6 | `runtime/abi/salus_rt_pacs.h` | `stdlib/salus/dicom.sal` | `stdlib/salus/pacs_bridge_shim.c` | `runtime/adapters/kcenon_pacs_bridge_adapter.cpp` (`SALUS_USE_KCENON_PACS=1`) |
| R6 (문자셋) | `runtime/abi/salus_rt_ksx1001.h` | KS X 1001 (`ISO 2022 IR 149`) BMP 변환 도우미 | `pacs_bridge_shim.c`에서 직접 포함 | `runtime/adapters/kcenon_pacs_bridge_adapter.cpp` |
| 공통 | `runtime/abi/salus_rt_sha256.h` | 공용 FIPS 180-4 SHA-256 및 RFC 2104 HMAC-SHA256 | 독립 C99 shim·컴파일러 코어에서 직접 포함 | `kcenon_logger_monitoring_adapter.cpp`, `kcenon_pacs_bridge_adapter.cpp` |
| 내장 | `runtime/abi/salus_rt_crypto.h` | `stdlib/salus/crypto.sal`(BLAKE2b·SHA-256·HMAC·CSPRNG·XChaCha20-Poly1305 AEAD·`ct_eq`) | `compiler/prototype/runtime/native_text.cpp` (`libsalus_rt.a` + `monocypher.c`) | 내장 `libsalus_rt.a` C ABI 공유(별도 어댑터 불필요) |

## 브랜치 추적(`main` 기본값·SHA 고정) 및 SOUP 출처 증명(Provenance)

모든 `kcenon` 생태계 저장소는 `runtime/adapters/kcenon_ecosystem.json`에 중앙 선언되고 `runtime/adapters/kcenon.lock.json`에 SHA/트리가 고정되며 `tools/kcenon_deps.py`가 해석합니다:

- **기본 릴리스 고정**: `"default_ref": "main"` — 모든 어댑터는 대응하는 `kcenon` 저장소의 `main` 브랜치를 추적하며, IEC 62304 SOUP SBOM/출처 추적성(`salus sbom`, `salus provenance`)을 위해 `runtime/adapters/kcenon.lock.json`에 정확한 `commit_sha` 및 `tree_sha`/`tree_sha256`을 고정합니다.
- **상위 개발 브랜치 임시 전환**(`develop` 또는 사용자 지정 ref 사전 테스트):
  - CLI: `python3 tools/kcenon_deps.py --ref develop`
  - 환경 변수: `SALUS_KCENON_REF=develop`

## `kcenon` 런타임 어댑터 빌드 및 정적 링크

`salus build --backend kcenon`은 Python을 전혀 호출하지 않고 **C++20 네이티브로 사전 빌드된 `kcenon` 정적 아카이브를 해석·링크**합니다(`compiler/prototype/codegen/native_build.cpp`). 어댑터 빌드 프리픽스는 다음 우선순위로 찾습니다:

1. `salus build` CLI의 `--kcenon-prefix DIR` 옵션
2. `SALUS_KCENON_PREFIX` 환경 변수
3. 저장소 내부 `.salus-build/kcenon-build` (`--sanitize-native` 지정 시 `.salus-build/kcenon-build-asan` 우선)
4. 독립 설치 경로의 `<stdlib-root>/kcenon`

프리픽스 안에 `salus-kcenon-links.v1` 매니페스트(`tools/kcenon_deps.py --build`가 자동 생성)가 있으면 사전 해석된 아카이브 경로와 링크 플래그를 그대로 사용하며, `tools/kcenon_deps.py` 없이 `runtime/adapters/CMakeLists.txt`로 직접 빌드한 순수 CMake 프리픽스에 대해서도 C++20에서 `.a` 아카이브를 직접 탐색해 링크합니다.

`tools/kcenon_deps.py`는 오프라인·CI 환경의 소스 취득(`main` 기본값, `kcenon.lock.json` 고정 재현 빌드 시 `--use-lock runtime/adapters/kcenon.lock.json` 필수, 상위 개발 브랜치 사전 테스트용 `--ref develop` 또는 `SALUS_KCENON_REF=develop`) 및 CMake 부트스트랩 보조 도구로만 사용됩니다:

```bash
# kcenon 런타임 정적 어댑터 조합 사전 빌드:
python3 tools/kcenon_deps.py --fetch --build \
  --adapter pool --adapter container --adapter observability \
  --adapter database --adapter network --adapter pacs

# kcenon.lock.json의 잠금 커밋으로 고정 취득 및 빌드:
python3 tools/kcenon_deps.py --fetch --use-lock runtime/adapters/kcenon.lock.json --build --adapter pool

# 사전 빌드된 프리픽스를 지정해 Python 없이 네이티브 바이너리 링크:
salus build --backend kcenon --kcenon-prefix /path/to/kcenon-build -o app main.sal
```

6개 도메인 전체를 다루는 live-link 통합 테스트는 `tests/prototype/test_kcenon_live_link.py`에, Python 없는 프리픽스 해석 테스트는 `tests/prototype/test_build_autolink.py`에 있습니다. Linux에서 `network` 어댑터를 빌드하려면 `OPENSSL_ROOT_DIR`로 `OpenSSL >= 3.5`를 지정해야 합니다(예: `scripts/ci/install_openssl35.sh`로 설치하는 정적 OpenSSL 3.5.5 LTS).

## 공통 불변식

1. **`extern "C"` 경계에서 C++ 예외 전파 완전 차단**: 모든 어댑터는 C++ 예외를 내부에서 포착해 단순한 음수 오류 코드로 변환합니다. 문자열을 반환하는 AEAD 보조 함수(`native_text.cpp`의 `salus_rt_crypto_aead_*`) 역시 `extern "C"` 내부에서 모든 C++ 예외를 포착하고 음수 길이와 길이가 양수인 널 associated-data·평문 포인터를 거부해(`ad == nullptr && ad_len == 0`은 빈 AD로 허용, 봉인 실패 시 `""`, 개봉 입력/할당 실패 시 `"0:invalid_input"` / `"0:oom"` 반환) 호출 간 스레드 로컬 평문 버퍼를 소거합니다.
2. **결정론적 종료 정리 및 유계 future 회수 (`ADR-015`)**: 정상(비워커) 프로세스 종료 시 6개 `kcenon` 어댑터 모두 함수 지역 정적 레지스트리 소멸자에서 열린 핸들을 정리하며(스레드 풀·TLS 핸들·PACS 서버는 LIFO `std::atexit` 핸들러로 전역 런타임 종료 전에 우선 정리), `kcenon_thread_pool.cpp`와 독립 런타임 `native_rt_pool.cpp` / `CpuJobPool` 모두 풀 워커 스레드 자신이 `std::exit`를 호출한 경우(예: `spawn_parallel` 작업의 스택 풀기 중 이중 패닉) 자기 자신에 대한 join 교착을 막기 위해 레지스트리 소멸을 건너뛰며, 자기 자신의 워커 스레드에서 호출된 `salus_rt_pool_destroy` 및 `CpuJobPool::try_shut_down`을 `SALUS_RT_ERR_INVALID` / `false`로 거부하고 2단계 레지스트리 종료(배출된 모든 풀을 먼저 중지·join한 뒤 슬롯 객체 해제)를 수행하며 비자기(non-own) `salus_rt_pool_destroy` 호출에서는 슬롯 참조를 유지한 채 워커 스레드를 동기적으로 join해 동시 조회 워커가 소멸 후 풀에 접근하지 않도록 보장합니다. `CpuJobPool`은 `salus_rt_pool_wait`로 완료된 `kcenon::thread` job future를 회수해 무제한 누적을 방지합니다.
3. **독립 기본 라이브러리 `libsalus_rt.a`**: 외부 라이브러리 없이 빌드되므로 CI, 크로스 컴파일, 결정론적 리플레이에 영향을 주지 않습니다.
4. **의료 안전 경계와 주장 상태**: `CL-09`(필수 연산별 네트워크 타임아웃; 동기 연결 `getaddrinfo()` 및 P3 목표 유휴·keepalive 타이머 제외)는 `spec/claims.ko.md` 기준 `증거 확보(프로토타입 범위)` 상태입니다. 프로토타입 C ABI 경계 테스트에서는 로그 마스킹(`CL-04` 설계 목표), 감사·로그 채널 분리(`CL-10` 설계 목표), 원시 SQLite WAL `SIGKILL` 크래시 복구(`CL-29` 설계 목표)를 함께 검증하지만, `CL-04`·`CL-10`·`CL-29` 주장은 전체 언어·제품 종단 간 검증 완료 전까지 `설계만(Design only)` 상태를 유지합니다.
