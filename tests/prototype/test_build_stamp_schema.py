"""Unit tests for kcenon_deps.py build stamp schema v2 and unlink-on-failure."""

from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import kcenon_deps  # noqa: E402


class BuildStampSchemaTests(unittest.TestCase):
    def test_stamp_v2_required_fields(self) -> None:
        digest = kcenon_deps._adapter_sources_digest()
        payload = kcenon_deps.build_stamp_payload(
            sanitizers=True,
            current_digest=digest,
            upstream_shas={"common_system": "a" * 40, "thread_system": "b" * 40},
            adapters=["pool"],
        )
        self.assertEqual(payload["schema"], "salus.build_stamp.v2")
        self.assertIs(payload["sanitizers"], True)
        self.assertEqual(payload["sources_sha256"], digest)
        self.assertEqual(len(payload["lockfile_sha256"]), 64)
        self.assertEqual(len(payload["manifest_sha256"]), 64)
        self.assertEqual(payload["upstream_sha"], {"common_system": "a" * 40, "thread_system": "b" * 40})
        self.assertEqual(payload["adapters"], ["pool"])
        self.assertIn("toolchain", payload)
        for key in ("cmake", "clang", "ld"):
            self.assertIn(key, payload["toolchain"])
        self.assertIn("platform", payload)
        for key in ("os", "arch", "openssl", "sqlite3"):
            self.assertIn(key, payload["platform"])
        self.assertTrue(payload["created_at"].endswith("Z"))

    def test_failed_build_unlinks_stale_stamp_and_archive(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            cache_dir = Path(tmp) / "cache"
            build_dir = Path(tmp) / "build"
            (cache_dir / "common_system").mkdir(parents=True)
            (cache_dir / "thread_system").mkdir(parents=True)
            build_dir.mkdir(parents=True)

            stamp_path = build_dir / ".salus_build_stamp.json"
            stale_archive = build_dir / "libsalus_rt_kcenon_pool.a"
            stamp_path.write_text(json.dumps({"schema": "salus.build_stamp.v2"}) + "\n", encoding="utf-8")
            stale_archive.write_bytes(b"stale-archive")

            def fake_run(cmd, check=False):
                if cmd[0] == "git":
                    return subprocess.CompletedProcess(cmd, 0, stdout="c" * 40 + "\n", stderr="")
                if cmd[0] == "cmake":
                    return subprocess.CompletedProcess(cmd, 1, stdout="", stderr="simulated configure failure")
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")

            manifest = kcenon_deps.load_manifest(kcenon_deps.MANIFEST_PATH)
            resolved = kcenon_deps.resolve_repositories(manifest)
            with mock.patch.object(kcenon_deps, "_run", side_effect=fake_run):
                with self.assertRaises(RuntimeError):
                    kcenon_deps.build_adapters(
                        ["pool"],
                        cache_dir,
                        build_dir,
                        resolved,
                        do_fetch=False,
                        cached=False,
                        sanitizers=False,
                    )

            self.assertFalse(stamp_path.exists(), "stale stamp must be removed on failed build")
            self.assertFalse(stale_archive.exists(), "stale adapter archive must be removed on failed build")


if __name__ == "__main__":
    unittest.main()
