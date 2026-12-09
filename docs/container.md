# Salus Multi-Platform Container Guide

Salus provides multi-architecture Docker images (`linux/amd64` and `linux/arm64`) built on native GitHub Actions runners (`ubuntu-latest` and `ubuntu-24.04-arm`) and published as a unified OCI Image Index.

## Image Targets

| Target | Purpose | Included Components |
| --- | --- | --- |
| `cli` (default) | Compile, check, and run Salus programs | `salus`, `libsalus_rt.a`, `clang++`, `lld` |
| `dev` | Full development & verification (`tools/verify.py`) | `cli` + `libsalus_rt_sanitized.a`, `python3`, `make`, `git` |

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

## Platform Support Tiers

| Tier | Platforms | Verification Level |
| --- | --- | --- |
| Tier 1 (Official CI) | `linux/amd64`, `linux/arm64` | Native runner build, 3-engine smoke test, ASan/UBSan, SBOM + SLSA provenance |
| Tier 2 (Developer Host) | `macos/arm64` | Native local development & `tools/verify.py` |
| Tier 3 (Experimental) | Windows (`emit-llvm` + external `clang++`) | Portable checker, VM, and LLVM IR emission |
