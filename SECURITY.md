# Security Policy, Support Lifecycle, and Coordinated Vulnerability Disclosure (CVD)

> **Language**: **English** | [한국어](SECURITY.ko.md)

This document defines the public support lifecycle, private defect/vulnerability intake channel, impact assessment, user notification, and patch verification responsibilities for Salus (`#72`, FD&C Act §524B).

## 1. Supported Versions and Support Lifecycle

| Release Line | Security Support Window | Patch Cadence | SBOM EOL Tracking |
| --- | --- | --- | --- |
| `v1.x` (GA) | Minimum 3 years from GA release date (exact EOL fixed at GA sign-off) | Critical/High: out-of-band emergency patch; Medium/Low: quarterly | Every SOUP component carries `salus:support_status` and `salus:eol_date` in `sbom.cdx.json` |
| Pre-v1 (`develop`) | Best-effort during development | Continuous on `develop` | Tracked via `tools/salus_sbom_provenance.py` |

## 2. Private Intake Channel and Initial Acknowledgement

- **Private channel**: Report security vulnerabilities or safety-relevant compiler/runtime defects privately via GitHub Private Vulnerability Reporting on `kcenon/salus-lang` (do not open public issues for unpatched vulnerabilities).
- **Initial acknowledgement SLA**: Within **48 hours** of receipt, the maintainer (`kcenon`) acknowledges receipt, assigns an internal tracking ID (`CVD-YYYY-NNN`), and begins triage.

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

- **Maintainer responsibility**: Produce a reproducible patched release (`provenance.json`), updated `sbom.cdx.json`, signed `SHA256SUMS`, and regression tests.
- **Operator/deployer responsibility**: Verify downloaded binaries against `SHA256SUMS` and run `salus verify-binary` / deployment integrity self-check (`check_deployment_integrity`) before placing patched builds into service.

## 6. Internal Records and Simulated Defect Drill

- **G4 regulatory decision package**: [docs/prereg/g4-decision-package.md](docs/prereg/g4-decision-package.md)
- **Automated simulated CVD drill**: `python3 -IB tools/cvd_drill.py`
- **Verification test suite**: `python3 -IB tests/prototype/test_cvd_drill.py -v`

## SOUP Lifecycle Review and Upstream Advisory Triage

- **90-day scheduled review & pre-release refresh**: Every declared SOUP entry in [`spec/soup-inventory.md`](spec/soup-inventory.md) and [`runtime/adapters/kcenon.lock.json`](runtime/adapters/kcenon.lock.json) is reviewed at least once every **90 days** (`SOUP_REVIEW_CADENCE_DAYS = 90`) and prior to every release candidate tag, updating `support_status`, `eol_date`, and upstream CVE status.
- **72-hour upstream SOUP advisory triage SLA**: Newly published CVEs or upstream advisories affecting declared embedded, linked, or `kcenon` SOUP components are triaged within **72 hours** (`MAX_SOUP_TRIAGE_HOURS = 72`) alongside the 48-hour initial report acknowledgment SLA, with exposure assessment and mitigation/pin updates recorded through [`tools/cvd_drill.py`](tools/cvd_drill.py).
