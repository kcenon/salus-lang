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
from cases import CASES, CELL_CASES, WAVE_CASES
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


# 모델은 위반한 규칙을 이름으로 보고한다. 이 표는 그 규칙을 현재 컴파일러의
# 진단 코드와 설명에서 안정적으로 확인할 수 있는 조건에 연결한다.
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


# 실제 검사기와 세 실행기에 같은 소스를 사용한다. 기대 진단과 출력,
# 종료 상태는 독립 모델에서 정한다.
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


def wave_source(spec):
    """WAVE_CASES 공통 항을 실제 Salus 프로그램으로 번역한다."""
    helpers = [
        "module model.wave_comparison;",
        "struct Guard {",
        "    label: str;",
        "    val: i32;",
        '    ~Guard() { trace::audit(f"drop:{self.label}"); }',
        "}",
        "fn note(_value: str, event: str) { trace::audit(event); }",
        'fn arg_f64(label: str, value: f64) -> f64 { trace::audit(f"arg:{label}"); value }',
    ]
    body = []
    secret_vars = set()
    mut_vars = set()
    for operation, *args in spec.term:
        if operation == "mutate":
            mut_vars.add(args[0])
    for index, (operation, *args) in enumerate(spec.term):
        if operation == "own" and len(args) == 1:
            label, = args
            kw = "var" if label in mut_vars else "let"
            body.append(f'    {kw} {label} = Guard {{ label: "{label}", val: 1 }};')
        elif operation == "own" and len(args) == 2 and args[1] == "secret":
            label = args[0]
            secret_vars.add(label)
            body.append(f'    let {label} = Secret::<str>::new("k1");')
        elif operation == "move":
            target, src = args
            if src in secret_vars:
                secret_vars.add(target)
            body.append(f"    let {target} = {src};")
        elif operation == "use":
            label, = args
            if label in secret_vars:
                body.append(f'    let _ref_{index} = Secret::<str>::new("k1");')
                body.append(f'    if {label}.ct_eq(&_ref_{index}) {{ trace::audit("use:{label}"); }}')
            else:
                body.append(f'    note({label}.label, "use:{label}");')
        elif operation == "mutate":
            label, = args
            body.append(f'    {label}.val = 99;')
            body.append(f'    trace::audit("mutate:{label}");')
        elif operation == "secret_sink":
            label, = args
            body.append(f"    io::println({label});")
        elif operation == "phi_map":
            body.append('    let _phi = Phi::new("SYN");')
            body.append('    let _mapped = _phi.map(|x| { trace::audit("leak"); x });')
        elif operation == "phi_reveal":
            target, audit_tag = args
            body.append('    let _phi = Phi::new("SYN-PAT");')
            body.append(f'    let {target} = _phi.reveal("{audit_tag}");')
        elif operation == "derive_str":
            target, src = args
            body.append(f'    let {target} = f"v={{{src}}}";')
        elif operation == "plaintext_sink":
            src, = args
            body.append(f'    trace::audit("sink:{src}");')
            body.append(f"    io::println({src});")
        elif operation == "checked_div":
            (ll, lv), (rl, rv) = args[0]
            body.append(f'    match arg_f64("{ll}", {lv}.0).checked_div(arg_f64("{rl}", {rv}.0)) {{')
            body.append('        Some(v) => trace::audit(f"checked:some:{v}"),')
            body.append('        None => trace::audit("checked:none"),')
            body.append("    }")
        elif operation == "div":
            (ll, lv), (rl, rv) = args[0]
            body.append(f'    let _q_{index} = arg_f64("{ll}", {lv}.0) / arg_f64("{rl}", {rv}.0);')
        elif operation == "task":
            kind, items, child_body, end = args
            if kind == "local" and end == "timeout":
                cap_name = items[0][1]
                child_guard = child_body[0][1]
                helpers.extend([
                    "async fn hold_ctx(c: &Guard) {",
                    '    trace::audit("task:local");',
                    f'    let _cg = Guard {{ label: "{child_guard}", val: c.val }};',
                    "    time::sleep_until(time::now() + 200).await;",
                    "}",
                ])
                body.append("    let _done = task::timeout_at(time::now() + 5, async |s| {")
                body.append(f"        s.spawn(hold_ctx(&{cap_name}));")
                body.append("    }).await;")
                body.append('    if !_done { trace::audit("task:timeout"); }')
            elif kind == "parallel":
                cap_name = items[0][1]
                helpers.append("fn read_ctx(c: &Guard) -> i32 { c.val }")
                body.append("    task::scope(async |s| {")
                body.append(f"        s.spawn_parallel(read_ctx(&{cap_name}));")
                body.append("    }).await;")
            else:
                raise ValueError(f"unsupported wave task translation: {(kind, end)}")
        else:
            raise ValueError(f"unsupported wave Salus translation: {operation}")
    main_sig = "async fn main() {" if spec.async_main else "fn main() {"
    return "\n".join((*helpers, main_sig, *body, "}", ""))


def _wave_expected_audits(events, *, secret_names):
    """모델 이벤트 중 컴파일러 audit: 스트림으로 관찰 가능한 항목만 추린다."""
    hidden_drops = {f"drop:{name}" for name in secret_names}
    return [
        ev for ev in events
        if ev != "panic:notify"
        and not ev.startswith("zeroize:")
        and not ev.startswith("warn:")
        and ev not in hidden_drops
    ]


def compare_wave(salus, spec, path):
    functions = dict(spec.functions)
    expected, events = analyze(spec.term, phase=spec.phase, functions=functions, precise=False)
    generated = wave_source(spec).encode("utf-8")
    path.write_bytes(generated)
    check = process((salus, "check", path))
    diagnostics = re.findall(r"\[(E_[A-Z_]+)\]", check["stderr"])
    passed = (check["exit"], check["stdout"], diagnostics) == (
        (1, "", [expected]) if expected else (0, "", [])
    )
    report = {
        "source_sha256": sha256(generated).hexdigest(),
        "model_diagnostic": expected,
        "check_exit": check["exit"],
        "compiler_diagnostics": diagnostics,
    }
    if not passed or expected is not None:
        if not passed:
            report["check_stderr"] = check["stderr"]
        report["passed"] = passed
        return report

    secret_names = {args[0] for op, *args in spec.term if op == "own" and len(args) == 2 and args[1] == "secret"}
    panic = "panic:notify" in events
    expected_audits = _wave_expected_audits(events, secret_names=secret_names)

    def check_run(run_res, *, expect_precise_warn=False):
        audits = [line.removeprefix("audit:") for line in run_res["stderr"].splitlines()
                  if line.startswith("audit:")]
        rt_diags = re.findall(r"\[(E_[A-Z_]+)\]", run_res["stderr"])
        has_phi_warn = "[W_PHI_PRECISE]" in run_res["stderr"]
        ok = (
            run_res["exit"] == (1 if panic else 0)
            and rt_diags == (["E_RUNTIME"] if panic else [])
            and audits == expected_audits
            and has_phi_warn == expect_precise_warn
        )
        return ok, {"exit": run_res["exit"], "audits": audits, "rt_diags": rt_diags,
                    "has_phi_warn": has_phi_warn}

    runs = {}
    mir_run = process((salus, "run", "--engine", "mir", path))
    mir_ok, runs["mir"] = check_run(mir_run, expect_precise_warn=False)
    all_ok = mir_ok

    if spec.check_precise:
        _, precise_events = analyze(spec.term, phase=spec.phase, functions=functions, precise=True)
        expect_warn = "warn:W_PHI_PRECISE" in precise_events
        prec_run = process((salus, "run", "--engine", "mir", "--precise", path))
        prec_ok, runs["mir_precise"] = check_run(prec_run, expect_precise_warn=expect_warn)
        all_ok = all_ok and prec_ok

    native = path.with_suffix(".native")
    build = process((salus, "build", "-o", native, path))
    if build["exit"] != 0:
        all_ok = False
        report["native_build_stderr"] = build["stderr"]
    else:
        nat_ok, runs["native"] = check_run(process((native,)), expect_precise_warn=False)
        all_ok = all_ok and nat_ok

    if spec.release and build["exit"] == 0:
        rel_bin = path.with_suffix(".release")
        rel_build = process((salus, "build", "--release", "-o", rel_bin, path))
        if rel_build["exit"] != 0:
            all_ok = False
            report["release_build_stderr"] = rel_build["stderr"]
        else:
            rel_ok, runs["native_release"] = check_run(process((rel_bin,)), expect_precise_warn=False)
            all_ok = all_ok and rel_ok

    report.update(model_audits=expected_audits, runs=runs, passed=all_ok)
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--salus", type=Path, required=True)
    selected = {**CASES, **CELL_CASES, **WAVE_CASES}
    parser.add_argument("--case", choices=selected)
    args = parser.parse_args()
    cases = (args.case,) if args.case else selected
    salus = args.salus.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="salus-model-") as directory:
        reports = {}
        for name in cases:
            out_path = Path(directory) / f"{name}.sal"
            if name in CELL_CASES:
                reports[name] = compare_cell(salus, selected[name], out_path)
            elif name in WAVE_CASES:
                reports[name] = compare_wave(salus, selected[name], out_path)
            else:
                reports[name] = compare(salus, selected[name], out_path)
    print(json.dumps(reports, indent=2, ensure_ascii=False))
    return 0 if all(report["passed"] for report in reports.values()) else 1


if __name__ == "__main__":
    raise SystemExit(main())
