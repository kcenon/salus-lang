#!/usr/bin/env python3
"""Live-linked kcenon static library integration tests for Salus native binaries.

Manifest/resolver tests always run (zero external dependencies).
Live static-link tests run whenever built kcenon archives are present under
.salus-build/kcenon-build or when SALUS_TEST_KCENON_LIVE=1 is set.
"""
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
DEPS_TOOL = ROOT / "tools/kcenon_deps.py"
KCENON_BUILD_DIR = ROOT / ".salus-build/kcenon-build"


def live_link_enabled(archive_name):
    if os.environ.get("SALUS_TEST_KCENON_LIVE", "").strip() == "1":
        return True
    return (KCENON_BUILD_DIR / archive_name).is_file()


SALUS_KCENON_POOL_PROGRAM = """
module kcenon_pool_live;
import salus.pool;

export fn main() -> i32 {
    let backend: str = pool::backend_name();
    if backend != "kcenon::thread" {
        return 10;
    }

    let bad0: i32 = pool::create(0);
    if bad0 != -1 {
        return 11;
    }

    let h: i32 = pool::create(4);
    if h < 1 {
        return 12;
    }

    let r1: i32 = pool::run_i32(h, pool::prio_high(), 42, 64);
    let r2: i32 = pool::run_i32(h, pool::prio_normal(), 42, 64);
    let r3: i32 = pool::run_i32(h, pool::prio_low(), 99, 32);
    if r1 <= 0 || r1 != r2 || r3 <= 0 || r1 == r3 {
        return 13;
    }

    let c: i64 = pool::claims(h);
    if c < 3 {
        return 14;
    }

    let peak: i32 = pool::peak_active(h);
    if peak < 1 {
        return 15;
    }

    let rc_cancel: i32 = pool::cancel_pending(h);
    if rc_cancel != 0 {
        return 16;
    }

    let after_close: i32 = pool::run_i32(h, pool::prio_normal(), 1, 1);
    if after_close != -3 {
        return 17;
    }

    let rc_destroy: i32 = pool::destroy(h);
    if rc_destroy != 0 {
        return 18;
    }

    let double_destroy: i32 = pool::destroy(h);
    if double_destroy != -5 {
        return 19;
    }

    return 0;
}
"""


class KcenonLiveLinkTests(unittest.TestCase):
    def test_manifest_tracks_pacs_bridge_and_develop_default(self):
        res = subprocess.run(
            [sys.executable, "-B", str(DEPS_TOOL)],
            capture_output=True,
            text=True,
            check=True,
        )
        data = json.loads(res.stdout)
        self.assertEqual(data["default_ref"], "develop")
        self.assertEqual(data["release_ref"], "main")
        repos = data["repositories"]
        self.assertIn("common_system", repos)
        self.assertIn("thread_system", repos)
        self.assertIn("pacs_bridge", repos)
        self.assertNotIn("dicom_bridge", repos)
        self.assertEqual(repos["pacs_bridge"]["repo"], "https://github.com/kcenon/pacs_bridge.git")
        self.assertEqual(repos["pacs_bridge"]["fallback_ref"], "main")

        rel = subprocess.run(
            [sys.executable, "-B", str(DEPS_TOOL), "--release"],
            capture_output=True,
            text=True,
            check=True,
        )
        rel_data = json.loads(rel.stdout)
        for name, info in rel_data["repositories"].items():
            self.assertEqual(info["effective_ref"], "main", f"{name} should switch to main on --release")

    def test_kcenon_thread_pool_live_static_link(self):
        if not live_link_enabled("libsalus_rt_kcenon_pool.a"):
            self.skipTest("kcenon pool static library not built (run tools/kcenon_deps.py --fetch --build --adapter pool)")
        if not BINARY.exists():
            self.skipTest("salus compiler binary not built")

        build_res = subprocess.run(
            [sys.executable, "-B", str(DEPS_TOOL), "--build", "--adapter", "pool"],
            capture_output=True,
            text=True,
            check=True,
        )
        meta = json.loads(build_res.stdout)
        link_args = meta["link_args"]
        self.assertTrue(len(link_args) >= 2)

        with tempfile.TemporaryDirectory(prefix="salus_kcenon_pool_") as tmp:
            src = Path(tmp) / "main.sal"
            exe = Path(tmp) / "kcenon_pool_bin"
            src.write_text(SALUS_KCENON_POOL_PROGRAM, encoding="utf-8")

            cmd = [str(BINARY), "build", "-o", str(exe)]
            for arg in link_args:
                cmd.extend(["--link-arg", arg])
            cmd.append(str(src))
            built = subprocess.run(cmd, capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, f"salus build failed:\n{built.stdout}\n{built.stderr}")

            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=15)
            self.assertEqual(run.returncode, 0, f"kcenon::thread binary failed (rc={run.returncode}):\n{run.stderr}")


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
