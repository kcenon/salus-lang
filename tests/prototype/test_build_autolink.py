"""Tests for Unit A1 (#210): automatic stdlib and kcenon static-library linking in salus build."""
from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler/prototype/build/salus"
KCENON_BUILD_DIR = ROOT / ".salus-build/kcenon-build"
if str(ROOT / "tools") not in sys.path:
    sys.path.insert(0, str(ROOT / "tools"))

import kcenon_deps  # noqa: E402

MULTI_DOMAIN_SRC = """\
module app;

import salus.pool;
import salus.framing;
import salus.db;
import salus.dicom;

fn main() -> i32 {
    io::println(pool::backend_name());
    io::println(framing::backend_name());
    io::println(db::backend_name());
    io::println(dicom::backend_name());
    return 0;
}
"""


class BuildAutolinkTests(unittest.TestCase):
    def test_standalone_autolink_without_link_args(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            src = tmp_path / "app.sal"
            exe = tmp_path / "app"
            src.write_text(MULTI_DOMAIN_SRC, encoding="utf-8")

            cache_root = tmp_path / "cache"
            cache_env = dict(os.environ, SALUS_CACHE_DIR=str(cache_root))
            build = subprocess.run(
                [str(SALUS), "build", "-o", str(exe), str(src)],
                env=cache_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(build.returncode, 0, f"stderr:\n{build.stderr}")

            run = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, f"stderr:\n{run.stderr}")
            lines = [ln.strip() for ln in run.stdout.splitlines() if ln.strip()]
            self.assertEqual(
                lines,
                ["standalone", "standalone-framing", "standalone-sqlite3", "standalone-dicom"],
            )

            # Verify content-addressed obj-cache was populated (both shims and mod-*.o) and reused on rebuild
            cache_dir = cache_root / "obj-cache"
            cached_objs = sorted(cache_dir.glob("*.o"))
            self.assertGreaterEqual(len(cached_objs), 4, f"expected cached shim + mod .o files in {cache_dir}")
            self.assertTrue(any(p.name.startswith("mod-") for p in cached_objs), f"expected mod-*.o in {cached_objs}")
            mtimes_before = {p.name: p.stat().st_mtime_ns for p in cached_objs}

            exe2 = tmp_path / "app2"
            rebuild = subprocess.run(
                [str(SALUS), "build", "-o", str(exe2), str(src)],
                env=cache_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(rebuild.returncode, 0, f"rebuild failed:\n{rebuild.stderr}")
            mtimes_after = {p.name: p.stat().st_mtime_ns for p in sorted(cache_dir.glob("*.o"))}
            self.assertEqual(mtimes_before, mtimes_after, "cached shim objects should be reused without recompiling")
            run2 = subprocess.run([str(exe2)], capture_output=True, text=True)
            self.assertEqual(run2.returncode, 0, f"run2 stderr:\n{run2.stderr}")

    def test_salproj_runtime_backend_manifest(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            src = tmp_path / "main.sal"
            src.write_text("fn main() -> i32 { return 0; }\n", encoding="utf-8")
            proj = tmp_path / "app.salproj"
            proj.write_text(
                'entry "main.sal";\n'
                'runtime_backend "kcenon";\n'
                'kcenon_adapters "pool,container";\n',
                encoding="utf-8",
            )
            info = subprocess.run(
                [str(SALUS), "project", str(proj)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(info.returncode, 0, f"stderr:\n{info.stderr}")
            data = json.loads(info.stdout)
            self.assertEqual(data["runtimeBackend"], "kcenon")
            self.assertEqual(data["kcenonAdapters"], "pool,container")

            bad_proj = tmp_path / "bad.salproj"
            bad_proj.write_text(
                'entry "main.sal";\n'
                'runtime_backend "bogus";\n',
                encoding="utf-8",
            )
            bad = subprocess.run(
                [str(SALUS), "project", str(bad_proj)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(bad.returncode, 1)
            self.assertIn("E_PROJECT", bad.stderr)
            self.assertIn("runtime_backend", bad.stderr)

    def test_cli_backend_invalid_value(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            src = tmp_path / "main.sal"
            src.write_text("fn main() -> i32 { return 0; }\n", encoding="utf-8")
            res = subprocess.run(
                [str(SALUS), "build", "--backend=bogus", "-o", str(tmp_path / "app"), str(src)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(res.returncode, 2)
            self.assertIn("--backend expects standalone or kcenon", res.stderr)

    def test_kcenon_prefix_zero_python_build(self) -> None:
        native_build_src = (ROOT / "compiler/prototype/codegen/native_build.cpp").read_text(encoding="utf-8")
        self.assertNotIn("python3", native_build_src)
        self.assertNotIn("kcenon_deps.py", native_build_src)

        clang_bin = os.environ.get("SALUS_CC") or shutil.which("clang")
        cxx_bin = os.environ.get("SALUS_CLANGXX") or shutil.which("clang++")
        ar_bin = shutil.which("ar")
        if not clang_bin or not cxx_bin or not ar_bin:
            self.skipTest("clang, clang++, and ar are required for mock prefix archive build")

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            prefix = tmp_path / "kcenon-prefix"
            (prefix / "lib").mkdir(parents=True)

            mock_pool_c = tmp_path / "mock_pool.c"
            mock_pool_o = tmp_path / "mock_pool.o"
            mock_pool_c.write_text(
                'const char* salus_rt_pool_backend_name(void) { return "mock-kcenon::thread"; }\n',
                encoding="utf-8",
            )
            subprocess.run([clang_bin, "-std=c99", "-c", str(mock_pool_c), "-o", str(mock_pool_o)], check=True)
            subprocess.run(
                [ar_bin, "rcs", str(prefix / "libsalus_rt_kcenon_pool.a"), str(mock_pool_o)],
                check=True,
            )

            mock_thread_c = tmp_path / "mock_thread.c"
            mock_thread_o = tmp_path / "mock_thread.o"
            mock_thread_c.write_text("void salus_mock_thread_anchor(void) {}\n", encoding="utf-8")
            subprocess.run([clang_bin, "-std=c99", "-c", str(mock_thread_c), "-o", str(mock_thread_o)], check=True)
            subprocess.run(
                [ar_bin, "rcs", str(prefix / "lib" / "libthread_system.a"), str(mock_thread_o)],
                check=True,
            )

            src = tmp_path / "pool_app.sal"
            src.write_text(
                "module pool_app;\nimport salus.pool;\n\nfn main() -> i32 {\n"
                "    io::println(pool::backend_name());\n    return 0;\n}\n",
                encoding="utf-8",
            )

            # Poison PATH with failing python* shims (while preserving host linker discovery for clang++).
            poison_bin = tmp_path / "poison-bin"
            poison_bin.mkdir()
            for py_name in ("python", "python3", *(f"python3.{minor}" for minor in range(8, 16))):
                shim = poison_bin / py_name
                shim.write_text('#!/bin/sh\necho "PYTHON_MUST_NOT_RUN" >&2\nexit 99\n', encoding="utf-8")
                shim.chmod(0o755)
            cache_dir = tmp_path / "salus-cache"
            poison_env = dict(os.environ)
            poison_env["PATH"] = f"{poison_bin}{os.pathsep}{os.environ.get('PATH', '')}"
            poison_env["SALUS_CC"] = clang_bin
            poison_env["SALUS_CLANGXX"] = cxx_bin
            poison_env["SALUS_CACHE_DIR"] = str(cache_dir)
            self.assertEqual(shutil.which("python3", path=poison_env["PATH"]), str(poison_bin / "python3"))
            self.assertEqual(shutil.which("python", path=poison_env["PATH"]), str(poison_bin / "python"))

            # 1) Pure CMake prefix without manifest file, and without runnable python* in PATH.
            exe_pure = tmp_path / "app_pure"
            build_pure = subprocess.run(
                [str(SALUS), "build", "--backend=kcenon", "--kcenon-prefix", str(prefix), "-o", str(exe_pure), str(src)],
                env=poison_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(build_pure.returncode, 0, f"pure prefix stderr:\n{build_pure.stderr}")
            self.assertNotIn("PYTHON_MUST_NOT_RUN", build_pure.stderr)
            run_pure = subprocess.run([str(exe_pure)], capture_output=True, text=True)
            self.assertEqual(run_pure.returncode, 0, f"stderr:\n{run_pure.stderr}")
            self.assertEqual(run_pure.stdout.strip(), "mock-kcenon::thread")

            # 2) Manifest mode via SALUS_KCENON_PREFIX and via --kcenon-prefix=DIR.
            manifest_path = kcenon_deps.write_link_manifest(prefix, sanitizers=False)
            self.assertTrue(manifest_path.is_file())

            exe_env = tmp_path / "app_env_manifest"
            env_with_prefix = dict(poison_env, SALUS_KCENON_PREFIX=str(prefix))
            build_env = subprocess.run(
                [str(SALUS), "build", "--backend=kcenon", "-o", str(exe_env), str(src)],
                env=env_with_prefix,
                capture_output=True,
                text=True,
            )
            self.assertEqual(build_env.returncode, 0, f"env manifest stderr:\n{build_env.stderr}")
            self.assertNotIn("PYTHON_MUST_NOT_RUN", build_env.stderr)
            run_env = subprocess.run([str(exe_env)], capture_output=True, text=True)
            self.assertEqual(run_env.returncode, 0, f"stderr:\n{run_env.stderr}")
            self.assertEqual(run_env.stdout.strip(), "mock-kcenon::thread")

            exe_eq = tmp_path / "app_eq_manifest"
            report_dir = tmp_path / "pool_report"
            build_eq = subprocess.run(
                [str(SALUS), "build", "--backend=kcenon", f"--kcenon-prefix={prefix}",
                 "--report", str(report_dir), "-o", str(exe_eq), str(src)],
                env=poison_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(build_eq.returncode, 0, f"--kcenon-prefix= stderr:\n{build_eq.stderr}")
            self.assertNotIn("PYTHON_MUST_NOT_RUN", build_eq.stderr)
            run_eq = subprocess.run([str(exe_eq)], capture_output=True, text=True)
            self.assertEqual(run_eq.returncode, 0, f"stderr:\n{run_eq.stderr}")
            self.assertEqual(run_eq.stdout.strip(), "mock-kcenon::thread")

            sbom_doc = json.loads((report_dir / "sbom.cdx.json").read_text(encoding="utf-8"))
            sbom_names = {c["name"] for c in sbom_doc["components"]}
            for req_comp in ("kcenon/common_system", "kcenon/thread_system", "simdutf"):
                self.assertIn(req_comp, sbom_names)
            for absent_comp in ("kcenon/pacs_system", "kcenon/database_system", "kcenon/network_system",
                                "sqlite3", "openssl", "icu4c"):
                self.assertNotIn(absent_comp, sbom_names)

            # salus verify --binary --report with a pool-only kcenon.lock.json auto-detects pool only.
            verify_dir = tmp_path / "verify_pool_proj"
            verify_dir.mkdir()
            (verify_dir / "pool_app.sal").write_text(
                src.read_text(encoding="utf-8") + "\n#[test]\nfn test_ok() { assert(1 + 1 == 2); }\n",
                encoding="utf-8",
            )
            (verify_dir / "pool_kcenon.salproj").write_text(
                'entry "pool_app.sal";\nruntime_backend "kcenon";\n',
                encoding="utf-8",
            )
            full_lock = json.loads((ROOT / "runtime/adapters/kcenon.lock.json").read_text(encoding="utf-8"))
            pool_only_lock = {
                "schema": full_lock["schema"],
                "default_ref": full_lock["default_ref"],
                "release_ref": full_lock["release_ref"],
                "repositories": {
                    k: full_lock["repositories"][k] for k in ("common_system", "thread_system")
                },
                "transitive_soup": {
                    k: full_lock["transitive_soup"][k] for k in ("simdutf",)
                },
            }
            (verify_dir / "kcenon.lock.json").write_text(json.dumps(pool_only_lock), encoding="utf-8")
            verify_report_dir = tmp_path / "verify_pool_report"
            verify_res = subprocess.run(
                [str(SALUS), "verify", "--binary", str(exe_eq), "--report", str(verify_report_dir),
                 str(verify_dir / "pool_kcenon.salproj")],
                env=poison_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(verify_res.returncode, 0, f"verify stderr:\n{verify_res.stderr}")
            verify_sbom = json.loads((verify_report_dir / "sbom.cdx.json").read_text(encoding="utf-8"))
            verify_names = {c["name"] for c in verify_sbom["components"]}
            for req_comp in ("kcenon/common_system", "kcenon/thread_system", "simdutf"):
                self.assertIn(req_comp, verify_names)
            for absent_comp in ("kcenon/pacs_system", "kcenon/database_system", "kcenon/network_system",
                                "sqlite3", "openssl", "icu4c"):
                self.assertNotIn(absent_comp, verify_names)

            # Test-only kcenon project (no fn main()) with salus verify --report also auto-detects pool only.
            verify_test_only_dir = tmp_path / "verify_test_only_proj"
            verify_test_only_dir.mkdir()
            (verify_test_only_dir / "pool_tests.sal").write_text(
                "module pool_tests;\nimport salus.pool;\n\n"
                "#[req(\"R-POOL\")]\n"
                "export fn backend_label() -> str {\n"
                "    pool::backend_name()\n"
                "}\n\n"
                "#[verifies(\"R-POOL\")]\n"
                "#[test]\nfn test_pool_ok() {\n"
                "    assert(1 + 1 == 2);\n"
                "}\n",
                encoding="utf-8",
            )
            (verify_test_only_dir / "pool_tests.salproj").write_text(
                'entry "pool_tests.sal";\nruntime_backend "kcenon";\n',
                encoding="utf-8",
            )
            (verify_test_only_dir / "kcenon.lock.json").write_text(json.dumps(pool_only_lock), encoding="utf-8")
            test_only_report_dir = tmp_path / "verify_test_only_report"
            test_only_verify = subprocess.run(
                [str(SALUS), "verify", "--report", str(test_only_report_dir),
                 str(verify_test_only_dir / "pool_tests.salproj")],
                env=poison_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(test_only_verify.returncode, 0, f"test-only verify stderr:\n{test_only_verify.stderr}")
            test_only_sbom = json.loads((test_only_report_dir / "sbom.cdx.json").read_text(encoding="utf-8"))
            test_only_names = {c["name"] for c in test_only_sbom["components"]}
            for req_comp in ("kcenon/common_system", "kcenon/thread_system", "simdutf"):
                self.assertIn(req_comp, test_only_names)
            for absent_comp in ("kcenon/pacs_system", "kcenon/database_system", "kcenon/network_system",
                                "sqlite3", "openssl", "icu4c"):
                self.assertNotIn(absent_comp, test_only_names)

            # Unused time::now() parameter default must not trigger pool on a container-only verify report.
            verify_cont_dir = tmp_path / "verify_container_unused_default_proj"
            verify_cont_dir.mkdir()
            (verify_cont_dir / "frame_tests.sal").write_text(
                "module frame_tests;\nimport salus.framing;\n\n"
                "#[req(\"R-FRAME\")]\n"
                "export fn label() -> str { framing::backend_name() }\n\n"
                "fn pad(x: i32, t: i32 = time::now()) -> i32 { x + t }\n\n"
                "#[verifies(\"R-FRAME\")]\n"
                "#[test]\nfn test_frame_ok() {\n"
                "    assert(framing::pdu_associate_rq() == 1 && pad(1, 2) == 3);\n"
                "}\n",
                encoding="utf-8",
            )
            (verify_cont_dir / "frame_tests.salproj").write_text(
                'entry "frame_tests.sal";\nruntime_backend "kcenon";\n',
                encoding="utf-8",
            )
            container_only_lock = {
                "schema": full_lock["schema"],
                "default_ref": full_lock["default_ref"],
                "release_ref": full_lock["release_ref"],
                "repositories": {
                    k: full_lock["repositories"][k] for k in ("common_system", "container_system")
                },
            }
            (verify_cont_dir / "kcenon.lock.json").write_text(json.dumps(container_only_lock), encoding="utf-8")
            cont_report_dir = tmp_path / "verify_container_report"
            cont_verify = subprocess.run(
                [str(SALUS), "verify", "--report", str(cont_report_dir),
                 str(verify_cont_dir / "frame_tests.salproj")],
                env=poison_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(cont_verify.returncode, 0, f"container verify stderr:\n{cont_verify.stderr}")
            cont_sbom = json.loads((cont_report_dir / "sbom.cdx.json").read_text(encoding="utf-8"))
            cont_names = {c["name"] for c in cont_sbom["components"]}
            for req_comp in ("kcenon/common_system", "kcenon/container_system"):
                self.assertIn(req_comp, cont_names)
            for absent_comp in ("kcenon/thread_system", "simdutf", "kcenon/pacs_system",
                                "kcenon/database_system", "kcenon/network_system"):
                self.assertNotIn(absent_comp, cont_names)

            container_plus_pool_lock = {
                "schema": full_lock["schema"],
                "default_ref": full_lock["default_ref"],
                "release_ref": full_lock["release_ref"],
                "repositories": {
                    k: full_lock["repositories"][k]
                    for k in ("common_system", "container_system", "thread_system")
                },
                "transitive_soup": {
                    k: full_lock["transitive_soup"][k] for k in ("simdutf",)
                },
            }

            # Nested default argument: outer(1) does not pull time::now(), while outer() pulls pool.
            nested_def_base = (
                "module frame_nested_def;\nimport salus.framing;\n\n"
                "#[req(\"R-FRAME\")]\n"
                "export fn label() -> str { framing::backend_name() }\n\n"
                "fn inner(t: i32 = time::now()) -> i32 { t }\n"
                "fn outer(t: i32 = inner()) -> i32 { t }\n\n"
            )
            nested_unused_dir = tmp_path / "verify_nested_def_unused"
            nested_unused_dir.mkdir()
            (nested_unused_dir / "nested_unused.sal").write_text(
                nested_def_base
                + "#[verifies(\"R-FRAME\")]\n#[test]\nfn test_ok() {\n"
                + "    assert(framing::pdu_associate_rq() == 1 && outer(1) == 1);\n}\n",
                encoding="utf-8",
            )
            (nested_unused_dir / "proj.salproj").write_text(
                'entry "nested_unused.sal";\nruntime_backend "kcenon";\n',
                encoding="utf-8",
            )
            (nested_unused_dir / "kcenon.lock.json").write_text(json.dumps(container_only_lock), encoding="utf-8")
            nested_unused_rep = tmp_path / "rep_nested_unused"
            res_nested_unused = subprocess.run(
                [str(SALUS), "verify", "--report", str(nested_unused_rep), str(nested_unused_dir / "proj.salproj")],
                env=poison_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(res_nested_unused.returncode, 0, res_nested_unused.stderr)
            nu_names = {c["name"] for c in json.loads((nested_unused_rep / "sbom.cdx.json").read_text(encoding="utf-8"))["components"]}
            self.assertIn("kcenon/container_system", nu_names)
            self.assertNotIn("kcenon/thread_system", nu_names)

            nested_used_dir = tmp_path / "verify_nested_def_used"
            nested_used_dir.mkdir()
            (nested_used_dir / "nested_used.sal").write_text(
                nested_def_base
                + "#[verifies(\"R-FRAME\")]\n#[test]\nfn test_ok() {\n"
                + "    let t = outer();\n"
                + "    assert(framing::pdu_associate_rq() == 1 && t >= 0);\n}\n",
                encoding="utf-8",
            )
            (nested_used_dir / "proj.salproj").write_text(
                'entry "nested_used.sal";\nruntime_backend "kcenon";\n',
                encoding="utf-8",
            )
            (nested_used_dir / "kcenon.lock.json").write_text(json.dumps(container_only_lock), encoding="utf-8")
            res_nested_used_fail = subprocess.run(
                [str(SALUS), "verify", "--report", str(tmp_path / "rep_nested_used_fail"), str(nested_used_dir / "proj.salproj")],
                env=poison_env,
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(res_nested_used_fail.returncode, 0, res_nested_used_fail.stderr)
            self.assertIn("thread_system", res_nested_used_fail.stderr)

            (nested_used_dir / "kcenon.lock.json").write_text(json.dumps(container_plus_pool_lock), encoding="utf-8")
            nested_used_rep = tmp_path / "rep_nested_used_ok"
            res_nested_used_ok = subprocess.run(
                [str(SALUS), "verify", "--report", str(nested_used_rep), str(nested_used_dir / "proj.salproj")],
                env=poison_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(res_nested_used_ok.returncode, 0, res_nested_used_ok.stderr)
            nud_names = {c["name"] for c in json.loads((nested_used_rep / "sbom.cdx.json").read_text(encoding="utf-8"))["components"]}
            self.assertIn("kcenon/container_system", nud_names)
            self.assertIn("kcenon/thread_system", nud_names)

            # Instantiated generic signature: pad::<i32>(1) stays container-only; pad::<AtomicI32>(1) triggers pool.
            gen_pad_base = (
                "module frame_gen_pad;\nimport salus.framing;\n\n"
                "#[req(\"R-FRAME\")]\n"
                "export fn label() -> str { framing::backend_name() }\n\n"
                "fn pad<T>(x: i32, _t: Option<T> = None) -> i32 { x }\n\n"
            )
            gen_i32_dir = tmp_path / "verify_gen_i32"
            gen_i32_dir.mkdir()
            (gen_i32_dir / "gen_i32.sal").write_text(
                gen_pad_base
                + "#[verifies(\"R-FRAME\")]\n#[test]\nfn test_ok() {\n"
                + "    assert(framing::pdu_associate_rq() == 1 && pad::<i32>(1) == 1);\n}\n",
                encoding="utf-8",
            )
            (gen_i32_dir / "proj.salproj").write_text(
                'entry "gen_i32.sal";\nruntime_backend "kcenon";\n',
                encoding="utf-8",
            )
            (gen_i32_dir / "kcenon.lock.json").write_text(json.dumps(container_only_lock), encoding="utf-8")
            gen_i32_rep = tmp_path / "rep_gen_i32"
            res_gen_i32 = subprocess.run(
                [str(SALUS), "verify", "--report", str(gen_i32_rep), str(gen_i32_dir / "proj.salproj")],
                env=poison_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(res_gen_i32.returncode, 0, res_gen_i32.stderr)
            gi_names = {c["name"] for c in json.loads((gen_i32_rep / "sbom.cdx.json").read_text(encoding="utf-8"))["components"]}
            self.assertIn("kcenon/container_system", gi_names)
            self.assertNotIn("kcenon/thread_system", gi_names)

            gen_atomic_dir = tmp_path / "verify_gen_atomic"
            gen_atomic_dir.mkdir()
            (gen_atomic_dir / "gen_atomic.sal").write_text(
                gen_pad_base
                + "#[verifies(\"R-FRAME\")]\n#[test]\nfn test_ok() {\n"
                + "    assert(framing::pdu_associate_rq() == 1 && pad::<AtomicI32>(1) == 1);\n}\n",
                encoding="utf-8",
            )
            (gen_atomic_dir / "proj.salproj").write_text(
                'entry "gen_atomic.sal";\nruntime_backend "kcenon";\n',
                encoding="utf-8",
            )
            (gen_atomic_dir / "kcenon.lock.json").write_text(json.dumps(container_only_lock), encoding="utf-8")
            res_gen_atomic_fail = subprocess.run(
                [str(SALUS), "verify", "--report", str(tmp_path / "rep_gen_atomic_fail"), str(gen_atomic_dir / "proj.salproj")],
                env=poison_env,
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(res_gen_atomic_fail.returncode, 0, res_gen_atomic_fail.stderr)
            self.assertIn("thread_system", res_gen_atomic_fail.stderr)

            (gen_atomic_dir / "kcenon.lock.json").write_text(json.dumps(container_plus_pool_lock), encoding="utf-8")
            gen_atomic_rep = tmp_path / "rep_gen_atomic_ok"
            res_gen_atomic_ok = subprocess.run(
                [str(SALUS), "verify", "--report", str(gen_atomic_rep), str(gen_atomic_dir / "proj.salproj")],
                env=poison_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(res_gen_atomic_ok.returncode, 0, res_gen_atomic_ok.stderr)
            ga_names = {c["name"] for c in json.loads((gen_atomic_rep / "sbom.cdx.json").read_text(encoding="utf-8"))["components"]}
            self.assertIn("kcenon/container_system", ga_names)
            self.assertIn("kcenon/thread_system", ga_names)

            err_comma = subprocess.run(
                [str(SALUS), "build", "--backend=kcenon", "--kcenon-prefix", str(prefix),
                 "--kcenon-adapter", ",", "-o", str(tmp_path / "fail_comma"), str(src)],
                env=poison_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(err_comma.returncode, 2, err_comma.stderr)

            # 3) Explicit error handling without invoking Python.
            missing_prefix = tmp_path / "does-not-exist"
            err_missing_dir = subprocess.run(
                [str(SALUS), "build", "--backend=kcenon", "--kcenon-prefix", str(missing_prefix), "-o", str(tmp_path / "fail1"), str(src)],
                env=poison_env,
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(err_missing_dir.returncode, 0)
            self.assertNotIn("PYTHON_MUST_NOT_RUN", err_missing_dir.stderr)
            self.assertIn("--kcenon-prefix", err_missing_dir.stderr)
            self.assertIn("SALUS_KCENON_PREFIX", err_missing_dir.stderr)

            err_missing_arch = subprocess.run(
                [str(SALUS), "build", "--backend=kcenon", "--kcenon-prefix", str(prefix), "--kcenon-adapter", "container", "-o", str(tmp_path / "fail2"), str(src)],
                env=poison_env,
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(err_missing_arch.returncode, 0)
            self.assertNotIn("PYTHON_MUST_NOT_RUN", err_missing_arch.stderr)
            self.assertIn("libsalus_rt_kcenon_container.a", err_missing_arch.stderr)

            err_unknown = subprocess.run(
                [str(SALUS), "build", "--backend=kcenon", "--kcenon-prefix", str(prefix), "--kcenon-adapter", "bogus", "-o", str(tmp_path / "fail3"), str(src)],
                env=poison_env,
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(err_unknown.returncode, 0)
            self.assertNotIn("PYTHON_MUST_NOT_RUN", err_unknown.stderr)
            self.assertIn("unknown kcenon adapter", err_unknown.stderr)

            for deprecated_args in (["--kcenon-ref", "main"], ["--kcenon-release"]):
                err_dep = subprocess.run(
                    [str(SALUS), "build", "--backend=kcenon", *deprecated_args, "-o", str(tmp_path / "fail4"), str(src)],
                    env=poison_env,
                    capture_output=True,
                    text=True,
                )
                self.assertEqual(err_dep.returncode, 2)
                self.assertIn("--kcenon-prefix", err_dep.stderr)

            # M5: --kcenon-adapter without --backend kcenon or manifest kcenon fails cleanly,
            # and standalone .salproj with stray kcenon_adapters emits standalone report SBOM.
            rep_bad = tmp_path / "rep_bad"
            err_mismatch = subprocess.run(
                [str(SALUS), "build", "--kcenon-adapter", "pool", "--report", str(rep_bad),
                 "-o", str(tmp_path / "fail5"), str(src)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(err_mismatch.returncode, 2, err_mismatch.stderr)
            self.assertIn("standalone", err_mismatch.stderr)

            proj_stray = tmp_path / "stray.salproj"
            proj_stray.write_text('entry "pool_app.sal";\nkcenon_adapters "pool";\n', encoding="utf-8")
            rep_stray = tmp_path / "rep_stray"
            ok_stray = subprocess.run(
                [str(SALUS), "build", "--report", str(rep_stray), "-o", str(tmp_path / "stray_bin"), str(proj_stray)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(ok_stray.returncode, 0, ok_stray.stderr)
            stray_sbom = json.loads((rep_stray / "sbom.cdx.json").read_text(encoding="utf-8"))
            self.assertFalse(any(c["name"].startswith("kcenon/") for c in stray_sbom["components"]))
            self.assertEqual(
                json.loads((rep_stray / "provenance.json").read_text(encoding="utf-8"))["runtime_backend"],
                "standalone",
            )

    def test_kcenon_autolink_cli_and_salproj_live(self) -> None:
        if os.environ.get("SALUS_TEST_KCENON_LIVE") != "1" and not KCENON_BUILD_DIR.is_dir():
            self.skipTest("kcenon live build cache not present (set SALUS_TEST_KCENON_LIVE=1 to run)")

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            poison_bin = tmp_path / "poison-bin"
            poison_bin.mkdir()
            for py_name in ("python3", "python"):
                shim = poison_bin / py_name
                shim.write_text('#!/bin/sh\necho "PYTHON_MUST_NOT_RUN" >&2\nexit 99\n', encoding="utf-8")
                shim.chmod(0o755)
            poison_env = dict(os.environ)
            poison_env["PATH"] = f"{poison_bin}{os.pathsep}{os.environ.get('PATH', '')}"

            src = tmp_path / "app.sal"
            exe_cli = tmp_path / "app_cli"
            exe_proj = tmp_path / "app_proj"
            src.write_text(MULTI_DOMAIN_SRC, encoding="utf-8")

            # 1) Direct CLI: salus build --backend=kcenon (auto-detects pool, container, database, pacs)
            build_cli = subprocess.run(
                [str(SALUS), "build", "--backend=kcenon", "-o", str(exe_cli), str(src)],
                env=poison_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(build_cli.returncode, 0, f"stderr:\n{build_cli.stderr}")
            self.assertNotIn("PYTHON_MUST_NOT_RUN", build_cli.stderr)
            run_cli = subprocess.run([str(exe_cli)], capture_output=True, text=True)
            self.assertEqual(run_cli.returncode, 0, f"stderr:\n{run_cli.stderr}")
            self.assertEqual(
                [ln.strip() for ln in run_cli.stdout.splitlines() if ln.strip()],
                ["kcenon::thread", "kcenon::container", "kcenon::database", "kcenon::pacs+pacs_bridge"],
            )

            # 2) Via .salproj manifest with runtime_backend "kcenon";
            proj = tmp_path / "gateway.salproj"
            proj.write_text(
                'entry "app.sal";\n'
                'runtime_backend "kcenon";\n',
                encoding="utf-8",
            )
            build_proj = subprocess.run(
                [str(SALUS), "build", "-o", str(exe_proj), str(proj)],
                env=poison_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(build_proj.returncode, 0, f"stderr:\n{build_proj.stderr}")
            self.assertNotIn("PYTHON_MUST_NOT_RUN", build_proj.stderr)
            run_proj = subprocess.run([str(exe_proj)], capture_output=True, text=True)
            self.assertEqual(run_proj.returncode, 0, f"stderr:\n{run_proj.stderr}")
            self.assertEqual(
                [ln.strip() for ln in run_proj.stdout.splitlines() if ln.strip()],
                ["kcenon::thread", "kcenon::container", "kcenon::database", "kcenon::pacs+pacs_bridge"],
            )

    def test_combined_pacs_network_client_autolink_and_provenance(self) -> None:
        combined_2domain_src = """\
module pacs_net_combined;

import salus.tls;
import salus.http;
import salus.dicom;

fn main() -> i32 {
    let net_be: str = tls::backend_name();
    let pacs_be: str = dicom::backend_name();
    let ds: i32 = dicom::new_dataset();
    if ds < 1 {
        return 11;
    }
    if dicom::set_tag(ds, "00080060", "CS", "CT") != 0 {
        return 12;
    }
    let mod_val: str = dicom::get_tag(ds, "00080060");
    if dicom::free_dataset(ds) != 0 || mod_val != "CT" {
        return 13;
    }
    io::println(net_be);
    io::println(pacs_be);
    io::println(f"MOD={mod_val}");
    return 0;
}
"""
        combined_v2_src = """\
module pacs_v2_combined;

import salus.tls;
import salus.http;
import salus.pacs.v2;
import salus.pacs.client;
import salus.dicom;

fn main() -> i32 {
    let net_be: str = tls::backend_name();
    let pacs_be: str = dicom::backend_name();
    let qpath: str = match v2::build_patients_list_path(10, 0, "patient_id_asc", "", "") {
        Ok(p) => p,
        Err(_) => return 10,
    };
    let ds: i32 = dicom::new_dataset();
    if ds < 1 {
        return 11;
    }
    if dicom::set_tag(ds, "00080060", "CS", "MR") != 0 || dicom::free_dataset(ds) != 0 {
        return 12;
    }
    io::println(net_be);
    io::println(pacs_be);
    io::println(qpath);
    return 0;
}
"""
        san_on = (
            os.environ.get("SALUS_TEST_SANITIZERS", "").strip() == "1"
            or os.environ.get("SALUS_ENABLE_SANITIZERS", "").strip() == "1"
        )
        san_rt_lib = SALUS.parent / "libsalus_rt_sanitized.a"
        use_san_rt = san_on and san_rt_lib.is_file()
        prefix_env = os.environ.get("SALUS_KCENON_PREFIX", "").strip()
        prefix_dir = (
            Path(prefix_env)
            if prefix_env
            else (ROOT / (".salus-build/kcenon-build-asan" if san_on else ".salus-build/kcenon-build"))
        )

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            src_2d = tmp_path / "combined_2d.sal"
            src_v2 = tmp_path / "combined_v2.sal"
            src_2d.write_text(combined_2domain_src, encoding="utf-8")
            src_v2.write_text(combined_v2_src, encoding="utf-8")

            # 1) Standalone combined build + run + V49 AST/MIR native-FFI rejection separation.
            exe_std = tmp_path / "combined_std"
            bld_std = subprocess.run(
                [str(SALUS), "build", *(["--sanitize-native"] if use_san_rt else []), "-o", str(exe_std), str(src_v2)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(bld_std.returncode, 0, f"standalone combined build failed:\n{bld_std.stderr}")
            run_env = dict(os.environ)
            if use_san_rt:
                run_env["ASAN_OPTIONS"] = "detect_leaks=0:detect_container_overflow=0:halt_on_error=1"
                run_env["UBSAN_OPTIONS"] = "print_stacktrace=1:halt_on_error=1"
            run_std = subprocess.run([str(exe_std)], env=run_env, capture_output=True, text=True, timeout=30)
            self.assertEqual(run_std.returncode, 0, f"standalone combined run failed:\n{run_std.stderr}")
            self.assertEqual(
                [ln.strip() for ln in run_std.stdout.splitlines() if ln.strip()],
                ["standalone-openssl", "standalone-dicom", "/api/v2/patients?limit=10&offset=0&sort_by=patient_id_asc"],
            )

            for engine in ("ast", "mir"):
                with self.subTest(expected_ffi_reject_engine=engine):
                    rej = subprocess.run(
                        [str(SALUS), "run", "--engine", engine, str(src_v2)],
                        capture_output=True, text=True, timeout=30,
                    )
                    self.assertNotEqual(rej.returncode, 0, f"{engine} unexpectedly executed native FFI combined client")
                    self.assertRegex(rej.stderr, r"E_EXTERN|E_FFI|E_EXEC|FFI|extern|not supported|unsupported")

            # 2) Explicit single-adapter missing-artifact failure checks (network-only & pacs-only prefixes).
            def _make_single_prefix(tag: str, files: list[str]) -> Path:
                pdir = tmp_path / f"prefix_{tag}"
                pdir.mkdir(parents=True)
                for rel in files:
                    f = pdir / rel
                    f.parent.mkdir(parents=True, exist_ok=True)
                    f.write_bytes(b"!<arch>\n")
                kcenon_deps.write_link_manifest(pdir, sanitizers=False)
                return pdir

            net_only = _make_single_prefix(
                "net_only",
                [
                    kcenon_deps.ADAPTER_SPECS["network"]["adapter_archive"],
                    *kcenon_deps.ADAPTER_SPECS["network"]["dep_archives"],
                ],
            )
            pacs_only = _make_single_prefix(
                "pacs_only",
                [
                    kcenon_deps.ADAPTER_SPECS["pacs"]["adapter_archive"],
                    *kcenon_deps.ADAPTER_SPECS["pacs"]["dep_archives"],
                    "libsimdutf.a",
                ],
            )
            for tag, pdir, exp_missing in (
                ("network-only", net_only, "libsalus_rt_kcenon_pacs.a"),
                ("pacs-only", pacs_only, "libsalus_rt_kcenon_net.a"),
            ):
                with self.subTest(single_adapter_prefix=tag):
                    fail_bld = subprocess.run(
                        [str(SALUS), "build", "--backend=kcenon", "--kcenon-prefix", str(pdir), "-o", str(tmp_path / f"fail_{tag}"), str(src_2d)],
                        capture_output=True, text=True, timeout=30,
                    )
                    self.assertNotEqual(fail_bld.returncode, 0, f"{tag} unexpectedly built combined client")
                    self.assertIn(exp_missing, fail_bld.stderr)

            # 3) Live combined network+pacs stamp provenance + explicit/CLI/.salproj builds (zero skips when live).
            has_live_both = (
                (prefix_dir / "libsalus_rt_kcenon_net.a").is_file()
                and (prefix_dir / "libsalus_rt_kcenon_pacs.a").is_file()
            )
            if os.environ.get("SALUS_TEST_KCENON_LIVE") != "1" and not has_live_both:
                return
            self.assertTrue(has_live_both, f"SALUS_TEST_KCENON_LIVE=1 requires built network+pacs archives under {prefix_dir}")

            stamp_report = kcenon_deps.verify_build_stamp(
                prefix_dir, adapters=["network", "pacs"], expected_sanitizers=san_on
            )
            self.assertTrue(stamp_report["ok"], f"provenance check failed: {stamp_report['mismatches']}")
            self.assertEqual(len(stamp_report["archives"]), 17)

            poison_bin = tmp_path / "poison-bin"
            poison_bin.mkdir()
            for py_name in ("python3", "python"):
                shim = poison_bin / py_name
                shim.write_text('#!/bin/sh\necho "PYTHON_MUST_NOT_RUN" >&2\nexit 99\n', encoding="utf-8")
                shim.chmod(0o755)
            poison_env = dict(os.environ)
            poison_env["PATH"] = f"{poison_bin}{os.pathsep}{os.environ.get('PATH', '')}"
            poison_env["SALUS_KCENON_PREFIX"] = str(prefix_dir)

            _, explicit_args = kcenon_deps._collect_link_args(["network", "pacs"], prefix_dir)
            if use_san_rt:
                explicit_args.append("-fsanitize=address,undefined")

            exe_exp = tmp_path / "combined_explicit"
            cmd_exp = [str(SALUS), "build", *(["--sanitize-native"] if use_san_rt else [])]
            for flag in explicit_args:
                cmd_exp.extend(["--link-arg", flag])
            cmd_exp.extend(["-o", str(exe_exp), str(src_v2)])
            bld_exp = subprocess.run(cmd_exp, capture_output=True, text=True, timeout=60)
            self.assertEqual(bld_exp.returncode, 0, f"explicit link build failed:\n{bld_exp.stderr}")
            run_exp = subprocess.run([str(exe_exp)], env=run_env, capture_output=True, text=True, timeout=30)
            self.assertEqual(run_exp.returncode, 0, run_exp.stderr)
            self.assertEqual(
                [ln.strip() for ln in run_exp.stdout.splitlines() if ln.strip()],
                ["kcenon::network", "kcenon::pacs+pacs_bridge", "/api/v2/patients?limit=10&offset=0&sort_by=patient_id_asc"],
            )

            # CLI autolink: auto-detected 2-domain (no --kcenon-adapter) + explicit network,pacs on v2 client
            exe_cli_2d = tmp_path / "combined_cli_2d"
            bld_cli_2d = subprocess.run(
                [str(SALUS), "build", *(["--sanitize-native"] if use_san_rt else []), "--backend=kcenon", "--kcenon-prefix", str(prefix_dir), "-o", str(exe_cli_2d), str(src_2d)],
                env=poison_env, capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(bld_cli_2d.returncode, 0, f"CLI autolink 2d failed:\n{bld_cli_2d.stderr}")
            self.assertNotIn("PYTHON_MUST_NOT_RUN", bld_cli_2d.stderr)
            run_cli_2d = subprocess.run([str(exe_cli_2d)], env=run_env, capture_output=True, text=True, timeout=30)
            self.assertEqual(run_cli_2d.returncode, 0, run_cli_2d.stderr)
            self.assertEqual(
                [ln.strip() for ln in run_cli_2d.stdout.splitlines() if ln.strip()],
                ["kcenon::network", "kcenon::pacs+pacs_bridge", "MOD=CT"],
            )

            exe_cli_v2 = tmp_path / "combined_cli_v2"
            bld_cli_v2 = subprocess.run(
                [
                    str(SALUS), "build", *(["--sanitize-native"] if use_san_rt else []),
                    "--backend=kcenon", "--kcenon-prefix", str(prefix_dir),
                    "--kcenon-adapter", "network", "--kcenon-adapter", "pacs",
                    "-o", str(exe_cli_v2), str(src_v2),
                ],
                env=poison_env, capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(bld_cli_v2.returncode, 0, f"CLI autolink v2 failed:\n{bld_cli_v2.stderr}")
            self.assertNotIn("PYTHON_MUST_NOT_RUN", bld_cli_v2.stderr)
            run_cli_v2 = subprocess.run([str(exe_cli_v2)], env=run_env, capture_output=True, text=True, timeout=30)
            self.assertEqual(run_cli_v2.returncode, 0, run_cli_v2.stderr)
            self.assertEqual(
                [ln.strip() for ln in run_cli_v2.stdout.splitlines() if ln.strip()],
                ["kcenon::network", "kcenon::pacs+pacs_bridge", "/api/v2/patients?limit=10&offset=0&sort_by=patient_id_asc"],
            )

            # .salproj autolink with runtime_backend "kcenon"; kcenon_adapters "network,pacs";
            proj_v2 = tmp_path / "combined_v2.salproj"
            proj_v2.write_text(
                'entry "combined_v2.sal";\n'
                'runtime_backend "kcenon";\n'
                'kcenon_adapters "network,pacs";\n',
                encoding="utf-8",
            )
            exe_proj_v2 = tmp_path / "combined_proj_v2"
            bld_proj_v2 = subprocess.run(
                [str(SALUS), "build", *(["--sanitize-native"] if use_san_rt else []), "-o", str(exe_proj_v2), str(proj_v2)],
                env=poison_env, capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(bld_proj_v2.returncode, 0, f".salproj autolink failed:\n{bld_proj_v2.stderr}")
            self.assertNotIn("PYTHON_MUST_NOT_RUN", bld_proj_v2.stderr)
            run_proj_v2 = subprocess.run([str(exe_proj_v2)], env=run_env, capture_output=True, text=True, timeout=30)
            self.assertEqual(run_proj_v2.returncode, 0, run_proj_v2.stderr)
            self.assertEqual(
                [ln.strip() for ln in run_proj_v2.stdout.splitlines() if ln.strip()],
                ["kcenon::network", "kcenon::pacs+pacs_bridge", "/api/v2/patients?limit=10&offset=0&sort_by=patient_id_asc"],
            )

    def test_kcenon_lockfile_sbom_and_provenance_soup(self) -> None:
        lock_path = ROOT / "runtime/adapters/kcenon.lock.json"
        self.assertTrue(lock_path.is_file(), "runtime/adapters/kcenon.lock.json must exist")
        lock_doc = json.loads(lock_path.read_text(encoding="utf-8"))
        self.assertEqual(lock_doc["schema"], "salus.kcenon.lock.v1")
        repos = lock_doc["repositories"]
        for expected in (
            "common_system",
            "thread_system",
            "container_system",
            "database_system",
            "logger_system",
            "monitoring_system",
            "network_system",
            "pacs_system",
            "pacs_bridge",
        ):
            self.assertIn(expected, repos)
            sha = repos[expected]["commit_sha"]
            self.assertEqual(len(sha), 40)
            int(sha, 16)

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            src = tmp_path / "main.sal"
            src.write_text("module app;\nfn main() -> i32 { return 0; }\n", encoding="utf-8")

            # Standalone .salproj must NOT include kcenon SOUP components
            proj_std = tmp_path / "std.salproj"
            proj_std.write_text('entry "main.sal";\n', encoding="utf-8")
            sbom_std = subprocess.run(
                [str(SALUS), "sbom", "--json", str(proj_std)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(sbom_std.returncode, 0, f"stderr:\n{sbom_std.stderr}")
            std_names = [c["name"] for c in json.loads(sbom_std.stdout)["components"]]
            self.assertFalse(any(n.startswith("kcenon/") for n in std_names))

            # kcenon .salproj automatically includes all 9 pinned kcenon SOUP components
            proj_k = tmp_path / "kcenon.salproj"
            proj_k.write_text('entry "main.sal";\nruntime_backend "kcenon";\n', encoding="utf-8")
            sbom_k = subprocess.run(
                [str(SALUS), "sbom", "--json", str(proj_k)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(sbom_k.returncode, 0, f"stderr:\n{sbom_k.stderr}")
            comps = json.loads(sbom_k.stdout)["components"]
            k_comps = {c["name"]: c for c in comps if c["name"].startswith("kcenon/")}
            self.assertEqual(len(k_comps), 9)
            ts_comp = k_comps["kcenon/thread_system"]
            self.assertEqual(ts_comp["scope"], "required")
            ts_props = {p["name"]: p["value"] for p in ts_comp.get("properties", [])}
            self.assertEqual(ts_props.get("salus:component_class"), "soup")
            self.assertEqual(ts_comp["version"], repos["thread_system"]["commit_sha"])
            self.assertEqual(
                ts_comp["purl"],
                f"pkg:github/kcenon/thread_system@{repos['thread_system']['commit_sha']}",
            )
            self.assertEqual(
                {h["alg"]: h["content"] for h in ts_comp["hashes"]},
                {"SHA-256": repos["thread_system"]["tree_sha256"], "SHA-1": repos["thread_system"]["commit_sha"]},
            )

            # Provenance emits kcenon_lock_digest for kcenon .salproj
            fake_bin = tmp_path / "fake.bin"
            fake_bin.write_bytes(b"salus-test-binary")
            prov = subprocess.run(
                [str(SALUS), "provenance", "-b", str(fake_bin), "--json", str(proj_k)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(prov.returncode, 0, f"stderr:\n{prov.stderr}")
            prov_doc = json.loads(prov.stdout)
            self.assertFalse(prov_doc["reproducible"])
            self.assertEqual(prov_doc["runtime_backend"], "kcenon")
            self.assertIn(prov_doc["host_release_comparison"], ("mismatch", "unavailable"))
            self.assertNotEqual(prov_doc["host_release_comparison"], "unsupported-backend")
            self.assertIn("kcenon_lock_digest", prov_doc)
            self.assertEqual(len(prov_doc["kcenon_lock_digest"]), 64)

            # Invalid lockfile is rejected
            bad_lock = tmp_path / "bad.lock.json"
            bad_lock.write_text(
                json.dumps(
                    {
                        "schema": "salus.kcenon.lock.v1",
                        "repositories": {"common_system": {"repo": "x", "ref": "develop", "commit_sha": "not-hex"}},
                    }
                ),
                encoding="utf-8",
            )
            bad_sbom = subprocess.run(
                [str(SALUS), "sbom", "--json", "--kcenon-lock", str(bad_lock), str(src)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(bad_sbom.returncode, 1)
            self.assertIn("invalid commit_sha", bad_sbom.stderr)

            # tools/kcenon_deps.py --verify-lock fails when cache dir is empty
            verify_missing = subprocess.run(
                [
                    sys.executable,
                    "-B",
                    str(ROOT / "tools/kcenon_deps.py"),
                    "--verify-lock",
                    str(lock_path),
                    "--cache-dir",
                    str(tmp_path / "empty_cache"),
                ],
                capture_output=True,
                text=True,
            )
            self.assertEqual(verify_missing.returncode, 1)
            self.assertFalse(json.loads(verify_missing.stdout)["ok"])

    def test_new_project_service_and_gateway_templates_outside_repo_cwd(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)

            # 1) Scaffold service template and build from outside repo root (cwd=tmp_path)
            svc_dir = tmp_path / "my-svc"
            created = subprocess.run(
                [str(SALUS), "new", "--template", "service", str(svc_dir)],
                cwd=str(tmp_path),
                capture_output=True,
                text=True,
            )
            self.assertEqual(created.returncode, 0, f"stderr:\n{created.stderr}")
            svc_proj = svc_dir / "my_svc.salproj"
            svc_exe = svc_dir / "app"
            built = subprocess.run(
                [str(SALUS), "build", "-o", str(svc_exe), str(svc_proj)],
                cwd=str(tmp_path),
                capture_output=True,
                text=True,
            )
            self.assertEqual(built.returncode, 0, f"stderr:\n{built.stderr}")
            ran = subprocess.run([str(svc_exe)], cwd=str(tmp_path), capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, f"stderr:\n{ran.stderr}")
            self.assertEqual(
                [ln.strip() for ln in ran.stdout.splitlines() if ln.strip()],
                ["standalone", "standalone-framing", "standalone-sqlite3"],
            )

            # 2) Scaffold gateway template with --backend kcenon and verify SBOM + optional live build
            gw_dir = tmp_path / "clinic-gw"
            created_gw = subprocess.run(
                [str(SALUS), "new", "--template=gateway", "--backend=kcenon", str(gw_dir)],
                cwd=str(tmp_path),
                capture_output=True,
                text=True,
            )
            self.assertEqual(created_gw.returncode, 0, f"stderr:\n{created_gw.stderr}")
            gw_proj = gw_dir / "clinic_gw.salproj"
            self.assertIn('runtime_backend "kcenon";', gw_proj.read_text(encoding="utf-8"))

            sbom = subprocess.run(
                [str(SALUS), "sbom", "--json", str(gw_proj)],
                cwd=str(tmp_path),
                capture_output=True,
                text=True,
            )
            self.assertEqual(sbom.returncode, 0, f"stderr:\n{sbom.stderr}")
            soup_names = [c["name"] for c in json.loads(sbom.stdout)["components"] if c["name"].startswith("kcenon/")]
            self.assertEqual(len(soup_names), 9)

            if os.environ.get("SALUS_TEST_KCENON_LIVE") == "1" or KCENON_BUILD_DIR.is_dir():
                gw_exe = gw_dir / "gw_app"
                built_gw = subprocess.run(
                    [str(SALUS), "build", "-o", str(gw_exe), str(gw_proj)],
                    cwd=str(tmp_path),
                    capture_output=True,
                    text=True,
                )
                self.assertEqual(built_gw.returncode, 0, f"stderr:\n{built_gw.stderr}")
                ran_gw = subprocess.run([str(gw_exe)], cwd=str(tmp_path), capture_output=True, text=True)
                self.assertEqual(ran_gw.returncode, 0, f"stderr:\n{ran_gw.stderr}")
                self.assertEqual(
                    [ln.strip() for ln in ran_gw.stdout.splitlines() if ln.strip()],
                    ["kcenon::thread", "kcenon::pacs+pacs_bridge"],
                )


    def test_dwarf_debug_metadata_and_native_line_table(self) -> None:
        import shutil

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            helper = tmp_path / "helper.sal"
            helper.write_text(
                "module helper;\n\nexport fn add_one(x: i32) -> i32 {\n    let y: i32 = x + 1;\n    io::println(y);\n    return y;\n}\n",
                encoding="utf-8",
            )
            main_src = tmp_path / "main.sal"
            main_src.write_text(
                "module main_mod;\nimport helper;\n\nfn main() -> i32 {\n    let v: i32 = helper::add_one(41);\n    io::println(v);\n    return 0;\n}\n",
                encoding="utf-8",
            )
            ir = subprocess.run(
                [str(SALUS), "emit-llvm", str(main_src)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(ir.returncode, 0, f"emit-llvm failed:\n{ir.stderr}")
            self.assertIn("!llvm.dbg.cu", ir.stdout)
            self.assertIn('producer: "salus"', ir.stdout)
            self.assertIn("emissionKind: LineTablesOnly", ir.stdout)
            self.assertIn('filename: "main.sal"', ir.stdout)
            self.assertIn('filename: "helper.sal"', ir.stdout)
            self.assertIn('name: "main"', ir.stdout)
            self.assertIn('name: "add_one"', ir.stdout)
            self.assertIn("!DILocation(", ir.stdout)
            self.assertIn(", !dbg !", ir.stdout)

            exe = tmp_path / "app"
            cache_root = tmp_path / "cache"
            built = subprocess.run(
                [str(SALUS), "build", "-o", str(exe), str(main_src)],
                env=dict(os.environ, SALUS_CACHE_DIR=str(cache_root)),
                capture_output=True,
                text=True,
            )
            self.assertEqual(built.returncode, 0, f"build failed:\n{built.stderr}")
            ran = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, f"run failed:\n{ran.stderr}")
            self.assertEqual(ran.stdout.strip(), "42\n42")

            dwarfdump = shutil.which("llvm-dwarfdump") or shutil.which("dwarfdump")
            if dwarfdump:
                mod_objs = list((cache_root / "obj-cache").glob("mod-*.o"))
                self.assertEqual(len(mod_objs), 1)
                dump = subprocess.run([dwarfdump, "--debug-line", str(mod_objs[0])], capture_output=True, text=True)
                self.assertEqual(dump.returncode, 0, f"dwarfdump failed:\n{dump.stderr}")
                self.assertIn("main.sal", dump.stdout)
                self.assertIn("helper.sal", dump.stdout)

    def test_openssl_root_dir_link_args_resolution(self) -> None:
        from unittest import mock

        with tempfile.TemporaryDirectory() as tmp:
            ossl = Path(tmp) / "openssl35"
            lib_dir = ossl / "lib"
            lib_dir.mkdir(parents=True)
            (lib_dir / "libssl.a").write_bytes(b"")
            with mock.patch.dict(os.environ, {"OPENSSL_ROOT_DIR": str(ossl)}):
                self.assertEqual(kcenon_deps._openssl_lib_dir(), str(lib_dir))
                args = kcenon_deps._adapter_system_link_args(kcenon_deps.ADAPTER_SPECS["network"])
                self.assertEqual(args[0], f"-L{lib_dir}")
                self.assertIn("-lssl", args)
                self.assertIn("-lcrypto", args)

    def test_s3_build_default_output_path(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            src = tmp_path / "hello_app.sal"
            src.write_text('module hello_app;\nfn main() {\n    io::println("hello default build");\n}\n', encoding="utf-8")

            built = subprocess.run(
                [str(SALUS), "build", str(src)],
                cwd=tmp_path,
                capture_output=True,
                text=True,
            )
            self.assertEqual(built.returncode, 0, f"default build failed:\n{built.stderr}")
            default_bin = tmp_path / "hello_app"
            self.assertTrue(default_bin.is_file(), f"expected {default_bin} to exist")
            ran = subprocess.run([str(default_bin)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stderr)
            self.assertEqual(ran.stdout.strip(), "hello default build")

            proj = tmp_path / "my_tool.salproj"
            proj.write_text('entry "hello_app.sal";\n', encoding="utf-8")
            built_proj = subprocess.run(
                [str(SALUS), "build", str(proj)],
                cwd=tmp_path,
                capture_output=True,
                text=True,
            )
            self.assertEqual(built_proj.returncode, 0, f"project default build failed:\n{built_proj.stderr}")
            proj_bin = tmp_path / "my_tool"
            self.assertTrue(proj_bin.is_file(), f"expected {proj_bin} to exist")
            ran_proj = subprocess.run([str(proj_bin)], capture_output=True, text=True)
            self.assertEqual(ran_proj.returncode, 0, ran_proj.stderr)
            self.assertEqual(ran_proj.stdout.strip(), "hello default build")

    def test_s3_run_engine_native_args_exit_and_cache(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            args_src = tmp_path / "cli_args.sal"
            args_src.write_text(
                'module cli_args;\n'
                'import salus.env;\n'
                'import salus.framing;\n'
                'fn main() {\n'
                '    let n: i32 = env::arg_count();\n'
                '    io::println(n);\n'
                '    if (n >= 2) {\n'
                '        io::println(env::arg(0));\n'
                '        io::println(env::arg(1));\n'
                '    }\n'
                '    io::println(framing::backend_name());\n'
                '}\n',
                encoding="utf-8",
            )
            cache_root = tmp_path / "user-cache"
            cache_env = dict(os.environ, SALUS_CACHE_DIR=str(cache_root))
            run1 = subprocess.run(
                [str(SALUS), "run", "--engine", "native", str(args_src), "--", "alpha", "beta"],
                cwd=tmp_path,
                env=cache_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(run1.returncode, 0, f"native run1 failed:\n{run1.stderr}")
            self.assertEqual(run1.stdout.splitlines()[:3], ["2", "alpha", "beta"])
            self.assertTrue(len(run1.stdout.splitlines()) == 4 and len(run1.stdout.splitlines()[3]) > 0)

            # Default cache must NOT be placed in untrusted CWD .salus-build/obj-cache.
            self.assertFalse((tmp_path / ".salus-build" / "obj-cache").exists())

            cache_dir = cache_root / "obj-cache"
            self.assertEqual(cache_dir.stat().st_mode & 0o777, 0o700, "obj-cache dir must be 0700")
            mod_objs = list(cache_dir.glob("mod-*.o"))
            shim_objs = list(cache_dir.glob("framing_shim-*.o"))
            self.assertEqual(len(mod_objs), 1, f"expected 1 cached mod obj, got {mod_objs}")
            self.assertEqual(len(shim_objs), 1, f"expected 1 cached shim obj, got {shim_objs}")
            mod_mtime = mod_objs[0].stat().st_mtime_ns
            shim_mtime = shim_objs[0].stat().st_mtime_ns

            run2 = subprocess.run(
                [str(SALUS), "run", "--engine", "native", str(args_src), "--", "gamma", "delta"],
                cwd=tmp_path,
                env=cache_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(run2.returncode, 0, f"native run2 failed:\n{run2.stderr}")
            self.assertEqual(run2.stdout.splitlines()[:3], ["2", "gamma", "delta"])
            self.assertEqual(mod_objs[0].stat().st_mtime_ns, mod_mtime, "mod obj cache was not reused")
            self.assertEqual(shim_objs[0].stat().st_mtime_ns, shim_mtime, "shim obj cache was not reused")

            # Building with --release must produce a distinct hardened shim object key.
            rel_bin = tmp_path / "args_rel"
            rel_build = subprocess.run(
                [str(SALUS), "build", "--release", "-o", str(rel_bin), str(args_src)],
                cwd=tmp_path,
                env=cache_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(rel_build.returncode, 0, f"release build failed:\n{rel_build.stderr}")
            shim_objs_after_rel = list(cache_dir.glob("*-*.o"))
            shim_only = [p for p in shim_objs_after_rel if not p.name.startswith("mod-")]
            self.assertEqual(len(shim_only), 2, f"expected distinct debug and release shim objs, got {shim_only}")
            rel_run = subprocess.run([str(rel_bin), "one", "two"], cwd=tmp_path, capture_output=True, text=True)
            self.assertEqual(rel_run.returncode, 0, f"release binary failed:\n{rel_run.stderr}")
            self.assertEqual(rel_run.stdout.splitlines()[:3], ["2", "one", "two"])

            # World-writable cache dir must be ignored (fail-closed) rather than trusted.
            poison_root = tmp_path / "poison-cache"
            poison_dir = poison_root / "obj-cache"
            poison_dir.mkdir(parents=True)
            poison_dir.chmod(0o777)
            for src_obj in (mod_objs[0], shim_objs[0]):
                (poison_dir / src_obj.name).write_bytes(b"NOT_AN_OBJECT_FILE")
            run_poison = subprocess.run(
                [str(SALUS), "run", "--engine", "native", str(args_src), "--", "safe", "run"],
                cwd=tmp_path,
                env=dict(os.environ, SALUS_CACHE_DIR=str(poison_root)),
                capture_output=True,
                text=True,
            )
            self.assertEqual(run_poison.returncode, 0, f"untrusted cache dir should fail closed:\n{run_poison.stderr}")
            self.assertEqual(run_poison.stdout.splitlines()[:3], ["2", "safe", "run"])

            fail_src = tmp_path / "fail_exit.sal"
            fail_src.write_text('module fail_exit;\nfn main() -> Result<i32, str> {\n    Err("boom")\n}\n', encoding="utf-8")
            run_fail = subprocess.run(
                [str(SALUS), "run", "--engine", "native", str(fail_src)],
                cwd=tmp_path,
                capture_output=True,
                text=True,
            )
            self.assertEqual(run_fail.returncode, 1, f"expected exit 1, got {run_fail.returncode}: {run_fail.stderr}")

            in_file = tmp_path / "in.txt"
            in_file.write_text("from-file\n", encoding="utf-8")
            reader_src = tmp_path / "reader.sal"
            reader_src.write_text('module reader;\nfn main() {\n    io::println(io::read_line());\n}\n', encoding="utf-8")
            run_in = subprocess.run(
                [str(SALUS), "run", "--engine", "native", "--input", str(in_file), str(reader_src)],
                cwd=tmp_path,
                capture_output=True,
                text=True,
            )
            self.assertEqual(run_in.returncode, 0, f"native --input failed:\n{run_in.stderr}")
            self.assertEqual(run_in.stdout.strip(), "from-file")

            # Default build output must refuse to overwrite an existing directory.
            (tmp_path / "reader").mkdir()
            dir_clash = subprocess.run(
                [str(SALUS), "build", str(reader_src)],
                cwd=tmp_path,
                capture_output=True,
                text=True,
            )
            self.assertEqual(dir_clash.returncode, 2, f"expected usage error on dir clash:\n{dir_clash.stderr}")
            self.assertIn("existing directory", dir_clash.stderr)

            # H1 regression: SIGTERM to `salus run --engine native` must terminate child (rc 143).
            if os.name == "posix":
                import signal
                import time
                wait_src = tmp_path / "wait_sig.sal"
                wait_src.write_text(
                    'module wait_sig;\nfn main() {\n    io::println("READY");\n    let _ = io::read_line();\n}\n',
                    encoding="utf-8",
                )
                proc = subprocess.Popen(
                    [str(SALUS), "run", "--engine", "native", str(wait_src)],
                    cwd=tmp_path,
                    env=cache_env,
                    stdin=subprocess.PIPE,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    text=True,
                )
                try:
                    ready_line = proc.stdout.readline().strip() if proc.stdout else ""
                    self.assertEqual(ready_line, "READY", "native child did not start")
                    proc.send_signal(signal.SIGTERM)
                    rc = proc.wait(timeout=5)
                    self.assertEqual(rc, 128 + signal.SIGTERM, f"expected 143 on SIGTERM, got {rc}")
                finally:
                    if proc.poll() is None:
                        proc.kill()
                    for stream in (proc.stdin, proc.stdout, proc.stderr):
                        if stream:
                            stream.close()


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        SALUS = Path(sys.argv.pop(1)).resolve()
    unittest.main()
