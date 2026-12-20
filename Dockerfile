# syntax=docker/dockerfile:1.7
# Multi-architecture Salus compiler & interpreter container (linux/amd64, linux/arm64).
#
# Targets:
#   cli (default) — lightweight image with `salus`, `libsalus_rt.a`, and `clang++`/`lld`
#                   for `salus check`, `salus run`, `salus build`, and `salus repl`.
#   dev           — full development & verification image adding `libsalus_rt_sanitized.a`,
#                   Python 3, Make, Git, and sanitizer runtimes for `tools/verify.py`.

ARG BASE_IMAGE=debian:trixie-slim

# ---------------------------------------------------------------------------
# Stage 1: Build Salus compiler, standard runtime, and sanitized runtime
# ---------------------------------------------------------------------------
FROM ${BASE_IMAGE} AS builder

ARG TARGETARCH
ARG TARGETPLATFORM

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates \
        clang \
        g++ \
        lld \
        make \
        python3 \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src/salus-lang
COPY LICENSE NOTICE TRADEMARKS.md THIRD-PARTY-NOTICES.txt ./
COPY runtime/abi ./runtime/abi
COPY runtime/adapters/kcenon_handle_registry.hpp ./runtime/adapters/kcenon_handle_registry.hpp
COPY stdlib/salus ./stdlib/salus
COPY compiler/prototype ./compiler/prototype

RUN make -C compiler/prototype -j"$(nproc)" CXX=clang++ all \
    && make -C compiler/prototype -j"$(nproc)" CXX=clang++ sanitized-runtime \
    && compiler/prototype/build/salus --help >/dev/null

# ---------------------------------------------------------------------------
# Stage 2: Lightweight CLI image (compiler + interpreter + native linker)
# ---------------------------------------------------------------------------
FROM ${BASE_IMAGE} AS cli

ARG TARGETARCH
ARG TARGETPLATFORM
ARG SALUS_VERSION=0.2.0-alpha.1
ARG VCS_REF=unknown

LABEL org.opencontainers.image.title="Salus Language Toolchain" \
      org.opencontainers.image.description="Multi-architecture Salus compiler, MIR VM interpreter, and native LLVM builder" \
      org.opencontainers.image.source="https://github.com/kcenon/salus-lang" \
      org.opencontainers.image.licenses="Apache-2.0 WITH LLVM-exception" \
      org.opencontainers.image.version="${SALUS_VERSION}" \
      org.opencontainers.image.revision="${VCS_REF}"

ENV DEBIAN_FRONTEND=noninteractive \
    SALUS_CLANGXX=/usr/bin/clang++ \
    SALUS_TARGET_ARCH=${TARGETARCH} \
    SALUS_TARGET_PLATFORM=${TARGETPLATFORM}

RUN apt-get update && apt-get install -y --no-install-recommends \
        ca-certificates \
        clang \
        g++ \
        libsqlite3-dev \
        libssl-dev \
        lld \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --create-home --shell /bin/bash --uid 1000 salus

# Keep salus, libsalus_rt.a, and share/salus co-located so canonical symlink resolution finds bundled stdlib and ABI headers.
COPY --from=builder /src/salus-lang/compiler/prototype/build/salus /usr/local/lib/salus/salus
COPY --from=builder /src/salus-lang/compiler/prototype/build/libsalus_rt.a /usr/local/lib/salus/libsalus_rt.a
COPY --from=builder /src/salus-lang/stdlib/salus /usr/local/lib/salus/share/salus/stdlib/salus
COPY --from=builder /src/salus-lang/runtime/abi /usr/local/lib/salus/share/salus/runtime/abi
COPY --from=builder /src/salus-lang/LICENSE /src/salus-lang/NOTICE /src/salus-lang/TRADEMARKS.md /src/salus-lang/THIRD-PARTY-NOTICES.txt /usr/local/lib/salus/share/salus/licenses/
RUN ln -s /usr/local/lib/salus/salus /usr/local/bin/salus \
    && mkdir -p /workspace \
    && chown salus:salus /workspace

USER salus
WORKDIR /workspace

ENTRYPOINT ["salus"]
CMD ["--help"]

# ---------------------------------------------------------------------------
# Stage 3: Full development & verification image
# ---------------------------------------------------------------------------
FROM cli AS dev

USER root

RUN apt-get update && apt-get install -y --no-install-recommends \
        git \
        make \
        python3 \
        python3-venv \
    && rm -rf /var/lib/apt/lists/*

COPY --from=builder /src/salus-lang/compiler/prototype/build/libsalus_rt_sanitized.a /usr/local/lib/salus/libsalus_rt_sanitized.a

USER salus
WORKDIR /workspace

ENTRYPOINT ["/bin/bash", "-l"]
CMD []
