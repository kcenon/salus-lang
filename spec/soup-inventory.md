# Salus IEC 62304 SOUP (Software of Unknown Provenance) Inventory

> **Language**: **English** | [한국어](soup-inventory.ko.md)

This inventory fulfills the pre-P3 SOUP freeze checkpoint ([G1 Decision Package §2.2](../docs/prereg/g1-decision-package.md#22-supplementary-checkpoints-for-identified-gaps), Issue `#36`) in accordance with **IEC 62304 §8.1.2** and **FDA §524B** cybersecurity lifecycle expectations documented in [docs/safety-manual.md](../docs/safety-manual.md) and [SECURITY.md](../SECURITY.md).

> **Scope Distinction**: Salus is a pre-qualification prototype toolchain (`v0.1.6`). Entries below document the external components embedded in or linked by the prototype compiler, standalone C99 runtime shims (`libsalus_rt.a`), opt-in `kcenon` C++20 adapters (`--backend kcenon`), and verification baselines. Product manufacturers deploying clinical software built with Salus remain responsible for final SOUP qualification in their target environment.

---

## 1. Vendored C / C++ SOUP (Compiled into `salus` and `libsalus_rt.a`)

| Component | Baseline Version | License | Repository Path | Role & Safety Boundary | Known Anomalies & Verification |
|---|---|---|---|---|---|
| **Monocypher** | `4.0.3` | `BSD-2-Clause OR CC0-1.0` | `compiler/prototype/third_party/monocypher/` | XChaCha20-Poly1305 AEAD and BLAKE2b key derivation for `.salrec` execution recordings (`recording_file.cpp`) and `salus seal` / `salus unseal` sealed diagnostics (`cli_sbom.cpp`). | Covered by `tests/prototype/test_cli_seal_diagnostics.py` and `tools/sealed_diag_drill.py` (`G4-SEALED-DRILL-2026-001`). Zero open anomalies in `docs/anomalies.md`. |
| **PicoSHA2** | `1.0.1` | `MIT` | `compiler/prototype/third_party/picosha2.h` | Header-only SHA-256 digest computation for replay input/source integrity fingerprints and provenance metadata (`replay_fingerprint.cpp`, `cli_sbom.cpp`). | Cross-checked in recording replay tests, `salus verify-binary`, and `salus provenance`. Zero open anomalies in `docs/anomalies.md`. |

---

## 2. Standalone C99 Runtime & Host Toolchain SOUP (`Default`)

| Component | Baseline Version | License | Binding / Boundary | Role & Safety Boundary | Control & Verification Notes |
|---|---|---|---|---|---|
| **OpenSSL** | `3.x` (host runtime; `3.5.5` LTS static PIC for `kcenon_network`) | `Apache-2.0` | `stdlib/salus/tls_http_shim.c` (`runtime/abi/salus_rt_net.h`) | TLS 1.3 (TLS 1.2 fallback), mTLS peer authentication, and HTTPS transport for `salus.tls` and `salus.http`. | Prohibits `SSLv3` / `TLSv1.0` / `TLSv1.1`, enforces positive timeouts (`CL-09`), and verifies plaintext risk-control tokens (`CL-49`) via `tests/prototype/test_rt_tls_http_abi.py`. |
| **SQLite 3** | Host OS `libsqlite3` (`3.x`) | `Public Domain` | `stdlib/salus/sqlite_shim.c` (`runtime/abi/salus_rt_db.h`) | Transactional WAL (`PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL;`) persistence for `salus.db` and `GatewayJournal`. | Crash recovery verified under real `SIGKILL` termination with zero duplicate external effects (`CL-29`) in `tests/prototype/test_rt_db_crash_recovery.py`. |
| **Host OS C/C++ Runtime & Clang/LLVM** | `glibc` / Darwin `libSystem`, `libstdc++` / `libc++`, Clang/LLVM `16+` | System / `Apache-2.0 WITH LLVM-exception` | `compiler/prototype/Makefile`, `compiler/prototype/native_build.cpp` | Native AOT IR compilation (`clang++`), static linking (`libsalus_rt.a`), and OS POSIX sockets/threads (`cpu_job_pool.cpp`, `live_io.cpp`). | Compiler core (`compiler/prototype/`) stays zero-Python and dependency-free on C++20; Linux x86-64 CI pins compiler/package versions via `scripts/ci/pin_apt.sh`. |

---

## 3. Opt-In `kcenon` C++20 Runtime Adapter SOUP (`--backend kcenon`)

All `kcenon` ecosystem repositories are declared centrally in `runtime/adapters/kcenon_ecosystem.json`, verified and locked in `runtime/adapters/kcenon.lock.json`, and linked behind exception-free `extern "C"` boundaries under `runtime/abi/`. Default resolution has transitioned from `develop` to `main` (`#196`) with exact `commit_sha` / `tree_sha` / `tree_sha256` release pinning in `runtime/adapters/kcenon.lock.json` and CycloneDX 1.5 SBOM provenance via `salus sbom --kcenon-lock` and `salus provenance --kcenon-lock` (use `--ref develop` or `SALUS_KCENON_REF=develop` only for upstream pre-release testing).

| Repository | Phase | Pinned Ref | Locked Commit SHA (`kcenon.lock.json`) | Adapter / Header Boundary | Role & Upstream Dependencies |
|---|---|---|---|---|---|
| `common_system` | `R0` | `main` | `9fc70d78665a93088647c0eaf46c9b7d9f3aacaf` | `runtime/adapters/CMakeLists.txt` | Shared C++20 utility primitives required by all `kcenon` adapters. |
| `thread_system` | `R1` | `main` | `cbfba9288313e39c0188d846f328edcfded1267b` | `runtime/adapters/kcenon_thread_pool.cpp` (`runtime/abi/salus_rt_pool.h`) | Priority-graded (`High`/`Normal`/`Low`) native CPU worker pool (`SALUS_USE_KCENON_THREAD=1`). |
| `network_system` | `R2` | `main` | `eec0954a25453cda6f5f2cf47b0d398aa0a5ba96` | `runtime/adapters/kcenon_network_adapter.cpp` (`runtime/abi/salus_rt_net.h`) | Async TCP/IPv6, TLS 1.3/mTLS, and HTTP/1.1 facade (`SALUS_USE_KCENON_NETWORK=1`); requires `OpenSSL >= 3.5`. |
| `container_system` | `R3` | `main` | `831d2f9c7955ef7cbdab71d48f057274bb984d27` | `runtime/adapters/kcenon_container_adapter.cpp` (`runtime/abi/salus_rt_bytes.h`) | Bounded zero-copy/streaming MLLP and DICOM UL PDU binary framing (`SALUS_USE_KCENON_CONTAINER=1`). |
| `database_system` | `R4` | `main` | `c956ec845880483cfb10f03049a1f341d3b3a49b` | `runtime/adapters/kcenon_database_adapter.cpp` (`runtime/abi/salus_rt_db.h`) | Durable transactional storage over SQLite WAL (`synchronous=FULL`) (`SALUS_USE_KCENON_DB=1`). |
| `logger_system` | `R5` | `main` | `9e0d8bc509d4f31e17b6f9a1e3f3578fd9100416` | `runtime/adapters/kcenon_logger_monitoring_adapter.cpp` (`runtime/abi/salus_rt_observability.h`) | Separated hash-chained audit and PHI-redacting operational logging (`SALUS_USE_KCENON_LOGGER=1`). |
| `monitoring_system` | `R5` | `main` | `31dd204000eb3410f822380bfa162a48699579f0` | `runtime/adapters/kcenon_logger_monitoring_adapter.cpp` (`runtime/abi/salus_rt_observability.h`) | Latency histograms and telemetry counters separated from diagnostic/PHI logs (`SALUS_USE_KCENON_MONITORING=1`). |
| `pacs_system` | `R6` | `main` | `194999c597b0d6c9588f5a8906b4dce02e5b4133` | `runtime/adapters/kcenon_pacs_bridge_adapter.cpp` (`runtime/abi/salus_rt_pacs.h`) | Streaming DICOM Part 10 I/O, Korean charsets (`ISO_IR 192`), DIMSE, and PS3.15 de-identification (`SALUS_USE_KCENON_PACS=1`, links `ICU4C`). |
| `pacs_bridge` | `R6` | `main` | `dc5b1d4688952681c473ff2244c203448d44ea66` | `runtime/adapters/kcenon_pacs_bridge_adapter.cpp` (`runtime/abi/salus_rt_pacs.h`) | HL7 `ORM^O01` to DICOM MWL workflow mapping (`SALUS_USE_KCENON_PACS=1`). |

---

## 4. Verification & Policy Reference Components (Non-Runtime)

These components are used strictly in host-side QA/verification tooling or architectural threat models and are **not** linked into shipped standalone `libsalus_rt.a` executables:

| Component | Baseline Version | Role & Scope | Location |
|---|---|---|---|
| **rustls (Policy Baseline ID)** | `0.23` (`rustls-0.23`) | Declared SOUP baseline identifier used in `TlsConfig` policy checks and simulated CVD impact drills (`CVD-DRILL-2026-001`). | `tools/net_audit_policy.py`, `tools/cvd_drill.py` |
| **DCMTK / pynetdicom / pydicom** | DCMTK `3.6.9` | External independent DICOM SCU/SCP and dataset inspection peers for differential interoperability tests. | `tests/dicom/test_dcmtk.sh`, `tests/dicom/requirements.txt` |

---

## 5. IEC 62304 §8.1.2 Lifecycle & Anomaly Governance

| Governance Control | Active Rule / Baseline Evidence | Reference |
|---|---|---|
| **Periodic Review Cadence** | Mandatory SOUP vulnerability and license review every **90 days**; pre-release refresh required before every release tag. | [SECURITY.md](../SECURITY.md), [g3-security-dependency-review.md](../docs/prereg/g3-security-dependency-review.md) |
| **Security Advisory SLA** | Initial vulnerability acknowledgement within **48 hours**; SOUP security advisory triage within **72 hours**; minimum **3-year** v1 security support window. | [SECURITY.md](../SECURITY.md), `tools/cvd_drill.py` |
| **SBOM & Provenance Binding** | CycloneDX `1.5` SBOM (`salus sbom` / `tools/salus_sbom_provenance.py`) records SHA-256 digests, SPDX licenses, `salus:support_status`, and `salus:eol_date` for all declared SOUP. | `compiler/prototype/cli_sbom.cpp`, `tools/salus_sbom_provenance.py` |
| **Known Anomaly Ledger** | Compiler/runtime anomalies `ANO-001`–`ANO-012` are tracked in the Anomaly List (all 12 formally closed as of 2026-12-15 P1a exit sign-off). | [docs/anomalies.md](../docs/anomalies.md), [docs/prereg/p1a-exit-evidence.md](../docs/prereg/p1a-exit-evidence.md) |
| **Field Failure & Sealed Diagnostics Drill** | End-to-end consent (`--consent`), PHI channel blocking (`[E_PHI]`), AEAD sealing (`Monocypher`), tamper rejection, and TTL expiration verified via `tools/sealed_diag_drill.py` (`G4-SEALED-DRILL-2026-001`). | `tools/sealed_diag_drill.py`, [g4-decision-package.md](../docs/prereg/g4-decision-package.md) |
| **Manufacturer Verification Duty** | Adopting device manufacturers must freeze target binaries/SOUP hashes in `provenance.json`, run `tools/qualification_kit.py` on the deployment target, and maintain their own IEC 62304 / FD&C Act §524B vulnerability monitoring. | [docs/safety-manual.md](../docs/safety-manual.md) §5 |
