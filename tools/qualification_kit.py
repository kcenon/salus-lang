#!/usr/bin/env python3
"""Exercise a selected Salus toolchain on a synthetic Class B fixture (#71, #27)."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(HERE))

import salus_evidence  # noqa: E402


def _build_traceability_from_matrix(matrix: dict, observed_sites_by_fn: dict[str, int]) -> list[dict]:
    req_impls: dict[str, list[str]] = {}
    req_tests: dict[str, list[str]] = {}
    mir_total_by_fn: dict[str, int] = {}

    for fn in matrix["functions"]:
        fn_name = fn["name"]
        mir_total_by_fn[fn_name] = int(fn["mir_decision_points"])
        for row in (*fn["requirements"], *fn["risk_controls"]):
            req_impls.setdefault(row["id"], []).append(fn_name)
        for vid in fn["verifies"]:
            req_tests.setdefault(vid, []).append(fn_name)

    rows = []
    for rid in sorted(set(req_impls) | set(req_tests)):
        impls = req_impls.get(rid, [])
        tests = req_tests.get(rid, [])
        covered = sum(observed_sites_by_fn.get(fn, 0) for fn in impls)
        total = sum(mir_total_by_fn.get(fn, 0) for fn in impls)
        pct = round((covered / total) * 100.0, 1) if total > 0 else 0.0
        rows.append({
            "id": rid,
            "implementations": impls,
            "tests": tests,
            "mir_decision_covered": covered,
            "mir_decision_total": total,
            "mir_decision_pct": pct,
            "complete": bool(impls and tests and total > 0 and covered == total),
        })
    return rows

DEFAULT_COMPILER = Path(os.environ.get("SALUS_BIN", ROOT / "compiler/prototype/build/salus"))
TOOL_VERSION = "0.1.6"
SAMPLE_CLASS_B_SOURCE = """#![safety_class(B)]
module sample_infusion_guard;

#[req("REQ-INF-01")]
#[risk_control("RC-DOSE-LIMIT", hazard = "H-SAMPLE-01")]
fn check_rate(rate_ml_h: i32) -> bool {
    if rate_ml_h <= 0 { false } else { rate_ml_h <= 500 }
}

#[test]
#[verifies("REQ-INF-01", "RC-DOSE-LIMIT")]
fn test_check_rate() {
    assert(!check_rate(0));
    assert(check_rate(1));
    assert(check_rate(500));
    assert(!check_rate(501));
}

fn main() {
    assert(!check_rate(0));
    assert(check_rate(1));
    assert(check_rate(500));
    assert(!check_rate(501));
    io::println("sample passed");
}
"""
EXPECTED_IDS = {"REQ-INF-01", "RC-DOSE-LIMIT"}


def _git_head() -> str:
    try:
        return subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True,
                                       stderr=subprocess.DEVNULL, timeout=10).strip()
    except (OSError, subprocess.SubprocessError):
        return "unknown"


def _sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _require(ok: bool, reason: str) -> None:
    if not ok:
        raise ValueError(reason)


def _exercise(compiler: Path, work: Path) -> dict:
    def run(*args: str, expected: int = 0) -> subprocess.CompletedProcess[str]:
        result = subprocess.run(args, cwd=work, capture_output=True, text=True, timeout=90)
        detail = result.stderr or result.stdout
        _require(result.returncode == expected,
                 f"{Path(args[0]).name} {' '.join(args[1:])} exited {result.returncode}: {detail[:1000]}")
        return result

    def salus(*args: str, expected: int = 0) -> subprocess.CompletedProcess[str]:
        return run(str(compiler), *args, expected=expected)

    runtime = compiler.parent / "libsalus_rt.a"
    compiler_hash, runtime_hash = _sha256(compiler), _sha256(runtime)
    version_out = salus("--version").stdout.strip()
    _require(version_out == f"salus {TOOL_VERSION}", f"unexpected salus version: {version_out!r}")
    host_platform = f"{platform.system()}-{platform.machine()}"
    safety_manual_hash = _sha256(ROOT / "docs/safety-manual.md")
    soup_inventory_hash = _sha256(ROOT / "spec/soup-inventory.md")
    kcenon_lock_hash = _sha256(ROOT / "runtime/adapters/kcenon.lock.json")
    kit_sha256 = _sha256(Path(__file__).resolve())
    evidence_tool_sha256 = _sha256(ROOT / "tools/salus_evidence.py")
    usability_handoff_path = ROOT / "usability/reconciliation-cli-handoff.json"
    usability_handoff_sha256 = _sha256(usability_handoff_path)
    usability_handoff = json.loads(usability_handoff_path.read_text(encoding="utf-8"))
    source = work / "sample_infusion_guard.sal"
    source.write_text(SAMPLE_CLASS_B_SOURCE, encoding="utf-8")
    source_hash = _sha256(source)
    salus("check", source.name)

    # Class B negative controls: missing #[req], Class A import, missing allow(plaintext) reason, unmarked unsafe.
    invalid = work / "missing_req.sal"
    invalid.write_text("#![safety_class(B)]\nmodule negative;\nexport fn api() {}\nfn main() {}\n", encoding="utf-8")
    diagnostic = salus("check", invalid.name, expected=1).stderr
    _require("[E_PROFILE]" in diagnostic and "#[req(" in diagnostic, "Class B negative control failed")

    (work / "mod_a.sal").write_text(
        "#![safety_class(A)]\nmodule mod_a;\nexport fn helper() -> i32 { 1 }\n", encoding="utf-8"
    )
    import_a = work / "class_b_import_a.sal"
    import_a.write_text(
        '#![safety_class(B)]\nmodule class_b_import_a;\nimport mod_a;\n'
        '#[req("R1")]\nexport fn api() -> i32 { mod_a::helper() }\nfn main() {}\n',
        encoding="utf-8",
    )
    diag_import_a = salus("check", import_a.name, expected=1).stderr
    _require("[E_PROFILE]" in diag_import_a and "[CL-13]" in diag_import_a, "Class B importing Class A not rejected")

    pt_no_reason = work / "plaintext_no_reason.sal"
    pt_no_reason.write_text(
        '#![safety_class(B)]\nmodule pt_no_reason;\n'
        'fn main() {\n#[allow(plaintext, risk = "RC-1", phi = "no-phi")]\nlet x: i32 = 1;\nio::println(f"{x}");\n}\n',
        encoding="utf-8",
    )
    diag_pt = salus("check", pt_no_reason.name, expected=1).stderr
    _require("[E_TYPE]" in diag_pt and "Class B" in diag_pt, "Class B allow(plaintext) without reason not rejected")

    unmarked_unsafe = work / "unmarked_unsafe.sal"
    unmarked_unsafe.write_text(
        "#![safety_class(B)]\nmodule unmarked_unsafe;\nfn main() { let x: i32 = unsafe { 1 }; io::println(f\"{x}\"); }\n",
        encoding="utf-8",
    )
    diag_unsafe = salus("check", unmarked_unsafe.name, expected=1).stderr
    _require("[E_TYPE]" in diag_unsafe and '#[safety("' in diag_unsafe, "Unmarked unsafe block not rejected")

    audit = json.loads(salus("audit", "--safety-class", "B", "--json", source.name).stdout)
    unsafe_inv = audit.get("unsafe_blocks")
    plaintext_allows = audit.get("plaintext_allows")
    extern_functions = audit.get("extern_functions")
    _require(
        isinstance(unsafe_inv, list)
        and isinstance(plaintext_allows, list)
        and isinstance(extern_functions, list),
        "unexpected salus audit output",
    )
    unsafe_violations = [f"{b.get('function', '?')}:{b.get('line', '?')}" for b in unsafe_inv]
    profile_errors: list[str] = []
    _require(
        not unsafe_violations and not plaintext_allows and not extern_functions,
        "unexpected unsafe, plaintext, or extern usage in Class B sample",
    )

    tests = json.loads(salus("test", "--engines=both", "--json", source.name).stdout)
    case, = tests["cases"]
    _require(tests["engines"] == "both" and not tests["errors"] and case["status"] == "passed"
             and case["name"] == "test_check_rate" and set(case["verifies"]) == EXPECTED_IDS,
             "expected the three-engine boundary test to pass")

    matrix = json.loads(salus("coverage-matrix", "--json", source.name).stdout)
    guard, = (fn for fn in matrix["functions"] if fn["name"] == "check_rate")
    links = guard["requirements"] + guard["risk_controls"]
    _require(guard["mir_decision_points"] == matrix["total_decision_points"] == 1
             and {row["id"] for row in links if row["verified"] is True} == EXPECTED_IDS,
             "unexpected MIR decisions or requirement links")
    traced = salus("run", "--engine", "mir", "--trace-mir", source.name)
    # The sample has a single conditional. Require both edges at that source location.
    line, = (i for i, text in enumerate(SAMPLE_CLASS_B_SOURCE.splitlines(), 1) if text.startswith("    if "))
    hits = re.findall(r"^hit mir\.branch\.(true|false) (\d+:\d+)$", traced.stderr, re.MULTILINE)
    _require(set(hits) == {("true", f"{line}:5"), ("false", f"{line}:5")}, "missing MIR branch outcome")
    trace = _build_traceability_from_matrix(matrix, {"check_rate": len({site for _, site in hits})})
    _require(len(trace) == 2 and {row["id"] for row in trace if row["complete"]} == EXPECTED_IDS,
             "incomplete requirement traceability")

    artifact = work / "sample_infusion_guard.bin"
    salus("build", "--release", "-o", artifact.name, source.name)
    artifact_hash = _sha256(artifact)
    _require(run(str(artifact)).stdout == traced.stdout == "sample passed\n", "unexpected sample output")
    prov = json.loads(salus("provenance", "-b", artifact.name, "--json", source.name).stdout)
    _require(prov["profile"] == "release" and prov["reproducible"] is True and prov["host_release_comparison"] == "match"
             and prov["source_digest"] == source_hash and prov["binary_digest"] == artifact_hash,
             "release rebuild or digest mismatch")
    commit = _git_head()
    import subprocess as _subprocess

    git_dirty = bool(
        _subprocess.run(
            ["git", "-C", str(ROOT), "status", "--porcelain"],
            check=True,
            text=True,
            capture_output=True,
        ).stdout.strip()
    )
    mir_digest = str(prov.get("mir_digest", ""))
    _require(
        len(mir_digest) == 64 and mir_digest == matrix.get("mir_digest"),
        "mir_digest mismatch between provenance and coverage-matrix",
    )
    prov.update(
        artifact=artifact.name,
        kit_repository_head=commit,
        kit_repository_dirty=git_dirty,
        compiler_sha256=compiler_hash,
        runtime_sha256=runtime_hash,
        tool_version=TOOL_VERSION,
        host_platform=host_platform,
        kit_sha256=kit_sha256,
        evidence_tool="tools/salus_evidence.py",
        evidence_tool_sha256=evidence_tool_sha256,
        usability_handoff="usability/reconciliation-cli-handoff.json",
        usability_handoff_sha256=usability_handoff_sha256,
        safety_manual="docs/safety-manual.md",
        safety_manual_sha256=safety_manual_hash,
        soup_inventory="spec/soup-inventory.md",
        soup_inventory_sha256=soup_inventory_hash,
        kcenon_lock="runtime/adapters/kcenon.lock.json",
        kcenon_lock_sha256=kcenon_lock_hash,
        linked_issues=["#27", "#71"],
    )
    sbom = json.loads(salus("sbom", "--json", source.name).stdout)
    by_name = {c["name"]: c for c in sbom["components"]}
    component = by_name[source.name]
    _require(sbom["bomFormat"] == "CycloneDX" and sbom.get("specVersion") == "1.5"
             and component["hashes"] == [{"alg": "SHA-256", "content": source_hash}]
             and "monocypher" in by_name and "picosha2" in by_name
             and all(c.get("scope") in ("required", "optional", "excluded") for c in sbom["components"]),
             "sample SBOM mismatch")

    def evidence(binary: str, output: str, expected: int):
        return salus("evidence", "--binary", binary, "--safety-class", "B", "-o", output, source.name, expected=expected)

    salus("build", "-o", "debug.bin", source.name)
    refused = evidence("debug.bin", "rejected", 2)
    _require("does not match" in refused.stderr and not (work / "rejected/manifest.json").exists(),
             "non-release binary was not rejected")
    evidence(artifact.name, "cli", 0)
    cli_manifest = json.loads((work / "cli/manifest.json").read_text(encoding="utf-8"))
    _require(cli_manifest["release_only"] is True and cli_manifest["safety_class"] == "B"
             and cli_manifest["source_digest"] == source_hash and cli_manifest["binary_digest"] == artifact_hash
             and cli_manifest["mir_decision_points"] == matrix["total_decision_points"]
             and cli_manifest.get("mir_digest") == mir_digest, "CLI evidence mismatch")
    _require((_sha256(compiler), _sha256(runtime), _sha256(source), _sha256(artifact)) ==
             (compiler_hash, runtime_hash, source_hash, artifact_hash), "toolchain or sample changed during execution")

    usability_notes = {
        **usability_handoff,
        "safety_manual": "docs/safety-manual.md",
        "handoff_doc": "usability/reconciliation-cli-handoff.json",
        "scope": "synthetic sample",
    }
    py_refused = False
    try:
        salus_evidence.build_evidence_package(
            work / "rejected-py",
            "sample-infusion-guard",
            "B",
            "debug",
            prov,
            sbom,
            trace,
            unsafe_inv,
            usability_notes,
        )
    except ValueError as exc:
        py_refused = "E_EVIDENCE_PROFILE" in str(exc)
    _require(
        py_refused and not (work / "rejected-py").exists(),
        "salus_evidence.build_evidence_package did not refuse debug profile",
    )

    package = work / "evidence"
    manifest_path = salus_evidence.build_evidence_package(
        package,
        "sample-infusion-guard",
        "B",
        "release",
        prov,
        sbom,
        trace,
        unsafe_inv,
        usability_notes,
    )
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    _require(manifest["profile"] == "release" and manifest["safety_class"] == "B"
             and all((package / path).is_file() for path in manifest["files"]), "incomplete sample package")
    integrity = json.loads(salus("verify-binary", "--provenance", "evidence/provenance.json", artifact.name).stdout)
    _require(integrity["status"] == "verified" and integrity["binary_digest"] == artifact_hash,
             "packaged provenance does not verify the sample")
    tampered_artifact = work / f"{artifact.name}.tampered"
    bin_bytes = artifact.read_bytes()
    _require(len(bin_bytes) > 0, "empty compiled artifact")
    tampered_artifact.write_bytes(bin_bytes[:-1] + bytes([bin_bytes[-1] ^ 0xFF]))
    salus("verify-binary", "--provenance", "evidence/provenance.json", tampered_artifact.name, expected=1)
    for name, data in (("tests.json", tests), ("coverage-matrix.json", matrix)):
        (work / name).write_text(json.dumps(data, indent=2, sort_keys=True), encoding="utf-8")
    (work / "mir-trace.log").write_text(traced.stderr, encoding="utf-8")
    for tmp_path in (
        work / "debug.bin",
        work / "mod_a.sal",
        import_a,
        pt_no_reason,
        unmarked_unsafe,
        tampered_artifact,
    ):
        tmp_path.unlink()
    return {
        "status": "pass",
        "scope": "synthetic sample",
        "tool_version": TOOL_VERSION,
        "host_platform": host_platform,
        "kit_repository_head": commit,
        "kit_repository_dirty": git_dirty,
        "compiler_sha256": compiler_hash,
        "runtime_sha256": runtime_hash,
        "binary_sha256": artifact_hash,
        "mir_digest": mir_digest,
        "kit_sha256": kit_sha256,
        "evidence_tool_sha256": evidence_tool_sha256,
        "usability_handoff": "usability/reconciliation-cli-handoff.json",
        "usability_handoff_sha256": usability_handoff_sha256,
        "safety_manual": "docs/safety-manual.md",
        "safety_manual_sha256": safety_manual_hash,
        "soup_inventory": "spec/soup-inventory.md",
        "soup_inventory_sha256": soup_inventory_hash,
        "kcenon_lock": "runtime/adapters/kcenon.lock.json",
        "kcenon_lock_sha256": kcenon_lock_hash,
        "linked_issues": ["#27", "#71"],
        "external_ra_review": {
            "issue": "#71",
            "linked_evidence_issue": "#27",
            "status": "pending",
            "external_reviewers": 0,
            "blocking_findings": [],
        },
        "profile_errors": profile_errors,
        "unsafe_violations": unsafe_violations,
        "negative_controls_verified": [
            "missing_req",
            "class_b_import_a",
            "plaintext_no_reason",
            "unmarked_unsafe",
            "salus_evidence_debug_profile",
            "verify_binary_tampered",
        ],
        "traceability_rows": len(trace),
        "non_release_refused": True,
        "evidence_files": manifest["files"],
    }


def run_qualification_kit(compiler: Path = DEFAULT_COMPILER, output_dir: Path | None = None) -> dict:
    try:
        if output_dir is not None and (output_dir.exists() or output_dir.is_symlink()):
            raise ValueError(f"choose a new output directory: {output_dir}")
        with tempfile.TemporaryDirectory(prefix="salus-qual-kit-") as tmp:
            work = Path(tmp)
            report = _exercise(compiler.resolve(), work)
            if output_dir is not None:
                shutil.copytree(work, output_dir)
                (output_dir / "report.json").write_text(json.dumps(report, indent=2, sort_keys=True), encoding="utf-8")
            return report
    except (OSError, subprocess.SubprocessError, KeyError, TypeError, ValueError) as exc:
        return {"status": "fail", "scope": "synthetic sample", "error": str(exc)}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, default=DEFAULT_COMPILER)
    parser.add_argument("--output", type=Path, help="keep sample, binary, traces and report in a new directory")
    args = parser.parse_args()
    report = run_qualification_kit(args.compiler, args.output)
    print(json.dumps(report, indent=2, sort_keys=True))
    return 0 if report["status"] == "pass" else 1


if __name__ == "__main__":
    raise SystemExit(main())
