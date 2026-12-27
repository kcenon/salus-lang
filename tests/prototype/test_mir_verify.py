#!/usr/bin/env python3
"""Observe-only verification sweep across MIR lowering paths (#606)."""
from __future__ import annotations

import os
from pathlib import Path
import re
import select
import shutil
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[2]
PROTOTYPE = ROOT / "compiler/prototype"
if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    SALUS = Path(sys.argv[1])
    UNITTEST_ARGV = [sys.argv[0], *sys.argv[2:]]
else:
    SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
    UNITTEST_ARGV = sys.argv

MAKE_CONTROL = ("MAKEFLAGS", "MFLAGS", "MAKELEVEL", "MAKEOVERRIDES", "GNUMAKEFLAGS")
UNSAFE_BUILD_PATH = re.compile(r'[$\s"\\`]')

OBS_MAKEFILE = """\
OBS_LINK_OBJS := $(filter-out $(BUILD_DIR)/mir_lower.o,$(OBJECTS))
.PHONY: salus-mir-verify-obs
salus-mir-verify-obs:
\t$(CXX) $(STD_FLAGS) $(WARN_FLAGS) $(CXXFLAGS) -DSALUS_MIR_VERIFY_OBSERVE $(INC_FLAGS) -c -o "$$SALUS_OBS_LOWER_O" mir/mir_lower.cpp
\t$(CXX) -pthread $(CXXFLAGS) $(LDFLAGS) -o "$$SALUS_OBS_BIN" $(call quote,$(OBS_LINK_OBJS)) "$$SALUS_OBS_LOWER_O" $(NATIVE_LOADER_LIBS)
"""


def make_environ() -> dict[str, str]:
    return {key: value for key, value in os.environ.items() if key not in MAKE_CONTROL}


def makefile_sources() -> list[str]:
    text = (PROTOTYPE / "Makefile").read_text(encoding="utf-8")
    match = re.search(r"^SOURCES\s*:=\s*(.*)$", text, re.M)
    if not match:
        raise AssertionError("could not parse SOURCES from compiler/prototype/Makefile")
    return match.group(1).split()


def build_observe_binary(scratch: Path, reference_bin: Path) -> Path:
    if not shutil.which("make"):
        raise AssertionError("make is required to build observe-only mir::verify binary")

    bin_dir = scratch / "obs_bin"
    bin_dir.mkdir(parents=True, exist_ok=True)
    obs_bin = bin_dir / "salus"

    resolved = reference_bin.resolve()
    ref_dir = resolved.parent if resolved.exists() else PROTOTYPE / "build"
    for archive_name in ("libsalus_rt.a", "libsalus_rt_sanitized.a"):
        archive = ref_dir / archive_name
        if archive.is_file():
            (bin_dir / archive_name).symlink_to(archive)

    sources = makefile_sources()
    objects = [ref_dir / f"{Path(src).stem}.o" for src in sources] + [ref_dir / "monocypher.o"]
    if ref_dir.is_relative_to(PROTOTYPE):
        build_arg = str(ref_dir.relative_to(PROTOTYPE))
    else:
        build_arg = str(ref_dir)

    can_incremental = (
        all(obj.is_file() for obj in objects)
        and not UNSAFE_BUILD_PATH.search(build_arg)
    )
    if can_incremental:
        obs_mk = scratch / "obs.mk"
        obs_mk.write_text(OBS_MAKEFILE, encoding="utf-8")
        env = dict(
            make_environ(),
            SALUS_OBS_LOWER_O=str(scratch / "mir_lower_obs.o"),
            SALUS_OBS_BIN=str(obs_bin),
        )
        res = subprocess.run(
            [
                "make", "-s", "-C", str(PROTOTYPE), "-f", "Makefile", "-f", str(obs_mk),
                f"BUILD_DIR={build_arg}", "salus-mir-verify-obs",
            ],
            env=env,
            capture_output=True,
            text=True,
            timeout=300,
        )
        if res.returncode == 0 and obs_bin.is_file():
            return obs_bin

    # Fallback: standalone build inside temporary directory if reference objects are absent.
    fallback_dir = scratch / "build_obs"
    fallback_flags = os.environ.get("CXXFLAGS", "-O2 -g") + " -DSALUS_MIR_VERIFY_OBSERVE"
    res = subprocess.run(
        [
            "make", "-s", "-C", str(PROTOTYPE), f"BUILD_DIR={fallback_dir}",
            f"CXXFLAGS={fallback_flags}", "-j4", "all",
        ],
        env=make_environ(),
        capture_output=True,
        text=True,
        timeout=600,
    )
    if res.returncode != 0:
        raise AssertionError(f"failed to build observe-only salus:\n{res.stdout}\n{res.stderr}")
    built = fallback_dir / "salus"
    for archive_name in ("libsalus_rt.a", "libsalus_rt_sanitized.a"):
        archive = fallback_dir / archive_name
        if archive.is_file() and not (bin_dir / archive_name).exists():
            (bin_dir / archive_name).symlink_to(archive)
    obs_bin.symlink_to(built)
    return obs_bin


class MirVerifyObserveTests(unittest.TestCase):
    temp_dir: tempfile.TemporaryDirectory[str]
    scratch: Path
    obs_bin: Path
    log_path: Path
    stats_path: Path

    @classmethod
    def setUpClass(cls) -> None:
        cls.temp_dir = tempfile.TemporaryDirectory(prefix="salus-mir-verify-")
        cls.scratch = Path(cls.temp_dir.name)
        cls.log_path = cls.scratch / "violations.log"
        cls.stats_path = cls.scratch / "stats.log"
        cls.obs_bin = build_observe_binary(cls.scratch, SALUS)

    @classmethod
    def tearDownClass(cls) -> None:
        cls.temp_dir.cleanup()

    def observe_env(self, extra: dict[str, str] | None = None) -> dict[str, str]:
        env = dict(
            os.environ,
            SALUS_MIR_VERIFY_LOG=str(self.log_path),
            SALUS_MIR_VERIFY_STATS=str(self.stats_path),
        )
        if extra:
            env.update(extra)
        return env

    def run_obs(self, *args: str, input_text: str | None = None,
                extra_env: dict[str, str] | None = None) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [str(self.obs_bin), *args],
            cwd=str(ROOT),
            env=self.observe_env(extra_env),
            input=input_text if input_text is not None else "",
            capture_output=True,
            text=True,
            timeout=120,
        )

    def assert_no_violations(self) -> None:
        if self.log_path.is_file():
            content = self.log_path.read_text(encoding="utf-8")
            self.assertEqual(content, "", f"unexpected mir::verify violations:\n{content}")

    def test_all_four_lowering_paths_zero_violations(self) -> None:
        # 1. Default lowering: declarative MIR tests, examples, and #606 edge cases.
        decl = self.run_obs("test", "--engines=mir", "tests/run/declarative")
        self.assertEqual(decl.returncode, 0, decl.stderr + "\n" + decl.stdout)

        for rel in (
            "examples/fibonacci.sal",
            "examples/loops.sal",
            "examples/enum.sal",
            "examples/arrays.sal",
            "examples/channel.sal",
            "examples/timeout.sal",
            "examples/atomic.sal",
        ):
            with self.subTest(example=rel):
                stdin_text = "accepted\nretry\nunknown\ndone\n" if rel == "examples/loops.sal" else ""
                res = self.run_obs("run", "--engine", "mir", rel, input_text=stdin_text)
                self.assertEqual(res.returncode, 0, f"{rel}: {res.stderr}")

        edge_src = self.scratch / "edge_cases.sal"
        edge_src.write_text(
            "module edge_cases;\n"
            "type Temp = f32 in 30.0..=45.0;\n"
            "struct Own { v: String; ~Own() { trace::audit(self.v); } }\n"
            "fn consume(x: Own) {}\n"
            "fn sum_slice(xs: &[i32]) -> i32 { xs[0] + xs[1] }\n"
            "fn read_ref(r: &i32) -> i32 { *r }\n"
            "fn main() {\n"
            "    if false { loop {} }\n"
            "    let a = Own { v: String::from(\"ok\") };\n"
            "    for i in 0..1 { consume(a); }\n"
            "    var arr = [4 as i32, 8];\n"
            "    var x: i32 = 10;\n"
            "    let mut_sl: &mut [i32] = &mut arr[0..2];\n"
            "    let sh_sum = sum_slice(mut_sl);\n"
            "    let mut_r: &mut i32 = &mut x;\n"
            "    let r_val = read_ref(mut_r);\n"
            "    let m = 2.5.min(1.5);\n"
            "    let d = Duration::from_secs_f64(1.0, round: Nearest);\n"
            "    let m1: i32[mg] = 1000[mg];\n"
            "    let m2: i32[mg] = 1500[mg];\n"
            "    let ch: char = 'A';\n"
            "    let _cp: u32 = ch as u32;\n"
            "    let conv = m1.checked_convert::<i32[g]>();\n"
            "    let rconv = m2.round_convert::<i32[g]>(RoundingMode::HalfEven);\n"
            "    match Temp::from_str(\"36.5\") {\n"
            "        Ok(_) => {},\n"
            "        Err(_) => io::println(\"temp err\"),\n"
            "    }\n"
            "    match conv {\n"
            "        Option::Some(c) => io::println(f\"{sh_sum} {r_val} {m} {c}\"),\n"
            "        Option::None => io::println(\"err\"),\n"
            "    }\n"
            "    match rconv {\n"
            "        Option::Some(rc) => io::println(rc),\n"
            "        Option::None => io::println(\"err\"),\n"
            "    }\n"
            "}\n",
            encoding="utf-8",
        )
        edge_res = self.run_obs("run", "--engine", "mir", str(edge_src))
        self.assertEqual(edge_res.returncode, 0, edge_res.stderr)

        # 2. Debug lowering (`salus debug`).
        dbg_state = self.scratch / "dbg_state"
        dbg_res = self.run_obs(
            "debug", "examples/guards.sal",
            input_text="s\ncontinue\n",
            extra_env={"XDG_STATE_HOME": str(dbg_state)},
        )
        self.assertEqual(dbg_res.returncode, 0, dbg_res.stderr)
        self.assertIn("done\n", dbg_res.stdout)

        # 3. Hot-reload lowering (`salus debug` with `reload`).
        reload_src = self.scratch / "reload_case.sal"
        reload_src.write_text(
            "module reload_obs;\n"
            "fn answer() -> i32 {\n"
            "    let v: i32 = 1;\n"
            "    v\n"
            "}\n"
            "fn main() {\n"
            "    io::println(answer());\n"
            "    io::println(answer());\n"
            "}\n",
            encoding="utf-8",
        )
        reload_edited = (
            "module reload_obs;\n"
            "fn answer() -> i32 {\n"
            "    let v: i32 = 17;\n"
            "    v\n"
            "}\n"
            "fn main() {\n"
            "    io::println(answer());\n"
            "    io::println(answer());\n"
            "}\n"
        )
        with subprocess.Popen(
            [str(self.obs_bin), "debug", str(reload_src)],
            cwd=str(ROOT),
            env=self.observe_env({"XDG_STATE_HOME": str(dbg_state)}),
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        ) as child:
            def prompt(cmd: str | None = None) -> str:
                assert child.stdin is not None and child.stderr is not None
                if cmd is not None:
                    child.stdin.write(cmd.encode("utf-8") + b"\n")
                    child.stdin.flush()
                data = b""
                deadline = time.monotonic() + 15.0
                while not data.endswith(b"(salus) "):
                    remaining = max(0.0, deadline - time.monotonic())
                    ready, _, _ = select.select([child.stderr], [], [], remaining)
                    self.assertTrue(ready, f"debugger prompt timeout; partial:\n{data.decode('utf-8', 'replace')}")
                    chunk = os.read(child.stderr.fileno(), 4096)
                    self.assertTrue(chunk, f"debugger EOF; partial:\n{data.decode('utf-8', 'replace')}")
                    data += chunk
                return data.decode("utf-8", "replace")

            try:
                prompt()
                prompt("b 8")
                self.assertIn("[breakpoint]", prompt("continue"))
                reload_src.write_text(reload_edited, encoding="utf-8")
                self.assertIn("revision 2", prompt("reload"))
                out, err = child.communicate(b"continue\n", timeout=15)
                self.assertEqual((child.returncode, out.decode("utf-8")), (0, "1\n17\n"), err.decode("utf-8", "replace"))
            finally:
                if child.poll() is None:
                    child.kill()

        # 4. Native REPL lowering (`salus repl --engine native`).
        repl_res = self.run_obs(
            "repl", "--engine", "native", "examples/guards.sal",
            input_text=':type Guard { label: "PRIVATE-QUERY" }\nlet v: i32 = 1 + 2;\nv + 3\nmain()\n',
        )
        self.assertEqual(repl_res.returncode, 0, repl_res.stderr)
        self.assertIn("6\nfirst\ndone\n", repl_res.stdout)

        # Verify 0 violations and non-zero observed modules (including repl=1).
        self.assert_no_violations()
        self.assertTrue(self.stats_path.is_file(), "stats log was not written")
        stats_lines = self.stats_path.read_text(encoding="utf-8").splitlines()
        self.assertGreater(len(stats_lines), 10)
        self.assertTrue(all(line.startswith("OK ") for line in stats_lines), stats_lines[:10])
        self.assertTrue(any("repl=1" in line for line in stats_lines), "expected native REPL observations")


if __name__ == "__main__":
    unittest.main(argv=UNITTEST_ARGV)
