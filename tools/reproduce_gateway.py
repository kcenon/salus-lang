#!/usr/bin/env python3
"""Replay the synthetic gateway checks from an installed or source-built toolchain."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ORACLES = ("async_enum_box_branch", "async_enum_moved_batch", "async_enum_owned_cleanup")


def git(*args: str) -> str:
    # Use the checkout owner's Git settings. Only the tested programs get a
    # temporary HOME, so an existing checkout trust decision is preserved.
    return subprocess.check_output(["git", "-C", ROOT, *args], text=True, timeout=30).strip()


def install(build: Path, work: Path, env: dict) -> Path:
    """Exercise the release installer in a private prefix with the CLI distribution."""
    package = work / "package"
    (package / "bin").mkdir(parents=True)
    for name in ("salus", "libsalus_rt.a"):
        shutil.copy2(build / name, package / "bin")
    for name in ("VERSION", "LICENSE", "NOTICE", "TRADEMARKS.md", "THIRD-PARTY-NOTICES.txt"):
        shutil.copy2(ROOT / name, package)
    for directory in ("stdlib/salus", "runtime/abi"):
        shutil.copytree(ROOT / directory, package / "share/salus" / directory)
    shutil.copy2(ROOT / "tools/install-release.sh", package / "install.sh")
    prefix = work / "prefix"
    subprocess.run(["sh", package / "install.sh", "--prefix", prefix], cwd=work, env=env,
                   stdout=subprocess.DEVNULL, check=True, timeout=60)
    return prefix / "bin/salus"


def replay(role: str, build: Path, work: Path) -> dict:
    env = {key: val for key, val in os.environ.items() if not key.startswith("SALUS_")}
    env.update(HOME=str(work), XDG_STATE_HOME=str(work / "state"), SALUS_CACHE_DIR=str(work / "cache"))
    binary = install(build, work, env) if role == "user" else build / "salus"

    def run(*args):
        return subprocess.check_output(args, cwd=work, env=env, text=True, timeout=180)

    version = (ROOT / "VERSION").read_text().strip()
    if run(binary, "--version").strip() != f"salus {version}":
        raise ValueError("compiler version differs from VERSION")
    shutil.copytree(ROOT / "examples/hospital_gateway", work / "gateway")
    run(binary, "verify", "--report", "report", "--report-format", "json",
        "gateway/hospital_gateway.salproj")
    report = json.loads((work / "report/verification-report.json").read_text())
    trace = report["traceability"]
    ids = sorted({tag for case in report["tests"]["cases"] for tag in case["verifies"]})
    if (report["overall_status"] != "passed" or trace["issue_count"] or
            not trace["all_inputs_checked"] or trace["verified_count"] != trace["total_ids"] or
            trace["total_ids"] < 7 or len(ids) != trace["total_ids"]):
        raise ValueError("incomplete gateway verification or requirement trace")

    fixtures = work / "oracles"
    fixtures.mkdir()
    for name in ORACLES:
        shutil.copy2(ROOT / "tests/run/declarative" / f"{name}.sal", fixtures)
    oracles = json.loads(run(binary, "test", "--json", "--engines=both", "oracles"))
    if oracles["errors"] or sorted(case["name"] for case in oracles["cases"]) != list(ORACLES):
        raise ValueError("missing or failed independent engine fixtures")
    cases = report["tests"]["cases"] + oracles["cases"]
    if len(report["tests"]["cases"]) < 3 or any(
        c["status"] != "passed" or c["engines"] != ["mir", "native"] for c in cases
    ):
        raise ValueError("both engines must run and pass every case")

    if role == "maintainer":
        run(sys.executable, "-IB", ROOT / "tests/prototype/test_rt_db_crash_recovery.py",
            binary, "ImagingRecovery", "-v")

    runtime = (work / "prefix/lib/salus" if role == "user" else build) / "libsalus_rt.a"
    return {
        "schema": "salus.gateway_reproduction.v1", "role": role,
        "source_commit": git("rev-parse", "HEAD"),
        "tracked_changes": bool(git("status", "--porcelain", "-uno")),
        "platform": f"{platform.system()}-{platform.machine()}", "version": version,
        "compiler_sha256": hashlib.sha256(binary.read_bytes()).hexdigest(),
        "runtime_sha256": hashlib.sha256(runtime.read_bytes()).hexdigest(),
        "verified_ids": ids, "cases": {c["name"]: c["engines"] for c in cases},
        "imaging_recovery": "passed" if role == "maintainer" else "not_run",
        "regulatory_scope": report["regulatory_scope"],
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--role", choices=("user", "maintainer"), required=True)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "compiler/prototype/build")
    parser.add_argument("--compare-user", type=Path, help="require a matching user run on this revision")
    args = parser.parse_args()
    commit = git("rev-parse", "HEAD")
    if args.compare_user:
        other = json.loads(args.compare_user.read_text())
        if args.role != "maintainer" or other.get("role") != "user":
            parser.error("compare a maintainer run with a user report")
        if other.get("source_commit") != commit:
            parser.error("reports differ in source_commit")
    with tempfile.TemporaryDirectory(prefix="salus-reproduce-") as tmp:
        report = replay(args.role, args.build_dir.resolve(), Path(tmp))
    if report["source_commit"] != commit:
        parser.error("checkout changed during verification")
    if args.compare_user:
        if report["tracked_changes"] or other.get("tracked_changes") is not False:
            parser.error("use clean checkouts to compare results")
        for key in ("schema", "version", "verified_ids", "cases", "regulatory_scope"):
            if report[key] != other.get(key):
                parser.error(f"reports differ in {key}")
        report["user_results_match"] = True
    print(json.dumps(report, indent=2, sort_keys=True))


if __name__ == "__main__":
    main()
