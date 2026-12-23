# Issue #530 Field-by-Field Parity: `tools/salus_evidence.py` vs Native `salus evidence`

> **Language**: **English** | [한국어](evidence-parity-530.ko.md)

This parity matrix maps every input, validation gate, and output artifact of the retired `tools/salus_evidence.py` (`salus-evidence-package-v1`) wrapper against native `compiler/prototype/build/salus` subcommands as part of `#530`.

## Validation Gates and Profile Enforcement

| Check / Requirement | Retired Python (`tools/salus_evidence.py`) | Native CLI (`salus evidence --usability-handoff`) | Status / Rationale |
|---|---|---|---|
| Non-release profile refusal (G4 criterion 6) | String check `profile == "release"`, `provenance.get("profile") == "release"`, `provenance.get("reproducible") is True`, `host_release_comparison == "match"` | Always rebuilds default standalone/kcenon `--release` host binary (`salus::mir::matches_host_release`) and compares exact binary bytes | Strengthened in native CLI (cannot be spoofed by passing synthetic JSON metadata) |
| Valid release `binary_digest` | `_is_hex64(provenance.get("binary_digest"))` | Computes `binary_digest` directly from `--binary` file bytes via `salus::replay::source_digest` | Strengthened in native CLI (computed from binary rather than trusted JSON) |
| IEC 62304 safety class check | Accepts `"A"` or `"B"`, raises `E_EVIDENCE_CLASS` otherwise | `--safety-class A\|B` flag + `salus::detail::analyze(..., safety_class)` enforcement | Equivalent (fail-closed exit code 2 on invalid class or analysis violation) |
| Usability handoff validation (`E_EVIDENCE_USABILITY`) | Requires non-empty string `formative_usability`, non-negative int (non-bool) `representative_user_participants`, non-empty `residual_use_risks`, non-empty `manufacturer_duties` | `--usability-handoff FILE` validates `formative_usability`, `representative_user_participants` (strict `Type::Int >= 0`), `residual_use_risks` (`array_len >= 1`), `manufacturer_duties` (`array_len >= 1`) before creating output dir | 1:1 parity (`compiler/prototype/cli/cli_sbom.cpp` + `compiler/prototype/runtime/live_io.cpp`); fails with `E_EVIDENCE_USABILITY` (exit 2) before directory creation |
| Input self-overwrite guard | Writes into `out_dir` directly | Checks path equivalence (`aliases_output`) on `manifest.json` and `usability/handoff.json` against `--binary`, input source/project, linked modules, and `--usability-handoff` | Strengthened in native CLI |

## Output Artifacts

| Python Package Artifact (`evidence/`) | Native Equivalent | Parity Notes |
|---|---|---|
| `evidence/evidence-manifest.json` (`file_sha256`, `product`, `safety_class`, `profile`) | `evidence/manifest.json` (`schema: "salus.evidence.v1"`, `release_only: true`, `safety_class`, `runtime_backend`, `entry`, `source_digest`, `mir_digest`, `binary_digest`, `binary_size`, `mir_decision_points`, `plaintext_allows`, `unsafe_blocks`, `extern_functions`, optional `kcenon_lock_digest`, optional `usability_handoff` + `usability_handoff_sha256`, `bundle_digest`) | `bundle_digest` seals all manifest fields including `usability_handoff_sha256`. Per-file JSON sub-artifacts below are generated directly from native CLI subcommands when assembling a full qualification kit (`tools/qualification_kit.py`). |
| `evidence/usability/handoff.json` | `evidence/usability/handoff.json` written atomically by `salus evidence --usability-handoff FILE` | G4 criterion-relevant residual use-risk handoff preserved natively with `usability_handoff_sha256` bound into `manifest.json` and `bundle_digest` |
| `evidence/provenance.json` | `salus provenance -b BIN --json FILE` (`salus.provenance.v1`) | Directly produced by native compiler CLI (`tools/qualification_kit.py` writes raw native JSON output) |
| `evidence/sbom.cdx.json` | `salus sbom --json FILE` (CycloneDX 1.5) and `tools/generate_release_sbom.py` (for full release tarballs) | Directly produced by native compiler CLI |
| `evidence/traceability.json` | `salus coverage-matrix --json FILE` + `salus trace` + `salus run --engine mir --trace-mir` | Assembled from native coverage/trace outputs in `tools/qualification_kit.py` |
| `evidence/unsafe-audit.json` | `salus audit --safety-class A\|B --json FILE` | Directly produced by native compiler CLI (`manifest.json` also records summary counts `unsafe_blocks`, `plaintext_allows`, `extern_functions`) |
