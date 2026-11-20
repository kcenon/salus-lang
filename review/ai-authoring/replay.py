"""Replay a paired Salus authoring run locally and measure optional reviewer edits."""
import argparse
import difflib
from functools import lru_cache
import json
import os
from pathlib import Path
import re
import shutil
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path[:0] = [str(HERE), str(ROOT / "tools/doccheck"), str(ROOT / "review/prototype-pilot")]
import bench
from collect import BRIEF_VERSIONS, digest, read_trial
from design_syntax import DesignGrammar, Source
from protocol import BAD_UNITS, harness, job_events, plan


@lru_cache(maxsize=1)
def grammar():
    return DesignGrammar((ROOT / "spec/grammar.ebnf").read_text(encoding="utf-8"))


def source_form(source, style):
    # Reuse the design lexer so comments and quoted words do not count as loops.
    lexer = Source(grammar(), source).lexer
    pos = lexer.skip(0)
    tokens = []
    while pos < len(source):
        token = lexer.token(pos)
        tokens.append(token.text)
        pos = lexer.skip(token.end)
    words = {t.text for t in lexer.tokens.values() if t.kind == "word"}
    other = "while" if style == "for" else "for"
    at = tokens.index("module")
    return tokens[at:at + 3] == ["module", "study", ";"], style in words and other not in words


def run(argv, work, timeout, *, compiler=False):
    result = bench._run([str(a) for a in argv], cwd=work, env=os.environ,
                        timeout=timeout, limit=1024 * 1024)
    if compiler:
        bench._check_salus_fault(str(argv[1]), result)
    return result


def failure(result):
    if result.timed_out:
        return "timeout"
    if result.overflowed:
        return "output limit exceeded"
    if result.returncode:
        return f"exit {result.returncode}: {result.stderr.decode(errors='replace').strip()[-500:]}"
    return None


def matches_jobs(stderr):
    order = []
    starts = []
    for line in stderr.splitlines():
        if not re.fullmatch(r"task=\d+ .+", line):
            return False
        event = re.fullmatch(r"task=0 (spawn-job|collect) child=(\d+)", line)
        if event:
            order.append((event[1], int(event[2])))
        event = re.fullmatch(r"task=(\d+) job-start priority=(\w+)", line)
        if event:
            starts.append((int(event[1]), event[2]))
    expected_order, priorities = job_events()
    return order == expected_order and sorted(starts) == sorted(priorities.items())


def execute_draft(compiler, file, work, case, expected):
    flags = ["--trace-tasks"] if case == "jobs" else []
    native = work / "native"
    built = run([compiler, "build", *flags, "-o", native, file.name], work, 60, compiler=True)
    problem = failure(built)
    if problem:
        raise RuntimeError("native build of checked program failed: " + problem)
    workers = ["--job-workers", "2", "--job-worker-order", "High,Low",
               "--job-worker-order", "Low,High"] if case == "jobs" else []
    outcomes = {}
    for engine, cmd in (("ast", [compiler, "run", *flags, file.name]),
                        ("mir", [compiler, "run", "--engine", "mir", *flags, file.name]),
                        ("native", [native, *workers])):
        result = run(cmd, work, 5, compiler=engine != "native")
        reason = failure(result)
        if not reason and result.stdout != expected.encode():
            reason = "unexpected stdout"
        if not reason:
            valid_trace = matches_jobs(result.stderr.decode()) if case == "jobs" else not result.stderr
            if not valid_trace:
                reason = "unexpected trace"
        outcomes[engine] = reason or "passed"
    return outcomes


def grade(trial, source, compiler):
    with tempfile.TemporaryDirectory(prefix="salus-author-grade-") as tmp:
        work = Path(tmp)
        file = work / "draft.sal"
        file.write_bytes(source.encode())
        fmt = run([compiler, "fmt", file.name], work, 15, compiler=True)
        formatted = None if failure(fmt) else fmt.stdout.decode()
        driver, expected = harness(trial.case)
        prefix = source + "\n"
        file.write_bytes((prefix + driver).encode())
        check = run([compiler, "check", file.name], work, 15, compiler=True)
        diagnostic = failure(check)
        row = dict(compiled=diagnostic is None, diagnostic=diagnostic,
                   formatted_bytes=None if formatted is None else len(fmt.stdout),
                   formatted_lines=None if formatted is None else fmt.stdout.count(b"\n"),
                   module_ok=None, signature_ok=None, style_ok=None, engines={}, unit_rejections=[], passed=False)
        if diagnostic:
            return row, formatted
        if formatted is None:
            raise RuntimeError("formatter rejected a checked draft")
        row["module_ok"], row["style_ok"] = source_form(formatted, trial.style)
        # The driver checks parameter types but can discard a return value.
        # Inspect that the published function actually returns the promised type.
        inspected = run([compiler, "inspect", file.name], work, 15, compiler=True)
        if failure(inspected):
            raise RuntimeError("cannot inspect the checked driver: " + failure(inspected))
        name, result_type = ("late", "i32") if trial.case == "latency" else ("publish", "void")
        row["signature_ok"] = any(s["kind"] == 12 and s["name"] == name and
                                  s["detail"].endswith(") -> " + result_type)
                                  for s in json.loads(inspected.stdout)["symbols"])
        row["engines"] = execute_draft(compiler, file, work, trial.case, expected)
        if trial.case == "latency":
            at = prefix.count("\n") + 1
            for probe in BAD_UNITS:
                file.write_bytes((prefix + probe + "\n").encode())
                result = run([compiler, "check", "--library", file.name], work, 15, compiler=True)
                hit = re.search(rf"^draft\.sal:{at}:\d+: \[E_UNIT\]", result.stderr.decode(), re.M)
                row["unit_rejections"].append(result.returncode == 1 and bool(hit))
        row["passed"] = (row["module_ok"] and row["signature_ok"] and row["style_ok"]
                         and all(v == "passed" for v in row["engines"].values())
                         and all(row["unit_rejections"]))
        return row, formatted


def changes(before, after):
    old, new = before.splitlines(), after.splitlines()
    ops = difflib.SequenceMatcher(None, old, new, autojunk=False).get_opcodes()
    added = sum(j2 - j1 for tag, _, _, j1, j2 in ops if tag != "equal")
    removed = sum(i2 - i1 for tag, i1, i2, _, _ in ops if tag != "equal")
    return dict(added_lines=added, removed_lines=removed)


def paired(rows):
    pairs = {}
    for row in rows:
        pairs.setdefault((row["case"], row["repeat"]), {})[row["style"]] = row
    result = []
    for (case, repeat), sides in pairs.items():
        old, new = sides["while"], sides["for"]
        delta = None
        if (old["first"]["passed"] and new["first"]["passed"] and
                (old["model"], old["cli"]) == (new["model"], new["cli"])):
            delta = dict(formatted_bytes=new["first"]["formatted_bytes"] - old["first"]["formatted_bytes"],
                         output_tokens=new["tokens"]["outputTokens"] - old["tokens"]["outputTokens"],
                         elapsed_ms=new["elapsed_ms"] - old["elapsed_ms"])
        result.append(dict(case=case, repeat=repeat, for_minus_while=delta))
    return result


def replay(root, compiler, reviewed=None, brief=None):
    rows = []
    for trial in plan():
        source, call = read_trial(root, trial, brief)
        brief = call.get("brief", "original")
        first, formatted = grade(trial, source, compiler)
        row = dict(id=trial.name, case=trial.case, style=trial.style, repeat=trial.repeat,
                   model=call["model"], cli=call["cli"], tokens=call["tokens"],
                   elapsed_ms=call["elapsed_ms"], duration_ms=call["duration_ms"],
                   usage_cost_usd=call["usage_cost_usd"], cost_basis=call["cost_basis"],
                   first=first, review=None)
        path = reviewed / (trial.name + ".sal") if reviewed else None
        if path and path.is_file():
            revision = path.read_bytes().decode()
            revised, normalized = grade(trial, revision, compiler)
            if formatted is not None and normalized is not None:
                diff = changes(formatted, normalized)
                basis = "formatted"
            else:
                diff = changes(source, revision)
                basis = "raw"
            row["review"] = dict(grade=revised, basis=basis, **diff)
        rows.append(row)
    return dict(brief=brief, trials=rows, pairs=paired(rows))


def show(report):
    print(f"\n{report['brief']} — {sum(r['first']['passed'] for r in report['trials'])}/8 first drafts passed")
    print("trial                 check  passed    formatted B  output tokens  review result and edits")
    for row in report["trials"]:
        first, review = row["first"], row["review"]
        edits = "pending"
        if review:
            status = "passed" if review["grade"]["passed"] else "failed"
            edits = f"{status} +{review['added_lines']}/−{review['removed_lines']} ({review['basis']})"
        size = first["formatted_bytes"] if first["formatted_bytes"] is not None else "—"
        print(f"{row['id']:<21} {str(first['compiled']):5}  {str(first['passed']):8}  {size:>11}  "
              f"{row['tokens']['outputTokens']:>13}  {edits}")
    print("\nfor minus while (passed pairs, same model and CLI)")
    for pair in report["pairs"]:
        delta = pair["for_minus_while"]
        detail = (f"{delta['formatted_bytes']:+d} bytes, {delta['output_tokens']:+d} output tokens"
                  if delta else "unpaired")
        print(f"{pair['case']} {pair['repeat']}: {detail}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, nargs="?", help="a collected run; defaults to both recorded runs")
    parser.add_argument("--salus", type=Path, default=ROOT / "compiler/prototype/build/salus")
    parser.add_argument("--reviewed", type=Path, help="look for a reviewer copy named TRIAL-ID.sal")
    parser.add_argument("--json", action="store_true")
    parser.add_argument("--require-pass", action="store_true",
                        help="exit 1 if a submitted revision or an unrevised first draft fails")
    args = parser.parse_args()
    if args.reviewed and not args.reviewed.is_dir():
        parser.error("--reviewed must name an existing directory")
    if not shutil.which(os.environ.get("SALUS_CLANGXX") or "clang++"):
        parser.error("clang++ or SALUS_CLANGXX is required for the native check")
    compiler = args.salus.resolve()
    try:
        if args.directory:
            runs = [replay(args.directory, compiler, args.reviewed)]
        else:
            runs = [replay(HERE / "observed" / brief, compiler,
                           args.reviewed / brief if args.reviewed else None, brief) for brief in BRIEF_VERSIONS]
        report = dict(compiler_sha256=digest(compiler.read_bytes()),
                      runtime_sha256=digest(compiler.with_name("libsalus_rt.a").read_bytes()), runs=runs)
    except (OSError, RuntimeError, ValueError, KeyError) as exc:
        parser.exit(2, f"replay failed: {exc}\n")
    if args.json:
        print(json.dumps(report, indent=2, ensure_ascii=False))
    else:
        for series in runs:
            show(series)
    return int(args.require_pass and any(not (r["review"]["grade"] if r["review"] else r["first"])["passed"]
                                         for series in runs for r in series["trials"]))


if __name__ == "__main__":
    sys.exit(main())
