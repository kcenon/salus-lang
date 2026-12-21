#!/usr/bin/env python3
"""Unit R6 tests: DICOM Part 10 I/O with Korean UTF-8 (ISO_IR 192), PS3.15
de-identification, HL7 ORM^O01 -> DICOM MWL bridge C ABI (salus_rt_dicom_*,
salus_rt_bridge_*), and guarded kcenon::pacs + dicom_bridge adapter syntax.
"""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
SHIM_C = ROOT / "stdlib/salus/pacs_bridge_shim.c"
ABI_DIR = ROOT / "runtime/abi"
ADAPTER_SRC = ROOT / "runtime/adapters/kcenon_pacs_bridge_adapter.cpp"


def find_cc():
    for name in (os.environ.get("CC"), "clang", "cc", "gcc"):
        if name and shutil.which(name):
            return shutil.which(name)
    return None


def find_cxx():
    for name in (os.environ.get("SALUS_CLANGXX"), "clang++", "c++", "g++"):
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


def generate_mtls_certs(tmpdir: Path):
    openssl = shutil.which("openssl")
    if not openssl:
        return None
    (tmpdir / "server_ext.cnf").write_text(
        "[v3_req]\nsubjectAltName = IP:127.0.0.1,IP:::1,DNS:localhost\nextendedKeyUsage = serverAuth\n",
        encoding="utf-8",
    )
    (tmpdir / "client_ext.cnf").write_text(
        "[v3_req]\nextendedKeyUsage = clientAuth\n",
        encoding="utf-8",
    )

    def run_ossl(*args):
        res = subprocess.run([openssl, *args], cwd=tmpdir, capture_output=True, text=True, timeout=30)
        if res.returncode != 0:
            raise RuntimeError(f"openssl {' '.join(args)} failed:\n{res.stderr}")

    run_ossl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
             "-subj", "/CN=SalusPacsTestCA", "-keyout", "ca.key", "-out", "ca.pem")
    run_ossl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
             "-subj", "/CN=SalusUntrustedCA", "-keyout", "bad_ca.key", "-out", "bad_ca.pem")
    run_ossl("req", "-newkey", "rsa:2048", "-nodes",
             "-subj", "/CN=127.0.0.1", "-keyout", "server.key", "-out", "server.csr")
    run_ossl("x509", "-req", "-in", "server.csr", "-CA", "ca.pem", "-CAkey", "ca.key",
             "-CAcreateserial", "-out", "server.pem", "-days", "1",
             "-extfile", str(tmpdir / "server_ext.cnf"), "-extensions", "v3_req")
    run_ossl("req", "-newkey", "rsa:2048", "-nodes",
             "-subj", "/CN=SalusPacsClient", "-keyout", "client.key", "-out", "client.csr")
    run_ossl("x509", "-req", "-in", "client.csr", "-CA", "ca.pem", "-CAkey", "ca.key",
             "-CAcreateserial", "-out", "client.pem", "-days", "1",
             "-extfile", str(tmpdir / "client_ext.cnf"), "-extensions", "v3_req")
    return {
        "ca": str(tmpdir / "ca.pem"),
        "bad_ca": str(tmpdir / "bad_ca.pem"),
        "server_cert": str(tmpdir / "server.pem"),
        "server_key": str(tmpdir / "server.key"),
        "client_cert": str(tmpdir / "client.pem"),
        "client_key": str(tmpdir / "client.key"),
    }


PACS_PROGRAM = """
module pacs_bridge_test;
import salus.dicom;
import salus.env;
import salus.fs;

export fn main() -> i32 {
    if dicom::backend_name() != "standalone-dicom" { return 10; }
    let dcm_path: str = env::arg(0);
    let bad_path: str = env::arg(1);
    let dup_path: str = env::arg(2);

    // 1. Bridge HL7 ORM^O01 -> DICOM MWL dataset (with Korean UTF-8 name + ISO_IR 192).
    let ds: i32 = dicom::new_dataset();
    if ds < 1 { return 11; }

    let orm: str = "MSH|^~\\\\&|HIS|HOSP|RIS|PACS|20261211||ORM^O01|M1|P|2.5\\nPID|1||PAT-KR-01||홍길동^Hong||19850101|M\\nOBR|1||ACC-2026-01|CT-CHEST||||||||||||||||||||CT";
    if dicom::bridge_hl7_orm_to_mwl(orm, ds) != 0 { return 12; }
    if dicom::get_tag(ds, "00080005") != "ISO_IR 192" { return 13; }
    if dicom::get_tag(ds, "00100020") != "PAT-KR-01" { return 14; }
    if dicom::get_tag(ds, "00100010") != "홍길동^Hong" { return 15; }
    if dicom::get_tag(ds, "00080050") != "ACC-2026-01" { return 16; }
    if dicom::get_tag(ds, "00080060") != "CT" { return 17; }

    // 2. Add a 4-byte length VR (UT > 256B), StudyDate, StudyInstanceUID, and private tag,
    //    then write real DICOM Part 10 file (with Group 0002 File Meta + sorted tags) and read back.
    if dicom::set_tag(ds, "00080020", "DA", "20261213") != 0 { return 42; }
    if dicom::set_tag(ds, "0020000D", "UI", "1.2.840.10008.99.1") != 0 { return 43; }
    if dicom::set_tag(ds, "00090010", "LO", "PRIVATE-CREATOR-PHI") != 0 { return 44; }
    let long_note: str = "Clinical narrative text exceeding legacy 256-byte limit: AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
    if dicom::set_tag(ds, "0040A160", "UT", long_note) != 0 { return 45; }
    if dicom::write_part10(ds, dcm_path) != 0 { return 18; }
    if dicom::free_dataset(ds) != 0 { return 19; }

    let ds2: i32 = dicom::read_part10(dcm_path);
    if ds2 < 1 { return 20; }
    if dicom::get_tag(ds2, "00100010") != "홍길동^Hong" { return 21; }
    if dicom::get_tag(ds2, "00080050") != "ACC-2026-01" { return 22; }
    if dicom::get_tag(ds2, "0040A160") != long_note { return 46; }

    // 3. Allow-list PS3.15 Basic Profile de-identification must scrub PHI, strip unlisted PHI/curves/overlays/private tags, and remap UIDs.
    //    Also verify N10-L7: set_tag rejects binary/non-string VRs ("OB", "US") and unknown VRs ("ZZ") with -1 (SALUS_PACS_ERR_INVALID).
    if dicom::set_tag(ds2, "50003000", "OB", "CURVE-DATA") != -1 { return 78; }
    if dicom::set_tag(ds2, "00280010", "US", "512") != -1 { return 79; }
    if dicom::set_tag(ds2, "00100010", "ZZ", "BAD") != -1 { return 80; }
    if dicom::set_tag(ds2, "00101000", "LO", "ALT-PAT-999") != 0 { return 29; }
    if dicom::set_tag(ds2, "001021B0", "LT", "UNLISTED-PHI-HISTORY") != 0 { return 61; }
    if dicom::set_tag(ds2, "00380010", "LO", "ADMISSION-99") != 0 { return 62; }
    if dicom::set_tag(ds2, "50002500", "LO", "CURVE-LABEL") != 0 { return 63; }
    if dicom::set_tag(ds2, "00200052", "UI", "1.2.840.10008.99.52") != 0 { return 54; }
    if dicom::set_tag(ds2, "60000022", "LO", "OVERLAY-DESC") != 0 { return 55; }
    if dicom::set_tag(ds2, "00280301", "CS", "NO") != 0 { return 23; }
    if dicom::deidentify_ps315(ds2) != 0 { return 23; }
    if dicom::get_tag(ds2, "00100010") != "ANONYMIZED" { return 24; }
    let anon_pat: str = dicom::get_tag(ds2, "00100020");
    if anon_pat == "" || anon_pat == "PAT-KR-01" || anon_pat == "홍길동^Hong" { return 25; }
    if dicom::get_tag(ds2, "00101000") != "" { return 30; }
    if dicom::get_tag(ds2, "001021B0") != "" { return 64; }
    if dicom::get_tag(ds2, "00380010") != "" { return 65; }
    if dicom::get_tag(ds2, "50002500") != "" { return 66; }
    if dicom::get_tag(ds2, "00080020") != "" { return 47; }
    if dicom::get_tag(ds2, "00090010") != "" { return 48; }
    if dicom::get_tag(ds2, "60000022") != "" { return 56; }
    let remapped_uid: str = dicom::get_tag(ds2, "0020000D");
    if remapped_uid == "" || remapped_uid == "1.2.840.10008.99.1" { return 49; }
    let remapped_for: str = dicom::get_tag(ds2, "00200052");
    if remapped_for == "" || remapped_for == "1.2.840.10008.99.52" { return 57; }
    if dicom::get_tag(ds2, "00120062") != "YES" { return 26; }
    if dicom::free_dataset(ds2) != 0 { return 27; }

    // 3e. M-2 / CL-57 Burned-In Annotation: YES, YES\r, PARTIAL, UNKNOWN, and absent 0028,0301 must fail closed;
    //     spoofed VR on metadata tags (UT in 0008,0060) and duplicate Part 10 tags must be rejected;
    //     bad ORC codes (ca, ER) and non-zero MSH / multi-PID ORM->MWL must fail closed.
    let ds_burn: i32 = dicom::new_dataset();
    if ds_burn < 1 { return 69; }
    if dicom::deidentify_ps315(ds_burn) == 0 { return 71; }
    if dicom::set_tag(ds_burn, "00280301", "CS", "YES") != 0 { return 70; }
    if dicom::deidentify_ps315(ds_burn) == 0 { return 71; }
    if dicom::set_tag(ds_burn, "00280301", "CS", "YES\\r") != 0 { return 70; }
    if dicom::deidentify_ps315(ds_burn) == 0 { return 71; }
    if dicom::set_tag(ds_burn, "00280301", "CS", "PARTIAL") != 0 { return 70; }
    if dicom::deidentify_ps315(ds_burn) == 0 { return 71; }
    if dicom::set_tag(ds_burn, "00280301", "CS", "NO") != 0 { return 70; }
    if dicom::set_tag(ds_burn, "00080060", "UT", "CT\\nINJECTED-PHI") != 0 { return 81; }
    if dicom::deidentify_ps315(ds_burn) != 0 { return 82; }
    if dicom::get_tag(ds_burn, "00080060") != "" { return 83; }
    if dicom::free_dataset(ds_burn) != 0 { return 72; }

    let ds_multi_pat: i32 = dicom::new_dataset();
    let ds_multi_pat2: i32 = dicom::new_dataset();
    if ds_multi_pat < 1 || ds_multi_pat2 < 1 { return 84; }
    if dicom::set_tag(ds_multi_pat, "00280301", "CS", "NO") != 0 || dicom::set_tag(ds_multi_pat, "00100020", "LO", "MRN-ALPHA") != 0 { return 85; }
    if dicom::set_tag(ds_multi_pat2, "00280301", "CS", "NO") != 0 || dicom::set_tag(ds_multi_pat2, "00100020", "LO", "MRN-BETA") != 0 { return 86; }
    if dicom::deidentify_ps315(ds_multi_pat) != 0 || dicom::deidentify_ps315(ds_multi_pat2) != 0 { return 87; }
    if dicom::get_tag(ds_multi_pat, "00100020") == dicom::get_tag(ds_multi_pat2, "00100020") { return 88; }
    if dicom::free_dataset(ds_multi_pat) != 0 || dicom::free_dataset(ds_multi_pat2) != 0 { return 89; }

    // 3d. HL7 multi-ORC cancel guard, SC+ORC-5 cancel, empty MSH-9, VM injection, unknown MSH-18, and EUC-KR charset.
    let ds4: i32 = dicom::new_dataset();
    if ds4 < 1 { return 50; }
    let multi_orc_cancel: str = "MSH|^~\\\\&|HIS|HOSP|RIS|PACS|20261211||ORM^O01|M2|P|2.5\\rPID|1||P1||Kim^A\\rORC|NW|O1\\rORC|CA|O2\\rOBR|1||ACC-2|CT";
    if dicom::bridge_hl7_orm_to_mwl(multi_orc_cancel, ds4) == 0 { return 51; }
    let sc_cancel: str = "MSH|^~\\\\&|HIS|HOSP|RIS|PACS|20261211||ORM^O01|M2|P|2.5\\rPID|1||P1||Kim^A\\rORC|SC|O1|||CA\\rOBR|1||ACC-2|CT";
    if dicom::bridge_hl7_orm_to_mwl(sc_cancel, ds4) == 0 { return 58; }
    let lc_cancel: str = "MSH|^~\\\\&|HIS|HOSP|RIS|PACS|20261211||ORM^O01|M2|P|2.5\\rPID|1||P1||Kim^A\\rORC|ca|O1\\rOBR|1||ACC-2|CT";
    if dicom::bridge_hl7_orm_to_mwl(lc_cancel, ds4) == 0 { return 90; }
    let er_status: str = "MSH|^~\\\\&|HIS|HOSP|RIS|PACS|20261211||ORM^O01|M2|P|2.5\\rPID|1||P1||Kim^A\\rORC|SC|O1|||ER\\rOBR|1||ACC-2|CT";
    if dicom::bridge_hl7_orm_to_mwl(er_status, ds4) == 0 { return 91; }
    let multi_pid: str = "MSH|^~\\\\&|HIS|HOSP|RIS|PACS|20261211||ORM^O01|M2|P|2.5\\rPID|1||P1||Kim^A\\rPID|2||P2||Lee^B\\rOBR|1||ACC-2|CT";
    if dicom::bridge_hl7_orm_to_mwl(multi_pid, ds4) == 0 { return 92; }
    let empty_msh9: str = "MSH|^~\\\\&|HIS|HOSP|RIS|PACS|20261211|||M3|P|2.5\\rPID|1||P1||Kim^A\\rOBR|1||ACC-3|CT";
    if dicom::bridge_hl7_orm_to_mwl(empty_msh9, ds4) == 0 { return 52; }
    let vm_inject: str = "MSH|^~\\\\&|HIS|HOSP|RIS|PACS|20261211||ORM^O01|M3|P|2.5\\rPID|1||P1\\\\E\\\\INJ||Kim^A\\rOBR|1||ACC-3|CT";
    if dicom::bridge_hl7_orm_to_mwl(vm_inject, ds4) == 0 { return 67; }
    let bad_msh18: str = "MSH|^~\\\\&|HIS|HOSP|RIS|PACS|20261211||ORM^O01|M4|P|2.5||||||UNKNOWN-CS\\rPID|1||P2||Kim^B\\rOBR|1||ACC-4|MR";
    if dicom::bridge_hl7_orm_to_mwl(bad_msh18, ds4) == 0 { return 68; }
    let euckr_orm: str = "MSH|^~\\\\&|HIS|HOSP|RIS|PACS|20261211||ORM^O01|M4|P|2.5||||||EUC-KR\\rPID|1||P2||DOE^JOHN^Q^JR^DR^MD^L\\rOBR|1||ACC-4|MR";
    if dicom::bridge_hl7_orm_to_mwl(euckr_orm, ds4) != 0 { return 59; }
    if dicom::get_tag(ds4, "00080005") != "ISO 2022 IR 149" { return 60; }
    if dicom::get_tag(ds4, "00100010") != "DOE^JOHN^Q^DR^JR" { return 73; }
    // L-1 fail-closed checks: escaped separator (\\S\\), PN group separator '=',
    // and N9-L4 non-ASCII under non-UTF-8 MSH-18 must all fail closed.
    let esc_xpn_orm: str = "MSH|^~\\\\&|HIS|HOSP|RIS|PACS|20261211||ORM^O01|M5|P|2.5\\rPID|1||P3||DOE\\\\S\\\\X^JOHN^Q^JR^DR\\rOBR|1||ACC-5|CT";
    if dicom::bridge_hl7_orm_to_mwl(esc_xpn_orm, ds4) == 0 { return 74; }
    let eq_xpn_orm: str = "MSH|^~\\\\&|HIS|HOSP|RIS|PACS|20261211||ORM^O01|M6|P|2.5\\rPID|1||P4||DOE=X^JOHN\\rOBR|1||ACC-6|CT";
    if dicom::bridge_hl7_orm_to_mwl(eq_xpn_orm, ds4) == 0 { return 75; }
    let latin1_utf8_orm: str = "MSH|^~\\\\&|HIS|HOSP|RIS|PACS|20261211||ORM^O01|M7|P|2.5||||||8859/1\\rPID|1||P5||M\u00fcller^Hans\\rOBR|1||ACC-7|CT";
    if dicom::bridge_hl7_orm_to_mwl(latin1_utf8_orm, ds4) != -4 { return 76; }
    let euckr_utf8_orm: str = "MSH|^~\\\\&|HIS|HOSP|RIS|PACS|20261211||ORM^O01|M8|P|2.5||||||EUC-KR\\rPID|1||P6||\ud64d\uae38\ub3d9^Hong\\rOBR|1||ACC-8|MR";
    if dicom::bridge_hl7_orm_to_mwl(euckr_utf8_orm, ds4) != -4 { return 77; }
    if dicom::free_dataset(ds4) != 0 { return 53; }

    // 3b. C5 regression (#241) & Q4 HL7 component extraction + no fabricated modality:
    // MSH-3 containing "RAPID|" must NOT spoof PID|; PID-3 "12345^^^HOSP^MR" -> "12345"; missing OBR-24 -> "".
    let ds3: i32 = dicom::new_dataset();
    if ds3 < 1 { return 31; }
    let rapid_orm: str = "MSH|^~\\\\&|RAPID|HOSP|PACS|HOSP|20260410||ORM^O01|1|P|2.5\\rPID|1||12345^^^HOSP^MR||Kim^Min\\rOBR|1||ACC-99^HOSP";
    if dicom::bridge_hl7_orm_to_mwl(rapid_orm, ds3) != 0 { return 32; }
    if dicom::get_tag(ds3, "00100020") != "12345" { return 33; }
    if dicom::get_tag(ds3, "00100010") != "Kim^Min" { return 34; }
    if dicom::get_tag(ds3, "00080050") != "ACC-99" { return 36; }
    if dicom::get_tag(ds3, "00080060") != "" { return 37; }
    if dicom::free_dataset(ds3) != 0 { return 35; }

    // 3c. Q5 generational handle ABA protection: closed handle must not alias a newly allocated slot.
    let ds_reused: i32 = dicom::new_dataset();
    if ds_reused < 1 { return 38; }
    if ds_reused == ds3 { return 39; }
    if dicom::set_tag(ds3, "00100020", "LO", "STALE") != -6 { return 40; }
    if dicom::free_dataset(ds_reused) != 0 { return 41; }

    // 4. Non-DICOM file and duplicate Part 10 tag file must fail closed with SALUS_PACS_ERR_BAD_DICM (-3).
    let _w: i32 = fs::write_text(bad_path, "not a dicom file");
    if dicom::read_part10(bad_path) != -3 { return 28; }
    if dicom::read_part10(dup_path) != -3 { return 93; }

    io::println("SALUS_TEST_OK");
    return 0;
}
"""


class TestRtPacsBridgeAbi(unittest.TestCase):
    def test_dicom_part10_korean_ps315_and_hl7_mwl_bridge(self):
        cc = find_cc()
        if not cc:
            self.skipTest("no C compiler found")
        ossl = find_openssl_flags()
        if ossl:
            cflags, ldflags = ossl
        else:
            cflags, ldflags = ["-DSALUS_PACS_NO_TLS=1"], []
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj = tmpdir / "pacs_bridge_shim.o"
            comp = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", *cflags, "-c", str(SHIM_C), "-o", str(shim_obj)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(comp.returncode, 0, f"pacs shim compile failed:\n{comp.stderr}")

            src = tmpdir / "pacs_app.sal"
            out = tmpdir / "pacs_app"
            src.write_text(PACS_PROGRAM, encoding="utf-8")
            build_cmd = [str(BINARY), "build", "--link-arg", str(shim_obj)]
            for flag in ldflags:
                build_cmd.extend(["--link-arg", flag])
            build_cmd.extend(["-o", str(out), str(src)])
            build = subprocess.run(
                build_cmd,
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(build.returncode, 0, f"build failed:\n{build.stdout}\n{build.stderr}")

            dcm_file = tmpdir / "study.dcm"
            bad_file = tmpdir / "not_dicom.bin"
            dup_file = tmpdir / "dup_burned.dcm"
            ts_uid = b"1.2.840.10008.1.2.1\x00"
            dup_bytes = (
                b"\x00" * 128
                + b"DICM"
                + b"\x02\x00\x10\x00UI" + len(ts_uid).to_bytes(2, "little") + ts_uid
                + b"\x28\x00\x01\x03CS\x04\x00YES "
                + b"\x28\x00\x01\x03CS\x02\x00NO"
            )
            dup_file.write_bytes(dup_bytes)
            run = subprocess.run([str(out), str(dcm_file), str(bad_file), str(dup_file)], capture_output=True, text=True, timeout=15)
            self.assertEqual(run.returncode, 0, f"pacs run failed rc={run.returncode}: {run.stderr}")
            self.assertIn("SALUS_TEST_OK", run.stdout, f"pacs assertions failed:\n{run.stdout}\n{run.stderr}")

            # Independently verify DICOM Part 10 binary layout (128-byte zero preamble + 'DICM' + Group 0002 File Meta).
            import struct
            raw = dcm_file.read_bytes()
            self.assertGreater(len(raw), 132)
            self.assertEqual(raw[:128], b"\x00" * 128)
            self.assertEqual(raw[128:132], b"DICM")
            # First element must be (0002,0000) UL Group Length
            g0, e0 = struct.unpack_from("<HH", raw, 132)
            self.assertEqual((g0, e0), (0x0002, 0x0000))
            self.assertEqual(raw[136:138], b"UL")
            self.assertIn(b"1.2.840.10008.1.2.1", raw)
            if os.name == "posix":
                self.assertEqual(dcm_file.stat().st_mode & 0o777, 0o600)

    def test_kcenon_pacs_bridge_adapter_guarded_syntax(self):
        cxx = find_cxx()
        if not cxx:
            self.skipTest("no C++ compiler found")
        self.assertTrue(ADAPTER_SRC.is_file())
        res = subprocess.run(
            [cxx, "-std=c++20", "-fsyntax-only", "-Wall", "-Wextra", "-Wpedantic", str(ADAPTER_SRC)],
            capture_output=True, text=True, timeout=30,
        )
        self.assertEqual(res.returncode, 0, f"pacs/bridge adapter syntax check failed:\n{res.stderr}")

    def test_corpus_fixtures_charset_sq_numeric_pixel_and_dimse_tls(self):
        cc = find_cc()
        if not cc:
            self.skipTest("no C compiler found")
        ossl = find_openssl_flags()
        if ossl:
            cflags, ldflags = ossl
        else:
            cflags, ldflags = ["-DSALUS_PACS_NO_TLS=1"], []

        ext_program = """
module pacs_wave5a_ext;
import salus.dicom;
import salus.env;
import salus.fs;

export fn main() -> i32 {
    let corpus_dir: str = env::arg(0);
    let tmp_dir: str = env::arg(1);
    let expected_px_sha: str = env::arg(2);
    let euckr_orm_hex: str = env::arg(3);
    let ca_pem: str = env::arg(4);
    let bad_ca_pem: str = env::arg(5);
    let srv_cert: str = env::arg(6);
    let srv_key: str = env::arg(7);
    let cli_cert: str = env::arg(8);
    let cli_key: str = env::arg(9);

    // 1. All 4 real DICOM corpus fixtures (UTF-8 & ISO 2022 IR 149 x Explicit & Implicit VR LE)
    match dicom::open_part10(f"{corpus_dir}/ct-utf8-explicit.dcm") {
        Ok(d) => {
            if d.get_raw("00100010") != "Han^CaseU=\u97d3^\u6f22\u5b57=\ud55c^\ud7a3" { return 10; }
            if dicom::tag_state(d.raw_handle(), "00100010") != 2 { return 11; }
        },
        Err(_) => return 12,
    }
    match dicom::open_part10(f"{corpus_dir}/ct-utf8-implicit.dcm") {
        Ok(d) => {
            if d.get_raw("00100010") != "Han^CaseU=\u97d3^\u6f22\u5b57=\ud55c^\ud7a3" { return 13; }
        },
        Err(_) => return 14,
    }
    match dicom::open_part10(f"{corpus_dir}/ct-iso2022-explicit.dcm") {
        Ok(d) => {
            if d.get_raw("00100010") != "Han^CaseA=\u97d3^\u6f22\u5b57=\ud55c^\uac00\ub78c" { return 15; }
        },
        Err(_) => return 16,
    }
    match dicom::open_part10(f"{corpus_dir}/ct-iso2022-implicit.dcm") {
        Ok(d) => {
            if d.get_raw("00100010") != "Han^CaseA=\u97d3^\u6f22\u5b57=\ud55c^\uac00\ub78c" { return 17; }
            match d.attr("00100010") {
                Ok(dicom::AttrValue::Value(v)) => {
                    if v != "Han^CaseA=\u97d3^\u6f22\u5b57=\ud55c^\uac00\ub78c" { return 18; }
                },
                _ => return 19,
            }
            match d.patient_name_phi() {
                Ok(Some(_)) => {},
                _ => return 210,
            }
            match d.patient_id_phi() {
                Ok(Some(_)) => {},
                _ => return 211,
            }
        },
        Err(_) => return 20,
    }

    // 2. Malformed Latin-1 C1 byte must fail closed with -4
    match dicom::open_part10(f"{tmp_dir}/bad_latin1.dcm") {
        Ok(db) => {
            if db.get_raw("00100010") != "" { return 21; }
            if dicom::get_tag_str_status(db.raw_handle(), "00100010") != -4 { return 22; }
            match db.patient_name_phi() {
                Err(pe) => { if pe.code != -4 { return 212; } },
                _ => return 213,
            }
        },
        Err(_) => return 23,
    }

    // 3. CL-56 Absent vs Empty, numeric/binary VRs, Implicit VR LE round-trip, SQ PS3.15, >2 MiB PixelData SHA-256
    match dicom::open_new() {
        Ok(ds_in) => {
            var ds = ds_in;
            if ds.set("00081030", "LO", "").is_err() { return 24; }
            match ds.attr("00081030") { Ok(dicom::AttrValue::Empty) => {}, _ => return 25, }
            match ds.attr("00089998") { Ok(dicom::AttrValue::Absent) => {}, _ => return 26, }
            if ds.set_u16("00280010", 512).is_err() { return 27; }
            if dicom::get_tag_str_status(ds.raw_handle(), "00280010") != -1 { return 28; }
            if ds.set_u32("00280002", 1).is_err() { return 29; }
            if ds.set_i16("00280120", -1024).is_err() { return 30; }
            if ds.set_i32("00200013", -9).is_err() { return 31; }
            if ds.set_f32("00180050", 1.25).is_err() { return 32; }
            if ds.set_f64("00181160", 120.5).is_err() { return 33; }
            if ds.set_at("00280009", "00200013").is_err() { return 34; }
            if ds.get_i64("00280120") != -1024 { return 35; }
            if ds.get_i64("00200013") != -9 { return 36; }
            if ds.get_f64("00181160") < 120.4 || ds.get_f64("00181160") > 120.6 { return 37; }
            if ds.get_at("00280009") != "00200013" { return 38; }

            let sq1 = ds.seq_add_item("00081115").unwrap_or(-1);
            if sq1 != 0 { return 39; }
            if ds.seq_set("00081115", 0, "00081150", "UI", "1.2.840.10008.5.1.4.1.1.2").is_err() { return 40; }
            if ds.seq_set("00081115", 0, "00081155", "UI", "1.2.840.99.77").is_err() { return 41; }
            if ds.seq_set("00081115", 0, "00100010", "PN", "SECRET^PATIENT").is_err() { return 42; }
            if ds.seq_add_item("00400275").unwrap_or(-1) != 0 { return 43; }
            if ds.seq_set("00400275", 0, "00400007", "LO", "PHI-ORDER").is_err() { return 44; }
            if ds.set_bytes_from_file("7FE00010", "OW", f"{tmp_dir}/pixel_2m.raw").is_err() { return 45; }
            if ds.get_sha256("7FE00010") != expected_px_sha { return 46; }
            if ds.set("00100010", "PN", "Lee^Sun").is_err() { return 47; }
            if ds.set("00100020", "LO", "MRN-EXT-1").is_err() { return 48; }
            if ds.set("00280301", "CS", "NO").is_err() { return 49; }

            if ds.deidentify().is_err() { return 50; }
            if ds.get_sha256("7FE00010") != expected_px_sha { return 51; }
            if ds.get_u16("00280010").unwrap_or(0) != 512 { return 52; }
            if ds.seq_get("00081115", 0, "00081150") != "1.2.840.10008.5.1.4.1.1.2" { return 53; }
            if ds.seq_get("00081115", 0, "00100010") != "" { return 54; }
            let remapped_sq_uid = ds.seq_get("00081115", 0, "00081155");
            if remapped_sq_uid == "" || remapped_sq_uid == "1.2.840.99.77" { return 55; }
            if ds.seq_count("00400275").unwrap_or(-1) != 0 { return 56; }

            let imp_dcm = f"{tmp_dir}/imp_out.dcm";
            if ds.write_with_ts(imp_dcm, dicom::ts_implicit_vr_le()).is_err() { return 57; }
            match dicom::open_part10(imp_dcm) {
                Ok(ds_imp) => {
                    if ds_imp.get_u16("00280010").unwrap_or(0) != 512 { return 58; }
                    if ds_imp.get_sha256("7FE00010") != expected_px_sha { return 59; }
                },
                Err(_) => return 60,
            }

            // Live TCP C-ECHO & C-STORE SCP/SCU
            let tcp_srv = dicom::store_scp_start("SALUS_TCP_SCP", 0, f"{tmp_dir}/tcp_store");
            if tcp_srv < 1 { return 61; }
            let tcp_port = dicom::scp_port(tcp_srv);
            if tcp_port < 1 { return 62; }
            if dicom::c_echo("127.0.0.1", tcp_port, "SCU_A", "SALUS_TCP_SCP", 5000) != 0 { return 63; }
            if ds.c_store("127.0.0.1", tcp_port, "SCU_A", "SALUS_TCP_SCP", 10000).is_err() { return 64; }
            if dicom::scp_received_count(tcp_srv) != 1 { return 65; }
            if dicom::scp_stop(tcp_srv) != 0 { return 66; }

            // Live TLS 1.3 mTLS C-ECHO & C-STORE + untrusted CA negative check
            if text::byte_len(ca_pem) > 0 {
                let tls_srv = dicom::store_scp_start_tls("SALUS_TLS_SCP", 0, f"{tmp_dir}/tls_store", srv_cert, srv_key, ca_pem);
                if tls_srv < 1 { return 67; }
                let tls_port = dicom::scp_port(tls_srv);
                if tls_port < 1 { return 68; }
                if dicom::c_echo_tls("127.0.0.1", tls_port, "SCU_T", "SALUS_TLS_SCP", bad_ca_pem, cli_cert, cli_key, 5000) >= 0 {
                    return 69;
                }
                if dicom::c_echo_tls("127.0.0.1", tls_port, "SCU_T", "SALUS_TLS_SCP", ca_pem, cli_cert, cli_key, 5000) != 0 {
                    return 70;
                }
                if ds.c_store_tls("127.0.0.1", tls_port, "SCU_T", "SALUS_TLS_SCP", ca_pem, cli_cert, cli_key, 10000).is_err() {
                    return 71;
                }
                if dicom::scp_received_count(tls_srv) != 1 { return 72; }
                if dicom::scp_stop(tls_srv) != 0 { return 73; }
            }
        },
        Err(_) => return 74,
    }

    // 4. Raw-hex EUC-KR ORM -> MWL transcoding to UTF-8 ISO_IR 192
    match dicom::open_new() {
        Ok(ds_kr) => {
            if dicom::bridge_hl7_orm_hex_to_mwl(euckr_orm_hex, ds_kr.raw_handle()) != 0 { return 75; }
            if ds_kr.get_raw("00080005") != "ISO_IR 192" { return 76; }
            if ds_kr.get_raw("00100010") != "\ud64d\uae38\ub3d9^Hong" { return 77; }
        },
        Err(_) => return 78,
    }

    io::println("SALUS_PACS_EXT_OK");
    return 0;
}
"""
        import hashlib
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            (tmpdir / "tcp_store").mkdir()
            (tmpdir / "tls_store").mkdir()
            px_bytes = bytes(((i * 29 + 3) & 0xFF) for i in range(2100000))
            (tmpdir / "pixel_2m.raw").write_bytes(px_bytes)
            px_sha = hashlib.sha256(px_bytes).hexdigest()

            ts_uid = b"1.2.840.10008.1.2.1\x00"
            bad_cs_bytes = (
                b"\x00" * 128 + b"DICM"
                + b"\x02\x00\x10\x00UI" + len(ts_uid).to_bytes(2, "little") + ts_uid
                + b"\x08\x00\x05\x00CS\x0a\x00ISO_IR 100"
                + b"\x10\x00\x10\x00PN\x02\x00\x80X"
            )
            (tmpdir / "bad_latin1.dcm").write_bytes(bad_cs_bytes)

            euckr_raw = (
                b"MSH|^~\\&|HIS|HOSP|RIS|PACS|20261211||ORM^O01|M-KR|P|2.5||||||EUC-KR\r"
                b"PID|1||PAT-KR-HEX||" + "홍길동".encode("euc-kr") + b"^Hong\r"
                b"OBR|1||ACC-KR-1|STUDY^DESC||||||||||||||||||||CT\r"
            ).hex()

            certs = generate_mtls_certs(tmpdir) if ossl else None
            shim_obj = tmpdir / "pacs_bridge_shim.o"
            comp = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", *cflags, "-c", str(SHIM_C), "-o", str(shim_obj)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(comp.returncode, 0, comp.stderr)
            src = tmpdir / "pacs_ext.sal"
            out = tmpdir / "pacs_ext"
            src.write_text(ext_program, encoding="utf-8")
            build_cmd = [str(BINARY), "build", "--link-arg", str(shim_obj)]
            for flag in ldflags:
                build_cmd.extend(["--link-arg", flag])
            build_cmd.extend(["-o", str(out), str(src)])
            build = subprocess.run(build_cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(build.returncode, 0, build.stderr)

            args = [
                str(ROOT / "review/m1-dicom/corpus"),
                str(tmpdir),
                px_sha,
                euckr_raw,
                certs["ca"] if certs else "",
                certs["bad_ca"] if certs else "",
                certs["server_cert"] if certs else "",
                certs["server_key"] if certs else "",
                certs["client_cert"] if certs else "",
                certs["client_key"] if certs else "",
            ]
            run = subprocess.run([str(out), *args], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, f"ext failed rc={run.returncode} stderr={run.stderr}")
            self.assertIn("SALUS_PACS_EXT_OK", run.stdout)
            stored_tcp = list((tmpdir / "tcp_store").glob("*.dcm"))
            self.assertEqual(len(stored_tcp), 1)
            if certs:
                stored_tls = list((tmpdir / "tls_store").glob("*.dcm"))
                self.assertEqual(len(stored_tls), 1)

    def test_negative_charset_fixtures_and_unsupported_charsets_fail_closed(self):
        cc = find_cc()
        if not cc:
            self.skipTest("no C compiler found")
        ossl = find_openssl_flags()
        if ossl:
            cflags, ldflags = ossl
        else:
            cflags, ldflags = ["-DSALUS_PACS_NO_TLS=1"], []

        neg_prog = """
module pacs_neg_charsets;
import salus.dicom;
import salus.env;

export fn main() -> i32 {
    var i: i32 = 0;
    while i < 5 {
        let p: str = env::arg(i);
        match dicom::open_part10(p) {
            Ok(d) => {
                if d.get_raw("00100010") != "" { return 10 + i; }
                if d.get("00100010").is_some() { return 20 + i; }
                if d.attr("00100010").is_ok() { return 25 + i; }
            },
            Err(_) => { return 30 + i; },
        }
        i += 1;
    }
    io::println("SALUS_NEG_CHARSET_OK");
    return 0;
}
"""
        ts_uid = b"1.2.840.10008.1.2.1\x00"

        def make_part10(charset: bytes, pn_bytes: bytes) -> bytes:
            cs_padded = charset + (b" " if len(charset) % 2 else b"")
            pn_padded = pn_bytes + (b" " if len(pn_bytes) % 2 else b"")
            return (
                b"\x00" * 128 + b"DICM"
                + b"\x02\x00\x10\x00UI" + len(ts_uid).to_bytes(2, "little") + ts_uid
                + b"\x08\x00\x05\x00CS" + len(cs_padded).to_bytes(2, "little") + cs_padded
                + b"\x10\x00\x10\x00PN" + len(pn_padded).to_bytes(2, "little") + pn_padded
            )

        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            fixtures = [
                ("bad_utf8_ir192.dcm", b"ISO_IR 192", b"\xff\xfe^Bad"),
                ("bad_jis_ir149.dcm", b"ISO 2022 IR 149", b"\x1b$B\x24\x22"),
                ("unsupported_ir87.dcm", b"ISO 2022 IR 87", b"DOE^JOHN"),
                ("unsupported_sjis.dcm", b"SHIFT_JIS", b"DOE^JOHN"),
                ("unsupported_utf16.dcm", b"UTF-16", b"DOE^JOHN"),
            ]
            paths: list[str] = []
            for fname, cs_bytes, pn_bytes in fixtures:
                fpath = tmpdir / fname
                fpath.write_bytes(make_part10(cs_bytes, pn_bytes))
                paths.append(str(fpath))

            shim_obj = tmpdir / "pacs_bridge_shim.o"
            comp = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", *cflags, "-c", str(SHIM_C), "-o", str(shim_obj)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(comp.returncode, 0, comp.stderr)
            src = tmpdir / "pacs_neg_cs.sal"
            out = tmpdir / "pacs_neg_cs"
            src.write_text(neg_prog, encoding="utf-8")
            build_cmd = [str(BINARY), "build", "--link-arg", str(shim_obj)]
            for flag in ldflags:
                build_cmd.extend(["--link-arg", flag])
            build_cmd.extend(["-o", str(out), str(src)])
            build = subprocess.run(build_cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(build.returncode, 0, build.stderr)

            run = subprocess.run([str(out), *paths], capture_output=True, text=True, timeout=15)
            self.assertEqual(run.returncode, 0, f"neg charset failed rc={run.returncode} stderr={run.stderr}")
            self.assertIn("SALUS_NEG_CHARSET_OK", run.stdout)

    def test_unstopped_scp_atexit_teardown(self):
        cc = find_cc()
        if not cc:
            self.skipTest("no C compiler found")
        ossl = find_openssl_flags()
        if ossl:
            cflags, ldflags = ossl
        else:
            cflags, ldflags = ["-DSALUS_PACS_NO_TLS=1"], []

        harness_c = """
#include "salus_rt_pacs.h"
#include <stdlib.h>
#include <unistd.h>

static int32_t g_srv_handle = 0;

static void verify_scp_stopped(void) {
    if (g_srv_handle <= 0) _Exit(10);
    if (salus_rt_dimse_scp_port(g_srv_handle) != SALUS_PACS_ERR_NOT_FOUND) _Exit(11);
    if (salus_rt_dimse_scp_stop(g_srv_handle) != SALUS_PACS_ERR_NOT_FOUND) _Exit(12);
}

int main(void) {
    if (atexit(verify_scp_stopped) != 0) return 1;
    g_srv_handle = salus_rt_dimse_echo_scp_start("EXIT_TEST_SCP", 0);
    if (g_srv_handle <= 0) return 2;
    if (salus_rt_dimse_scp_port(g_srv_handle) <= 0) return 3;
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj = tmpdir / "pacs_bridge_shim.o"
            comp_shim = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", *cflags, "-c", str(SHIM_C), "-o", str(shim_obj)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(comp_shim.returncode, 0, comp_shim.stderr)
            c_src = tmpdir / "scp_atexit.c"
            c_bin = tmpdir / "scp_atexit"
            c_src.write_text(harness_c, encoding="utf-8")
            comp = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", str(c_src), str(shim_obj), "-lpthread", *ldflags, "-o", str(c_bin)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(comp.returncode, 0, comp.stderr)
            run = subprocess.run([str(c_bin)], capture_output=True, text=True, timeout=15)
            self.assertEqual(run.returncode, 0, f"atexit SCP teardown check failed rc={run.returncode} stderr={run.stderr}")

    def test_scp_bind_host_validation_and_concurrent_associations(self):
        cc = find_cc()
        if not cc:
            self.skipTest("no C compiler found")
        ossl = find_openssl_flags()
        if ossl:
            cflags, ldflags = ossl
        else:
            cflags, ldflags = ["-DSALUS_PACS_NO_TLS=1"], []

        harness_c = r"""
#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "salus_rt_pacs.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct {
    int32_t port;
    int32_t ds_handle;
    int failed;
} EchoWorkerArg;

static void* echo_store_worker(void* raw) {
    EchoWorkerArg* arg = (EchoWorkerArg*)raw;
    for (int i = 0; i < 3; ++i) {
        if (salus_rt_dimse_c_echo("127.0.0.1", arg->port, "PAR_SCU", "PAR_SCP", 3000) != SALUS_PACS_OK) {
            arg->failed = 1;
            return NULL;
        }
    }
    return NULL;
}

int main(int argc, char** argv) {
    if (argc < 2) return 99;
    const char* store_dir = argv[1];

    /* Invalid bind hosts must fail closed before binding. */
    if (salus_rt_dimse_echo_scp_start_bind("", "BAD", 0) != SALUS_PACS_ERR_INVALID) return 10;
    if (salus_rt_dimse_echo_scp_start_bind("[::1", "BAD", 0) != SALUS_PACS_ERR_INVALID) return 11;
    if (salus_rt_dimse_echo_scp_start_bind("bad host", "BAD", 0) != SALUS_PACS_ERR_INVALID) return 12;
    if (salus_rt_dimse_echo_scp_start_bind("127.0.0.1:80", "BAD", 0) != SALUS_PACS_ERR_INVALID) return 13;
    if (salus_rt_dimse_store_scp_start_bind("bad\nhost", "BAD", 0, store_dir) != SALUS_PACS_ERR_INVALID) return 14;

    /* Valid IPv4 bind for echo SCP, hold a stalled socket open while 4 threads run concurrent C-ECHO. */
    int32_t echo_srv = salus_rt_dimse_echo_scp_start_bind("127.0.0.1", "PAR_SCP", 0);
    if (echo_srv <= 0) return 20;
    int32_t echo_port = salus_rt_dimse_scp_port(echo_srv);
    if (echo_port <= 0) return 21;

    int stalled = socket(AF_INET, SOCK_STREAM, 0);
    if (stalled < 0) return 22;
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons((uint16_t)echo_port);
    if (inet_pton(AF_INET, "127.0.0.1", &sin.sin_addr) != 1) return 23;
    if (connect(stalled, (struct sockaddr*)&sin, sizeof(sin)) != 0) return 24;
    const uint8_t partial[2] = {0x01, 0x00};
    (void)send(stalled, partial, sizeof(partial), 0);

    pthread_t th[4];
    EchoWorkerArg args[4];
    for (int i = 0; i < 4; ++i) {
        args[i].port = echo_port;
        args[i].ds_handle = 0;
        args[i].failed = 0;
        if (pthread_create(&th[i], NULL, echo_store_worker, &args[i]) != 0) return 25;
    }
    for (int i = 0; i < 4; ++i) {
        if (pthread_join(th[i], NULL) != 0) return 26;
        if (args[i].failed) return 27;
    }

    /* Stopping while stalled worker is still open must wake via wake_fd and return promptly. */
    if (salus_rt_dimse_scp_stop(echo_srv) != SALUS_PACS_OK) return 28;
    close(stalled);

    /* Explicit store SCP bind + C-STORE roundtrip. */
    int32_t store_srv = salus_rt_dimse_store_scp_start_bind("127.0.0.1", "STR_SCP", 0, store_dir);
    if (store_srv <= 0) return 30;
    int32_t store_port = salus_rt_dimse_scp_port(store_srv);
    int32_t ds = salus_rt_dicom_new();
    if (ds <= 0) return 31;
    if (salus_rt_dicom_set_tag(ds, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 32;
    if (salus_rt_dicom_set_tag(ds, "00080018", "UI", "1.2.840.999.1.526") != SALUS_PACS_OK) return 33;
    if (salus_rt_dicom_set_tag(ds, "00100010", "PN", "Kim^Bind") != SALUS_PACS_OK) return 34;
    if (salus_rt_dimse_c_store("127.0.0.1", store_port, "PAR_SCU", "STR_SCP", ds, 3000) != SALUS_PACS_OK) return 35;
    if (salus_rt_dimse_scp_received_count(store_srv) != 1) return 36;
    if (salus_rt_dimse_scp_stop(store_srv) != SALUS_PACS_OK) return 37;
    (void)salus_rt_dicom_free(ds);

    /* IPv6 [::1] bind check when host loopback IPv6 is enabled. */
    int32_t v6_srv = salus_rt_dimse_echo_scp_start_bind("[::1]", "V6_SCP", 0);
    if (v6_srv > 0) {
        int32_t v6_port = salus_rt_dimse_scp_port(v6_srv);
        if (v6_port <= 0) return 40;
        if (salus_rt_dimse_c_echo("::1", v6_port, "V6_SCU", "V6_SCP", 3000) != SALUS_PACS_OK) return 41;
        if (salus_rt_dimse_scp_stop(v6_srv) != SALUS_PACS_OK) return 42;
    }
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj = tmpdir / "pacs_bridge_shim.o"
            store_dir = tmpdir / "store"
            store_dir.mkdir()
            comp_shim = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", *cflags, "-c", str(SHIM_C), "-o", str(shim_obj)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(comp_shim.returncode, 0, comp_shim.stderr)
            c_src = tmpdir / "scp_bind_conc.c"
            c_bin = tmpdir / "scp_bind_conc"
            c_src.write_text(harness_c, encoding="utf-8")
            comp = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", str(c_src), str(shim_obj), "-lpthread", *ldflags, "-o", str(c_bin)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(comp.returncode, 0, comp.stderr)
            run = subprocess.run([str(c_bin), str(store_dir)], capture_output=True, text=True, timeout=20)
            self.assertEqual(run.returncode, 0, f"scp bind/concurrency check failed rc={run.returncode} stderr={run.stderr}")


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
