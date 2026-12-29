#!/usr/bin/env python3
"""MIR verification production sweep (#606) and enforcement/fault-injection tests (#609)."""
from __future__ import annotations

import json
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

INJECT_MAKEFILE = """\
INJECT_LINK_OBJS := $(filter-out $(BUILD_DIR)/mir_verify.o,$(OBJECTS))
.PHONY: salus-mir-verify-inject
salus-mir-verify-inject:
\t$(CXX) $(STD_FLAGS) $(WARN_FLAGS) $(CXXFLAGS) -DSALUS_MIR_VERIFY_TEST_INJECT $(INC_FLAGS) -c -o "$$SALUS_INJECT_VERIFY_O" mir/mir_verify.cpp
\t$(CXX) -pthread $(CXXFLAGS) $(LDFLAGS) -o "$$SALUS_INJECT_BIN" $(call quote,$(INJECT_LINK_OBJS)) "$$SALUS_INJECT_VERIFY_O" $(NATIVE_LOADER_LIBS)
"""


def make_environ() -> dict[str, str]:
    return {key: value for key, value in os.environ.items() if key not in MAKE_CONTROL}


def makefile_sources() -> list[str]:
    text = (PROTOTYPE / "Makefile").read_text(encoding="utf-8")
    match = re.search(r"^SOURCES\s*:=\s*(.*)$", text, re.M)
    if not match:
        raise AssertionError("could not parse SOURCES from compiler/prototype/Makefile")
    return match.group(1).split()


def build_inject_binary(scratch: Path, reference_bin: Path) -> Path:
    if not shutil.which("make"):
        raise AssertionError("make is required to build fault-injection mir::verify binary")

    bin_dir = scratch / "inject_bin"
    bin_dir.mkdir(parents=True, exist_ok=True)
    inject_bin = bin_dir / "salus"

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
        inject_mk = scratch / "inject.mk"
        inject_mk.write_text(INJECT_MAKEFILE, encoding="utf-8")
        env = dict(
            make_environ(),
            SALUS_INJECT_VERIFY_O=str(scratch / "mir_verify_inject.o"),
            SALUS_INJECT_BIN=str(inject_bin),
        )
        res = subprocess.run(
            [
                "make", "-s", "-C", str(PROTOTYPE), "-f", "Makefile", "-f", str(inject_mk),
                f"BUILD_DIR={build_arg}", "salus-mir-verify-inject",
            ],
            env=env,
            capture_output=True,
            text=True,
            timeout=300,
        )
        if res.returncode == 0 and inject_bin.is_file():
            return inject_bin

    # Fallback: standalone build inside temporary directory if reference objects are absent.
    fallback_dir = scratch / "build_inject"
    fallback_flags = os.environ.get("CXXFLAGS", "-O2 -g") + " -DSALUS_MIR_VERIFY_TEST_INJECT"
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
        raise AssertionError(f"failed to build fault-injection salus:\n{res.stdout}\n{res.stderr}")
    built = fallback_dir / "salus"
    for archive_name in ("libsalus_rt.a", "libsalus_rt_sanitized.a"):
        archive = fallback_dir / archive_name
        if archive.is_file() and not (bin_dir / archive_name).exists():
            (bin_dir / archive_name).symlink_to(archive)
    inject_bin.symlink_to(built)
    return inject_bin


def read_prompt(child: subprocess.Popen[bytes], cmd: str | None = None) -> str:
    assert child.stdin is not None and child.stderr is not None
    if cmd is not None:
        child.stdin.write(cmd.encode("utf-8") + b"\n")
        child.stdin.flush()
    data = b""
    deadline = time.monotonic() + 15.0
    while not data.endswith(b"(salus) "):
        remaining = max(0.0, deadline - time.monotonic())
        ready, _, _ = select.select([child.stderr], [], [], remaining)
        if not ready:
            raise AssertionError(f"debugger prompt timeout; partial:\n{data.decode('utf-8', 'replace')}")
        chunk = os.read(child.stderr.fileno(), 4096)
        if not chunk:
            raise AssertionError(f"debugger EOF; partial:\n{data.decode('utf-8', 'replace')}")
        data += chunk
    return data.decode("utf-8", "replace")


class MirVerifyProductionTests(unittest.TestCase):
    temp_dir: tempfile.TemporaryDirectory[str]
    scratch: Path

    @classmethod
    def setUpClass(cls) -> None:
        cls.temp_dir = tempfile.TemporaryDirectory(prefix="salus-mir-verify-prod-")
        cls.scratch = Path(cls.temp_dir.name)

    @classmethod
    def tearDownClass(cls) -> None:
        cls.temp_dir.cleanup()

    def run_salus(self, *args: str, input_text: str | None = None,
                  extra_env: dict[str, str] | None = None) -> subprocess.CompletedProcess[str]:
        env = dict(os.environ)
        if extra_env:
            env.update(extra_env)
        return subprocess.run(
            [str(SALUS), *args],
            cwd=str(ROOT),
            env=env,
            input=input_text if input_text is not None else "",
            capture_output=True,
            text=True,
            timeout=120,
        )

    def test_all_four_lowering_paths_zero_violations_enforced(self) -> None:
        # 1. Default lowering: declarative MIR tests, examples, and #606 edge cases with unconditional mir::verify.
        decl = self.run_salus("test", "--engines=mir", "tests/run/declarative")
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
                res = self.run_salus("run", "--engine", "mir", rel, input_text=stdin_text)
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
        edge_res = self.run_salus("run", "--engine", "mir", str(edge_src))
        self.assertEqual(edge_res.returncode, 0, edge_res.stderr)

        # 2. Debug lowering (`salus debug`).
        dbg_state = self.scratch / "dbg_state"
        dbg_res = self.run_salus(
            "debug", "examples/guards.sal",
            input_text="s\ncontinue\n",
            extra_env={"XDG_STATE_HOME": str(dbg_state)},
        )
        self.assertEqual(dbg_res.returncode, 0, dbg_res.stderr)
        self.assertIn("done\n", dbg_res.stdout)

        # 3. Hot-reload lowering (`salus debug` with `reload`).
        reload_src = self.scratch / "reload_case.sal"
        reload_src.write_text(
            "module reload_prod;\n"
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
            "module reload_prod;\n"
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
            [str(SALUS), "debug", str(reload_src)],
            cwd=str(ROOT),
            env=dict(os.environ, XDG_STATE_HOME=str(dbg_state)),
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        ) as child:
            try:
                read_prompt(child)
                read_prompt(child, "b 8")
                self.assertIn("[breakpoint]", read_prompt(child, "continue"))
                reload_src.write_text(reload_edited, encoding="utf-8")
                self.assertIn("revision 2", read_prompt(child, "reload"))
                out, err = child.communicate(b"continue\n", timeout=15)
                self.assertEqual((child.returncode, out.decode("utf-8")), (0, "1\n17\n"), err.decode("utf-8", "replace"))
            finally:
                if child.poll() is None:
                    child.kill()

        # 4. Native REPL lowering (`salus repl --engine native`).
        repl_res = self.run_salus(
            "repl", "--engine", "native", "examples/guards.sal",
            input_text=':type Guard { label: "PRIVATE-QUERY" }\nlet v: i32 = 1 + 2;\nv + 3\nmain()\n',
        )
        self.assertEqual(repl_res.returncode, 0, repl_res.stderr)
        self.assertIn("6\nfirst\ndone\n", repl_res.stdout)


class MirVerifyEnforcementTests(unittest.TestCase):
    temp_dir: tempfile.TemporaryDirectory[str]
    scratch: Path
    inject_bin: Path

    @classmethod
    def setUpClass(cls) -> None:
        cls.temp_dir = tempfile.TemporaryDirectory(prefix="salus-mir-verify-inj-")
        cls.scratch = Path(cls.temp_dir.name)
        cls.inject_bin = build_inject_binary(cls.scratch, SALUS)

    @classmethod
    def tearDownClass(cls) -> None:
        cls.temp_dir.cleanup()

    def run_injected(self, mode: str, *args: str, input_text: str | None = None,
                     extra_env: dict[str, str] | None = None) -> subprocess.CompletedProcess[str]:
        env = dict(os.environ, SALUS_TEST_INJECT_MIR_VIOLATION=mode)
        if extra_env:
            env.update(extra_env)
        return subprocess.run(
            [str(self.inject_bin), *args],
            cwd=str(ROOT),
            env=env,
            input=input_text if input_text is not None else "",
            capture_output=True,
            text=True,
            timeout=120,
        )

    def assert_ice(self, res: subprocess.CompletedProcess[str], rule: str = "V1",
                   fn_name: str | None = None, loc: Path | str | None = None) -> None:
        self.assertNotEqual(res.returncode, 0, f"expected non-zero exit:\nstdout={res.stdout}\nstderr={res.stderr}")
        self.assertIn(f"internal compiler error: MIR verification failed [{rule}]", res.stderr)
        if fn_name is not None:
            self.assertIn(f"in fn '{fn_name}'", res.stderr)
        if loc is not None:
            self.assertIn(f"at {loc}:", res.stderr)

    def test_run_build_and_emit_llvm_fail(self) -> None:
        src = self.scratch / "run_case.sal"
        src.write_text(
            "module run_case;\n"
            "fn main() {\n"
            "    io::println(\"SHOULD_NOT_RUN\");\n"
            "}\n",
            encoding="utf-8",
        )

        r_mir = self.run_injected("always", "run", "--engine", "mir", str(src))
        self.assert_ice(r_mir, "V1", "main", src)
        self.assertNotIn("SHOULD_NOT_RUN", r_mir.stdout)

        r_native = self.run_injected("always", "run", "--engine", "native", str(src))
        self.assert_ice(r_native, "V1", "main", src)
        self.assertNotIn("SHOULD_NOT_RUN", r_native.stdout)

        out_bin = self.scratch / "should_not_exist_bin"
        r_build = self.run_injected("always", "build", "-o", str(out_bin), str(src))
        self.assert_ice(r_build, "V1", "main", src)
        self.assertFalse(out_bin.exists())

        r_ll = self.run_injected("always", "emit-llvm", str(src))
        self.assert_ice(r_ll, "V1", "main", src)
        self.assertEqual(r_ll.stdout, "")

    def test_debug_initial_and_breakpoint_condition_fail(self) -> None:
        src = self.scratch / "dbg_case.sal"
        src.write_text(
            "module dbg_case;\n"
            "fn main() {\n"
            "    let x: i32 = 5;\n"
            "    io::println(x);\n"
            "}\n",
            encoding="utf-8",
        )
        dbg_state = self.scratch / "dbg_state"

        r_init = self.run_injected(
            "always", "debug", str(src), input_text="c\n",
            extra_env={"XDG_STATE_HOME": str(dbg_state)},
        )
        self.assert_ice(r_init, "V1", "main", src)

        r_cond = self.run_injected(
            "fn:__salus_debug_condition", "debug", str(src),
            input_text="b 4 if x > 0\nc\n",
            extra_env={"XDG_STATE_HOME": str(dbg_state)},
        )
        self.assert_ice(r_cond, "V1", "__salus_debug_condition")

    def test_debug_reload_fails(self) -> None:
        src = self.scratch / "dbg_reload.sal"
        initial = (
            "module dbg_reload;\n"
            "fn answer() -> i32 {\n"
            "    let v: i32 = 1;\n"
            "    v\n"
            "}\n"
            "fn main() {\n"
            "    io::println(answer());\n"
            "    io::println(answer());\n"
            "}\n"
        )
        edited = initial.replace("let v: i32 = 1;", "let v: i32 = 9;")
        src.write_text(initial, encoding="utf-8")
        dbg_state = self.scratch / "dbg_reload_state"

        with subprocess.Popen(
            [str(self.inject_bin), "debug", str(src)],
            cwd=str(ROOT),
            env=dict(os.environ, SALUS_TEST_INJECT_MIR_VIOLATION="nth:2", XDG_STATE_HOME=str(dbg_state)),
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        ) as child:
            try:
                read_prompt(child)
                read_prompt(child, "b 8")
                self.assertIn("[breakpoint]", read_prompt(child, "continue"))
                src.write_text(edited, encoding="utf-8")
                assert child.stdin is not None
                child.stdin.write(b"reload\n")
                child.stdin.flush()
                out, err = child.communicate(timeout=15)
                res = subprocess.CompletedProcess(child.args, child.returncode, out.decode("utf-8"), err.decode("utf-8"))
                self.assert_ice(res, "V1", "main", src)
            finally:
                if child.poll() is None:
                    child.kill()

    def test_test_command_fails(self) -> None:
        src = self.scratch / "unit_case.sal"
        src.write_text(
            "module unit_case;\n"
            "#[test]\n"
            "fn check_ok() {\n"
            "    assert(1 + 1 == 2);\n"
            "}\n",
            encoding="utf-8",
        )
        for engine in ("mir", "both"):
            with self.subTest(engine=engine):
                res = self.run_injected("always", "test", f"--engines={engine}", str(src))
                self.assert_ice(res, "V1", "check_ok", src)

    def test_verify_report_fails_and_never_emits_passed(self) -> None:
        proj_dir = self.scratch / "verify_proj"
        proj_dir.mkdir()
        app_sal = proj_dir / "app.sal"
        app_sal.write_text(
            "module verify_proj;\n"
            "#[req(\"R-01\")]\n"
            "export fn dose(x: i32) -> i32 { x + 1 }\n\n"
            "#[verifies(\"R-01\")]\n"
            "#[test]\n"
            "fn check_dose() {\n"
            "    assert(dose(1) == 2);\n"
            "}\n\n"
            "fn main() {\n"
            "    io::println(dose(1));\n"
            "}\n",
            encoding="utf-8",
        )
        reqs = proj_dir / "reqs.txt"
        reqs.write_text("R-01\n", encoding="utf-8")
        proj = proj_dir / "app.salproj"
        proj.write_text('entry "app.sal";\nchecks "app.sal";\nrequirements "reqs.txt";\n', encoding="utf-8")

        app_bin = proj_dir / "app_rel"
        built = subprocess.run(
            [str(SALUS), "build", "--release", "-o", str(app_bin), str(proj)],
            cwd=str(ROOT), capture_output=True, text=True, timeout=120,
        )
        self.assertEqual(built.returncode, 0, built.stderr)

        rep_no_bin = proj_dir / "rep_no_bin"
        r1 = self.run_injected("always", "verify", "--report", str(rep_no_bin), str(proj))
        self.assert_ice(r1, "V1", "main", app_sal)
        self.assertFalse((rep_no_bin / "verification-report.json").exists())

        rep_with_bin = proj_dir / "rep_with_bin"
        r2 = self.run_injected("always", "verify", "--binary", str(app_bin), "--report", str(rep_with_bin), str(proj))
        self.assert_ice(r2, "V1", "main", app_sal)
        self.assertFalse((rep_with_bin / "verification-report.json").exists())

        rep_nth2 = proj_dir / "rep_nth2"
        r3 = self.run_injected("nth:2", "verify", "--binary", str(app_bin), "--report", str(rep_nth2), str(proj))
        self.assert_ice(r3, "V1", "check_dose", app_sal)
        self.assertFalse((rep_nth2 / "verification-report.json").exists())

    def test_coverage_matrix_and_provenance_fail(self) -> None:
        cov_sal = self.scratch / "cov_case.sal"
        cov_sal.write_text(
            "module cov_case;\n"
            "#[req(\"R-01\")]\n"
            "export fn f(x: i32) -> i32 {\n"
            "    if x > 0 { 1 } else { 0 }\n"
            "}\n"
            "#[verifies(\"R-01\")]\n"
            "#[test]\n"
            "fn check_f() {\n"
            "    assert(f(1) == 1);\n"
            "}\n"
            "fn main() {\n"
            "    io::println(f(1));\n"
            "}\n",
            encoding="utf-8",
        )
        r_low = self.run_injected("always", "coverage-matrix", "--json", str(cov_sal))
        self.assert_ice(r_low, "V1", "main", cov_sal)
        self.assertEqual(r_low.stdout, "")

        # Verify mir::run failures inside coverage-matrix test execution loop are never swallowed.
        r_run = self.run_injected("entry_run", "coverage-matrix", "--json", str(cov_sal))
        self.assert_ice(r_run, "V_ENTRY", "check_f", cov_sal)
        self.assertEqual(r_run.stdout, "")

        app_bin = self.scratch / "cov_bin"
        built = subprocess.run(
            [str(SALUS), "build", "--release", "-o", str(app_bin), str(cov_sal)],
            cwd=str(ROOT), capture_output=True, text=True, timeout=120,
        )
        self.assertEqual(built.returncode, 0, built.stderr)
        r_prov = self.run_injected("always", "provenance", "-b", str(app_bin), "--json", str(cov_sal))
        self.assert_ice(r_prov, "V1", "main", cov_sal)
        self.assertEqual(r_prov.stdout, "")

    def test_native_repl_all_paths_fail(self) -> None:
        mod_a = self.scratch / "repl_a.sal"
        mod_a.write_text("module repl_a;\nexport fn add1(x: i32) -> i32 { x + 1 }\n", encoding="utf-8")
        mod_b = self.scratch / "repl_b.sal"
        mod_b.write_text("module repl_b;\nexport fn bad_reload_target() -> i32 { 7 }\n", encoding="utf-8")

        # 1. Initial load failure.
        r_init = self.run_injected("always", "repl", "--engine", "native", str(mod_a), input_text=":quit\n")
        self.assert_ice(r_init, "V1", "add1", mod_a)

        # 2. :reload failure (nth:2 after initial build completes).
        mod_reload = self.scratch / "repl_reload.sal"
        mod_reload.write_text("module repl_reload;\nexport fn add1(x: i32) -> i32 { x + 1 }\n", encoding="utf-8")
        with subprocess.Popen(
            [str(self.inject_bin), "repl", "--engine", "native", str(mod_reload)],
            cwd=str(ROOT),
            env=dict(os.environ, SALUS_TEST_INJECT_MIR_VIOLATION="nth:2"),
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        ) as child:
            try:
                assert child.stdin is not None and child.stdout is not None
                child.stdin.write(b"add1(2)\n")
                child.stdin.flush()
                line = child.stdout.readline().decode("utf-8", "replace")
                self.assertEqual(line, "3\n")
                mod_reload.write_text("module repl_reload;\nexport fn add1(x: i32) -> i32 { x + 2 }\n", encoding="utf-8")
                child.stdin.write(b":reload\n")
                child.stdin.flush()
                out, err = child.communicate(timeout=15)
                res = subprocess.CompletedProcess(child.args, child.returncode, out.decode("utf-8"), err.decode("utf-8"))
                self.assert_ice(res, "V1", "add1", mod_reload)
                self.assertNotIn("previous native module kept", res.stderr)
            finally:
                if child.poll() is None:
                    child.kill()

        # 3. :load failure.
        r_load = self.run_injected(
            "fn:bad_reload_target", "repl", "--engine", "native", str(mod_a),
            input_text=f":load {mod_b}\n",
        )
        self.assert_ice(r_load, "V1", "bad_reload_target", mod_b)
        self.assertNotIn("previous session kept", r_load.stderr)

        # 4. Cell evaluation failure.
        r_cell = self.run_injected(
            "repl_cell", "repl", "--engine", "native", str(mod_a),
            input_text="1 + 2\n",
        )
        self.assert_ice(r_cell, "V1", None, "cell")
        self.assertNotIn("cannot compile or load the native cell", r_cell.stderr)

        # 5. :type failure.
        r_type = self.run_injected(
            "repl_cell", "repl", "--engine", "native", str(mod_a),
            input_text=":type 1 + 2\n",
        )
        self.assert_ice(r_type, "V1", None, "cell")


if __name__ == "__main__":
    unittest.main(argv=UNITTEST_ARGV)
