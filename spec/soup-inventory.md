# Salus IEC 62304 SOUP (Software of Unknown Provenance) Inventory

> **Language**: **English** | [한국어](soup-inventory.ko.md)

This inventory fulfills the pre-P3 SOUP freeze checkpoint ([G1 Decision Package §2.2](../docs/prereg/g1-decision-package.md#22-supplementary-checkpoints-for-identified-gaps), Issue `#36`) in accordance with **IEC 62304 §8.1.2** and **FDA §524B** cybersecurity lifecycle expectations documented in [docs/safety-manual.md](../docs/safety-manual.md) and [SECURITY.md](../SECURITY.md).

> **Scope Distinction**: Salus is a pre-qualification prototype toolchain (`v0.2.0-alpha.4` per [`VERSION`](../VERSION)). Entries below document the external components embedded in or linked by the prototype compiler, `libsalus_rt.a` (`23` C++20 `.cpp` runtime core sources + `monocypher.c`) and the 5 auto-linked C99 runtime shims (`stdlib/salus/*_shim.c`), opt-in `kcenon` C++20/C++23 adapters (`--backend kcenon`), and verification baselines. Product manufacturers deploying clinical software built with Salus remain responsible for final SOUP qualification in their target environment.

---

## 1. Vendored C / C++ SOUP (Compiled into `salus` and `libsalus_rt.a`)

| Component | Baseline Version | License | Repository Path | Role & Safety Boundary | Known Anomalies & Verification |
|---|---|---|---|---|---|
| **Monocypher** | `4.0.3` | `BSD-2-Clause OR CC0-1.0` | `compiler/prototype/third_party/monocypher/` | XChaCha20-Poly1305 AEAD, BLAKE2b, and Argon2id (`19 MiB`, `t=3`, `p=1`, `SALDIAG3`) key derivation for `.salrec` execution recordings (`recording_file.cpp`) and `salus seal` / `salus unseal` sealed diagnostics (`cli_sbom.cpp`). | Covered by `tests/prototype/test_cli_seal_diagnostics.py` and `tools/sealed_diag_drill.py` (`G4-SEALED-DRILL-2026-001`). Zero open anomalies in `docs/anomalies.md`. |
| **PicoSHA2** | `1.0.1` | `MIT` | `compiler/prototype/third_party/picosha2.h` | Header-only SHA-256 digest computation for replay input/source integrity fingerprints and provenance metadata (`replay_fingerprint.cpp`, `cli_sbom.cpp`). | Cross-checked in recording replay tests, `salus verify-binary`, and `salus provenance`. Zero open anomalies in `docs/anomalies.md`. |

---

## 2. Standalone C99 Runtime & Host Toolchain SOUP (`Default`)

| Component | Baseline Version | License | Binding / Boundary | Role & Safety Boundary | Control & Verification Notes |
|---|---|---|---|---|---|
| **OpenSSL** | `3.x` (host runtime; `3.5.5` LTS static PIC for `kcenon_network`) | `Apache-2.0` | `stdlib/salus/tls_http_shim.c` (`runtime/abi/salus_rt_net.h`), `kcenon` `network_system` & `logger_system` (`-lcrypto`) | TLS 1.3 (TLS 1.2 fallback), mTLS peer authentication, HTTPS transport (`salus.tls`/`salus.http`), and `libcrypto` primitives (`_OPENSSL_cleanse`, `OSSL_PARAM`) linked by `logger_system` observability | Prohibits `SSLv3` / `TLSv1.0` / `TLSv1.1`, enforces positive timeouts (`CL-09`), and verifies plaintext risk-control tokens (`CL-49`) via `tests/prototype/test_rt_tls_http_abi.py`. |
| **SQLite 3** | Host OS `libsqlite3` (`3.x`) | `blessing` (`Public Domain`) | `stdlib/salus/sqlite_shim.c` (`runtime/abi/salus_rt_db.h`) | Transactional WAL (`PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL;`) persistence for `salus.db` and `GatewayJournal`. | Raw SQLite WAL `SIGKILL` crash recovery verified in `tests/prototype/test_rt_db_crash_recovery.py` (`CL-29` remains `Design only` in `spec/claims.md` pending end-to-end C-STORE/quarantine/FHIR crash-injection evidence). |
| **Host OS C/C++ Runtime & Clang/LLVM** | `glibc` / Darwin `libSystem`, `libstdc++` / `libc++`, Clang/LLVM `16+` | System / `Apache-2.0 WITH LLVM-exception` | `compiler/prototype/Makefile`, `compiler/prototype/codegen/native_build.cpp` | Native AOT IR compilation (`clang++`), static linking (`libsalus_rt.a`), and OS POSIX sockets/threads (`cpu_job_pool.cpp`, `live_io.cpp`). | Compiler core (`compiler/prototype/`) stays zero-Python and dependency-free on C++20; CI records exact APT/Homebrew snapshots per run (and supports optional APT lockfile version pins via `--lockfile`) in `scripts/ci/pin_apt.sh` and `scripts/ci/pin_brew.sh`. |

---

## 3. Opt-In `kcenon` C++20/C++23 Runtime Adapter SOUP (`--backend kcenon`)

All `kcenon` ecosystem repositories are declared centrally in `runtime/adapters/kcenon_ecosystem.json`, verified and locked in `runtime/adapters/kcenon.lock.json`, and linked behind exception-free `extern "C"` boundaries under `runtime/abi/`. Default resolution has transitioned from `develop` to `main` (`#196`) with exact `commit_sha` / `tree_sha` / `tree_sha256` (`SHA-256(git_tree_sha1)`) release pinning in `runtime/adapters/kcenon.lock.json`, verified alongside clean working-tree checks (`git status --porcelain`) by `tools/kcenon_deps.py --verify-lock`, strict lockfile validation in `compiler/prototype/frontend/project.cpp`, and CycloneDX 1.5 SBOM provenance via `salus sbom --kcenon-lock` and `salus provenance --kcenon-lock` (use `--ref develop` or `SALUS_KCENON_REF=develop` only for upstream pre-release testing).

| Repository | Phase | License | Pinned Ref | Locked Commit SHA (`kcenon.lock.json`) | Adapter / Header Boundary | Role & Upstream Dependencies | Known Anomalies |
|---|---|---|---|---|---|---|---|
| `common_system` | `R0` | `Apache-2.0 WITH LLVM-exception` | `main` | `8651ff632381e6b983f77718df803f41413beda1` | `runtime/adapters/CMakeLists.txt` | Shared C++20 utility primitives required by all `kcenon` adapters. | `0 open in docs/anomalies.md` |
| `thread_system` | `R1` | `Apache-2.0 WITH LLVM-exception` | `main` | `faf71e7adb9335bf74cb6eef8377527f75935dde` | `runtime/adapters/kcenon_thread_pool.cpp` (`runtime/abi/salus_rt_pool.h`) | Priority-graded (`High`/`Normal`/`Low`) native CPU worker pool (`SALUS_USE_KCENON_THREAD=1`; links `simdutf`). | `0 open in docs/anomalies.md` |
| `network_system` | `R2` | `Apache-2.0 WITH LLVM-exception` | `main` | `af72863806ee9d40ce3aac228f524e9aab748bcc` | `runtime/adapters/kcenon_network_adapter.cpp` (`runtime/abi/salus_rt_net.h`) | Async TCP/IPv6, TLS 1.3/mTLS, and HTTP/1.1 facade (`SALUS_USE_KCENON_NETWORK=1`; requires `OpenSSL >= 3.5`). | `0 open in docs/anomalies.md` |
| `container_system` | `R3` | `Apache-2.0 WITH LLVM-exception` | `main` | `5921120cacceff11dab382202d380711cfa08680` | `runtime/adapters/kcenon_container_adapter.cpp` (`runtime/abi/salus_rt_bytes.h`) | Bounded zero-copy/streaming MLLP and DICOM UL PDU binary framing (`SALUS_USE_KCENON_CONTAINER=1`). | `0 open in docs/anomalies.md` |
| `database_system` | `R4` | `Apache-2.0 WITH LLVM-exception` | `main` | `c972d7daa0f912457b09463ad217c86ca2cb8363` | `runtime/adapters/kcenon_database_adapter.cpp` (`runtime/abi/salus_rt_db.h`) | Durable transactional storage over SQLite WAL (`synchronous=FULL`) (`SALUS_USE_KCENON_DB=1`). | `0 open in docs/anomalies.md` |
| `logger_system` | `R5` | `Apache-2.0 WITH LLVM-exception` | `main` | `f85813aa562beeaa5ec4d978b111ca023f6e8c60` | `runtime/adapters/kcenon_logger_monitoring_adapter.cpp` (`runtime/abi/salus_rt_observability.h`) | Separated hash-chained audit and PHI-redacting operational logging (`SALUS_USE_KCENON_LOGGER=1`, links `OpenSSL` `libcrypto`). | `0 open in docs/anomalies.md` |
| `monitoring_system` | `R5` | `Apache-2.0 WITH LLVM-exception` | `main` | `71f0769bb309ad3be5d00505c57dbf954e03bce2` | `runtime/adapters/kcenon_logger_monitoring_adapter.cpp` (`runtime/abi/salus_rt_observability.h`) | Latency histograms and telemetry counters separated from diagnostic/PHI logs (`SALUS_USE_KCENON_LOGGER=1`). | `0 open in docs/anomalies.md` |
| `pacs_system` | `R6` | `Apache-2.0 WITH LLVM-exception` | `main` | `26cb90cc1ab8eeda2961f1b988aa7a684a7ff5d3` | `runtime/adapters/kcenon_pacs_bridge_adapter.cpp` (`runtime/abi/salus_rt_pacs.h`) | Streaming DICOM Part 10 I/O, Korean charsets (`ISO_IR 192`), DIMSE, and PS3.15 de-identification (`SALUS_USE_KCENON_PACS=1`, links `ICU4C`). | `0 open in docs/anomalies.md` |
| `pacs_bridge` | `R6` | `Apache-2.0 WITH LLVM-exception` | `main` | `8c05d38c5dafc1e59d2e74dcdadd951b3a83797b` | `runtime/adapters/kcenon_pacs_bridge_adapter.cpp` (`runtime/abi/salus_rt_pacs.h`) | `C++23 (cxx_std_23)` HL7 `ORM^O01` to DICOM MWL workflow mapping (`SALUS_USE_KCENON_PACS=1`). | `0 open in docs/anomalies.md` |

### 3.1 Transitive Third-Party C/C++ SOUP Linked by `--backend kcenon`

| Component | Baseline Version | License | Binding / Boundary | Role & Fetch / Offline Control | Known Anomalies |
|---|---|---|---|---|---|
| **ICU4C** | `74+` (host `libicu-dev`) | `Unicode-3.0` | `pacs_system` / `salus_rt_kcenon_pacs` (`-licuuc -licudata`) | DICOM character set conversion and multibyte Korean text handling (`ucnv_convert_*`). Host system library linked only when `SALUS_USE_KCENON_PACS=1`. | `0 open in docs/anomalies.md` |
| **simdutf** | `5.2.5` (pinned commit `81dab16` in `kcenon.lock.json` `transitive_soup`, or host package via `find_package(simdutf 5.2.5 EXACT)` when `SALUS_ALLOW_SYSTEM_SIMDUTF=ON`) | `Apache-2.0 OR MIT` | `thread_system` (`simdutf::validate_utf8`, `convert_utf32_to_utf8`) | UTF-8 / UTF-32 string validation and transcoding inside `thread_system`. `runtime/adapters/CMakeLists.txt` requires an exact `5.2.5` match when using system packages and sets `SALUS_ALLOW_FETCHCONTENT=OFF` (`FETCHCONTENT_FULLY_DISCONNECTED=ON`) by default so unpinned network fetches fail closed unless explicitly overridden. | `0 open in docs/anomalies.md` |

---

## 4. Verification & Policy Reference Components (Non-Runtime)

These components are used strictly in host-side QA/verification tooling or architectural threat models and are **not** linked into shipped standalone `libsalus_rt.a` executables:

| Component | Baseline Version | Role & Scope | Location |
|---|---|---|---|
| **DCMTK / pynetdicom / pydicom** | DCMTK `3.6.9` | External independent DICOM SCU/SCP and dataset inspection peers for differential interoperability tests. | `tests/dicom/test_dcmtk.sh`, `tests/dicom/requirements.txt` |
| **simdutf (benchmark reference)** | `9.3.3` | Transitive dependency linked in host `review/thread-pool` benchmark runs with upstream `thread_system`. | `review/thread-pool/CMakeLists.txt`, `docs/prereg/thread-pool-jobs.md` |
| **CharLS (optional codec check)** | `2.4.5+` | Optional lossless JPEG-LS decoder comparison binary (`CHARLS_SOURCE_DIR`, BSD-3-Clause); skipped unless explicitly provided. | `review/thread-pool/CMakeLists.txt`, `review/thread-pool/jpeg_ls_review.cpp` |

---

## 5. IEC 62304 §8.1.2 Lifecycle & Anomaly Governance

| Governance Control | Active Rule / Baseline Evidence | Reference |
|---|---|---|
| **Periodic Review Cadence** | Target v1.x GA policy: SOUP vulnerability and license review every **90 days** with pre-release refresh before GA/release tags. On Pre-Alpha `develop` (bus factor = 1), reviews run **best-effort with no binding SLA**. | [SECURITY.md](../SECURITY.md), [g3-security-dependency-review.md](../docs/prereg/g3-security-dependency-review.md) |
| **Security Advisory SLA** | Target v1.x GA commitments (contingent on v1.0 GA staffing): initial vulnerability acknowledgement within **48 hours**, SOUP security advisory triage within **72 hours**, minimum **3-year** v1 security support window. On Pre-Alpha `develop`, support is **best-effort only with no binding SLA**. | [SECURITY.md](../SECURITY.md), `tools/cvd_drill.py` |
| **SBOM & Provenance Binding** | Native `salus sbom --format cyclonedx\|spdx` (CycloneDX `1.5` & SPDX `2.3`) is the single source of truth recording compiler/runtime/shim/SOUP SHA-256 digests, SPDX licenses, `salus:support_status`, and `salus:eol_date`. | `compiler/prototype/cli/cli_sbom.cpp` |
| **Known Anomaly Ledger** | Compiler/runtime anomalies `ANO-001`–`ANO-012` are tracked in the Anomaly List (all 12 formally closed on `2026-12-13` and re-confirmed at `2026-12-15` P1a exit sign-off). | [docs/anomalies.md](../docs/anomalies.md), [docs/prereg/p1a-exit-evidence.md](../docs/prereg/p1a-exit-evidence.md) |
| **Field Failure & Sealed Diagnostics Drill** | End-to-end consent (`--consent`), PHI channel blocking (`[E_PHI]`), AEAD sealing (`Monocypher`), tamper rejection, and TTL expiration verified via `tools/sealed_diag_drill.py` (`G4-SEALED-DRILL-2026-001`). | `tools/sealed_diag_drill.py`, [g4-decision-package.md](../docs/prereg/g4-decision-package.md) |
| **Manufacturer Verification Duty** | Adopting device manufacturers must freeze target binaries/SOUP hashes in `provenance.json`, run `tools/qualification_kit.py` on the deployment target, and maintain their own IEC 62304 / FD&C Act §524B vulnerability monitoring. | [docs/safety-manual.md](../docs/safety-manual.md) §5 |
