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
        self.assertIn("option(SALUS_ALLOW_SYSTEM_SIMDUTF", cmake_text)
        self.assertIn("CMAKE_DISABLE_FIND_PACKAGE_simdutf ON", cmake_text)
        self.assertIn("find_package(simdutf 5.2.5 EXACT CONFIG QUIET)", cmake_text)
        self.assertIn("FETCHCONTENT_FULLY_DISCONNECTED ON", cmake_text)
        self.assertIn("UNIFIED_ALLOW_FETCHCONTENT OFF", cmake_text)
        lock_doc = kcenon_deps.load_lockfile(kcenon_deps.DEFAULT_LOCK_PATH)
        simdutf = lock_doc["transitive_soup"]["simdutf"]
        self.assertEqual(simdutf["version"], "5.2.5")
        self.assertEqual(len(simdutf["commit_sha"]), 40)
        self.assertEqual(len(simdutf["tree_sha256"]), 64)
        self.assertEqual(simdutf["license"], "Apache-2.0 OR MIT")

    def test_simdutf_archive_digest_lock_sync_recompute_and_dirty_guard(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            build_dir = tmp_path / "build"
            (build_dir / "lib").mkdir(parents=True)
            (build_dir / "deps/simdutf/src").mkdir(parents=True)
            for rel in (
                "libsalus_rt_kcenon_pool.a",
                "lib/libthread_system.a",
                "deps/simdutf/src/libsimdutf.a",
            ):
                p = build_dir / rel
                p.write_bytes(b"!<arch>\n" + rel.encode("ascii"))
            digests = kcenon_deps._collect_built_archive_digests(["pool"], build_dir)
            self.assertIn("deps/simdutf/src/libsimdutf.a", digests)

            # verify_lockfile detects manifest URL drift and thread_system simdutf ref mismatch
            lock_doc = json.loads(kcenon_deps.DEFAULT_LOCK_PATH.read_text(encoding="utf-8"))
            manifest_doc = json.loads(kcenon_deps.MANIFEST_PATH.read_text(encoding="utf-8"))
            drifted_manifest = tmp_path / "drifted_manifest.json"
            manifest_doc["repositories"]["common_system"]["repo"] = "https://example.com/drifted.git"
            drifted_manifest.write_text(json.dumps(manifest_doc), encoding="utf-8")

            cache_dir = tmp_path / "cache"
            ts_cmake = cache_dir / "thread_system/cmake/thread_system_dependencies.cmake"
            ts_cmake.parent.mkdir(parents=True)
            ts_cmake.write_text('set(THREAD_SYSTEM_SIMDUTF_FETCHCONTENT_TAG "v9.9.9")\n', encoding="utf-8")
            lock_copy = tmp_path / "kcenon.lock.json"
            lock_copy.write_text(json.dumps(lock_doc), encoding="utf-8")

            ok, _, mismatches = kcenon_deps.verify_lockfile(lock_copy, cache_dir, manifest_path=drifted_manifest)
            self.assertFalse(ok)
            joined = "\n".join(mismatches)
            self.assertIn("repo URL mismatch", joined)
            self.assertIn("thread_system_dependencies.cmake", joined)

            # write_lockfile recomputes transitive_soup.simdutf commit/tree SHAs when checkout exists
            (cache_dir / "simdutf/.git").mkdir(parents=True)
            (cache_dir / "common_system/.git").mkdir(parents=True)
            manifest = kcenon_deps.load_manifest(kcenon_deps.MANIFEST_PATH)
            resolved = kcenon_deps.resolve_repositories(manifest)
            for name in resolved:
                (cache_dir / name / ".git").mkdir(parents=True, exist_ok=True)
            new_sha = "1" * 40
            new_tree = "2" * 40

            def fake_git_run(cmd, check=False):
                if cmd[0] == "git" and "rev-parse" in cmd:
                    if "HEAD^{tree}" in cmd:
                        return subprocess.CompletedProcess(cmd, 0, stdout=new_tree + "\n", stderr="")
                    if "HEAD" in cmd:
                        return subprocess.CompletedProcess(cmd, 0, stdout=new_sha + "\n", stderr="")
                return subprocess.CompletedProcess(cmd, 0, stdout="main\n", stderr="")

            with mock.patch.object(kcenon_deps, "_run", side_effect=fake_git_run):
                written = kcenon_deps.write_lockfile(lock_copy, manifest, resolved, cache_dir, do_fetch=False)
            self.assertEqual(written["transitive_soup"]["simdutf"]["commit_sha"], new_sha)
            self.assertEqual(written["transitive_soup"]["simdutf"]["tree_sha"], new_tree)

            # build_adapters rejects a dirty simdutf checkout
            (cache_dir / "thread_system/.git").mkdir(parents=True, exist_ok=True)
            def fake_dirty_run(cmd, check=False):
                if cmd[0] == "git" and "status" in cmd and str(cache_dir / "simdutf") in cmd:
                    return subprocess.CompletedProcess(cmd, 0, stdout=" M dirty.cpp\n", stderr="")
                if cmd[0] == "git" and "status" in cmd:
                    return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
                if cmd[0] == "git" and "rev-parse" in cmd:
                    return subprocess.CompletedProcess(cmd, 0, stdout=new_sha + "\n", stderr="")
                return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")

            with mock.patch.object(kcenon_deps, "_run", side_effect=fake_dirty_run):
                with self.assertRaises(RuntimeError) as ctx:
                    kcenon_deps.build_adapters(
                        ["pool"], cache_dir, build_dir, resolved, do_fetch=False, cached=False
                    )
            self.assertIn("dirty working tree", str(ctx.exception))
            self.assertIn("simdutf", str(ctx.exception))

    def test_verify_build_stamp_valid_and_tamper_detection(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            build_dir = tmp_path / "build_net_pacs"
            (build_dir / "deps/network_system").mkdir(parents=True)
            (build_dir / "deps/simdutf/src").mkdir(parents=True)

            net_files = [
                "libsalus_rt_kcenon_net.a",
                "deps/network_system/libkcenon_network_facade.a",
                "deps/network_system/libkcenon_network_http.a",
                "deps/network_system/libkcenon_network_ws.a",
                "deps/network_system/libkcenon_network_tls.a",
                "deps/network_system/libkcenon_network.a",
                "deps/network_system/libkcenon_network_core.a",
                "deps/network_system/libkcenon_network_integration.a",
                "deps/network_system/libkcenon_network_backend_os.a",
            ]
            pacs_files = [
                "libsalus_rt_kcenon_pacs.a",
                "libsalus_pacs_dimse.a",
                "libsalus_pacs_bridge_hl7.a",
                "libpacs_encoding.a",
                "libpacs_core.a",
                "libcontainer_system.a",
                "libthread_system.a",
                "deps/simdutf/src/libsimdutf.a",
            ]
            for rel in [*net_files, *pacs_files]:
                p = build_dir / rel
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_bytes(b"!<arch>\n" + rel.encode("ascii"))

            adapters = ["network", "pacs"]
            lm_path = kcenon_deps.write_link_manifest(build_dir, sanitizers=False)
            archives_sha = kcenon_deps._collect_built_archive_digests(adapters, build_dir)
            lock_doc = kcenon_deps.load_lockfile(kcenon_deps.DEFAULT_LOCK_PATH)
            upstream_shas = {
                name: entry["commit_sha"]
                for name, entry in lock_doc["repositories"].items()
                if name in {"common_system", "container_system", "network_system", "pacs_bridge", "pacs_system", "thread_system"}
            }
            upstream_shas["simdutf"] = lock_doc["transitive_soup"]["simdutf"]["commit_sha"]
            stamp_doc = kcenon_deps.build_stamp_payload(
                sanitizers=False,
                current_digest=kcenon_deps._adapter_sources_digest(),
                upstream_shas=upstream_shas,
                adapters=adapters,
                archives_sha256=archives_sha,
                link_manifest_sha256=kcenon_deps._file_sha256(lm_path),
                fuzzer=False,
            )
            stamp_path = build_dir / ".salus_build_stamp.json"
            stamp_path.write_text(json.dumps(stamp_doc, indent=2) + "\n", encoding="utf-8")

            report = kcenon_deps.verify_build_stamp(
                build_dir,
                adapters=adapters,
                expected_sanitizers=False,
                expected_fuzzer=False,
            )
            self.assertTrue(report["ok"], report["mismatches"])
            self.assertEqual(len(report["archives"]), 17)
            self.assertTrue(all(not Path(a["path"]).is_absolute() for a in report["archives"]))

            # CLI exit code 0 when valid
            cli_ok = subprocess.run(
                [
                    sys.executable, "-IB", str(ROOT / "tools/kcenon_deps.py"),
                    "--verify-build-stamp", str(build_dir),
                    "--adapter", "network", "--adapter", "pacs",
                ],
                capture_output=True, text=True,
            )
            self.assertEqual(cli_ok.returncode, 0, cli_ok.stdout + cli_ok.stderr)
            self.assertTrue(json.loads(cli_ok.stdout)["ok"])

            # 1) Tampered archive bytes must fail
            saved = (build_dir / "libsalus_rt_kcenon_net.a").read_bytes()
            (build_dir / "libsalus_rt_kcenon_net.a").write_bytes(saved + b"tamper")
            tampered_rep = kcenon_deps.verify_build_stamp(build_dir, adapters=adapters)
            self.assertFalse(tampered_rep["ok"])
            self.assertIn("archive sha256 mismatch", "\n".join(tampered_rep["mismatches"]))
            (build_dir / "libsalus_rt_kcenon_net.a").write_bytes(saved)

            # 2) Drifted upstream SHA must fail
            drifted_stamp = dict(stamp_doc)
            drifted_upstream = dict(upstream_shas)
            drifted_upstream["pacs_system"] = "0" * 40
            drifted_stamp["upstream_sha"] = drifted_upstream
            stamp_path.write_text(json.dumps(drifted_stamp, indent=2) + "\n", encoding="utf-8")
            drift_rep = kcenon_deps.verify_build_stamp(build_dir, adapters=adapters)
            self.assertFalse(drift_rep["ok"])
            self.assertIn("upstream_sha mismatch for pacs_system", "\n".join(drift_rep["mismatches"]))

            # 3) Missing requested adapter must fail
            stamp_path.write_text(json.dumps(stamp_doc, indent=2) + "\n", encoding="utf-8")
            missing_rep = kcenon_deps.verify_build_stamp(build_dir, adapters=["network", "pacs", "pool"])
            self.assertFalse(missing_rep["ok"])
            self.assertIn("adapter missing from build stamp: pool", "\n".join(missing_rep["mismatches"]))

            # 4) Tampered link manifest must fail
            lm_saved = lm_path.read_text(encoding="utf-8")
            lm_path.write_text(lm_saved + "# tampered\n", encoding="utf-8")
            lm_rep = kcenon_deps.verify_build_stamp(build_dir, adapters=adapters)
            self.assertFalse(lm_rep["ok"])
            self.assertIn("link_manifest_sha256 mismatch", "\n".join(lm_rep["mismatches"]))
            lm_path.write_text(lm_saved, encoding="utf-8")


if __name__ == "__main__":
    unittest.main()
