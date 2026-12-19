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
            manifest_path = build_dir / kcenon_deps.LINK_MANIFEST_NAME
            stale_archive = build_dir / "libsalus_rt_kcenon_pool.a"
            stamp_path.write_text(json.dumps({"schema": "salus.build_stamp.v2"}) + "\n", encoding="utf-8")
            manifest_path.write_text("# salus.kcenon.links.v1\n", encoding="utf-8")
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
            self.assertFalse(manifest_path.exists(), "stale link manifest must be removed on failed build")
            self.assertFalse(stale_archive.exists(), "stale adapter archive must be removed on failed build")

    def test_write_link_manifest_sections_and_sanitizers(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            build_dir = Path(tmp) / "build"
            (build_dir / "lib").mkdir(parents=True)
            for rel in (
                "libsalus_rt_kcenon_pool.a",
                "lib/libthread_system.a",
                "libsalus_rt_kcenon_db.a",
                "libdatabase.a",
            ):
                p = build_dir / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(b"!<arch>\n")

            manifest_path = kcenon_deps.write_link_manifest(build_dir, sanitizers=False)
            self.assertEqual(manifest_path, build_dir.resolve() / "salus-kcenon-links.v1")
            text = manifest_path.read_text(encoding="utf-8")
            lines = text.splitlines()
            self.assertEqual(lines[0], "# salus.kcenon.links.v1")
            self.assertIn("[adapter:pool]", lines)
            self.assertIn("@force_load:libsalus_rt_kcenon_pool.a", lines)
            self.assertIn("@archive:lib/libthread_system.a", lines)
            self.assertIn("[adapter:database]", lines)
            self.assertIn("@archive:libsalus_rt_kcenon_db.a", lines)
            self.assertIn("@archive:libdatabase.a", lines)
            self.assertIn("-lsqlite3", lines)
            self.assertNotIn("[adapter:network]", lines)
            self.assertNotIn("-fsanitize=address,undefined", lines)

            kcenon_deps.write_link_manifest(build_dir, sanitizers=True)
            san_lines = manifest_path.read_text(encoding="utf-8").splitlines()
            self.assertIn("-fsanitize=address,undefined", san_lines)

    def test_use_lock_forwards_pinned_shas_to_build_adapters(self) -> None:
        manifest = kcenon_deps.load_manifest(kcenon_deps.MANIFEST_PATH)
        lock_doc = kcenon_deps.load_lockfile(kcenon_deps.DEFAULT_LOCK_PATH)
        expected_pins = {k: v["commit_sha"] for k, v in lock_doc["repositories"].items()}
        with mock.patch.object(kcenon_deps, "load_manifest", return_value=manifest), \
             mock.patch.object(kcenon_deps, "build_adapters", return_value={"link_args": []}) as mock_build:
            rc = kcenon_deps.main(["--use-lock", str(kcenon_deps.DEFAULT_LOCK_PATH), "--build", "--adapter", "pool"])
        self.assertEqual(rc, 0)
        self.assertEqual(mock_build.call_args.kwargs["pinned_shas"], expected_pins)

    def test_cmake_disables_fetchcontent_and_lockfile_pins_simdutf(self) -> None:
        cmake_text = (ROOT / "runtime/adapters/CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn("option(SALUS_ALLOW_FETCHCONTENT", cmake_text)
        self.assertIn("FETCHCONTENT_FULLY_DISCONNECTED ON", cmake_text)
        self.assertIn("UNIFIED_ALLOW_FETCHCONTENT OFF", cmake_text)
        lock_doc = kcenon_deps.load_lockfile(kcenon_deps.DEFAULT_LOCK_PATH)
        simdutf = lock_doc["transitive_soup"]["simdutf"]
        self.assertEqual(simdutf["version"], "5.2.5")
        self.assertEqual(len(simdutf["commit_sha"]), 40)
        self.assertEqual(len(simdutf["tree_sha256"]), 64)
        self.assertEqual(simdutf["license"], "Apache-2.0 OR MIT")


if __name__ == "__main__":
    unittest.main()
