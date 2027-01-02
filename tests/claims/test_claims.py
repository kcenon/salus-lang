"""주장 대장(spec/claims.md)의 보장을 시제품에서 거부·허용 사례로 시험한다.

사례는 `tests/claims/CL-NN/` 아래의 `.sal` 파일 하나이거나, `main.sal`과 모듈 파일을 가진 폴더다.
기대값은 사례 안의 주석으로 적으며, 주장 문장과 설계 규칙에서 도출한 것이다. 시제품의 출력을 옮겨 적지 않는다.

- `// claim: CL-NN`  이 사례가 시험하는 주장.
- `// rule: 문장`     기대값을 도출한 규칙과, 이 사례가 가려내려는 결함.
- `// reject: 코드`   이 줄에서 이 정적 진단 하나만 나야 한다. 거부 사례에는 정확히 한 번 쓴다.
- `// out: 문자열`    허용 사례의 표준 출력 한 줄. 적은 순서가 출력 순서다.
- `// audit: 문자열`  허용 사례의 감사 출력(표준 오류의 `audit:` 줄) 한 줄. 하나라도 적으면 감사 줄 전체를 대조한다.
- `// fails: 코드`    검사는 통과하지만 실행 중 이 줄에서 이 진단으로 멈춘다. `out`은 멈추기 전의 출력이다.
- `// release`        허용·실패 사례의 네이티브 실행에 `--release` 프로파일 검증을 추가한다.
- `// engines: mir, native`  동결된 AST 실행기를 제외하고 MIR과 네이티브에서만 실행한다(AST는 `E_AST`를 확인).
- `// engines: native`       `extern "C"` C99 런타임 심에 의존하는 허용 사례를 `check`와 네이티브에서만 실행한다.

거부 사례는 `check`와 AST·MIR 실행이 모두 표지와 같은 정적 진단만 내고, 표준 출력이 없으며, 네이티브 빌드가
실행 파일을 만들지 않아야 한다. 실행기가 프로그램에 들어간 뒤 실패한 것은 거부로 치지 않는다.
허용 사례는 `check`가 조용히 통과하고 세 실행기의 표준 출력이 `out` 줄과 같아야 한다.
주장마다 갖춰야 할 사례 종류(정적 거부, 실행 중 실패, 허용)는 REQUIRED에 적는다. 허용 사례는 `reject`도 `fails`도
없는 사례만 센다.
네이티브 확인은 `clang++`가 없으면 건너뛴다.

대장에서 "시험함"이나 "증거 확보"인 주장은 PROMOTED와 EXTERNAL 가운데 정확히 한 곳에 있어야 한다.
OBSERVED는 아직 올리지 않은 주장의 목록이므로 그런 주장이 있으면 안 된다.
사례가 없는 주장은 EXTERNAL에 적고, `evidence.json`의 `verification_tests`가 실제 파일만 가리키되 `tests/claims/` 밖의
시험 파일(`tests/` 아래의 `test_*.py`)을 하나 이상 포함해야 한다. 대장이나 이 하네스는 그 주장을 시험하지 않는다.
"""

from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path, PurePosixPath
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
CASES = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT / "tools/doccheck"))
import claims as claim_registry  # noqa: E402  (tools/doccheck/claims.py)

SALUS = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else ROOT / "compiler/prototype/build/salus"
# 대장에서 "시험함"으로 올린 주장이다. 주장마다 거부 사례와 허용 사례가 모두 있어야 한다.
PROMOTED = (
    "CL-02", "CL-03", "CL-04", "CL-05", "CL-06", "CL-07", "CL-08", "CL-10",
    "CL-11", "CL-12", "CL-13", "CL-14", "CL-15", "CL-17", "CL-18", "CL-19",
    "CL-20", "CL-21", "CL-22", "CL-23", "CL-24", "CL-26", "CL-27", "CL-28",
    "CL-29", "CL-30", "CL-31", "CL-32", "CL-33", "CL-34", "CL-35", "CL-36",
    "CL-37", "CL-38", "CL-39", "CL-40", "CL-41", "CL-42", "CL-43", "CL-44",
    "CL-49", "CL-50", "CL-51", "CL-52", "CL-53", "CL-54", "CL-55", "CL-56",
    "CL-57", "CL-58", "CL-61", "CL-62", "CL-66", "CL-67", "CL-68", "CL-69",
    "CL-70", "CL-71", "CL-72", "CL-73", "CL-76", "CL-77", "CL-78",
)
# 사례는 통과하지만 올리지 않은 주장을 둔다.
# CL-08은 여기 있다가 ANO-006을 고친 뒤 올렸다. CL-11·CL-35·CL-70은 시험 단계가 P1a 밖(P2·P3b)까지 걸쳐 여기 있었고,
# 2026-11-30에 소유자가 관제의 권고대로 진행을 지시해 판정 기준을 바꿔 범위를 적은 "시험함"으로 올렸다.
# 좁은 재확인 없이 올렸고, 같은 날 커밋 전에 별도 세션이 재확인했다(변이 22건이 모두 해당 사례에서 실패, 차단 지적 없음).
# CL-07과 CL-12는 각 evidence.json의 시제품 범위에서 승격했다.
OBSERVED = ()
# 선언형 사례 없이 `evidence.json`의 `verification_tests`가 가리키는 시험으로 검증하는 주장이다.
EXTERNAL = (
    "CL-01", "CL-09", "CL-16", "CL-25", "CL-45", "CL-46", "CL-47", "CL-48",
    "CL-59", "CL-60", "CL-63", "CL-64", "CL-65", "CL-74", "CL-75",
)
# 주장마다 갖춰야 할 사례의 종류다. reject는 정적 거부 사례, fails는 검사를 통과한 뒤 실행 중에 멈추는 사례,
# accept는 `reject`도 `fails`도 없는 허용 사례다. 기본은 거부와 허용이고, 실행 중 실패를 주장하거나 근거로 쓰는
# 주장에는 fails를 더한다. CL-35(거짓 계약의 패닉과 부작용 계약식의 거부)와 CL-62(정적 거부와 실행 중 오류의
# 구분)는 셋을 모두, 음성 사례가 실행 중 패닉뿐인 CL-70은 정적 거부 대신 fails를 요구한다.
REQUIRED = {claim: ("reject", "accept") for claim in PROMOTED + OBSERVED}
REQUIRED.update({
    "CL-02": ("fails", "accept"),
    "CL-05": ("reject", "fails", "accept"),
    "CL-06": ("reject", "fails", "accept"),
    "CL-34": ("reject", "fails", "accept"),
    "CL-35": ("reject", "fails", "accept"),
    "CL-37": ("reject", "fails", "accept"),
    "CL-62": ("reject", "fails", "accept"),
    "CL-69": ("fails", "accept"),
    "CL-70": ("fails", "accept"),
    "CL-73": ("fails", "accept"),
})
MISSING = {"reject": "거부 사례가 없다", "fails": "실행 중 실패 사례가 없다", "accept": "허용 사례가 없다"}
DIAGNOSTIC = re.compile(r"^(?P<path>.*?):(?P<line>\d+):(?P<column>\d+): \[(?P<code>E_[A-Z_]+)\] ")
REJECT = re.compile(r"//\s*reject:\s*(E_[A-Z_]+)\s*$")
FAILS = re.compile(r"//\s*fails:\s*(E_[A-Z_]+)\s*$")
OUT = re.compile(r"^//\s*out:\s?(.*)$")
AUDIT = re.compile(r"^//\s*audit:\s?(.*)$")
CLAIM = re.compile(r"^//\s*claim:\s*(CL-\d+)\s*$")
RULE = re.compile(r"^//\s*rule:\s*\S")
RELEASE = re.compile(r"^//\s*release\s*$")
ENGINES_MIR_NATIVE = re.compile(r"^//\s*engines:\s*mir,\s*native\s*$")
ENGINES_NATIVE_ONLY = re.compile(r"^//\s*engines:\s*native\s*$")
TIMEOUT = 60
WORKERS = min(os.cpu_count() or 4, 8)


class Case:
    def __init__(self, entry):
        self.entry = entry
        self.name = str(entry.relative_to(CASES))
        self.claim = entry.relative_to(CASES).parts[0]
        self.files = [entry] if entry.name != "main.sal" else sorted(entry.parent.rglob("*.sal"))
        rows = entry.read_text().splitlines()
        self.claims = [found.group(1) for found in map(CLAIM.match, rows) if found]
        self.has_rule = any(RULE.match(row) for row in rows)
        self.release = any(RELEASE.match(row) for row in rows)
        self.mir_native_only = any(ENGINES_MIR_NATIVE.match(row) for row in rows)
        self.native_only = any(ENGINES_NATIVE_ONLY.match(row) for row in rows)
        self.out = "".join(found.group(1) + "\n" for found in map(OUT.match, rows) if found)
        self.audit = [found.group(1) for found in map(AUDIT.match, rows) if found]
        self.rejects, self.fails = [], []
        for path in self.files:
            for number, row in enumerate(path.read_text().splitlines(), start=1):
                for pattern, found_in in ((REJECT, self.rejects), (FAILS, self.fails)):
                    found = pattern.search(row)
                    if found:
                        found_in.append((path.resolve(), number, found.group(1)))


def collect():
    entries = []
    for folder in sorted(path for path in CASES.iterdir() if path.is_dir() and path.name.startswith("CL-")):
        entries += sorted(folder.glob("*.sal")) + sorted(folder.glob("*/main.sal"))
    return [Case(entry) for entry in entries]


def invoke(*arguments):
    return subprocess.run([str(SALUS), *map(str, arguments)], capture_output=True, text=True, timeout=TIMEOUT, cwd=ROOT)


def diagnostics(stderr, base=ROOT):
    """표준 오류의 진단 줄을 (파일, 행, 코드) 목록으로 돌려준다. 진단이 아닌 줄은 따로 돌려준다."""
    seen, other = [], []
    for row in stderr.splitlines():
        found = DIAGNOSTIC.match(row)
        if found:
            seen.append(((base / found.group("path")).resolve(), int(found.group("line")), found.group("code")))
        else:
            other.append(row)
    return seen, other


def native_compiler():
    return os.environ.get("SALUS_CLANGXX") or shutil.which("clang++")


def ledger_statuses():
    """주장 대장의 표에서 (주장, 상태 칸) 목록을 읽는다. 문서 검사와 읽는 행이 어긋나지 않게 그 파서를 쓴다."""
    rows, issues = claim_registry.parse_registry((ROOT / "spec/claims.md").read_text(encoding="utf-8"))
    if issues:
        raise ValueError("대장을 읽지 못했다: " + "; ".join(f"{i['path']}:{i['line']}: {i['message']}" for i in issues))
    return [(row["id"], row["cells"][6]) for row in rows]


def is_external_test(path):
    """`tests/claims/` 밖에 있는 시험 파일의 경로인지 본다. 파일이 있는지는 따로 확인한다."""
    parts = PurePosixPath(os.path.normpath(path)).parts
    return parts[0] == "tests" and parts[1:2] != ("claims",) and re.fullmatch(r"test_\w+\.py", parts[-1]) is not None


class ClaimLedger(unittest.TestCase):
    """대장의 주장이 하네스에서 말없이 빠지지 않는지 본다. 처리계가 없어도 실행한다."""

    def test_every_verified_claim_is_accounted_for_once(self):
        rows = ledger_statuses()
        self.assertTrue(rows, "대장에서 주장을 읽지 못했다")
        self.assertEqual(len({claim for claim, _ in rows}), len(rows), "대장에 같은 주장이 두 번 있다")
        verified = {claim for claim, status in rows if status.startswith(("Tested", "Evidenced"))}
        listed = Counter(PROMOTED + EXTERNAL)
        for claim in sorted(verified):
            with self.subTest(claim=claim):
                self.assertNotIn(claim, OBSERVED, f"{claim}: 대장에서 올린 주장이므로 OBSERVED에서 PROMOTED로 옮긴다")
                self.assertEqual(listed[claim], 1, f"{claim}: PROMOTED와 EXTERNAL 가운데 한 곳에만 적는다")
        self.assertEqual(sorted(set(PROMOTED + EXTERNAL) - verified), [], "대장에서 올리지 않은 주장이 목록에 있다")

    def test_external_claims_name_existing_tests(self):
        for claim in EXTERNAL:
            with self.subTest(claim=claim):
                evidence = CASES / claim / "evidence.json"
                self.assertTrue(evidence.is_file(), f"{claim}: evidence.json이 없다")
                tests = json.loads(evidence.read_text()).get("verification_tests")
                self.assertTrue(tests, f"{claim}: verification_tests가 비어 있다")
                # 폴더는 사례가 없어도 존재하므로 근거로 치지 않는다.
                self.assertEqual([test for test in tests if not (ROOT / test).is_file()], [],
                                 f"{claim}: 없는 시험 파일을 가리킨다")
                self.assertTrue(any(map(is_external_test, tests)),
                                f"{claim}: tests/claims/ 밖의 시험 파일(test_*.py)이 하나도 없다")


@unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
class ClaimCases(unittest.TestCase):
    maxDiff = None

    def test_every_promoted_claim_has_reject_and_accept_cases(self):
        cases = collect()
        self.assertEqual(sorted({case.claim for case in cases}), sorted(PROMOTED + OBSERVED))
        for case in cases:
            with self.subTest(case=case.name):
                self.assertEqual(case.claims, [case.claim], "사례의 claim 표지는 폴더 이름과 같아야 한다")
                self.assertTrue(case.has_rule, "기대값을 도출한 규칙을 // rule:로 적는다")
                self.assertLessEqual(len(case.rejects) + len(case.fails), 1, "사례는 위반이나 실행 중 오류를 하나만 담는다")
                self.assertFalse(case.rejects and (case.out or case.audit), "거부 사례에는 기대 출력을 적지 않는다")
                self.assertTrue(case.rejects or case.out, "허용 사례는 기대 출력을 적는다")
                self.assertFalse(case.mir_native_only and case.native_only, "engines 표지는 하나만 적는다")
        self.assertEqual(sorted(REQUIRED), sorted(PROMOTED + OBSERVED), "주장마다 요구하는 사례 종류를 적는다")
        for claim in PROMOTED + OBSERVED:
            kinds = {"reject" if case.rejects else "fails" if case.fails else "accept"
                     for case in cases if case.claim == claim}
            for kind in REQUIRED[claim]:
                self.assertIn(kind, kinds, f"{claim}: {MISSING[kind]}")

    def test_rejected_programs_are_diagnosed_and_never_run(self):
        reject_cases = [case for case in collect() if case.rejects]

        def run_reject(case):
            checked = invoke("check", "--max-errors", "20", case.entry)
            engine_runs = tuple((engine, invoke("run", "--engine", engine, case.entry)) for engine in ("ast", "mir"))
            with tempfile.TemporaryDirectory() as work:
                binary = Path(work) / "program"
                built = invoke("build", "-o", binary, case.entry)
                exists = binary.exists()
            return case, checked, engine_runs, built, exists

        with ThreadPoolExecutor(max_workers=WORKERS) as pool:
            results = list(pool.map(run_reject, reject_cases))
        for case, checked, engine_runs, built, exists in results:
            with self.subTest(case=case.name):
                self.assertEqual((checked.returncode, checked.stdout, diagnostics(checked.stderr)),
                                 (1, "", (case.rejects, [])), checked.stderr)
                # 실행기도 같은 정적 진단으로 끝나야 한다. 프로그램에 들어간 뒤의 실패(E_RUNTIME 등)는 거부가 아니다.
                for engine, ran in engine_runs:
                    self.assertEqual((ran.returncode, ran.stdout, diagnostics(ran.stderr)),
                                     (1, "", (case.rejects, [])), (engine, ran.stderr))
                self.assertEqual((built.returncode, built.stdout, diagnostics(built.stderr), exists),
                                 (1, "", (case.rejects, []), False), built.stderr)

    def check_run(self, case, engine, ran):
        seen, other = diagnostics(ran.stderr)
        audits = [row[len("audit:"):] for row in other if row.startswith("audit:")]
        expected_fail = [(line, code) for _, line, code in case.fails]
        self.assertEqual((ran.returncode, ran.stdout, [(line, code) for _, line, code in seen]),
                         (1 if case.fails else 0, case.out, expected_fail), (engine, ran.stderr))
        if case.audit:
            self.assertEqual(audits, case.audit, (engine, ran.stderr))

    def test_accepted_programs_print_the_derived_output(self):
        cases = [case for case in collect() if not case.rejects]
        has_native = native_compiler() is not None
        with tempfile.TemporaryDirectory() as work:
            work_path = Path(work)

            def run_accept(item):
                index, case = item
                checked = invoke("check", case.entry)
                interp_runs = ()
                ast_ran = None
                if checked.returncode == 0 and checked.stdout == "" and checked.stderr == "":
                    if case.native_only:
                        interp_runs = ()
                    elif case.mir_native_only:
                        interp_runs = (("mir", invoke("run", "--engine", "mir", case.entry)),)
                        ast_ran = invoke("run", "--engine", "ast", case.entry)
                    else:
                        interp_runs = tuple((engine, invoke("run", "--engine", engine, case.entry))
                                            for engine in ("ast", "mir"))
                native_res = None
                release_res = None
                if has_native:
                    binary = work_path / f"case{index}"
                    run_dir = work_path / f"run{index}"
                    run_dir.mkdir()
                    built = invoke("build", "-o", binary, case.entry)
                    ran = (subprocess.run([str(binary)], capture_output=True, text=True,
                                          timeout=TIMEOUT, cwd=run_dir)
                           if built.returncode == 0 else None)
                    native_res = (built, ran)
                    if case.release and built.returncode == 0:
                        rel_binary = work_path / f"case{index}_release"
                        rel_dir = work_path / f"run{index}_release"
                        rel_dir.mkdir()
                        built_rel = invoke("build", "--release", "-o", rel_binary, case.entry)
                        ran_rel = (subprocess.run([str(rel_binary)], capture_output=True, text=True,
                                                  timeout=TIMEOUT, cwd=rel_dir)
                                   if built_rel.returncode == 0 else None)
                        release_res = (built_rel, ran_rel)
                return case, checked, interp_runs, ast_ran, native_res, release_res

            with ThreadPoolExecutor(max_workers=WORKERS) as pool:
                results = list(pool.map(run_accept, enumerate(cases)))

            for case, checked, interp_runs, ast_ran, _, _ in results:
                with self.subTest(case=case.name):
                    self.assertEqual((checked.returncode, checked.stdout, checked.stderr), (0, "", ""))
                    for engine, ran in interp_runs:
                        self.check_run(case, engine, ran)
                    if ast_ran is not None:
                        ast_diags, _ = diagnostics(ast_ran.stderr)
                        self.assertEqual(ast_ran.returncode, 1, ("ast-freeze", ast_ran.stderr))
                        self.assertEqual(ast_ran.stdout, "", ("ast-freeze", ast_ran.stderr))
                        self.assertTrue(any(code == "E_AST" for _, _, code in ast_diags), ("ast-freeze", ast_ran.stderr))
            if not has_native:
                self.skipTest("clang++가 없어 네이티브 실행은 대조하지 않았다")
            for case, _, _, _, native_res, release_res in results:
                with self.subTest(case=case.name, engine="native"):
                    built, ran = native_res
                    self.assertEqual(built.returncode, 0, built.stderr)
                    self.check_run(case, "native", ran)
                    if case.release:
                        with self.subTest(case=case.name, engine="native-release"):
                            built_rel, ran_rel = release_res
                            self.assertEqual(built_rel.returncode, 0, built_rel.stderr)
                            self.check_run(case, "native-release", ran_rel)

    def test_cl62_default_run_executes_checked_mir_only(self):
        cl62_cases = [case for case in collect() if case.claim == "CL-62"]
        kinds = {"reject" if case.rejects else ("fails" if case.fails else "accept") for case in cl62_cases}
        self.assertEqual(kinds, {"reject", "fails", "accept"})
        for case in cl62_cases:
            with self.subTest(case=case.name):
                ran = invoke("run", case.entry)
                if case.rejects:
                    self.assertEqual((ran.returncode, ran.stdout, diagnostics(ran.stderr)),
                                     (1, "", (case.rejects, [])), ("default", ran.stderr))
                else:
                    self.check_run(case, "default", ran)
                    if not case.fails:
                        traced = invoke("run", "--trace-mir", case.entry)
                        self.assertEqual(traced.returncode, 0, traced.stderr)
                        self.assertEqual(traced.stdout, case.out)
                        self.assertIn("hit mir.", traced.stderr)

    def test_grammar_has_no_null_or_exception_constructs(self):
        # CL-19: null 값과 예외를 던지고 받는 구문이 설계 문법의 종결 기호에 없다.
        # 이 시험은 그 표기가 문법에 들어오는 것만 잡는다. 값의 안전성은 CL-19의 타입 사례가 본다.
        grammar = (ROOT / "spec/grammar.ebnf").read_text()
        terminals = set(re.findall(r'"([A-Za-z_]+)"', grammar))
        self.assertTrue({"match", "fn", "let"} <= terminals, "문법에서 키워드를 읽지 못했다")
        self.assertEqual(terminals & {"null", "nil", "nullptr", "throw", "throws", "try", "catch", "finally", "raise"}, set())


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]] + [argument for argument in sys.argv[1:] if argument.startswith("-")])
