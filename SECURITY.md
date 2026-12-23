# Security Policy, Support Lifecycle, and Coordinated Vulnerability Disclosure (CVD)

> **Language**: **English** | [한국어](SECURITY.ko.md)

This document defines the **target** GA support lifecycle and Coordinated Vulnerability Disclosure (CVD) policy alongside **actual current Pre-Alpha solo-maintainer capacity** for Salus (`#72`, `#480`, FD&C Act §524B).

> **Pre-Alpha Solo-Maintainer Capacity Notice (`#480`, `#490`)**: On `develop` (`0.2.0-alpha.4` alpha pre-release aligned with `VERSION`, **bus factor = 1**), Salus is maintained by a single developer (`kcenon`) on a **best-effort** basis with **no binding response, triage, or support SLAs**. The multi-year support window and `48 hours` / `72 hours` / `90 days` targets below are **Target v1.x GA Policy Commitments** contingent on v1.0 GA staffing, funding, and external RA readiness.

## 1. Supported Versions and Target GA Support Lifecycle

| Release Line | Security Support Window | Patch Cadence | SBOM EOL Tracking |
| --- | --- | --- | --- |
| `v1.x` (Target GA) | Target GA commitment: **Minimum 3 years** from GA release date (contingent on v1.0 GA staffing; exact EOL fixed at GA sign-off) | Critical/High: out-of-band emergency patch; Medium/Low: quarterly (target) | Every SOUP component carries `salus:support_status` and `salus:eol_date` in `sbom.cdx.json` |
| Pre-Alpha / Pre-v1 (`develop`) | **None (best-effort only; bus factor = 1)** | Continuous best-effort on `develop` | Tracked via native `salus sbom` (`CycloneDX` / `SPDX`) |

## 2. Private Intake Channel and Initial Acknowledgement

- **Private channel**: Report security vulnerabilities or safety-relevant compiler/runtime defects privately via GitHub Private Vulnerability Reporting on `kcenon/salus-lang` (do not open public issues for unpatched vulnerabilities).
- **Current Pre-Alpha acknowledgement**: Best-effort response by the sole maintainer (`kcenon`), subject to solo capacity.
- **Target GA acknowledgement SLA (v1.x only)**: Within **48 hours** of receipt (once v1.0 GA maintenance staffing is active), assign an internal tracking ID (`CVD-YYYY-NNN`) and begin triage.

## 3. Impact Assessment and Affected-Version Identification

1. Reproduce the defect against the pinned commit and toolchain.
2. Classify severity (`critical`, `high`, `medium`, `low`) and clinical safety impact (IEC 62304 Class A/B).
3. Identify all affected release versions by matching the affected component and version range against each release's archived CycloneDX SBOM (`sbom.cdx.json`).

## 4. User Notification and Advisory Publication

- Publish a structured security advisory naming:
  - Tracking ID, severity, and affected vs unaffected release versions
  - Required mitigation or workaround
  - Patched release version and expected SHA-256 binary digest
- Deliver notifications via GitHub Security Advisories and release notes alongside updated `SHA256SUMS` and `provenance.json`.

## 5. Patch Delivery and Verification Responsibilities

- **Maintainer responsibility**: Publish reproducible release archives (`<artifact>.provenance.json`, schema `salus.toolchain_release_provenance.v1`), updated CycloneDX SBOMs (`<artifact>.cyclonedx.sbom.json`), `SHA256SUMS`, GitHub OIDC/Sigstore artifact attestations (`actions/attest-build-provenance`, `actions/attest-sbom`), and regression tests.
- **Operator/deployer responsibility**: Verify downloaded toolchain archives against `SHA256SUMS` and GitHub OIDC attestations (`gh attestation verify`), and validate compiled Salus program binaries using native `salus provenance` (`salus.provenance.v1`) and `salus verify-binary --provenance` / deployment integrity self-checks (`check_deployment_integrity`) before placing patched builds into service.

## 6. Internal Records and Simulated Defect Drill

- **G4 regulatory decision package**: [docs/prereg/g4-decision-package.md](docs/prereg/g4-decision-package.md)
- **Automated simulated CVD drill**: `python3 -IB tools/cvd_drill.py`
- **Verification test suite**: `python3 -IB tests/prototype/test_cvd_drill.py -v`

## SOUP Lifecycle Review and Upstream Advisory Triage

During Pre-Alpha (`develop`), dependency updates proceed best-effort; the cadences below are **Target v1.x GA commitments** verified only in simulated form by `tools/cvd_drill.py` (`#480`, `#485`):

- **Target GA 90-day scheduled review & pre-release refresh**: Every declared SOUP entry in [`spec/soup-inventory.md`](spec/soup-inventory.md) and [`runtime/adapters/kcenon.lock.json`](runtime/adapters/kcenon.lock.json) is targeted for review at least once every **90 days** (`SOUP_REVIEW_CADENCE_DAYS = 90`) and prior to every release candidate tag, updating `support_status`, `eol_date`, and upstream CVE status.
- **Target GA 72-hour upstream SOUP advisory triage SLA**: Once GA maintenance capacity is in place, newly published CVEs or upstream advisories affecting declared embedded, linked, or `kcenon` SOUP components are targeted for triage within **72 hours** (`MAX_SOUP_TRIAGE_HOURS = 72`) alongside the 48-hour initial report target, with exposure assessment and mitigation/pin updates recorded through [`tools/cvd_drill.py`](tools/cvd_drill.py).
