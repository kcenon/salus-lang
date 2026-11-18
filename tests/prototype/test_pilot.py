"""Independent checks and six-seat technical rehearsal of the diagnostics pilot."""

import argparse
import concurrent.futures
import contextlib
from decimal import Decimal
import hashlib
import json
import math
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[2]
PILOT = ROOT / "review/prototype-pilot"
sys.path.insert(0, str(PILOT))
import bench
import pilot


CASES_BYTES = (PILOT / "cases.json").read_bytes()
CASES = {c["id"]: c for c in json.loads(CASES_BYTES.decode("utf-8"))}
LANGS = ("salus", "rust")
FIRST = (("salus", "A"), ("rust", "B"), ("salus", "B"), ("rust", "A"),
         ("salus", "A"), ("rust", "A"))
PUBLIC = {"A1": "22 mg", "B1": "9 s", "A2": "7 mm", "B2": "3 mm",
          "A3": "accepted", "B3": "stage ready"}
NAMES = {"A1": "total", "B1": "elapsed", "A2": "separation", "B2": "gap",
         "A3": "record", "B3": "stage"}
REHEARSE_IN = None


def canonical_diagnostic(err):
    # rustc emits a different temporary path for the expanded uom type on each run.
    err = re.sub(r"(the full name for the type has been written to )'[^\n]*[/\\]task\.long-type-\d+\.txt'",
                 r"\1'<temp>/task.long-type.txt'", err)
    return err.replace(str(ROOT) + os.sep, "")


def order(seat):
    lang, group = FIRST[seat - 1]
    result = []
    for block in range(2):
        for offset in range(3):
            result.append((lang, group + str((seat - 1 + block + offset) % 3 + 1)))
        lang = "salus" if lang == "rust" else "rust"
        group = "A" if group == "B" else "B"
    return result


def edit(case_id, lang, *, constant=False):
    # Retain the public type signature, replace the entire body independently.
    text = CASES[case_id][lang]["source"]
    signature = re.search(r"\bfn\s+" + NAMES[case_id] + r"\s*\(", text)
    before_body = text.index("{", signature.end()) + 1
    si = "salus_comparison::uom::si::"
    if constant:
        bodies = {
            "A1": ("22[mg]", f"{si}f64::Mass::new::<{si}mass::milligram>(22.)"),
            "B1": ("9[s]", f"{si}f64::Time::new::<{si}time::second>(9.)"),
            "A2": ("7[mm]", f"{si}f64::Length::new::<{si}length::millimeter>(7.)"),
            "B2": ("3[mm]", f"{si}f64::Length::new::<{si}length::millimeter>(3.)"),
            "A3": ('log::info("accepted");', 'salus_comparison::log_info("accepted");'),
            "B3": ('log::info("stage ready");', 'salus_comparison::log_info("stage ready");'),
        }
    else:
        bodies = {
            "A1": ("second + first", "second + first"),
            "B1": ("finish - start", "finish - start"),
            "A2": ("mark.distance(Affine::<Lps,Ras>::flip_xy() * anchor)",
                   "mark.distance(&anchor.to_ras())"),
            "B2": ("mark.distance(Affine::<Ras,Lps>::flip_xy() * anchor)",
                   "mark.distance(&anchor.to_lps())"),
            "A3": ("log::info(event);", "salus_comparison::log_info(event.to_owned());"),
            "B3": ('log::info(f"stage {label}");', 'salus_comparison::log_info(format!("stage {}", label));'),
        }
    return text[:before_body] + "\n    " + bodies[case_id][LANGS.index(lang)] + "\n}\n"


def cli(*args, future=False, env=None):
    cmd = [sys.executable, "-IB"]
    if future:
        # Independently advance the wall clock for one submission, without
        # waiting for 15 minutes or modifying the pilot database.
        cmd += ["-c", "import runpy,sys,time; from unittest.mock import patch\n"
                "sys.argv=sys.argv[1:]\n"
                "t=time.time()+1000\n"
                "with patch('time.time',return_value=t), patch('time.time_ns',return_value=int(t*1e9)):\n"
                " runpy.run_path(sys.argv[0],run_name='__main__')"]
    return subprocess.run([*cmd, str(PILOT / "pilot.py"), *map(str, args)],
                          capture_output=True, text=True, timeout=300, env=env)


class Cases(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tools = bench.prepare()

    def assert_native_output(self, domain, actual, expected):
        if domain == "phi":
            self.assertEqual(actual, expected)
            return
        self.assertTrue(actual.endswith("\n"))
        self.assertEqual(len(actual.splitlines()), len(expected.splitlines()))
        for row, target in zip(actual.splitlines(), expected.splitlines()):
            number, unit = row.split(" ")
            value, wanted_unit = target.split(" ")
            actual_value, expected_value = Decimal(number), Decimal(value)
            self.assertEqual(unit, wanted_unit)
            self.assertTrue(actual_value.is_finite())
            self.assertLessEqual(abs(actual_value - expected_value),
                                 max(abs(expected_value), Decimal(1)) * Decimal("1e-12"))

    def test_native_diagnostics_and_hidden_semantics(self):
        self.assertEqual(set(CASES), set(PUBLIC))
        self.assertEqual(len(set(c["brief"] for c in CASES.values())), 6)
        self.observations = {}
        native = {"unit": ("E_UNIT", ("E0308", "E0271", "E0277")),
                  "frame": ("E_SPACE", ("E0308", "E0277")), "phi": ("E_PHI", ("E0277",))}
        for cid, c in CASES.items():
            observed = {"domain": c["domain"], "brief": c["brief"],
                        "expected": {stage: c["expected_" + stage] for stage in ("public", "hidden")}}
            self.observations[cid] = observed
            for lang in LANGS:
                with self.subTest(case=cid, language=lang):
                    self.assertEqual(c["expected_public"], PUBLIC[cid] + "\n")
                    self.assertGreaterEqual(len(set(c["expected_hidden"].splitlines())), 2)
                    self.assertEqual(len(c["expected_hidden"].splitlines()), 3)
                    source = c[lang]["source"]
                    kind, out, err = bench.evaluate(self.tools, c, lang, source, "public")
                    self.assertEqual((kind, out), ("compile_error", ""), err)
                    sal_code, rs_codes = native[c["domain"]]
                    self.assertTrue(any(code in err for code in ((sal_code,) if lang == "salus" else rs_codes)), err)
                    at = re.search(r"task\.(?:rs|sal):(\d+):\d+", err)
                    self.assertIsNotNone(at, err)
                    self.assertLessEqual(int(at[1]), len(source.splitlines()), err)
                    operation = {"A1": "first + window", "B1": "finish - marker",
                                 "A2": ".distance(", "B2": ".distance(",
                                 "A3": "info(id)", "B3": "stage ["}[cid]
                    self.assertIn(operation, source.splitlines()[int(at[1]) - 1], err)
                    entry = {"starter": source, "reference": c[lang]["reference"],
                             "diagnostic": canonical_diagnostic(err),
                             "reference_stdout": {}, "public_only": {}}
                    for solution in (edit(cid, lang), c[lang]["reference"]):
                        for stage in ("public", "hidden"):
                            kind, out, err = bench.evaluate(self.tools, c, lang, solution, stage)
                            self.assertEqual((kind, err), ("ok", ""))
                            self.assert_native_output(c["domain"], out, c["expected_" + stage])
                            self.assertTrue(bench.matches(c, stage, out), out)
                            if solution == c[lang]["reference"]:
                                entry["reference_stdout"][stage] = out
                    constant = edit(cid, lang, constant=True)
                    for stage in ("public", "hidden"):
                        kind, out, err = bench.evaluate(self.tools, c, lang, constant, stage)
                        self.assertEqual((kind, err), ("ok", ""))
                        self.assertEqual(out, (PUBLIC[cid] + "\n") * (1 if stage == "public" else 3))
                        accepted = bench.matches(c, stage, out)
                        self.assertEqual(accepted, stage == "public", out)
                        entry["public_only"][stage] = {"stdout": out, "accepted": accepted}
                    observed[lang] = entry

        self.planned_schedule = {}
        for seat in range(1, 7):
            pid = f"P{seat:02d}"
            slots = [(lang, cid) for _, lang, cid in pilot.schedule(pid)]
            self.assertEqual(slots, order(seat), pid)
            self.planned_schedule[pid] = slots

    def test_rust_debug_formatting_fails_the_b3_output_contract(self):
        case = CASES["B3"]
        original = case["rust"]["source"]
        self.assertEqual(original.count("stage [{}] {}"), 1)
        source = original.replace("stage [{}] {}", "stage [{:?}] {}")
        self.formatting = {"source": source}
        for stage in ("public", "hidden"):
            kind, out, err = bench.evaluate(self.tools, case, "rust", source, stage)
            self.assertEqual((kind, err), ("ok", ""))
            self.assertEqual(out, case["expected_" + stage].replace("stage ", "stage [PatientId(<redacted>)] "))
            self.assertFalse(bench.matches(case, stage, out))
            self.formatting[stage] = {"stdout": out, "accepted": False}

    def test_scoring_preserves_units_records_and_text(self):
        numeric = {"domain": "unit", "expected_hidden": "38 mg\n0 mg\n"}
        for out in ("37.99999999999999 mg\n0 mg\n", "3.8e1 mg\n-4e-13 mg\n"):
            self.assertTrue(bench.matches(numeric, "hidden", out), out)
        for out in ("38.01 mg\n0 mg\n", "38 mg\n2e-12 mg\n", "38 g\n0 mg\n",
                    "0 mg\n38 mg\n", "38 mg\n", "38 mg\n0 mg", "38 mg\n0 mg\nextra\n",
                    "38 mg\nNaN mg\n", "38 mg\ninf mg\n", "38 mg\r\n0 mg\r\n",
                    "٣٨ mg\n0 mg\n", "38  mg\n0 mg\n"):
            self.assertFalse(bench.matches(numeric, "hidden", out), out)
        for out in ("stage  ready\n", "stage ready", "stage ready\nother\n"):
            self.assertFalse(bench.matches(CASES["B3"], "public", out), out)
        self.assertTrue(bench.matches(CASES["B3"], "public", "stage ready\n"))

    def test_hidden_frame_distances_against_independent_geometry(self):
        for cid in ("A2", "B2"):
            case = CASES[cid]
            points = []
            for frame, args in re.findall(r"Point3::<(Ras|Lps)>::new\(([^)]*)\)",
                                          case["salus"]["hidden"]):
                x, y, z = [float(v.strip().removesuffix("[mm]")) for v in args.split(",")]
                points.append((-x, -y, z) if frame == "Ras" else (x, y, z))
            self.assertEqual(len(points), 6, cid)
            oracle = [math.dist(a, b) for a, b in zip(points[::2], points[1::2])]
            for distance, record in zip(oracle, case["expected_hidden"].splitlines()):
                value, unit = record.split()
                self.assertEqual(unit, "mm")
                self.assertAlmostEqual(float(value), distance)

    def test_disappeared_compiler_is_infrastructure_error(self):
        impossible = {k: "/nonexistent/pilot-tools/" + k for k in self.tools}
        for lang in LANGS:
            with self.subTest(language=lang), self.assertRaises(RuntimeError):
                bench.evaluate(impossible, CASES["A1"], lang, edit("A1", lang), "public")

    def test_prepared_rust_runs_without_rustup_environment(self):
        base = {k: v for k, v in os.environ.items() if k not in ("RUSTUP_HOME", "CARGO_HOME")}
        base["PATH"] = os.defpath
        with patch.dict(os.environ, base, clear=True):
            kind, out, err = bench.evaluate(self.tools, CASES["B3"], "rust", edit("B3", "rust"), "public")
        self.assertEqual((kind, out, err), ("ok", "stage ready\n", ""))


class ReviewCLI(unittest.TestCase):
    def test_unavailable_tools_leave_no_partial_evidence(self):
        with tempfile.TemporaryDirectory() as tmp:
            run = subprocess.run([sys.executable, "-IB", str(Path(__file__).resolve()), "--review-evidence"],
                                 cwd=tmp, env=dict(os.environ, PATH=tmp), capture_output=True, timeout=30)
            self.assertEqual((run.returncode, run.stdout), (1, b""), run.stderr)
            self.assertIn(b"FAILED", run.stderr)
            self.assertEqual(list(Path(tmp).iterdir()), [])


class Sessions(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.study = Path(self.tmp.name) / "study"
        if REHEARSE_IN is not None and self._testMethodName == "test_rehearsal_flow_and_denominators":
            self.study = REHEARSE_IN
            self.assertFalse(self.study.exists() and any(self.study.iterdir()),
                             f"Choose an empty directory for a new rehearsal: {self.study}")

    def ok(self, *args, **kwargs):
        result = cli(*args, **kwargs)
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        return result.stdout

    def report(self):
        return json.loads(self.ok("report", self.study))

    def test_rehearsal_flow_and_denominators(self):
        self.ok("init", self.study, "--mode", "rehearsal")
        empty = self.report()
        self.assertEqual((empty["mode"], empty["started_participants"], empty["completed_participants"]),
                         ("rehearsal", 0, 0))
        self.assertIsNone(empty["languages"]["salus"]["correct_rate"])
        plans = ["correct", "wrong", "correct", "gave_up", "uncompiled", "timeout"]
        for seat, outcome in enumerate(plans, 1):
            pid = f"P{seat:02d}"
            for slot, (lang, cid) in enumerate(order(seat), 1):
                with self.subTest(participant=pid, slot=slot, language=lang, case=cid):
                    self.ok("start", self.study, pid)
                    directory = self.study / pid / f"{slot:02d}"
                    src = directory / ("task.sal" if lang == "salus" else "task.rs")
                    self.assertEqual(src.read_text(), CASES[cid][lang]["source"])
                    brief = (directory / "brief.txt").read_text()
                    self.assertIn(CASES[cid]["brief"], brief)
                    self.assertNotIn(CASES[cid]["expected_hidden"], brief)
                    self.assertNotIn(CASES[cid][lang]["reference"], brief)
                    if outcome in ("correct", "wrong"):
                        src.write_text(edit(cid, lang, constant=outcome == "wrong"))
                        public = self.ok("check", self.study, pid)
                        self.assertIn(PUBLIC[cid], public)
                    elif outcome == "uncompiled":
                        self.assertEqual(cli("check", self.study, pid).returncode, 1)
                    command = "give-up" if outcome == "gave_up" else "submit"
                    self.ok(command, self.study, pid, future=outcome == "timeout")
        report = self.report()
        self.assertEqual((report["mode"], report["started_participants"], report["completed_participants"]),
                         ("rehearsal", 6, 6))
        for lang in LANGS:
            counts = report["languages"][lang]
            for field, expected in {"started": 18, "active": 0, "closed": 18, "correct": 6,
                                    "wrong": 3, "uncompiled": 3, "timeout": 3, "gave_up": 3}.items():
                self.assertEqual(counts[field], expected, (lang, field, counts))
            self.assertAlmostEqual(counts["correct_rate"], 6/18, places=6)
            self.assertAlmostEqual(counts["wrong_rate"], 3/18, places=6)
            self.assertTrue(0 <= counts["median_correct_seconds"] < 900)
        pairs = {r["participant"]: r for r in report["pairs"]}
        self.assertEqual(set(pairs), {f"P{i:02d}" for i in range(1, 7)})
        for seat, status in enumerate(plans, 1):
            for lang in LANGS:
                secs = pairs[f"P{seat:02}"][lang + "_seconds"]
                self.assertTrue(0 <= secs < 900 if status == "correct" else secs == 900)
        cli("submit", self.study, "P01")
        self.assertEqual(self.report(), report)

    def test_resume_infra_failure_isolation_and_concurrent_writes(self):
        self.assertNotEqual(cli("report", self.study).returncode, 0)
        self.ok("init", self.study, "--mode", "rehearsal")
        self.assertNotEqual(cli("init", self.study, "--mode", "human").returncode, 0)
        self.assertNotEqual(cli("start", self.study, "../P03").returncode, 0)
        with concurrent.futures.ThreadPoolExecutor(2) as pool:
            starts = list(pool.map(lambda _: cli("start", self.study, "P01"), range(2)))
        self.assertTrue(all(p.returncode == 0 for p in starts), starts)
        active = self.report()
        self.assertEqual((active["started_participants"], active["completed_participants"], active["pairs"]),
                         (1, 0, []))
        self.assertEqual(active["languages"]["salus"]["active"], 1)
        self.assertIsNone(active["languages"]["salus"]["wrong_rate"])
        src = self.study / "P01/01/task.sal"
        corrected = edit("A1", "salus")
        src.write_text(corrected)
        self.ok("start", self.study, "P01")
        self.assertEqual(src.read_text(), corrected)
        src.unlink()
        self.assertNotEqual(cli("submit", self.study, "P01").returncode, 0)
        self.assertEqual(self.report()["languages"]["salus"]["active"], 1)
        src.write_text(corrected)
        with concurrent.futures.ThreadPoolExecutor(2) as pool:
            submits = list(pool.map(lambda _: cli("submit", self.study, "P01"), range(2)))
        self.assertTrue(any(p.returncode == 0 for p in submits), submits)
        self.assertEqual(self.report()["languages"]["salus"]["correct"], 1)
        other = Path(self.tmp.name) / "human-empty"
        self.ok("init", other, "--mode", "human")
        human = json.loads(self.ok("report", other))
        self.assertEqual((human["mode"], human["started_participants"], human["pairs"]), ("human", 0, []))

    def test_extra_log_and_unattended_timeout(self):
        self.ok("init", self.study, "--mode", "rehearsal")
        self.ok("start", self.study, "P02")
        self.ok("give-up", self.study, "P02")
        self.ok("start", self.study, "P02")
        # B3 Rust. The intended status is correct, but the program also emits an extra log.
        src = self.study / "P02/02/task.rs"
        solution = edit("B3", "rust").rstrip().removesuffix("}")
        src.write_text(solution + '    eprintln!("unexpected log");\n}\n')
        self.assertEqual(cli("check", self.study, "P02").returncode, 1)
        self.ok("submit", self.study, "P02")
        self.ok("start", self.study, "P01")
        later = json.loads(self.ok("report", self.study, future=True))["languages"]
        self.assertEqual((later["rust"]["wrong"], later["rust"]["correct"]), (1, 0))
        self.assertEqual((later["salus"]["timeout"], later["salus"]["active"]), (1, 0))

    def test_on_time_submission_wins_during_grading(self):
        self.ok("init", self.study, "--mode", "rehearsal")
        self.ok("start", self.study, "P01")
        (self.study / "P01/01/task.sal").write_text(edit("A1", "salus"))
        marker = Path(self.tmp.name) / "grading"
        release = Path(self.tmp.name) / "resume"
        # Pause only the call into the grader. A report in a second process
        # observes the deadline passing while the on-time submission is in flight.
        slow = """
import runpy, sys, time
from pathlib import Path
script, study, marker, release = map(Path, sys.argv[1:])
sys.path.insert(0, str(script.parent))
import bench
normal = bench.evaluate
def evaluate(*args):
    marker.touch()
    until = time.monotonic() + 10
    while not release.exists() and time.monotonic() < until:
        time.sleep(.02)
    return normal(*args)
bench.evaluate = evaluate
sys.argv = [str(script), 'submit', str(study), 'P01']
runpy.run_path(str(script), run_name='__main__')
"""
        with subprocess.Popen([sys.executable, "-IB", "-c", slow, str(PILOT / "pilot.py"),
                               self.study, marker, release], stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True) as submit:
            try:
                deadline = time.monotonic() + 10
                while not marker.exists() and time.monotonic() < deadline and submit.poll() is None:
                    time.sleep(.02)
                self.assertTrue(marker.exists(), "submission never reached the grader")
                with concurrent.futures.ThreadPoolExecutor(1) as pool:
                    reporting = pool.submit(cli, "report", self.study, future=True)
                    time.sleep(.2)
                    release.touch()
                    report = reporting.result(timeout=20)
            finally:
                release.touch()
                out, err = submit.communicate(timeout=20)
        self.assertEqual(submit.returncode, 0, out + err)
        self.assertEqual(report.returncode, 0, report.stderr)
        counts = json.loads(report.stdout)["languages"]["salus"]
        self.assertEqual((counts["correct"], counts["timeout"]), (1, 0))


def export_review_evidence():
    native = Cases("test_native_diagnostics_and_hidden_semantics")
    hint = Cases("test_rust_debug_formatting_fails_the_b3_output_contract")
    with contextlib.redirect_stdout(sys.stderr):
        result = unittest.TextTestRunner(verbosity=2).run(unittest.TestSuite([native, hint]))
    if not result.wasSuccessful() or result.skipped:
        return 1
    native.observations["B3"]["rust"]["debug_formatting"] = hint.formatting
    version = subprocess.check_output([native.tools["rustc"], "--version"], text=True, timeout=30).strip()
    report = {"cases_sha256": hashlib.sha256(CASES_BYTES).hexdigest(), "rustc_version": version,
              "planned_schedule": native.planned_schedule, "cases": native.observations}
    print(json.dumps(report, indent=2, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    if "--rehearse-in" in sys.argv[1:] or "--review-evidence" in sys.argv[1:]:
        parser = argparse.ArgumentParser(description="Generate maintainer evidence for the diagnostics pilot.")
        command = parser.add_mutually_exclusive_group(required=True)
        command.add_argument("--review-evidence", action="store_true", help="write review evidence to stdout as JSON")
        command.add_argument("--rehearse-in", type=Path, help="keep the 36-slot technical rehearsal in this directory")
        args = parser.parse_args()
        if args.review_evidence:
            sys.exit(export_review_evidence())
        REHEARSE_IN = args.rehearse_in.resolve()
        sys.argv[1:] = ["Sessions.test_rehearsal_flow_and_denominators"]
    unittest.main(verbosity=2)
