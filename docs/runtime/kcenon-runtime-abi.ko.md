# Salus 네이티브 런타임 C ABI 및 `kcenon` 생태계 통합

> **언어**: [English](kcenon-runtime-abi.md) | **한국어**

이 문서는 Salus 언어 툴체인(`compiler/prototype`)과 `kcenon` C++20 생태계 사이의 런타임 전용 통합 경계를 정의한다(GitHub 이슈 `#196`에서 추적).

## 아키텍처 경계

Salus 컴파일러 코어(`parse`, `engine`, `ownership`, `mir_*`, 결정적 재생)는 외부 의존성이 전혀 없는 표준 C++20 기반의 독립 구성을 유지한다. 모든 외부 런타임 백엔드는 `runtime/abi/` 아래의 평탄하고 예외 없는(exception-free) C ABI 헤더 뒤에 위치한다:

```text
[Salus Application / Hospital Gateway]
        |  import salus.{pool, tls, http, framing, db, audit, log, dicom}
        v
[Layer 1: stdlib/salus/*.sal]       -- Salus ownership, Phi<T>, timeout safety boundary
        |  extern "C" (opaque integer handles, flat status codes, no C++ unwind)
        v
[Layer 2: runtime/abi/salus_rt_*.h] -- Stable C99/C++20 runtime ABI
        |
        +--> Standalone default shims (libsalus_rt.a + stdlib/salus/*_shim.c)
        +--> Opt-in kcenon C++20 adapters (runtime/adapters/kcenon_*.cpp)
```

## 런타임 C ABI 표면

| 단계 | C ABI 헤더 | Salus 표준 라이브러리 | 독립 기본 구현 | 선택적 `kcenon` 어댑터 |
| --- | --- | --- | --- | --- |
| R1 | `runtime/abi/salus_rt_pool.h` | `stdlib/salus/pool.sal` | `compiler/prototype/native_rt_pool.cpp` | `runtime/adapters/kcenon_thread_pool.cpp` (`SALUS_USE_KCENON_THREAD=1`) |
| R2 | `runtime/abi/salus_rt_net.h` | `stdlib/salus/tls.sal`, `stdlib/salus/http.sal` | `stdlib/salus/tls_http_shim.c` (OpenSSL 3) | `runtime/adapters/kcenon_network_adapter.cpp` (`SALUS_USE_KCENON_NETWORK=1`) |
| R3 | `runtime/abi/salus_rt_bytes.h` | `stdlib/salus/framing.sal` | `stdlib/salus/framing_shim.c` | `runtime/adapters/kcenon_container_adapter.cpp` (`SALUS_USE_KCENON_CONTAINER=1`) |
| R4 | `runtime/abi/salus_rt_db.h` | `stdlib/salus/db.sal` | `stdlib/salus/sqlite_shim.c` (SQLite3 WAL) | `runtime/adapters/kcenon_database_adapter.cpp` (`SALUS_USE_KCENON_DB=1`) |
| R5 | `runtime/abi/salus_rt_observability.h` | `stdlib/salus/audit.sal`, `stdlib/salus/log.sal` | `stdlib/salus/observability_shim.c` | `runtime/adapters/kcenon_logger_monitoring_adapter.cpp` (`SALUS_USE_KCENON_LOGGER=1`) |
| R6 | `runtime/abi/salus_rt_pacs.h` | `stdlib/salus/dicom.sal` | `stdlib/salus/pacs_bridge_shim.c` | `runtime/adapters/kcenon_pacs_bridge_adapter.cpp` (`SALUS_USE_KCENON_PACS=1`) |

## 브랜치 추적(`develop` 기본값 -> `main` 전환) 및 SOUP 프로비넌스

모든 `kcenon` 생태계 저장소는 `runtime/adapters/kcenon_ecosystem.json`에 중앙 선언되며 `tools/kcenon_deps.py`가 해석한다:

- **Pre-v1 기본값**: `"default_ref": "develop"` — 모든 어댑터는 대응하는 `kcenon` 저장소의 `develop` 브랜치를 추적한다.
- **`main`으로 전환(릴리스)**:
  - CLI: `python3 tools/kcenon_deps.py --release` 또는 `--ref main`
  - 환경 변수: `SALUS_KCENON_REF=main`
  - 영구 전환: `runtime/adapters/kcenon_ecosystem.json`의 `"default_ref"`를 `"develop"`에서 `"main"`으로 변경하고 IEC 62304 SOUP SBOM/프로비넌스 추적성(`salus sbom`, `salus.lock`)을 위해 정확한 커밋 SHA를 고정한다.

## `kcenon` 런타임 어댑터 빌드 및 정적 링크

`tools/kcenon_deps.py`를 사용하여 소스를 가져오고(기본값 `develop`, 릴리스용 `--release` / `--ref main` / `SALUS_KCENON_REF=main`) `runtime/adapters/CMakeLists.txt`로 정적 아카이브를 빌드한다:

```bash
# Build any combination of kcenon runtime static adapters:
python3 tools/kcenon_deps.py --fetch --build \
  --adapter pool --adapter container --adapter observability \
  --adapter database --adapter network --adapter pacs

# Switch all adapters to main for release verification:
python3 tools/kcenon_deps.py --release --fetch --build --adapter pool
```

이 명령은 각 저장소의 고정된 `commit_sha`와 `salus build -o <bin> --link-arg ... <main.sal>`에 전달할 정확한 `link_args` 목록을 담은 JSON을 출력한다. 6개 도메인 전체를 다루는 실링크 통합 테스트는 `tests/prototype/test_kcenon_live_link.py`에 있다.

## 횡단 불변식

1. **`extern "C"` 경계에서 C++ 예외 완전 차단**: 모든 어댑터는 모든 C++ 예외를 포착해 음수 평탄 상태 코드로 변환한다.
2. **기본 독립형 `libsalus_rt.a`**: 외부 라이브러리 없이 빌드되므로 CI, 크로스 컴파일 및 결정적 재생에 영향을 주지 않는다.
3. **의료 안전 보장**: `CL-04`(운영 로그에 평문 PHI 금지), `CL-09`(필수 네트워크 타임아웃), `CL-10`(감사와 로그 채널 분리), `CL-29`(중복 외부 효과 없는 `SIGKILL` 크래시 복구)가 C ABI 경계에서 강제되고 시험된다.
