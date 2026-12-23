"""Tests for #54 (`salus lint` CLI rules) and #65 (`--safety-class A|B|C` compiler enforcement)."""
from __future__ import annotations

import json
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(sys.argv[1]) if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else ROOT / "compiler/prototype/build/salus"


def run_salus(*args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run([str(SALUS), *args], text=True, capture_output=True, check=False)


class TestCliLintAndSafetyClass(unittest.TestCase):
    def test_lint_detects_all_medical_rules_with_locations(self) -> None:
        src = """module clinic.lint_cases;

fn main() {
    #[allow(plaintext, risk = "RC-021", phi = "no-phi")]
    let port: i32 = 2576;

    let v: i32 = #[safety("bounded arithmetic")] unsafe { port + 1 };

    let a: f64 = 1.0;
    let b: f64 = 1.0;
    let eq: bool = a == b;

    let name: Phi<str> = Phi::new("SYN-PATIENT");
    io::println(name.reveal("debug"));
    io::println(f"{v}:{eq}");
}
"""
        with tempfile.TemporaryDirectory() as td:
            f = Path(td) / "main.sal"
            f.write_text(src, encoding="utf-8")

            r_json = run_salus("lint", "--json", str(f))
            self.assertEqual(r_json.returncode, 0, r_json.stderr)
            warnings = json.loads(r_json.stdout)["warnings"]
            codes = {w["code"]: w for w in warnings}
            self.assertIn("W_MED_PLAINTEXT_NO_REASON", codes)
            self.assertIn("W_MED_UNSAFE_BLOCK", codes)
            self.assertIn("W_MED_FLOAT_EQ", codes)
            self.assertIn("W_MED_PHI_REVEAL_TO_OUTPUT", codes)
            for w in warnings:
                self.assertGreater(w["line"], 0)
                self.assertGreater(w["column"], 0)
                self.assertTrue(w["file"].endswith("main.sal"))
                self.assertTrue(bool(w["fix"]))

            r_deny = run_salus("lint", "--deny-warnings", str(f))
            self.assertEqual(r_deny.returncode, 1)
            self.assertIn("[W_MED_PLAINTEXT_NO_REASON]", r_deny.stdout)
            self.assertIn("[W_MED_UNSAFE_BLOCK]", r_deny.stdout)
            self.assertIn("[W_MED_FLOAT_EQ]", r_deny.stdout)
            self.assertIn("[W_MED_PHI_REVEAL_TO_OUTPUT]", r_deny.stdout)

    def test_lint_clean_program_passes_zero_warnings(self) -> None:
        src = """module clinic.clean;

fn main() {
    #[allow(plaintext, risk = "RC-021", phi = "no-phi", reason = "Isolated VLAN LAB-03")]
    let port: i32 = 2576;

    let a: f64 = 1.0;
    let b: f64 = 1.0;
    let close: bool = (a - b) < 0.001;
    let name: Phi<str> = Phi::new("SYN-PATIENT");
    let _revealed: str = name.reveal("chart-view");
    io::println(f"{port}:{close}");
}
"""
        with tempfile.TemporaryDirectory() as td:
            f = Path(td) / "main.sal"
            f.write_text(src, encoding="utf-8")
            r = run_salus("lint", "--deny-warnings", "--json", str(f))
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(json.loads(r.stdout)["warnings"], [])

    def test_lint_distinguishes_compiler_error_from_warning(self) -> None:
        src = "module clinic.err;\nfn main() { let x: i32 = \"wrong\"; }\n"
        with tempfile.TemporaryDirectory() as td:
            f = Path(td) / "main.sal"
            f.write_text(src, encoding="utf-8")
            r = run_salus("lint", str(f))
            self.assertEqual(r.returncode, 1)
            self.assertIn("[E_TYPE]", r.stderr)
            self.assertEqual(r.stdout, "")

    def test_safety_class_profiles_on_check_build_and_audit(self) -> None:
        src_no_reason = """module clinic.class_b;
fn main() {
    #[allow(plaintext, risk = "RC-021", phi = "no-phi")]
    let port: i32 = 2576;
    io::println(f"{port}");
}
"""
        src_with_reason = """module clinic.class_bc;
fn main() {
    #[allow(plaintext, risk = "RC-021", phi = "no-phi", reason = "Isolated VLAN")]
    let port: i32 = 2576;
    io::println(port);
}
"""
        src_unsafe = """module clinic.class_c_unsafe;
fn main() {
    let x: i32 = #[safety("checked")] unsafe { 7 };
    io::println(x);
}
"""
        with tempfile.TemporaryDirectory() as td:
            f1 = Path(td) / "no_reason.sal"
            f1.write_text(src_no_reason, encoding="utf-8")
            self.assertEqual(run_salus("check", "--safety-class", "A", str(f1)).returncode, 0)
            r_b = run_salus("check", "--safety-class", "B", str(f1))
            self.assertEqual(r_b.returncode, 1)
            self.assertIn("[E_TYPE]", r_b.stderr)
            self.assertIn("Class B", r_b.stderr)

            f2 = Path(td) / "with_reason.sal"
            f2.write_text(src_with_reason, encoding="utf-8")
            self.assertEqual(run_salus("check", "--safety-class", "B", str(f2)).returncode, 0)
            r_c = run_salus("check", "--safety-class", "C", str(f2))
            self.assertEqual(r_c.returncode, 1)
            self.assertIn("[E_PHI]", r_c.stderr)
            self.assertIn("Class C", r_c.stderr)

            r_audit_c = run_salus("audit", "--safety-class", "C", str(f2))
            self.assertEqual(r_audit_c.returncode, 1)
            self.assertIn("CL-49", r_audit_c.stderr)

            f3 = Path(td) / "unsafe.sal"
            f3.write_text(src_unsafe, encoding="utf-8")
            self.assertEqual(run_salus("check", "--safety-class", "B", str(f3)).returncode, 0)
            out_bin = Path(td) / "blocked_app"
            r_build_c = run_salus("build", "--safety-class", "C", "-o", str(out_bin), str(f3))
            self.assertEqual(r_build_c.returncode, 1)
            self.assertIn("[E_TYPE]", r_build_c.stderr)
            self.assertIn("Class C", r_build_c.stderr)
            self.assertFalse(out_bin.exists())

    def test_version_emit_llvm_destructor_compound_float_and_plaintext_gates(self) -> None:
        r_ver = run_salus("--version")
        self.assertEqual(r_ver.returncode, 0, r_ver.stderr)
        self.assertRegex(
            r_ver.stdout.strip(),
            r"^salus \d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?(?:\+[0-9A-Za-z.-]+)?$",
        )

        with tempfile.TemporaryDirectory() as td:
            p = Path(td)
            # emit-llvm honors --safety-class B
            f_no_req = p / "emit_b.sal"
            f_no_req.write_text("module m;\nexport fn api(x: i32) -> i32 { x }\nfn main() {}\n", encoding="utf-8")
            r_emit = run_salus("emit-llvm", "--safety-class", "B", str(f_no_req))
            self.assertEqual(r_emit.returncode, 1)
            self.assertIn("[E_PROFILE]", r_emit.stderr)

            # Destructor (~T) cannot smuggle .unwrap(), unsafe{}, or #[allow(plaintext)]
            f_dtor_a = p / "dtor_unwrap_a.sal"
            f_dtor_a.write_text(
                "#![safety_class(A)]\nmodule m;\n"
                "struct Boxed { v: i32; fn unwrap(&self) -> i32 { self.v } }\n"
                "struct G { b: Boxed; ~G() { let _ = self.b.unwrap(); } }\nfn main() {}\n",
                encoding="utf-8",
            )
            r_dtor_a = run_salus("check", str(f_dtor_a))
            self.assertEqual(r_dtor_a.returncode, 0, r_dtor_a.stderr)

            f_dtor = p / "dtor.sal"
            f_dtor.write_text(
                "#![safety_class(B)]\nmodule m;\n"
                "struct Boxed { v: i32; fn unwrap(&self) -> i32 { self.v } }\n"
                "struct G { b: Boxed; ~G() { let _ = self.b.unwrap(); } }\nfn main() {}\n",
                encoding="utf-8",
            )
            r_dtor = run_salus("check", str(f_dtor))
            self.assertEqual(r_dtor.returncode, 1)
            self.assertIn("[E_PROFILE]", r_dtor.stderr)
            self.assertIn(".unwrap()", r_dtor.stderr)
            self.assertIn("Class B", r_dtor.stderr)

            f_dtor_unsafe = p / "dtor_unsafe_c.sal"
            f_dtor_unsafe.write_text(
                "#![safety_class(C)]\nmodule m;\n"
                "struct G { v: i32; ~G() { let _u = #[safety(\"ok\")] unsafe { self.v }; } }\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            r_dtor_unsafe = run_salus("check", str(f_dtor_unsafe))
            self.assertEqual(r_dtor_unsafe.returncode, 1)
            self.assertIn("[E_TYPE]", r_dtor_unsafe.stderr)
            self.assertIn("Class C", r_dtor_unsafe.stderr)

            f_dtor_pt_no_reason = p / "dtor_pt_no_reason_b.sal"
            f_dtor_pt_no_reason.write_text(
                "#![safety_class(B)]\nmodule m;\n"
                "struct G { v: i32; ~G() { #[allow(plaintext, risk = \"RC-1\", phi = \"no-phi\")] let _p = 1; } }\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            r_dtor_pt = run_salus("check", str(f_dtor_pt_no_reason))
            self.assertEqual(r_dtor_pt.returncode, 1)
            self.assertIn("[E_TYPE]", r_dtor_pt.stderr)
            self.assertIn("Class B", r_dtor_pt.stderr)

            f_dtor_raw_pt = p / "dtor_raw_pt_b.sal"
            f_dtor_raw_pt.write_text(
                "#![safety_class(B)]\nmodule m;\n"
                "struct G { v: i32; ~G() { let l = tcp::listen_loopback_plaintext(0); tcp::close_listener(l); } }\n"
                "fn main() {}\n",
                encoding="utf-8",
            )
            r_dtor_raw = run_salus("check", str(f_dtor_raw_pt))
            self.assertEqual(r_dtor_raw.returncode, 1)
            self.assertIn("[E_PHI]", r_dtor_raw.stderr)
            self.assertIn("CL-49", r_dtor_raw.stderr)

            # Destructor unsafe block appears in salus audit --json
            f_dtor_audit = p / "dtor_audit.sal"
            f_dtor_audit.write_text(
                "module m;\nstruct G {\n    v: i32;\n"
                "    ~G() { let _u = #[safety(\"dtor audit\")] unsafe { self.v }; }\n"
                "}\nfn main() {}\n",
                encoding="utf-8",
            )
            r_audit = run_salus("audit", "--json", str(f_dtor_audit))
            self.assertEqual(r_audit.returncode, 0, r_audit.stderr)
            unsafe_blocks = json.loads(r_audit.stdout)["unsafe_blocks"]
            self.assertEqual(len(unsafe_blocks), 1)
            self.assertIn("~G", unsafe_blocks[0]["function"])

            # Compound bare float Option<f64> rejected in exported Class C function
            f_cfloat = p / "cfloat.sal"
            f_cfloat.write_text(
                "#![safety_class(C)]\nmodule m;\n#[req(\"R1\")]\n"
                "export fn f(x: Option<f64>) -> i32 { 0 }\nfn main() {}\n",
                encoding="utf-8",
            )
            r_cf = run_salus("check", str(f_cfloat))
            self.assertEqual(r_cf.returncode, 1)
            self.assertIn("[E_PROFILE]", r_cf.stderr)
            self.assertIn("bare", r_cf.stderr)
            self.assertIn("Class C", r_cf.stderr)

            # Raw plaintext primitive rejected in Class B without #[allow(plaintext)]
            f_pt = p / "pt_b.sal"
            f_pt.write_text(
                "#![safety_class(B)]\nmodule m;\n"
                "fn main() { let l = tcp::listen_loopback_plaintext(0); tcp::close_listener(l); }\n",
                encoding="utf-8",
            )
            r_pt = run_salus("check", str(f_pt))
            self.assertEqual(r_pt.returncode, 1)
            self.assertIn("E_PHI", r_pt.stderr)

            # Nested block reveal inside output call must trigger W_MED_PHI_REVEAL_TO_OUTPUT
            f_nested_rev = p / "nested_rev.sal"
            f_nested_rev.write_text(
                "module m;\nfn main() { let p = Phi::new(\"SYN\"); io::println({ let s = p.reveal(\"display-ok\"); s }); }\n",
                encoding="utf-8",
            )
            r_nr = run_salus("lint", "--json", str(f_nested_rev))
            self.assertEqual(r_nr.returncode, 0, r_nr.stderr)
            codes = [w["code"] for w in json.loads(r_nr.stdout)["warnings"]]
            self.assertIn("W_MED_PHI_REVEAL_TO_OUTPUT", codes)

    def test_lint_mixed_safety_class_cl13_warning(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p = Path(td)
            b_mod = p / "helper_b.sal"
            b_mod.write_text(
                "#![safety_class(B)]\n"
                "module helper_b;\n"
                "#[req(\"REQ-H\")]\n"
                "export fn dose_ok(x: i32) -> i32 { x }\n",
                encoding="utf-8",
            )
            mixed_local = p / "mixed_local.sal"
            mixed_local.write_text(
                "module app.mixed;\n"
                "import helper_b;\n"
                "fn main() { io::println(helper_b::dose_ok(7)); }\n",
                encoding="utf-8",
            )
            self.assertEqual(run_salus("check", str(mixed_local)).returncode, 0)
            r_json = run_salus("lint", "--json", str(mixed_local))
            self.assertEqual(r_json.returncode, 0, r_json.stderr)
            mixed_warnings = [w for w in json.loads(r_json.stdout)["warnings"] if w["code"] == "W_MED_MIXED_SAFETY_CLASS"]
            self.assertEqual(len(mixed_warnings), 1)
            self.assertIn("[CL-13]", mixed_warnings[0]["message"])
            self.assertGreater(mixed_warnings[0]["line"], 0)
            self.assertGreater(mixed_warnings[0]["column"], 0)
            self.assertTrue(bool(mixed_warnings[0]["fix"]))
            r_deny = run_salus("lint", "--deny-warnings", str(mixed_local))
            self.assertEqual(r_deny.returncode, 1)
            self.assertIn("[W_MED_MIXED_SAFETY_CLASS]", r_deny.stdout)

            mixed_stdlib = p / "mixed_stdlib.sal"
            mixed_stdlib.write_text(
                "module app.mixed_std;\n"
                "import salus.math;\n"
                "fn main() { io::println(math::clamp_i32(9, 0, 5)); }\n",
                encoding="utf-8",
            )
            self.assertEqual(run_salus("check", str(mixed_stdlib)).returncode, 0)
            r_std_json = run_salus("lint", "--json", str(mixed_stdlib))
            self.assertEqual(r_std_json.returncode, 0, r_std_json.stderr)
            std_codes = [w["code"] for w in json.loads(r_std_json.stdout)["warnings"]]
            self.assertIn("W_MED_MIXED_SAFETY_CLASS", std_codes)
            self.assertEqual(run_salus("lint", "--deny-warnings", str(mixed_stdlib)).returncode, 1)

            homo_b_std = p / "homo_b_std.sal"
            homo_b_std.write_text(
                "#![safety_class(B)]\n"
                "module app.homo_b_std;\n"
                "import salus.math;\n"
                "fn main() { io::println(math::clamp_i32(9, 0, 5)); }\n",
                encoding="utf-8",
            )
            r_homo_std = run_salus("lint", "--json", str(homo_b_std))
            self.assertEqual(r_homo_std.returncode, 0, r_homo_std.stderr + r_homo_std.stdout)
            self.assertNotIn(
                "W_MED_MIXED_SAFETY_CLASS",
                [w["code"] for w in json.loads(r_homo_std.stdout)["warnings"]],
            )

            homo_b_local = p / "homo_b_local.sal"
            homo_b_local.write_text(
                "#![safety_class(B)]\n"
                "module app.homo_b_local;\n"
                "import helper_b;\n"
                "fn main() { io::println(helper_b::dose_ok(7)); }\n",
                encoding="utf-8",
            )
            r_homo = run_salus("lint", "--deny-warnings", "--json", str(homo_b_local))
            self.assertEqual(r_homo.returncode, 0, r_homo.stderr + r_homo.stdout)
            self.assertEqual(json.loads(r_homo.stdout)["warnings"], [])

    def test_single_authoritative_version_alignment(self) -> None:
        version_text = (ROOT / "VERSION").read_text(encoding="utf-8").strip()
        self.assertRegex(
            version_text,
            r"^\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?(?:\+[0-9A-Za-z.-]+)?$",
        )
        core_version = version_text.split("-", 1)[0].split("+", 1)[0]

        r_ver = run_salus("--version")
        self.assertEqual(r_ver.returncode, 0, r_ver.stderr)
        self.assertEqual(r_ver.stdout.strip(), f"salus {version_text}")

        vhpp = (ROOT / "compiler/prototype/version.hpp").read_text(encoding="utf-8")
        self.assertIn(f'kSalusVersion = "{version_text}"', vhpp)

        dockerfile = (ROOT / "Dockerfile").read_text(encoding="utf-8")
        self.assertIn(f"ARG SALUS_VERSION={version_text}", dockerfile)

        vscode_pkg = json.loads((ROOT / "editors/vscode/package.json").read_text(encoding="utf-8"))
        self.assertEqual(vscode_pkg["version"], core_version)

        sys.path.insert(0, str(ROOT / "tools"))
        try:
            import qualification_kit  # noqa: E402

            self.assertEqual(qualification_kit.TOOL_VERSION, version_text)
        finally:
            if str(ROOT / "tools") in sys.path:
                sys.path.remove(str(ROOT / "tools"))

        # Check LSP serverInfo.version and CycloneDX/SPDX SBOM versions
        init_req = json.dumps({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"capabilities": {}}})
        exit_req = json.dumps({"jsonrpc": "2.0", "method": "exit", "params": None})
        lsp_in = "".join(f"Content-Length: {len(m.encode('utf-8'))}\r\n\r\n{m}" for m in (
            init_req,
            json.dumps({"jsonrpc": "2.0", "id": 2, "method": "shutdown", "params": None}),
            exit_req,
        ))
        lsp_proc = subprocess.run([str(SALUS), "lsp"], input=lsp_in, text=True, capture_output=True, check=False)
        self.assertEqual(lsp_proc.returncode, 0, lsp_proc.stderr)
        self.assertIn(f'"version":"{version_text}"', lsp_proc.stdout.replace(" ", ""))

        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "ver_sample.sal"
            src.write_text("module ver_sample;\nfn main() -> i32 { 0 }\n", encoding="utf-8")
            cdx = run_salus("sbom", "--json", str(src))
            self.assertEqual(cdx.returncode, 0, cdx.stderr)
            cdx_by_name = {c["name"]: c for c in json.loads(cdx.stdout)["components"]}
            self.assertEqual(cdx_by_name["salus"]["version"], version_text)
            self.assertEqual(cdx_by_name["libsalus_rt"]["version"], version_text)
            self.assertEqual(cdx_by_name["salus"]["purl"], f"pkg:generic/salus@{version_text}")

            spdx = run_salus("sbom", "--json", "--format", "spdx", str(src))
            self.assertEqual(spdx.returncode, 0, spdx.stderr)
            spdx_doc = json.loads(spdx.stdout)
            self.assertEqual(spdx_doc["creationInfo"]["creators"], [f"Tool: salus-{version_text}"])

    def test_lint_excludes_imported_stdlib_by_default_and_supports_include_stdlib(self) -> None:
        src = (
            "#![safety_class(B)]\n"
            "module clinic.dicom_client;\n"
            "import salus.dicom;\n"
            "#[req(\"REQ-LINT-STDLIB\")]\n"
            "fn main() {\n"
            "    let backend = dicom::backend_name();\n"
            "    io::println(backend);\n"
            "}\n"
        )
        with tempfile.TemporaryDirectory() as td:
            f = Path(td) / "app.sal"
            f.write_text(src, encoding="utf-8")

            r_default = run_salus("lint", "--deny-warnings", "--json", str(f))
            self.assertEqual(r_default.returncode, 0, r_default.stdout + r_default.stderr)
            self.assertEqual(json.loads(r_default.stdout)["warnings"], [])

            r_inc = run_salus("lint", "--include-stdlib", "--json", str(f))
            self.assertEqual(r_inc.returncode, 0, r_inc.stderr)
            inc_warnings = json.loads(r_inc.stdout)["warnings"]
            self.assertTrue(
                any(
                    w["code"] == "W_MED_UNSAFE_BLOCK" and w["file"].replace("\\", "/").endswith("stdlib/salus/dicom.sal")
                    for w in inc_warnings
                ),
                inc_warnings[:5],
            )

        r_direct = run_salus("lint", "--library", "--json", str(ROOT / "stdlib/salus/dicom.sal"))
        self.assertEqual(r_direct.returncode, 0, r_direct.stderr)
        direct_warnings = json.loads(r_direct.stdout)["warnings"]
        self.assertTrue(
            any(w["code"] == "W_MED_UNSAFE_BLOCK" for w in direct_warnings),
            direct_warnings[:5],
        )


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
