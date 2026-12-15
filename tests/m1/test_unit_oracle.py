"""UCUM 참조와 Salus 비교에 대한 공개 CLI 테스트이다."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
TOOLS = ROOT / "review/m1-units"
BINARY = ROOT / "compiler/prototype/build/salus"


def invoke(script, *args, cwd=None, timeout=90):
    result = subprocess.run([sys.executable, "-B", str(script), *map(str, args)],
                            cwd=cwd, capture_output=True, text=True, timeout=timeout)
    if result.stderr or not result.stdout:
        raise AssertionError((result.returncode, result.stdout[:400], result.stderr[:400]))
    return result.returncode, json.loads(result.stdout)


class OracleCLI(unittest.TestCase):
    def test_oracle_only_distinguishes_corpus_validation_from_engine_comparison(self):
        code, report = invoke(TOOLS / "rehearse.py", "--oracle-only")
        self.assertEqual((code, report), (0, {
            "status": "pass", "scope": "oracle-only", "total": 398,
            "counts": {"convert": 88, "dimension": 302, "precision": 3, "absolute-required": 5},
        }))
        for option in (("--engines", "ast"), ("--engines", "both"), ("--salus", str(BINARY))):
            run = subprocess.run([sys.executable, "-IB", TOOLS / "rehearse.py", "--oracle-only", *option],
                                 capture_output=True, text=True, timeout=10)
            self.assertEqual((run.returncode, run.stdout), (2, ""))
            self.assertIn("--oracle-only", run.stderr)

    def test_oracle_only_rejects_an_inconsistent_corpus_without_a_compiler(self):
        with tempfile.TemporaryDirectory() as tmp:
            for name in ("oracle.py", "rehearse.py"):
                shutil.copyfile(TOOLS / name, Path(tmp) / name)
            data = json.loads((TOOLS / "corpus.json").read_text())
            row = next(item for item in data["extra"] if item["id"] == "mass-rate")
            row["exact"] = "5/19"
            (Path(tmp) / "corpus.json").write_text(json.dumps(data))
            code, report = invoke(Path(tmp) / "rehearse.py", "--oracle-only")
            self.assertEqual((code, report["status"], report["case"]), (2, "error", "mass-rate"))

    def value(self, amount, source, target, expected):
        self.assertEqual(invoke(TOOLS / "oracle.py", amount, source, target),
                         (0, {"value": expected, "unit": target}))

    def test_prefixes_time_and_signed_rational_values(self):
        for case in (("-3/2", "g", "mg", "-1500"), ("0.025", "h", "s", "90"),
                     ("2.5e-2", "kg", "ug", "25000000"), ("1", "ms", "min", "1/60000"),
                     ("-0.125", "%", "1", "-1/800"), ("75", "1", "%", "7500")):
            with self.subTest(case=case):
                self.value(*case)

    def test_volume_and_compound_conversions(self):
        for case in (("45", "mm.mm.mm", "cm.cm.cm", "9/200"),
                     ("1", "mm[Hg]", "g/m/s/s", "133322"), ("133322", "g/m/s/s", "mm[Hg]", "1"),
                     ("7/4", "mL", "cm.cm.cm", "7/4"), ("2", "L", "cm.cm.cm", "2000"),
                     ("1", "mg/mL", "g/L", "1"), ("1", "/h", "1/s", "1/3600"),
                     ("1", " m / s . s ", "cm", "100"), ("4", "cm\t. cm . cm", "mL", "4")):
            with self.subTest(case=case):
                self.value(*case)

    def test_absolute_temperature_definitions_and_ratio_rates(self):
        for case in (("32", "[degF]", "Cel", "0"), ("0", "K", "[degF]", "-45967/100"),
                     ("-40", "Cel", "[degF]", "-40"), ("0", " [degF] ", "K", "45967/180"),
                     ("9", "[degR]/h", "K/h", "5"), ("0", "Cel", "K/%", "5463/2000")):
            with self.subTest(case=case):
                self.value(*case)
        for unit in ("[deg F]", "Cel/1", "1.Cel", "/[degF]", "[degF]/[degF]", "Cel/h"):
            with self.subTest(unit=unit):
                self.assertEqual(invoke(TOOLS / "oracle.py", "0", unit, "K"), (2, {"error": "invalid_input"}))

    # 이진 부동소수점으로 먼저 바꾸면 구분할 수 없는 값도 오라클에서는 정확한 유리수로 유지돼야 한다.
    def test_numbers_remain_exact_beyond_binary64(self):
        self.value("9007199254740993", "mg", "g", "9007199254740993/1000")
        self.value("1", ".".join(["mg"] * 6), ".".join(["g"] * 6), "1/1000000000000000000")
        self.value("1", ".".join(["g"] * 6), ".".join(["mg"] * 6), "1000000000000000000")

    def test_large_text_result_respects_interpreter_digit_limit(self):
        code, result = invoke(TOOLS / "oracle.py", "1e5000", "g", "g")
        limit = getattr(sys, "get_int_max_str_digits", lambda: 0)()
        if limit and limit < 5001:
            self.assertEqual((code, result), (2, {"error": "invalid_input"}))
        else:
            self.assertEqual((code, result), (0, {"value": "1" + "0" * 5000, "unit": "g"}))

    def test_incompatible_dimensions_including_zero(self):
        for value, source, target in (("0", "mL", "cm.cm"), ("1", "m/s/s", "m/s.s"),
                                      ("1", "1/s", "s"), ("1", "kg", "mL")):
            with self.subTest(source=source, target=target):
                self.assertEqual(invoke(TOOLS / "oracle.py", value, source, target),
                                 (1, {"error": "incompatible_dimensions"}))

    def test_profile_spelling_and_malformed_numbers(self):
        args = [("1", source, "g") for source in
                ("l", "µg", "mm3", "m^3", "m L", "", "/ ", "kg/", "m//s", "m\n", "(mg)")]
        args += [(value, "g", "g") for value in ("NaN", "inf", "1/0", "two")]
        for arguments in args:
            with self.subTest(arguments=arguments):
                self.assertEqual(invoke(TOOLS / "oracle.py", *arguments),
                                 (2, {"error": "invalid_input"}))


class PrototypeComparison(unittest.TestCase):
    def setUp(self):
        session = tempfile.TemporaryDirectory()
        self.addCleanup(session.cleanup)
        self.work = Path(session.name)

    def rehearse(self, case=None, binary=None, script=None, *, both=False, pressure_pairs=False):
        args = []
        if binary is not None:
            args.extend(["--salus", binary])
        if case is not None:
            args.extend(["--case", case])
        if both:
            args.extend(["--engines", "both"])
        if pressure_pairs:
            args.append("--pressure-pairs")
        return invoke(script or TOOLS / "rehearse.py", *args, cwd=self.work,
                      timeout=300 if both and case is None else 90)

    def stub(self, check, run):
        """단계별로 선택한 (code, stdout, stderr)를 반환하는 테스트 실행 파일을 작성한다.

        자리표시자 FILE은 실제로 생성된 프로그램 경로로 대체된다.
        """
        path = self.work / "fake Salus"
        path.write_text(
            "#!" + sys.executable + "\nimport sys\n"
            + "answers = " + repr({"check": check, "run": run}) + "\n"
            + "status, out, err = answers[sys.argv[1]]\n"
            + "sys.stdout.write(out)\nsys.stderr.write(err.replace('FILE', sys.argv[2]))\n"
            + "sys.exit(status)\n", encoding="utf-8")
        path.chmod(0o700)
        return path

    def test_full_real_binary_and_case_totals(self):
        self.assertTrue(BINARY.is_file(), "Run make -C compiler/prototype first")
        code, report = self.rehearse()
        self.assertEqual((code, report["status"], report["failures"]), (0, "pass", []))
        self.assertEqual((report["total"], report["passed"]), (398, 398))
        self.assertEqual(report["counts"], {"convert": 88, "dimension": 302, "precision": 3, "absolute-required": 5})
        self.assertNotIn("engine_passed", report)

    def test_full_corpus_against_mir_and_real_native_programs(self):
        code, report = self.rehearse(both=True)
        self.assertEqual((code, report["failures"]), (0, []))
        self.assertEqual((report["total"], report["passed"]), (398, 398))
        self.assertEqual(report["engine_passed"], {"mir": 398, "native": 398})
        self.assertEqual(report["counts"], {"convert": 88, "dimension": 302, "precision": 3, "absolute-required": 5})

    def test_pressure_atom_pairs_separately_against_mir_and_native(self):
        code, report = self.rehearse(both=True, pressure_pairs=True)
        self.assertEqual((code, report["status"], report["failures"]), (0, "pass", []))
        self.assertEqual((report["total"], report["passed"]), (39, 39))
        self.assertEqual(report["engine_passed"], {"mir": 39, "native": 39})
        self.assertEqual(report["counts"], {"convert": 1, "dimension": 38, "precision": 0, "absolute-required": 0})

    def test_pressure_pair_rejects_an_unrelated_unit_diagnostic(self):
        fake = self.stub((1, "", "FILE:3:17: [E_UNIT] unknown unit symbol\n"), (0, "", ""))
        code, report = self.rehearse("atom:mm[Hg]:mm", fake, pressure_pairs=True)
        self.assertEqual((code, report["total"], report["passed"]), (1, 1, 0))
        failure, = report["failures"]
        self.assertEqual(failure["reason"], "expected the diagnostic reason for incompatible dimensions")

    def test_fractional_rate_requires_runtime_rounding_not_one_round_of_exact_result(self):
        binary = self.stub((0, "", ""), (0, "0.027777777777777776 mg/s\n", ""))
        code, report = self.rehearse("mass-rate-fractional-rounding", binary)
        self.assertEqual((code, report["total"], report["passed"]), (1, 1, 0))
        failure, = report["failures"]
        self.assertEqual(failure["reason"], "wrong numeric value")
        self.assertEqual(failure["expected"]["value"], "1/36")
        self.assertEqual(float(failure["expected"]["float"]).hex(), "0x1.c71c71c71c71dp-6")

    def compiler_override(self, body):
        wrapper = self.work / "test compiler"
        wrapper.write_text(f"#!{sys.executable}\nimport os, re, subprocess, sys\nfrom pathlib import Path\n"
                           "command = sys.argv[1]\nsource = Path(sys.argv[-1])\n"
                           + body + f"\nos.execv({str(BINARY)!r}, [{str(BINARY)!r}, *sys.argv[1:]])\n",
                           encoding="utf-8")
        wrapper.chmod(0o700)
        return wrapper

    # 한쪽만 틀린 경우와 양쪽이 같은 오답을 낸 경우를 모두 넣어 기대값 대조가 엔진 간 일치에 가려지지 않게 한다.
    def test_one_or_two_incorrect_engines_fail_one_case(self):
        for commands, mir_passed in ((("build",), 1), (("run", "build"), 0)):
            with self.subTest(commands=commands):
                compiler = self.compiler_override(f"if command in {commands!r}:\n"
                    "    source.write_text(source.read_text().replace('1[mg]', '2[mg]'))")
                rc, report = self.rehearse("atom:mg:g", compiler, both=True)
                self.assertEqual((rc, report["total"], report["passed"]), (1, 1, 0))
                self.assertEqual(report["engine_passed"], {"mir": mir_passed, "native": 0})
                phases = [f["phase"] for f in report["failures"]]
                self.assertEqual(phases, (["mir"] if not mir_passed else []) + ["native-run"])

    def test_equivalent_number_or_different_rejection_column_is_a_differential_failure(self):
        for case, replacement in (("atom:mg:g", "    print('1e-3 g')\n    sys.exit(0)"),
                                  ("small-factor-limit",
                                   f"    real = subprocess.run([{str(BINARY)!r}, *sys.argv[1:]], capture_output=True)\n"
                                   "    sys.stderr.buffer.write(re.sub(rb':3:[0-9]+:', b':3:97:', real.stderr))\n"
                                   "    sys.exit(real.returncode)")):
            with self.subTest(case=case):
                compiler = self.compiler_override(f"if command == 'run':\n{replacement}")
                rc, report = self.rehearse(case, compiler, both=True)
                self.assertEqual((rc, report["passed"], report["engine_passed"]),
                                 (1, 0, {"mir": 1, "native": 1}))
                self.assertEqual([f["phase"] for f in report["failures"]], ["differential"])

    def test_successful_build_must_produce_a_fresh_executable(self):
        for action in ("", "    output.touch()\n"):
            with self.subTest(action=action):
                compiler = self.compiler_override("if command == 'build':\n"
                    "    output = Path(sys.argv[sys.argv.index('-o') + 1])\n" + action + "    sys.exit(0)")
                rc, report = self.rehearse("atom:mg:g", compiler, both=True)
                self.assertEqual((rc, report["status"], report["case"]), (2, "error", "atom:mg:g"))
                self.assertIn("not executable", report["reason"])

    def test_second_conversion_cannot_reuse_the_first_executable(self):
        script, corpus = self.local_tools()
        corpus.write_text(json.dumps({"families": {"mass": ["mg"]}, "extra": [
            {"id": "second", "value": "1", "from": "mg", "to": "mg", "outcome": "convert", "exact": "1"}
        ]}))
        compiler = self.compiler_override("if command == 'build':\n"
            "    previous = source.with_suffix('.previous')\n"
            "    if previous.exists():\n        sys.exit(0)\n    previous.touch()")
        rc, report = self.rehearse(binary=compiler, script=script, both=True)
        self.assertEqual((rc, report["status"], report["case"]), (2, "error", "second"))

    def test_rejected_build_must_leave_no_executable(self):
        compiler = self.compiler_override("if command == 'build':\n"
            "    Path(sys.argv[sys.argv.index('-o') + 1]).touch()")
        rc, report = self.rehearse("atom:mg:s", compiler, both=True)
        self.assertEqual((rc, report["engine_passed"]), (1, {"mir": 1, "native": 0}))
        self.assertEqual([f["phase"] for f in report["failures"]], ["native-build"])

    def test_replay_static_precision_limit_separately(self):
        code, report = self.rehearse("small-factor-limit", BINARY)
        self.assertEqual((code, report["total"], report["counts"]["precision"]), (0, 1, 1))
        self.assertEqual(report["passed"], 1)

    def test_round_trip_number_and_path_with_spaces(self):
        binary = self.stub((0, "", ""), (0, "1e-3 g\n", ""))
        code, report = self.rehearse("atom:mg:g", "./" + binary.name)
        self.assertEqual((code, report["total"], report["passed"]), (0, 1, 1))

    def test_fused_fahrenheit_result_fails_the_oracle(self):
        binary = self.stub((0, "", ""), (0, "-10.555555555555555 Cel\n", ""))
        rc, report = self.rehearse("fahrenheit-separate-rounding", binary)
        self.assertEqual((rc, report["passed"]), (1, 0))
        self.assertEqual(report["failures"][0]["expected"]["float"], "-10.555555555555557")

    def test_wrong_value_unit_and_extra_output_fail(self):
        for output in ("0.0010000000000000002 g\n", "0.001 mg\n", "0.001\n",
                       "0.001 g\nmore\n", "0.001 g\r\r\n", "nan g\n", "1e999 g\n", "0.00_1 g\n"):
            with self.subTest(output=output):
                b = self.stub((0, "", ""), (0, output, ""))
                code, r = self.rehearse("atom:mg:g", b)
                self.assertEqual((code, r["status"], r["passed"]), (1, "fail", 0))
                self.assertEqual([(f["case"], f["phase"]) for f in r["failures"]],
                                 [("atom:mg:g", "run")])

    def test_rejections_match_exact_source_line_and_both_phases(self):
        diag = "FILE:3:12: [E_UNIT] incompatible\n"
        for code, out, err in ((0, "", ""), (1, "", diag.replace(":3:", ":30:")),
                               (1, "", diag.replace("FILE", "unrelated.sal")),
                               (1, "", diag.replace("E_UNIT", "E_TYPE")),
                               (1, "partial output", diag), (1, "", diag + diag),
                               (1, "", diag.replace("incompatible", "incompatible\rmore"))):
            with self.subTest(code=code, out=out, err=err):
                b = self.stub((1, "", diag), (code, out, err))
                rc, report = self.rehearse("atom:mg:s", b)
                self.assertEqual((rc, report["passed"], report["failures"][0]["phase"]), (1, 0, "run"))

    def test_successful_check_must_be_silent(self):
        b = self.stub((0, "", "unexpected warning"), (0, "0.001 g\n", ""))
        rc, report = self.rehearse("atom:mg:g", b)
        self.assertEqual((rc, report["failures"][0]["phase"]), (1, "check"))

    def test_missing_tool_bad_status_and_unknown_case(self):
        b = self.stub((2, "", "unavailable"), (0, "", ""))
        for binary, case in ((self.work / "missing", "mass-rate"), (b, "mass-rate"),
                             (BINARY, "no-such-case")):
            with self.subTest(binary=binary, case=case):
                rc, report = self.rehearse(case, binary)
                self.assertEqual((rc, report["status"]), (2, "error"))

    def local_tools(self):
        for filename in ("rehearse.py", "oracle.py"):
            shutil.copyfile(TOOLS / filename, self.work / filename)
        return self.work / "rehearse.py", self.work / "corpus.json"

    def test_fixture_disagreement_is_an_infrastructure_error(self):
        script, corpus = self.local_tools()
        original = json.loads((TOOLS / "corpus.json").read_text())
        row = next(r for r in original["extra"] if r["id"] == "mass-rate")
        row["exact"] = "5/19"
        corpus.write_text(json.dumps(original))
        rc, report = self.rehearse("mass-rate", BINARY, script)
        self.assertEqual((rc, report["status"]), (2, "error"))

    def test_precision_label_cannot_hide_a_compiler_failure(self):
        script, corpus = self.local_tools()
        diag = (1, "", "FILE:3:12: [E_UNIT] rejected\n")
        binary = self.stub(diag, diag)
        data = json.loads((TOOLS / "corpus.json").read_text())
        for case, wrong_kind in (("mass-rate", "precision"), ("small-factor-limit", "convert")):
            row = next(r for r in data["extra"] if r["id"] == case)
            original = row["outcome"]
            row["outcome"] = wrong_kind
            corpus.write_text(json.dumps(data))
            rc, report = self.rehearse(case, binary, script)
            self.assertEqual((rc, report["status"]), (2, "error"))
            row["outcome"] = original
        row = next(r for r in data["extra"] if r["id"] == "small-factor-limit")
        row.update(value="0", exact="0")
        corpus.write_text(json.dumps(data))
        rc, report = self.rehearse(row["id"], binary, script)
        self.assertEqual((rc, report["passed"]), (0, 1))

    def test_corpus_rejects_duplicate_member_names(self):
        script, corpus = self.local_tools()
        raw = (TOOLS / "corpus.json").read_text()
        changed = raw.replace('"outcome": "convert"', '"outcome": "dimension", "outcome": "convert"', 1)
        self.assertNotEqual(raw, changed)
        corpus.write_text(changed)
        rc, report = self.rehearse("litre-cubic-metre", BINARY, script)
        self.assertEqual((rc, report["status"]), (2, "error"))


if __name__ == "__main__":
    unittest.main()
