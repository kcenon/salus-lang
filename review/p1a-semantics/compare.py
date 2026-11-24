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
from cases import CASES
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--salus", type=Path, required=True)
    parser.add_argument("--case", choices=CASES)
    args = parser.parse_args()
    cases = (args.case,) if args.case else CASES
    salus = args.salus.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="salus-model-") as directory:
        reports = {name: compare(salus, CASES[name], Path(directory) / f"{name}.sal")
                   for name in cases}
    print(json.dumps(reports, indent=2, ensure_ascii=False))
    return 0 if all(report["passed"] for report in reports.values()) else 1


if __name__ == "__main__":
    raise SystemExit(main())
