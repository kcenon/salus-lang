# Salus Multi-Platform Container Guide

> **Language**: **English** | [한국어](container.ko.md)

Salus provides multi-architecture Docker images (`linux/amd64` and `linux/arm64`) built on native GitHub Actions runners (`ubuntu-latest` and `ubuntu-24.04-arm`) and published as a unified OCI Image Index.

## Image Targets

| Target | Purpose | Included Components |
| --- | --- | --- |
| `cli` | Compile, check, and run Salus programs (build with `--target cli`) | `salus`, `libsalus_rt.a`, `clang++`, `lld`, `libsqlite3-dev`, `libssl-dev` |
| `dev` (default) | Full development & verification (`tools/verify.py`, `/bin/bash -l` entrypoint) | `cli` + `libsalus_rt_sanitized.a`, `python3`, `make`, `git` |

## Quick Start

### Local Build

```bash
# Lightweight compiler + interpreter image (matches host architecture)
docker build --target cli -t salus:cli .

# Full development & verification image
docker build --target dev -t salus:dev .
```

### Run Salus Inside the Container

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

Open the repository in VS Code with the **Dev Containers** extension and run **Dev Containers: Reopen in Container**.
`.devcontainer/devcontainer.json` builds the `dev` target of `Dockerfile` natively for your host CPU (`amd64` or `arm64`) with `SYS_PTRACE` enabled for ASan/UBSan (`salus build --sanitize-native`) and full `python3 -IB tools/verify.py --fast` support.

## Cross-Target Compilation (`--target`) & Native Releases

In addition to multi-arch containers, `salus emit-llvm` and `salus build` accept `--target <triple>` (and `--sysroot <dir>` for `build`):

```bash
# Emit LLVM IR annotated with an explicit target triple
salus emit-llvm --target aarch64-unknown-linux-gnu examples/hello.sal

# Build a cross-target static runtime archive and link against it
make -C compiler/prototype TARGET_TRIPLE=aarch64-unknown-linux-gnu SYSROOT=/path/to/sysroot target-runtime
salus build --release --target aarch64-unknown-linux-gnu --sysroot /path/to/sysroot -o hello-arm64 examples/hello.sal
```

Tagging a release (`v*`) triggers `.github/workflows/release-multiplatform.yml`, building native archives and `SHA256SUMS` on `ubuntu-latest` (`x86_64-unknown-linux-gnu`), `ubuntu-24.04-arm` (`aarch64-unknown-linux-gnu`), and `macos-latest` (`aarch64-apple-darwin`).

## Platform Support Tiers

| Tier | Platforms | Verification Level |
| --- | --- | --- |
| Tier 1 (Official CI) | `linux/amd64`, `linux/arm64` | Native runner build, 3-engine smoke test, ASan/UBSan, SBOM + SLSA provenance |
| Tier 2 (Developer Host) | `macos/arm64` | Native local development & `tools/verify.py` |
| Unsupported (`ADR-013`) | Windows | Fail-closed (`ADR-013` POSIX-only v0.x/v1 policy; use WSL2 or Linux Docker) |
