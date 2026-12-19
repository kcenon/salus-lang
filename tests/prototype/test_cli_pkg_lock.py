"""Tests for #23: native salus.lock verification, `salus pkg lock/verify`, and `.salproj` pre-build enforcement."""
from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(sys.argv[1]) if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else ROOT / "compiler/prototype/build/salus"


def run_salus(*args: str, lock_key: str | None = "test-lock-signing-key") -> subprocess.CompletedProcess[str]:
    env = {k: v for k, v in os.environ.items() if k != "SALUS_LOCK_KEY"}
    if lock_key is not None:
        env["SALUS_LOCK_KEY"] = lock_key
    return subprocess.run([str(SALUS), *args], text=True, capture_output=True, check=False, env=env)


class TestCliPkgLock(unittest.TestCase):
    def _create_project(self, td: Path) -> tuple[Path, Path, Path, Path]:
        helper = td / "helper.sal"
        helper.write_text("module helper;\nexport fn dose() -> i32 { 42 }\n", encoding="utf-8")
        main = td / "main.sal"
        main.write_text(
            "module app;\nimport helper;\nfn main() -> i32 { io::println(f\"{helper::dose()}\"); 0 }\n",
            encoding="utf-8",
        )
        proj = td / "clinic.salproj"
        proj.write_text('entry "main.sal";\n', encoding="utf-8")
        lock = td / "salus.lock"
        return proj, main, helper, lock

    def test_deterministic_lock_verify_and_build(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            proj, _main, _helper, lock = self._create_project(td)

            r_lock1 = run_salus("pkg", "lock", "-o", str(lock), "helper=helper.sal:unsafe")
            self.assertEqual(r_lock1.returncode, 0, r_lock1.stderr)
            content1 = lock.read_text(encoding="utf-8")

            r_lock2 = run_salus("pkg", "lock", "-o", str(lock), "helper=helper.sal:unsafe")
            self.assertEqual(r_lock2.returncode, 0, r_lock2.stderr)
            self.assertEqual(content1, lock.read_text(encoding="utf-8"))

            r_ver = run_salus("pkg", "verify", "--json", str(proj))
            self.assertEqual(r_ver.returncode, 0, r_ver.stderr)
            pkgs = json.loads(r_ver.stdout)["packages"]
            self.assertEqual(len(pkgs), 1)
            self.assertEqual(pkgs[0]["name"], "helper")
            self.assertEqual(pkgs[0]["granted"], ["unsafe"])

            r_check = run_salus("check", str(proj))
            self.assertEqual(r_check.returncode, 0, r_check.stderr)
            r_run = run_salus("run", str(proj))
            self.assertEqual(r_run.returncode, 0, r_run.stderr)
            self.assertEqual(r_run.stdout.strip(), "42")

    def test_hash_mismatch_blocks_verify_and_build(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            proj, _main, helper, lock = self._create_project(td)
            self.assertEqual(run_salus("pkg", "lock", "-o", str(lock), "helper=helper.sal").returncode, 0)

            helper.write_text("module helper;\nexport fn dose() -> i32 { 999 }\n", encoding="utf-8")
            out_bin = td / "app"
            r_build = run_salus("build", "-o", str(out_bin), str(proj))
            self.assertEqual(r_build.returncode, 1)
            self.assertIn("[E_PROJECT]", r_build.stderr)
            self.assertIn("digest mismatch", r_build.stderr)
            self.assertIn("helper", r_build.stderr)
            self.assertFalse(out_bin.exists())

    def test_signature_failure_detected(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            proj, _main, _helper, lock = self._create_project(td)
            self.assertEqual(
                run_salus("pkg", "lock", "--key", "release-key-1", "-o", str(lock), "helper=helper.sal").returncode,
                0,
            )
            r_bad_key = run_salus("pkg", "verify", "--key", "wrong-key", str(lock))
            self.assertEqual(r_bad_key.returncode, 1)
            self.assertIn("[E_PROJECT]", r_bad_key.stderr)
            self.assertIn("signature verification failed", r_bad_key.stderr)
            self.assertIn("helper", r_bad_key.stderr)

            r_good_key = run_salus("pkg", "verify", "--key", "release-key-1", str(lock))
            self.assertEqual(r_good_key.returncode, 0, r_good_key.stderr)

    def test_missing_capability_permission_blocks_check(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            proj, _main, _helper, lock = self._create_project(td)
            self.assertEqual(
                run_salus("pkg", "lock", "-o", str(lock), "helper=helper.sal:unsafe,ffi").returncode,
                0,
            )
            # Revoke 'ffi' from granted
            text = lock.read_text(encoding="utf-8").replace('granted = "unsafe,ffi"', 'granted = "unsafe"')
            lock.write_text(text, encoding="utf-8")

            r_check = run_salus("check", str(proj))
            self.assertEqual(r_check.returncode, 1)
            self.assertIn("[E_PROJECT]", r_check.stderr)
            self.assertIn("missing permission 'ffi'", r_check.stderr)
            self.assertIn("helper", r_check.stderr)

            # Revoke 'unsafe' from granted
            lock.write_text(
                lock.read_text(encoding="utf-8").replace('granted = "unsafe"', 'granted = "ffi"'),
                encoding="utf-8",
            )
            r_unsafe = run_salus("check", str(proj))
            self.assertEqual(r_unsafe.returncode, 1)
            self.assertIn("[E_PROJECT]", r_unsafe.stderr)
            self.assertIn("missing permission 'unsafe'", r_unsafe.stderr)
            self.assertIn("helper", r_unsafe.stderr)

    def test_salproj_without_lockfile_still_works(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            proj, _main, _helper, _lock = self._create_project(td)
            r = run_salus("check", str(proj), lock_key=None)
            self.assertEqual(r.returncode, 0, r.stderr)

    def test_missing_signing_key_fails_closed(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            proj, _main, _helper, lock = self._create_project(td)
            r_lock = run_salus("pkg", "lock", "-o", str(lock), "helper=helper.sal", lock_key=None)
            self.assertEqual(r_lock.returncode, 1)
            self.assertIn("[E_PROJECT]", r_lock.stderr)
            self.assertFalse(lock.exists())

            self.assertEqual(run_salus("pkg", "lock", "-o", str(lock), "helper=helper.sal").returncode, 0)
            for cmd in (
                ("pkg", "verify", str(proj)),
                ("pkg", "list", str(proj)),
                ("check", str(proj)),
            ):
                r = run_salus(*cmd, lock_key=None)
                self.assertEqual(r.returncode, 1, f"{cmd} must fail closed without SALUS_LOCK_KEY or --key")
                self.assertIn("[E_PROJECT]", r.stderr)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
