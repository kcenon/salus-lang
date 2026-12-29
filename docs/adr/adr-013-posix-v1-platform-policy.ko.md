# ADR-013: v0.x/v1 POSIX 전용 지원 타깃 정책 및 Windows 제외 경계

> **언어**: [English](adr-013-posix-v1-platform-policy.md) | **한국어**

- **상태**: 채택됨 (작성자 결정; 시제품 및 v1 범위 — 단독 메인테이너 `kcenon`, `clinical_regulatory_ready: false`, `v1_release_ready: false`)
- **일자**: 2026-12-20
- **추적 이슈**: [#479](https://github.com/kcenon/salus-lang/issues/479) · [#490](https://github.com/kcenon/salus-lang/issues/490) · [#89](https://github.com/kcenon/salus-lang/issues/89)

## 배경

이슈 [#490](https://github.com/kcenon/salus-lang/issues/490)은 컴파일러 드라이버, 네이티브 코드 생성기, C99 shim, 선택형 `kcenon` 어댑터 및 GitHub Actions CI 전반의 크로스 플랫폼 실태를 점검했습니다.

1. **빌드 불가 및 미지원 Windows 호스트 경로**:
   - `compiler/prototype/native_text.cpp`는 POSIX 전용 API(`arc4random_buf`, `getrandom`, `/dev/urandom`, `<fcntl.h>`, `<unistd.h>`)를 직접 호출합니다.
   - `compiler/prototype/native_build.cpp`(`posix_spawnp`, `open`, `pwrite`, `pread`, `lstat`, `chmod`, `fchmod`, `dlopen`), `live_io.cpp`, `io_reactor.cpp`(`kqueue`/`epoll`/`poll`), `recording_file.cpp`, `mir_debug.cpp`, `git_history.cpp`, `cli_pkg.cpp`, `stdlib/salus/*_shim.c` 5종(POSIX 소켓, pthread 뮤텍스, `umask`/`open`), 그리고 모든 `runtime/adapters/` C++20 어댑터는 POSIX 실행 환경을 전제로 작성되어 있습니다.
   - `compiler/prototype/CMakeLists.txt`는 Windows 시스템 라이브러리(`bcrypt.lib`, `ws2_32.lib`)를 링크하지 않으며, `native_build.cpp`의 `#ifdef _WIN32` 스텁은 `build`, 네이티브 `run`/`test`, 네이티브 REPL에서 모두 예외를 던집니다.
   - `compiler/prototype/mir_llvm.cpp`는 MSVC SEH(`__CxxFrameHandler3`)나 COFF 규약이 아니라 Itanium C++ 예외 unwind(`@__gxx_personality_v0`)를 생성합니다.
   - Windows CI 러너가 0개이며, 단독 메인테이너(`bus factor = 1`) 체제에서 POSIX와 Win32/SEH 이중 툴체인을 동시에 유지하는 것은 안전성·런타임 검증 역량을 분산시킵니다.
2. **비대칭적 POSIX CI 검증 범위**:
   - Linux x86-64(`ubuntu-24.04`)는 전체 회귀·새니타이저 스위트를 실행하고 `release-multiplatform.yml`은 3종 아카이브를 생성했지만, `ci-matrix.yml`의 `macos-latest`는 2개 명령 스모크 테스트만 수행했습니다.

## 검토한 선택지

### 선택지 A: v1 이전 네이티브 Windows(Win32 + SEH) 전면 이식
파일 서술자·리액터·프로세스 생성 계층을 Win32 HANDLE 기반으로 재작성하고, C99 shim 5종의 POSIX 소켓/pthread를 포팅하며, `mir_llvm.cpp` SEH 방출·MSVC `kcenon` 빌드·Windows CI를 구축합니다.

- **장점**: 가상화 없이 Windows `.exe`를 직접 생성할 수 있습니다.
- **단점**: `v0.2.0-alpha.1` 안정화 전 단독 메인테이너(`bus factor = 1`) 조건에서 예외 unwind·샌드박스·CSPRNG·TLS/DICOM C shim 검증 위험이 과도하게 커집니다.

### 선택지 B: 명시적 POSIX 전용 v0.x/v1 경계 및 fail-closed 진단 채택 (선택)
지원되는 3개 POSIX 타깃 트리플을 v0.x/v1 공식 지원 대상으로 명문화하고, macOS arm64 회귀 범위(`safety-pr`·`test_cli.py`·5종 C99 shim ASan/UBSan)와 `ubuntu-24.04` 및 타깃 승인 CI의 플랫폼별 실행 경계를 명확히 분리하며, Windows 호스트/타깃에 대해서는 CMake·전처리기·CLI `--target` 단계에서 즉시 fail-closed로 차단하고 네이티브 Windows 지원은 [#89](https://github.com/kcenon/salus-lang/issues/89)로 이연합니다.

## 결정

**선택지 B(명시적 POSIX 전용 v0.x/v1 플랫폼 경계)**를 채택합니다.

1. **v0.x / v1 공식 지원 네이티브 타깃**:
   - `x86_64-unknown-linux-gnu` (Linux x86-64 — 1차 임상 배포 및 전체 CI 검증 타깃)
   - `aarch64-unknown-linux-gnu` (Linux arm64 — 4종 타깃 승인, Docker 멀티 아키텍처, 릴리스 CI 타깃)
   - `aarch64-apple-darwin` (macOS arm64 — `safety-pr`, `test_cli.py`, 5종 C99 shim ASan/UBSan, 4종 타깃 승인, 릴리스 CI 타깃)
2. **미지원 타깃 (fail-closed 차단)**:
   - Windows 호스트 및 타깃 트리플(`*-windows-*`, MSVC, MinGW, Cygwin)은 Salus v0.x 및 v1.0에서 **공식 미지원**입니다.
   - `compiler/prototype/CMakeLists.txt`, `runtime/adapters/CMakeLists.txt`, `compiler/prototype/native_text.cpp`는 `WIN32`/`_WIN32` 빌드 시 즉시 오류(`FATAL_ERROR`/`#error`)로 중단합니다.
   - `salus build --target`(`native_build.cpp`)과 `salus emit-llvm --target`(`mir_llvm.cpp`)은 Windows/MSVC/MinGW/Cygwin 트리플 입력 시 `ADR-013` 및 지원 POSIX 타깃 3종을 명시하여 거부합니다.
   - 비-Windows 실험용 POSIX 크로스 트리플(예: `riscv64-unknown-linux-gnu`)은 기존과 같이 `emit-llvm` 방출을 허용하고 `build`에서 타깃 런타임 누락을 보고하여 [#89](https://github.com/kcenon/salus-lang/issues/89) 확장 경로를 유지합니다.
3. **Windows 워크스테이션 개발자 안내**:
   - Windows 환경 사용자는 **WSL2** 또는 공식 Linux **Docker / Dev Container** 이미지(`linux/amd64`, `linux/arm64`)를 사용합니다.
4. **플랫폼별 CI 검증 범위 명시 (동등성 과장 배제)**:
   - `ubuntu-24.04` (`Linux-x86_64`): 1차 전체 게이트(`safety-pr`, `test_cli.py`, `safety-pr-sanitizers` + `detect_leaks=1`, TSan/MSan/`prototype-quality`, `prototype-lint`, G3/G3b 워크플로, `vscode-vsix` + `editor.cjs`).
   - `Darwin-arm64` 검사는 검토한 같은 저장소의 `develop` 대상 PR과 `develop`에서 `main`으로 올리는 PR에서 일회성 로컬 macOS 가상 머신 세 대를 사용합니다. 첫 번째는 기본 빌드, 타깃 승인, `safety-pr`, `test_perf_guarantees.py`, CLI, 5종 C99 shim ASan/UBSan(`detect_leaks=0`), 네이티브 REPL을 검사합니다. 나머지 두 대는 라이브 연동과 패키지 검사를 맡습니다. `macos-arm64-target-approval.yml`은 소유자가 게시한 현재 병합 후보의 결과와 삭제 확인을 검증합니다. 호스팅 macOS는 `v*` 태그를 푸시할 때 릴리스 산출물 생성에만 사용합니다.
   - `ubuntu-24.04-arm` (`Linux-aarch64`): 4종 `linux-arm64-target-approval.yml`, `docker-multiarch.yml`, `release-multiplatform.yml`을 실행하며, `safety-pr`, `test_cli.py`, 컴파일러 새니타이저, PR VSIX 시험은 실행하지 않습니다.

## 결과

- Windows 대상 CMake 구성, 컴파일러 빌드 및 `--target` CLI 호출이 불명확한 헤더·링크 실패나 불완전한 스텁 실행 대신 명확한 `ADR-013` 안내와 함께 즉시 fail-closed 차단됩니다.
- 향후 네이티브 Windows나 베어메탈 타깃을 추가할 때는 [#89](https://github.com/kcenon/salus-lang/issues/89) 하위의 독립 타깃 적격성 검증(unwind·shim 포함)이 필요합니다.
