# Salus의 C·C++ 의존성

> **언어**: [English](cpp-dependencies.md) | **한국어**

Salus 프로토타입의 컴파일러와 실행 엔진은 C++20으로 구현되어 있습니다. 소스에서 빌드하려면 C++20 컴파일러와 표준 라이브러리, C99 컴파일러, GNU Make 3.81 이상, 정적 아카이브 도구 `ar`가 필요합니다. 빌드된 `salus` 바이너리로 정적 검사·포매팅·AST·MIR 실행을 수행할 때는 C·C++ 컴파일러를 호출하지 않습니다. Salus 소스를 네이티브 코드로 빌드하거나 네이티브 REPL을 시작할 때는 Clang 드라이버가 필요합니다. [프로토타입 빌드 정의](../compiler/prototype/Makefile) · [네이티브 빌드 구현](../compiler/prototype/codegen/native_build.cpp)

![저장소 4계층 언어 및 툴체인 격리 경계](images/diagrams/repo-language-boundary.ko.svg)

## 컴파일러와 런타임

파싱, 소유권 검사, 단위 계산, AST 평가, MIR lowering과 MIR 가상 머신이 모두 C++로 구현되어 있습니다. 입력으로 받는 프로그램은 Salus 소스입니다. [문법 분석](../compiler/prototype/frontend/parse.cpp) · [소유권 검사](../compiler/prototype/typeck/ownership.cpp) · [단위 계산](../compiler/prototype/frontend/units.cpp) · [AST 평가](../compiler/prototype/typeck/engine.cpp) · [MIR lowering](../compiler/prototype/mir/mir_lower.cpp) · [MIR 가상 머신](../compiler/prototype/mir/mir_vm.cpp)

`make -C compiler/prototype`는 `CXX`로 C++20 소스를 컴파일하고 `CC`로 Monocypher의 C 소스를 컴파일합니다. `CXX`는 C++20을 지원하는 `clang++` 또는 `g++`를 사용할 수 있습니다. Makefile은 C++ 컴파일과 링크에 `-pthread`를 사용하며 Linux에서는 컴파일러의 공유 라이브러리 로더를 위해 `-ldl`을 추가합니다. 산출물은 CLI `build/salus`와 생성 프로그램용 정적 런타임 `build/libsalus_rt.a`입니다. 배포된 실행 파일에는 대상 운영체제와 CPU에 맞는 시스템 및 C++ 런타임이 필요합니다. [빌드와 링크 규칙](../compiler/prototype/Makefile)

- **표준 라이브러리와 운영체제 API**: CPU 워커 풀은 C++ 표준 라이브러리의 스레드·뮤텍스·조건 변수를 사용합니다. 실시간 TCP와 파일 입출력은 POSIX 소켓과 파일 API를 사용합니다. 네이티브 빌드와 REPL은 지원되는 POSIX 호스트(macOS·Linux)에서 실행되며, [ADR-013](adr/adr-013-posix-v1-platform-policy.ko.md)에 따라 네이티브 Windows 호스트 및 `*-windows-*` 타깃은 네이티브 빌드·테스트·REPL 경로에서 fail-closed로 차단됩니다. [워커 풀 구현](../compiler/prototype/runtime/cpu_job_pool.cpp) · [TCP와 파일 입출력](../compiler/prototype/runtime/live_io.cpp) · [네이티브 실행 구현](../compiler/prototype/codegen/native_build.cpp)
- **저장소에 포함된 서드파티 소스**: Monocypher 4.0.3(C99, BSD-2-Clause 또는 CC0-1.0)은 `.salrec`의 XChaCha20-Poly1305 인증 암호화에 사용됩니다. 헤더 온리 라이브러리인 PicoSHA2 1.0.1(MIT)은 리플레이 입력과 연결된 소스의 SHA-256 해시(fingerprint)를 계산합니다. 두 소스가 저장소에 포함되어 있어 별도로 내려받거나 공유 라이브러리를 설치할 필요가 없습니다. [Monocypher 소스와 고지](../compiler/prototype/third_party/monocypher/monocypher.c) · [기록 파일 구현](../compiler/prototype/mir/recording_file.cpp) · [PicoSHA2 헤더](../compiler/prototype/third_party/picosha2.h) · [배포 고지](../THIRD-PARTY-NOTICES.txt) · [해시 검증 구현](../compiler/prototype/mir/replay_fingerprint.cpp)
- **Git을 사용하는 기능**: `salus trace --impact`는 커밋된 소스 버전을 비교하기 위해 `PATH`의 `git`을 호출합니다. [Git 호출 구현](../compiler/prototype/cli/git_history.cpp) · [영향 분석 사용법](usage.ko.md#커밋-사이의-변경-영향-분석하기)

## Clang을 호출하는 경로

| 작업 | 필요한 도구와 산출물 |
| --- | --- |
| `salus run --engine ast` 또는 `--engine mir`, 기본 REPL, AST 또는 MIR만 선택한 `salus test` | 빌드된 `salus` 실행 파일 단독으로 해석·실행합니다. |
| `salus emit-llvm` | Salus의 MIR 코드 생성기가 텍스트 LLVM IR을 출력합니다. LLVM 라이브러리 링크나 Clang 호출 없이 IR을 생성합니다. |
| `salus build`, 네이티브를 포함한 `salus test`, 프로젝트 `salus verify` | 호스트의 `clang++`(LLVM 16 이상 권장)가 IR을 컴파일하고 `salus` 실행 파일 옆의 `libsalus_rt.a`를 링크합니다. `SALUS_CLANGXX`로 드라이버 실행 파일을 지정할 수 있습니다. 생성된 프로그램은 해당 시스템 라이브러리로 실행됩니다. |
| `salus repl --engine native` | `clang++`가 시작·리로드·콘솔 식 평가에 사용할 공유 라이브러리를 만들고 REPL이 운영체제의 `dlopen`으로 적재합니다. 호출할 런타임 함수는 REPL 호스트가 제공하므로 이 경로에는 `libsalus_rt.a`가 필요하지 않습니다. |
| `salus build --sanitize-native` | `make sanitized-runtime`으로 같은 빌드 디렉터리에 `libsalus_rt_sanitized.a`를 먼저 만듭니다. 이 타깃도 `SALUS_CLANGXX` 또는 `clang++`를 사용합니다. 생성 LLVM 코드는 ASan으로, C++ 런타임은 ASan·UBSan으로 검사합니다. |
| `salus repl --engine native --sanitize-native` | REPL 호스트를 Clang의 ASan을 켜고 빌드하고 같은 Clang을 `SALUS_CLANGXX`로 사용합니다. macOS에서는 공유 라이브러리의 ASan 등록 해제를 돕는 C++ 소스도 생성해 함께 링크합니다. |

[CLI 구현](../compiler/prototype/cli/main.cpp) · [LLVM IR 생성기](../compiler/prototype/codegen/mir_llvm.cpp) · [네이티브 빌드·REPL 구현](../compiler/prototype/codegen/native_build.cpp) · [새니타이저 런타임 아카이브 빌드](../compiler/prototype/Makefile)

런타임을 호출하지 않는 프로그램은 `salus emit-llvm --no-salus-runtime`으로 얻은 IR을 Clang에서 아카이브 없이 직접 링크할 수 있습니다. macOS arm64에서 `quiet.sal`의 IR을 C 드라이버 `clang`으로 링크해 실행한 결과, 종료 코드 0을 반환했고 `otool -L`은 `libSystem.B.dylib`만 보고했습니다. 이 형태의 실행 파일에 `--record` 또는 `--embed-input`을 주면 운영체제 C 런타임을 사용해 이유를 알리고 종료 코드 2를 반환합니다. 입출력을 수행하는 `examples/reply_balance.sal`에 이 옵션을 주면 IR을 생성하지 않고 종료 코드 2를 반환합니다. [LLVM IR 직접 링크와 기록 범위](usage.ko.md#emit-llvm-출력을-직접-링크하기)

macOS arm64 빌드에서 외부 명령을 찾을 수 없는 빈 `PATH` 환경으로 `examples/prototype.sal`의 AST·MIR 및 미리 빌드한 네이티브 실행 파일을 실행했을 때 세 실행 엔진 모두 `1 g`, `0 mm`, `accepted`를 출력했고, MIR의 `examples/logic.sal` 테스트 2건도 통과했습니다. 같은 환경에서 기본 REPL과 네이티브 REPL 모두 `1 + 2`에 `3`을 반환했습니다(`salus`만 복사한 임시 디렉터리에서도 `SALUS_CLANGXX=/usr/bin/clang++` 지정 시 동일). `otool -L`은 컴파일러와 예제 실행 파일 모두에서 OS 기본 라이브러리(`libc++.1.dylib`, `libSystem.B.dylib`)만 보고했습니다. [실행 예제](../examples/prototype.sal) · [테스트 예제](../examples/logic.sal)

## DICOM·PACS와 영상 검증

- **DICOM 실습**: C-ECHO와 비압축 CT C-STORE, Study Root 조회·전송(C-FIND·C-MOVE·C-GET)의 Association 협상, DIMSE와 데이터셋 처리는 Salus 모듈에 구현되어 있습니다. C++ 런타임은 루프백 TCP, 바이트 버퍼, 파일 읽기와 게시 기능을 제공합니다. Salus끼리 AST·MIR로 송수신할 때는 기존 `salus`로 실행하고, 네이티브 모드에서는 송수신기를 Clang으로 빌드합니다. [DICOM 실습](../examples/dicom/README.ko.md) · [Association 구현](../examples/dicom/dicom/ul.sal) · [CT 저장 구현](../examples/dicom/dicom/storage.sal) · [런타임 입출력](../compiler/prototype/runtime/live_io.cpp)
- **독립 DICOM 피어**: DCMTK 3.6.9는 Docker 상호운용 실험에서 SCU·PACS 피어와 `dcmdump` 파일 검사기로 사용됩니다. 이 실험은 고정된 `dcmtk-docker` 리비전과 Salus용 빌드 컨테이너에서 실행합니다. 별도의 Python 피어 검증에는 pynetdicom과 pydicom을 사용합니다. Salus 실습용 빌드와 실행은 두 검증 환경 없이도 가능합니다. [독립 피어 실행 절차](../examples/dicom/README.ko.md#독립-피어와-양방향-검증) · [DCMTK 테스트 스크립트](../tests/dicom/test_dcmtk.sh) · [Python 요구 사항](../tests/dicom/requirements.txt)
- **CPU 워커 풀과 JPEG-LS 비교**: `review/thread-pool`의 별도 C++20 실행 파일은 CMake 3.20 이상과 `thread_system` 소스 체크아웃을 사용합니다. 기록된 재현 구성은 `thread_system`·`common_system` 커밋과 simdutf 9.3.3을 사용합니다. 선택적 JPEG-LS 비교는 CharLS 2.4.5 이상과 같은 아키텍처의 `libsalus_rt.a`를 추가로 링크합니다. 프로토타입의 CPU 워커 풀은 자체 구현(및 선택형 `kcenon` 어댑터)을 사용하며, 코덱 통합과 미니 PACS·DICOMweb은 제품 로드맵 범위입니다. [비교 도구 빌드 정의](../review/thread-pool/CMakeLists.txt) · [재현 방법](prereg/thread-pool-jobs.ko.md#재현-방법) · [코덱 실험](prereg/thread-pool-jobs.ko.md#jpeg-ls-프레임-복호화-비교) · [PACS와 코덱 계획](06-pacs-3d.ko.md)

## VS Code와 저장소 검증

- **VS Code 확장**: 대상 운영체제와 CPU에 맞는 VSIX 패키지에는 `salus`와 `libsalus_rt.a`가 포함됩니다. 린트, 코드 탐색, AST·MIR 실행과 MIR 디버거는 확장에 포함된 컴파일러를 사용합니다. 네이티브 빌드·테스트에는 로컬 또는 원격 확장 호스트의 `clang++`가 필요합니다. 경로는 `salus.native.clangPath`, `SALUS_CLANGXX`, `PATH` 순으로 결정됩니다. 확장을 소스에서 패키징하려면 Node.js 22 이상, npm과 프로토타입 빌드 도구가 필요합니다. 패키지 스크립트는 macOS·Linux의 arm64·x64 호스트에서 프로토타입을 빌드하고 확장 코드를 번들링한 뒤 VSIX를 만듭니다. [확장 사용 및 빌드 방법](../editors/vscode/README.ko.md) · [VSIX 패키징 구현](../editors/vscode/scripts/package.cjs)
- **테스트와 CI**: `make test`는 저장소 회귀 테스트를 실행하고, C++ 프론트엔드 단위 테스트는 같은 빌드의 목적 파일을 사용하며 네이티브 대조 테스트는 Clang을 호출합니다. `python3 tools/verify.py --full`에는 ASan·UBSan 지원 C++ 컴파일러, Clang, Git, Cargo·`rustc`, Node.js 22 이상이 필요합니다. Linux CI는 `develop`·`main` 대상 PR에서 ASan·UBSan, TSan·MSan, `kcenon` live-link 테스트 및 네이티브 G2 검사를 수행하며, macOS CI는 네이티브 REPL 리로드와 macOS arm64 live-link(및 `main` PR 및 수동 `workflow_dispatch` 기준 전체 회귀)를 검증합니다. 로컬에서도 동일 명령을 실행할 수 있습니다. [Make 테스트 대상](../compiler/prototype/Makefile) · [C++ 단위 테스트 러너](../tests/unit/test_frontend.py) · [전체 검증 사용법](usage.ko.md#한-번에-검증하기) · [프로토타입 CI](../.github/workflows/prototype-units.yml) · [Python 사용 범위](python-dependencies.ko.md)

프로토타입 C·C++ 코드베이스(`compiler/prototype/`, `runtime/adapters/`, `tests/`, `review/thread-pool/`)는 외부 의존성 없는 C++20 컴파일러, C99 런타임 shim(`stdlib/salus/*_shim.c`), 내장 Monocypher·PicoSHA2 소스, 그리고 안정적인 C ABI 뒤의 선택형 `kcenon` 어댑터로 구성됩니다. [프로토타입 소스](../compiler/prototype/) · [시스템 아키텍처](architecture.ko.md) · [C++ 비교 도구](../review/thread-pool/) · [프론트엔드 단위 테스트](../tests/unit/)

Salus 프로그램이 외부 라이브러리를 호출하는 제품 설계는 v1에서 C ABI 바인딩과 안전 래퍼를 사용합니다. 3D 렌더링 설계는 VTK·ITK 같은 C++ 라이브러리를 C ABI 래퍼로 연결하는 방안을 다룹니다. C++ 헤더를 직접 읽는 `import cpp`는 장기 로드맵에 있습니다. [외부 라이브러리 상호운용 설계](02-syntax.ko.md#213-unsafe와-cc-상호운용) · [3D 렌더링 설계](06-pacs-3d.ko.md#66-3d-view-rendering-좌표계를-타입으로) · [장기 로드맵](08-roadmap.ko.md#813-장기-로드맵)
