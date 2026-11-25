"""Check G1 rehearsal export boundaries without building tools or opening pilot sessions."""

from copy import deepcopy
from io import BytesIO, StringIO
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest.mock import patch
from zipfile import ZipFile


ROOT = Path(__file__).resolve().parents[2]
TOOL = ROOT / "review/g1-comparison/prepare.py"
g1 = runpy.run_path(str(TOOL))
pilot = g1["pilot"]


class G1Comparison(unittest.TestCase):
    def setUp(self):
        self.cases = g1["load_candidates"]()

    def test_whole_rehearsal_bundles_and_one_task_releases(self):
        test_cases = deepcopy(self.cases)
        for case in test_cases.values():
            case["expected_hidden"] = "PRIVATE-EXPECTED"
            for language in pilot.LANGUAGES:
                case[language].update(reference="PRIVATE-REFERENCE", hidden="PRIVATE-INPUT",
                                      incorrect="PRIVATE-WRONG", codes=["PRIVATE-DIAGNOSTIC"])
        for family in ("A", "B"):
            case_ids = tuple(f"{family}{number}" for number in range(1, 5))
            self.assertEqual([test_cases[case_id]["domain"] for case_id in case_ids],
                             ["unit", "frame", "phi", "ownership"])
            for language in pilot.LANGUAGES:
                for selected in (case_ids, *((case_id,) for case_id in case_ids)):
                    with self.subTest(family=family, language=language, selected=selected):
                        zipped = g1["participant_zip"](test_cases, selected, language)
                        self.assertEqual(zipped, g1["participant_zip"](self.cases, selected, language))
                        with ZipFile(BytesIO(zipped)) as archive:
                            extension = ".sal" if language == "salus" else ".rs"
                            expected = {"README.md"}
                            for case_id in selected:
                                expected.update({f"{case_id}/brief.txt", f"{case_id}/task{extension}",
                                                 f"{case_id}/public-main{extension}"})
                                case = test_cases[case_id]
                                self.assertEqual(archive.read(f"{case_id}/task{extension}").decode(),
                                                 case[language]["source"])
                                self.assertEqual(archive.read(f"{case_id}/public-main{extension}").decode(),
                                                 case[language]["public"])
                                brief = archive.read(f"{case_id}/brief.txt").decode()
                                self.assertIn(case["brief"], brief)
                                self.assertTrue(brief.endswith(case["expected_public"]))
                            self.assertEqual(sorted(archive.namelist()), sorted(expected))
                            self.assertEqual(archive.testzip(), None)
                            self.assertTrue(all(b"PRIVATE-" not in archive.read(name) for name in expected))

    def test_release_cli_creates_only_selected_task_and_preserves_existing_archive(self):
        def invoke(*args):
            return subprocess.run([sys.executable, "-IB", TOOL, *args], capture_output=True, timeout=15)

        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "participant.zip"
            result = invoke("release", "B4", "rust", path)
            self.assertEqual((result.returncode, result.stdout, result.stderr), (0, b"", b""))
            before = path.read_bytes()
            with ZipFile(path) as archive:
                self.assertEqual(archive.namelist(),
                                 ["B4/brief.txt", "B4/public-main.rs", "B4/task.rs", "README.md"])
            result = invoke("export", "A", "salus", path)
            self.assertEqual(result.returncode, 3, result.stderr)
            self.assertEqual(path.read_bytes(), before)
            self.assertEqual(list(path.parent.iterdir()), [path])

    def test_failed_archive_write_leaves_no_destination_or_temporary_files(self):
        def fail_after_partial_write(path, data):
            with path.open("wb") as stream:
                stream.write(data[:2])
            raise OSError("simulated write failure")

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            with patch.object(Path, "write_bytes", fail_after_partial_write):
                with self.assertRaisesRegex(OSError, "simulated write failure"):
                    g1["write_archive"](root / "archive.zip", b"data")
            self.assertEqual(list(root.iterdir()), [])
            g1["write_archive"](root / "archive.zip", b"complete")
            self.assertEqual((root / "archive.zip").read_bytes(), b"complete")

    def test_public_operator_check_receives_only_public_fields_and_preserves_actual_diagnostic(self):
        case = self.cases["A4"]
        prepared_tools = {"salus": "test-placeholder"}
        diagnostic = "task.sal:14:17: [E_MOVE] use of moved value 'pending'\n"
        loaded_bench = object()
        with patch.object(pilot, "load_bench", return_value=loaded_bench), \
                patch.object(pilot, "prepare_toolchain", return_value=prepared_tools), \
                patch.object(pilot, "evaluate", return_value=pilot.Result("compile_error", "", diagnostic)) as evaluate, \
                redirect_stdout(StringIO()) as out, redirect_stderr(StringIO()) as err:
            result = g1["check_public"](case, "salus", case["salus"]["source"])
        self.assertEqual(result, 1)
        self.assertEqual(out.getvalue(), "")
        self.assertEqual(err.getvalue(), diagnostic)
        evaluate.assert_called_once_with(loaded_bench, prepared_tools, {
            "id": "A4",
            "domain": "ownership",
            "expected_public": case["expected_public"],
            "salus": {"public": case["salus"]["public"]},
        }, "salus", case["salus"]["source"], "public")


if __name__ == "__main__":
    unittest.main()
