"""3-engine acceptance tests for Vec index assignment, text::* helpers, fmt --write, and salus new."""
from pathlib import Path
import json
import os
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"


VEC_AND_TEXT_PROGRAM = """module ergonomics_demo;

export fn main() {
    var nums = Vec::<i32>::new();
    nums.push(10);
    nums.push(20);
    nums.push(30);
    nums[1] = 99;
    nums[2] += 5;
    io::println(f"nums={nums[0]},{nums[1]},{nums[2]}");

    var names = Vec::<String>::new();
    names.push(String::from("alpha"));
    names.push(String::from("beta"));
    names[0] = String::from("omega");
    io::println(f"names={names[0]},{names[1]}");

    let raw = "  MSH|^~\\\\&|HIS|HOSP  \\r\\n";
    let trimmed = text::trim(raw);
    io::println(f"trimmed={trimmed}");
    io::println(f"has_his={text::contains(trimmed, "HIS")}");
    io::println(f"starts_msh={text::starts_with(trimmed, "MSH|")}");
    io::println(f"ends_hosp={text::ends_with(trimmed, "HOSP")}");
    io::println(f"replaced={text::replace("a-b-a", "a", "X")}");
    io::println(f"p32_ok={text::parse_i32_ok("-42")} p32_bad={text::parse_i32_ok("abc")}");
    io::println(f"p32_val={text::parse_i32("-42")}");
    io::println(f"p64_ok={text::parse_i64_ok("9000000000")} p64_val={text::parse_i64("9000000000")}");
}
"""

IMMUTABLE_VEC_PROGRAM = """module imm_vec;

export fn main() {
    let nums = Vec::<i32>::new();
    nums[0] = 1;
}
"""

OOB_VEC_SET_PROGRAM = """module oob_vec;

export fn main() {
    var nums = Vec::<i32>::new();
    nums.push(1);
    nums[5] = 2;
}
"""


class ErgonomicsTextDxTest(unittest.TestCase):
    EXPECTED = (
        "nums=10,99,35\n"
        "names=omega,beta\n"
        "trimmed=MSH|^~\\&|HIS|HOSP\n"
        "has_his=true\n"
        "starts_msh=true\n"
        "ends_hosp=true\n"
        "replaced=X-b-X\n"
        "p32_ok=true p32_bad=false\n"
        "p32_val=-42\n"
        "p64_ok=true p64_val=9000000000\n"
    )

    def test_three_engines_vec_set_and_text_helpers(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "ergonomics.sal"
            src.write_text(VEC_AND_TEXT_PROGRAM, encoding="utf-8")

            for engine in ("ast", "mir"):
                res = subprocess.run(
                    [str(BINARY), "run", "--engine", engine, str(src)],
                    cwd=ROOT, text=True, capture_output=True, check=False,
                )
                self.assertEqual(res.returncode, 0, res.stderr)
                self.assertEqual(res.stdout, self.EXPECTED)

            exe = Path(tmp) / "ergonomics_native"
            built = subprocess.run(
                [str(BINARY), "build", "-o", str(exe), str(src)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(built.returncode, 0, built.stderr)
            nat = subprocess.run([str(exe)], cwd=ROOT, text=True, capture_output=True, check=False)
            self.assertEqual(nat.returncode, 0, nat.stderr)
            self.assertEqual(nat.stdout, self.EXPECTED)

    def test_vec_set_safety_checks(self):
        with tempfile.TemporaryDirectory() as tmp:
            imm = Path(tmp) / "imm.sal"
            imm.write_text(IMMUTABLE_VEC_PROGRAM, encoding="utf-8")
            chk = subprocess.run(
                [str(BINARY), "check", str(imm)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(chk.returncode, 1)
            self.assertIn("[E_TYPE]", chk.stderr)

            oob = Path(tmp) / "oob.sal"
            oob.write_text(OOB_VEC_SET_PROGRAM, encoding="utf-8")
            for engine in ("ast", "mir"):
                res = subprocess.run(
                    [str(BINARY), "run", "--engine", engine, str(oob)],
                    cwd=ROOT, text=True, capture_output=True, check=False,
                )
                self.assertEqual(res.returncode, 1)
                self.assertIn("Vec index out of bounds", res.stderr)

    def test_fmt_write_and_salus_new(self):
        with tempfile.TemporaryDirectory() as tmp:
            messy = Path(tmp) / "messy.sal"
            messy.write_text("module demo;\nexport fn main() {\nlet x=1+2;\nio::println(x);\n}\n", encoding="utf-8")

            bad = subprocess.run(
                [str(BINARY), "fmt", "--write", "--stdin"],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(bad.returncode, 2)

            w = subprocess.run(
                [str(BINARY), "fmt", "--write", str(messy)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(w.returncode, 0, w.stderr)

            chk = subprocess.run(
                [str(BINARY), "fmt", "--check", str(messy)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(chk.returncode, 0, chk.stderr)

            proj_dir = Path(tmp) / "my-cli-app"
            created = subprocess.run(
                [str(BINARY), "new", str(proj_dir)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(created.returncode, 0, created.stderr)

            dup = subprocess.run(
                [str(BINARY), "new", str(proj_dir)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(dup.returncode, 2)

            salproj = proj_dir / "my_cli_app.salproj"
            self.assertTrue(salproj.exists())
            ver = subprocess.run(
                [str(BINARY), "verify", str(salproj)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(ver.returncode, 0, ver.stderr)
            ran = subprocess.run(
                [str(BINARY), "run", str(salproj)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(ran.returncode, 0, ran.stderr)
            self.assertEqual(ran.stdout, "Hello, Salus!\n")

    def test_salus_new_templates_include_verified_checks_and_traceability(self):
        with tempfile.TemporaryDirectory() as tmp:
            for tmpl, expect_checks in (("minimal", False), ("service", True), ("gateway", True)):
                with self.subTest(template=tmpl):
                    proj_dir = Path(tmp) / f"app-{tmpl}"
                    mod_name = f"app_{tmpl}"
                    created = subprocess.run(
                        [str(BINARY), "new", "--template", tmpl, str(proj_dir)],
                        cwd=ROOT, text=True, capture_output=True, check=False,
                    )
                    self.assertEqual(created.returncode, 0, created.stderr)
                    salproj = proj_dir / f"{mod_name}.salproj"
                    self.assertTrue(salproj.exists())
                    manifest = salproj.read_text(encoding="utf-8")
                    if expect_checks:
                        self.assertIn('checks "checks";', manifest)
                        self.assertTrue((proj_dir / "checks/core.sal").exists())
                        self.assertTrue((proj_dir / "checks/core_test.sal").exists())
                    for cmd in ("verify", "trace", "test"):
                        res = subprocess.run(
                            [str(BINARY), cmd, str(salproj)],
                            cwd=ROOT, text=True, capture_output=True, check=False,
                        )
                        self.assertEqual(res.returncode, 0, res.stderr or res.stdout)
                    chk = subprocess.run(
                        [str(BINARY), "check", str(proj_dir / "main.sal")],
                        cwd=ROOT, text=True, capture_output=True, check=False,
                    )
                    self.assertEqual(chk.returncode, 0, chk.stderr)

    def test_debug_structured_locals_and_show_strings_protect_phi(self):
        program = """module dbg_struct;
struct Pair { count: i32; note: str; }
struct Empty {}
enum Err { Bad }
enum Mode { Idle, Active(i32), Named { code: u32 } }
fn main() {
    let big: i64 = 9000000001;
    let small: u32 = 42;
    let ratio: f32 = 1.5;
    let span: Range<i32> = 1..5;
    let pair = Pair { count: 7, note: "PAIR-CANARY" };
    let empty = Empty {};
    let mode_a = Mode::Active(9);
    let mode_n = Mode::Named { code: 12 };
    let opt: Option<i32> = Option::Some(11);
    let res: Result<i32, Err> = Result::Ok(13);
    let tup = (3, "TUP-CANARY");
    var vec = Vec::<i32>::new();
    vec.push(21);
    vec.push(22);
    let arr: [i32; 2] = [31, 32];
    let shared = Arc::new(Pair { count: 55, note: "ARC-CANARY" });
    let label: str = "PLAIN-CANARY";
    let phi = Phi::new("PHI-CANARY");
    io::println(small);
    let _used = match res { Result::Ok(v) => v, Result::Err(_) => 0 };
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "dbg_struct.sal"
            src.write_text(program, encoding="utf-8")

            masked = subprocess.run([str(BINARY), "debug", str(src)], input="b 25\nc\nlocals\nc\n",
                                    capture_output=True, text=True, timeout=10)
            self.assertEqual((masked.returncode, masked.stdout), (0, "42\n"), masked)
            for expected in (
                "big: i64 = 9000000001",
                "small: u32 = 42",
                "ratio: f32 = 1.5",
                "span: Range<i32> = 1..5",
                "pair: Pair = Pair { count: 7, note: <masked> }",
                "empty: Empty = <opaque>",
                "mode_a: Mode = Mode::Active(9)",
                "mode_n: Mode = Mode::Named { code: 12 }",
                "opt: Option<i32> = Option<i32>::Some(11)",
                "res: Result<i32, Err> = Result<i32, Err>::Ok(13)",
                "vec: Vec<i32> = Vec(len=2) [21, 22]",
                "arr: [i32; 2] = [31, 32]",
                "shared: Arc<Pair> = Arc(Pair { count: 55, note: <masked> })",
                "label: str = <masked>",
                "phi: Phi<str> = <masked>",
            ):
                self.assertIn(expected, masked.stderr)
            for canary in ("PAIR-CANARY", "TUP-CANARY", "ARC-CANARY", "PLAIN-CANARY", "PHI-CANARY"):
                self.assertNotIn(canary, masked.stderr)

            shown = subprocess.run([str(BINARY), "debug", "--show-strings", str(src)],
                                   input="b 25\nc\nlocals\nc\n", capture_output=True, text=True, timeout=10)
            self.assertEqual((shown.returncode, shown.stdout), (0, "42\n"), shown)
            self.assertIn('pair: Pair = Pair { count: 7, note: "PAIR-CANARY" }', shown.stderr)
            self.assertIn('(3, "TUP-CANARY")', shown.stderr)
            self.assertIn('shared: Arc<Pair> = Arc(Pair { count: 55, note: "ARC-CANARY" })', shown.stderr)
            self.assertIn('label: str = "PLAIN-CANARY"', shown.stderr)
            self.assertIn("phi: Phi<str> = <masked>", shown.stderr)
            self.assertNotIn("PHI-CANARY", shown.stderr)

            rec_conflict = subprocess.run(
                [str(BINARY), "debug", "--show-strings", "--record", str(src.with_suffix(".salrec")), str(src)],
                capture_output=True, text=True, timeout=10,
            )
            self.assertEqual(rec_conflict.returncode, 2)

            if os.name == "posix":
                import fcntl

                def lifted():
                    r, w = os.pipe()
                    mr = fcntl.fcntl(r, fcntl.F_DUPFD_CLOEXEC, 32)
                    mw = fcntl.fcntl(w, fcntl.F_DUPFD_CLOEXEC, 32)
                    os.close(r)
                    os.close(w)
                    return mr, mw

                (in_r, in_w), (out_r, out_w), (err_r, err_w), (cmd_r, cmd_w), (ev_r, ev_w) = (lifted() for _ in range(5))
                actions = [(os.POSIX_SPAWN_DUP2, fd, idx) for idx, fd in enumerate((in_r, out_w, err_w, cmd_r, ev_w))]
                pid = os.posix_spawn(str(BINARY), [str(BINARY), "debug", "--editor", "--show-strings", str(src)],
                                     dict(os.environ), file_actions=actions)
                for fd in (in_r, out_w, err_w, cmd_r, ev_w):
                    os.close(fd)
                os.close(in_w)
                buf = b""

                def next_event():
                    nonlocal buf
                    while b"\n" not in buf:
                        chunk = os.read(ev_r, 4096)
                        if not chunk:
                            return None
                        buf += chunk
                    line, buf = buf.split(b"\n", 1)
                    return json.loads(line.decode("utf-8"))

                try:
                    self.assertEqual(next_event()["event"], "ready")
                    os.write(cmd_w, b"go\n")
                    while True:
                        ev = next_event()
                        self.assertIsNotNone(ev)
                        if ev["event"] == "site" and ev.get("line") == 25:
                            break
                        if ev["event"] in ("site", "panic", "data"):
                            os.write(cmd_w, b"go\n")
                    os.write(cmd_w, b"stack\n")
                    stack = next_event()
                    self.assertEqual(stack["event"], "stack")
                    by_name = {loc["name"]: loc for loc in stack["frames"][0]["locals"]}
                    self.assertEqual(by_name["phi"]["value"], "<masked>")
                    self.assertNotIn("PHI-CANARY", json.dumps(stack))
                    self.assertEqual(by_name["label"]["value"], '"PLAIN-CANARY"')
                    self.assertTrue(by_name["pair"]["children"])
                    self.assertEqual(by_name["vec"]["children"][0]["name"], "[0]")
                    self.assertEqual(by_name["vec"]["children"][0]["value"], "21")
                    os.write(cmd_w, b"go\n")
                    while True:
                        ev = next_event()
                        if ev is None:
                            break
                        if ev["event"] in ("site", "panic", "data"):
                            os.write(cmd_w, b"go\n")
                finally:
                    os.close(cmd_w)
                    os.close(ev_r)
                    os.close(out_r)
                    os.close(err_r)
                _, status = os.waitpid(pid, 0)
                self.assertEqual(os.waitstatus_to_exitcode(status), 0)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
