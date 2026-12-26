# Salus 멀티 플랫폼 컨테이너 안내서

> **언어**: [English](container.md) | **한국어**

Salus는 네이티브 GitHub Actions 러너(`ubuntu-latest` 및 `ubuntu-24.04-arm`)에서 빌드되어 통합 OCI Image Index로 배포되는 멀티 아키텍처 Docker 이미지(`linux/amd64` 및 `linux/arm64`)를 제공합니다.

## 이미지 타깃

| 타깃 | 용도 | 포함 구성 요소 |
| --- | --- | --- |
| `cli` | Salus 프로그램 컴파일, 검사 및 실행(`--target cli`로 선택 빌드) | `salus`, `libsalus_rt.a`, `clang++`, `lld`, `libsqlite3-dev`, `libssl-dev` |
| `dev` (기본값) | 전체 개발 및 검증(`tools/verify.py`, 기본 진입점 `/bin/bash -l`) | `cli` + `libsalus_rt_sanitized.a`, `python3`, `make`, `git` |

## 빠른 시작

### 로컬 빌드

```bash
# Lightweight compiler + interpreter image (matches host architecture)
docker build --target cli -t salus:cli .

# Full development & verification image
docker build --target dev -t salus:dev .
```

### 컨테이너 안에서 Salus 실행하기

```bash
# Type-check and run via MIR VM interpreter
docker run --rm -v "$PWD:/workspace" salus:cli check examples/hello.sal
docker run --rm -v "$PWD:/workspace" salus:cli run --engine mir examples/hello.sal

# Compile a native Linux ELF binary matching the container architecture
docker run --rm -v "$PWD:/workspace" salus:cli build --release -o /workspace/hello examples/hello.sal

# Cross-build a Linux x86-64 binary from Apple Silicon (arm64)
docker run --rm --platform linux/amd64 -v "$PWD:/workspace" \
  ghcr.io/kcenon/salus-lang:latest build --release -o /workspace/hello-amd64 examples/hello.sal
```

## Dev Container (VS Code / Codespaces)

**Dev Containers** 확장이 설치된 VS Code에서 저장소를 열고 **Dev Containers: Reopen in Container**를 실행합니다.
`.devcontainer/devcontainer.json`은 호스트 CPU(`amd64` 또는 `arm64`)에 맞게 `Dockerfile`의 `dev` 타깃을 네이티브로 빌드하며, ASan/UBSan(`salus build --sanitize-native`)을 위한 `SYS_PTRACE`와 전체 `python3 -IB tools/verify.py --fast` 지원을 활성화합니다.

## 크로스 타깃 컴파일(`--target`) 및 네이티브 릴리스

멀티 아키텍처 컨테이너 외에도 `salus emit-llvm`과 `salus build`는 `--target <triple>`(및 `build`용 `--sysroot <dir>`) 옵션을 지원합니다:

```bash
# Emit LLVM IR annotated with an explicit target triple
salus emit-llvm --target aarch64-unknown-linux-gnu examples/hello.sal

# Build a cross-target static runtime archive and link against it
make -C compiler/prototype TARGET_TRIPLE=aarch64-unknown-linux-gnu SYSROOT=/path/to/sysroot target-runtime
salus build --release --target aarch64-unknown-linux-gnu --sysroot /path/to/sysroot -o hello-arm64 examples/hello.sal
```

릴리스 태그(`v*`)를 푸시하면 `.github/workflows/release-multiplatform.yml`이 실행되어 `ubuntu-latest`(`x86_64-unknown-linux-gnu`), `ubuntu-24.04-arm`(`aarch64-unknown-linux-gnu`), `macos-latest`(`aarch64-apple-darwin`)에서 네이티브 아카이브와 `SHA256SUMS`를 빌드합니다.

## 플랫폼 지원 등급

| 등급 | 플랫폼 | 검증 수준 |
| --- | --- | --- |
| Tier 1 (공식 CI) | `linux/amd64`, `linux/arm64` | 네이티브 러너 빌드, 3-엔진 smoke test, ASan/UBSan, SBOM + SLSA 출처 증명(provenance) |
| Tier 2 (개발자 호스트) | `macos/arm64` | 네이티브 로컬 개발 및 `tools/verify.py` |
| 미지원 (`ADR-013`) | Windows | fail-closed 차단(`ADR-013` POSIX 전용 v0.x/v1 정책; WSL2 또는 Linux Docker 사용) |
