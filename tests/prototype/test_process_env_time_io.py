"""3-engine acceptance tests for process args, environment variables, stderr, and wall-clock time.

Verifies env::arg_count, env::arg, env::has, env::get, io::eprintln,
time::now_unix_ms, and time::monotonic_ms across AST, MIR, and LLVM native
(both normal and --release builds, plus async task-based binaries).
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"


PROGRAM_SOURCE = """module cli_env_time;

export fn main() {
    let n = env::arg_count();
    io::println(f"argc={n}");
    for i in 0..n {
        let a = env::arg(i);
        io::println(f"arg[{i}]={a}");
    }
    let has_present = env::has("SALUS_TEST_PRESENT");
    let present_val = env::get("SALUS_TEST_PRESENT");
    let has_empty = env::has("SALUS_TEST_EMPTY");
    let empty_val = env::get("SALUS_TEST_EMPTY");
    let has_missing = env::has("SALUS_TEST_DEFINITELY_MISSING");
    let missing_val = env::get("SALUS_TEST_DEFINITELY_MISSING");
    io::println(f"present={has_present}:{present_val}");
    io::println(f"empty={has_empty}:{empty_val}");
    io::println(f"missing={has_missing}:{missing_val}");
    io::eprintln("stderr-diagnostic-line");
    let u1 = time::now_unix_ms();
    let m1 = time::monotonic_ms();
    let m2 = time::monotonic_ms();
    let unix_ok = u1 > 1700000000000;
    let mono_ok = m2 >= m1;
    io::println(f"unix_ok={unix_ok} mono_ok={mono_ok}");
}
"""

ASYNC_PROGRAM_SOURCE = """module cli_env_async;

export async fn main() {
    let n = env::arg_count();
    io::println(f"async_argc={n}");
    if n > 0 {
        io::println(f"async_arg0={env::arg(0)}");
    }
    io::eprintln("async-stderr");
}
"""

OOB_ARG_SOURCE = """module cli_oob;

export fn main() {
    let _ = env::arg(0);
}
"""

EMPTY_ENV_KEY_SOURCE = """module cli_empty_env;

export fn main() {
    let _ = env::get("");
}
"""


class ProcessEnvTimeIoTest(unittest.TestCase):
    def _env(self):
        env = os.environ.copy()
        env["SALUS_TEST_PRESENT"] = "hospital-gw-42"
        env["SALUS_TEST_EMPTY"] = ""
        env.pop("SALUS_TEST_DEFINITELY_MISSING", None)
        return env

    def _expected_stdout(self, args):
        lines = [f"argc={len(args)}"]
        for i, arg in enumerate(args):
            lines.append(f"arg[{i}]={arg}")
        lines.extend([
            "present=1:hospital-gw-42",
            "empty=1:",
            "missing=0:",
            "unix_ok=true mono_ok=true",
        ])
        return "\n".join(lines) + "\n"

    def test_three_engines_env_args_stderr_time(self):
        test_args = ["alpha", "--flag=1", "gamma"]
        expected = self._expected_stdout(test_args)
        env = self._env()

        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "app.sal"
            src.write_text(PROGRAM_SOURCE, encoding="utf-8")

            # AST engine
            ast = subprocess.run(
                [str(BINARY), "run", "--engine", "ast", str(src), "--", *test_args],
                cwd=ROOT, env=env, text=True, capture_output=True, check=False,
            )
            self.assertEqual(ast.returncode, 0, ast.stderr)
            self.assertEqual(ast.stdout, expected)
            self.assertEqual(ast.stderr, "stderr-diagnostic-line\n")

            # MIR engine
            mir = subprocess.run(
                [str(BINARY), "run", "--engine", "mir", str(src), "--", *test_args],
                cwd=ROOT, env=env, text=True, capture_output=True, check=False,
            )
            self.assertEqual(mir.returncode, 0, mir.stderr)
            self.assertEqual(mir.stdout, expected)
            self.assertEqual(mir.stderr, "stderr-diagnostic-line\n")

            # LLVM native (default build)
            exe = Path(tmp) / "app_native"
            built = subprocess.run(
                [str(BINARY), "build", "-o", str(exe), str(src)],
                cwd=ROOT, env=env, text=True, capture_output=True, check=False,
            )
            self.assertEqual(built.returncode, 0, built.stderr)
            nat = subprocess.run(
                [str(exe), *test_args],
                cwd=ROOT, env=env, text=True, capture_output=True, check=False,
            )
            self.assertEqual(nat.returncode, 0, nat.stderr)
            self.assertEqual(nat.stdout, expected)
            self.assertEqual(nat.stderr, "stderr-diagnostic-line\n")

            # LLVM native (--release build)
            rel_exe = Path(tmp) / "app_release"
            rel_built = subprocess.run(
                [str(BINARY), "build", "--release", "-o", str(rel_exe), str(src)],
                cwd=ROOT, env=env, text=True, capture_output=True, check=False,
            )
            self.assertEqual(rel_built.returncode, 0, rel_built.stderr)
            rel_nat = subprocess.run(
                [str(rel_exe), *test_args],
                cwd=ROOT, env=env, text=True, capture_output=True, check=False,
            )
            self.assertEqual(rel_nat.returncode, 0, rel_nat.stderr)
            self.assertEqual(rel_nat.stdout, expected)
            self.assertEqual(rel_nat.stderr, "stderr-diagnostic-line\n")

    def test_zero_args_and_async_native(self):
        env = self._env()
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "app.sal"
            src.write_text(PROGRAM_SOURCE, encoding="utf-8")
            ast = subprocess.run(
                [str(BINARY), "run", str(src)],
                cwd=ROOT, env=env, text=True, capture_output=True, check=False,
            )
            self.assertEqual(ast.returncode, 0, ast.stderr)
            self.assertEqual(ast.stdout, self._expected_stdout([]))

            async_src = Path(tmp) / "async_app.sal"
            async_src.write_text(ASYNC_PROGRAM_SOURCE, encoding="utf-8")
            async_exe = Path(tmp) / "async_native"
            built = subprocess.run(
                [str(BINARY), "build", "-o", str(async_exe), str(async_src)],
                cwd=ROOT, env=env, text=True, capture_output=True, check=False,
            )
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run(
                [str(async_exe), "--", "hello-async"],
                cwd=ROOT, env=env, text=True, capture_output=True, check=False,
            )
            self.assertEqual(ran.returncode, 0, ran.stderr)
            self.assertEqual(ran.stdout, "async_argc=1\nasync_arg0=hello-async\n")
            self.assertEqual(ran.stderr, "async-stderr\n")

    def test_fail_closed_runtime_errors(self):
        with tempfile.TemporaryDirectory() as tmp:
            oob = Path(tmp) / "oob.sal"
            oob.write_text(OOB_ARG_SOURCE, encoding="utf-8")
            for engine in ("ast", "mir"):
                res = subprocess.run(
                    [str(BINARY), "run", "--engine", engine, str(oob)],
                    cwd=ROOT, text=True, capture_output=True, check=False,
                )
                self.assertEqual(res.returncode, 1)
                self.assertIn("program argument index out of bounds", res.stderr)

            empty_key = Path(tmp) / "empty_key.sal"
            empty_key.write_text(EMPTY_ENV_KEY_SOURCE, encoding="utf-8")
            for engine in ("ast", "mir"):
                res = subprocess.run(
                    [str(BINARY), "run", "--engine", engine, str(empty_key)],
                    cwd=ROOT, text=True, capture_output=True, check=False,
                )
                self.assertEqual(res.returncode, 1)
                self.assertIn("environment variable name must not be empty", res.stderr)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
