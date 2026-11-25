"""Prepare and rehearse the G1 comparison candidates without creating pilot sessions."""

import argparse
from hashlib import sha256
from io import BytesIO
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from zipfile import ZipFile, ZipInfo


HERE = Path(__file__).resolve().parent
PILOT = HERE.parent / "prototype-pilot"
OWNERSHIP = HERE.parent / "g1-ownership" / "candidates.json"
ROOT = HERE.parents[1]
sys.path.insert(0, str(PILOT))
import pilot


DOMAINS = ("unit", "frame", "phi", "ownership")
FAMILIES = ("A", "B")
CASE_IDS = tuple(f"{family}{n}" for family in FAMILIES for n in range(1, 5))
# The same operation must be pointed out in the editable starter under both inputs.
ANCHORS = ("first + window", ".distance(", "info(id)", "pending.lane",
           "finish - marker", ".distance(", "stage [", "selected.port")
WRONG_EDITS = HERE / "public-only-edits.json"
PARTICIPANT_GUIDE = HERE / "participant.md"
ROLE = "technical_rehearsal"


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8"))


def load_candidates():
    historical, _ = pilot.load_cases()
    ownership = read_json(OWNERSHIP)
    if (not isinstance(ownership, list) or not all(isinstance(row, dict) for row in ownership)
            or [row.get("id") for row in ownership] != ["A4", "B4"]):
        raise ValueError("expected A4 and B4 in the ownership candidate file")
    cases = dict(historical)
    cases.update((row["id"], row) for row in ownership)
    for case_id in CASE_IDS:
        case = cases[case_id]
        if case["domain"] != DOMAINS[int(case_id[1]) - 1]:
            raise ValueError(f"{case_id}: domain does not match its bundle position")
        if not isinstance(case["brief"], str) or not case["brief"].strip():
            raise ValueError(f"{case_id}: missing brief")
        for stage in ("public", "hidden"):
            expected = case["expected_" + stage]
            if not isinstance(expected, str) or not expected.strip() or not expected.endswith("\n"):
                raise ValueError(f"{case_id}: {stage} output must end with a newline")
        for language in pilot.LANGUAGES:
            entry = case[language]
            for key in ("source", "reference", "public", "hidden"):
                if not isinstance(entry[key], str) or not entry[key].strip():
                    raise ValueError(f"{case_id}/{language}: missing {key}")
            codes = entry["codes"]
            if not isinstance(codes, list) or not codes or not all(isinstance(code, str) and code for code in codes):
                raise ValueError(f"{case_id}/{language}: no expected diagnostic codes")
    return cases


def bundle_cases(family):
    return tuple(case_id for case_id in CASE_IDS if case_id.startswith(family))


def participant_files(cases, case_ids, language):
    """Construct a fixed allowlist without serializing or copying entire case records."""
    files = {"README.md": PARTICIPANT_GUIDE.read_text(encoding="utf-8")}
    suffix = Path(pilot.TASK_FILE[language]).suffix
    for case_id in case_ids:
        case = cases[case_id]
        files[f"{case_id}/brief.txt"] = (
            f"{case['brief'].rstrip()}\n\n{pilot.output_rule(case)}\n\n"
            f"{case['expected_public']}"
        )
        files[f"{case_id}/{pilot.TASK_FILE[language]}"] = case[language]["source"]
        files[f"{case_id}/public-main{suffix}"] = case[language]["public"]
    return files


def participant_zip(cases, case_ids, language):
    output = BytesIO()
    with ZipFile(output, "w") as archive:
        for name, content in sorted(participant_files(cases, case_ids, language).items()):
            info = ZipInfo(name)
            info.create_system = 3
            info.external_attr = 0o100644 << 16
            archive.writestr(info, content.encode("utf-8"))
    return output.getvalue()


def write_archive(destination, data):
    """Publish a complete ZIP without overwriting an existing file."""
    with tempfile.TemporaryDirectory(prefix=".salus-g1-", dir=destination.parent) as directory:
        staging = Path(directory) / "bundle.zip"
        staging.write_bytes(data)
        os.link(staging, destination)


def edited(source, before, after):
    if source.count(before) != 1:
        raise ValueError(f"expected one occurrence of edit anchor {before!r}")
    return source.replace(before, after, 1)


def canonical_diagnostic(stderr):
    # Rust writes unwieldy uom type names to a file in the evaluator's temporary cwd.
    return re.sub(r"'[^'\n]*[/\\]task\.long-type-\d+\.txt'", "'<temp>/task.long-type.txt'",
                  stderr).replace(str(ROOT) + os.sep, "")


def observed(bench, tools, case, language, source, stage):
    result = pilot.evaluate(bench, tools, case, language, source, stage)
    return {
        "kind": result.kind,
        "stdout": result.stdout,
        "stderr": canonical_diagnostic(result.stderr),
        "accepted": pilot.is_correct(bench, case, stage, result),
    }, result


def check_candidate(bench, tools, case, language, anchor, wrong):
    entry = case[language]
    diagnostic = None
    stages = {}
    for stage in bench.STAGES:
        context = f"{case['id']}/{language}/{stage}"
        starter, result = observed(bench, tools, case, language, entry["source"], stage)
        location = re.search(r"task\.(?:rs|sal):(\d+):(\d+)", result.stderr)
        lines = entry["source"].splitlines()
        if result.kind != "compile_error" or not pilot.mentions_code(result, entry["codes"]) or not location:
            raise ValueError(f"{context}: starter diagnostic did not match\n{starter['stderr']}")
        line, column = map(int, location.groups())
        if not 1 <= line <= len(lines) or anchor not in lines[line - 1]:
            raise ValueError(f"{context}: diagnostic missed the starter operation {anchor!r}")
        current = {"line": line, "column": column, "stderr": starter["stderr"]}
        if diagnostic is not None and diagnostic != current:
            raise ValueError(f"{context}: public and hidden starter diagnostics differ")
        diagnostic = current
        reference, _ = observed(bench, tools, case, language, entry["reference"], stage)
        wrong_edit, _ = observed(bench, tools, case, language, wrong, stage)
        if not reference["accepted"]:
            raise ValueError(f"{context}: reference did not pass\n{reference}")
        if wrong_edit["kind"] != "ok" or wrong_edit["stderr"] or wrong_edit["accepted"] != (stage == "public"):
            raise ValueError(f"{context}: wrong edit did not pass only the public inputs\n{wrong_edit}")
        stages[stage] = {"reference": reference, "wrong_edit": wrong_edit}
    return {"starter": diagnostic, "stages": stages}


def rust_debug_check(bench, tools, case):
    source = edited(case["rust"]["source"], "stage [{}] {}", "stage [{:?}] {}")
    stages = {}
    for stage in bench.STAGES:
        actual, _ = observed(bench, tools, case, "rust", source, stage)
        expected = case["expected_" + stage].replace("stage ", "stage [PatientId(<redacted>)] ")
        if actual["kind"] != "ok" or actual["stderr"] or actual["accepted"] or actual["stdout"] != expected:
            raise ValueError(f"B3/rust/{stage}: Debug-formatting edit behaved differently\n{actual}")
        stages[stage] = actual
    return stages


def command_output(*args):
    return subprocess.check_output(args, cwd=ROOT, text=True, timeout=30).strip()


def input_hashes(bench):
    paths = [pilot.CASES_PATH, OWNERSHIP, WRONG_EDITS, PARTICIPANT_GUIDE, Path(__file__),
             Path(pilot.__file__), Path(bench.__file__), bench.RUST_MANIFEST,
             bench.RUST_MANIFEST.with_name("Cargo.lock")]
    paths.extend(sorted(bench.RUST_MANIFEST.parent.glob("src/**/*.rs")))
    return {path.relative_to(ROOT).as_posix(): sha256(path.read_bytes()).hexdigest() for path in paths}


def verify(cases):
    bench = pilot.load_bench()
    tools = pilot.prepare_toolchain(bench)
    edits = read_json(WRONG_EDITS)
    if set(edits) != set(pilot.CASE_IDS):
        raise ValueError("wrong edits must cover all six historical cases")
    checks = {}
    for case_id, anchor in zip(CASE_IDS, ANCHORS):
        case = cases[case_id]
        checked = checks[case_id] = {"domain": case["domain"], "languages": {}}
        for language in pilot.LANGUAGES:
            entry = case[language]
            wrong = (edited(entry["source"], *edits[case_id][language])
                     if case_id in edits else entry["incorrect"])
            checked["languages"][language] = check_candidate(bench, tools, case, language, anchor, wrong)
        print(f"{case_id}: Salus, Rust", file=sys.stderr, flush=True)
    return {
        "purpose": ROLE,
        "participants_observed": 0,
        "frozen_for_participants": False,
        "tools": {
            "checkout_commit": command_output("git", "rev-parse", "HEAD"),
            "compiler_tree_at_checkout": command_output("git", "rev-parse", "HEAD:compiler/prototype"),
            "compiler_worktree_clean": not command_output(
                "git", "status", "--porcelain", "--untracked-files=all", "--", "compiler/prototype"
            ),
            "salus_sha256": sha256(Path(tools["salus"]).read_bytes()).hexdigest(),
            "rustc": command_output(tools["rustc"], "-Vv"),
            "cargo": command_output("cargo", "-V"),
        },
        "inputs_sha256": input_hashes(bench),
        "bundle_zip_sha256": {f"{family}-{lang}": sha256(participant_zip(cases, bundle_cases(family), lang)).hexdigest()
                              for family in FAMILIES for lang in pilot.LANGUAGES},
        "task_zip_sha256": {f"{case_id}-{lang}": sha256(participant_zip(cases, (case_id,), lang)).hexdigest()
                            for case_id in CASE_IDS for lang in pilot.LANGUAGES},
        "cases": checks,
        "rust_b3_debug_edit": rust_debug_check(bench, tools, cases["B3"]),
    }


def check_public(case, language, source):
    # The evaluator for this command receives only the public input and output oracle.
    public = {
        "id": case["id"],
        "domain": case["domain"],
        "expected_public": case["expected_public"],
        language: {"public": case[language]["public"]},
    }
    bench = pilot.load_bench()
    tools = pilot.prepare_toolchain(bench)
    result = pilot.evaluate(bench, tools, public, language, source, "public")
    sys.stdout.write(result.stdout)
    sys.stderr.write(canonical_diagnostic(result.stderr))
    return int(not pilot.is_correct(bench, public, "public", result))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("verify", help="write private technical rehearsal evidence as JSON to stdout")
    export = commands.add_parser("export", help="write a whole rehearsal bundle for operator use")
    export.add_argument("family", choices=FAMILIES)
    export.add_argument("language", choices=pilot.LANGUAGES)
    export.add_argument("output", type=Path)
    release = commands.add_parser("release", help="write only the current task for the participant")
    release.add_argument("case_id", choices=CASE_IDS)
    release.add_argument("language", choices=pilot.LANGUAGES)
    release.add_argument("output", type=Path)
    check = commands.add_parser("check-public", help="operator check of an editable task on its public inputs")
    check.add_argument("case_id", choices=CASE_IDS)
    check.add_argument("language", choices=pilot.LANGUAGES)
    check.add_argument("task", type=Path)
    args = parser.parse_args(argv)
    try:
        cases = load_candidates()
        if args.command == "verify":
            print(json.dumps(verify(cases), ensure_ascii=False, indent=2, sort_keys=True))
        elif args.command in ("export", "release"):
            case_ids = bundle_cases(args.family) if args.command == "export" else (args.case_id,)
            write_archive(args.output, participant_zip(cases, case_ids, args.language))
        else:
            return check_public(cases[args.case_id], args.language, args.task.read_text(encoding="utf-8"))
    except (KeyError, TypeError, ValueError, OSError, subprocess.SubprocessError, pilot.InfraError) as error:
        print(f"g1 comparison: {error}", file=sys.stderr)
        return 3
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
