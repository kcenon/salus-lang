"""Tests for Unit E1 (#219): salus.lock package import resolution and salus pkg add/list."""
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler/prototype/build/salus"


class PkgLockImportTests(unittest.TestCase):
    def test_pkg_add_list_import_and_tamper_detection(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            vendor = tmp_path / "vendor"
            app = tmp_path / "app"
            vendor.mkdir()
            app.mkdir()

            lib_sal = vendor / "dose_math.sal"
            lib_sal.write_text(
                "module dose_math;\n"
                "export fn double_dose(x: i32) -> i32 { x * 2 }\n",
                encoding="utf-8",
            )
            helper_sal = vendor / "unit_conv.sal"
            helper_sal.write_text(
                "module unit_conv;\n"
                "export fn mg_to_ug(mg: i32) -> i32 { mg * 1000 }\n",
                encoding="utf-8",
            )

            proj = app / "app.salproj"
            proj.write_text('entry "main.sal";\n', encoding="utf-8")
            main_sal = app / "main.sal"
            main_sal.write_text(
                "module app;\n"
                "import dose_math;\n"
                "import unit_conv;\n"
                "export fn main() -> i32 {\n"
                "    let a: i32 = dose_math::double_dose(21);\n"
                "    let b: i32 = unit_conv::mg_to_ug(2);\n"
                "    if a != 42 { return 1; }\n"
                "    if b != 2000 { return 2; }\n"
                "    return 0;\n"
                "}\n",
                encoding="utf-8",
            )

            # 1) Add first package via salus pkg add
            add1 = subprocess.run(
                [str(SALUS), "pkg", "add", str(proj), "dose_math=../vendor/dose_math.sal"],
                capture_output=True,
                text=True,
            )
            self.assertEqual(add1.returncode, 0, f"stderr:\n{add1.stderr}")

            # 2) Add second package idempotently (preserving first)
            add2 = subprocess.run(
                [str(SALUS), "pkg", "add", str(proj), "unit_conv=../vendor/unit_conv.sal:pure"],
                capture_output=True,
                text=True,
            )
            self.assertEqual(add2.returncode, 0, f"stderr:\n{add2.stderr}")

            # 3) salus pkg list --json shows both sorted packages
            listed = subprocess.run(
                [str(SALUS), "pkg", "list", "--json", str(proj)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(listed.returncode, 0, f"stderr:\n{listed.stderr}")
            pkgs = json.loads(listed.stdout)["packages"]
            self.assertEqual([p["name"] for p in pkgs], ["dose_math", "unit_conv"])
            self.assertEqual(pkgs[1]["granted"], ["pure"])

            # 4) AST, MIR, and native build resolve both locked packages seamlessly
            for engine in ("ast", "mir"):
                run = subprocess.run(
                    [str(SALUS), "run", "--engine", engine, str(proj)],
                    capture_output=True,
                    text=True,
                )
                self.assertEqual(run.returncode, 0, f"{engine} failed:\n{run.stderr}")

            exe = app / "app_bin"
            bld = subprocess.run(
                [str(SALUS), "build", "-o", str(exe), str(proj)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(bld.returncode, 0, f"build failed:\n{bld.stderr}")
            nat = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(nat.returncode, 0, f"native failed:\n{nat.stderr}")

            # 5) Tampering with a locked package source is rejected before compilation
            lib_sal.write_text(
                "module dose_math;\n"
                "export fn double_dose(x: i32) -> i32 { x * 999 }\n",
                encoding="utf-8",
            )
            tampered = subprocess.run(
                [str(SALUS), "check", str(proj)],
                capture_output=True,
                text=True,
            )
            self.assertEqual(tampered.returncode, 1)
            self.assertIn("digest mismatch", tampered.stderr)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        SALUS = Path(sys.argv.pop(1)).resolve()
    unittest.main()
