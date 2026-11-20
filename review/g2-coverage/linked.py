"""로컬 모듈을 연결한 G2 사례의 --trace-mir 적중을 MIR VM과 네이티브 실행 파일에서 파일까지 대조한다.

measure.py의 단일 파일 16건과 그 정규식·보고서 형식은 바꾸지 않는다. 이 검사기는 linked/ 아래의 사례를
구분자로 오해하기 쉬운 문자가 든 임시 디렉터리에 복사해 실행한다. 적중 줄마다 JSON을 엄격하게 읽고,
파일 번호가 아래에 따로 적은 연결 순서의 경로와 맞는지, 지점·경로·행·열과 출력·감사·태스크 사건의
순서가 사전 기록과 같은지 본다. 같은 행·열의 적중이 파일로만 구별되므로 두 파일이 뒤바뀌면 실패한다.
네이티브 실행 파일은 소스 디렉터리를 옮긴 뒤 실행해 경로가 실행 파일에 들어 있는지도 확인한다.
모든 사례는 MIR VM과 네이티브 두 엔진을 모두 실제로 실행해야 맞은 것으로 센다. 빌드가 성공을 보고해도
실행 파일이 없거나 실행할 수 없으면 실패다. 출력은 LF로만 줄을 나눈다. 경로의 U+0085·U+2028·U+2029 같은
문자는 적중 JSON 안에서는 이스케이프되지만 진단 같은 사람용 줄에는 그대로 남기 때문이다.
"""
import argparse
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
FIXTURE = HERE / "linked"
# 정당한 디렉터리 이름이다. 따옴표·역슬래시·콜론·공백·쉼표·중괄호·한글·기호와 str.splitlines()가 줄 끝으로
# 보는 U+0085·U+2028·U+2029를 모두 넣는다.
HOSTILE = 'linked "q" a:b\\c {x},y 검증 ✓ \x85\u2028\u2029'
KEYS = ["point", "file", "path", "line", "column"]
ENGINES = ("mir", "native")

LEFT, RIGHT, RES, CLOCK = "ward/left.sal", "ward/right.sal", "care/res.sal", "care/clock.sal"


def hit(point, path, site):
    return f"hit {point} {path} {site}"


# 같은 함수 twice가 세 파일(0, 1, 3)의 5행에 같은 열로 있다. 값은 left에서 만들고 right를 거쳐 app에서 해제한다.
APP = [
    hit("mir.call", "app.sal", "8:13"), hit("mir.return", LEFT, "7:44"), hit("mir.bind", "app.sal", "8:5"),
    hit("mir.call", "app.sal", "9:13"), hit("mir.return", RIGHT, "8:47"), hit("mir.bind", "app.sal", "9:5"),
    "stdout:body",
    hit("mir.call", "app.sal", "11:5"), hit("mir.branch.true", "app.sal", "5:5"),
    hit("mir.arithmetic", "app.sal", "5:18"), hit("mir.return", "app.sal", "5:5"),
    hit("mir.call", "app.sal", "11:16"), hit("mir.branch.true", LEFT, "5:5"),
    hit("mir.arithmetic", LEFT, "5:18"), hit("mir.return", LEFT, "5:5"),
    hit("mir.arithmetic", "app.sal", "11:14"),
    hit("mir.call", "app.sal", "11:33"), hit("mir.branch.true", RIGHT, "5:5"),
    hit("mir.arithmetic", RIGHT, "5:18"), hit("mir.return", RIGHT, "5:5"),
    hit("mir.arithmetic", "app.sal", "11:31"),
    hit("mir.drop.normal", LEFT, "7:44"), "audit:moved", hit("mir.return", RES, "5:16"),
    hit("mir.return", "app.sal", "11:5"), "result i32:12",
]

# right에서 난 패닉 뒤의 정리 적중은 값을 만든 left의 위치다. 진단은 패닉 파일의 경로로 끝난다.
UNWIND = [
    hit("mir.call", "unwind.sal", "5:13"), hit("mir.return", LEFT, "7:44"), hit("mir.bind", "unwind.sal", "5:5"),
    "stdout:body",
    hit("mir.call", "unwind.sal", "7:13"), hit("panic.assert", RIGHT, "9:58"),
    hit("mir.drop.unwind", LEFT, "7:44"), "audit:unwound", hit("mir.return", RES, "5:16"),
    "ward/right.sal:9:58: [E_RUNTIME] assertion failed",
]

# 스케줄러가 고른 타이머·취소·원자 연산의 위치는 그 연산이 있는 파일이다.
TASKS = [
    hit("mir.call", "tasks.sal", "4:16"),
    hit("task.timer", CLOCK, "10:5"), "task=0 timer op=deadline tick=3",
    hit("task.spawn", CLOCK, "11:11"), "task=0 spawn child=1",
    hit("task.await-suspend", CLOCK, "10:5"), "task=0 await-suspend op=join",
    hit("mir.bind", CLOCK, "5:5"),
    hit("task.await-suspend", CLOCK, "6:5"), "task=1 await-suspend op=sleep",
    hit("task.timer", CLOCK, "6:5"), "task=1 timer op=sleep tick=5",
    "clock tick=3",
    hit("task.cancel", CLOCK, "10:5"), "task=0 cancel tick=3",
    "task=0 wake op=join reason=cancel", "task=1 wake op=sleep reason=cancel",
    hit("task.await-suspend", CLOCK, "10:5"), "task=0 await-suspend op=join",
    hit("mir.drop.normal", CLOCK, "5:17"), "audit:drop-child", hit("mir.return", RES, "5:16"),
    "task=1 finish reason=cancel", "task=0 wake op=join",
    hit("task.scope-join", CLOCK, "10:5"), "task=0 join", hit("mir.return", CLOCK, "10:5"),
    hit("mir.bind", "tasks.sal", "4:5"), hit("mir.branch.true", "tasks.sal", "5:5"), "stdout:timeout",
    hit("mir.bind", "tasks.sal", "6:5"),
    hit("task.spawn", "tasks.sal", "7:31"), "task=0 spawn child=2",
    hit("task.await-suspend", "tasks.sal", "7:5"), "task=0 await-suspend op=join",
    hit("task.seqcst-store", CLOCK, "15:10"), "task=2 seqcst-store", hit("mir.return", CLOCK, "15:5"),
    "task=2 finish", "task=0 wake op=join",
    hit("task.scope-join", "tasks.sal", "7:5"), "task=0 join",
    hit("task.seqcst-load", "tasks.sal", "8:10"), "task=0 seqcst-load",
    hit("mir.return", "tasks.sal", "8:5"), "task=0 finish", "result i32:1",
]

# 파일 번호는 연결 순서다. 시작 소스가 0이고, 가져온 모듈을 깊이 우선으로 처음 만난 순서대로 센다.
CASES = {
    "app": {"sources": ["app.sal", LEFT, RES, RIGHT], "status": 0, "tasks": False, "timeline": APP},
    "unwind": {"sources": ["unwind.sal", LEFT, RES, RIGHT], "status": 1, "tasks": False, "timeline": UNWIND},
    "tasks": {"sources": ["tasks.sal", CLOCK, RES], "status": 0, "tasks": True, "timeline": TASKS},
}


class Invalid(ValueError):
    pass


def unique_object(pairs):
    keys = [key for key, _ in pairs]
    if len(set(keys)) != len(keys):
        raise Invalid("duplicate JSON key")
    return dict(pairs)


def reject_constant(name):
    raise Invalid("non-finite JSON number " + name)


def lf_lines(text):
    """LF로만 줄을 나눈다. str.splitlines()와 달리 CR, U+0085, U+2028, U+2029에서 한 줄을 끊지 않는다."""
    lines = text.split("\n")
    return lines[:-1] if lines[-1] == "" else lines


def parse_hit(line, sources):
    """`hit ` 뒤가 JSON 객체인 적중 한 줄을 `hit POINT PATH LINE:COLUMN`으로 바꾼다.

    형식이나 파일 번호가 틀리면 Invalid다."""
    if not line.startswith("hit {"):
        raise Invalid("hit line is not linked JSON: " + line)
    try:
        data = json.loads(line[4:], object_pairs_hook=unique_object, parse_constant=reject_constant)
    except json.JSONDecodeError as error:
        raise Invalid(f"invalid hit JSON ({error.msg}): {line}") from None
    if list(data) != KEYS:
        raise Invalid("unexpected hit fields: " + line)
    point, file, path, row, col = (data[key] for key in KEYS)
    if not (isinstance(point, str) and isinstance(path, str) and
            all(type(n) is int and n >= 0 for n in (file, row, col)) and row > 0 and col > 0):
        raise Invalid("unexpected hit field types: " + line)
    if file >= len(sources) or sources[file] != path:
        raise Invalid(f"file {file} does not name {path}: {line}")
    return hit(point, path, f"{row}:{col}")


def timeline(separate, merged, sources):
    """두 스트림을 한 파이프로 다시 실행한 순서에 stdout: 표시를 붙이고 적중 줄을 해석한다."""
    stdout = lf_lines(separate.stdout)
    output = set(stdout)
    stderr = lf_lines(separate.stderr)
    events = lf_lines(merged.stdout)
    if (output & set(stderr) or merged.returncode != separate.returncode or
            [e for e in events if e in output] != stdout or
            [e for e in events if e not in output] != stderr):
        raise Invalid("combined output differs from the separate streams")
    return [("stdout:" + e) if e in output else parse_hit(e, sources) if e.startswith("hit ") else e
            for e in events]


def check_case(name, rows):
    """엔진별 사건 목록을 사전 기록과 비교해 실패 설명 목록을 돌려준다.

    두 엔진(mir, native)의 실제 실행이 모두 있어야 한다. 빠졌거나 모양이 틀린 행과 다른 엔진은 실패다.
    """
    case = CASES[name]
    failures = [f"{engine}: unexpected engine result" for engine in rows if engine not in ENGINES]
    for engine in ENGINES:
        row = rows.get(engine)
        if row is None:
            failures.append(f"{engine}: no completed run, so the case cannot match")
            continue
        if not (isinstance(row, dict) and type(row.get("status")) is int and isinstance(row.get("timeline"), list)):
            failures.append(f"{engine}: malformed run record {row!r}")
            continue
        if row["status"] != case["status"]:
            failures.append(f"{engine}: exit {row['status']} instead of {case['status']}")
        if row["timeline"] != case["timeline"]:
            failures.append(f"{engine}: hits, files or event order differ from the registered timeline")
    if not failures and rows["mir"] != rows["native"]:
        failures.append("MIR and native records differ")
    return failures


def run(args, cwd, merge=False):
    return subprocess.run([str(a) for a in args], cwd=cwd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT if merge else subprocess.PIPE, encoding="utf-8", timeout=60)


def observe(command, cwd, sources):
    separate = run(command, cwd)
    return {"status": separate.returncode, "timeline": timeline(separate, run(command, cwd, merge=True), sources)}


def explore(salus, source_dir):
    """탐색 보고서(stdout JSON)의 연결 목록과 적중(stderr)을 분리해서 본다."""
    case = CASES["tasks"]
    done = run([salus, "run", "--engine", "mir", "--explore-schedules", "--trace-mir", "tasks.sal"], source_dir)
    try:
        report = json.loads(done.stdout)
    except json.JSONDecodeError as error:
        return [f"exploration report is not JSON ({error.msg}, exit {done.returncode})"]
    if not isinstance(report, dict):
        return [f"exploration report is not a JSON object (exit {done.returncode})"]
    failures = []
    if done.returncode != 0 or report.get("status") != "complete":
        failures.append(f"exploration ended with {report.get('status')} (exit {done.returncode})")
    if report.get("linked") != {"debugger": False, "sources": case["sources"]}:
        failures.append("exploration report lists different linked sources")
    try:
        points = [parse_hit(line, case["sources"]) for line in lf_lines(done.stderr)]
    except Invalid as error:
        return failures + [str(error)]
    if not points or any("audit:" in p or "task=" in p for p in points):
        failures.append("exploration stderr held no hits or mixed other events")
    return failures


def run_native(binary, sources):
    """빌드한 실행 파일을 실행한다. 없거나 실행할 수 없으면 행 대신 실패 설명을 돌려준다."""
    if not binary.is_file():
        return None, f"native: build reported success but wrote no executable {binary.name}"
    try:
        return observe([binary], binary.parent, sources), None
    except OSError as error:
        return None, f"native: cannot execute {binary.name}: {error.strerror or error}"
    except Invalid as error:
        return None, f"native: {error}"


def measure(salus, fixture=FIXTURE, *, sanitize_native=False):
    """sanitize_native이면 네이티브 빌드에 --sanitize-native를 주어 ASan/UBSan 런타임을 링크한다."""
    salus = Path(salus).resolve()
    rows = []
    with tempfile.TemporaryDirectory(prefix="salus-linked-g2-") as tmp:
        tmp = Path(tmp)
        source_dir = tmp / HOSTILE
        shutil.copytree(fixture, source_dir)
        bins = tmp / "bin"
        bins.mkdir()
        results = {}
        for name, case in CASES.items():
            flags = ["--trace-mir", "--trace-result", *(["--trace-tasks"] if case["tasks"] else [])]
            entry = name + ".sal"
            failures = []
            engines = {}
            try:
                engines["mir"] = observe([salus, "run", "--engine", "mir", *flags, entry], source_dir, case["sources"])
            except Invalid as error:
                failures.append(f"mir: {error}")
            sanitize = ["--sanitize-native"] if sanitize_native else []
            built = run([salus, "build", "-o", bins / name, *sanitize, *flags, entry], source_dir)
            clean = (built.returncode, built.stdout, built.stderr) == (0, "", "")
            if not clean:
                failures.append("native build: " + (built.stderr or built.stdout or str(built.returncode)))
            results[name] = (engines, failures, clean)
        failures = explore(salus, source_dir)
        # 실행 파일은 진단과 적중 경로를 상수로 담는다. 소스를 옮긴 뒤에도 같은 줄을 써야 한다.
        source_dir.rename(tmp / "moved")
        for name, case in CASES.items():
            engines, case_failures, clean = results[name]
            # 빌드가 실패했으면 그 실패가 이미 있다. 어느 쪽이든 native 행이 없으면 check_case가 실패로 센다.
            if clean:
                row, failure = run_native(bins / name, case["sources"])
                if row is None:
                    case_failures.append(failure)
                else:
                    engines["native"] = row
            case_failures.extend(check_case(name, engines))
            rows.append({"id": name, "sources": case["sources"], "engines": engines, "failures": case_failures})
    matched = all(not row["failures"] for row in rows) and not failures
    return {"status": "linked-match" if matched else "mismatch", "sanitize_native": sanitize_native,
            "cases": len(rows),
            "matched": sum(not row["failures"] for row in rows), "exploration_failures": failures, "runs": rows}


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--salus", type=Path, default=ROOT / "compiler/prototype/build/salus")
    parser.add_argument("--fixture", type=Path, default=FIXTURE, help="directory holding the linked sources")
    parser.add_argument("--sanitize-native", action="store_true",
                        help="instrument generated LLVM with ASan and link the ASan/UBSan Salus runtime")
    args = parser.parse_args()
    try:
        report = measure(args.salus, args.fixture, sanitize_native=args.sanitize_native)
    except (OSError, ValueError, subprocess.TimeoutExpired) as exc:
        print(json.dumps({"status": "error", "error": str(exc)}, ensure_ascii=False))
        return 2
    print(json.dumps(report, ensure_ascii=False, indent=2))
    return int(report["status"] != "linked-match")


if __name__ == "__main__":
    sys.exit(main())
