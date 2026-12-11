"""Tests for Unit A1 (#210): automatic stdlib and kcenon static-library linking in salus build."""
from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler/prototype/build/salus"
KCENON_BUILD_DIR = ROOT / ".salus-build/kcenon-build"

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

            build = subprocess.run(
                [str(SALUS), "build", "-o", str(exe), str(src)],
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

    def test_kcenon_autolink_cli_and_salproj_live(self) -> None:
        if os.environ.get("SALUS_TEST_KCENON_LIVE") != "1" and not KCENON_BUILD_DIR.is_dir():
            self.skipTest("kcenon live build cache not present (set SALUS_TEST_KCENON_LIVE=1 to run)")

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            src = tmp_path / "app.sal"
            exe_cli = tmp_path / "app_cli"
            exe_proj = tmp_path / "app_proj"
            src.write_text(MULTI_DOMAIN_SRC, encoding="utf-8")

            # 1) Direct CLI: salus build --backend=kcenon (auto-detects pool, container, database, pacs)
            build_cli = subprocess.run(
                [str(SALUS), "build", "--backend=kcenon", "-o", str(exe_cli), str(src)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(build_cli.returncode, 0, f"stderr:\n{build_cli.stderr}")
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
                capture_output=True,
                text=True,
            )
            self.assertEqual(build_proj.returncode, 0, f"stderr:\n{build_proj.stderr}")
            run_proj = subprocess.run([str(exe_proj)], capture_output=True, text=True)
            self.assertEqual(run_proj.returncode, 0, f"stderr:\n{run_proj.stderr}")
            self.assertEqual(
                [ln.strip() for ln in run_proj.stdout.splitlines() if ln.strip()],
                ["kcenon::thread", "kcenon::container", "kcenon::database", "kcenon::pacs+pacs_bridge"],
            )


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        SALUS = Path(sys.argv.pop(1)).resolve()
    unittest.main()
