"""Tests for #104 (#[allow(plaintext, ...)]), #106 (#[safety("...")] unsafe), and `salus audit` CLI."""
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(sys.argv[1]) if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else ROOT / "compiler/prototype/build/salus"


def run_salus(*args: str, cwd: Path | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(SALUS), *args],
        cwd=str(cwd) if cwd else None,
        text=True,
        capture_output=True,
        check=False,
    )


class TestCompilerAuditAndAllow(unittest.TestCase):
    def test_valid_plaintext_allow_and_unsafe_3_engines(self) -> None:
        src = """module clinic.audit_ok;

fn main() -> i32 {
    #[allow(plaintext, risk = "RC-021", phi = "plaintext-accepted", reason = "Isolated VLAN")]
    let port: i32 = 2576;

    #[allow(plaintext, risk = "RC-022", phi = "no-phi")]
    let health_port: i32 = 8080;

    let value: i32 = #[safety("pointer validated and non-null")] unsafe {
        port + health_port
    };
    io::println(f"{value}");
    0
}
"""
        with tempfile.TemporaryDirectory() as td:
            f = Path(td) / "main.sal"
            f.write_text(src, encoding="utf-8")

            r_check = run_salus("check", str(f))
            self.assertEqual(r_check.returncode, 0, r_check.stderr)

            r_ast = run_salus("run", str(f))
            self.assertEqual(r_ast.returncode, 0, r_ast.stderr)
            self.assertEqual(r_ast.stdout.strip(), "10656")

            r_mir = run_salus("run", "--engine", "mir", str(f))
            self.assertEqual(r_mir.returncode, 0, r_mir.stderr)
            self.assertEqual(r_mir.stdout.strip(), "10656")

            out_bin = Path(td) / "app"
            r_build = run_salus("build", "-o", str(out_bin), str(f))
            self.assertEqual(r_build.returncode, 0, r_build.stderr)
            r_native = subprocess.run([str(out_bin)], text=True, capture_output=True, check=False)
            self.assertEqual(r_native.returncode, 0, r_native.stderr)
            self.assertEqual(r_native.stdout.strip(), "10656")

    def test_reject_missing_risk_id(self) -> None:
        src = """module clinic.missing_risk;
fn main() {
    #[allow(plaintext, phi = "no-phi")]
    let x = 1;
}
"""
        with tempfile.TemporaryDirectory() as td:
            f = Path(td) / "main.sal"
            f.write_text(src, encoding="utf-8")
            r = run_salus("check", str(f))
            self.assertNotEqual(r.returncode, 0)
            self.assertIn("[E_TYPE]", r.stderr)
            self.assertIn("risk", r.stderr)

    def test_reject_missing_or_invalid_phi_policy(self) -> None:
        for attr in (
            '#[allow(plaintext, risk = "RC-021")]',
            '#[allow(plaintext, risk = "RC-021", phi = "unrestricted")]',
        ):
            src = f"""module clinic.bad_phi;
fn main() {{
    {attr}
    let x = 1;
}}
"""
            with tempfile.TemporaryDirectory() as td:
                f = Path(td) / "main.sal"
                f.write_text(src, encoding="utf-8")
                r = run_salus("check", str(f))
                self.assertNotEqual(r.returncode, 0)
                self.assertIn("[E_PHI]", r.stderr)

    def test_reject_unsafe_without_or_empty_safety_rationale(self) -> None:
        cases = [
            "let x = unsafe { 42 };",
            'let x = #[safety("   ")] unsafe { 42 };',
        ]
        for stmt in cases:
            src = f"module clinic.bad_unsafe;\nfn main() {{\n    {stmt}\n}}\n"
            with tempfile.TemporaryDirectory() as td:
                f = Path(td) / "main.sal"
                f.write_text(src, encoding="utf-8")
                r = run_salus("check", str(f))
                self.assertNotEqual(r.returncode, 0)
                self.assertIn("[E_TYPE]", r.stderr)
                self.assertIn("#[safety", r.stderr)

    def test_audit_cli_json_and_multimodule(self) -> None:
        helper_src = """module helper;

export fn raw_port() -> i32 {
    #[allow(plaintext, risk = "RC-099", phi = "no-phi", reason = "Internal probe")]
    let p: i32 = 9000;
    #[safety("local constant return")]
    unsafe { p }
}
"""
        main_src = """module app;
import helper;

fn main() {
    #[allow(plaintext, risk = "RC-021", phi = "plaintext-accepted", reason = "Legacy LAB-03")]
    let x = helper::raw_port();
    io::println(f"{x}");
}
"""
        with tempfile.TemporaryDirectory() as td:
            (Path(td) / "helper.sal").write_text(helper_src, encoding="utf-8")
            main_f = Path(td) / "main.sal"
            main_f.write_text(main_src, encoding="utf-8")

            r_json = run_salus("audit", "--json", str(main_f))
            self.assertEqual(r_json.returncode, 0, r_json.stderr)
            report = json.loads(r_json.stdout)
            self.assertEqual(len(report["plaintext_allows"]), 2)
            self.assertEqual(len(report["unsafe_blocks"]), 1)

            risks = {entry["risk"]: entry for entry in report["plaintext_allows"]}
            self.assertIn("RC-021", risks)
            self.assertEqual(risks["RC-021"]["phi"], "plaintext-accepted")
            self.assertEqual(risks["RC-021"]["reason"], "Legacy LAB-03")
            self.assertEqual(risks["RC-021"]["function"], "main")
            self.assertIn("RC-099", risks)
            self.assertEqual(risks["RC-099"]["phi"], "no-phi")
            self.assertTrue(risks["RC-099"]["file"].endswith("helper.sal"))

            u = report["unsafe_blocks"][0]
            self.assertEqual(u["rationale"], "local constant return")
            self.assertTrue(u["file"].endswith("helper.sal"))

            r_text = run_salus("audit", str(main_f))
            self.assertEqual(r_text.returncode, 0, r_text.stderr)
            self.assertIn("runtime_backend: standalone", r_text.stdout)
            self.assertIn("plaintext_allows: 2", r_text.stdout)
            self.assertIn("unsafe_blocks: 1", r_text.stdout)
            self.assertIn("live_io_capabilities:", r_text.stdout)

    def test_audit_inventories_live_io_capabilities_and_runtime_backend(self) -> None:
        src = """module clinic.live_io_audit;

fn main() -> i32 {
    let buf = bytes::new(8);
    let n = bytes::len(buf);
    bytes::drop(buf);
    let argc = env::arg_count();
    let ok = json::valid("{}");
    let ts = time::now_unix_ms();
    let ex = file::exists("/nonexistent-path");
    let m = map::new();
    map::drop(m);
    if n >= 0 && argc >= 0 && ok >= 0 && ts >= 0 && ex >= 0 {
        io::eprintln("audit-ok");
    }
    0
}
"""
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            main_f = td_path / "main.sal"
            main_f.write_text(src, encoding="utf-8")
            proj_k = td_path / "k.salproj"
            proj_k.write_text('entry "main.sal";\nruntime_backend "kcenon";\n', encoding="utf-8")

            r_std = run_salus("audit", "--json", str(main_f))
            self.assertEqual(r_std.returncode, 0, r_std.stderr)
            std_rep = json.loads(r_std.stdout)
            self.assertEqual(std_rep["runtime_backend"], "standalone")
            caps = std_rep["live_io_capabilities"]
            by_call = {c["call"]: c for c in caps}
            for call_name, op_name, category, blocking in (
                ("bytes::new", "BytesNew", "bytes", False),
                ("bytes::drop", "BytesClear", "bytes", False),
                ("env::arg_count", "EnvArgCount", "env", False),
                ("json::valid", "JsonValid", "json", False),
                ("time::now_unix_ms", "TimeNowUnixMs", "time", False),
                ("file::exists", "FileExists", "filesystem", True),
                ("map::new", "MapNew", "map", False),
                ("map::drop", "MapLen", "map", False),
                ("io::eprintln", "IoEprintln", "io", True),
            ):
                self.assertIn(call_name, by_call)
                self.assertEqual(by_call[call_name]["op"], op_name)
                self.assertEqual(by_call[call_name]["category"], category)
                self.assertIs(by_call[call_name]["may_block"], blocking)

            r_k = run_salus("audit", "--json", str(proj_k))
            self.assertEqual(r_k.returncode, 0, r_k.stderr)
            self.assertEqual(json.loads(r_k.stdout)["runtime_backend"], "kcenon")
            r_k_txt = run_salus("audit", str(proj_k))
            self.assertEqual(r_k_txt.returncode, 0, r_k_txt.stderr)
            self.assertIn("runtime_backend: kcenon", r_k_txt.stdout)
            self.assertIn("live_io_capabilities:", r_k_txt.stdout)

    def test_class_b_rejects_aliased_plaintext_net_and_allows_review_export(self) -> None:
        reject_cases = [
            (
                "aliased_http_request_ex",
                "#![safety_class(B)]\n"
                "module clinic.b_http_ex;\n"
                "import salus.http as h;\n"
                "fn main() -> i32 {\n"
                "    h::request_ex(\"GET\", \"127.0.0.1\", 80, \"/\", \"\", \"\", \"\", false, 100)\n"
                "}\n",
            ),
            (
                "dicom_c_echo",
                "#![safety_class(B)]\n"
                "module clinic.b_dicom_echo;\n"
                "import salus.dicom;\n"
                "fn main() -> i32 {\n"
                "    dicom::c_echo(\"127.0.0.1\", 104, \"SCU\", \"SCP\", 100)\n"
                "}\n",
            ),
            (
                "dicom_c_store",
                "#![safety_class(B)]\n"
                "module clinic.b_dicom_store;\n"
                "import salus.dicom;\n"
                "fn main() -> i32 {\n"
                "    dicom::c_store(\"127.0.0.1\", 104, \"SCU\", \"SCP\", 1, 100)\n"
                "}\n",
            ),
            (
                "dicom_dataset_c_store_method",
                "#![safety_class(B)]\n"
                "module clinic.b_dicom_ds;\n"
                "import salus.dicom;\n"
                "fn main() -> i32 {\n"
                "    match dicom::open_new() {\n"
                "        Ok(ds) => {\n"
                "            let _ = ds.c_store(\"127.0.0.1\", 104, \"SCU\", \"SCP\", 100);\n"
                "            0\n"
                "        },\n"
                "        Err(_) => 1,\n"
                "    }\n"
                "}\n",
            ),
            (
                "class_c_rejects_even_with_allow",
                "#![safety_class(C)]\n"
                "module clinic.c_tcp_plain;\n"
                "fn main() -> i32 {\n"
                "    #[allow(plaintext, risk = \"RC-C\", phi = \"no-phi\", reason = \"denied in C\")]\n"
                "    let _l: TcpListener = tcp::listen_addr(\"127.0.0.1\", 0);\n"
                "    0\n"
                "}\n",
            ),
        ]
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            for name, src in reject_cases:
                with self.subTest(reject=name):
                    f = tmp / f"{name}.sal"
                    f.write_text(src, encoding="utf-8")
                    res = run_salus("check", str(f))
                    self.assertNotEqual(res.returncode, 0, f"{name} unexpectedly passed check")
                    self.assertIn("[E_PHI]", res.stderr, f"{name}: {res.stderr}")

            ok_f = tmp / "review_export.sal"
            ok_f.write_text(
                "#![safety_class(B)]\n"
                "module clinic.review_export_ok;\n"
                "import salus.http as h;\n"
                "#[req(\"REQ-REV-01\")]\n"
                "fn send_review() -> i32 {\n"
                "    #[allow(plaintext, risk = \"RC-REV\", phi = \"review-export\", reason = \"isolated clinical export\")]\n"
                "    let rc: i32 = h::request_ex(\"GET\", \"127.0.0.1\", 80, \"/\", \"\", \"\", \"\", false, 100);\n"
                "    rc\n"
                "}\n"
                "#[req(\"REQ-REV-02\")]\n"
                "fn main() -> i32 {\n"
                "    0\n"
                "}\n",
                encoding="utf-8",
            )
            chk = run_salus("check", str(ok_f))
            self.assertEqual(chk.returncode, 0, chk.stderr)
            lnt = run_salus("lint", "--deny-warnings", "--json", str(ok_f))
            self.assertEqual(lnt.returncode, 0, lnt.stdout + lnt.stderr)
            self.assertEqual(json.loads(lnt.stdout)["warnings"], [])
            aud = run_salus("audit", "--json", str(ok_f))
            self.assertEqual(aud.returncode, 0, aud.stderr)
            allows = json.loads(aud.stdout)["plaintext_allows"]
            self.assertEqual(len(allows), 1)
            self.assertEqual(allows[0]["phi"], "review-export")


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
