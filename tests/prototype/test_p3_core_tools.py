#!/usr/bin/env python3
"""Tests for Stage 5-B tools: #23 (salus_pkg), #45 (salus_bindgen), #54 (salus_lint)."""

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PKG = ROOT / "tools" / "salus_pkg.py"
BINDGEN = ROOT / "tools" / "salus_bindgen.py"
LINT = ROOT / "tools" / "salus_lint.py"


class P3CoreToolsTests(unittest.TestCase):
    def test_pkg_verifies_permissions_hash_and_rejects_undeclared_unsafe(self):
        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            pkg_dir = td_p / "packages" / "tls_wrap"
            pkg_dir.mkdir(parents=True)
            (pkg_dir / "lib.sal").write_text('module tls_wrap;\nfn init() { unsafe { } }\n', encoding="utf-8")

            # Compute exact tree sha256 using salus_pkg helper
            sys.path.insert(0, str(ROOT / "tools"))
            import salus_pkg
            digest = salus_pkg.sha256_tree(pkg_dir)

            manifest = td_p / "salus.toml"
            lock = td_p / "salus.lock"
            lock.write_text(json.dumps({
                "packages": [{"name": "tls_wrap", "version": "1.0.0", "sha256": digest, "signature": "sig-ok"}]
            }), encoding="utf-8")

            # Missing unsafe permission -> rejected
            manifest.write_text(json.dumps({
                "dependencies": {"tls_wrap": "1.0.0"},
                "permissions": {}
            }), encoding="utf-8")
            bad = subprocess.run(
                [sys.executable, "-IB", str(PKG), "--manifest", str(manifest),
                 "--lock", str(lock), "--packages-dir", str(td_p / "packages")],
                capture_output=True, text=True,
            )
            self.assertEqual(bad.returncode, 1)
            self.assertIn("E_PKG_PERM", bad.stderr)

            # With explicit unsafe permission -> passes
            manifest.write_text(json.dumps({
                "dependencies": {"tls_wrap": "1.0.0"},
                "permissions": {"tls_wrap": ["unsafe"]}
            }), encoding="utf-8")
            ok = subprocess.run(
                [sys.executable, "-IB", str(PKG), "--manifest", str(manifest),
                 "--lock", str(lock), "--packages-dir", str(td_p / "packages")],
                capture_output=True, text=True,
            )
            self.assertEqual(ok.returncode, 0, ok.stderr)

    def test_bindgen_generates_raii_wrapper_and_rejects_variadic(self):
        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            hdr = td_p / "pump.h"
            out = td_p / "pump_ffi.sal"
            hdr.write_text(
                "typedef struct PumpCtx* PumpCtx;\n"
                "PumpCtx pumpctx_new(int32_t id);\n"
                "void pumpctx_free(PumpCtx ctx);\n",
                encoding="utf-8",
            )
            r = subprocess.run(
                [sys.executable, "-IB", str(BINDGEN), "--header", str(hdr),
                 "--module", "pump.ffi", "--output", str(out)],
                capture_output=True, text=True,
            )
            self.assertEqual(r.returncode, 0, r.stderr)
            gen = out.read_text(encoding="utf-8")
            self.assertIn('extern "C"', gen)
            self.assertIn("~SafePumpCtx()", gen)
            self.assertIn('#[safety("owned PumpCtx released exactly once on drop")]', gen)

            # Variadic C function must be rejected
            bad_hdr = td_p / "bad.h"
            bad_hdr.write_text("int32_t log_var(const char* fmt, ...);\n", encoding="utf-8")
            bad = subprocess.run(
                [sys.executable, "-IB", str(BINDGEN), "--header", str(bad_hdr),
                 "--module", "bad.ffi", "--output", str(out)],
                capture_output=True, text=True,
            )
            self.assertEqual(bad.returncode, 1)
            self.assertIn("E_FFI_VARIADIC", bad.stderr)

    def test_medical_linter_catches_unsafe_unwrap_and_plaintext(self):
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "clinic.sal"
            src.write_text(
                '#! [safety_class(B)]\n'
                '#![safety_class(B)]\n'
                'module clinic;\n'
                'fn bad() {\n'
                '    unsafe { }\n'
                '    let x = opt.unwrap();\n'
                '    let u = "http://internal.hospital/fhir";\n'
                '}\n',
                encoding="utf-8",
            )
            r = subprocess.run([sys.executable, "-IB", str(LINT), "--json", str(src)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 1)
            codes = {f["code"] for f in json.loads(r.stdout)}
            self.assertEqual(codes, {"L_UNSAFE_NO_SAFETY", "L_UNCHECKED_UNWRAP", "L_PLAINTEXT_URL"})


if __name__ == "__main__":
    unittest.main()
