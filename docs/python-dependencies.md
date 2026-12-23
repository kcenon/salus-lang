# Python Usage Scope in Salus

> **Language**: **English** | [한국어](python-dependencies.ko.md)

Building the Salus prototype compiler, running the AST and MIR interpreters, and compiling native executables across **both** the default standalone C99 backend and `--backend kcenon` pre-built archives operate with **zero Python invocations**. Python is strictly isolated to repository QA automation, documentation/claim validation (`tools/doccheck/`), optional pre-fetch helpers (`tools/kcenon_deps.py`), and independent Track M research oracles. [Prototype Build Definition](../compiler/prototype/Makefile) · [System Architecture](architecture.md)

![Repository 4-Layer Language & Dependency Boundary](images/diagrams/repo-language-boundary.svg)

## 4-Layer Language Boundary

The repository enforces strict layer separation between shipping toolchain/runtime artifacts and verification harnesses:

| Layer | Repository Scope | Toolchains / Languages | Python Role |
|---|---|---|---|
| **Layer 1: Product, Compiler & Runtime** | `compiler/prototype/`, `runtime/`, `stdlib/salus/` | C++20 + C99 + Salus | **0% Python** across both standalone C99 and `--backend kcenon` native builds |
| **Layer 2: Declarative Language Tests** | `tests/ui/declarative/`, `tests/run/declarative/`, `salus test` | `.sal` + C++20 runner | Zero Python at runtime (`// expect-error:`, `// expect-stdout:`, `// engines:`); sole target for new language tests |
| **Layer 3: Repo QA & Independent Oracles** | `tools/`, `review/`, protocol/CI suites | Python 3 (98% stdlib) | `doccheck`, `verify.py`, exact-arithmetic M1 oracles, M2/DICOM transport harnesses, and CI/release tooling |
| **Layer 4: Reference & Editor** | `review/prototype-rust/`, `editors/vscode/` | Rust + TypeScript / Node.js | None (optional orchestration helpers only) |

### Enforced Architectural Guardrails

- **Zero-Python core CI check**: Automated workflows ([prototype-lint.yml](../.github/workflows/prototype-lint.yml), [prototype-regression.yml](../.github/workflows/prototype-regression.yml)) run [tools/check_boundary.py](../tools/check_boundary.py) to reject any Python files or subprocess calls inside `compiler/`, `runtime/`, and `stdlib/`, cap [test_cli.py](../tests/prototype/test_cli.py) at `19,751` lines as legacy suites migrate incrementally to declarative `.sal` fixtures, and audit `CI_PROFILES["safety-pr"]` so no binary-free Python-only stage enters `safety-pr` outside its explicit allowlist.
- **Native `--backend kcenon` linking**: `salus build --backend kcenon` discovers pre-built static archives and optional `salus-kcenon-links.v1` manifests directly in C++20 (`compiler/prototype/codegen/native_build.cpp`); `tools/kcenon_deps.py` serves strictly as an optional offline/CI pre-fetch and CMake bootstrap helper.
- **Declarative test policy**: New language, ownership, UCUM unit, diagnostic, and pure stdlib tests belong under `tests/ui/declarative/` and `tests/run/declarative/` rather than Python test modules. [Declarative Test Guide](../tests/ui/declarative/README.md)
- **Clean language statistics**: Repository `.gitattributes` marks `tests/**` and `review/**` as `linguist-detectable=false` so GitHub language metadata reflects the C++20/Salus toolchain core while preserving PR diffs.
- **Retained Layer 3 Python tooling**: `qualification_kit.py`, `cvd_drill.py`, `sealed_diag_drill.py`, `drill_audit.py`, `g4_review_dossier.py`, `g3b_reconcile_walkthrough.py`, `product_fuzz_evidence.py`, `gateway_journal.py`, `quarantine_cli.py`, and `m2_adt_a08_a40.py` remain in Layer 3 for qualification-kit assembly, CVD/sealed-diagnostic operational drills, libFuzzer product fuzz evidence, and `#101` Track M reproducibility (`salus_sbom_provenance.py`, `salus_evidence.py`, `release_symbols.py`, and `release_sign.py` were retired in `#530`; `med_core.py`, `med_dicom.py`, `med_hl7_fhir.py`, `net_audit_policy.py`, `p4_pacs.py`, and their 9 simulation test suites were retired in `#531`, with the 55-method audit recorded in [verification/model-sim-retirement.md](verification/model-sim-retirement.md)). `CI_PROFILES["track-m-reference"]` runs only `#101` Track M reference models and is non-product evidence.

## Self-Contained Native Execution

`make -C compiler/prototype` compiles the C++20 core and vendored C99 cryptography (Monocypher) into `salus` and the static archive `libsalus_rt.a`. Native binaries generated from `salus build` depend only on host system libraries (`libc++` and `libSystem` on macOS arm64; `PATH`-independent execution verified across AST, MIR, native binaries, and REPL). [Compile & Link Rules](../compiler/prototype/Makefile) · [kcenon Runtime ABI](runtime/kcenon-runtime-abi.md)

## Layer 3 Repository QA & Oracle Scopes

Repository automation tracks 236 Python files strictly inside Layer 3 (`59` in `review/`, `140` in `tests/`, `37` in `tools/` — zero inside `compiler/`, `runtime/`, or `stdlib/`):

- **Documentation checks and repository verification**: `tools/doccheck/check.py` (Python 3.9+ stdlib) checks `[CL-*]` claim tags, anchors, and EBNF syntax across design docs. `tools/verify.py` (`--fast`, `--changed`, `--full`) orchestrates full C++, Rust, Node.js, sanitizer, and parity verification. [Doccheck Guide](../tools/doccheck/README.md) · [Full Verification Usage](usage.md#verify-everything-at-once)
- **Research verification and reproduction**: M1 exact-ratio unit oracles (`review/m1-units/rehearse.py`), G2 coverage scripts (`review/g2-coverage/measure.py`), and gateway property models (`review/gateway-model/README.md`) cross-check compiler behavior independently.
- **Authoring experiments and timing benchmarks**: `review/ai-authoring/`, `review/prototype-pilot/`, and `review/thread-pool/` score saved drafts and benchmark parallel tile decoding against C++/JPEG-LS reference rasters. [AI Authoring](prereg/ai-authoring.md) · [Tile Benchmark](prereg/thread-pool-jobs.md)
- **M2 HL7 A01 transport & storage oracle**: Pipe (`salus_transport.py`), TCP (`tcp_transport.py`), SQLite journal (`a01_journal.py`), FHIR R4 client (`fhir_http.py`), and optional HAPI FHIR proxy (`hapi_relay.py`) verify crash recovery and delivery equivalence between Salus and the Rust reference implementation. [M2 Reproduction Procedure](prereg/m2-a01-equivalence.md)
- **DICOM independent peers**: Separate `pynetdicom==3.0.4` / `pydicom==3.0.2` peer suites (`tests/dicom/requirements.txt`) and containerized DCMTK `test_dcmtk.sh` verify Salus C-ECHO, C-STORE, and Query/Retrieve interoperability. [DICOM Examples](../examples/dicom/README.md)
- **CI workflows**: GitHub Actions workflows enforce lint, boundary rules, ASan/UBSan/TSan regression, doccheck, M2 restart equivalence, multi-compiler matrices, and `kcenon` live linking across pull requests targeting `develop` and `main`. [Prototype CI](../.github/workflows/prototype-units.yml) · [Prototype Regression CI](../.github/workflows/prototype-regression.yml) · [Design Docs CI](../.github/workflows/design-docs.yml)
