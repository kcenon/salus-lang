"""Execute the supported G2 sources and schedules on the MIR VM and host native backend."""
import argparse
import hashlib
import json
from pathlib import Path
import platform
import re
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
import audit


# Named scenario sites map to a particular source expression, not just an error code.
SITES = {
    "unwind-assert": (13, 9, "assert(", "check-state"),
    "out-of-bounds": (5, 11, "[", "read-index"),
    "div-zero": (4, 18, "/", "divide"),
    "overflow-add": (4, 18, "+", "checked-add"),
    "precondition": (4, 5, "pre(", "positive-input"),
    "postcondition": (4, 5, "post(", "positive-result"),
}
PANICS = {
    "panic.assert": ("assert", "assertion failed"),
    "panic.index": ("bounds", "array index out of bounds"),
    "panic.integer-div-zero": ("integer-div-zero", "i32 division by zero"),
    "panic.integer-overflow": ("overflow", "i32 overflow in `+`"),
    "panic.pre": ("pre", "precondition failed in `positive`"),
    "panic.post": ("post", "postcondition failed in `positive`"),
}
BRANCH_INPUTS = {"branch-true": 1, "branch-false": 0}
CHANNEL_CASES = {"channel-ready", "channel-suspend"}
ATOMIC_CASES = {"atomic-before", "atomic-after"}
SCHEDULED = {**dict.fromkeys(CHANNEL_CASES, "channel"), **dict.fromkeys(ATOMIC_CASES, "atomic"),
             "timeout-cancel": "timeout"}
CASES = {*SCHEDULED, "argument-order", "nested-call", "drop-normal", *BRANCH_INPUTS, *SITES}
HIT = re.compile(r"hit ([a-z.-]+) ([1-9][0-9]*):([1-9][0-9]*)")
RESULT = re.compile(r"result (unit|i32:(?:0|-?[1-9][0-9]*))")


def source_for(case):
    name = case["id"]
    if case["form"] == "salus":
        return case["input"]
    if name in SCHEDULED:
        return (ROOT / "examples" / (SCHEDULED[name] + ".sal")).read_text(encoding="utf-8")
    if name in BRANCH_INPUTS:
        example = (ROOT / "examples/branches.sal").read_text(encoding="utf-8")
        functions, main, _ = example.partition("\nfn main()")
        if not main:
            raise ValueError("cannot locate the branch example's entry point")
        return functions + f"\nfn main() -> i32 {{ sign({BRANCH_INPUTS[name]}) }}\n"
    return (HERE / "sources" / (name + ".sal")).read_text(encoding="utf-8")


def run(args, cwd, merge=False):
    return subprocess.run(args, cwd=cwd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT if merge else subprocess.PIPE, encoding="utf-8", timeout=60)


def check_sites(source, sites, scenario, errors):
    lines = source.splitlines()
    for row, col, token in sites:
        if row > len(lines) or not lines[row - 1].startswith(token, col - 1):
            errors.append(f"{scenario} operation site differs from the registered example")


def channel_schedule(name, source, events, errors):
    # Anchor each point to the actual operation in the shared example. A send
    # or join may itself be ready even when the receiving task has to park.
    sites = {"spawn": (10, 11, "spawn("), "send": (4, 8, "send("),
             "receive": (11, 27, "recv("), "join": (9, 5, "task::scope(")}
    check_sites(source, sites.values(), "channel", errors)

    def step(task, event, point, site):
        row, col, _ = sites[site]
        return [f"hit task.{point} {row}:{col}", f"task={task} {event}"]

    ready = name == "channel-ready"
    edge = "await-ready" if ready else "await-suspend"
    spawn = step(0, "spawn child=1", "spawn", "spawn")
    send = step(1, "await-ready op=send", "await-ready", "send") + step(1, "send", "send", "send")
    poll = step(0, edge + " op=receive", edge, "receive")
    if ready:
        expected = spawn + send + ["task=1 finish"] + poll
    else:
        expected = spawn + poll + send + ["task=0 wake op=receive", "task=1 finish"]
    expected += step(0, "receive", "receive", "receive") + ["stdout:7"]
    expected += step(0, "await-ready op=join", "await-ready", "join")
    expected += step(0, "join", "scope-join", "join") + ["task=0 finish"]
    actual = [e for e in events if e.startswith(("task=", "hit task.", "stdout:", "audit:"))]
    if actual != expected:
        errors.append("channel poll, wake, transfer, output or join differs from the registered schedule")
    polls = [e for e in actual if e.startswith("task=0 await-") and e.endswith(" op=receive")]
    if polls == ["task=0 await-ready op=receive"]:
        return "sender-first"
    if polls == ["task=0 await-suspend op=receive"]:
        return "receiver-first"
    return "unknown"


def timeout_schedule(source, events, errors):
    check_sites(source, [(14, 21, "task::timeout_at("), (9, 5, "time::sleep_until("),
                         (18, 5, "time::sleep_until("), (8, 17, "Guard {}")], "timeout", errors)
    expected = [
        "hit task.timer 14:21", "task=0 timer op=deadline tick=3", "task=0 spawn child=1",
        "task=0 await-suspend op=join", "task=1 await-suspend op=sleep",
        "hit task.timer 9:5", "task=1 timer op=sleep tick=5", "clock tick=3",
        "hit task.cancel 14:21", "task=0 cancel tick=3", "task=0 wake op=join reason=cancel",
        "task=1 wake op=sleep reason=cancel", "task=0 await-suspend op=join",
        "hit mir.drop.normal 8:17", "audit:drop-child", "task=1 finish reason=cancel",
        "task=0 wake op=join", "task=0 join", "stdout:timeout", "task=0 await-suspend op=sleep",
        "hit task.timer 18:5", "task=0 timer op=sleep tick=5", "clock tick=5",
        "task=0 wake op=sleep", "task=0 finish",
    ]
    actual = [e for e in events if e.startswith(("task=", "clock ", "stdout:", "audit:", "hit task.timer ",
                                                  "hit task.cancel ", "hit mir.drop.", "hit panic."))]
    if actual != expected:
        errors.append("deadline, cancellation, guard cleanup or final wake differs from the registered schedule")
        return "unknown"
    return "deadline-first"


def atomic_schedule(name, source, events, errors):
    check_sites(source, [(4, 10, "store("), (8, 22, "load(")], "atomic", errors)
    write = ["hit task.seqcst-store 4:10", "task=1 seqcst-store", "task=1 finish"]
    read = ["hit task.seqcst-load 8:22", "task=2 seqcst-load", "task=2 await-ready op=send",
            "task=2 send", "task=2 finish"]
    expected = ["task=0 spawn child=1", "task=0 spawn child=2", "task=0 await-suspend op=join"]
    expected += write + read if name == "atomic-before" else read + write
    expected += ["task=0 wake op=join", "task=0 join", "task=0 await-ready op=receive",
                 "task=0 receive", "task=0 finish"]
    actual = [e for e in events if e.startswith(("task=", "clock ", "stdout:", "audit:", "hit task.seqcst-"))]
    if actual != expected:
        errors.append("SeqCst operation sites or task order differ from the registered schedule")
    order = [e for e in actual if e.endswith((" seqcst-store", " seqcst-load"))]
    if order == ["task=1 seqcst-store", "task=2 seqcst-load"]:
        return "store-first"
    if order == ["task=2 seqcst-load", "task=1 seqcst-store"]:
        return "load-first"
    return "unknown"


def observe(case, source, process, points, events):
    name = case["id"]
    stdout, stderr = process.stdout, process.stderr
    errors = []
    hits, trace = [], []
    outcome = None
    effects = [line for line in events if line.startswith(("stdout:", "audit:"))]
    if stdout != "".join(line + "\n" for line in stdout.splitlines()):
        errors.append("stdout contained an incomplete or unexpected line ending")
    lines = stderr.splitlines()
    if stderr != "".join(s + "\n" for s in lines):
        errors.append("stderr contained an incomplete or unexpected line ending")
    panic = None
    for i, line in enumerate(lines):
        hit = HIT.fullmatch(line)
        result = RESULT.fullmatch(line)
        if hit:
            point, row, col = hit.groups()
            loc = (int(row), int(col))
            if panic and not (name == "unwind-assert" and point in ("mir.drop.unwind", "mir.return")):
                errors.append("unexpected execution after primary panic: " + line)
            if point not in points:
                errors.append("unknown coverage point " + point)
            if point not in hits:
                hits.append(point)
            trace.append([point, *loc])
            if point.startswith("panic.") and panic is None:
                panic = (point, loc)
        elif name in SCHEDULED and line.startswith(("task=", "clock ")):
            continue  # Checked in order with the hit sites and stdout below.
        elif line.startswith("audit:"):
            continue  # Its position relative to stdout is recorded by the merged run.
        elif result and i == len(lines) - 1 and process.returncode == 0 and panic is None:
            outcome = {"return": result[1]}
        elif panic and i == len(lines) - 1 and process.returncode == 1 and name in SITES:
            row, col, token, site = SITES[name]
            code, message = PANICS.get(panic[0], (None, None))
            location = f"{name}.sal:{row}:{col}: [E_RUNTIME] {message}"
            source_lines = source.splitlines()
            if (line == location and panic[1] == (row, col) and row <= len(source_lines) and
                    source_lines[row - 1].startswith(token, col - 1)):
                outcome = {"panic": {"code": code, "site": site}}
            else:
                errors.append("unexpected panic site or diagnostic: " + line)
        else:
            errors.append("unexpected stderr: " + line)
    if outcome is None:
        errors.append(f"missing final outcome (exit {process.returncode})")
    if name in ("drop-normal", "unwind-assert"):
        mode = "unwind" if name == "unwind-assert" else "normal"
        expected = ["stdout:body"]
        cleanup = []
        source_lines = source.splitlines()
        if mode == "unwind":
            expected.append("hit panic.assert 13:9")
        for row, col, label in ((11, 21, "drop-inner"), (9, 17, "drop-outer")):
            if row > len(source_lines) or not source_lines[row - 1].startswith("Guard {", col - 1):
                errors.append("guard construction site does not match the registered source")
            drop = [f"hit mir.drop.{mode} {row}:{col}", "audit:" + label]
            expected.extend(drop)
            cleanup.extend([*drop, "hit mir.return 5:16"])
        observed = [e for e in events if e.startswith(("stdout:", "audit:", "hit mir.drop.", "hit panic."))]
        if observed != expected:
            errors.append("guard drop sites or effect order differ from the registered scenario")
        if mode == "unwind" and "hit panic.assert 13:9" in events:
            if events[events.index("hit panic.assert 13:9") + 1:-1] != cleanup:
                errors.append("execution after the assertion differs from the two destructor bodies")
    schedule = "serial"
    if name in CHANNEL_CASES:
        schedule = channel_schedule(name, source, events, errors)
    elif name in ATOMIC_CASES:
        schedule = atomic_schedule(name, source, events, errors)
    elif name == "timeout-cancel":
        schedule = timeout_schedule(source, events, errors)
    return {"schedule": schedule, "hits": hits, "trace": trace, "effects": effects,
            "outcome": outcome, "timeline": events}, errors


def timeline(separate, merged):
    stdout, stderr = separate.stdout.splitlines(), separate.stderr.splitlines()
    output = set(stdout)
    events = merged.stdout.splitlines()
    # The registered cases have distinct program and trace lines.
    # Compare both streams again in one pipe to check their actual interleaving.
    if (output.intersection(stderr) or merged.returncode != separate.returncode or
            [line for line in events if line in output] != stdout or
            [line for line in events if line not in output] != stderr or
            not stderr or not events or events[-1] != stderr[-1]):
        return [], ["combined output or terminal event differs from the separate streams"]
    return [("stdout:" + line) if line in output else line for line in events], []


def measure_case(case, source, salus, directory, points, builds=None, *, sanitize_native=False):
    name = case["id"]
    scheduled = name in SCHEDULED
    stem = SCHEDULED.get(name, name)
    path = directory / (stem + ".sal")
    data = source.encode("utf-8")
    native = directory / (stem + (".sanitized.out" if sanitize_native else ".out"))
    flags = ["--trace-mir", "--trace-result"]
    schedule = ["--schedule", case["schedule"]] if scheduled else []
    if scheduled:
        flags.append("--trace-tasks")
    result = {"id": name, "source_sha256": hashlib.sha256(data).hexdigest(), "engines": {}, "failures": []}
    # Each pair of schedules executes one binary twice with different runtime arguments.
    key = (native, data, tuple(flags))
    if builds is not None and key in builds:
        built = builds[key]
    else:
        path.write_bytes(data)
        build_flags = ["--sanitize-native"] if sanitize_native else []
        built = run([salus, "build", "-o", native.name, *build_flags, *flags, path.name], directory)
        if builds is not None:
            builds[key] = built
    if built.returncode not in (0, 1):
        raise OSError(built.stderr.strip() or f"native build exited with code {built.returncode}")
    for engine in ("mir", "native"):
        if engine == "mir":
            command = [salus, "run", "--engine", "mir", *flags, *schedule, path.name]
        elif built.returncode != 0 or built.stdout or built.stderr:
            result["failures"].append("native build: " + (built.stderr or built.stdout or str(built.returncode)))
            continue
        else:
            result["native_sha256"] = hashlib.sha256(native.read_bytes()).hexdigest()
            command = [str(native), *schedule]
        separate = run(command, directory)
        events, ordering = timeline(separate, run(command, directory, merge=True))
        row, errors = observe(case, source, separate, points, events)
        errors.extend(ordering)
        result["engines"][engine] = row
        result["failures"].extend(f"{engine}: {msg}" for msg in errors)
        result["failures"].extend(audit.case_row_failures(name, case, engine, row))
        if name in BRANCH_INPUTS:
            opposite = "mir.branch.false" if name == "branch-true" else "mir.branch.true"
            if opposite in row["hits"]:
                result["failures"].append(f"{engine}: visited both sides of the single branch")
    engines = result["engines"]
    if "native" in engines and engines["mir"] != engines["native"]:
        result["failures"].append("MIR and native execution records differ")
    return result


def measure(salus, *, sanitize_native=False):
    plan_sha, points, cases = audit.load_plan(HERE / "plan.json")
    if not CASES <= cases.keys():
        raise ValueError("a measured case is missing from the registered plan")
    salus = salus.resolve()
    runtime_evidence = {}
    if sanitize_native:
        archive = salus.with_name("libsalus_rt_sanitized.a")
        if not archive.is_file():
            raise OSError(f"missing {archive} (run make sanitized-runtime)")
        runtime_evidence["native_runtime_sha256"] = hashlib.sha256(archive.read_bytes()).hexdigest()
        symbols = run(["nm", "-u", archive], archive.parent)
        if symbols.returncode != 0:
            raise OSError(f"cannot inspect {archive}: {symbols.stderr.strip()}")
        if "__asan_report_" not in symbols.stdout or "__ubsan_handle_" not in symbols.stdout:
            raise ValueError(f"{archive} lacks ASan/UBSan instrumentation (rebuild with make sanitized-runtime)")
    with tempfile.TemporaryDirectory(prefix="salus-mir-g2-") as tmp:
        builds = {}
        rows = [measure_case(c, source_for(c), salus, Path(tmp), points, builds, sanitize_native=sanitize_native)
                for name, c in cases.items() if name in CASES]
    if sanitize_native and hashlib.sha256(archive.read_bytes()).hexdigest() != runtime_evidence["native_runtime_sha256"]:
        raise OSError("native runtime changed during measurement")
    return {**coverage(points, cases, rows), **runtime_evidence, "plan_sha256": plan_sha,
            "compiler_sha256": hashlib.sha256(salus.read_bytes()).hexdigest(),
            "native_sanitizers": {"llvm": ["address"] if sanitize_native else [],
                                  "runtime": ["address", "undefined"] if sanitize_native else []},
            "host": f"{platform.system()}-{platform.machine()}", "runs": rows}


def coverage(points, cases, rows):
    attempted = {row["id"] for row in rows}
    matched = {row["id"]: cases[row["id"]] for row in rows if not row["failures"]}
    planned_counts = audit.count_coverage(points, cases)
    matched_counts = audit.count_coverage(points, matched)
    failures = audit.floor_failures(points, planned_counts, "planned")
    failures.extend(audit.floor_failures(points, matched_counts, "matched"))
    return {"status": "scalar-match" if len(matched) == len(cases) and not failures else "mismatch",
            "planned": len(cases), "measured": len(rows), "matched": len(matched),
            "unmeasured": [name for name in cases if name not in attempted],
            "points": audit.points_report(points, planned_counts, matched_counts), "floor_failures": failures}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--salus", type=Path, default=ROOT / "compiler/prototype/build/salus")
    parser.add_argument("--sanitize-native", action="store_true",
                        help="instrument generated LLVM with ASan and link the ASan/UBSan Salus runtime")
    args = parser.parse_args()
    try:
        report = measure(args.salus, sanitize_native=args.sanitize_native)
    except (OSError, ValueError, subprocess.TimeoutExpired, audit.InvalidInput) as exc:
        print(json.dumps({"status": "error", "error": str(exc)}, ensure_ascii=False))
        return 2
    print(json.dumps(report, ensure_ascii=False, indent=2))
    return int(report["status"] != "scalar-match")


if __name__ == "__main__":
    sys.exit(main())
