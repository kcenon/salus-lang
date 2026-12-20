#!/usr/bin/env python3
"""Tests for #27 & #530: native `salus evidence --usability-handoff` (release-only & G4 criterion 6).

M5 volume geometry validation (#28) is verified across AST, MIR, and Native engines in
tests/run/declarative/volume_series_validation.sal and tests/prototype/test_volume_3d_acceptance.py.
"""

from __future__ import annotations

import hashlib
import json
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", ROOT / "compiler/prototype/build/salus")).resolve()


def _run_salus(*args: str, cwd: Path | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(SALUS), *args],
        cwd=cwd,
        text=True,
        capture_output=True,
        check=False,
    )


class M5AndEvidenceTests(unittest.TestCase):
    SAMPLE = (
        '#! [safety_class(B)]\n'
        'module gateway_sample;\n'
        '#[req("SRS-A01-01")]\n'
        'export fn check_ok(v: i32) -> bool { v > 0 }\n'
        'fn main() -> i32 { if check_ok(1) { 0 } else { 1 } }\n'
    ).replace("#! [", "#![")

    def test_retired_python_evidence_wrapper_is_removed(self) -> None:
        self.assertFalse((ROOT / "tools/salus_evidence.py").exists())

    def test_release_evidence_accepts_release_and_refuses_non_release_and_bad_handoff(self) -> None:
        handoff_src = ROOT / "usability/reconciliation-cli-handoff.json"
        handoff_raw = handoff_src.read_bytes()
        handoff_sha = hashlib.sha256(handoff_raw).hexdigest()

        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            src = td_path / "app.sal"
            src.write_text(self.SAMPLE, encoding="utf-8")
            rel_bin = td_path / "app.release"
            dbg_bin = td_path / "app.debug"

            self.assertEqual(_run_salus("build", "--release", "-o", str(rel_bin), str(src)).returncode, 0)
            self.assertEqual(_run_salus("build", "-o", str(dbg_bin), str(src)).returncode, 0)

            rejected_dbg = td_path / "rejected_dbg"
            r_dbg = _run_salus(
                "evidence", "--binary", str(dbg_bin), "--safety-class", "B",
                "--usability-handoff", str(handoff_src), "-o", str(rejected_dbg), str(src),
            )
            self.assertEqual(r_dbg.returncode, 2)
            self.assertIn("does not match", r_dbg.stderr)
            self.assertFalse(rejected_dbg.exists())

            rejected_cls = td_path / "rejected_cls"
            r_cls = _run_salus(
                "evidence", "--binary", str(rel_bin), "--safety-class", "C",
                "--usability-handoff", str(handoff_src), "-o", str(rejected_cls), str(src),
            )
            self.assertEqual(r_cls.returncode, 2)
            self.assertFalse(rejected_cls.exists())

            for idx, bad_usability in enumerate((
                {},
                {"formative_usability": "  ", "representative_user_participants": 0,
                 "residual_use_risks": ["x"], "manufacturer_duties": ["y"]},
                {"formative_usability": "not measured", "representative_user_participants": True,
                 "residual_use_risks": ["x"], "manufacturer_duties": ["y"]},
                {"formative_usability": "not measured", "representative_user_participants": -1,
                 "residual_use_risks": ["x"], "manufacturer_duties": ["y"]},
                {"formative_usability": "not measured", "representative_user_participants": 0,
                 "residual_use_risks": [], "manufacturer_duties": ["y"]},
                {"formative_usability": "not measured", "representative_user_participants": 0,
                 "residual_use_risks": ["x"], "manufacturer_duties": []},
            )):
                bad_file = td_path / f"bad_{idx}.json"
                bad_file.write_text(json.dumps(bad_usability), encoding="utf-8")
                bad_out = td_path / f"bad_out_{idx}"
                r_bad = _run_salus(
                    "evidence", "--binary", str(rel_bin), "--safety-class", "B",
                    "--usability-handoff", str(bad_file), "-o", str(bad_out), str(src),
                )
                self.assertEqual(r_bad.returncode, 2, f"case {idx}: {r_bad.stderr}")
                self.assertIn("E_EVIDENCE_USABILITY", r_bad.stderr)
                self.assertFalse(bad_out.exists())

            out = td_path / "evidence"
            r_ok = _run_salus(
                "evidence", "--binary", str(rel_bin), "--safety-class", "B",
                "--usability-handoff", str(handoff_src), "-o", str(out), str(src),
            )
            self.assertEqual(r_ok.returncode, 0, r_ok.stderr)
            manifest = json.loads((out / "manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["schema"], "salus.evidence.v1")
            self.assertIs(manifest["release_only"], True)
            self.assertEqual(manifest["safety_class"], "B")
            self.assertEqual(manifest["binary_digest"], hashlib.sha256(rel_bin.read_bytes()).hexdigest())
            self.assertEqual(manifest["usability_handoff"], "usability/handoff.json")
            self.assertEqual(manifest["usability_handoff_sha256"], handoff_sha)
            self.assertEqual(len(manifest["bundle_digest"]), 64)

            written_handoff_path = out / "usability/handoff.json"
            self.assertTrue(written_handoff_path.is_file())
            written_handoff = json.loads(written_handoff_path.read_text(encoding="utf-8"))
            self.assertEqual(written_handoff["formative_usability"], "not measured")
            self.assertEqual(written_handoff["representative_user_participants"], 0)
            self.assertGreaterEqual(len(written_handoff["residual_use_risks"]), 1)
            self.assertGreaterEqual(len(written_handoff["manufacturer_duties"]), 1)


if __name__ == "__main__":
    unittest.main()
