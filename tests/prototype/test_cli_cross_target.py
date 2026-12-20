from __future__ import annotations

import json
import os
import pathlib
import platform
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler/prototype/build/salus"
WORKFLOW = ROOT / ".github/workflows/release-multiplatform.yml"


def host_target_triple() -> str:
    sys_name = platform.system().lower()
    machine = platform.machine().lower()
    if sys_name == "darwin":
        arch = "aarch64" if machine in ("arm64", "aarch64") else "x86_64"
        return f"{arch}-apple-darwin"
    if sys_name == "linux":
        arch = "aarch64" if machine in ("arm64", "aarch64") else "x86_64"
        return f"{arch}-unknown-linux-gnu"
    return "x86_64-unknown-linux-gnu"


class CliCrossTargetTest(unittest.TestCase):
    def _write_sample(self, tmp: pathlib.Path) -> pathlib.Path:
        src = tmp / "sample.sal"
        src.write_text("module sample;\n\nfn main() -> i32 {\n    let x: i32 = 19 + 23;\n    return x;\n}\n", encoding="utf-8")
        return src

    def test_emit_llvm_emits_explicit_target_triple(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            src = self._write_sample(pathlib.Path(d))
            for triple in ("x86_64-unknown-linux-gnu", "aarch64-unknown-linux-gnu", "aarch64-apple-darwin"):
                res = subprocess.run(
                    [str(SALUS), "emit-llvm", "--target", triple, str(src)],
                    capture_output=True,
                    text=True,
                )
                self.assertEqual(res.returncode, 0, res.stderr)
                self.assertIn(f'target triple = "{triple}"', res.stdout)

    def test_emit_llvm_rejects_invalid_target_triple(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            src = self._write_sample(pathlib.Path(d))
            res = subprocess.run(
                [str(SALUS), "emit-llvm", "--target", 'x86_64"\n;injected', str(src)],
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("invalid target triple", res.stderr)

    def test_build_with_host_target_succeeds_and_runs(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            tmp = pathlib.Path(d)
            src = self._write_sample(tmp)
            out = tmp / "sample_bin"
            triple = host_target_triple()
            res = subprocess.run(
                [str(SALUS), "build", "--release", "--target", triple, "-o", str(out), str(src)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertTrue(out.is_file())
            run = subprocess.run([str(out)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)

    def test_build_with_missing_cross_runtime_reports_actionable_error(self) -> None:
        with tempfile.TemporaryDirectory() as d:
            tmp = pathlib.Path(d)
            src = self._write_sample(tmp)
            out = tmp / "cross_bin"
            foreign = "riscv64-unknown-linux-gnu"
            res = subprocess.run(
                [str(SALUS), "build", "--target", foreign, "-o", str(out), str(src)],
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("cross-target runtime missing", res.stderr)
            self.assertIn(f"TARGET_TRIPLE={foreign}", res.stderr)

    def test_windows_targets_fail_closed_with_adr013_diagnostic(self) -> None:
        adr = ROOT / "docs/adr/adr-013-posix-v1-platform-policy.md"
        self.assertTrue(adr.is_file())
        for cmake_rel in ("compiler/prototype/CMakeLists.txt", "runtime/adapters/CMakeLists.txt"):
            cmake_text = (ROOT / cmake_rel).read_text(encoding="utf-8")
            self.assertIn("if(WIN32)", cmake_text, cmake_rel)
            self.assertIn("FATAL_ERROR", cmake_text, cmake_rel)

        with tempfile.TemporaryDirectory() as d:
            tmp = pathlib.Path(d)
            src = self._write_sample(tmp)
            out = tmp / "win_bin"
            for win_triple in (
                "x86_64-pc-windows-msvc",
                "x86_64-w64-mingw32",
                "aarch64-pc-windows-msvc",
            ):
                emit_res = subprocess.run(
                    [str(SALUS), "emit-llvm", "--target", win_triple, str(src)],
                    capture_output=True,
                    text=True,
                )
                self.assertNotEqual(emit_res.returncode, 0)
                self.assertIn("POSIX-only", emit_res.stderr)
                self.assertIn("ADR-013", emit_res.stderr)

                build_res = subprocess.run(
                    [str(SALUS), "build", "--target", win_triple, "-o", str(out), str(src)],
                    capture_output=True,
                    text=True,
                )
                self.assertNotEqual(build_res.returncode, 0)
                self.assertIn("POSIX-only", build_res.stderr)
                self.assertIn("ADR-013", build_res.stderr)

    def test_installed_layouts_resolve_stdlib_strings_and_native_runtime(self) -> None:
        libsalus_rt = SALUS.parent / "libsalus_rt.a"
        self.assertTrue(SALUS.is_file(), SALUS)
        self.assertTrue(libsalus_rt.is_file(), libsalus_rt)
        installer_src = ROOT / "tools" / "install-release.sh"
        self.assertTrue(installer_src.is_file(), installer_src)

        pure_src = (
            "module mir_probe;\n"
            "import salus.strings;\n"
            "import salus.json;\n"
            "export fn main() -> i32 {\n"
            '    let s: str = strings::to_upper(json::try_get_str("{\\"k\\":\\"ok\\"}", "k") ?? "");\n'
            '    if s != "OK" { return 1; }\n'
            "    io::println(s);\n"
            "    return 0;\n"
            "}\n"
        )
        sample_src = (
            "module install_probe;\n"
            "import salus.strings;\n"
            "import salus.json;\n"
            "import salus.db;\n"
            "export fn main() -> i32 {\n"
            '    let s: str = strings::to_upper(json::try_get_str("{\\"k\\":\\"ok\\"}", "k") ?? "");\n'
            '    if s != "OK" || db::backend_name() == "" { return 1; }\n'
            "    io::println(s);\n"
            "    return 0;\n"
            "}\n"
        )

        with tempfile.TemporaryDirectory() as d:
            tmp = pathlib.Path(d)
            clean_home = tmp / "clean_home"
            clean_home.mkdir()
            cache_dir = tmp / "salus_cache"
            base_env = {
                k: v for k, v in os.environ.items()
                if k not in ("SALUS_STDLIB_DIR", "SALUS_HOME", "XDG_DATA_HOME", "SALUS_CACHE_DIR")
            }
            base_env["HOME"] = str(clean_home)
            base_env["SALUS_CACHE_DIR"] = str(cache_dir)

            # Stage a self-contained release archive outside the repo.
            archive = tmp / "release_archive"
            (archive / "bin").mkdir(parents=True)
            (archive / "share" / "salus" / "stdlib").mkdir(parents=True)
            (archive / "share" / "salus" / "runtime").mkdir(parents=True)
            shutil.copy2(SALUS, archive / "bin" / "salus")
            shutil.copy2(libsalus_rt, archive / "bin" / "libsalus_rt.a")
            shutil.copytree(ROOT / "stdlib" / "salus", archive / "share" / "salus" / "stdlib" / "salus")
            shutil.copytree(ROOT / "runtime" / "abi", archive / "share" / "salus" / "runtime" / "abi")
            shutil.copy2(ROOT / "VERSION", archive / "VERSION")
            shutil.copy2(installer_src, archive / "install.sh")
            (archive / "install.sh").chmod(0o755)

            # (a) install.sh --prefix layout: delete source archive afterwards to prove self-containment.
            prefix = tmp / "prefix"
            inst = subprocess.run(
                ["sh", str(archive / "install.sh"), "--prefix", str(prefix)],
                env=base_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(inst.returncode, 0, inst.stdout + inst.stderr)
            shutil.rmtree(archive)

            installed_salus = prefix / "bin" / "salus"
            self.assertTrue((prefix / "lib" / "salus" / "libsalus_rt.a").is_file())
            self.assertTrue((prefix / "share" / "salus" / "stdlib" / "salus" / "strings.sal").is_file())

            work = tmp / "work"
            work.mkdir()
            new_res = subprocess.run(
                [str(installed_salus), "new", "--template", "service", str(work / "svc_app")],
                cwd=work,
                env=base_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(new_res.returncode, 0, new_res.stdout + new_res.stderr)
            (work / "svc_app" / "main.sal").write_text(sample_src, encoding="utf-8")
            svc_proj = work / "svc_app" / "svc_app.salproj"

            chk = subprocess.run([str(installed_salus), "check", str(svc_proj)], cwd=work, env=base_env, capture_output=True, text=True)
            self.assertEqual(chk.returncode, 0, chk.stderr)
            mir_sal = work / "mir_probe.sal"
            mir_sal.write_text(pure_src, encoding="utf-8")
            mir = subprocess.run([str(installed_salus), "run", "--engine", "mir", str(mir_sal)], cwd=work, env=base_env, capture_output=True, text=True)
            self.assertEqual(mir.returncode, 0, mir.stderr)
            self.assertEqual(mir.stdout.strip(), "OK")
            svc_bin = work / "svc_bin"
            bld = subprocess.run(
                [str(installed_salus), "build", "--release", "-o", str(svc_bin), str(svc_proj)],
                cwd=work,
                env=base_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(bld.returncode, 0, bld.stderr)
            run_svc = subprocess.run([str(svc_bin)], capture_output=True, text=True)
            self.assertEqual(run_svc.returncode, 0, run_svc.stderr)
            self.assertEqual(run_svc.stdout.strip(), "OK")

            # Keep a clean probe.sal for the remaining layout checks.
            probe_sal = work / "probe.sal"
            probe_sal.write_text(sample_src, encoding="utf-8")

            # (b) FHS layout with symlinked share/salus and lib/libsalus_rt.a.
            fhs = tmp / "fhs"
            (fhs / "bin").mkdir(parents=True)
            (fhs / "lib").mkdir(parents=True)
            (fhs / "share").mkdir(parents=True)
            shutil.copy2(installed_salus, fhs / "bin" / "salus")
            shutil.copy2(prefix / "lib" / "salus" / "libsalus_rt.a", fhs / "lib" / "libsalus_rt.a")
            (fhs / "share" / "salus").symlink_to(prefix / "share" / "salus")
            fhs_bin = work / "fhs_bin"
            r_fhs = subprocess.run(
                [str(fhs / "bin" / "salus"), "build", "-o", str(fhs_bin), str(probe_sal)],
                cwd=work,
                env=base_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(r_fhs.returncode, 0, r_fhs.stderr)
            self.assertEqual(subprocess.run([str(fhs_bin)], capture_output=True, text=True).stdout.strip(), "OK")

            # (c) Symlinked file inside share/salus/stdlib/salus/ must still be rejected.
            sym_target = work / "sym_probe.sal"
            sym_target.write_text("module salus.__sym_probe;\nexport fn ok() -> i32 { return 7; }\n", encoding="utf-8")
            (fhs / "share" / "salus" / "stdlib" / "salus" / "__sym_probe.sal").symlink_to(sym_target)
            sym_caller = work / "sym_caller.sal"
            sym_caller.write_text("module sym_caller;\nimport salus.__sym_probe;\nfn main() -> i32 { return 0; }\n", encoding="utf-8")
            r_sym = subprocess.run(
                [str(fhs / "bin" / "salus"), "check", str(sym_caller)],
                cwd=work,
                env=base_env,
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(r_sym.returncode, 0)
            self.assertIn("E_MODULE_NOT_FOUND", r_sym.stderr)

            # (d) Isolated binary resolved via SALUS_STDLIB_DIR variants and SALUS_HOME.
            isolated = tmp / "isolated"
            (isolated / "bin").mkdir(parents=True)
            shutil.copy2(installed_salus, isolated / "bin" / "salus")
            shutil.copy2(prefix / "lib" / "salus" / "libsalus_rt.a", isolated / "bin" / "libsalus_rt.a")
            for idx, (env_var, val) in enumerate((
                ("SALUS_STDLIB_DIR", str(prefix)),
                ("SALUS_STDLIB_DIR", str(prefix / "share" / "salus" / "stdlib")),
                ("SALUS_STDLIB_DIR", str(prefix / "share" / "salus" / "stdlib" / "salus")),
                ("SALUS_HOME", str(prefix)),
            )):
                env_d = dict(base_env)
                env_d[env_var] = val
                out_d = work / f"env_bin_{idx}"
                r_d = subprocess.run(
                    [str(isolated / "bin" / "salus"), "build", "-o", str(out_d), str(probe_sal)],
                    cwd=work,
                    env=env_d,
                    capture_output=True,
                    text=True,
                )
                self.assertEqual(r_d.returncode, 0, f"{env_var}={val}: {r_d.stderr}")
                self.assertEqual(subprocess.run([str(out_d)], capture_output=True, text=True).stdout.strip(), "OK")

            # (e) Invoked-symlink fallback: symprefix/bin/salus -> isolated/bin/salus.
            symprefix = tmp / "symprefix"
            (symprefix / "bin").mkdir(parents=True)
            (symprefix / "lib" / "salus").mkdir(parents=True)
            (symprefix / "share").mkdir(parents=True)
            (symprefix / "bin" / "salus").symlink_to(isolated / "bin" / "salus")
            shutil.copy2(prefix / "lib" / "salus" / "libsalus_rt.a", symprefix / "lib" / "salus" / "libsalus_rt.a")
            shutil.copytree(prefix / "share" / "salus", symprefix / "share" / "salus", symlinks=False)
            out_e = work / "symprefix_bin"
            r_e = subprocess.run(
                [str(symprefix / "bin" / "salus"), "build", "-o", str(out_e), str(probe_sal)],
                cwd=work,
                env=base_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(r_e.returncode, 0, r_e.stderr)
            self.assertEqual(subprocess.run([str(out_e)], capture_output=True, text=True).stdout.strip(), "OK")

            # (f) Missing stdlib module emits stdlib-specific guidance rather than local-module wording.
            missing_src = work / "missing_stdlib.sal"
            missing_src.write_text(
                "module missing_stdlib;\nimport salus.__missing_stdlib_probe;\nfn main() -> i32 { return 0; }\n",
                encoding="utf-8",
            )
            r_miss = subprocess.run(
                [str(isolated / "bin" / "salus"), "build", "-o", str(work / "miss_bin"), str(missing_src)],
                cwd=work,
                env=base_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(r_miss.returncode, 1, r_miss.stderr)
            self.assertIn("E_MODULE_NOT_FOUND", r_miss.stderr)
            self.assertIn("SALUS_STDLIB_DIR", r_miss.stderr)
            self.assertIn("share/salus/stdlib", r_miss.stderr)
            self.assertNotIn("local modules are found relative to the directory of the entry source", r_miss.stderr)

            # Uninstall cleanup verification.
            uninst = subprocess.run(
                ["sh", str(installer_src), "--uninstall", "--prefix", str(prefix)],
                env=base_env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(uninst.returncode, 0, uninst.stdout + uninst.stderr)
            self.assertFalse((prefix / "bin" / "salus").exists())
            self.assertFalse((prefix / "share" / "salus").exists())

    def test_release_workflow_covers_linux_amd64_arm64_and_macos_arm64(self) -> None:
        self.assertTrue(WORKFLOW.is_file())
        text = WORKFLOW.read_text(encoding="utf-8")
        for token in (
            "ubuntu-latest",
            "ubuntu-24.04-arm",
            "macos-latest",
            "x86_64-unknown-linux-gnu",
            "aarch64-unknown-linux-gnu",
            "aarch64-apple-darwin",
            "linux-x64",
            "linux-arm64",
            "darwin-arm64",
            "SHA256SUMS",
            "salus build --release --target",
            "Verify single authoritative VERSION alignment",
            "Build and verify VS Code / Antigravity extension (.vsix)",
            "SALUS_PREBUILT_BUILD_DIR",
            "SALUS_VSIX_OUT_DIR",
            "share/salus/vscode/",
            "tools/install-release.sh",
            "install.sh",
            "import salus.strings;",
            ".cyclonedx.sbom.json",
            ".provenance.json",
            ".tar.gz.sig",
            ".tar.gz.pub",
            ".vsix.sig",
            ".vsix.pub",
            "--prerelease",
            "GH_REPO: ${{ github.repository }}",
            "--verify-tag",
        ):
            self.assertIn(token, text)

        vsix_pkg = json.loads((ROOT / "editors/vscode/package.json").read_text(encoding="utf-8"))
        self.assertIn("share/", vsix_pkg.get("files", []))


if __name__ == "__main__":
    unittest.main()
