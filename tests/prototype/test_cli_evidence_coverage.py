"""Tests for #68 (`salus coverage-matrix` MIR decision coverage) and #27 (`salus evidence` release-only packager)."""
from __future__ import annotations

import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(sys.argv[1]) if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else ROOT / "compiler/prototype/build/salus"


def run_salus(*args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run([str(SALUS), *args], text=True, capture_output=True, check=False)


class TestCliEvidenceCoverage(unittest.TestCase):
    def test_coverage_matrix_links_requirements_controls_and_mir_decisions(self) -> None:
        src = """module clinic.dosing;

#[req("REQ-DOSE-01")]
#[risk_control("RC-010", hazard = "H-01")]
fn clamp_dose(x: i32) -> i32 {
    if x < 0 { 0 } else if x > 100 { 100 } else { x }
}

#[test]
#[verifies("REQ-DOSE-01", "RC-010")]
fn test_clamp() {
    assert(clamp_dose(-5) == 0);
    assert(clamp_dose(150) == 100);
}

fn main() -> i32 {
    let d = clamp_dose(50);
    io::println(f"{d}");
    0
}
"""
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            f = td / "main.sal"
            f.write_text(src, encoding="utf-8")

            r = run_salus("coverage-matrix", "--json", str(f))
            self.assertEqual(r.returncode, 0, r.stderr)
            mat = json.loads(r.stdout)
            self.assertEqual(mat["schema"], "salus.coverage_matrix.v1")
            self.assertGreaterEqual(mat["total_decision_points"], 2)
            self.assertEqual(mat["verified_count"], 2)
            by_name = {fn["name"]: fn for fn in mat["functions"]}
            clamp = by_name["clamp_dose"]
            self.assertGreaterEqual(clamp["mir_decision_points"], 2)
            self.assertTrue(clamp["requirements"][0]["verified"])
            self.assertTrue(clamp["risk_controls"][0]["verified"])

    def test_evidence_packager_enforces_safety_class_and_creates_manifest(self) -> None:
        src = """module clinic.sample_b;

fn main() -> i32 {
    #[allow(plaintext, risk = "RC-021", phi = "no-phi", reason = "Isolated VLAN")]
    let port: i32 = 2576;
    if port > 0 { io::println(f"{port}"); }
    0
}
"""
        src_no_reason = """module clinic.sample_bad_b;

fn main() -> i32 {
    #[allow(plaintext, risk = "RC-021", phi = "no-phi")]
    let port: i32 = 2576;
    io::println(f"{port}");
    0
}
"""
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            f = td / "main.sal"
            f.write_text(src, encoding="utf-8")
            bin_path = td / "app_release"
            self.assertEqual(run_salus("build", "--release", "-o", str(bin_path), str(f)).returncode, 0)

            out_dir = td / "evidence_pkg"
            r_ev = run_salus("evidence", "--binary", str(bin_path), "--safety-class", "B", "-o", str(out_dir), str(f))
            self.assertEqual(r_ev.returncode, 0, r_ev.stderr)
            manifest = json.loads((out_dir / "manifest.json").read_text(encoding="utf-8"))
            self.assertTrue(manifest["release_only"])
            self.assertEqual(manifest["binary_digest"], hashlib.sha256(bin_path.read_bytes()).hexdigest())
            self.assertEqual(manifest["safety_class"], "B")
            self.assertEqual(manifest["plaintext_allows"], 1)
            self.assertGreaterEqual(manifest["mir_decision_points"], 1)
            self.assertEqual(len(manifest["bundle_digest"]), 64)

            # Class B failure blocks evidence generation
            f_bad = td / "bad.sal"
            f_bad.write_text(src_no_reason, encoding="utf-8")
            bad_dir = td / "bad_evidence"
            r_bad = run_salus("evidence", "--binary", str(bin_path), "--safety-class", "B", "-o", str(bad_dir), str(f_bad))
            self.assertEqual(r_bad.returncode, 1)
            self.assertFalse((bad_dir / "manifest.json").exists())

    def test_evidence_matches_only_a_fresh_host_release(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "main.sal"
            src.write_text('module app;\nfn main() { io::println("one"); }\n', encoding="utf-8")
            artifact = root / "app"
            out = root / "evidence"
            manifest = out / "manifest.json"

            def build(*flags):
                r = subprocess.run([str(SALUS), "build", *flags, "-o", str(artifact), str(src)],
                                   env={**os.environ, "SALUS_CACHE_DIR": str(root / "separate-cache")},
                                   capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)

            def refuse():
                r = run_salus("evidence", "--binary", str(artifact), "--safety-class", "B", "-o", str(out), str(src))
                self.assertEqual(r.returncode, 2, r.stderr)
                self.assertIn("does not match", r.stderr)
                self.assertFalse(manifest.exists())

            artifact.write_bytes(b"fixture")
            refuse()
            for flags in ((), ("--trace-mir",)):
                build(*flags)
                refuse()
            build("--release")
            release = artifact.read_bytes()
            artifact.write_bytes(release[:-1] + bytes([release[-1] ^ 1]))
            refuse()
            artifact.write_bytes(release)
            src.write_text('module app;\nfn main() { io::println("two"); }\n', encoding="utf-8")
            refuse()

    def test_evidence_refuses_aliases_and_unavailable_rebuilds(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "main.sal"
            src.write_text("module app;\nfn main() {}\n", encoding="utf-8")
            artifact = root / "app"
            built = run_salus("build", "--release", "-o", str(artifact), str(src))
            self.assertEqual(built.returncode, 0, built.stderr)
            release = artifact.read_bytes()
            manifest = root / "manifest.json"
            args = ["evidence", "--binary", str(artifact), "--safety-class", "B", "-o", str(root), str(src)]
            failure_env = {**os.environ, "SALUS_CLANGXX": str(root / "missing-compiler")}
            failed = subprocess.run([str(SALUS), *args], env=failure_env, capture_output=True, text=True)
            self.assertEqual(failed.returncode, 2, failed.stderr)
            self.assertIn("cannot verify", failed.stderr)
            self.assertFalse(manifest.exists())
            project = root / "other.salproj"
            project.write_text('entry "main.sal";\nruntime_backend "kcenon";\n', encoding="utf-8")
            missing_prefix = run_salus(
                "evidence", "--binary", str(artifact), "--safety-class", "B",
                "--backend", "kcenon", "--kcenon-prefix", str(root / "no-such-prefix"),
                "-o", str(root), str(project),
            )
            self.assertEqual(missing_prefix.returncode, 2, missing_prefix.stderr)
            self.assertIn("kcenon host --release", missing_prefix.stderr)
            self.assertFalse(manifest.exists())
            other = root / "untouched"
            other.write_text("original", encoding="utf-8")
            manifest.symlink_to(other)
            self.assertEqual(run_salus(*args).returncode, 2)
            self.assertEqual(other.read_text(encoding="utf-8"), "original")
            manifest.unlink()
            os.link(artifact, manifest)
            self.assertEqual(run_salus(*args).returncode, 2)
            self.assertEqual(manifest.read_bytes(), release)
            self.assertEqual(artifact.read_bytes(), release)

            kcenon_build_dir = ROOT / ".salus-build" / "kcenon-build"
            if (kcenon_build_dir / "libsalus_rt_kcenon_pool.a").is_file():
                k_bin = root / "k_app"
                r_kb = run_salus("build", "--release", "--backend", "kcenon", "--kcenon-prefix", str(kcenon_build_dir), "-o", str(k_bin), str(project))
                self.assertEqual(r_kb.returncode, 0, r_kb.stderr)
                k_out = root / "ev_k_ok"
                r_kev = run_salus("evidence", "--binary", str(k_bin), "--safety-class", "B", "--kcenon-prefix", str(kcenon_build_dir), "-o", str(k_out), str(project))
                self.assertEqual(r_kev.returncode, 0, r_kev.stderr)
                km = json.loads((k_out / "manifest.json").read_text(encoding="utf-8"))
                self.assertEqual(km["runtime_backend"], "kcenon")
                self.assertEqual(len(km["kcenon_lock_digest"]), 64)

    def test_mir_digest_and_live_coverage_matrix_verification(self) -> None:
        base_src = """module clinic.verify;
fn id<T>(x: T) -> T { x }
#[req("REQ-PASS")]
fn check_val(x: i32) -> i32 { if x > 10 { 1 } else { 0 } }
#[req("REQ-FAIL")]
fn check_fail(x: i32) -> i32 { x + 1 }
#[req("REQ-NZ")]
fn check_nz(x: i32) -> i32 { x + 2 }
#[test]
#[verifies("REQ-PASS")]
fn test_ok() { assert(id(check_val(11)) == 1); }
#[test]
#[verifies("REQ-FAIL")]
fn test_fail() { assert(check_fail(1) == 999); }
#[test]
#[verifies("REQ-NZ")]
fn test_nonzero() -> i32 { let _ = check_nz(1); 1 }
fn main() -> i32 { 0 }
"""
        mutated_const_src = base_src.replace("x > 10", "x > 20")
        lib_src = """module clinic.lib_only;
#[req("REQ-L1")]
export fn classify(x: i32) -> i32 { if x > 0 { 1 } else { 0 } }
#[test]
#[verifies("REQ-L1")]
fn test_lib() { assert(classify(5) == 1); }
"""
        with tempfile.TemporaryDirectory() as td:
            p = Path(td)
            f1 = p / "base.sal"
            f2 = p / "mutated.sal"
            flib = p / "lib.sal"
            f1.write_text(base_src, encoding="utf-8")
            f2.write_text(mutated_const_src, encoding="utf-8")
            flib.write_text(lib_src, encoding="utf-8")

            r1 = run_salus("coverage-matrix", "--json", str(f1))
            r2 = run_salus("coverage-matrix", "--json", str(f2))
            self.assertEqual(r1.returncode, 0, r1.stderr)
            self.assertEqual(r2.returncode, 0, r2.stderr)
            m1 = json.loads(r1.stdout)
            m2 = json.loads(r2.stdout)
            self.assertNotEqual(m1["mir_digest"], m2["mir_digest"])
            by_fn = {fn["name"]: fn for fn in m1["functions"]}
            self.assertGreaterEqual(by_fn["check_val"]["mir_decision_points"], 1)
            self.assertTrue(by_fn["check_val"]["requirements"][0]["verified"])
            self.assertFalse(by_fn["check_fail"]["requirements"][0]["verified"])
            self.assertFalse(by_fn["check_nz"]["requirements"][0]["verified"])

            rlib = run_salus("coverage-matrix", "--library", "--json", str(flib))
            self.assertEqual(rlib.returncode, 0, rlib.stderr)
            mlib = json.loads(rlib.stdout)
            lby = {fn["name"]: fn for fn in mlib["functions"]}
            self.assertGreaterEqual(lby["classify"]["mir_decision_points"], 1)
            self.assertTrue(lby["classify"]["requirements"][0]["verified"])

    def test_trace_test_id_evidence_and_inventory_hierarchy(self) -> None:
        import xml.etree.ElementTree as ET

        src = """module clinic.trace_rfc;

#[req("REQ-CORE")]
#[risk_control("RC-GUARD", hazard = "HZ-01")]
export fn validate(x: i32) -> i32 {
    if x < 0 {
        0
    } else {
        x
    }
}

#[test("UT-01")]
#[verifies("REQ-CORE", "RC-GUARD")]
fn test_validate() {
    assert(validate(-1) == 0);
}

#[test]
fn test_plain_compat() {
    assert(validate(3) == 3);
}

fn main() -> i32 {
    0
}
"""
        with tempfile.TemporaryDirectory() as td:
            p = Path(td)
            f = p / "trace_rfc.sal"
            f.write_text(src, encoding="utf-8")
            reqs = p / "reqs.txt"
            reqs.write_text(
                "# group=F-01: Core\n"
                "REQ-CORE # group=F-01,F-02 # keep comment\n"
                "NFR-01 # parent=F-02 group=F-02 kind=external\n",
                encoding="utf-8",
            )
            proj = p / "proj.salproj"
            proj.write_text('entry "trace_rfc.sal";\nrequirements "reqs.txt";\n', encoding="utf-8")
            ev1 = p / "e2e.json"
            ev1.write_text(
                json.dumps({
                    "salusEvidence": 1,
                    "suite": "tests/smoke_e2e.sh",
                    "target": "./dist/app",
                    "results": [
                        {
                            "test_id": "E2E-01",
                            "function": "tc_e2e_01",
                            "verifies": ["REQ-CORE", "NFR-01"],
                            "status": "passed",
                        }
                    ],
                }),
                encoding="utf-8",
            )
            ev2 = p / "gates.json"
            ev2.write_text(
                json.dumps({
                    "salusEvidence": 1,
                    "suite": "Makefile",
                    "results": [
                        {
                            "test_id": "SG-01",
                            "verifies": ["RC-GUARD"],
                            "status": "passed",
                        }
                    ],
                }),
                encoding="utf-8",
            )

            # Formatter preserves #[test("UT-01")] cleanly
            r_fmt = run_salus("fmt", "--check", str(f))
            self.assertEqual(r_fmt.returncode, 0, r_fmt.stdout + r_fmt.stderr)

            # Inspect reports optional test_id on symbols (omitted on plain tests)
            r_ins = run_salus("inspect", str(f))
            self.assertEqual(r_ins.returncode, 0, r_ins.stderr)
            ins = json.loads(r_ins.stdout)
            sym_by_name = {s["name"]: s for s in ins["symbols"]}
            self.assertEqual(sym_by_name["test_validate"].get("test_id"), "UT-01")
            self.assertNotIn("test_id", sym_by_name["test_plain_compat"])

            # test --json, --junit, --list, --test-id filtering
            junit_path = p / "junit.xml"
            r_test = run_salus("test", "--json", "--junit", str(junit_path), str(f))
            self.assertEqual(r_test.returncode, 0, r_test.stderr)
            tjson = json.loads(r_test.stdout)
            case_map = {c["name"]: c for c in tjson["cases"]}
            self.assertEqual(case_map["test_validate"].get("test_id"), "UT-01")
            self.assertNotIn("test_id", case_map["test_plain_compat"])

            tree = ET.parse(junit_path)
            tcs = {tc.attrib["name"]: tc for tc in tree.getroot().findall(".//testcase")}
            props_ut = {
                pr.attrib["name"]: pr.attrib["value"]
                for pr in tcs["test_validate"].findall("./properties/property")
            }
            self.assertEqual(props_ut, {"test_id": "UT-01", "verifies": "RC-GUARD,REQ-CORE"})
            self.assertIsNone(tcs["test_plain_compat"].find("properties"))

            r_filt = run_salus("test", "--test-id", "UT-01", "--engines=both", str(f))
            self.assertEqual(r_filt.returncode, 0, r_filt.stdout + r_filt.stderr)
            self.assertIn("[UT-01] test_validate", r_filt.stdout)
            self.assertNotIn("test_plain_compat", r_filt.stdout)
            self.assertIn("1 passed, 0 failed, 0 errors", r_filt.stdout)

            # coverage-matrix includes optional test_id
            r_cov = run_salus("coverage-matrix", "--json", str(f))
            self.assertEqual(r_cov.returncode, 0, r_cov.stderr)
            cov_fn = {fn["name"]: fn for fn in json.loads(r_cov.stdout)["functions"]}
            self.assertEqual(cov_fn["test_validate"].get("test_id"), "UT-01")
            self.assertNotIn("test_id", cov_fn["test_plain_compat"])

            # trace --json aggregates static links, inventory metadata, and multi-file evidence
            r_tr = run_salus(
                "trace", "--json", "--requirements", str(reqs),
                "--evidence", str(ev1), "--evidence", str(ev2), str(f),
            )
            self.assertEqual(r_tr.returncode, 0, r_tr.stderr)
            tr = json.loads(r_tr.stdout)
            self.assertEqual(tr["salusTrace"], 1)
            self.assertTrue(tr["allInputsChecked"])
            self.assertEqual(tr["errors"], [])
            rows = {row["id"]: row for row in tr["rows"]}
            self.assertEqual(rows["REQ-CORE"]["groups"], ["F-01", "F-02"])
            self.assertEqual(rows["REQ-CORE"]["tests"][0]["test_id"], "UT-01")
            self.assertEqual(rows["NFR-01"]["external"], True)
            self.assertEqual(rows["NFR-01"]["parent"], "F-02")
            self.assertEqual(rows["NFR-01"]["groups"], ["F-02"])
            self.assertEqual([e["test_id"] for e in rows["NFR-01"]["evidence"]], ["E2E-01"])
            self.assertEqual([e["test_id"] for e in rows["RC-GUARD"]["evidence"]], ["SG-01"])
            self.assertEqual([e["test_id"] for e in tr["evidence"]], ["E2E-01", "SG-01"])

            # Backward-compatible trace --json without --evidence omits top-level evidence and group keys when absent
            simple_reqs = p / "simple.txt"
            simple_reqs.write_text("REQ-CORE\n", encoding="utf-8")
            r_compat = run_salus("trace", "--json", "--requirements", str(simple_reqs), str(f))
            self.assertEqual(r_compat.returncode, 0, r_compat.stderr)
            compat = json.loads(r_compat.stdout)
            self.assertNotIn("evidence", compat)
            crow = {row["id"]: row for row in compat["rows"]}["REQ-CORE"]
            self.assertNotIn("groups", crow)
            self.assertNotIn("external", crow)

            # salus verify --requirements ... --evidence ... executes end-to-end
            r_ver = run_salus(
                "verify", "--requirements", str(reqs), "--evidence", str(ev1), "--evidence", str(ev2), str(proj),
            )
            self.assertEqual(r_ver.returncode, 0, r_ver.stdout + r_ver.stderr)
            self.assertIn("3 IDs, 0 issues (static links, 2 evidence)", r_ver.stdout)
            self.assertIn("2 passed, 0 failed, 0 errors", r_ver.stdout)

            # Duplicate test_id between .sal and --evidence emits E_TRACE_DUPLICATE_TEST_ID
            ev_dup = p / "dup.json"
            ev_dup.write_text(
                json.dumps({
                    "salusEvidence": 1,
                    "suite": "dup",
                    "results": [{"test_id": "UT-01", "verifies": ["REQ-CORE"], "status": "passed"}],
                }),
                encoding="utf-8",
            )
            r_dup = run_salus("trace", "--json", "--evidence", str(ev_dup), str(f))
            self.assertEqual(r_dup.returncode, 1)
            self.assertIn("E_TRACE_DUPLICATE_TEST_ID", [e["code"] for e in json.loads(r_dup.stdout)["errors"]])

            # Conflict between #[test("REQ-CORE")] and #[req("REQ-CORE")] emits E_TRACE_CONFLICT
            f_conf = p / "conflict.sal"
            f_conf.write_text(
                'module c;\n#[req("REQ-CORE")] fn handle_req() {}\n'
                '#[test("REQ-CORE")] #[verifies("REQ-CORE")] fn t() {}\n',
                encoding="utf-8",
            )
            r_conf = run_salus("trace", "--json", str(f_conf))
            self.assertEqual(r_conf.returncode, 1)
            self.assertIn("E_TRACE_CONFLICT", [e["code"] for e in json.loads(r_conf.stdout)["errors"]])

            # Invalid inventory metadata emits E_TRACE_INVENTORY
            bad_inv = p / "bad_inv.txt"
            bad_inv.write_text("REQ-CORE # group=bad! kind=invalid\n", encoding="utf-8")
            r_inv = run_salus("trace", "--json", "--requirements", str(bad_inv), str(f))
            self.assertEqual(r_inv.returncode, 1)
            self.assertIn("E_TRACE_INVENTORY", [e["code"] for e in json.loads(r_inv.stdout)["errors"]])

            # Git impact report includes test_id on retest entries when present
            if shutil.which("git"):
                repo = p / "repo"
                repo.mkdir()
                git_env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
                git_env.update({
                    "GIT_CONFIG_GLOBAL": os.devnull,
                    "GIT_CONFIG_SYSTEM": os.devnull,
                    "GIT_CONFIG_NOSYSTEM": "1",
                    "GIT_CEILING_DIRECTORIES": str(p),
                    "GIT_AUTHOR_NAME": "Salus Test",
                    "GIT_AUTHOR_EMAIL": "salus@example.invalid",
                    "GIT_COMMITTER_NAME": "Salus Test",
                    "GIT_COMMITTER_EMAIL": "salus@example.invalid",
                })
                subprocess.run(
                    ["git", "-C", str(repo), "-c", "core.hooksPath=/dev/null", "init", "-q", "-b", "main"],
                    env=git_env, check=True,
                )
                sfile = repo / "app.sal"
                sfile.write_text(
                    'module imp;\n#[req("REQ-A")] fn f() -> i32 { 1 }\n'
                    '#[test("UT-99")] #[verifies("REQ-A")] fn chk() { assert(f() == 1); }\n',
                    encoding="utf-8",
                )
                subprocess.run(
                    ["git", "-C", str(repo), "-c", "core.hooksPath=/dev/null", "add", "app.sal"],
                    env=git_env, check=True,
                )
                subprocess.run(
                    ["git", "-C", str(repo), "-c", "core.hooksPath=/dev/null", "-c", "commit.gpgsign=false", "commit", "-qm", "init"],
                    env=git_env, check=True,
                )
                sfile.write_text(
                    'module imp;\n#[req("REQ-A")] fn f() -> i32 { 2 }\n'
                    '#[test("UT-99")] #[verifies("REQ-A")] fn chk() { assert(f() == 1); }\n',
                    encoding="utf-8",
                )
                subprocess.run(
                    ["git", "-C", str(repo), "-c", "core.hooksPath=/dev/null", "add", "app.sal"],
                    env=git_env, check=True,
                )
                subprocess.run(
                    ["git", "-C", str(repo), "-c", "core.hooksPath=/dev/null", "-c", "commit.gpgsign=false", "commit", "-qm", "upd"],
                    env=git_env, check=True,
                )
                r_imp = subprocess.run(
                    [str(SALUS), "trace", "--json", "--impact", "HEAD", str(sfile)],
                    env=git_env, text=True, capture_output=True, check=False,
                )
                self.assertEqual(r_imp.returncode, 0, r_imp.stderr)
                imp = json.loads(r_imp.stdout)
                self.assertEqual(imp["retest"][0].get("test_id"), "UT-99")

    def test_trace_cl60_bidirectional_gaps_and_unverified_risk_control(self) -> None:
        """CL-60: salus trace reports unimplemented reqs, unlinked export fns, and untested risk_controls."""
        base_src = (
            "module cl60.app;\n\n"
            "#[req(\"REQ-01\")]\n"
            "#[risk_control(\"RC-01\", hazard = \"HZ-01\")]\n"
            "export fn safe_fn(x: i32) -> i32 { x + 1 }\n\n"
            "#[test(\"UT-01\")]\n"
            "#[verifies(\"REQ-01\", \"RC-01\")]\n"
            "fn test_safe() { assert(safe_fn(1) == 2); }\n\n"
            "fn main() -> i32 { 0 }\n"
        )
        with tempfile.TemporaryDirectory() as td:
            p = Path(td)
            reqs = p / "reqs.txt"
            reqs.write_text("REQ-01\n", encoding="utf-8")
            src = p / "app.sal"
            src.write_text(base_src, encoding="utf-8")
            # 1. Clean baseline passes
            r_ok = run_salus("trace", "--requirements", str(reqs), str(src))
            self.assertEqual(r_ok.returncode, 0, r_ok.stderr)
            # 2. Missing requirement implementation -> E_TRACE_IMPLEMENTATION
            reqs.write_text("REQ-01\nREQ-MISSING\n", encoding="utf-8")
            r_miss_req = run_salus("trace", "--requirements", str(reqs), str(src))
            self.assertNotEqual(r_miss_req.returncode, 0)
            self.assertIn("E_TRACE_IMPLEMENTATION", r_miss_req.stderr)
            self.assertIn("REQ-MISSING", r_miss_req.stderr)
            reqs.write_text("REQ-01\n", encoding="utf-8")
            # 3. Unlinked public function -> E_TRACE_PUBLIC
            src.write_text(base_src + "\nexport fn unlinked_pub() -> i32 { 9 }\n", encoding="utf-8")
            r_unlinked = run_salus("trace", "--requirements", str(reqs), str(src))
            self.assertNotEqual(r_unlinked.returncode, 0)
            self.assertIn("E_TRACE_PUBLIC", r_unlinked.stderr)
            self.assertIn("unlinked_pub", r_unlinked.stderr)
            # 4. Risk control with verification link removed -> E_TRACE_TEST
            src.write_text(
                base_src.replace('#[verifies("REQ-01", "RC-01")]', '#[verifies("REQ-01")]'),
                encoding="utf-8",
            )
            r_untested_rc = run_salus("trace", "--requirements", str(reqs), str(src))
            self.assertNotEqual(r_untested_rc.returncode, 0)
            self.assertIn("E_TRACE_TEST", r_untested_rc.stderr)
            self.assertIn("RC-01", r_untested_rc.stderr)


class BuildAndVerifyReportTests(unittest.TestCase):
    @staticmethod
    def _write_sample_project(root: Path, *, with_report: bool = True, failing_test: bool = False) -> Path:
        src_dir = root / "src"
        src_dir.mkdir(parents=True, exist_ok=True)
        extra_test = (
            '\n#[test("UT-02")]\n#[verifies("REQ-01")]\nfn fail_dose() { assert(dose(1) == 999); }\n'
            if failing_test else ""
        )
        (src_dir / "app.sal").write_text(
            'module sample.app;\n\n'
            '/// Clamp clinical dose into safe range.\n'
            '#[req("REQ-01")]\n'
            'export fn dose(x: i32) -> i32 {\n'
            '    if x < 0 { 0 } else if x > 100 { 100 } else { x }\n'
            '}\n\n'
            '#[test("UT-01")]\n'
            '#[verifies("REQ-01")]\n'
            'fn check_dose() {\n'
            '    assert(dose(-1) == 0);\n'
            '    assert(dose(50) == 50);\n'
            '}\n'
            + extra_test +
            '\nfn main() -> i32 {\n'
            '    #[allow(plaintext, risk = "RC-01", phi = "no-phi", reason = "Isolated test")]\n'
            '    let d: i32 = dose(42);\n'
            '    io::println(f"{d}");\n'
            '    0\n'
            '}\n',
            encoding="utf-8",
        )
        (root / "reqs.txt").write_text("REQ-01 # group=G-01\n", encoding="utf-8")
        proj = root / "app.salproj"
        lines = [
            'entry "src/app.sal";',
            'checks "src";',
            'requirements "reqs.txt";',
        ]
        if with_report:
            lines.extend(['report "dist/report";', 'report_format "both";'])
        proj.write_text("\n".join(lines) + "\n", encoding="utf-8")
        return proj

    def test_build_without_report_creates_no_artifacts(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            proj = self._write_sample_project(td, with_report=False)
            pr = json.loads(run_salus("project", str(proj)).stdout)
            self.assertNotIn("report", pr)
            self.assertNotIn("reportFormat", pr)
            out_bin = td / "dist" / "app"
            out_bin.parent.mkdir(parents=True, exist_ok=True)
            res = run_salus("build", "--release", "-o", str(out_bin), str(proj))
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertTrue(out_bin.is_file())
            self.assertFalse((td / "dist" / "report").exists())
            self.assertEqual(sorted(p.name for p in out_bin.parent.iterdir()), ["app"])

    def test_salproj_build_auto_report_and_companions(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            proj = self._write_sample_project(td, with_report=True)
            pr = json.loads(run_salus("project", str(proj)).stdout)
            self.assertEqual(Path(pr["report"]).resolve(), (td / "dist" / "report").resolve())
            self.assertEqual(pr["reportFormat"], "both")

            out_bin = td / "dist" / "app"
            out_bin.parent.mkdir(parents=True, exist_ok=True)
            res = run_salus("build", "--release", "-o", str(out_bin), str(proj))
            self.assertEqual(res.returncode, 0, res.stderr)

            rdir = td / "dist" / "report"
            for name in ("build-report.json", "build-report.md", "audit.json", "sbom.cdx.json", "trace.json", "provenance.json"):
                self.assertTrue((rdir / name).is_file(), f"missing {name}")

            rep = json.loads((rdir / "build-report.json").read_text(encoding="utf-8"))
            self.assertEqual(rep["schema"], "salus.build_report.v1")
            self.assertNotIn("source_date_epoch", rep)
            self.assertEqual(rep["project"]["report_format"], "both")
            self.assertEqual(rep["artifact"]["profile"], "release")
            self.assertTrue(rep["artifact"]["recording_stripped"])
            self.assertEqual(rep["artifact"]["binary_digest"], hashlib.sha256(out_bin.read_bytes()).hexdigest())
            self.assertEqual(rep["artifact"]["reproducible_check"], "skipped")
            self.assertFalse(rep["artifact"]["reproducible"])
            self.assertEqual(rep["audit"]["plaintext_allow_count"], 1)
            self.assertTrue(rep["traceability"]["enabled"])
            self.assertEqual(rep["traceability"]["total_ids"], 1)
            self.assertEqual(rep["traceability"]["implemented_count"], 1)
            self.assertEqual(rep["traceability"]["verified_count"], 1)
            self.assertEqual(rep["traceability"]["issue_count"], 0)
            self.assertEqual(rep["traceability"]["groups"]["G-01"], {"total": 1, "implemented": 1, "verified": 1})
            self.assertEqual(rep["sbom"]["format"], "cyclonedx")
            self.assertEqual(rep["sbom"]["spec_version"], "1.5")
            self.assertGreaterEqual(rep["sbom"]["component_count"], 4)
            self.assertEqual(rep["api"]["exported_items_count"], 1)
            self.assertEqual(rep["api"]["documented_items_count"], 1)
            self.assertEqual(
                rep["regulatory_scope"],
                {
                    "automated_technical_evidence_only": True,
                    "independent_human_reviewers": 0,
                    "clinical_regulatory_ready": False,
                },
            )
            self.assertEqual(len(rep["bundle_digest"]), 64)
            for cname in ("audit.json", "provenance.json", "sbom.cdx.json", "trace.json"):
                cbytes = (rdir / cname).read_bytes()
                self.assertEqual(rep["companions"][cname]["bytes"], len(cbytes))
                self.assertEqual(rep["companions"][cname]["sha256"], hashlib.sha256(cbytes).hexdigest())

            md_text = (rdir / "build-report.md").read_text(encoding="utf-8")
            self.assertIn("# Salus Build Report", md_text)
            self.assertIn("salus.build_report.v1", md_text)
            self.assertIn("dose", md_text)
            self.assertIn("clinical_regulatory_ready: false", md_text)

    def test_cli_overrides_formats_and_no_report(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            proj = self._write_sample_project(td, with_report=True)
            out_bin = td / "app"

            r_no = run_salus("build", "--no-report", "-o", str(out_bin), str(proj))
            self.assertEqual(r_no.returncode, 0, r_no.stderr)
            self.assertFalse((td / "dist" / "report").exists())

            r_json = run_salus("build", "--report", str(td / "only_json"), "--report-format=json", "-o", str(out_bin), str(proj))
            self.assertEqual(r_json.returncode, 0, r_json.stderr)
            self.assertTrue((td / "only_json" / "build-report.json").is_file())
            self.assertFalse((td / "only_json" / "build-report.md").exists())
            self.assertTrue((td / "only_json" / "audit.json").is_file())

            r_md = run_salus("build", "--report=" + str(td / "only_md"), "--report-format", "markdown", "-o", str(out_bin), str(proj))
            self.assertEqual(r_md.returncode, 0, r_md.stderr)
            self.assertTrue((td / "only_md" / "build-report.md").is_file())
            self.assertFalse((td / "only_md" / "build-report.json").exists())
            self.assertTrue((td / "only_md" / "sbom.cdx.json").is_file())

            r_conflict = run_salus("build", "--report", str(td / "x"), "--no-report", "-o", str(out_bin), str(proj))
            self.assertEqual(r_conflict.returncode, 2)

    def test_build_report_determinism_and_source_date_epoch(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            proj = self._write_sample_project(td, with_report=False)
            bin_path = td / "app_det"
            env_clean = {k: v for k, v in os.environ.items() if k != "SOURCE_DATE_EPOCH"}

            r1 = subprocess.run(
                [str(SALUS), "build", "--release", "-o", str(bin_path), "--report", str(td / "r1"), str(proj)],
                env=env_clean, text=True, capture_output=True, check=False,
            )
            self.assertEqual(r1.returncode, 0, r1.stderr)
            r2 = subprocess.run(
                [str(SALUS), "build", "--release", "-o", str(bin_path), "--report", str(td / "r2"), str(proj)],
                env=env_clean, text=True, capture_output=True, check=False,
            )
            self.assertEqual(r2.returncode, 0, r2.stderr)
            for fname in ("build-report.json", "build-report.md", "audit.json", "sbom.cdx.json", "trace.json", "provenance.json"):
                self.assertEqual((td / "r1" / fname).read_bytes(), (td / "r2" / fname).read_bytes(), fname)

            r_sde = subprocess.run(
                [str(SALUS), "build", "--release", "-o", str(bin_path), "--report", str(td / "r_sde"), str(proj)],
                env={**env_clean, "SOURCE_DATE_EPOCH": "1700000000"}, text=True, capture_output=True, check=False,
            )
            self.assertEqual(r_sde.returncode, 0, r_sde.stderr)
            rep_sde = json.loads((td / "r_sde" / "build-report.json").read_text(encoding="utf-8"))
            self.assertEqual(rep_sde.get("source_date_epoch"), 1700000000)
            self.assertIn("1700000000", (td / "r_sde" / "build-report.md").read_text(encoding="utf-8"))

    def test_build_verify_reproducible_and_verify_binary(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            proj = self._write_sample_project(td, with_report=True)
            out_bin = td / "dist" / "app_repro"
            out_bin.parent.mkdir(parents=True, exist_ok=True)
            res = run_salus("build", "--release", "--verify-reproducible", "-o", str(out_bin), str(proj))
            self.assertEqual(res.returncode, 0, res.stderr)
            rdir = td / "dist" / "report"
            rep = json.loads((rdir / "build-report.json").read_text(encoding="utf-8"))
            self.assertEqual(rep["artifact"]["reproducible_check"], "match")
            self.assertTrue(rep["artifact"]["reproducible"])
            vb = run_salus("verify-binary", "--provenance", str(rdir / "provenance.json"), str(out_bin))
            self.assertEqual(vb.returncode, 0, vb.stderr)

    def test_build_strict_report_and_default_trace_issue(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            proj = self._write_sample_project(td, with_report=True)
            (td / "reqs.txt").write_text("REQ-01 # group=G-01\nREQ-MISSING # group=G-01\n", encoding="utf-8")
            out_bin = td / "dist" / "app"
            out_bin.parent.mkdir(parents=True, exist_ok=True)

            res_warn = run_salus("build", "--release", "-o", str(out_bin), str(proj))
            self.assertEqual(res_warn.returncode, 0, res_warn.stderr)
            rep = json.loads((td / "dist" / "report" / "build-report.json").read_text(encoding="utf-8"))
            self.assertEqual(rep["traceability"]["status"], 1)
            self.assertGreaterEqual(rep["traceability"]["issue_count"], 1)

            res_strict = run_salus("build", "--release", "--strict-report", "-o", str(out_bin), str(proj))
            self.assertEqual(res_strict.returncode, 1)
            self.assertIn("--strict-report", res_strict.stderr)

    def test_build_report_overwrite_guards(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            proj = self._write_sample_project(td, with_report=False)
            out_bin = td / "app_guard"
            existing = td / "existing_file.txt"
            existing.write_text("keep-me", encoding="utf-8")

            r_file = run_salus("build", "-o", str(out_bin), "--report", str(existing), str(proj))
            self.assertEqual(r_file.returncode, 2)
            self.assertEqual(existing.read_text(encoding="utf-8"), "keep-me")

            rep_dir = td / "rep_collide"
            rep_dir.mkdir()
            (rep_dir / "audit.json").write_text('{"salusEvidence":1,"suite":"x","results":[]}', encoding="utf-8")
            r_alias = run_salus(
                "build", "-o", str(out_bin), "--report", str(rep_dir),
                "--evidence", str(rep_dir / "audit.json"), str(proj),
            )
            self.assertEqual(r_alias.returncode, 2)

    def test_verify_report_command_and_failure_emission(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            proj = self._write_sample_project(td, with_report=False)
            (td / "reqs.txt").write_text("REQ-01 # group=G-01\nREQ-EXT # kind=external group=G-02\n", encoding="utf-8")
            ev_path = td / "e2e.json"
            ev_path.write_text(
                json.dumps({
                    "salusEvidence": 1,
                    "suite": "e2e",
                    "results": [{"test_id": "E2E-01", "function": "smoke", "verifies": ["REQ-EXT"], "status": "passed"}],
                }),
                encoding="utf-8",
            )
            app_bin = td / "app_rel"
            self.assertEqual(run_salus("build", "--release", "-o", str(app_bin), str(proj)).returncode, 0)

            vdir = td / "vrep"
            r_ok = run_salus(
                "verify", "--report", str(vdir), "--binary", str(app_bin),
                "--verify-reproducible", "--evidence", str(ev_path), str(proj),
            )
            self.assertEqual(r_ok.returncode, 0, r_ok.stdout + r_ok.stderr)
            for name in ("verification-report.json", "verification-report.md", "audit.json", "provenance.json", "sbom.cdx.json", "tests.json", "trace.json"):
                self.assertTrue((vdir / name).is_file(), f"missing {name}")

            vrep = json.loads((vdir / "verification-report.json").read_text(encoding="utf-8"))
            self.assertEqual(vrep["schema"], "salus.verification_report.v1")
            self.assertEqual(vrep["overall_status"], "passed")
            self.assertEqual(vrep["entry_check"]["status"], "passed")
            self.assertEqual(vrep["tests"]["engines"], "both")
            self.assertEqual(vrep["tests"]["passed"], 1)
            self.assertEqual(vrep["tests"]["failed"], 0)
            self.assertEqual(vrep["tests"]["cases"][0]["test_id"], "UT-01")
            self.assertEqual(vrep["traceability"]["evidence_count"], 1)
            self.assertEqual(vrep["traceability"]["issue_count"], 0)
            self.assertTrue(vrep["binary"]["reproducible"])
            for cname in ("audit.json", "provenance.json", "sbom.cdx.json", "tests.json", "trace.json"):
                cbytes = (vdir / cname).read_bytes()
                self.assertEqual(vrep["companions"][cname]["bytes"], len(cbytes))
                self.assertEqual(vrep["companions"][cname]["sha256"], hashlib.sha256(cbytes).hexdigest())

            # Failing test still emits verification report with overall_status = failed
            proj_fail = self._write_sample_project(td / "fail_proj", with_report=False, failing_test=True)
            vdir_fail = td / "fail_proj" / "vrep_fail"
            r_fail = run_salus("verify", "--report", str(vdir_fail), str(proj_fail))
            self.assertEqual(r_fail.returncode, 1)
            self.assertTrue((vdir_fail / "verification-report.json").is_file())
            self.assertTrue((vdir_fail / "verification-report.md").is_file())
            frep = json.loads((vdir_fail / "verification-report.json").read_text(encoding="utf-8"))
            self.assertEqual(frep["overall_status"], "failed")
            self.assertGreaterEqual(frep["tests"]["failed"], 1)

    def test_report_html_and_all_formats_and_determinism(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            proj = self._write_sample_project(td, with_report=False)
            (td / "src" / "app.sal").write_text(
                'module sample.app;\n\n'
                '/// Validate <dose> & "bounds" \'ok\'.\n'
                '#[req("REQ-01")]\n'
                'export fn dose(x: i32) -> i32 {\n'
                '    if x < 0 { 0 } else if x > 100 { 100 } else { x }\n'
                '}\n\n'
                '#[test("UT-01")]\n'
                '#[verifies("REQ-01")]\n'
                'fn check_dose() {\n'
                '    assert(dose(-1) == 0);\n'
                '    assert(dose(50) == 50);\n'
                '}\n\n'
                'fn main() -> i32 {\n'
                '    #[allow(plaintext, risk = "RC-01", phi = "no-phi", reason = "Isolated <test> & \'check\'")]\n'
                '    let d: i32 = dose(42);\n'
                '    io::println(f"{d}");\n'
                '    0\n'
                '}\n',
                encoding="utf-8",
            )
            out_bin = td / "app_html"

            r_html = run_salus("build", "--release", "-o", str(out_bin), "--report", str(td / "h_only"), "--report-format", "html", str(proj))
            self.assertEqual(r_html.returncode, 0, r_html.stderr)
            self.assertTrue((td / "h_only" / "build-report.html").is_file())
            self.assertFalse((td / "h_only" / "build-report.json").exists())
            self.assertFalse((td / "h_only" / "build-report.md").exists())
            for cname in ("audit.json", "provenance.json", "sbom.cdx.json", "trace.json"):
                self.assertTrue((td / "h_only" / cname).is_file(), cname)

            env_clean = {k: v for k, v in os.environ.items() if k != "SOURCE_DATE_EPOCH"}
            r_all_1 = subprocess.run(
                [str(SALUS), "build", "--release", "-o", str(out_bin), "--report", str(td / "all_1"), "--report-format=all", str(proj)],
                env=env_clean, text=True, capture_output=True, check=False,
            )
            self.assertEqual(r_all_1.returncode, 0, r_all_1.stderr)
            r_all_2 = subprocess.run(
                [str(SALUS), "build", "--release", "-o", str(out_bin), "--report", str(td / "all_2"), "--report-format", "all", str(proj)],
                env=env_clean, text=True, capture_output=True, check=False,
            )
            self.assertEqual(r_all_2.returncode, 0, r_all_2.stderr)
            for fname in ("build-report.json", "build-report.md", "build-report.html", "audit.json", "sbom.cdx.json", "trace.json", "provenance.json"):
                b1 = (td / "all_1" / fname).read_bytes()
                b2 = (td / "all_2" / fname).read_bytes()
                self.assertEqual(b1, b2, fname)

            bhtml = (td / "all_1" / "build-report.html").read_text(encoding="utf-8")
            self.assertTrue(bhtml.startswith("<!DOCTYPE html>"))
            self.assertNotIn("<script", bhtml.lower())
            self.assertNotIn("http://", bhtml)
            self.assertNotIn("https://", bhtml)
            self.assertIn("&lt;dose&gt; &amp; &quot;bounds&quot; &#39;ok&#39;", bhtml)
            self.assertIn("Isolated &lt;test&gt; &amp; &#39;check&#39;", bhtml)
            self.assertIn("clinical_regulatory_ready: false", bhtml)

            r_ver = run_salus("verify", "--report", str(td / "v_all"), "--report-format=all", "--binary", str(out_bin), str(proj))
            self.assertEqual(r_ver.returncode, 0, r_ver.stdout + r_ver.stderr)
            for fname in ("verification-report.json", "verification-report.md", "verification-report.html", "audit.json", "provenance.json", "sbom.cdx.json", "tests.json", "trace.json"):
                self.assertTrue((td / "v_all" / fname).is_file(), fname)
            vhtml = (td / "v_all" / "verification-report.html").read_text(encoding="utf-8")
            self.assertTrue(vhtml.startswith("<!DOCTYPE html>"))
            self.assertNotIn("<script", vhtml.lower())
            self.assertNotIn("http://", vhtml)
            self.assertNotIn("https://", vhtml)
            self.assertIn("UT-01", vhtml)
            self.assertIn("PASSED", vhtml)
            self.assertIn("clinical_regulatory_ready: false", vhtml)

            collide_dir = td / "html_collide"
            collide_dir.mkdir()
            (collide_dir / "build-report.html").write_text('{"salusEvidence":1,"suite":"x","results":[]}', encoding="utf-8")
            r_col = run_salus(
                "build", "-o", str(out_bin), "--report", str(collide_dir), "--report-format", "html",
                "--evidence", str(collide_dir / "build-report.html"), str(proj),
            )
            self.assertEqual(r_col.returncode, 2)

    def test_report_portable_paths_and_project_stdlib_audit_split(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            src_dir = td / "src"
            src_dir.mkdir(parents=True, exist_ok=True)
            (src_dir / "app.sal").write_text(
                'module sample.crypto_app;\n'
                'import salus.crypto;\n\n'
                '/// Compute digest for trace coverage.\n'
                '#[req("REQ-01")]\n'
                'export fn digest_tag(s: str) -> str {\n'
                '    crypto::sha256_hex(s)\n'
                '}\n\n'
                '#[test("UT-01")]\n'
                '#[verifies("REQ-01")]\n'
                'fn check_digest() {\n'
                '    let h: str = digest_tag("ok");\n'
                '    assert(text::byte_len(h) == 64);\n'
                '}\n\n'
                'fn main() -> i32 {\n'
                '    let h: str = crypto::sha256_hex("ok");\n'
                '    io::println(h);\n'
                '    0\n'
                '}\n',
                encoding="utf-8",
            )
            (td / "reqs.txt").write_text("REQ-01 # group=G-01\n", encoding="utf-8")
            proj = td / "app.salproj"
            proj.write_text(
                'entry "src/app.sal";\n'
                'checks "src";\n'
                'requirements "reqs.txt";\n'
                'report "dist/report";\n'
                'report_format "all";\n',
                encoding="utf-8",
            )
            out_bin = td / "app_crypto"
            r_build = run_salus("build", "--release", "--report", str(td / "rep"), "--report-format", "all", "-o", str(out_bin), str(proj))
            self.assertEqual(r_build.returncode, 0, r_build.stderr)
            r_ver = run_salus("verify", "--report", str(td / "vrep"), "--report-format", "all", "--binary", str(out_bin), str(proj))
            self.assertEqual(r_ver.returncode, 0, r_ver.stdout + r_ver.stderr)

            home_dir = os.path.expanduser("~")
            forbidden = [str(td), str(td.resolve())]
            if home_dir and home_dir != "/":
                forbidden.append(home_dir)

            for rdir, files in (
                (td / "rep", ("build-report.json", "build-report.md", "build-report.html", "audit.json", "provenance.json", "trace.json", "sbom.cdx.json")),
                (td / "vrep", ("verification-report.json", "verification-report.md", "verification-report.html", "audit.json", "provenance.json", "trace.json", "tests.json", "sbom.cdx.json")),
            ):
                for fname in files:
                    txt = (rdir / fname).read_text(encoding="utf-8")
                    for bad in forbidden:
                        self.assertNotIn(bad, txt, f"host path {bad!r} leaked in {rdir.name}/{fname}")

            rep = json.loads((td / "rep" / "build-report.json").read_text(encoding="utf-8"))
            aud = rep["audit"]
            self.assertEqual(aud["project_unsafe_block_count"], 0)
            self.assertGreater(aud["stdlib_unsafe_block_count"], 0)
            self.assertEqual(aud["unsafe_block_count"], aud["stdlib_unsafe_block_count"])
            self.assertEqual(aud["project_extern_function_count"], 0)
            self.assertGreater(aud["stdlib_extern_function_count"], 0)
            self.assertEqual(aud["extern_function_count"], aud["stdlib_extern_function_count"])

            audit_comp = json.loads((td / "rep" / "audit.json").read_text(encoding="utf-8"))
            unsafe_files = {u["file"] for u in audit_comp["unsafe_blocks"]}
            self.assertIn("stdlib/salus/crypto.sal", unsafe_files)
            for ufile in unsafe_files:
                self.assertTrue(ufile.startswith("stdlib/"), ufile)

            prov_comp = json.loads((td / "rep" / "provenance.json").read_text(encoding="utf-8"))
            self.assertEqual(prov_comp["entry"], "src/app.sal")

    def test_verify_report_records_actual_executed_engines_and_without_ast_counts(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            # Case 1: Single mir,native-only check file (e2.sal reproduction from #607)
            p1_dir = td / "mir_native_only"
            p1_dir.mkdir()
            (p1_dir / "e2.sal").write_text(
                "// engines: mir, native\n"
                "module t;\n"
                "#[test]\n"
                "fn only() { assert(true); }\n",
                encoding="utf-8",
            )
            p1 = p1_dir / "e2.salproj"
            p1.write_text('entry "e2.sal";\nchecks "e2.sal";\n', encoding="utf-8")
            v1 = td / "vrep_e2"
            r1 = run_salus("verify", "--report", str(v1), "--report-format", "all", str(p1))
            self.assertEqual(r1.returncode, 0, r1.stdout + r1.stderr)

            tests_json = json.loads((v1 / "tests.json").read_text(encoding="utf-8"))
            self.assertEqual(tests_json["engines"], "mir,native")
            self.assertEqual(tests_json["engine_sets"], ["mir,native"])
            self.assertEqual(tests_json["without_ast"], 1)
            self.assertEqual(tests_json["cases"][0]["engines"], ["mir", "native"])

            vrep = json.loads((v1 / "verification-report.json").read_text(encoding="utf-8"))
            self.assertEqual(vrep["tests"]["engines"], "mir,native")
            self.assertEqual(vrep["tests"]["engine_sets"], ["mir,native"])
            self.assertEqual(vrep["tests"]["without_ast"], 1)
            self.assertEqual(vrep["tests"]["unsupported"], 0)
            self.assertEqual(vrep["tests"]["cases"][0]["engines"], ["mir", "native"])

            vmd = (v1 / "verification-report.md").read_text(encoding="utf-8")
            self.assertNotIn("Three-Engine Tests", vmd)
            self.assertNotIn("`both`", vmd)
            self.assertIn("| Verification Tests (`mir, native`) |", vmd)
            self.assertIn("| Cases Without AST Comparison | `1 / 1` |", vmd)
            self.assertIn("| `mir, native` | `passed` |", vmd)

            vhtml = (v1 / "verification-report.html").read_text(encoding="utf-8")
            self.assertNotIn("Three-Engine Tests", vhtml)
            self.assertIn("Verification Tests", vhtml)
            self.assertIn("mir, native", vhtml)
            self.assertIn("Cases Without AST Comparison", vhtml)
            self.assertIn("1 / 1", vhtml)
            self.assertIn("Without AST: <code>1/1</code>", vhtml)

            # Case 2: Mixed project (one 3-engine file + one mir,native file)
            p2_dir = td / "mixed"
            (p2_dir / "checks").mkdir(parents=True)
            (p2_dir / "main.sal").write_text("module m;\nfn main() {}\n", encoding="utf-8")
            (p2_dir / "checks" / "a_three.sal").write_text(
                "module a;\n#[test]\nfn three() { assert(1 + 1 == 2); }\n",
                encoding="utf-8",
            )
            (p2_dir / "checks" / "b_two.sal").write_text(
                "// engines: mir, native\nmodule b;\n#[test]\nfn two() { assert(true); }\n",
                encoding="utf-8",
            )
            p2 = p2_dir / "mixed.salproj"
            p2.write_text('entry "main.sal";\nchecks "checks";\n', encoding="utf-8")
            v2 = td / "vrep_mixed"
            r2 = run_salus("verify", "--report", str(v2), "--report-format", "all", str(p2))
            self.assertEqual(r2.returncode, 0, r2.stdout + r2.stderr)
            vrep2 = json.loads((v2 / "verification-report.json").read_text(encoding="utf-8"))
            self.assertEqual(vrep2["tests"]["engines"], "ast,mir,native;mir,native")
            self.assertEqual(vrep2["tests"]["engine_sets"], ["ast,mir,native", "mir,native"])
            self.assertEqual(vrep2["tests"]["without_ast"], 1)
            by_name = {c["name"]: c for c in vrep2["tests"]["cases"]}
            self.assertEqual(by_name["three"]["engines"], ["ast", "mir", "native"])
            self.assertEqual(by_name["two"]["engines"], ["mir", "native"])
            vmd2 = (v2 / "verification-report.md").read_text(encoding="utf-8")
            self.assertIn("| Verification Tests (`ast, mir, native; mir, native`) |", vmd2)
            self.assertIn("| Cases Without AST Comparison | `1 / 2` |", vmd2)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
