#!/usr/bin/env python3
"""Check G2 coverage floors and compare synthetic observations with a fixed plan.

    python3 audit.py plan PLAN
    python3 audit.py compare PLAN MIR_JSON NATIVE_JSON
"""

import argparse
import hashlib
import json
import re
import sys

GROUPS = ("mir", "panic", "concurrency")
FORMS = ("salus", "scenario")
ENGINES = ("mir", "native")
TOKEN = re.compile(r"[a-z][a-z0-9.-]*")

PLAN_KEYS = {"version", "points", "cases"}
POINT_KEYS = {"id", "group", "minimum"}
CASE_KEYS = {"id", "form", "input", "schedule", "points", "effects", "outcome"}
EVIDENCE_KEYS = {"version", "kind", "engine", "plan_sha256", "clock", "io", "runs"}
ROW_KEYS = {"id", "schedule", "hits", "effects", "outcome"}
PANIC_KEYS = {"code", "site"}


class InvalidInput(Exception):
    """Raised for unreadable files, malformed JSON, schema or metadata errors."""


def reject_duplicate_keys(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise InvalidInput("duplicate JSON key %r" % key)
        result[key] = value
    return result


def reject_constant(name):
    raise InvalidInput("nonstandard numeric constant %s" % name)


def read_bytes(path, label):
    try:
        with open(path, "rb") as handle:
            return handle.read()
    except OSError as exc:
        raise InvalidInput("%s: cannot read file %r: %s" % (label, path, exc.strerror or exc))


def parse_json(data, label):
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise InvalidInput("%s: invalid UTF-8: %s" % (label, exc))
    try:
        return json.loads(
            text,
            object_pairs_hook=reject_duplicate_keys,
            parse_constant=reject_constant,
        )
    except InvalidInput as exc:
        raise InvalidInput("%s: %s" % (label, exc))
    except ValueError as exc:
        raise InvalidInput("%s: invalid JSON: %s" % (label, exc))
    except RecursionError:
        raise InvalidInput("%s: invalid JSON: nesting too deep" % label)


def require_object(value, keys, where):
    if not isinstance(value, dict):
        raise InvalidInput("%s: expected a JSON object" % where)
    missing = sorted(keys - set(value))
    extra = sorted(set(value) - keys)
    if missing:
        raise InvalidInput("%s: missing field(s) %s" % (where, ", ".join(missing)))
    if extra:
        raise InvalidInput("%s: unexpected field(s) %s" % (where, ", ".join(extra)))
    return value


def require_list(value, where, nonempty=False):
    if not isinstance(value, list):
        raise InvalidInput("%s: expected a JSON array" % where)
    if nonempty and not value:
        raise InvalidInput("%s: must be a nonempty array" % where)


def require_text(value, where):
    if not isinstance(value, str) or not value.strip():
        raise InvalidInput("%s: expected a nonblank string" % where)
    try:
        value.encode("utf-8")
    except UnicodeEncodeError:
        raise InvalidInput("%s: string contains an unpaired surrogate" % where)


def require_token(value, where):
    if not isinstance(value, str) or not TOKEN.fullmatch(value):
        raise InvalidInput("%s: expected a lower-case token matching [a-z][a-z0-9.-]*" % where)
    return value


def require_version(value, where):
    if isinstance(value, bool) or not isinstance(value, int) or value != 1:
        raise InvalidInput("%s: version must be the integer 1" % where)


def require_literal(value, expected, where):
    if not isinstance(value, str) or value != expected:
        raise InvalidInput("%s: must be %s" % (where, json.dumps(expected)))


def require_effects(value, where):
    require_list(value, where)
    for index, effect in enumerate(value):
        require_text(effect, "%s[%d]" % (where, index))


def require_outcome(value, where):
    if not isinstance(value, dict):
        raise InvalidInput("%s: expected a JSON object" % where)
    if set(value) == {"return"}:
        require_text(value["return"], where + ".return")
    elif set(value) == {"panic"}:
        panic = require_object(value["panic"], PANIC_KEYS, where + ".panic")
        require_text(panic["code"], where + ".panic.code")
        require_text(panic["site"], where + ".panic.site")
    else:
        raise InvalidInput('%s: must be exactly {"return": ...} or {"panic": {...}}' % where)


def require_unique_known_points(value, known, where, nonempty):
    require_list(value, where, nonempty=nonempty)
    seen = set()
    for index, point in enumerate(value):
        item = "%s[%d]" % (where, index)
        require_token(point, item)
        if point not in known:
            raise InvalidInput("%s: unknown point %r" % (item, point))
        if point in seen:
            raise InvalidInput("%s: duplicate point %r" % (item, point))
        seen.add(point)


def require_panic_assignment(case, points, where):
    """Panic-group points are terminal: at most one per case, and only on a panic outcome."""
    panic_points = [p for p in case["points"] if points[p]["group"] == "panic"]
    if len(panic_points) > 1:
        raise InvalidInput(
            "%s.points: assigns more than one terminal panic point (%s)"
            % (where, ", ".join(panic_points))
        )
    if panic_points and "panic" not in case["outcome"]:
        raise InvalidInput(
            "%s.outcome: panic point %r requires a panic outcome" % (where, panic_points[0])
        )


def validate_plan(document):
    require_object(document, PLAN_KEYS, "plan")
    require_version(document["version"], "plan.version")
    require_list(document["points"], "plan.points", nonempty=True)
    require_list(document["cases"], "plan.cases", nonempty=True)

    points = {}
    for index, point in enumerate(document["points"]):
        where = "plan.points[%d]" % index
        require_object(point, POINT_KEYS, where)
        point_id = require_token(point["id"], where + ".id")
        if point_id in points:
            raise InvalidInput("%s: duplicate point id %r" % (where, point_id))
        if point["group"] not in GROUPS:
            raise InvalidInput("%s.group: must be one of %s" % (where, ", ".join(GROUPS)))
        minimum = point["minimum"]
        if isinstance(minimum, bool) or not isinstance(minimum, int) or minimum < 1:
            raise InvalidInput("%s.minimum: must be a positive integer" % where)
        points[point_id] = point

    present = {point["group"] for point in points.values()}
    for group in GROUPS:
        if group not in present:
            raise InvalidInput("plan.points: group %r has no points" % group)

    cases = {}
    inputs = {}
    for index, case in enumerate(document["cases"]):
        where = "plan.cases[%d]" % index
        require_object(case, CASE_KEYS, where)
        case_id = require_token(case["id"], where + ".id")
        if case_id in cases:
            raise InvalidInput("%s: duplicate case id %r" % (where, case_id))
        if case["form"] not in FORMS:
            raise InvalidInput('%s.form: must be "salus" or "scenario"' % where)
        require_text(case["input"], where + ".input")
        require_token(case["schedule"], where + ".schedule")
        key = (case["input"], case["schedule"])
        if key in inputs:
            raise InvalidInput(
                "%s: case %r duplicates the input and schedule of case %r"
                % (where, case_id, inputs[key])
            )
        require_unique_known_points(case["points"], points, where + ".points", nonempty=True)
        require_effects(case["effects"], where + ".effects")
        require_outcome(case["outcome"], where + ".outcome")
        require_panic_assignment(case, points, where)
        inputs[key] = case_id
        cases[case_id] = case

    return points, cases


def count_coverage(points, cases):
    """Distinct cases per point; distinct schedules for concurrency points."""
    seen = {point_id: set() for point_id in points}
    for case_id, case in cases.items():
        for point_id in case["points"]:
            if points[point_id]["group"] == "concurrency":
                seen[point_id].add(case["schedule"])
            else:
                seen[point_id].add(case_id)
    return {point_id: len(members) for point_id, members in seen.items()}


def floor_failures(points, counts, label):
    failures = []
    for point_id, point in points.items():
        unit = "distinct schedules" if point["group"] == "concurrency" else "distinct cases"
        if counts[point_id] < point["minimum"]:
            failures.append(
                "point %s: %s coverage is %d %s, below minimum %d"
                % (point_id, label, counts[point_id], unit, point["minimum"])
            )
    return failures


def validate_evidence(document, engine, plan_sha, points, cases):
    label = "%s evidence" % engine
    require_object(document, EVIDENCE_KEYS, label)
    require_version(document["version"], label + ".version")
    require_literal(document["kind"], "synthetic", label + ".kind")
    require_literal(document["engine"], engine, label + ".engine")
    if document["plan_sha256"] != plan_sha:
        raise InvalidInput("%s.plan_sha256: does not match the plan SHA-256 %s" % (label, plan_sha))
    require_literal(document["clock"], "virtual", label + ".clock")
    require_literal(document["io"], "scripted", label + ".io")
    require_list(document["runs"], label + ".runs")

    rows = {}
    for index, row in enumerate(document["runs"]):
        where = "%s.runs[%d]" % (label, index)
        require_object(row, ROW_KEYS, where)
        case_id = require_token(row["id"], where + ".id")
        if case_id not in cases:
            raise InvalidInput("%s.id: unknown case %r" % (where, case_id))
        if case_id in rows:
            raise InvalidInput("%s.id: duplicate row for case %r" % (where, case_id))
        require_token(row["schedule"], where + ".schedule")
        require_unique_known_points(row["hits"], points, where + ".hits", nonempty=False)
        require_effects(row["effects"], where + ".effects")
        require_outcome(row["outcome"], where + ".outcome")
        rows[case_id] = row
    return rows


def case_row_failures(case_id, case, engine, row):
    if row is None:
        return ["case %s: %s row is missing" % (case_id, engine)]
    failures = []
    prefix = "case %s: %s" % (case_id, engine)
    if row["schedule"] != case["schedule"]:
        failures.append(
            "%s schedule is %r, expected %r" % (prefix, row["schedule"], case["schedule"])
        )
    if row["effects"] != case["effects"]:
        failures.append(
            "%s effects are %s, expected %s"
            % (prefix, json.dumps(row["effects"], ensure_ascii=False),
               json.dumps(case["effects"], ensure_ascii=False))
        )
    if row["outcome"] != case["outcome"]:
        failures.append(
            "%s outcome is %s, expected %s"
            % (prefix, json.dumps(row["outcome"], ensure_ascii=False, sort_keys=True),
               json.dumps(case["outcome"], ensure_ascii=False, sort_keys=True))
        )
    hits = set(row["hits"])
    for point_id in case["points"]:
        if point_id not in hits:
            failures.append("%s hits lack required point %s" % (prefix, point_id))
    return failures


def load_plan(path):
    data = read_bytes(path, "plan")
    plan_sha = hashlib.sha256(data).hexdigest()
    points, cases = validate_plan(parse_json(data, "plan"))
    return plan_sha, points, cases


def points_report(points, planned, matched=None):
    report = {}
    for point_id, point in points.items():
        entry = {"minimum": point["minimum"], "planned": planned[point_id]}
        if matched is not None:
            entry["matched"] = matched[point_id]
        report[point_id] = entry
    return report


def run_plan(args):
    plan_sha, points, cases = load_plan(args.plan)
    planned = count_coverage(points, cases)
    failures = floor_failures(points, planned, "planned")
    status = "plan-gap" if failures else "plan-ready"
    return {
        "status": status,
        "plan_sha256": plan_sha,
        "cases": len(cases),
        "points": points_report(points, planned),
        "failures": failures,
    }, (1 if failures else 0)


def run_compare(args):
    plan_sha, points, cases = load_plan(args.plan)
    evidence = {}
    for engine, path in zip(ENGINES, (args.mir_json, args.native_json)):
        label = "%s evidence" % engine
        document = parse_json(read_bytes(path, label), label)
        evidence[engine] = validate_evidence(document, engine, plan_sha, points, cases)

    planned = count_coverage(points, cases)
    failures = floor_failures(points, planned, "planned")

    matched_cases = {}
    for case_id, case in cases.items():
        case_failures = []
        for engine in ENGINES:
            row = evidence[engine].get(case_id)
            case_failures.extend(case_row_failures(case_id, case, engine, row))
        if case_failures:
            failures.extend(case_failures)
        else:
            matched_cases[case_id] = case

    matched = count_coverage(points, matched_cases)
    failures.extend(floor_failures(points, matched, "matched"))
    status = "rehearsal-gap" if failures else "rehearsal-match"
    return {
        "status": status,
        "plan_sha256": plan_sha,
        "cases": len(cases),
        "points": points_report(points, planned, matched),
        "failures": failures,
    }, (1 if failures else 0)


def build_parser():
    parser = argparse.ArgumentParser(
        prog="audit.py",
        description="Check planned G2 coverage or compare two synthetic observation files.",
    )
    commands = parser.add_subparsers(dest="command")
    commands.required = True

    plan_cmd = commands.add_parser("plan", help="check plan coverage floors")
    plan_cmd.add_argument("plan", metavar="PLAN")
    plan_cmd.set_defaults(handler=run_plan)

    compare_cmd = commands.add_parser("compare", help="compare synthetic evidence to the plan")
    compare_cmd.add_argument("plan", metavar="PLAN")
    compare_cmd.add_argument("mir_json", metavar="MIR_JSON")
    compare_cmd.add_argument("native_json", metavar="NATIVE_JSON")
    compare_cmd.set_defaults(handler=run_compare)
    return parser


def main(argv=None):
    args = build_parser().parse_args(argv)
    try:
        report, code = args.handler(args)
    except InvalidInput as exc:
        report, code = {"status": "invalid", "error": str(exc)}, 2
    sys.stdout.write(json.dumps(report, indent=2) + "\n")
    return code


if __name__ == "__main__":
    sys.exit(main())
