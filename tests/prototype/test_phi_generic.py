"""3-engine tests for #46: generic Phi<T> structured protected values and audited .reveal()."""
from __future__ import annotations

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(sys.argv[1]) if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else ROOT / "compiler/prototype/build/salus"


def run_salus(*args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run([str(SALUS), *args], text=True, capture_output=True, check=False)


class TestGenericPhi(unittest.TestCase):
    def test_structured_phi_and_audited_reveal_3_engines(self) -> None:
        src = """module clinic.phi_generic;

struct PersonName {
    family: str;
    given: str;
}

struct Patient {
    name: Phi<PersonName>;
    birth_year: Phi<i32>;
    note: Phi<str>;
}

fn accept_protected(n: Phi<PersonName>, y: Phi<i32>) -> i32 {
    let raw_name: PersonName = n.reveal("treatment-display");
    let raw_year: i32 = y.reveal("age-calculation");
    io::println(raw_name.family);
    raw_year
}

fn main() -> i32 {
    let p = Patient {
        name: Phi::<PersonName>::new(PersonName { family: "SYN-KIM", given: "MIN" }),
        birth_year: Phi::new(1985),
        note: Phi::new("SYN-NOTE"),
    };
    let yr = accept_protected(p.name, p.birth_year);
    let text_note: str = p.note.reveal("chart-review");
    io::println(f"{yr}:{text_note}");
    0
}
"""
        with tempfile.TemporaryDirectory() as td:
            f = Path(td) / "main.sal"
            f.write_text(src, encoding="utf-8")

            r_check = run_salus("check", str(f))
            self.assertEqual(r_check.returncode, 0, r_check.stderr)

            expected_out = "SYN-KIM\n1985:SYN-NOTE\n"
            expected_audit = "audit:treatment-display\naudit:age-calculation\naudit:chart-review\n"

            r_ast = run_salus("run", str(f))
            self.assertEqual(r_ast.returncode, 0, r_ast.stderr)
            self.assertEqual(r_ast.stdout, expected_out)
            self.assertEqual(r_ast.stderr, expected_audit)

            r_mir = run_salus("run", "--engine", "mir", str(f))
            self.assertEqual(r_mir.returncode, 0, r_mir.stderr)
            self.assertEqual(r_mir.stdout, expected_out)
            self.assertEqual(r_mir.stderr, expected_audit)

            bin_path = Path(td) / "app"
            r_build = run_salus("build", "-o", str(bin_path), str(f))
            self.assertEqual(r_build.returncode, 0, r_build.stderr)
            r_nat = subprocess.run([str(bin_path)], text=True, capture_output=True, check=False)
            self.assertEqual(r_nat.returncode, 0, r_nat.stderr)
            self.assertEqual(r_nat.stdout, expected_out)
            self.assertEqual(r_nat.stderr, expected_audit)

    def test_structured_phi_leak_prevention(self) -> None:
        cases = [
            (
                "f-string leak on Phi<i32>",
                "let y: Phi<i32> = Phi::new(1990); io::println(f\"{y}\");",
            ),
            (
                "arithmetic leak on Phi<i32>",
                "let y: Phi<i32> = Phi::new(1990); let z = y + 1;",
            ),
            (
                "comparison leak on Phi<i32>",
                "let a: Phi<i32> = Phi::new(1); let b: Phi<i32> = Phi::new(2); let c = a == b;",
            ),
            (
                "passing Phi<i32> to unprotected i32 param",
                "let y: Phi<i32> = Phi::new(1990); let x: i32 = y;",
            ),
            (
                "passing Phi<str> as reveal audit reason",
                "let s: Phi<str> = Phi::new(\"SYN\"); let r: Phi<str> = Phi::new(\"SECRET\"); let x = s.reveal(r);",
            ),
        ]
        for label, body in cases:
            with self.subTest(label):
                src = f"module clinic.leak;\nfn main() {{\n    {body}\n}}\n"
                with tempfile.TemporaryDirectory() as td:
                    f = Path(td) / "main.sal"
                    f.write_text(src, encoding="utf-8")
                    r = run_salus("check", str(f))
                    self.assertNotEqual(r.returncode, 0)
                    self.assertIn("[E_PHI]", r.stderr)

    def test_reject_void_and_nested_phi(self) -> None:
        for decl in ("fn f(x: Phi<void>) {}", "fn f(x: Phi<Phi<i32>>) {}"):
            with self.subTest(decl):
                src = f"module clinic.bad_phi;\n{decl}\nfn main() {{}}\n"
                with tempfile.TemporaryDirectory() as td:
                    f = Path(td) / "main.sal"
                    f.write_text(src, encoding="utf-8")
                    r = run_salus("check", str(f))
                    self.assertNotEqual(r.returncode, 0)
                    self.assertIn("[E_SYNTAX]", r.stderr)

    def test_phi_owned_struct_move_semantics(self) -> None:
        src = """module clinic.phi_move;

struct Name {
    family: str;
    ~Name() { trace::audit("drop-name"); }
}

fn main() {
    let n: Phi<Name> = Phi::new(Name { family: "SYN" });
    let a = n;
    let b = n;
}
"""
        with tempfile.TemporaryDirectory() as td:
            f = Path(td) / "main.sal"
            f.write_text(src, encoding="utf-8")
            r = run_salus("check", str(f))
            self.assertNotEqual(r.returncode, 0)
            self.assertIn("[E_MOVE]", r.stderr)

    def test_raw_pointers_and_extern_c_reject_protected_and_range_types(self) -> None:
        cases = [
            ("*const Phi<str>", "extern \"C\" { fn f(p: *const Phi<str>); }", "[E_PHI]"),
            ("*mut Phi<i32>", "extern \"C\" { fn f(p: *mut Phi<i32>); }", "[E_PHI]"),
            ("*const *const Phi<str>", "extern \"C\" { fn f(p: *const *const Phi<str>); }", "[E_PHI]"),
            ("Option<*const Phi<str>>", "struct S { p: Option<*const Phi<str>>; }", "[E_PHI]"),
            ("struct with Phi behind ptr", "struct S { v: Phi<str>; }\nextern \"C\" { fn f(p: *const S); }", "[E_PHI]"),
            ("extern Phi param", "extern \"C\" { fn f(p: Phi<i32>); }", "[E_PHI]"),
            ("extern Range return", "type Dose = i32 in 1..=100;\nextern \"C\" { fn f() -> Dose; }", "[E_TYPE]"),
        ]
        for label, decl, code in cases:
            with self.subTest(label):
                with tempfile.TemporaryDirectory() as td:
                    f = Path(td) / "main.sal"
                    f.write_text(f"module clinic.sealing;\n{decl}\nfn main() {{}}\n", encoding="utf-8")
                    r = run_salus("check", str(f))
                    self.assertNotEqual(r.returncode, 0, r.stderr)
                    self.assertIn(code, r.stderr)

    def test_repl_and_debugger_mask_numeric_phi_and_phi_map_frames(self) -> None:
        src = """module clinic.masking;

fn helper(v: i32) -> i32 {
    let doubled = v * 2;
    doubled + 1
}

fn main() {
    let id: Phi<i32> = Phi::new(424242);
    let mapped = id.map(|x| helper(x));
    io::println(mapped.reveal("audit-check"));
}
"""
        with tempfile.TemporaryDirectory() as td:
            f = Path(td) / "main.sal"
            f.write_text(src, encoding="utf-8")

            repl_cmds = "let p: Phi<i32> = Phi::new(987654);\np\nlet arr = [Phi::new(\"SYN\"), Phi::new(\"SYN\")];\narr\n"
            for engine in ("ast", "native"):
                with self.subTest(repl_engine=engine):
                    cmd = [str(SALUS), "repl"]
                    if engine == "native":
                        cmd += ["--engine", "native"]
                    cmd.append(str(f))
                    r = subprocess.run(cmd, input=repl_cmds, text=True, capture_output=True, check=False)
                    self.assertEqual(r.returncode, 0, r.stderr)
                    self.assertIn("<masked>\n", r.stdout)
                    self.assertIn("<[Phi<str>; 2]>\n", r.stdout)
                    self.assertNotIn("987654", r.stdout)

            # Debugger must mask Phi<i32> and scalars in Phi.map + helper(), and reject conditions on masked locals
            dbg = subprocess.run(
                [str(SALUS), "debug", str(f)],
                input="b 5\nb 10\nc\nlocals\nb 10 if id > 0\nc\nlocals\nc\nlocals\nb 5 if doubled > 0\nc\nq\n",
                text=True, capture_output=True, check=False,
            )
            self.assertEqual(dbg.returncode, 0, dbg.stderr)
            self.assertNotIn("424242", dbg.stderr)
            self.assertIn("  id: Phi<i32> = <masked>", dbg.stderr)
            self.assertIn("  doubled: i32 = <masked>", dbg.stderr)
            self.assertIn("only bool, i32 and f64 locals", dbg.stderr)

    def test_native_extern_c_nonfinite_float_traps_at_runtime(self) -> None:
        src = """module clinic.ffi_nan;
extern "C" { fn sneaky_nan() -> f64; }
fn main() {
    let x: f64 = #[safety("test trap")] unsafe { sneaky_nan() };
    io::println(x);
}
"""
        c_src = "#include <math.h>\ndouble sneaky_nan(void) { return NAN; }\n"
        with tempfile.TemporaryDirectory() as td:
            p = Path(td)
            f = p / "main.sal"
            ll_file = p / "main.ll"
            c_file = p / "sneaky.c"
            obj_file = p / "sneaky.o"
            bin_file = p / "app"
            f.write_text(src, encoding="utf-8")
            c_file.write_text(c_src, encoding="utf-8")
            cc = subprocess.run(["clang", "-c", str(c_file), "-o", str(obj_file)], capture_output=True, text=True)
            self.assertEqual(cc.returncode, 0, cc.stderr)
            emit = run_salus("emit-llvm", str(f))
            self.assertEqual(emit.returncode, 0, emit.stderr)
            ll_file.write_text(emit.stdout, encoding="utf-8")
            rt_lib = SALUS.parent / "libsalus_rt.a"
            link_cmd = [
                "clang++", "-pthread", "-Wno-override-module",
                str(ll_file), str(obj_file), str(rt_lib), "-o", str(bin_file),
            ]
            if sys.platform.startswith("linux"):
                link_cmd.append("-ldl")
            link = subprocess.run(link_cmd, capture_output=True, text=True)
            self.assertEqual(link.returncode, 0, link.stderr)
            run = subprocess.run([str(bin_file)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 1)
            self.assertIn("[E_RUNTIME]", run.stderr)
            self.assertIn("non-finite", run.stderr)

    def test_phi_reveal_rejects_empty_and_blank_reasons_compile_and_3_engines(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p = Path(td)
            for idx, lit in enumerate(('""', '" \\t\\r\\n"')):
                f_bad = p / f"bad_lit_{idx}.sal"
                f_bad.write_text(
                    "module clinic.phi_empty;\n"
                    f"fn main() {{ let x: Phi<str> = Phi::new(\"SYN\"); let _ = x.reveal({lit}); }}\n",
                    encoding="utf-8",
                )
                r_chk = run_salus("check", str(f_bad))
                self.assertEqual(r_chk.returncode, 1, lit)
                self.assertIn("[E_PHI]", r_chk.stderr, lit)
                self.assertIn("[CL-10]", r_chk.stderr, lit)

            dyn_src = (
                "module clinic.phi_dyn_blank;\n"
                "fn main() {\n"
                "    let x: Phi<str> = Phi::new(\"SYN-SECRET\");\n"
                "    let reason: str = if true { \"  \\t\\n\" } else { \"audit-ok\" };\n"
                "    let _ = x.reveal(reason);\n"
                "}\n"
            )
            f_dyn = p / "dyn_blank.sal"
            f_dyn.write_text(dyn_src, encoding="utf-8")
            self.assertEqual(run_salus("check", str(f_dyn)).returncode, 0)

            for engine in ("ast", "mir"):
                r = run_salus("run", "--engine", engine, str(f_dyn))
                self.assertNotEqual(r.returncode, 0, engine)
                self.assertIn("[E_RUNTIME]", r.stderr, engine)
                self.assertIn("[CL-10]", r.stderr, engine)
                self.assertNotIn("audit:", r.stderr, engine)

            bin_dyn = p / "app_dyn"
            r_bld = run_salus("build", "-o", str(bin_dyn), str(f_dyn))
            self.assertEqual(r_bld.returncode, 0, r_bld.stderr)
            r_nat = subprocess.run([str(bin_dyn)], text=True, capture_output=True, check=False)
            self.assertNotEqual(r_nat.returncode, 0)
            self.assertIn("[E_RUNTIME]", r_nat.stderr)
            self.assertIn("[CL-10]", r_nat.stderr)
            self.assertNotIn("audit:", r_nat.stderr)

            # trace::audit("") must remain permitted across all 3 engines.
            f_trace = p / "trace_empty.sal"
            f_trace.write_text("module clinic.trace_ok;\nfn main() { trace::audit(\"\"); }\n", encoding="utf-8")
            for engine in ("ast", "mir"):
                r_tr = run_salus("run", "--engine", engine, str(f_trace))
                self.assertEqual(r_tr.returncode, 0, f"{engine}: {r_tr.stderr}")
                self.assertEqual(r_tr.stderr, "audit:\n", engine)
            bin_trace = p / "app_trace"
            self.assertEqual(run_salus("build", "-o", str(bin_trace), str(f_trace)).returncode, 0)
            r_tr_nat = subprocess.run([str(bin_trace)], text=True, capture_output=True, check=False)
            self.assertEqual(r_tr_nat.returncode, 0, r_tr_nat.stderr)
            self.assertEqual(r_tr_nat.stderr, "audit:\n")

    def test_nested_generics_and_owned_phi_move_safety_three_engines(self) -> None:
        src = """module clinic.nested_phi;

struct Bundle {
    items: Phi<Vec<i32>>;
    opt: Phi<Option<i32>>;
}

fn first_or_zero<T>(xs: Vec<i32>) -> i32 {
    if xs.is_empty() { 0 } else { xs[0] }
}

fn main() -> i32 {
    var v: Vec<i32> = Vec::<i32>::new();
    v.push(42);
    v.push(9);
    let b = Bundle {
        items: Phi::<Vec<i32>>::new(v),
        opt: Phi::<Option<i32>>::new(Some(7)),
    };
    let revealed_vec: Vec<i32> = b.items.reveal("inspect-vec");
    let total = first_or_zero::<Vec<i32>>(revealed_vec);
    let revealed_opt: Option<i32> = b.opt.reveal("inspect-opt");
    let ov = revealed_opt ?? 0;
    io::println(f"{total}:{ov}");
    0
}
"""
        with tempfile.TemporaryDirectory() as td:
            f = Path(td) / "main.sal"
            f.write_text(src, encoding="utf-8")
            self.assertEqual(run_salus("check", str(f)).returncode, 0)
            expected_out = "42:7\n"
            expected_audit = "audit:inspect-vec\naudit:inspect-opt\n"
            for engine in ("ast", "mir"):
                r = run_salus("run", "--engine", engine, str(f))
                self.assertEqual(r.returncode, 0, f"{engine}: {r.stderr}")
                self.assertEqual(r.stdout, expected_out)
                self.assertEqual(r.stderr, expected_audit)
            bin_path = Path(td) / "app"
            b = run_salus("build", "-o", str(bin_path), str(f))
            self.assertEqual(b.returncode, 0, b.stderr)
            r_nat = subprocess.run([str(bin_path)], text=True, capture_output=True, check=False)
            self.assertEqual(r_nat.returncode, 0, r_nat.stderr)
            self.assertEqual(r_nat.stdout, expected_out)
            self.assertEqual(r_nat.stderr, expected_audit)

    def test_owned_phi_use_after_reveal_and_borrowed_move_rejected(self) -> None:
        cases = [
            (
                "use_after_reveal_owned_phi",
                "module m;\n"
                "fn main() {\n"
                "    let p: Phi<Vec<i32>> = Phi::<Vec<i32>>::new(Vec::<i32>::new());\n"
                "    let _a = p.reveal(\"reveal-one\");\n"
                "    let _b = p.reveal(\"reveal-two\");\n"
                "}\n",
                "[E_MOVE]",
            ),
            (
                "use_after_map_owned_phi",
                "module m;\n"
                "fn main() {\n"
                "    let p: Phi<Vec<i32>> = Phi::<Vec<i32>>::new(Vec::<i32>::new());\n"
                "    let _a = p.map(|xs| xs.len());\n"
                "    let _b = p.reveal(\"reveal-two\");\n"
                "}\n",
                "[E_MOVE]",
            ),
            (
                "reveal_owned_phi_from_borrowed_struct",
                "module m;\n"
                "struct Holder { p: Phi<Vec<i32>>; }\n"
                "fn read(h: &Holder) -> i32 {\n"
                "    let v = h.p.reveal(\"reveal-bad\");\n"
                "    v.len()\n"
                "}\n"
                "fn main() {}\n",
                "[E_MOVE]",
            ),
        ]
        with tempfile.TemporaryDirectory() as td:
            for name, code, code_tag in cases:
                with self.subTest(case=name):
                    f = Path(td) / f"{name}.sal"
                    f.write_text(code, encoding="utf-8")
                    r = run_salus("check", str(f))
                    self.assertEqual(r.returncode, 1, f"{name}: {r.stderr}")
                    self.assertIn(code_tag, r.stderr)


class TestPhiRevealPolicyAndAuditSink(unittest.TestCase):
    def _salus_bin(self) -> Path:
        import os

        return Path(
            os.environ.get("SALUS_BIN")
            or Path(__file__).resolve().parents[2] / "compiler/prototype/build/salus"
        )

    def test_phi_reveal_rejects_short_punctuation_and_control_reasons(self):
        salus = self._salus_bin()
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            bad_literals = [
                ("empty", "\"\""),
                ("spaces", "\"   \""),
                ("too_short", "\"abc\""),
                ("punctuation_only", "\"----\""),
                ("embedded_newline", "\"valid\\nforged\""),
            ]
            for name, lit in bad_literals:
                with self.subTest(lit=name):
                    p = tmp / f"lit_{name}.sal"
                    p.write_text(
                        f"module m;\nfn main() {{ let x: Phi<str> = Phi::new(\"SYN\"); let _ = x.reveal({lit}); }}\n",
                        encoding="utf-8",
                    )
                    res = subprocess.run([str(salus), "check", str(p)], capture_output=True, text=True, check=False)
                    self.assertNotEqual(res.returncode, 0, name)
                    self.assertIn("[E_PHI]", res.stderr, res.stderr)

            dyn = tmp / "dyn_reasons.sal"
            dyn.write_text(
                "module m;\n"
                "fn main() {\n"
                "    let n = text::byte_len(\"probe\");\n"
                "    let r_short = if n > 999 { \"audit-valid-ok\" } else { \"ab\" };\n"
                "    let x: Phi<str> = Phi::new(\"SYN\");\n"
                "    let _ = x.reveal(r_short);\n"
                "}\n",
                encoding="utf-8",
            )
            exe = tmp / "dyn_native"
            build = subprocess.run(
                [str(salus), "build", "-o", str(exe), str(dyn)], capture_output=True, text=True, check=False
            )
            self.assertEqual(build.returncode, 0, build.stderr)
            for label, cmd in (
                ("ast", [str(salus), "run", "--engine", "ast", str(dyn)]),
                ("mir", [str(salus), "run", "--engine", "mir", str(dyn)]),
                ("native", [str(exe)]),
            ):
                with self.subTest(engine=label):
                    res = subprocess.run(cmd, capture_output=True, text=True, check=False)
                    self.assertNotEqual(res.returncode, 0)
                    self.assertIn("4 characters", res.stderr)

    def test_structured_audit_log_chains_sha256_and_fails_closed(self):
        import hashlib
        import json
        import os
        import stat

        salus = self._salus_bin()
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            prog = tmp / "audit_app.sal"
            prog.write_text(
                "module m;\n"
                "fn main() {\n"
                "    let p = Phi::new(\"SYN-MRN\");\n"
                "    trace::audit(\"step-check\");\n"
                "    let shown = p.reveal(\"clinical-review\");\n"
                "    io::println(shown);\n"
                "}\n",
                encoding="utf-8",
            )
            exe = tmp / "audit_native"
            build = subprocess.run(
                [str(salus), "build", "-o", str(exe), str(prog)], capture_output=True, text=True, check=False
            )
            self.assertEqual(build.returncode, 0, build.stderr)

            log_path = tmp / "audit.log"
            env = dict(os.environ)
            env["SALUS_AUDIT_LOG"] = str(log_path)

            for cmd in (
                [str(salus), "run", "--engine", "ast", str(prog)],
                [str(salus), "run", "--engine", "mir", str(prog)],
                [str(exe)],
            ):
                res = subprocess.run(cmd, env=env, capture_output=True, text=True, check=False)
                self.assertEqual((res.returncode, res.stdout), (0, "SYN-MRN\n"), res.stderr)

            self.assertEqual(stat.S_IMODE(log_path.stat().st_mode), 0o600)
            lines = log_path.read_text(encoding="utf-8").splitlines()
            self.assertEqual(len(lines), 6)
            expected_prev = "0" * 64
            for i, line in enumerate(lines, start=1):
                rec = json.loads(line)
                self.assertEqual(rec["seq"], i)
                self.assertEqual(rec["prev"], expected_prev)
                core = json.dumps(
                    {"seq": rec["seq"], "event": rec["event"], "detail": rec["detail"], "prev": rec["prev"]},
                    separators=(",", ":"),
                )
                self.assertEqual(rec["hash"], hashlib.sha256(core.encode("utf-8")).hexdigest())
                expected_prev = rec["hash"]

            raw = bytearray(log_path.read_bytes())
            idx = raw.index(b"clinical-review")
            raw[idx] = ord("X")
            log_path.write_bytes(bytes(raw))

            for label, cmd in (
                ("ast", [str(salus), "run", "--engine", "ast", str(prog)]),
                ("mir", [str(salus), "run", "--engine", "mir", str(prog)]),
                ("native", [str(exe)]),
            ):
                with self.subTest(tamper=label):
                    res = subprocess.run(cmd, env=env, capture_output=True, text=True, check=False)
                    self.assertNotEqual(res.returncode, 0)
                    self.assertIn("hash chain verification failed", res.stderr)

            bad_env = dict(os.environ)
            bad_env["SALUS_AUDIT_LOG"] = str(tmp / "missing_dir" / "audit.log")
            for label, cmd in (
                ("ast", [str(salus), "run", "--engine", "ast", str(prog)]),
                ("mir", [str(salus), "run", "--engine", "mir", str(prog)]),
                ("native", [str(exe)]),
            ):
                with self.subTest(missing_dir=label):
                    res = subprocess.run(cmd, env=bad_env, capture_output=True, text=True, check=False)
                    self.assertNotEqual(res.returncode, 0)
                    self.assertIn("SALUS_AUDIT_LOG", res.stderr)

    def test_phi_string_preserves_move_semantics_and_distinction(self) -> None:
        salus = self._salus_bin()
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            move_src = tmp / "phi_str_move.sal"
            move_src.write_text(
                "module clinic.phi_str_move;\n"
                "fn main() {\n"
                "    let p: Phi<String> = Phi::new(String::from(\"SYN-STR\"));\n"
                "    let a = p;\n"
                "    let b = p;\n"
                "}\n",
                encoding="utf-8",
            )
            r_move = subprocess.run([str(salus), "check", str(move_src)], capture_output=True, text=True, check=False)
            self.assertNotEqual(r_move.returncode, 0)
            self.assertIn("[E_MOVE]", r_move.stderr)

            mismatch_src = tmp / "phi_str_mismatch.sal"
            mismatch_src.write_text(
                "module clinic.phi_str_mismatch;\n"
                "fn take_str(v: Phi<str>) -> str { v.reveal(\"audit-str\") }\n"
                "fn main() {\n"
                "    let p: Phi<String> = Phi::new(String::from(\"SYN-STR\"));\n"
                "    io::println(take_str(p));\n"
                "}\n",
                encoding="utf-8",
            )
            r_mismatch = subprocess.run(
                [str(salus), "check", str(mismatch_src)], capture_output=True, text=True, check=False
            )
            self.assertNotEqual(r_mismatch.returncode, 0)
            self.assertIn("[E_TYPE]", r_mismatch.stderr)

            ok_src = tmp / "phi_str_ok.sal"
            ok_src.write_text(
                "module clinic.phi_str_ok;\n"
                "fn take_str(v: Phi<str>) -> str { v.reveal(\"audit-str\") }\n"
                "fn take_string(v: Phi<String>) -> String { v.reveal(\"audit-string\") }\n"
                "fn main() {\n"
                "    let a: Phi<str> = Phi::new(\"SYN-A\");\n"
                "    let b: Phi<String> = Phi::new(String::from(\"SYN-B\"));\n"
                "    io::println(take_str(a));\n"
                "    io::println(take_string(b));\n"
                "}\n",
                encoding="utf-8",
            )
            exe = tmp / "phi_str_ok"
            bld = subprocess.run([str(salus), "build", "-o", str(exe), str(ok_src)], capture_output=True, text=True, check=False)
            self.assertEqual(bld.returncode, 0, bld.stderr)
            for label, cmd in (
                ("ast", [str(salus), "run", "--engine", "ast", str(ok_src)]),
                ("mir", [str(salus), "run", "--engine", "mir", str(ok_src)]),
                ("native", [str(exe)]),
            ):
                with self.subTest(engine=label):
                    res = subprocess.run(cmd, capture_output=True, text=True, check=False)
                    self.assertEqual(res.returncode, 0, f"{label}: {res.stderr}")
                    self.assertEqual(res.stdout, "SYN-A\nSYN-B\n", f"{label} stdout mismatch")

    def test_phi_reveal_audit_required_env_all_engines(self) -> None:
        import json
        import os

        salus = self._salus_bin()
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            prog = tmp / "phi_req.sal"
            prog.write_text(
                "module m;\n"
                "fn main() {\n"
                "    let p = Phi::new(\"SYN-ENV-PHI\");\n"
                "    let shown = p.reveal(\"clinical-review\");\n"
                "    io::println(shown);\n"
                "}\n",
                encoding="utf-8",
            )
            exe = tmp / "phi_req_native"
            bld = subprocess.run([str(salus), "build", "-o", str(exe), str(prog)], capture_output=True, text=True)
            self.assertEqual(bld.returncode, 0, bld.stderr)

            base_env = dict(os.environ)
            base_env.pop("SALUS_AUDIT_LOG", None)
            base_env["SALUS_AUDIT_REQUIRED"] = "1"

            for log_val in (None, ""):
                for label, cmd in (
                    ("ast", [str(salus), "run", "--engine", "ast", str(prog)]),
                    ("mir", [str(salus), "run", "--engine", "mir", str(prog)]),
                    ("native", [str(exe)]),
                ):
                    with self.subTest(engine=label, log_val=log_val):
                        env = dict(base_env)
                        if log_val is not None:
                            env["SALUS_AUDIT_LOG"] = log_val
                        res = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=30)
                        self.assertNotEqual(res.returncode, 0, f"{label}: expected failure")
                        self.assertEqual(res.stdout, "", f"{label}: PHI leaked on stdout")
                        self.assertIn("SALUS_AUDIT_LOG", res.stderr)
                        self.assertNotIn("audit:clinical-review", res.stderr)
                        self.assertNotIn("SYN-ENV-PHI", res.stdout + res.stderr)

            log_path = tmp / "env_req.jsonl"
            ok_env = dict(base_env, SALUS_AUDIT_LOG=str(log_path))
            for label, cmd in (
                ("ast", [str(salus), "run", "--engine", "ast", str(prog)]),
                ("mir", [str(salus), "run", "--engine", "mir", str(prog)]),
                ("native", [str(exe)]),
            ):
                with self.subTest(engine=label, status="ok"):
                    res = subprocess.run(cmd, env=ok_env, capture_output=True, text=True, timeout=30)
                    self.assertEqual(res.returncode, 0, f"{label}: {res.stderr}")
                    self.assertEqual(res.stdout, "SYN-ENV-PHI\n")
                    self.assertIn("audit:clinical-review\n", res.stderr)
            lines = log_path.read_text(encoding="utf-8").splitlines()
            self.assertEqual(len(lines), 3)
            self.assertEqual([json.loads(ln)["seq"] for ln in lines], [1, 2, 3])

    def test_phi_reveal_audit_modes_run_native_repl_and_release(self) -> None:
        """Modes the tests above do not run. The native REPL differs and is tracked in #656."""
        import json
        import os

        salus = self._salus_bin()
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            prog = tmp / "phi_modes.sal"
            prog.write_text(
                "module m;\n"
                "fn disclose() -> i32 {\n"
                "    let p: Phi<i32> = Phi::new(424242);\n"
                "    p.reveal(\"clinical-review\")\n"
                "}\n"
                "fn main() { io::println(disclose()); }\n",
                encoding="utf-8",
            )
            exe = tmp / "phi_modes_release"
            bld = subprocess.run(
                [str(salus), "build", "--release", "-o", str(exe), str(prog)], capture_output=True, text=True
            )
            self.assertEqual(bld.returncode, 0, bld.stderr)
            modes = (
                ("run-native", [str(salus), "run", "--engine", "native", str(prog)], None),
                ("repl-mir", [str(salus), "repl", str(prog)], "disclose()\n"),
                ("repl-ast", [str(salus), "repl", "--engine", "ast", str(prog)], "disclose()\n"),
                ("release", [str(exe)], None),
            )
            base = {k: v for k, v in os.environ.items() if not k.startswith("SALUS_AUDIT")}
            base["SALUS_AUDIT_REQUIRED"] = "1"

            def run(cmd, cells, log):
                env = base if log is None else dict(base, SALUS_AUDIT_LOG=str(log))
                return subprocess.run(cmd, input=cells, env=env, capture_output=True, text=True, timeout=60)

            for label, cmd, cells in modes:
                log = tmp / f"{label}.jsonl"
                with self.subTest(mode=label, log="valid"):
                    res = run(cmd, cells, log)
                    self.assertEqual((res.returncode, res.stdout), (0, "424242\n"), res.stderr)
                    self.assertIn("audit:clinical-review\n", res.stderr)
                    records = [json.loads(line) for line in log.read_text(encoding="utf-8").splitlines()]
                    self.assertEqual(
                        [(r["seq"], r["event"], r["detail"]) for r in records], [(1, "phi_reveal", "clinical-review")]
                    )
                tampered = tmp / f"{label}-tampered.jsonl"
                tampered.write_bytes(log.read_bytes().replace(b"clinical-review", b"Xlinical-review"))
                for case, bad in (
                    ("unset", None), ("empty", ""), ("unopenable", tmp / "missing_dir" / "a.log"), ("tampered", tampered)
                ):
                    with self.subTest(mode=label, log=case):
                        res = run(cmd, cells, bad)
                        # A REPL reports the failed cell and ends normally at EOF.
                        self.assertEqual(res.returncode, 1 if cells is None else 0, res.stderr)
                        self.assertEqual(res.stdout, "")
                        self.assertIn("[E_RUNTIME]", res.stderr)
                        self.assertNotIn("424242", res.stderr)

    def test_phi_reveal_audit_cached_append_scaling_and_tamper_detection(self) -> None:
        import hashlib
        import json
        import os

        salus = self._salus_bin()
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            prog = tmp / "loop_audit.sal"
            prog.write_text(
                "module m;\n"
                "fn main() {\n"
                "    var i: i32 = 0;\n"
                "    while i < 500 {\n"
                "        let p = Phi::new(\"SYN-LOOP\");\n"
                "        let _ = p.reveal(\"loop-audit-reason\");\n"
                "        i += 1;\n"
                "    }\n"
                "    io::println(i);\n"
                "}\n",
                encoding="utf-8",
            )
            exe = tmp / "loop_audit_native"
            bld = subprocess.run([str(salus), "build", "-o", str(exe), str(prog)], capture_output=True, text=True)
            self.assertEqual(bld.returncode, 0, bld.stderr)

            log_path = tmp / "loop_audit.jsonl"
            env = dict(os.environ, SALUS_AUDIT_LOG=str(log_path))
            res = subprocess.run([str(exe)], env=env, capture_output=True, text=True, timeout=30)
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertEqual(res.stdout, "500\n")

            lines = log_path.read_text(encoding="utf-8").splitlines()
            self.assertEqual(len(lines), 500)
            expected_prev = "0" * 64
            for idx, line in enumerate(lines, start=1):
                rec = json.loads(line)
                self.assertEqual(rec["seq"], idx)
                self.assertEqual(rec["event"], "phi_reveal")
                self.assertEqual(rec["detail"], "loop-audit-reason")
                self.assertEqual(rec["prev"], expected_prev)
                core = json.dumps(
                    {"seq": rec["seq"], "event": rec["event"], "detail": rec["detail"], "prev": rec["prev"]},
                    separators=(",", ":"),
                )
                self.assertEqual(rec["hash"], hashlib.sha256(core.encode("utf-8")).hexdigest())
                expected_prev = rec["hash"]

            one_prog = tmp / "one_audit.sal"
            one_prog.write_text(
                "module m;\n"
                "fn main() {\n"
                "    let p = Phi::new(\"SYN-ONE\");\n"
                "    io::println(p.reveal(\"single-audit-check\"));\n"
                "}\n",
                encoding="utf-8",
            )
            one_exe = tmp / "one_audit_native"
            bld_one = subprocess.run(
                [str(salus), "build", "-o", str(one_exe), str(one_prog)], capture_output=True, text=True
            )
            self.assertEqual(bld_one.returncode, 0, bld_one.stderr)

            # In-place byte tamper in middle record (same file size) must fail verification on next open.
            raw = bytearray(log_path.read_bytes())
            pos = 0
            for _ in range(250):
                pos = raw.index(b"loop-audit-reason", pos) + 1
            raw[pos] = ord("X")
            log_path.write_bytes(bytes(raw))

            tamper_res = subprocess.run([str(one_exe)], env=env, capture_output=True, text=True, timeout=30)
            self.assertNotEqual(tamper_res.returncode, 0)
            self.assertEqual(tamper_res.stdout, "")
            self.assertIn("hash chain verification failed", tamper_res.stderr)

            # Trailing truncation (missing newline) must also fail verification.
            trunc_log = tmp / "trunc_audit.jsonl"
            trunc_env = dict(os.environ, SALUS_AUDIT_LOG=str(trunc_log))
            ok_one = subprocess.run([str(one_exe)], env=trunc_env, capture_output=True, text=True, timeout=30)
            self.assertEqual(ok_one.returncode, 0, ok_one.stderr)
            trunc_bytes = trunc_log.read_bytes()
            trunc_log.write_bytes(trunc_bytes[:-1])
            trunc_res = subprocess.run([str(one_exe)], env=trunc_env, capture_output=True, text=True, timeout=30)
            self.assertNotEqual(trunc_res.returncode, 0)
            self.assertEqual(trunc_res.stdout, "")
            self.assertIn("hash chain verification failed", trunc_res.stderr)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
