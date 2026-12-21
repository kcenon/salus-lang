"""G2 초안 감사기를 외부 프로그램으로 실행하고 독립적인 관찰로 검사한다."""
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2] / "review/g2-coverage"


def read(path):
    return json.loads(path.read_bytes())


def write(path, data):
    path.write_text(json.dumps(data, ensure_ascii=False) + "\n", encoding="utf-8")


def row(rows, case_id):
    return next(item for item in rows if item["id"] == case_id)


class OpcodeInventory(unittest.TestCase):
    def setUp(self):
        repo = ROOT.parents[1]
        self.header = (repo / "compiler/prototype/mir/mir.hpp").read_text(encoding="utf-8")
        self.inventory = (repo / "docs/prereg/g2-mir-inventory.md").read_text(encoding="utf-8")
        self.points = [point["id"] for point in read(ROOT / "plan.json")["points"]]

    def check_inventory(self, header, inventory, points):
        source = re.sub(r"/\*.*?\*/|//[^\n]*", "", header, flags=re.S)
        enums = re.findall(r"\benum\s+class\s+Op\s*\{([^{}]*)\}\s*;", source)
        self.assertEqual(len(enums), 1, "expected one mir::Op enum")
        entries = enums[0].strip().removesuffix(",").split(",")
        opcodes = [name.strip() for name in entries]
        self.assertTrue(all(re.fullmatch(r"[A-Za-z_]\w*", name) for name in opcodes),
                        "unexpected mir::Op declaration")
        self.assertEqual(len(opcodes), len(set(opcodes)), "duplicate mir::Op name")

        heading = "\n| MIR Operation | Classification | Registered Points | Current Evidence and Limitations |\n|---|---|---|---|\n"
        self.assertEqual(inventory.count(heading), 1, "expected one MIR inventory table")
        table = inventory.split(heading, 1)[1].split("\n\n", 1)[0]
        names = set()
        referenced = set()
        for line in table.splitlines():
            match = re.fullmatch(r"\| `([A-Za-z_]\w*)` \| (Direct|Indirect|None) \| ([^|]+) \| ([^|]+) \|", line)
            self.assertIsNotNone(match, f"invalid MIR inventory row: {line}")
            name, coverage, refs, _ = match.groups()
            self.assertNotIn(name, names, f"duplicate inventory opcode: {name}")
            names.add(name)
            if coverage == "Direct":
                cells = refs.split(", ")
                self.assertTrue(all(re.fullmatch(r"`[a-z][a-z0-9.-]*`", cell) for cell in cells),
                                f"invalid registered points for {name}: {refs}")
                self.assertEqual(len(cells), len(set(cells)), f"duplicate point reference for {name}")
                referenced.update(cell[1:-1] for cell in cells)
            else:
                self.assertEqual(refs, "—", f"registered hits require direct coverage for {name}")
        self.assertSetEqual(names, set(opcodes), "MIR opcode inventory drift")
        self.assertSetEqual(referenced, set(points), "G2 point reference drift")

    def test_mir_opcodes_and_registered_points_match_inventory(self):
        self.check_inventory(self.header, self.inventory, self.points)

    def test_mir_inventory_rejects_opcode_and_point_drift(self):
        for replacement, expected in [
            ("Integer, NewOpcode,", "MIR opcode inventory drift"),
            ("", "MIR opcode inventory drift"),
            ("RenamedInteger,", "MIR opcode inventory drift"),
            ("Integer, Integer,", "duplicate mir::Op name"),
        ]:
            with self.subTest(replacement=replacement):
                header, count = re.subn(r"\bInteger\s*,", replacement, self.header, count=1)
                self.assertEqual(count, 1)
                with self.assertRaisesRegex(AssertionError, expected):
                    self.check_inventory(header, self.inventory, self.points)
        duplicate = next(line for line in self.inventory.splitlines() if line.startswith("| `Integer`"))
        for inventory, expected in [
            (self.inventory.replace(duplicate, f"{duplicate}\n{duplicate}", 1), "duplicate inventory opcode"),
            (self.inventory.replace("`mir.bind` |", "`mir.missing` |", 1), "G2 point reference drift"),
        ]:
            with self.subTest(expected=expected):
                self.assertNotEqual(inventory, self.inventory)
                with self.assertRaisesRegex(AssertionError, expected):
                    self.check_inventory(self.header, inventory, self.points)


class CoverageCLI(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        tmp = Path(self.temp.name)
        self.plan = tmp / "plan.json"
        self.mir = tmp / "mir.json"
        self.native = tmp / "native.json"
        self.plan.write_bytes((ROOT / "plan.json").read_bytes())
        for dest in (self.mir, self.native):
            dest.write_bytes((ROOT / "examples" / dest.name).read_bytes())

    def invoke(self, *args, expected):
        run = subprocess.run([sys.executable, "-IB", str(ROOT / "audit.py"), *map(str, args)],
                             cwd=self.temp.name, text=True, capture_output=True, timeout=10)
        self.assertEqual(run.stderr, "")
        report = json.loads(run.stdout)
        self.assertEqual(run.returncode, expected, report)
        if expected == 2:
            self.assertEqual(report["status"], "invalid", report)
            self.assertTrue(report["error"])
        return report

    def compare(self, expected=0):
        return self.invoke("compare", self.plan, self.mir, self.native, expected=expected)

    def change_row(self, path, case_id, **changes):
        data = read(path)
        row(data["runs"], case_id).update(changes)
        write(path, data)

    def change_plan_and_bind_reports(self, plan):
        write(self.plan, plan)
        digest = hashlib.sha256(self.plan.read_bytes()).hexdigest()
        for path in (self.mir, self.native):
            report = read(path)
            report["plan_sha256"] = digest
            write(path, report)

    def test_registered_floors_and_distinct_output_modes(self):
        plan = self.invoke("plan", self.plan, expected=0)
        self.assertEqual((plan["status"], plan["cases"], plan["failures"]), ("plan-ready", 16, []))
        self.assertEqual(plan["plan_sha256"], hashlib.sha256(self.plan.read_bytes()).hexdigest())
        floors = {
            1: "mir.bind mir.branch.true mir.branch.false mir.drop.normal mir.drop.unwind "
               "panic.integer-div-zero panic.index panic.integer-overflow panic.pre panic.post "
               "panic.assert task.await-ready task.await-suspend task.timer task.cancel",
            2: "mir.arithmetic mir.call mir.return task.spawn task.scope-join task.send task.receive "
               "task.seqcst-store task.seqcst-load",
        }
        expected = {key: {"minimum": n, "planned": n}
                    for n, keys in floors.items() for key in keys.split()}
        self.assertEqual(plan["points"], expected)
        result = self.compare()
        self.assertEqual((result["status"], result["cases"], result["failures"]),
                         ("rehearsal-match", 16, []))
        self.assertEqual(result["points"],
                         {k: dict(v, matched=v["minimum"]) for k, v in expected.items()})

    def test_planning_shortfall_cannot_pass_comparison(self):
        plan = read(self.plan)
        row(plan["points"], "mir.call")["minimum"] = 3
        self.change_plan_and_bind_reports(plan)
        partial = self.invoke("plan", self.plan, expected=1)
        self.assertEqual(partial["status"], "plan-gap")
        result = self.compare(1)
        self.assertEqual(result["status"], "rehearsal-gap")
        self.assertEqual(result["points"]["mir.call"], {"minimum": 3, "planned": 2, "matched": 2})

    def test_two_cases_with_same_schedule_do_not_cover_two_interleavings(self):
        plan = read(self.plan)
        row(plan["cases"], "atomic-after")["schedule"] = "store-first"
        self.change_plan_and_bind_reports(plan)
        for path in (self.mir, self.native):
            self.change_row(path, "atomic-after", schedule="store-first")
        result = self.compare(1)
        self.assertEqual(result["points"]["task.seqcst-load"],
                         {"minimum": 2, "planned": 1, "matched": 1})

    def test_repeated_id_and_unknown_case_or_hit_are_invalid(self):
        original = read(self.native)
        first = original["runs"][0]
        for rows in (original["runs"] + [first], [dict(first, id="unregistered")],
                     [dict(first, hits=["unknown.hit"])], [dict(first, hits=["mir.call", "mir.call"])]):
            with self.subTest(rows=len(rows), first=rows[0]["id"]):
                write(self.native, dict(original, runs=rows))
                self.compare(2)

    def test_empty_or_missing_engine_rows_cannot_pass(self):
        original = read(self.native)
        write(self.native, dict(original, runs=[]))
        result = self.compare(1)
        self.assertTrue(all(point["matched"] == 0 for point in result["points"].values()))
        write(self.native, dict(original, runs=[r for r in original["runs"] if r["id"] != "atomic-before"]))
        result = self.compare(1)
        self.assertEqual(result["points"]["task.seqcst-load"]["matched"], 1)
        self.assertIn("atomic-before", " ".join(result["failures"]))

    def test_missing_redundant_case_fails_even_when_all_floors_are_met(self):
        plan = read(self.plan)
        duplicate = dict(row(plan["cases"], "branch-true"), id="another-true", input="Use input 2.")
        plan["cases"].append(duplicate)
        self.change_plan_and_bind_reports(plan)
        result = self.compare(1)
        self.assertTrue(all(p["matched"] >= p["minimum"] for p in result["points"].values()))
        self.assertIn("another-true", " ".join(result["failures"]))

    def test_hits_split_between_engines_cannot_credit_any_point_of_the_case(self):
        self.change_row(self.mir, "argument-order", hits=["mir.call", "mir.return"])
        self.change_row(self.native, "argument-order", hits=["mir.bind", "mir.arithmetic"])
        result = self.compare(1)
        for key in ("mir.call", "mir.return", "mir.arithmetic"):
            self.assertEqual(result["points"][key]["matched"], 1)
        self.assertEqual(result["points"]["mir.bind"]["matched"], 0)

    def test_extra_known_hits_do_not_cover_an_unassigned_case(self):
        for path in (self.mir, self.native):
            self.change_row(path, "branch-true", hits=["mir.branch.true", "mir.return"])
        self.assertEqual(self.compare()["points"]["mir.return"]["matched"], 2)

    def test_common_wrong_return_and_wrong_panic_site_are_rejected_together(self):
        for path in (self.mir, self.native):
            self.change_row(path, "atomic-before", outcome={"return": "i32:0"})
            self.change_row(path, "div-zero", outcome={"panic": {"code": "integer-div-zero",
                                                                  "site": "other-division"}})
        report = self.compare(1)
        failures = " ".join(report["failures"])
        for case_id in ("atomic-before", "div-zero"):
            self.assertIn(case_id, failures)
        self.assertEqual(report["points"]["panic.integer-div-zero"]["matched"], 0)

    def test_effect_order_multiplicity_and_effects_after_panic_are_significant(self):
        for effects in (["stdout:second", "stdout:first"], ["stdout:first"],
                        ["stdout:first", "stdout:second", "stdout:second"],
                        ["stdout:first", "stdout:second", "stdout:after"]):
            with self.subTest(effects=effects):
                for path in (self.mir, self.native):
                    self.change_row(path, "div-zero", effects=effects)
                result = self.compare(1)
                self.assertEqual(result["points"]["panic.integer-div-zero"]["matched"], 0)
                self.assertIn("div-zero", " ".join(result["failures"]))

    # 두 엔진의 결과가 서로 같아도 미리 등록한 태스크 순서와 다르면 실패해야 한다. 비교기의 공통 오답에 대한 대조군이다.
    def test_equal_schedules_must_also_match_the_registered_schedule(self):
        for path in (self.mir, self.native):
            self.change_row(path, "channel-ready", schedule="receiver-first")
        result = self.compare(1)
        self.assertEqual(result["points"]["task.await-ready"]["matched"], 0)
        self.assertEqual(result["points"]["task.send"]["matched"], 1)

    def test_single_engine_outcome_type_and_code_must_match(self):
        for outcome in ({"return": "unit"}, {"panic": {"code": "post", "site": "check-state"}}):
            with self.subTest(outcome=outcome):
                self.change_row(self.native, "unwind-assert", outcome=outcome)
                result = self.compare(1)
                self.assertEqual(result["points"]["mir.drop.unwind"]["matched"], 0)

    def test_changed_plan_bytes_invalidate_old_reports(self):
        self.plan.write_bytes(self.plan.read_bytes() + b"\n")
        self.compare(2)

    # 같은 형식의 다른 엔진 보고서나 다른 계획의 결과를 끼워 넣어도 올바른 근거로 인정되지 않아야 한다.
    def test_each_report_is_bound_to_its_role_plan_and_environment(self):
        original = read(self.native)
        for key, value in (("engine", "mir"), ("plan_sha256", "0" * 64), ("clock", "wall"),
                           ("io", "live"), ("kind", "real"), ("version", True), ("extra", None)):
            with self.subTest(key=key):
                write(self.native, dict(original, **{key: value}))
                self.compare(2)
        # 첫 번째 보고서에 누락이 있으면 형식이 잘못된 두 번째 보고서도 여전히 비교를 무효로 만든다.
        write(self.mir, dict(read(self.mir), runs=[]))
        self.compare(2)

    def test_ambiguous_or_malformed_data_is_invalid(self):
        raw = self.mir.read_text(encoding="utf-8")
        for invalid in (raw.replace('"return": "unit"', '"return": "unit", "return": "unit"', 1),
                        raw.replace('"version": 1', '"version": NaN', 1),
                        raw.replace('"unit"', 'true', 1), "{", b"\xff",
                        "[" * 1400 + "0" + "]" * 1400):
            with self.subTest(size=len(invalid)):
                self.mir.write_bytes(invalid if isinstance(invalid, bytes) else invalid.encode())
                self.compare(2)
        self.mir.unlink()
        self.compare(2)

    def test_relabeling_the_same_input_and_schedule_cannot_inflate_coverage(self):
        plan = read(self.plan)
        original = row(plan["cases"], "argument-order")
        for form in ("salus", "scenario"):
            with self.subTest(form=form):
                clone = dict(original, id="repeat", form=form)
                write(self.plan, dict(plan, cases=plan["cases"] + [clone]))
                error = self.invoke("plan", self.plan, expected=2)["error"]
                self.assertIn("repeat", error)
                self.assertIn("argument-order", error)

    def test_panic_point_requires_its_own_terminal_panic(self):
        plan = read(self.plan)
        case = row(plan["cases"], "div-zero")
        case["outcome"] = {"return": "unit"}
        write(self.plan, plan)
        self.invoke("plan", self.plan, expected=2)
        case["outcome"] = {"panic": {"code": "integer-div-zero", "site": "divide"}}
        case["points"].append("panic.index")
        write(self.plan, plan)
        self.invoke("plan", self.plan, expected=2)

    def test_invalid_plan_references_ids_floors_and_inventory(self):
        for change in ("unknown", "duplicate-case", "duplicate-point", "duplicate-assignment",
                       "empty-assignment", "missing-group", "boolean-minimum", "zero-minimum"):
            plan = read(ROOT / "plan.json")
            with self.subTest(change=change):
                if change == "unknown":
                    plan["cases"][0]["points"].append("unknown")
                elif change == "duplicate-case":
                    plan["cases"].append(plan["cases"][0])
                elif change == "duplicate-point":
                    plan["points"].append(plan["points"][0])
                elif change == "duplicate-assignment":
                    plan["cases"][0]["points"].append("mir.bind")
                elif change == "empty-assignment":
                    plan["cases"][0]["points"] = []
                elif change == "missing-group":
                    for point in plan["points"]:
                        if point["group"] == "panic":
                            point["group"] = "mir"
                else:
                    plan["points"][0]["minimum"] = True if change == "boolean-minimum" else 0
                write(self.plan, plan)
                self.invoke("plan", self.plan, expected=2)


if __name__ == "__main__":
    unittest.main()
