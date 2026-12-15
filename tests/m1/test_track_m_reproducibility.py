#!/usr/bin/env python3
"""Verify Track M reusable corpora, dictionaries, oracles, and simulators remain independently reproducible (#101)."""

from __future__ import annotations

import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]

# The full M1 collection also regenerates DICOM from Salus and runs compiler comparisons.
# Each entry pins the minimum number of tests in the documented portable subset.
STANDALONE = {
    "tests/m1/test_seed_catalog.py": (2, "NormalSeedCatalog"),
    "tests/m1/test_hl7_corpus.py": (8, "Corpus"),
    "tests/m1/test_fhir_corpus.py": (4, "R4Corpus"),
    "tests/m1/test_dicom_corpus.py": (2, "Part10Corpus.test_inventory_and_file_hashes",
                                     "Part10Corpus.test_meta_transfer_syntax_charset_pn_and_pixels_exact_bytes"),
    "tests/m1/test_hl7_dictionary.py": (4, "Dictionary"),
    "tests/m1/test_dicom_dictionary.py": (5, "Dictionary"),
    "tests/m1/test_ucum_dictionary.py": (6, "Dictionary"),
    "tests/m1/test_unit_oracle.py": (9, "OracleCLI"),
    "tests/m2/test_equivalence.py": (17, "A01Equivalence"),
}
INPUTS = (
    "review/m1-seeds.tsv", "review/m1-hl7/corpus", "review/m1-fhir/corpus", "review/m1-dicom/corpus",
    "review/m1-hl7/generate_dictionary.py", "review/m1-dicom/generate_dictionary.py",
    "review/m1-units/generate_dictionary.py", "review/m1-units/oracle.py",
    "review/m1-units/rehearse.py", "review/m1-units/corpus.json",
    "review/m1-hu/oracle.py", "review/m1-hu/corpus.json",
    "review/m2-equivalence/compare.py", "review/m2-equivalence/examples",
    "review/m4-gateway/m4_reference.py", "review/m4-gateway/diff_verify.py",
    "tools/gateway_journal.py", "tools/quarantine_cli.py",
)


class TrackMReproducibilityTests(unittest.TestCase):
    def test_track_m_reusable_assets_and_standalone_commands_present(self) -> None:
        required_files = [
            "review/m1-hu/corpus.json",
            "review/m1-hu/oracle.py",
            "review/m1-hu/compare_engines.py",
            "review/m1-units/corpus.json",
            "review/m1-units/rehearse.py",
            "review/m2-equivalence/processor.rs",
            "review/m2-equivalence/compare.py",
            "review/m2-equivalence/rehearse.py",
            "review/m2-equivalence/measure_ack.py",
            "review/m4-gateway/m4_reference.py",
            "review/m4-gateway/diff_verify.py",
            "docs/prereg/m1-readiness.md",
            "docs/prereg/g1-decision-package.md",
            "docs/prereg/m3-mvp-hazards.md",
            "spec/gateway-transitions.md",
        ]
        for rel in required_files:
            path = ROOT / rel
            self.assertTrue(path.is_file(), f"missing Track M asset: {rel}")
            self.assertGreater(path.stat().st_size, 0, f"empty Track M asset: {rel}")

    def test_portable_checks_run_outside_the_checkout_without_a_compiler(self) -> None:
        with tempfile.TemporaryDirectory(prefix="track m ") as tmp:
            root = pathlib.Path(tmp)
            for rel in (*INPUTS, *STANDALONE):
                src, dst = ROOT / rel, root / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                if src.is_dir():
                    shutil.copytree(src, dst)
                else:
                    shutil.copyfile(src, dst)

            # Child scripts also launch Python. Keep their import and tool lookup independent.
            env = {k: v for k, v in os.environ.items() if not k.startswith(("SALUS_", "PYTHON"))}
            env["PATH"] = str(root)

            def run(script, *args):
                proc = subprocess.run([sys.executable, "-IB", script, *args], cwd=root, env=env,
                                      capture_output=True, text=True, timeout=60)
                self.assertEqual(proc.returncode, 0, (script, proc.stdout, proc.stderr))
                return proc

            for script, (minimum, *cases) in STANDALONE.items():
                with self.subTest(script=script):
                    result = run(script, *cases)
                    totals = re.findall(r"^Ran (\d+) tests? in ", result.stderr, re.MULTILINE)
                    self.assertEqual(len(totals), 1, result.stderr)
                    self.assertGreaterEqual(int(totals[0]), minimum, script)
                    self.assertTrue(result.stderr.strip().endswith("\nOK"), result.stderr)

            self.assertIn("42/42 matched", run("review/m1-hu/oracle.py").stdout)
            for options, total in (((), 398), (("--pressure-pairs",), 39)):
                oracle = json.loads(run("review/m1-units/rehearse.py", "--oracle-only", *options).stdout)
                self.assertEqual((oracle["status"], oracle["scope"], oracle["total"], sum(oracle["counts"].values())),
                                 ("pass", "oracle-only", total, total))
            report = json.loads(run("review/m4-gateway/diff_verify.py").stdout)
            self.assertEqual((report["status"], report["total"], report["matched"], report["mismatches"]),
                             ("pass", 8, 8, []))
            self.assertFalse((root / "compiler").exists())


if __name__ == "__main__":
    unittest.main()
