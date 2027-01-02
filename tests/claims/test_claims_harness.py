"""주장 시험(test_claims.py)이 어긋난 기대값과 잘못된 처리계 동작을 실제로 잡는지 확인한다.

사례 묶음을 임시 폴더에 복사해 한 곳씩 바꾸거나, 처리계를 감싼 가짜 실행 파일로 동작 하나를 바꾼 뒤
시험을 돌려 해당 사례에서 실패하는지 본다. 원본 묶음과 처리계는 건드리지 않는다.
"""

from pathlib import Path
import json
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler/prototype/build/salus"

# 실제 처리계를 부르되 `run`의 결과만 바꾸는 가짜다. 정적 검사는 통과시킨 것처럼 프로그램에 들어간 뒤 실패한다.
ENTERS_THEN_PANICS = """#!/bin/sh
if [ "$1" = run ]; then
  for last; do :; done
  echo "$last:1:1: [E_RUNTIME] panic after entering user code" >&2
  exit 1
fi
exec "{salus}" "$@"
"""
# 실행 중 패닉을 숨기고 정상 종료한 것처럼 끝낸다. 패닉하지 않고 값을 돌려주는 처리계를 흉내 낸다.
SWALLOWS_PANICS = """#!/bin/sh
if [ "$1" = run ]; then
  err="$0.$$.err"
  "{salus}" "$@" 2>"$err"; code=$?
  if grep -q "E_RUNTIME" "$err"; then
    grep -v "E_RUNTIME" "$err" >&2
    rm -f "$err"
    exit 0
  fi
  cat "$err" >&2
  rm -f "$err"
  exit $code
fi
exec "{salus}" "$@"
"""
# 릴리스 네이티브 빌드 산출물만 감싸 실행 중 패닉(E_RUNTIME)을 숨기고 정상 종료한다.
SWALLOWS_RELEASE_PANICS = """#!/bin/sh
if [ "$1" = build ]; then
  is_rel=0
  out=""
  prev=""
  for arg in "$@"; do
    if [ "$prev" = "-o" ]; then out="$arg"; fi
    if [ "$arg" = "--release" ]; then is_rel=1; fi
    prev="$arg"
  done
  "{salus}" "$@"
  rc=$?
  if [ $rc -eq 0 ] && [ "$is_rel" -eq 1 ] && [ -n "$out" ] && [ -x "$out" ]; then
    mv "$out" "$out.real"
    cat >"$out" <<EOF_BIN
#!/bin/sh
"$out.real" "\\$@" 2>"$out.err"
code=\\$?
if grep -q "E_RUNTIME" "$out.err"; then
  grep -v "E_RUNTIME" "$out.err" >&2
  exit 0
fi
cat "$out.err" >&2
exit \\$code
EOF_BIN
    chmod +x "$out"
  fi
  exit $rc
fi
exec "{salus}" "$@"
"""
# `check`의 진단을 두 번 낸다.
REPEATS_DIAGNOSTICS = """#!/bin/sh
if [ "$1" = check ]; then
  err="$0.$$.err"
  "{salus}" "$@" 2>"$err"; code=$?
  cat "$err" "$err" >&2
  rm -f "$err"
  exit $code
fi
exec "{salus}" "$@"
"""


def run_copy(mutate=None, wrapper=None, options=()):
    """묶음을 복사해 mutate를 적용하고, wrapper가 있으면 그 가짜 처리계로 시험한 종료 코드와 출력을 돌려준다."""
    with tempfile.TemporaryDirectory() as work:
        copy = Path(work)
        shutil.copytree(ROOT / "tests/claims", copy / "tests/claims", ignore=shutil.ignore_patterns("__pycache__"))
        (copy / "spec").mkdir()
        shutil.copy(ROOT / "spec/grammar.ebnf", copy / "spec/grammar.ebnf")
        shutil.copy(ROOT / "spec/claims.md", copy / "spec/claims.md")
        # 대장을 읽는 파서(tools/doccheck/claims.py)도 바꾸지 않으므로 잇는다.
        (copy / "tools").symlink_to(ROOT / "tools")
        # 외부 검증 주장이 가리키는 시험 파일은 있는지만 보므로 복사하지 않고 잇는다.
        for entry in (ROOT / "tests").iterdir():
            if entry.name != "claims":
                (copy / "tests" / entry.name).symlink_to(entry)
        if mutate:
            mutate(copy / "tests/claims")
        salus = SALUS
        if wrapper:
            salus = copy / "fake-salus"
            salus.write_text(wrapper.format(salus=SALUS))
            salus.chmod(salus.stat().st_mode | stat.S_IXUSR)
        done = subprocess.run([sys.executable, "-IB", str(copy / "tests/claims/test_claims.py"), str(salus), *options],
                              capture_output=True, text=True, timeout=600)
        return done.returncode, done.stderr


def replace(path, old, new):
    text = path.read_text()
    assert text.count(old) == 1, (path, old)
    path.write_text(text.replace(old, new))


def name_tests(cases, tests):
    """외부 검증 주장 CL-74의 verification_tests를 바꾼다."""
    path = cases / "CL-74/evidence.json"
    path.write_text(json.dumps({**json.loads(path.read_text()), "verification_tests": tests}))


@unittest.skipUnless(SALUS.is_file(), "production prototype has not been built")
class ClaimHarness(unittest.TestCase):
    def assert_caught(self, case, mutate=None, wrapper=None, options=()):
        code, report = run_copy(mutate, wrapper, options)
        self.assertEqual(code, 1, report)
        self.assertIn(case, report)

    def test_unchanged_copy_passes(self):
        code, report = run_copy()
        self.assertEqual(code, 0, report)

    # ---- 기대값이 어긋난 경우

    def test_wrong_diagnostic_code_is_caught(self):
        self.assert_caught("CL-03/reject-add.sal",
                           lambda cases: replace(cases / "CL-03/reject-add.sal", "// reject: E_UNIT", "// reject: E_TYPE"))

    def test_marker_on_another_line_is_caught(self):
        def move(cases):
            path = cases / "CL-31/reject-use-after-move.sal"
            replace(path, " // reject: E_MOVE", "")
            replace(path, "    consume(guard);", "    consume(guard); // reject: E_MOVE")
        self.assert_caught("CL-31/reject-use-after-move.sal", move)

    def test_wrong_expected_output_is_caught(self):
        self.assert_caught("CL-19/accept-exhaustive.sal",
                           lambda cases: replace(cases / "CL-19/accept-exhaustive.sal", "// out: clear", "// out: set"))

    def test_missing_accept_case_is_caught(self):
        self.assert_caught("CL-41: 허용 사례가 없다", lambda cases: shutil.rmtree(cases / "CL-41/accept-public"))

    def test_panic_claim_without_panic_case_is_caught(self):
        # 실행 중 패닉을 주장하는 CL-70은 거부 사례가 아니라 fails 사례가 음성 사례다.
        def drop_panics(cases):
            for path in (cases / "CL-70").glob("fails-*.sal"):
                path.unlink()
        self.assert_caught("CL-70: 실행 중 실패 사례가 없다", drop_panics)

    def test_panic_claim_without_plain_accept_case_is_caught(self):
        # fails 사례도 거부 사례가 아니므로, 패닉하지 않는 대조군이 빠진 것을 따로 잡아야 한다.
        self.assert_caught("CL-70: 허용 사례가 없다",
                           lambda cases: (cases / "CL-70/accept-valid-ends.sal").unlink())

    def test_contract_claim_without_panic_cases_is_caught(self):
        # CL-35는 부작용 계약식의 정적 거부와 거짓 계약의 패닉을 함께 주장한다. 거부 사례가 남아 있어도
        # 패닉 사례가 모두 빠지면 "항상 검사하고 위반 시 패닉한다"는 절반의 근거가 사라지므로 잡아야 한다.
        def drop_panics(cases):
            for path in (cases / "CL-35").glob("fails-*.sal"):
                path.unlink()
        self.assert_caught("CL-35: 실행 중 실패 사례가 없다", drop_panics)

    def test_contract_claim_without_plain_accept_case_is_caught(self):
        # 거부 사례와 fails 사례가 남아 있어도, 참인 계약이 패닉하지 않는다는 대조군이 빠지면 잡아야 한다.
        # fails 사례도 `out`을 가지므로 그것을 허용 사례로 세면 이 빠짐을 놓친다.
        self.assert_caught("CL-35: 허용 사례가 없다",
                           lambda cases: (cases / "CL-35/accept-true-contracts.sal").unlink())

    # ---- 대장의 주장이 하네스에서 빠진 경우

    def assert_ledger_caught(self, message, mutate):
        self.assert_caught(message, mutate, options=("-kClaimLedger",))

    def test_unlisted_verified_claim_is_caught(self):
        self.assert_ledger_caught("CL-25: PROMOTED와 EXTERNAL 가운데 한 곳에만 적는다",
                                  lambda cases: replace(cases / "test_claims.py", '"CL-16", "CL-25", ', '"CL-16", '))

    def test_claim_in_two_lists_is_caught(self):
        self.assert_ledger_caught("CL-02: PROMOTED와 EXTERNAL 가운데 한 곳에만 적는다",
                                  lambda cases: replace(cases / "test_claims.py", '"CL-16", "CL-25", ',
                                                        '"CL-02", "CL-16", "CL-25", '))

    def test_verified_claim_left_in_observed_is_caught(self):
        # REQUIRED는 두 목록을 합쳐 만들므로 사례 검사는 그대로 통과한다. 계정 검사 하나만 실패해야 한다.
        def move(cases):
            path = cases / "test_claims.py"
            replace(path, '    "CL-02", "CL-03",', '    "CL-03",')
            replace(path, "OBSERVED = ()", 'OBSERVED = ("CL-02",)')
        code, report = run_copy(move)
        self.assertEqual(code, 1, report)
        self.assertIn("CL-02: 대장에서 올린 주장이므로 OBSERVED에서 PROMOTED로 옮긴다", report)
        self.assertIn("FAILED (failures=1)", report)

    def test_indented_unlisted_claim_is_caught(self):
        # 문서 검사는 들여쓴 행도 대장의 행으로 읽는다. 계정 검사만 건너뛰면 새 주장이 말없이 빠진다.
        for indent in ("", " ", "   "):
            def add(cases, indent=indent):
                path = cases.parents[1] / "spec/claims.md"
                rows = path.read_text().splitlines(keepends=True)
                found = [n for n, row in enumerate(rows) if row.startswith("| CL-78 |")]
                self.assertEqual(len(found), 1)
                rows.insert(found[0] + 1, indent + rows[found[0]].replace("| CL-78 |", "| CL-79 |", 1))
                path.write_text("".join(rows))
            with self.subTest(indent=len(indent)):
                self.assert_ledger_caught("CL-79: PROMOTED와 EXTERNAL 가운데 한 곳에만 적는다", add)

    def test_listed_claim_not_verified_in_the_ledger_is_caught(self):
        def demote(cases):
            path = cases.parents[1] / "spec/claims.md"
            rows = path.read_text().splitlines(keepends=True)
            found = [n for n, row in enumerate(rows) if row.startswith("| CL-75 |")]
            self.assertEqual(len(found), 1)
            self.assertEqual(rows[found[0]].count("| Tested ("), 1)
            rows[found[0]] = rows[found[0]].replace("| Tested (", "| Design only (")
            path.write_text("".join(rows))
        self.assert_ledger_caught("대장에서 올리지 않은 주장이 목록에 있다", demote)

    def test_external_claim_without_evidence_is_caught(self):
        self.assert_ledger_caught("CL-74: evidence.json이 없다",
                                  lambda cases: (cases / "CL-74/evidence.json").unlink())

    def test_external_claim_without_verification_tests_is_caught(self):
        self.assert_ledger_caught("CL-74: verification_tests가 비어 있다", lambda cases: name_tests(cases, []))

    def test_external_claim_naming_a_missing_test_is_caught(self):
        self.assert_ledger_caught("CL-74: 없는 시험 파일을 가리킨다",
                                  lambda cases: name_tests(cases, ["tests/prototype/test_gone.py"]))

    def test_external_claim_naming_only_its_folder_is_caught(self):
        # 사례가 없는 폴더도 존재는 한다. 폴더를 근거로 받으면 시험이 없는 주장이 통과한다.
        self.assert_ledger_caught("CL-74: 없는 시험 파일을 가리킨다",
                                  lambda cases: name_tests(cases, ["tests/claims/CL-74"]))

    def test_external_claim_naming_only_the_ledger_or_this_suite_is_caught(self):
        # 모두 실제 파일이지만 CL-74를 시험하지 않는다. 이것만 남으면 근거를 잃은 주장이 통과한다.
        for target in ("tests/claims/test_claims.py", "tests/claims/README.md", "spec/claims.md",
                       "tests/prototype/../claims/test_claims.py"):
            with self.subTest(target=target):
                self.assert_ledger_caught("CL-74: tests/claims/ 밖의 시험 파일(test_*.py)이 하나도 없다",
                                          lambda cases, target=target: name_tests(cases, [target]))

    # ---- 소스가 바뀌어 기대와 달라진 경우

    def test_rejected_source_made_valid_is_caught(self):
        # 위반을 고친 소스는 더는 거부되지 않으므로, 거부를 기대하는 사례가 실패해야 한다.
        self.assert_caught("CL-03/reject-add.sal",
                           lambda cases: replace(cases / "CL-03/reject-add.sal", "let volume = 2.0[mL];", "let volume = 2.0[mg];"))

    def test_accepted_source_made_invalid_is_caught(self):
        self.assert_caught("CL-62/accept-checked.sal",
                           lambda cases: replace(cases / "CL-62/accept-checked.sal", "    1\n", "    \"text\"\n"))

    def test_second_violation_in_a_module_is_caught(self):
        # 모듈 파일에서 난 진단도 표지와 대조한다.
        self.assert_caught("CL-41/reject-private-field/main.sal",
                           lambda cases: replace(cases / "CL-41/reject-private-field/ward/bed.sal", "    42\n", "    \"x\"\n"))

    def test_missing_destructor_audit_is_caught(self):
        # 표준 출력은 그대로이고 소멸자의 감사 줄만 사라진다. 감사 줄을 대조해야 잡힌다.
        self.assert_caught("CL-31/accept-copy-and-disjoint.sal",
                           lambda cases: replace(cases / "CL-31/accept-copy-and-disjoint.sal",
                                                 "    ~Guard() { trace::audit(self.label); }\n", ""))

    def test_runtime_failure_moved_to_another_line_is_caught(self):
        def move(cases):
            path = cases / "CL-62/accept-runtime-failure.sal"
            replace(path, " // fails: E_RUNTIME", "")
            replace(path, "    io::println(ratio(6, 0));", "    io::println(ratio(6, 0)); // fails: E_RUNTIME")
        self.assert_caught("CL-62/accept-runtime-failure.sal", move)

    # ---- 처리계의 동작이 잘못된 경우

    def test_program_entered_before_failing_is_not_a_rejection(self):
        # 정적 오류가 있는 프로그램에 들어간 뒤 실행 중 오류로 끝나도 종료 코드 1과 빈 출력은 같다.
        # 실행기의 진단까지 대조해야 "검사를 통과한 프로그램만 실행한다"를 시험한 것이 된다.
        self.assert_caught("CL-62/reject-unreached-type.sal", wrapper=ENTERS_THEN_PANICS)

    def test_swallowed_panic_is_caught(self):
        # 범위 밖 첨자에서 패닉하지 않고 끝나는 실행기는 fails 사례에서 잡혀야 한다.
        self.assert_caught("CL-70/fails-vec-negative.sal", wrapper=SWALLOWS_PANICS)

    def test_swallowed_release_panic_is_caught(self):
        # 릴리스 네이티브 바이너리에서 오버플로 패닉을 숨기는 경우 CL-06의 release fails 사례가 잡아야 한다.
        self.assert_caught("CL-06/fails-i32-add-overflow.sal", wrapper=SWALLOWS_RELEASE_PANICS)

    def test_repeated_diagnostic_is_caught(self):
        self.assert_caught("CL-03/reject-add.sal", wrapper=REPEATS_DIAGNOSTICS)

    def test_native_only_wrong_output_is_caught(self):
        self.assert_caught("CL-54/accept-hash-chain-and-external-checkpoint.sal",
                           lambda cases: replace(cases / "CL-54/accept-hash-chain-and-external-checkpoint.sal",
                                                 "// out: truncated_rejected=true",
                                                 "// out: truncated_rejected=false"))

    def test_conflicting_engine_markers_are_caught(self):
        def add_conflict(cases):
            path = cases / "CL-54/accept-hash-chain-and-external-checkpoint.sal"
            path.write_text("// engines: mir, native\n" + path.read_text())
        self.assert_caught("CL-54/accept-hash-chain-and-external-checkpoint.sal", add_conflict)


if __name__ == "__main__":
    unittest.main()
