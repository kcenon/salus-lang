from __future__ import annotations

import json
import pathlib
import platform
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
