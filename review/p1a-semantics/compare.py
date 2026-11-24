"""같은 축소 항을 독립 모델과 현재 Salus 소스 검사에 전달한다."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cases import CASES, CELL_CASES
from cell_model import evaluate
from cell_source import source as cell_source
from model import analyze


def emit(term, depth=1):
    indent = "    " * depth
    lines = []
    for operation, *args in term:
        if operation == "own" and len(args) == 1:
            name, = args
            lines.append(f'{indent}let {name} = Guard {{ label: "{name}" }};')
        elif operation == "move":
            target, source = args
            lines.append(f"{indent}let {target} = {source};")
        elif operation == "use":
            name, = args
            lines.append(f'{indent}note({name}.label, "use:{name}");')
        elif operation == "block":
            body, = args
            lines.extend([f"{indent}{{", *emit(body, depth + 1), f"{indent}}}"])
        elif operation == "add":
            operands, = args
            left, right = (f'argument("{label}", {value})' for label, value in operands)
            lines.append(f'{indent}sum({left}, {right});')
        elif operation == "panic":
            lines.append(f"{indent}assert(false);")
        else:
            raise ValueError(f"unsupported Salus translation: {operation}")
    return lines


def source(term):
    return "\n".join((
        "module model.comparison;",
        "struct Guard {",
        "    label: str;",
        '    ~Guard() { trace::audit(f"drop:{self.label}"); }',
        "}",
        "fn note(_value: str, event: str) { trace::audit(event); }",
        'fn argument(label: str, value: i32) -> i32 { trace::audit(f"arg:{label}"); value }',
        'fn sum(left: i32, right: i32) { trace::audit(f"sum:{left + right}"); }',
        "fn main() {",
        *emit(term),
        "}",
        "",
    ))


def invoke(salus, operation, source_file):
    return subprocess.run([salus, operation, str(source_file)], stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, check=False, text=True, timeout=15)


def compare(salus, term, path):
    expected, events = analyze(term)
    program = source(term).encode("utf-8")
    path.write_bytes(program)
    check = invoke(salus, "check", path)
    diagnostics = re.findall(r"\[(E_[A-Z_]+)\]", check.stdout)
    passed = (check.returncode, diagnostics) == ((1, [expected]) if expected else (0, []))
    report = {"source_sha256": sha256(program).hexdigest(), "model_diagnostic": expected,
              "check_exit": check.returncode, "compiler_diagnostics": diagnostics}
    if passed and expected is None:
        run = invoke(salus, "run", path)
        audits = [line.removeprefix("audit:") for line in run.stdout.splitlines()
                  if line.startswith("audit:")]
        runtime_diagnostics = re.findall(r"\[(E_[A-Z_]+)\]", run.stdout)
        panic = "panic:notify" in events
        # 감독자 알림은 이 시제품의 감사 스트림에 노출되지 않는다.
        expected_audits = [event for event in events if event != "panic:notify"]
        passed = (run.returncode, runtime_diagnostics, audits) == (
            1 if panic else 0, ["E_RUNTIME"] if panic else [], expected_audits)
        report.update(run_exit=run.returncode, runtime_diagnostics=runtime_diagnostics,
                      model_audits=expected_audits, compiler_audits=audits)
        if not passed:
            report["run_output"] = run.stdout
    if not passed:
        report["check_output"] = check.stdout
    report["passed"] = passed
    return report


# The model names the violated rule. This table projects it onto stable checks
# of the current compiler's diagnostic category and explanatory message.
CELL_DIAGNOSTICS = {
    "loan-owner-move": ("E_MOVE", "while a shared Cell reference is live"),
    "owner-already-moved": ("E_MOVE", "use of moved value"),
    "borrowed-capture": ("E_TYPE", "a move closure cannot capture &Cell<i32>"),
    "captured-owner-move": ("E_MOVE", "cannot move captured Cell"),
    "explicit-borrow": ("E_TYPE", "expected &owner or the name of a shared Cell reference"),
    "guard-cell-write": ("E_TYPE", "which can modify a Cell"),
    "guard-output": ("E_TYPE", "write output"),
    "argument-type": ("E_TYPE", "expects i32 but receives bool"),
    "closure-value": ("E_TYPE", "a local move closure can only be called by name"),
}


def process(args):
    result = subprocess.run(args, capture_output=True, check=False, timeout=30)
    return {"exit": result.returncode, "stdout": result.stdout.decode("utf-8"),
            "stderr": result.stderr.decode("utf-8")}


def diagnostic_found(stderr, expected):
    code, reason = expected
    lines = stderr.splitlines()
    return (len(lines) == 1 and re.findall(r"\[(E_[A-Z_]+)\]", stderr) == [code]
            and reason in lines[0])


# Generate one source for the production checker and all three engines. The
# independent model decides the expected diagnostic, output, and termination.
def compare_cell(salus, term, path):
    expected = evaluate(term)
    generated = cell_source(term).encode("utf-8")
    path.write_bytes(generated)
    report = {"source_sha256": sha256(generated).hexdigest(), "model_rule": expected.rule,
              "check": process((salus, "check", path))}
    check = report["check"]
    if expected.rule is not None:
        diagnostic = CELL_DIAGNOSTICS[expected.rule]
        report["expected_compiler_diagnostic"], report["expected_compiler_reason"] = diagnostic
        report["passed"] = (check["exit"] == 1 and check["stdout"] == ""
                            and diagnostic_found(check["stderr"], diagnostic))
        return report

    passed = check == {"exit": 0, "stdout": "", "stderr": ""}
    report.update(model_stdout=expected.stdout, model_run_exit=int(expected.panicked), passed=passed)
    if not passed:
        return report
    native = path.with_suffix(".native")
    runs = {
        "ast": process((salus, "run", "--engine", "ast", path)),
        "mir": process((salus, "run", "--engine", "mir", path)),
    }
    build = process((salus, "build", "-o", native, path))
    report.update(runs=runs, native_build=build)
    if build != {"exit": 0, "stdout": "", "stderr": ""}:
        report["passed"] = False
        return report
    runs["native"] = process((native,))
    report["passed"] = all(
        run["exit"] == int(expected.panicked) and run["stdout"] == expected.stdout
        and (diagnostic_found(run["stderr"], ("E_RUNTIME", "assertion failed"))
             if expected.panicked else run["stderr"] == "")
        for run in runs.values()
    )
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--salus", type=Path, required=True)
    selected = {**CASES, **CELL_CASES}
    parser.add_argument("--case", choices=selected)
    args = parser.parse_args()
    cases = (args.case,) if args.case else selected
    salus = args.salus.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="salus-model-") as directory:
        reports = {name: (compare_cell if name in CELL_CASES else compare)(
            salus, selected[name], Path(directory) / f"{name}.sal") for name in cases}
    print(json.dumps(reports, indent=2, ensure_ascii=False))
    return 0 if all(report["passed"] for report in reports.values()) else 1


if __name__ == "__main__":
    raise SystemExit(main())
