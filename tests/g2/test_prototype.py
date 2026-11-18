"""Run the source programs in the G2 draft through the current Salus CLI."""
import json
from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
PLAN = ROOT / "review/g2-coverage/plan.json"


class PrototypeObservations(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.source = Path(self.temp.name) / "probe.sal"

    def run_salus(self, command, *options, combine=False):
        return subprocess.run(
            [str(BINARY), command, *options, str(self.source)], text=True, timeout=10,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT if combine else subprocess.PIPE,
        )

    def check_source(self, program):
        self.source.write_text(program, encoding="utf-8")
        check = self.run_salus("check")
        self.assertEqual((check.returncode, check.stdout, check.stderr), (0, "", ""))

    def assert_registered_return(self, case, *options):
        stdout = "".join(e.removeprefix("stdout:") + "\n" for e in case["effects"] if e.startswith("stdout:"))
        audit = "".join(e + "\n" for e in case["effects"] if e.startswith("audit:"))
        observed = self.run_salus("run", *options, "--trace-result")
        self.assertEqual((observed.returncode, observed.stdout, observed.stderr),
                         (0, stdout, audit + "result " + case["outcome"]["return"] + "\n"))

    def test_planned_source_programs(self):
        expected = {
            "argument-order": ["left", "right", "23"],
            "nested-call": ["inner", "outer", "7"],
        }
        cases = json.loads(PLAN.read_bytes())["cases"]
        sources = {case["id"]: case for case in cases if case["form"] == "salus"}
        self.assertEqual(set(sources), set(expected))
        for case_id, case in sources.items():
            with self.subTest(case=case_id):
                lines = expected[case_id]
                self.assertEqual(case["effects"], ["stdout:" + line for line in lines])
                self.assertEqual(case["outcome"], {"return": "unit"})
                self.check_source(case["input"])
                run = self.run_salus("run")
                self.assertEqual((run.returncode, run.stdout, run.stderr),
                                 (0, "\n".join(lines) + "\n", ""))
                self.assert_registered_return(case)

    def test_prototype_runtime_error_preserves_prior_effects_and_location(self):
        # This prototype-specific f64 probe is outside G2's integer panic corpus.
        self.check_source(
            'module probe.precision;\nfn main() {\n'
            '    io::println("first");\n    io::println("second");\n'
            '    let x = 7.0 / 0.0;\n    io::println("after");\n}\n'
        )
        run = self.run_salus("run", combine=True)
        self.assertEqual(run.returncode, 1)
        self.assertEqual(run.stdout.splitlines(),
                         ["first", "second", f"{self.source}:5:17: [E_RUNTIME] division by zero"])

    def test_registered_integer_panic_sites(self):
        self.assert_registered_panics((
            ("div-zero", "integer-div-zero", "divide", 4, 18, "/", "i32 division by zero"),
            ("overflow-add", "overflow", "checked-add", 4, 18, "+", "i32 overflow in `+`"),
        ))

    def test_registered_contract_sites(self):
        self.assert_registered_panics((
            ("precondition", "pre", "positive-input", 4, 5, "pre(", "precondition failed in `positive`"),
            ("postcondition", "post", "positive-result", 4, 5, "post(", "postcondition failed in `positive`"),
        ))

    def test_registered_array_bound(self):
        self.assert_registered_panics((
            ("out-of-bounds", "bounds", "read-index", 5, 11, "[", "array index out of bounds"),
        ))

    def test_registered_normal_and_unwind_drops(self):
        cases = {c["id"]: c for c in json.loads(PLAN.read_bytes())["cases"]}
        for case_id in ("drop-normal", "unwind-assert"):
            with self.subTest(case=case_id):
                case = cases[case_id]
                self.source = PLAN.parent / "sources" / (case_id + ".sal")
                panic = case_id == "unwind-assert"
                expected_points = ["mir.drop.unwind", "panic.assert"] if panic else ["mir.drop.normal"]
                self.assertEqual(case["points"], expected_points)
                if panic:
                    self.assertEqual(case["outcome"], {"panic": {"code": "assert", "site": "check-state"}})
                    line = self.source.read_text(encoding="utf-8").splitlines()[12]
                    self.assertTrue(line.startswith("assert(false)", 8))
                else:
                    self.assertEqual(case["outcome"], {"return": "unit"})
                checked = self.run_salus("check")
                self.assertEqual((checked.returncode, checked.stdout, checked.stderr), (0, "", ""))
                effects = case["effects"]
                self.assertTrue(all(e.startswith(("stdout:", "audit:")) for e in effects))
                stdout = "".join(e.removeprefix("stdout:") + "\n" for e in effects if e.startswith("stdout:"))
                audit = "".join(e + "\n" for e in effects if e.startswith("audit:"))
                ordered = "".join(e.removeprefix("stdout:") + "\n" for e in effects)
                diagnostic = f"{self.source}:13:9: [E_RUNTIME] assertion failed\n" if panic else ""
                run = self.run_salus("run")
                self.assertEqual((run.returncode, run.stdout, run.stderr), (int(panic), stdout, audit + diagnostic))
                merged = self.run_salus("run", combine=True)
                self.assertEqual((merged.returncode, merged.stdout), (int(panic), ordered + diagnostic))
                if not panic:
                    self.assert_registered_return(case)

    def test_registered_channel_schedules(self):
        cases = {case["id"]: case for case in json.loads(PLAN.read_bytes())["cases"]}
        self.source = ROOT / "examples/channel.sal"
        checked = self.run_salus("check")
        self.assertEqual((checked.returncode, checked.stdout, checked.stderr), (0, "", ""))
        for case_id, immediate in (("channel-ready", True), ("channel-suspend", False)):
            with self.subTest(case=case_id):
                case = cases[case_id]
                poll = "await-ready" if immediate else "await-suspend"
                self.assertEqual(case["points"], ["task.spawn", "task.scope-join", "task.send",
                                                  "task.receive", "task." + poll])
                self.assertEqual(case["outcome"], {"return": "unit"})
                opts = ("--schedule", case["schedule"])
                plain = self.run_salus("run", *opts)
                self.assertEqual((plain.returncode, plain.stderr), (0, ""))
                self.assertEqual(["stdout:" + s for s in plain.stdout.splitlines()], case["effects"])
                self.assert_registered_return(case, *opts)
                traced = self.run_salus("run", *opts, "--trace-tasks", combine=True)
                self.assertEqual(traced.returncode, 0, traced.stdout)
                events = traced.stdout.splitlines()

                def once(task, event, *details):
                    indices = [i for i, line in enumerate(events) if line.split()[:2] == [f"task={task}", event]
                               and set(details).issubset(line.split()[2:])]
                    self.assertEqual(len(indices), 1, (task, event, details, events))
                    return indices[0]

                spawn = once(0, "spawn")
                send, finish_child = once(1, "send"), once(1, "finish")
                receive, join = once(0, "receive"), once(0, "join")
                first_poll = once(0, poll, "op=receive")
                self.assertFalse(any(line.startswith("task=0 await-") and "op=receive" in line.split()
                                     and line.split()[1] != poll for line in events))
                self.assertEqual(events.count("7"), 1, events)
                output = events.index("7")
                if immediate:
                    order = [spawn, send, finish_child, first_poll, receive, output, join, once(0, "finish")]
                else:
                    wake = once(0, "wake", "op=receive")
                    order = [spawn, first_poll, send, wake, receive, output, join, once(0, "finish")]
                self.assertEqual(order, sorted(order), events)
                self.assertLess(finish_child, once(0, "finish"))

    def test_registered_timeout_cancels_child_before_reporting(self):
        case = next(c for c in json.loads(PLAN.read_bytes())["cases"] if c["id"] == "timeout-cancel")
        self.assertEqual(case["points"], ["task.timer", "task.cancel"])
        self.assertEqual(case["outcome"], {"return": "unit"})
        self.source = ROOT / "examples/timeout.sal"
        check = self.run_salus("check")
        self.assertEqual((check.returncode, check.stdout, check.stderr), (0, "", ""))
        opts = ("--schedule", case["schedule"])
        run = self.run_salus("run", *opts)
        self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "timeout\n", "audit:drop-child\n"))
        self.assert_registered_return(case, *opts)
        merged = self.run_salus("run", *opts, combine=True)
        effects = [x if x.startswith("audit:") else "stdout:" + x for x in merged.stdout.splitlines()]
        self.assertEqual((merged.returncode, effects), (0, case["effects"]))

        traced = self.run_salus("run", *opts, "--trace-tasks", combine=True)
        self.assertEqual(traced.returncode, 0, traced.stdout)
        lines = traced.stdout.splitlines()
        expected = ["task=0 timer op=deadline tick=3", "task=1 timer op=sleep tick=5", "clock tick=3",
                    "task=0 cancel tick=3", "task=1 wake op=sleep reason=cancel", "audit:drop-child",
                    "timeout", "task=0 timer op=sleep tick=5", "clock tick=5", "task=0 finish"]
        for event in expected:
            self.assertEqual(lines.count(event), 1, (event, lines))
        indices = [lines.index(event) for event in expected]
        self.assertEqual(indices, sorted(indices), lines)
        self.assertFalse(any(line.startswith("task=1 ") for line in lines[lines.index("clock tick=5")+1:]))
        self.assertNotIn("late", lines)

    def test_registered_seqcst_orders_and_actual_return_value(self):
        cases = {case["id"]: case for case in json.loads(PLAN.read_bytes())["cases"]}
        self.source = ROOT / "examples/atomic.sal"
        checked = self.run_salus("check")
        self.assertEqual((checked.returncode, checked.stdout, checked.stderr), (0, "", ""))
        for case_id in ("atomic-before", "atomic-after"):
            with self.subTest(case=case_id):
                case = cases[case_id]
                opts = ("--schedule", case["schedule"])
                self.assertEqual(case["effects"], [])
                plain = self.run_salus("run", *opts)
                self.assertEqual((plain.returncode, plain.stdout, plain.stderr), (0, "", ""))
                self.assert_registered_return(case, *opts)
                expected = "result " + case["outcome"]["return"]

                traced = self.run_salus("run", *opts, "--trace-tasks", "--trace-result")
                self.assertEqual((traced.returncode, traced.stdout), (0, ""))
                lines = traced.stderr.splitlines()
                operations = [line for line in lines if " seqcst-" in line]
                self.assertEqual(sorted("task." + line.split()[1] for line in operations), sorted(case["points"]))
                store, load = "task=1 seqcst-store", "task=2 seqcst-load"
                self.assertEqual(operations, [store, load] if case_id == "atomic-before" else [load, store])
                self.assertEqual(lines[-2:], ["task=0 finish", expected])

    def assert_registered_panics(self, probes):
        cases = {case["id"]: case for case in json.loads(PLAN.read_bytes())["cases"]}
        for case_id, code, site, line, column, symbol, diagnostic in probes:
            with self.subTest(case=case_id):
                self.source = PLAN.parent / "sources" / (case_id + ".sal")
                source_line = self.source.read_text(encoding="utf-8").splitlines()[line - 1]
                self.assertTrue(source_line.startswith(symbol, column - 1))
                self.assertEqual(cases[case_id]["outcome"], {"panic": {"code": code, "site": site}})
                checked = self.run_salus("check")
                self.assertEqual((checked.returncode, checked.stdout, checked.stderr), (0, "", ""))
                run = self.run_salus("run")
                self.assertEqual(run.returncode, 1)
                self.assertEqual(run.stderr, f"{self.source}:{line}:{column}: [E_RUNTIME] {diagnostic}\n")
                effects = cases[case_id]["effects"]
                self.assertTrue(all(effect.startswith("stdout:") for effect in effects))
                self.assertEqual(run.stdout, "".join(effect.removeprefix("stdout:") + "\n" for effect in effects))
                combined = self.run_salus("run", combine=True)
                self.assertEqual((combined.returncode, combined.stdout), (1, run.stdout + run.stderr))

    def test_registered_branch_edges_and_return_values(self):
        cases = {case["id"]: case for case in json.loads(PLAN.read_bytes())["cases"]}
        # Run the example's sign function once per registered input. Its own
        # output remains the only program effect; the CLI observes the return.
        source = (ROOT / "examples/branches.sal").read_text(encoding="utf-8")
        functions, separator, _ = source.partition("\nfn main()")
        self.assertTrue(separator)
        for edge, argument in (("true", 1), ("false", 0)):
            with self.subTest(edge=edge):
                case = cases["branch-" + edge]
                self.assertEqual(case["points"], ["mir.branch." + edge])
                self.check_source(functions + f"\nfn main() -> i32 {{ sign({argument}) }}\n")
                self.assert_registered_return(case)


if __name__ == "__main__":
    unittest.main()
