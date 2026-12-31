# Salus Native Runtime C ABI and `kcenon` Ecosystem Integration

> **Language**: **English** | [한국어](kcenon-runtime-abi.ko.md)

This document defines the runtime-only integration boundary between the Salus
language toolchain (`compiler/prototype`) and the `kcenon` C++20/C++23 ecosystem.

## Architecture Boundary

The Salus compiler core (`parse`, `engine`, `ownership`, `mir_*`, deterministic
replay) stays self-contained on standard C++20 with zero external dependencies.
All external runtime backends sit behind flat, exception-free C ABI headers
under `runtime/abi/`:

![Runtime Bridge Architecture: Standalone C99 vs kcenon C++20](../images/diagrams/runtime-abi-layers.svg)

| Criterion | Standalone C99 Shims (`Default`) | Opt-In `kcenon` C++20/C++23 Adapters (`--backend kcenon`) |
|---|---|---|
| **Static Archive** | `libsalus_rt.a` (23 C++20 runtime core `.cpp` sources + `monocypher.c`) + 5 auto-compiled `stdlib/salus/*_shim.c` files | Six static adapter archives (`libsalus_rt_kcenon_{pool,container,observability,db,net,pacs}.a`) + ecosystem archives (`runtime/adapters/kcenon_*.cpp`, global C++20 + C++23 for `pacs_bridge`) |
| **External C++ Deps** | Zero external C++ dependencies (OpenSSL `3.0+` / SQLite3 C libs only) | 9 `kcenon` repos (`common`, `thread`, `container`, `database`, `network`, `logger`, `monitoring`, `pacs_system`, `pacs_bridge`; OpenSSL `>= 3.5` for `network`) |
| **Build Invocation** | Built automatically by `make -C compiler/prototype` | Zero-Python C++20 prefix resolution (`--kcenon-prefix` / `SALUS_KCENON_PREFIX` / `.salus-build/kcenon-build`) |
| **Primary Strength** | Offline CI reproducibility, cross-compilation, deterministic `.salrec` replay | Shared C++20 ecosystem threading, logging, database, and PACS bridge integration |

## Runtime C ABI Surface (9 Headers under `runtime/abi/`)

| Phase | C ABI Header | Salus Stdlib / Role | Standalone Implementation | Opt-in `kcenon` Adapter |
| --- | --- | --- | --- | --- |
| R1 | `runtime/abi/salus_rt_pool.h` | `stdlib/salus/pool.sal` | `compiler/prototype/runtime/native_rt_pool.cpp` | `runtime/adapters/kcenon_thread_pool.cpp` (`SALUS_USE_KCENON_THREAD=1`) |
| R2 | `runtime/abi/salus_rt_net.h` | `stdlib/salus/tls.sal`, `stdlib/salus/http.sal` | `stdlib/salus/tls_http_shim.c` (OpenSSL `3.0+`) | `runtime/adapters/kcenon_network_adapter.cpp` (`SALUS_USE_KCENON_NETWORK=1`, OpenSSL `>= 3.5`) |
| R3 | `runtime/abi/salus_rt_bytes.h` | `stdlib/salus/framing.sal` | `stdlib/salus/framing_shim.c` | `runtime/adapters/kcenon_container_adapter.cpp` (`SALUS_USE_KCENON_CONTAINER=1`) |
| R4 | `runtime/abi/salus_rt_db.h` | `stdlib/salus/db.sal` (incl. `salus_rt_db_open_wal_exclusive` / `SALUS_DB_ERR_LOCKED = -9`) | `stdlib/salus/sqlite_shim.c` (SQLite3 WAL + POSIX `fcntl` lock) | `runtime/adapters/kcenon_database_adapter.cpp` (`SALUS_USE_KCENON_DB=1`) |
| R5 | `runtime/abi/salus_rt_observability.h` | `stdlib/salus/audit.sal`, `stdlib/salus/log.sal` | `stdlib/salus/observability_shim.c` | `runtime/adapters/kcenon_logger_monitoring_adapter.cpp` (`SALUS_USE_KCENON_LOGGER=1`) |
| R6 | `runtime/abi/salus_rt_pacs.h` | `stdlib/salus/dicom.sal` | `stdlib/salus/pacs_bridge_shim.c` | `runtime/adapters/kcenon_pacs_bridge_adapter.cpp` (`SALUS_USE_KCENON_PACS=1`) |
| R6 (Charset) | `runtime/abi/salus_rt_ksx1001.h` | KS X 1001 (`ISO 2022 IR 149`) BMP lookup helper | Included by `pacs_bridge_shim.c` | `runtime/adapters/kcenon_pacs_bridge_adapter.cpp` |
| Shared | `runtime/abi/salus_rt_sha256.h` | Shared FIPS 180-4 SHA-256 & RFC 2104 HMAC-SHA256 | Included by standalone C99 shims & compiler core | `kcenon_logger_monitoring_adapter.cpp`, `kcenon_pacs_bridge_adapter.cpp` |
| Built-in | `runtime/abi/salus_rt_crypto.h` | `stdlib/salus/crypto.sal` (BLAKE2b, SHA-256, HMAC, CSPRNG, XChaCha20-Poly1305 AEAD, `ct_eq`) | `compiler/prototype/runtime/native_text.cpp` (`libsalus_rt.a` + `monocypher.c`) | Uses built-in `libsalus_rt.a` C ABI (no override needed) |

## Branch Tracking (`main` Default & Locked SHAs) & SOUP Provenance

All `kcenon` ecosystem repositories are declared centrally in
`runtime/adapters/kcenon_ecosystem.json`, pinned in `runtime/adapters/kcenon.lock.json`, and resolved by `tools/kcenon_deps.py`:

- **Default release pin**: `"default_ref": "main"` — every adapter tracks the
  `main` branch of its corresponding `kcenon` repository with exact `commit_sha`
  and `tree_sha` / `tree_sha256` locks in `runtime/adapters/kcenon.lock.json` for
  IEC 62304 SOUP SBOM/provenance traceability (`salus sbom`, `salus provenance`).
- **Pre-release upstream override** (development testing against `develop` or a custom ref):
  - CLI: `python3 tools/kcenon_deps.py --ref develop`
  - Environment: `SALUS_KCENON_REF=develop`

## Building and Static-Linking `kcenon` Runtime Adapters

`salus build --backend kcenon` links pre-built `kcenon` static archives **natively in C++20 with zero Python invocations** (`compiler/prototype/codegen/native_build.cpp`). It resolves the adapter build directory using the following precedence:

1. `--kcenon-prefix DIR` passed on the `salus build` CLI
2. `SALUS_KCENON_PREFIX` environment variable
3. Repository-local `.salus-build/kcenon-build` (or `.salus-build/kcenon-build-asan` when `--sanitize-native` is set)
4. `<stdlib-root>/kcenon` for standalone installations

When the prefix contains a `salus-kcenon-links.v1` manifest (emitted automatically by `tools/kcenon_deps.py --build`), `salus build` consumes those pre-resolved archive paths and linker flags directly. When building pure CMake prefixes directly from `runtime/adapters/CMakeLists.txt` without `tools/kcenon_deps.py`, `salus build` discovers each adapter and upstream `.a` archive directly under `--kcenon-prefix`.

Use `tools/kcenon_deps.py` as an offline/CI pre-fetch and CMake bootstrap helper (`--use-lock runtime/adapters/kcenon.lock.json` is required when locking CI builds against `kcenon.lock.json`; `--ref develop` or `SALUS_KCENON_REF=develop` tests upstream pre-release branches):

```bash
# Bootstrap/build any combination of kcenon runtime static adapters:
python3 tools/kcenon_deps.py --fetch --build \
  --adapter pool --adapter container --adapter observability \
  --adapter database --adapter network --adapter pacs

# Fetch and build strictly against the locked release commits in kcenon.lock.json:
python3 tools/kcenon_deps.py --fetch --use-lock runtime/adapters/kcenon.lock.json --build --adapter pool

# Build a Salus binary natively against any pre-built prefix (no Python required):
salus build --backend kcenon --kcenon-prefix /path/to/kcenon-build -o app main.sal
```

Live-linked integration tests covering all 6 domains live in `tests/prototype/test_kcenon_live_link.py`, and zero-Python prefix resolution tests live in `tests/prototype/test_build_autolink.py`. Building the `network` adapter on Linux requires `OpenSSL >= 3.5` supplied via `OPENSSL_ROOT_DIR` (for example, static OpenSSL 3.5.5 LTS installed by `scripts/ci/install_openssl35.sh`).

## Cross-Cutting Invariants

1. **Zero C++ exceptions across `extern "C"`**: every adapter catches all C++
   exceptions and translates them into negative flat status codes. String-returning
   AEAD helpers (`salus_rt_crypto_aead_*` in `native_text.cpp`) likewise catch all
   C++ exceptions inside `extern "C"`, reject negative lengths and non-zero null
   associated-data/plaintext pointers (returning `""` on seal failure or
   `"0:invalid_input"` / `"0:oom"` on open failure while allowing `ad == nullptr`
   with `ad_len == 0`), and wipe thread-local plaintext buffers across
   invocations.
2. **Deterministic shutdown teardown & bounded futures (`ADR-015`)**: on normal (non-worker) process exit, all six `kcenon` adapters drain open handles cleanly through function-local static registry destructors (with LIFO `std::atexit` handlers stopping thread pools, TLS handles, and PACS servers before global runtime teardown). Both `kcenon_thread_pool.cpp` and standalone `native_rt_pool.cpp` / `CpuJobPool` guard worker-initiated `std::exit` (for example, a double panic while unwinding a `spawn_parallel` task) by leaving registry storage undestroyed so the exiting worker cannot self-join, reject `salus_rt_pool_destroy` and `CpuJobPool::try_shut_down` when invoked from a worker thread belonging to that pool (`SALUS_RT_ERR_INVALID` / `false`), perform two-pass registry teardown (stopping and joining all drained pools before releasing slot objects), and synchronously join pool workers inside non-own `salus_rt_pool_destroy` while retaining the slot reference so concurrent worker handle lookups cannot outlive teardown. `CpuJobPool` reaps completed `kcenon::thread` job futures via `salus_rt_pool_wait` without unbounded growth.
3. **Default standalone `libsalus_rt.a`**: builds with zero external libraries
   so CI, cross-compilation, and deterministic replay remain unaffected.
4. **Medical safety boundaries and claim status**: `CL-09` (mandatory per-operation network timeouts; excluding blocking `getaddrinfo()` in sync connect paths and target P3 idle/keepalive timers) is `Evidenced` (prototype scope) in `spec/claims.md`. Prototype C ABI boundary tests and clinical integration suites also verify log redaction (`CL-04`), fail-closed audit gating (`CL-10`), and exclusive SQLite WAL / `SIGKILL` gateway crash recovery (`CL-29`), all classified as `Tested` (scope stated) in `spec/claims.md` pending formal external clinical/regulatory review (`#32`).
