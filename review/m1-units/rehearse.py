#!/usr/bin/env python3
"""Black-box rehearsal of the Salus prototype's unit casts against oracle.py.

Exit 0: all selected cases pass; 1: at least one compiler mismatch;
2: infrastructure error (bad corpus, oracle contradiction, tool problems).
"""
import argparse
import json
import math
import os
import re
import subprocess
import sys
import tempfile
from fractions import Fraction

HERE = os.path.dirname(os.path.abspath(__file__))
CORPUS = os.path.join(HERE, "corpus.json")
DEFAULT_SALUS = os.path.join(HERE, "..", "..", "compiler", "prototype", "build", "salus")
TIMEOUT = 5
BUILD_TIMEOUT = 60
OUTCOMES = ("convert", "dimension", "precision")
PRECISION_LIMIT = 2 ** 53
VALUE_RE = re.compile(r"-?[0-9]+(\.[0-9]+)?\Z")
UNIT_RE = re.compile(r"[A-Za-z0-9%./]+\Z")
NUMBER_RE = re.compile(r"-?[0-9]+(\.[0-9]+)?([eE][-+]?[0-9]+)?\Z")
MODULE_NAME = "oracle_case.sal"
SHOWN_PATH = "<case-file>"


class Infra(Exception):
    def __init__(self, reason, case=None):
        super().__init__(reason)
        self.reason = reason
        self.case = case


def unique_object(pairs):
    obj = {}
    for key, value in pairs:
        if key in obj:
            raise Infra("corpus.json has duplicate member name %r" % key)
        obj[key] = value
    return obj


def load_cases(path):
    try:
        with open(path, "r", encoding="utf-8") as fh:
            data = json.load(fh, object_pairs_hook=unique_object)
    except (OSError, UnicodeDecodeError, ValueError) as exc:
        raise Infra("cannot read corpus.json: %s" % exc)
    if not isinstance(data, dict) or set(data) != {"families", "extra"}:
        raise Infra("corpus.json must be an object with exactly 'families' and 'extra'")
    families, extras = data["families"], data["extra"]
    if not isinstance(families, dict) or not families:
        raise Infra("'families' must be a non-empty object")
    if not isinstance(extras, list):
        raise Infra("'extra' must be an array")

    family_of = {}
    atoms = []
    for name, units in families.items():
        if not isinstance(units, list) or not units:
            raise Infra("family %r must be a non-empty array" % name)
        for unit in units:
            if not isinstance(unit, str) or not UNIT_RE.match(unit):
                raise Infra("family %r has malformed unit %r" % (name, unit))
            if unit in family_of:
                raise Infra("duplicate atom %r" % unit)
            family_of[unit] = name
            atoms.append(unit)

    cases = []
    for src in atoms:
        for dst in atoms:
            outcome = "convert" if family_of[src] == family_of[dst] else "dimension"
            cases.append({"id": "atom:%s:%s" % (src, dst), "value": "1",
                          "from": src, "to": dst, "outcome": outcome, "exact": None})

    required = ("id", "value", "from", "to", "outcome")
    for index, row in enumerate(extras):
        where = "extra[%d]" % index
        if not isinstance(row, dict):
            raise Infra("%s must be an object" % where)
        for key in required:
            if not isinstance(row.get(key), str) or not row[key]:
                raise Infra("%s missing or invalid field %r" % (where, key))
        unknown = set(row) - set(required) - {"exact"}
        if unknown:
            raise Infra("%s has unknown fields %s" % (where, sorted(unknown)), row["id"])
        cid, outcome = row["id"], row["outcome"]
        if outcome not in OUTCOMES:
            raise Infra("%s has unknown outcome %r" % (where, outcome), cid)
        if not VALUE_RE.match(row["value"]):
            raise Infra("%s has malformed value %r" % (where, row["value"]), cid)
        for key in ("from", "to"):
            if not UNIT_RE.match(row[key]):
                raise Infra("%s has malformed unit %r" % (where, row[key]), cid)
        exact = None
        if outcome == "dimension":
            if "exact" in row:
                raise Infra("%s: dimension rows must not have 'exact'" % where, cid)
        else:
            if not isinstance(row.get("exact"), str):
                raise Infra("%s: %s rows require string 'exact'" % (where, outcome), cid)
            try:
                exact = Fraction(row["exact"])
            except (ValueError, ZeroDivisionError):
                raise Infra("%s has malformed exact %r" % (where, row["exact"]), cid)
        cases.append({"id": cid, "value": row["value"], "from": row["from"],
                      "to": row["to"], "outcome": outcome, "exact": exact})

    seen = set()
    for case in cases:
        if case["id"] in seen:
            raise Infra("duplicate case id %r" % case["id"], case["id"])
        seen.add(case["id"])
    if not cases:
        raise Infra("corpus contains no cases")
    return cases


def check_oracle(cases):
    """Verify every declared outcome and exact value before any compiler runs.

    The outcome is classified from the unit scale factor alone, i.e.
    convert(1, from, to), never from the case's starting value."""
    sys.path.insert(0, HERE)
    try:
        from oracle import convert, DimensionError
    except Exception as exc:  # noqa: BLE001 - any import failure is infra
        raise Infra("cannot import oracle: %s: %s" % (type(exc).__name__, exc))
    for case in cases:
        cid, declared = case["id"], case["outcome"]
        try:
            factor = convert(Fraction(1), case["from"], case["to"])
        except DimensionError as exc:
            if declared == "dimension" and type(exc) is DimensionError:
                continue
            raise Infra("oracle raised %s for %s case" % (type(exc).__name__, declared), cid)
        except Exception as exc:  # noqa: BLE001
            raise Infra("oracle raised %s: %s" % (type(exc).__name__, exc), cid)
        if declared == "dimension":
            raise Infra("oracle converted a dimension case (factor %s)" % factor, cid)
        if type(factor) is not Fraction:
            raise Infra("oracle returned %s, not Fraction" % type(factor).__name__, cid)
        if factor <= 0:
            raise Infra("oracle scale factor %s is not positive" % factor, cid)
        needs_precision = max(factor.numerator, factor.denominator) > PRECISION_LIMIT
        if needs_precision != (declared == "precision"):
            raise Infra("declared outcome %s contradicts scale factor %s (%s)"
                        % (declared, factor, "precision" if needs_precision else "convert"), cid)
        result = Fraction(case["value"]) * factor
        if case["exact"] is not None and result != case["exact"]:
            raise Infra("oracle result %s contradicts stored exact %s" % (result, case["exact"]), cid)
        case["exact"] = result
        if declared == "convert":
            try:
                case["float"] = float(result)
            except OverflowError:
                raise Infra("exact value %s is not a finite binary64" % result, cid)


def source_for(case):
    return ("module oracle_case;\n"
            "fn main() {\n"
            "    io::println((%s[%s]) as f64[%s]);\n"
            "}\n" % (case["value"], case["from"], case["to"]))


def invoke(argv, phase, path, cid):
    timeout = BUILD_TIMEOUT if phase == "native-build" else TIMEOUT
    try:
        proc = subprocess.run(argv, stdin=subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              timeout=timeout, cwd=os.path.dirname(path))
    except subprocess.TimeoutExpired:
        raise Infra("%s timed out after %ss" % (phase, timeout), cid)
    except OSError as exc:
        what = "native program" if phase == "native-run" else "salus"
        raise Infra("cannot launch %s for %s: %s" % (what, phase, exc), cid)
    if proc.returncode not in (0, 1):
        if proc.returncode < 0:
            raise Infra("%s killed by signal %d" % (phase, -proc.returncode), cid)
        raise Infra("%s exited with unexpected code %d" % (phase, proc.returncode), cid)
    try:
        out = proc.stdout.decode("utf-8")
        err = proc.stderr.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise Infra("%s output is not UTF-8: %s" % (phase, exc), cid)
    return proc.returncode, out, err


def single_line(text, terminated):
    """Return the one line in text, or None if text is not exactly one line.

    At most one '\\n' or '\\r\\n' terminator is removed; any other CR or LF
    starts another line."""
    for end in ("\r\n", "\n"):
        if text.endswith(end):
            text = text[:-len(end)]
            break
    else:
        if terminated:
            return None
    if "\r" in text or "\n" in text:
        return None
    return text


def observed(rc, out, err, path):
    return {"returncode": rc,
            "stdout": out[:400].replace(path, SHOWN_PATH),
            "stderr": err[:400].replace(path, SHOWN_PATH)}


def judge_positive(case, phase, rc, out, err, path):
    exact = case["exact"]
    label = "" if case["to"] == "1" else " " + case["to"]
    expected = {"returncode": 0, "value": str(exact), "float": repr(case["float"]),
                "label": case["to"] if label else None}
    def fail(reason):
        return {"case": case["id"], "phase": phase, "reason": reason,
                "expected": expected, "observed": observed(rc, out, err, path)}
    if rc != 0:
        return fail("expected success, got exit %d" % rc)
    if err:
        return fail("unexpected stderr")
    if phase in ("check", "native-build"):
        return fail("unexpected stdout from %s" % phase) if out else None
    line = single_line(out, terminated=True)
    if line is None:
        return fail("expected exactly one output line")
    if label:
        if not line.endswith(label):
            return fail("wrong or missing unit label")
        number = line[:-len(label)]
    else:
        number = line
    if not NUMBER_RE.match(number):
        return fail("output is not a single decimal number followed by the expected label")
    value = float(number)
    if not math.isfinite(value) or value != case["float"]:
        return fail("wrong numeric value")
    return None


def judge_negative(case, phase, rc, out, err, path):
    pattern = re.compile(re.escape(path) + r":3:[1-9][0-9]*: \[E_UNIT\] \S.*")
    expected = {"returncode": 1, "stdout": "",
                "stderr": SHOWN_PATH + ":3:<col>: [E_UNIT] <message>",
                "why": case["outcome"]}
    def fail(reason):
        return {"case": case["id"], "phase": phase, "reason": reason,
                "expected": expected, "observed": observed(rc, out, err, path)}
    if rc != 1:
        return fail("expected E_UNIT rejection, got exit %d" % rc)
    if out:
        return fail("unexpected stdout")
    line = single_line(err, terminated=False)
    if line is None:
        return fail("expected exactly one stderr line")
    if not pattern.fullmatch(line):
        return fail("expected an E_UNIT diagnostic at line 3")
    return None


def run_case(salus, case, path, output=None):
    """Check one case and return its failures and individual backend verdicts."""
    with open(path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(source_for(case))
    cid = case["id"]
    positive = case["outcome"] == "convert"
    judge = judge_positive if positive else judge_negative
    check = invoke([salus, "check", path], "check", path, cid)
    check_fail = judge(case, "check", *check, path)
    if output is None:
        if check_fail:
            return [check_fail], {}
        ast = invoke([salus, "run", path], "run", path, cid)
        failure = judge(case, "run", *ast, path)
        return ([failure] if failure else []), {}

    mir = invoke([salus, "run", "--engine", "mir", path], "mir", path, cid)
    mir_fail = judge(case, "mir", *mir, path)
    if os.path.lexists(output):
        raise Infra("native output path already exists: %s" % output, cid)
    native = invoke([salus, "build", "-o", output, path], "native-build", path, cid)
    native_fail = judge(case, "native-build", *native, path)
    if native_fail is None and positive:
        if not os.path.isfile(output) or not os.access(output, os.X_OK):
            raise Infra("native build succeeded but output is missing or not executable", cid)
        native = invoke([output], "native-run", path, cid)
        native_fail = judge(case, "native-run", *native, path)
    elif native_fail is None and os.path.lexists(output):
        native_fail = {"case": cid, "phase": "native-build",
                       "reason": "rejected build left an output file",
                       "expected": {"output": "absent"},
                       "observed": observed(*native, path)}

    failures = [f for f in (check_fail, mir_fail, native_fail) if f]
    records = {"mir": mir, "native": native}
    if not positive:
        records["check"] = check
    if not failures and len(set(records.values())) > 1:
        failures.append({"case": cid, "phase": "differential",
                         "reason": "observed results differ",
                         "expected": "identical returncode, stdout and stderr",
                         "observed": {name: observed(*result, path) for name, result in records.items()}})
    return failures, {"mir": mir_fail is None, "native": native_fail is None}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--salus", help="path to the salus executable")
    parser.add_argument("--case", help="run only the case with this ID")
    parser.add_argument("--engines", choices=("ast", "both"), default="ast",
                        help="use the AST interpreter (default) or compare MIR and native execution")
    args = parser.parse_args(argv)
    both = args.engines == "both"
    engine_passed = {"mir": 0, "native": 0}
    failed_cases = 0

    salus = os.path.abspath(args.salus if args.salus is not None else DEFAULT_SALUS)
    try:
        cases = load_cases(CORPUS)
        if args.case is not None:
            cases = [c for c in cases if c["id"] == args.case]
            if not cases:
                raise Infra("unknown case id", args.case)
        check_oracle(cases)
        if not os.path.isfile(salus) or not os.access(salus, os.X_OK):
            raise Infra("salus executable not found or not executable: %s" % salus)
        failures = []
        try:
            with tempfile.TemporaryDirectory(prefix="salus-rehearse-") as tmp:
                path = os.path.join(os.path.realpath(tmp), MODULE_NAME)
                for index, case in enumerate(cases):
                    output = os.path.join(os.path.dirname(path), "native-%d" % index) if both else None
                    found, engines = run_case(salus, case, path, output)
                    failures.extend(found)
                    failed_cases += bool(found)
                    for engine, passed in engines.items():
                        engine_passed[engine] += passed
        except OSError as exc:
            raise Infra("temporary case file error: %s" % exc)
    except Infra as exc:
        report = {"status": "error", "reason": exc.reason}
        if exc.case is not None:
            report["case"] = exc.case
        print(json.dumps(report, indent=2))
        return 2

    counts = {k: sum(1 for c in cases if c["outcome"] == k) for k in OUTCOMES}
    report = {"status": "fail" if failures else "pass", "total": len(cases),
              "passed": len(cases) - failed_cases, "counts": counts,
              "failures": failures}
    if both:
        report["engines"] = "both"
        report["engine_passed"] = engine_passed
    print(json.dumps(report, indent=2))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
