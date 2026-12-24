# ADR-014: 컴파일러 6계층 모듈화 및 표준 CMake install/CPack 패키징

> **언어**: [English](adr-014-compiler-layered-modularization.md) | **한국어**

- **상태**: 채택됨 (Phase C 아키텍처 개선 — [#525](https://github.com/kcenon/salus-lang/issues/525))
- **일자**: 2026-12-21
- **추적 이슈**: [#525](https://github.com/kcenon/salus-lang/issues/525) · [#516](https://github.com/kcenon/salus-lang/issues/516)

## 배경

Phase C 개선(`#525`) 이전에는 `compiler/prototype/` 아래 `third_party`를 제외한 114개의 `.cpp`/`.hpp` 파일이 단일 평면 디렉터리에 혼재되어 있었으며, `compiler/prototype/CMakeLists.txt` 역시 단일 `SALUS_COMPILER_LIB_SOURCES` 목록으로 빌드되고 `GNUInstallDirs` 기반 `install()` 및 `CPack` 패키징 규칙이 없었습니다. 또한 `tools/lint.py`, `tools/coverage.py`, `tools/mutate.py`, `tests/unit/test_frontend.py` 등의 도구가 루트 단일 경로를 전제로 동작했습니다.

이러한 구조는 프런트엔드·타입 검사·MIR/리플레이·코드 생성·독립 런타임·CLI 계층 간 경계를 흐리게 만들며, 배포 패키징 역시 표준 CMake 설치 규칙 대신 수동 복사 스크립트에 의존하게 했습니다.

## 결정

`compiler/prototype/` 내부를 6개의 아키텍처 계층 디렉터리로 분리하고, 계층별 CMake `OBJECT` 라이브러리 및 표준 `GNUInstallDirs` + `CPack` 패키징 규칙을 도입합니다.

1. **6계층 디렉터리 구조 (`compiler/prototype/`)**:
   - `frontend/` (22개): 렉서·파서·syntax AST·포매터·프로젝트/모듈 로더·단위/스칼라 범위·공간 타입·에디터 탐색·추적 링크.
   - `typeck/` (13개): 정적 분석기·소유권/NLL 검사기·패턴 완전성·AST 인터프리터·타입/선언/호출 검사기.
   - `mir/` (22개): MIR 정의·MIR lowering·MIR VM·중단점/디버거/핫리로드 인터페이스·결정론적 `.salrec` 기록/리플레이/스케줄 테이프.
   - `codegen/` (4개): LLVM IR 생성(`mir_llvm.cpp`, `mir_llvm_support.*`) 및 네이티브 빌드/링커 드라이버(`native_build.cpp`).
   - `runtime/` (33개; ADR-016에서 `native_rt_exec.cpp`가 퇴역하기 전 최초 분할 당시 34개): 협력적 스케줄러 및 CPU 작업 풀·stackless 실행기·I/O 리액터·`live_io`·스칼라 I/O·침투형 참조/동기화/기록/텍스트 프리미티브·`native_rt_pool.cpp`.
   - `cli/` (20개; `git_history.{cpp,hpp}` 추가 전 최초 분할 당시 18개): `main.cpp`·REPL·LSP·test/trace/impact/recording/pkg/SBOM CLI 및 Git 이력 도구.
   - 루트에는 `version.hpp`, `CMakeLists.txt`, `Makefile`, `third_party/`만 남깁니다.

2. **빌드 시스템 및 패키징 일관성**:
   - `compiler/prototype/Makefile`은 `tools/coverage.py` 및 `tests/unit/test_frontend.py`가 파싱하는 단일 줄 파일명 목록(`SOURCES`, `RT_SOURCES`)을 유지하면서 `VPATH := frontend:typeck:mir:codegen:runtime:cli`와 `INC_FLAGS`를 추가했습니다.
   - `compiler/prototype/CMakeLists.txt`는 6개 계층을 각각의 `OBJECT` 라이브러리(`salus_frontend_obj`, `salus_typeck_obj`, `salus_mir_obj`, `salus_codegen_obj`, `salus_runtime_support_obj`, `salus_cli_obj`)로 컴파일해 `salus_compiler_lib`와 `salus`(`cli/main.cpp`)를 구성하며, 독립 정적 런타임 `salus_rt`를 유지합니다.
   - `native_build.cpp` 및 `modules.cpp`의 탐색 경로에 맞춘 `GNUInstallDirs` `install()` 규칙(`bin/salus`, `lib[64]/salus/libsalus_rt.a`, `share/salus/stdlib/salus`, `share/salus/runtime/abi`, 라이선스 고지)과 `VERSION` 기반 `CPack` `TGZ` 구성을 추가했습니다.

3. **도구·테스트·CI 호환성 유지**:
   - `tools/lint.py`, `tools/coverage.py`, `tools/mutate.py`, `tools/verify.py`, `tools/product_fuzz_evidence.py`, fuzz/G2 테스트 및 CI 워크플로(`prototype-lint.yml`, `fuzz-nightly.yml`)를 6계층 구조에 맞게 갱신했습니다.
   - `tests/prototype/test_cli_cross_target.py`에 CMake `install` 프리픽스에서 독립 네이티브 빌드를 검증하는 `test_cmake_install_prefix_builds_and_runs_standalone` 회귀 테스트를 추가했습니다.

## 결과

- 사용자 CLI 동작이나 Make 워크플로를 변경하지 않고 컴파일러 각 계층의 책임을 디렉터리 및 CMake 타깃 단위로 명확히 분리했습니다.
- `cmake --install` / `CPack`으로 설치된 배포 트리에서도 `bin/` + `lib[64]/salus/` + `share/salus/` 경로가 `native_build.cpp`와 `modules.cpp`의 기본 해석 경로와 직접 일치합니다.
