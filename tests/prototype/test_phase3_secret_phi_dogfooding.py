#!/usr/bin/env python3
"""Phase 3 (#592) tests: pinned heap Secret<T> (-O3 wipe & unwind), FFI zeroing, default Phi<T>/PatientId,
medical stdlib dogfooding (hl7/fhir/dicom/workflow/audit), CL-72 cohort aggregation, and AST freeze."""
from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    SALUS = Path(sys.argv[1])
    UNITTEST_ARGV = [sys.argv[0], *sys.argv[2:]]
else:
    SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
    UNITTEST_ARGV = sys.argv

ABI_DIR = ROOT / "runtime/abi"
OBS_SHIM_C = ROOT / "stdlib/salus/observability_shim.c"
PACS_SHIM_C = ROOT / "stdlib/salus/pacs_bridge_shim.c"


def find_cc() -> str | None:
    for name in (os.environ.get("CC"), "clang", "cc", "gcc"):
        if name and shutil.which(name):
            return shutil.which(name)
    return None


def find_openssl_flags():
    for prefix in ("/opt/homebrew/opt/openssl@3", "/usr/local/opt/openssl@3"):
        inc = Path(prefix) / "include" / "openssl" / "ssl.h"
        if inc.is_file():
            return [f"-I{prefix}/include"], [f"-L{prefix}/lib", "-lssl", "-lcrypto"]
    pkg = shutil.which("pkg-config")
    if pkg:
        c = subprocess.run([pkg, "--cflags", "openssl"], capture_output=True, text=True)
        l = subprocess.run([pkg, "--libs", "openssl"], capture_output=True, text=True)
        if c.returncode == 0 and l.returncode == 0:
            return c.stdout.split(), l.stdout.split()
    if Path("/usr/include/openssl/ssl.h").is_file():
        return [], ["-lssl", "-lcrypto"]
    return None


def sanitizer_env():
    env = dict(os.environ)
    asan_opts = "exitcode=42:abort_on_error=0:halt_on_error=1"
    asan_opts += ":detect_leaks=0" if sys.platform == "darwin" else ":detect_leaks=1"
    env["ASAN_OPTIONS"] = asan_opts
    env["UBSAN_OPTIONS"] = "exitcode=43:halt_on_error=1:print_stacktrace=1"
    return env


UNWIND_PROBE_C = r"""
#include <stdint.h>
#include <stdio.h>

extern uint64_t salus_rt_secret_quarantine_count(void);
extern int32_t salus_rt_secret_quarantine_any_nonzero(void);
extern void salus_rt_secret_quarantine_end(void);

__attribute__((destructor))
static void salus_phase3_report_unwind_quarantine(void) {
    uint64_t cnt = salus_rt_secret_quarantine_count();
    int32_t nz = salus_rt_secret_quarantine_any_nonzero();
    fprintf(stderr, "UNWIND_QUARANTINE count=%llu nonzero=%d\n",
            (unsigned long long)cnt, (int)nz);
    fflush(stderr);
    salus_rt_secret_quarantine_end();
}
"""


class Phase3SecretPhiDogfoodingTests(unittest.TestCase):
    def run_salus(self, *args, cwd=None, input_text=None, env=None):
        return subprocess.run(
            [str(SALUS), *args],
            cwd=cwd or ROOT,
            input=input_text,
            env=env,
            capture_output=True,
            text=True,
            timeout=90,
        )

    def write_case(self, tmp: Path, rel: str, code: str) -> Path:
        p = tmp / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(textwrap.dedent(code).lstrip(), encoding="utf-8")
        return p

    def test_release_o3_pinned_secret_wipe_and_panic_unwind(self) -> None:
        cc = find_cc()
        if not cc:
            self.skipTest("no C compiler available")
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            normal_src = self.write_case(tmp, "wipe_normal.sal", """
                module p3.wipe_normal;

                extern "C" {
                    fn salus_rt_secret_quarantine_begin();
                    fn salus_rt_secret_quarantine_count() -> u64;
                    fn salus_rt_secret_quarantine_last_addr() -> u64;
                    fn salus_rt_secret_quarantine_last_size() -> i64;
                    fn salus_rt_secret_quarantine_any_nonzero() -> i32;
                    fn salus_rt_secret_quarantine_end();
                }

                struct KeyRing {
                    primary: Secret<str>;
                    raw_key: Secret<[u8; 32]>;
                }

                enum KeySlot {
                    Active(Secret<i64>),
                    Empty,
                }

                fn consume_secret(s: Secret<str>) -> i32 {
                    s.byte_len()
                }

                fn main() {
                    #[safety("test-only quarantine probe for -O3 secret wipe verification")]
                    unsafe { salus_rt_secret_quarantine_begin(); }

                    {
                        let s1 = Secret::new("TOP-SECRET-KEY-MATERIAL-ALPHA-01");
                        let _ = s1.try_mlock();
                        let len1 = consume_secret(s1);
                        io::println(f"moved_len={len1}");

                        var s2 = Secret::new("OVERWRITTEN-SECRET-VALUE-00001");
                        s2 = Secret::new("REPLACEMENT-SECRET-VALUE-00002");
                        io::println(f"reassigned_len={s2.byte_len()}");

                        let raw = bytes::from_text("ABCD", 16);
                        let sb: Secret<Bytes> = Secret::new(raw);
                        io::println(f"bytes_len={sb.byte_len()}");

                        let arr_key: [u8; 32] = [0xA5 as u8; 32];
                        let ring = KeyRing {
                            primary: Secret::new("STRUCT-FIELD-SECRET-12345678"),
                            raw_key: Secret::new(arr_key),
                        };
                        io::println(f"ring_len={ring.primary.byte_len()}:{ring.raw_key.byte_len()}");

                        let slot = KeySlot::Active(Secret::new(0x1122334455667788 as i64));
                        match slot {
                            KeySlot::Active(k) => io::println(f"enum_len={k.byte_len()}"),
                            KeySlot::Empty => io::println("empty"),
                        }

                        var vec_s: Vec<Secret<str>> = Vec::<Secret<str>>::new();
                        vec_s.push(Secret::new("VEC-SECRET-ENTRY-0001"));
                        vec_s.push(Secret::new("VEC-SECRET-ENTRY-0002"));
                        let boxed: Box<Secret<str>> = Box::new(Secret::new("BOX-SECRET-ENTRY-0003"));
                        io::println(f"containers={vec_s.len()}:{(*boxed).byte_len()}");
                    }

                    var cnt: u64 = 0;
                    var nz: i32 = -1;
                    var last_addr: u64 = 0;
                    var last_sz: i64 = 0;
                    #[safety("read quarantine wipe counters after all Secret<T> values dropped")]
                    unsafe {
                        cnt = salus_rt_secret_quarantine_count();
                        nz = salus_rt_secret_quarantine_any_nonzero();
                        last_addr = salus_rt_secret_quarantine_last_addr();
                        last_sz = salus_rt_secret_quarantine_last_size();
                        salus_rt_secret_quarantine_end();
                    }
                    io::println(f"quarantine count_ok={cnt >= 10} nonzero={nz} addr_ok={last_addr != 0} sz_ok={last_sz > 0}");
                }
            """)
            normal_exe = tmp / "wipe_normal_rel"
            bld = self.run_salus("build", "--release", "-o", str(normal_exe), str(normal_src), cwd=tmp)
            self.assertEqual(bld.returncode, 0, bld.stdout + bld.stderr)
            run = subprocess.run([str(normal_exe)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("moved_len=32\n", run.stdout)
            self.assertIn("reassigned_len=30\n", run.stdout)
            self.assertIn("bytes_len=4\n", run.stdout)
            self.assertIn("ring_len=28:32\n", run.stdout)
            self.assertIn("enum_len=8\n", run.stdout)
            self.assertIn("containers=2:21\n", run.stdout)
            self.assertIn("quarantine count_ok=true nonzero=0 addr_ok=true sz_ok=true\n", run.stdout)

            # Panic unwind under --release (-O3): verify held Secret<T> buffers are wiped during unwind.
            probe_c = tmp / "unwind_probe.c"
            probe_o = tmp / "unwind_probe.o"
            probe_c.write_text(UNWIND_PROBE_C, encoding="utf-8")
            cc_res = subprocess.run([cc, "-O2", "-c", str(probe_c), "-o", str(probe_o)], capture_output=True, text=True)
            self.assertEqual(cc_res.returncode, 0, cc_res.stderr)

            panic_src = self.write_case(tmp, "wipe_unwind.sal", """
                module p3.wipe_unwind;

                extern "C" {
                    fn salus_rt_secret_quarantine_begin();
                }

                fn trigger_panic() {
                    let _s1 = Secret::new("UNWIND-SECRET-TEXT-0000000001");
                    let _s2: Secret<[u8; 32]> = Secret::new([0x5A as u8; 32]);
                    assert(false);
                }

                fn main() {
                    #[safety("enable secret quarantine before panic unwind")]
                    unsafe { salus_rt_secret_quarantine_begin(); }
                    trigger_panic();
                }
            """)
            panic_exe = tmp / "wipe_unwind_rel"
            bld2 = self.run_salus(
                "build", "--release", "--link-arg", str(probe_o), "-o", str(panic_exe), str(panic_src), cwd=tmp,
            )
            self.assertEqual(bld2.returncode, 0, bld2.stdout + bld2.stderr)
            run2 = subprocess.run([str(panic_exe)], capture_output=True, text=True, timeout=30)
            self.assertNotEqual(run2.returncode, 0, run2.stderr)
            m = re.search(r"UNWIND_QUARANTINE count=(\d+) nonzero=(\d+)", run2.stderr)
            self.assertIsNotNone(m, run2.stderr)
            self.assertGreaterEqual(int(m.group(1)), 2, run2.stderr)
            self.assertEqual(int(m.group(2)), 0, run2.stderr)

    def test_release_o3_ffi_secret_buffer_immediate_zeroing(self) -> None:
        cc = find_cc()
        if not cc:
            self.skipTest("no C compiler available")
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            obs_obj = tmp / "observability_shim.o"
            cc_res = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", "-c", str(OBS_SHIM_C), "-o", str(obs_obj)],
                capture_output=True, text=True,
            )
            self.assertEqual(cc_res.returncode, 0, cc_res.stderr)

            src = self.write_case(tmp, "ffi_wipe.sal", """
                module p3.ffi_wipe;
                import salus.crypto;
                import salus.audit;
                import salus.env;

                extern "C" {
                    fn salus_rt_secret_quarantine_begin();
                    fn salus_rt_secret_cstr_wipe_count() -> u64;
                    fn salus_rt_secret_cstr_quarantine_any_nonzero() -> i32;
                    fn salus_rt_secret_quarantine_end();
                }

                fn main() {
                    let audit_path = env::arg(0);
                    let ckpt_path = env::arg(1);
                    #[safety("enable secret quarantine for FFI staging buffer wipe verification")]
                    unsafe { salus_rt_secret_quarantine_begin(); }

                    let hmac_key = Secret::new("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
                    let aead_key = Secret::new("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
                    let nonce = "000102030405060708090a0b0c0d0e0f1011121314151617";
                    let pid = PatientId::new("MRN-FFI-42");

                    let mac1 = crypto::hmac_sha256_hex_secret(&hmac_key, "payload-1");
                    let mac2 = crypto::keyed_blake2b_hex_secret(&hmac_key, "payload-1");
                    let pseudo = crypto::pseudonymize_patient_id(&hmac_key, &pid);
                    let sealed = crypto::aead_seal_hex_secret(&aead_key, nonce, "ad", "clinical-secret").unwrap_or("");
                    let opened = crypto::aead_open_str_secret(&aead_key, nonce, "ad", sealed).unwrap_or("");

                    match audit::open_raii(audit_path) {
                        Ok(a) => {
                            var log = a;
                            let _ = log.append("actor", "CHECK", "res-1", 1700000000000);
                        },
                        Err(_) => assert(false),
                    }
                    let wrc = audit::write_checkpoint_secret(audit_path, ckpt_path, &hmac_key);
                    let vrc = audit::verify_with_checkpoint_secret(audit_path, ckpt_path, &hmac_key);

                    var wipes: u64 = 0;
                    var nz: i32 = -1;
                    #[safety("inspect FFI secret C-string wipe counters")]
                    unsafe {
                        wipes = salus_rt_secret_cstr_wipe_count();
                        nz = salus_rt_secret_cstr_quarantine_any_nonzero();
                        salus_rt_secret_quarantine_end();
                    }
                    io::println(f"crypto_ok={text::byte_len(mac1) == 64}:{text::byte_len(mac2) == 64}:{text::byte_len(pseudo) == 64}:{opened == \"clinical-secret\"}");
                    io::println(f"audit_ok={wrc == 0}:{vrc == 0}");
                    io::println(f"ffi_wipe count_ok={wipes >= 8} nonzero={nz}");
                }
            """)
            exe = tmp / "ffi_wipe_rel"
            bld = self.run_salus(
                "build", "--release", "--link-arg", str(obs_obj), "-o", str(exe), str(src), cwd=tmp,
            )
            self.assertEqual(bld.returncode, 0, bld.stdout + bld.stderr)
            run = subprocess.run(
                [str(exe), str(tmp / "a.audit"), str(tmp / "a.ckpt")],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("crypto_ok=true:true:true:true\n", run.stdout)
            self.assertIn("audit_ok=true:true\n", run.stdout)
            self.assertIn("ffi_wipe count_ok=true nonzero=0\n", run.stdout)

    def test_sanitize_native_secret_phi_fhir_dom(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            src = self.write_case(tmp, "asan_p3.sal", r"""
                module p3.asan_check;
                import salus.hl7;
                import salus.fhir;
                import salus.crypto;

                fn main() {
                    let key = Secret::new("asan-pseudonymization-key-32bytes");
                    let raw = "MSH|^~\\&|HIS|HOSP|GW|CLINIC|20261228100000||ADT^A01|M-1|P|2.5.1\rPID|1||MRN-ASAN-9||KIM^HANA||19910505|F";
                    let msg = match hl7::parse(raw) { Ok(m) => m, Err(_) => return };
                    let pid = match msg.patient_id() { Some(p) => p, None => return };
                    let expected = PatientId::new("  MRN-ASAN-9 ");
                    assert(hl7::pid_matches_patient(&msg, &expected));
                    let masked = match msg.patient_family_name_phi() {
                        Some(f) => hl7::mask_phi_identifier(f),
                        None => Phi::new("****"),
                    };
                    let _ = masked.clone();

                    let pat = fhir::FhirPatient {
                        id: pid.clone(),
                        family: msg.patient_family_name_phi(),
                        given: msg.patient_given_name_phi(),
                        birth_date: msg.patient_birth_date_phi(),
                        gender: Some("female"),
                    };
                    let pj = fhir::build_patient_json(&pat, &key).unwrap_or("");
                    assert(!text::contains(pj, "MRN-ASAN-9") && !text::contains(pj, "KIM"));

                    let obs_doc = "{\"resourceType\":\"Observation\",\"id\":\"obs-glu\",\"status\":\"final\",\"code\":{\"coding\":[{\"system\":\"http://loinc.org\",\"code\":\"2345-7\",\"display\":\"Glucose\"}]},\"valueQuantity\":{\"value\":95.0,\"unit\":\"mg/dL\",\"system\":\"http://unitsofmeasure.org\",\"code\":\"mg/dL\"},\"subject\":{\"reference\":\"Patient/MRN-ASAN-9\"}}";
                    let obs = match fhir::parse_observation(obs_doc) { Ok(o) => o, Err(_) => return };
                    assert(obs.code.as_str() == "2345-7");
                    assert(fhir::observation_matches_patient(&obs, &expected));

                    var ages: Vec<Phi<i32>> = Vec::<Phi<i32>>::new();
                    ages.push(Phi::new(30));
                    ages.push(Phi::new(40));
                    ages.push(Phi::new(50));
                    let sl: &[Phi<i32>] = &ages[..];
                    let total_age = Phi::aggregate_sum_i32(sl, 3).unwrap_or(0);
                    assert(total_age == 120);
                    io::println("ASAN_P3_OK");
                }
            """)
            exe = tmp / "asan_p3"
            bld = self.run_salus("build", "--sanitize-native", "-o", str(exe), str(src), cwd=tmp)
            self.assertEqual(bld.returncode, 0, bld.stdout + bld.stderr)
            run = subprocess.run([str(exe)], env=sanitizer_env(), capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertEqual(run.stdout, "ASAN_P3_OK\n")

    def test_mir_and_native_clinical_dogfooding_parity(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            src = self.write_case(tmp, "dogfood_parity.sal", r"""
                module p3.dogfood_parity;
                import salus.hl7;
                import salus.fhir;
                import salus.crypto;

                fn main() {
                    let key = Secret::new("parity-pseudonym-key-32-bytes-01");
                    let raw = "MSH|^~\\&|HIS|HOSP|GW|CLINIC|20261228100000||ADT^A01|M-2|P|2.5.1\rPID|1||MRN-PARITY-7||PARK^JIHOON||19840711|M";
                    let msg = match hl7::parse(raw) { Ok(m) => m, Err(_) => return };
                    let pid = match msg.patient_id() { Some(p) => p, None => return };
                    let exp = PatientId::new("MRN-PARITY-7");
                    io::println(f"hl7_match={hl7::pid_matches_patient(&msg, &exp)}");

                    // FHIR Observation: mg/dL -> 10x mg/L, [degF] -> Cel, ISMP forbidden unit rejected
                    let glu_doc = "{\"resourceType\":\"Observation\",\"id\":\"obs-g\",\"status\":\"final\",\"code\":{\"coding\":[{\"system\":\"http://loinc.org\",\"code\":\"2345-7\"}]},\"valueQuantity\":{\"value\":100.0,\"code\":\"mg/dL\"},\"subject\":{\"reference\":\"Patient/MRN-PARITY-7\"}}";
                    match fhir::parse_observation(glu_doc) {
                        Ok(o) => {
                            io::println(f"loinc={o.code.as_str()} subj={fhir::observation_matches_patient(&o, &exp)}");
                            match o.quantity {
                                Some(fhir::ClinicalQuantity::MgPerL(v)) => {
                                    io::println(f"glu_mg_l={v > 999.9[mg/L] && v < 1000.1[mg/L]}");
                                },
                                _ => io::println("glu_bad"),
                            }
                        },
                        Err(e) => io::println(e.code),
                    }

                    let temp_doc = "{\"resourceType\":\"Observation\",\"id\":\"obs-t\",\"status\":\"final\",\"code\":{\"coding\":[{\"system\":\"http://loinc.org\",\"code\":\"8310-5\"}]},\"valueQuantity\":{\"value\":98.6,\"code\":\"[degF]\"}}";
                    match fhir::parse_observation(temp_doc) {
                        Ok(o) => match o.quantity {
                            Some(fhir::ClinicalQuantity::Celsius(c)) => {
                                io::println(f"temp_cel={c > 36.9[Cel] && c < 37.1[Cel]}");
                            },
                            _ => io::println("temp_bad"),
                        },
                        Err(e) => io::println(e.code),
                    }

                    let ismp_doc = "{\"resourceType\":\"Observation\",\"id\":\"obs-bad\",\"status\":\"final\",\"code\":{\"coding\":[{\"system\":\"http://loinc.org\",\"code\":\"2345-7\"}]},\"valueQuantity\":{\"value\":10.0,\"code\":\"U\"}}";
                    match fhir::parse_observation(ismp_doc) {
                        Ok(_) => io::println("ismp_unexpected"),
                        Err(e) => io::println(f"ismp={e.code}"),
                    }

                    // CL-72 cohort threshold: a caller threshold below the floor of 3 never unwraps
                    var vals: Vec<Phi<i32>> = Vec::<Phi<i32>>::new();
                    vals.push(Phi::new(10));
                    vals.push(Phi::new(20));
                    let sl: &[Phi<i32>] = &vals[..];
                    io::println(f"cohort_lt={Phi::aggregate_count(sl, 3).is_none()}");
                    io::println(f"cohort_floor={Phi::aggregate_count(sl, 2).is_none()}:{Phi::aggregate_sum_i32(sl, 2).is_none()}");
                    vals.push(Phi::new(30));
                    let sl3: &[Phi<i32>] = &vals[..];
                    io::println(f"cohort_ge={Phi::aggregate_count(sl3, 3).unwrap_or(-1)}:{Phi::aggregate_sum_i32(sl3, 3).unwrap_or(-1)}");

                    let mac = crypto::pseudonymize_patient_id(&key, &pid);
                    io::println(f"pseudo_len={text::byte_len(mac)}");
                }
            """)
            expected = (
                "hl7_match=true\n"
                "loinc=2345-7 subj=true\n"
                "glu_mg_l=true\n"
                "temp_cel=true\n"
                "ismp=E_FHIR_ISMP_UNIT\n"
                "cohort_lt=true\n"
                "cohort_floor=true:true\n"
                "cohort_ge=3:60\n"
                "pseudo_len=64\n"
            )
            for engine in ("mir", "native"):
                with self.subTest(engine=engine):
                    res = self.run_salus("run", "--engine", engine, str(src), cwd=tmp)
                    self.assertEqual(res.returncode, 0, f"{engine}: {res.stderr}")
                    self.assertEqual(res.stdout, expected)

    def test_dicom_raii_ps315_lps_ras_and_store_scp_native(self) -> None:
        cc = find_cc()
        if not cc:
            self.skipTest("no C compiler available")
        ossl = find_openssl_flags()
        cflags, ldflags = ossl if ossl else (["-DSALUS_PACS_NO_TLS=1"], [])
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            (tmp / "store").mkdir()
            shim_obj = tmp / "pacs_bridge_shim.o"
            cc_res = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", *cflags, "-c", str(PACS_SHIM_C), "-o", str(shim_obj)],
                capture_output=True, text=True,
            )
            self.assertEqual(cc_res.returncode, 0, cc_res.stderr)

            src = self.write_case(tmp, "dicom_p3.sal", r"""
                module p3.dicom_dogfood;
                import salus.dicom;
                import salus.env;

                fn main() {
                    let store_dir = env::arg(0);
                    let d = match dicom::open_new() { Ok(v) => v, Err(_) => return };
                    var ds = d;
                    let r1 = ds.set(dicom::tag_patient_id(), "LO", "DICOM-MRN-77").is_ok();
                    let r2 = ds.set(dicom::tag_patient_name(), "PN", "KIM^SOO").is_ok();
                    let r3 = ds.set(dicom::tag_patient_birth_date(), "DA", "19880910").is_ok();
                    let r4 = ds.set(dicom::tag_modality(), "CS", "CT").is_ok();
                    let r5 = ds.set(dicom::tag_image_position_patient(), "DS", "10.0\\-20.0\\30.0").is_ok();
                    assert(r1 && r2 && r3 && r4 && r5);

                    // Plain getters blocked on PS3.15 tags
                    let g1 = ds.get(dicom::tag_patient_id()).is_none();
                    let g2 = ds.get(dicom::tag_patient_name()).is_none();
                    let g3 = ds.attr(dicom::tag_patient_birth_date()).is_err();
                    assert(g1 && g2 && g3);

                    // Protected getters & coordinate frame conversion (LPS -> RAS flips X and Y)
                    let exp = PatientId::new("DICOM-MRN-77");
                    let m_ok = ds.matches_patient(&exp).unwrap_or(false);
                    let bd_ok = ds.patient_birth_date_phi().unwrap_or(None).is_some();
                    assert(m_ok && bd_ok);

                    let p_lps: Point3<Lps> = match ds.image_position_lps() { Ok(p) => p, Err(_) => return };
                    let p_ras: Point3<Ras> = match ds.image_position_ras() { Ok(p) => p, Err(_) => return };
                    let expected_lps = Point3::<Lps>::new(10.0[mm], -20.0[mm], 30.0[mm]);
                    let expected_ras = Point3::<Ras>::new(-10.0[mm], 20.0[mm], 30.0[mm]);
                    assert(p_lps.distance(expected_lps) == 0.0[mm] && p_ras.distance(expected_ras) == 0.0[mm]);

                    // RAII DicomStoreScp: auto-stops on drop without manual raw handle cleanup
                    {
                        let scp = match dicom::open_store_scp("SALUS_P3_SCP", 0, store_dir) {
                            Ok(s) => s,
                            Err(_) => return,
                        };
                        let port = scp.port();
                        assert(port > 0);
                        let echo_rc = dicom::c_echo("127.0.0.1", port, "SCU_P3", "SALUS_P3_SCP", 5000);
                        let store_ok = ds.c_store("127.0.0.1", port, "SCU_P3", "SALUS_P3_SCP", 5000).is_ok();
                        let recv_n = scp.received_count();
                        assert(echo_rc == 0 && store_ok && recv_n == 1);
                    }
                    io::println("DICOM_P3_RAII_OK");
                }
            """)
            exe = tmp / "dicom_p3"
            cmd = ["build", "--link-arg", str(shim_obj)]
            for flag in ldflags:
                cmd.extend(["--link-arg", flag])
            cmd.extend(["-o", str(exe), str(src)])
            bld = self.run_salus(*cmd, cwd=tmp)
            self.assertEqual(bld.returncode, 0, bld.stdout + bld.stderr)
            run = subprocess.run([str(exe), str(tmp / "store")], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertEqual(run.stdout, "DICOM_P3_RAII_OK\n")

    def test_compile_rejections_and_ast_freeze_repl(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            rejects = [
                ("secret_println.sal", "module r1; fn main() { let s = Secret::new(\"a\"); io::println(s); }", "E_PHI"),
                ("secret_fstr.sal", "module r2; fn main() { let s = Secret::new(\"a\"); let _ = f\"{s}\"; }", "E_PHI"),
                ("secret_log.sal", "module r3; fn main() { let s = Secret::new(\"a\"); log::info(s); }", "E_PHI"),
                ("secret_audit.sal", "module r4; fn main() { let s = Secret::new(\"a\"); trace::audit(s); }", "E_PHI"),
                ("secret_clone.sal", "module r5; fn main() { let s = Secret::new(\"a\"); let _ = s.clone(); }", "E_PHI"),
                ("secret_reveal.sal", "module r6; fn main() { let s = Secret::new(\"a\"); let _ = s.reveal(\"ok\"); }", "E_PHI"),
                ("secret_eq.sal", "module r7; fn main() { let a = Secret::new(\"a\"); let b = Secret::new(\"a\"); let _ = a == b; }", "E_PHI"),
                ("secret_arc.sal", "module r8; fn main() { let _ = Arc::new(Secret::new(\"a\")); }", "E_PHI"),
                ("secret_move.sal", "module r9; fn take(s: Secret<str>) -> i32 { s.byte_len() } fn main() { let s = Secret::new(\"a\"); let _ = take(s); let _ = take(s); }", "E_MOVE"),
                ("pid_eq.sal", "module r10; fn main() { let a = PatientId::new(\"1\"); let b = PatientId::new(\"1\"); let _ = a == b; }", "E_PHI"),
            ]
            for name, code, err_code in rejects:
                with self.subTest(case=name):
                    p = self.write_case(tmp, name, code)
                    res = self.run_salus("check", str(p), cwd=tmp)
                    self.assertEqual(res.returncode, 1, res.stderr)
                    self.assertIn(f"[{err_code}]", res.stderr)

            # AST freeze rejection on --engine ast + REPL survival after E_AST cell
            frozen_src = self.write_case(tmp, "frozen.sal", """
                module p3.frozen;
                fn main() {
                    let s = Secret::new("abc");
                    io::println(s.byte_len());
                }
            """)
            ast_res = self.run_salus("run", "--engine", "ast", str(frozen_src), cwd=tmp)
            self.assertEqual(ast_res.returncode, 1, ast_res.stderr)
            self.assertIn("[E_AST]", ast_res.stderr)

            repl_in = "let _s = Secret::new(\"abc\");\n1 + 2\n:quit\n"
            repl_ast = self.run_salus("repl", "--engine", "ast", input_text=repl_in, cwd=tmp)
            self.assertEqual(repl_ast.returncode, 0, repl_ast.stderr)
            self.assertIn("[E_AST]", repl_ast.stderr)
            self.assertIn("3", repl_ast.stdout)

            repl_mir = self.run_salus("repl", input_text=repl_in, cwd=tmp)
            self.assertEqual(repl_mir.returncode, 0, repl_mir.stderr)
            self.assertEqual(repl_mir.stderr, "", repl_mir.stderr)
            self.assertIn("3", repl_mir.stdout)


if __name__ == "__main__":
    unittest.main(argv=UNITTEST_ARGV)
