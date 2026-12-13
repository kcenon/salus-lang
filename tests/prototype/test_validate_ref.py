"""Unit tests for tools/validate_ref.py and tools/audit_action_pins.py."""

from __future__ import annotations

import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import validate_ref  # noqa: E402


class ValidateRefTests(unittest.TestCase):
    def test_valid_refs(self) -> None:
        for ref in [
            "develop",
            "main",
            "v1.2.3",
            "release/2026.12",
            "feat/track-y1_01",
            "a1b2c3d4e5f60718293a4b5c6d7e8f9012345678",
        ]:
            ok, reason = validate_ref.validate_ref(ref)
            self.assertTrue(ok, f"expected valid ref {ref!r}, got {reason}")

    def test_invalid_refs(self) -> None:
        for ref in [
            "",
            "; rm -rf /",
            "../../etc/passwd",
            "develop && id",
            "$(whoami)",
            "`uname`",
            "-upload-pack=evil",
            "/etc/passwd",
            ".hidden",
            "branch/",
            "branch.",
            "branch.lock",
            "a..b",
            "a//b",
            "a b",
            "a" * 101,
        ]:
            ok, _ = validate_ref.validate_ref(ref)
            self.assertFalse(ok, f"expected invalid ref {ref!r} to be rejected")

    def test_cli_env_mode(self) -> None:
        res = subprocess.run(
            [sys.executable, str(ROOT / "tools/validate_ref.py"), "--env", "TEST_REF"],
            env={"TEST_REF": "develop"},
            capture_output=True,
            text=True,
        )
        self.assertEqual(res.returncode, 0)
        self.assertEqual(res.stdout.strip(), "develop")

        bad = subprocess.run(
            [sys.executable, str(ROOT / "tools/validate_ref.py"), "--env", "TEST_REF"],
            env={"TEST_REF": "; rm -rf /"},
            capture_output=True,
            text=True,
        )
        self.assertEqual(bad.returncode, 2)


if __name__ == "__main__":
    unittest.main()
