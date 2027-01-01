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
            // PS3.15 tag 00100010 is blocked on plain attr() and must be read via PHI-typed accessor.
            match d.attr("00100010") {
                Err(pe) => {
                    if pe.code != -20 { return 18; }
                },
                _ => return 19,
            }
            match d.patient_name_phi() {
                Ok(Some(pn)) => {
                    if pn.reveal("charset_test") != "Han^CaseA=\u97d3^\u6f22\u5b57=\ud55c^\uac00\ub78c" { return 210; }
                },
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
            match ds.get_i64("00280120") { Ok(v) => { if v != -1024 { return 35; } }, Err(_) => return 35, }
            match ds.get_i64("00200013") { Ok(v) => { if v != -9 { return 36; } }, Err(_) => return 36, }
            match ds.get_f64("00181160") {
                Ok(v) => { if v < 120.4 || v > 120.6 { return 37; } },
                Err(_) => return 37,
            }
            match ds.get_at("00280009") { Ok(v) => { if v != "00200013" { return 38; } }, Err(_) => return 38, }
            // Checked getter error vs valid-zero discrimination
            if ds.set_i16("00280121", 0).is_err() { return 79; }
            if ds.set_f64("00181161", 0.0).is_err() { return 80; }
            if ds.set_bytes_hex("00180051", "FL", "0000c07f").is_err() { return 81; }
            match ds.get_i64("00280121") { Ok(v) => { if v != 0 { return 82; } }, Err(_) => return 82, }
            match ds.get_f64("00181161") { Ok(v) => { if v != 0.0 { return 83; } }, Err(_) => return 83, }
            match ds.get_i64("00089999") { Err(e) => { if e.code != -6 { return 84; } }, Ok(_) => return 84, }
            match ds.get_f64("00089999") { Err(e) => { if e.code != -6 { return 85; } }, Ok(_) => return 85, }
            match ds.get_at("00089999") { Err(e) => { if e.code != -6 { return 86; } }, Ok(_) => return 86, }
            match ds.get_bytes_hex("00089999") { Err(e) => { if e.code != -6 { return 87; } }, Ok(_) => return 87, }
            match ds.get_sha256("00089999") { Err(e) => { if e.code != -6 { return 88; } }, Ok(_) => return 88, }
            match ds.get_i64("00181160") { Err(e) => { if e.code != -1 { return 89; } }, Ok(_) => return 89, }
            match ds.get_f64("00180051") { Err(e) => { if e.code != -1 { return 90; } }, Ok(_) => return 90, }
            match ds.get_at("00280120") { Err(e) => { if e.code != -1 { return 91; } }, Ok(_) => return 91, }
            match dicom::get_tag_i64(999999, "00280120") { Err(e) => { if e.code != -6 { return 92; } }, Ok(_) => return 92, }
            match dicom::get_tag_f64(ds.raw_handle(), "BAD") { Err(e) => { if e.code != -1 { return 93; } }, Ok(_) => return 93, }

            let sq1 = ds.seq_add_item("00081115").unwrap_or(-1);
            if sq1 != 0 { return 39; }
            if ds.seq_set("00081115", 0, "00081150", "UI", "1.2.840.10008.5.1.4.1.1.2").is_err() { return 40; }
            if ds.seq_set("00081115", 0, "00081155", "UI", "1.2.840.99.77").is_err() { return 41; }
            if ds.seq_set("00081115", 0, "00100010", "PN", "SECRET^PATIENT").is_err() { return 42; }
            if ds.seq_add_item("00400275").unwrap_or(-1) != 0 { return 43; }
            if ds.seq_set("00400275", 0, "00400007", "LO", "PHI-ORDER").is_err() { return 44; }
            if ds.set_bytes_from_file("7FE00010", "OW", f"{tmp_dir}/pixel_2m.raw").is_err() { return 45; }
            if ds.get_sha256("7FE00010").unwrap_or("") != expected_px_sha { return 46; }
            if ds.set("00100010", "PN", "Lee^Sun").is_err() { return 47; }
            if ds.set("00100020", "LO", "MRN-EXT-1").is_err() { return 48; }
            if ds.set("00280301", "CS", "NO").is_err() { return 49; }

            if ds.deidentify().is_err() { return 50; }
            if ds.get_sha256("7FE00010").unwrap_or("") != expected_px_sha { return 51; }
            if ds.get_u16("00280010").unwrap_or(0) != 512 { return 52; }
            if ds.seq_get("00081115", 0, "00081150") != "1.2.840.10008.5.1.4.1.1.2" { return 53; }
            if ds.seq_get("00081115", 0, "00100010") != "" { return 54; }
            let remapped_sq_uid = ds.seq_get("00081115", 0, "00081155");
            if remapped_sq_uid == "" || remapped_sq_uid == "1.2.840.99.77" { return 55; }
            if ds.seq_count("00400275").unwrap_or(-1) != 0 { return 56; }
            match ds.get_bytes_hex("00081115") { Err(e) => { if e.code != -1 { return 94; } }, Ok(_) => return 94, }
            match ds.get_sha256("00081115") { Err(e) => { if e.code != -1 { return 95; } }, Ok(_) => return 95, }

            let imp_dcm = f"{tmp_dir}/imp_out.dcm";
            if ds.write_with_ts(imp_dcm, dicom::ts_implicit_vr_le()).is_err() { return 57; }
            match dicom::open_part10(imp_dcm) {
                Ok(ds_imp) => {
                    if ds_imp.get_u16("00280010").unwrap_or(0) != 512 { return 58; }
                    if ds_imp.get_sha256("7FE00010").unwrap_or("") != expected_px_sha { return 59; }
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
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    int lfd;
} R23StreamArg;

static void* r23_stream_thread(void* raw) {
    int lf = ((R23StreamArg*)raw)->lfd;
    int c = accept(lf, NULL, NULL);
    if (c >= 0) {
#ifdef SO_NOSIGPIPE
        int one = 1;
        (void)setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
        uint8_t rbuf[512];
        (void)recv(c, rbuf, sizeof(rbuf), 0);
        uint8_t hdr[6] = {0x02u, 0x00u, 0x00u, 0x80u, 0x00u, 0x00u};
        (void)send(c, hdr, sizeof(hdr), 0);
        uint8_t blk[1024];
        memset(blk, 0, sizeof(blk));
        for (int k = 0; k < 250; ++k) {
#ifdef MSG_NOSIGNAL
            ssize_t w = send(c, blk, sizeof(blk), MSG_NOSIGNAL);
#else
            ssize_t w = send(c, blk, sizeof(blk), 0);
#endif
            if (w <= 0) break;
            struct timespec ts = {0, 10000000L};
            nanosleep(&ts, NULL);
        }
        close(c);
    }
    return NULL;
}

typedef struct {
    int32_t upstream_port;
    int listen_fd;
    uint16_t observed_status;
    int found_status;
    const char* rewrite_ds_from;
    const char* rewrite_ds_to;
    size_t rewrite_ds_len;
    const char* rewrite_cmd_from;
    const char* rewrite_cmd_to;
    size_t rewrite_cmd_len;
    const char* rewrite_assoc_from;
    const char* rewrite_assoc_to;
    size_t rewrite_assoc_len;
    const char* append_cmd_bytes;
    size_t append_cmd_len;
    int strip_ds_payload;
    int force_cmd_pc_zero;
    int dup_pc_assoc_rejected;
    const char* rsp_append_cmd_bytes;
    size_t rsp_append_cmd_len;
    const char* rsp_rewrite_cmd_from;
    const char* rsp_rewrite_cmd_to;
    size_t rsp_rewrite_cmd_len;
    uint8_t rsp_override_pc;
    int rsp_append_dummy_ds;
    uint8_t observed_srv_pdu_type;
    uint8_t observed_srv_pdu_payload[4];
    size_t observed_srv_pdu_payload_len;
    int rsp_widen_status_4b;
    int rsp_widen_mid_4b;
    int ac_dup_pc1_rejected;
    int req_release_mid_cmd;
    int req_echo_declare_empty_ds;
    int req_echo_strip_dst;
    int ac_ts_mode;
    uint16_t cmd_strip_elem;
    int store_bad_prio;
    int echo_bad_assoc_to_ct;
    int req_append_trailing_pdv;
    int append_bad_sq_ds;
    int delay_ac_ms;
    int delay_rsp_ms;
    int assoc_dup_pc_valid_first;
    int assoc_truncate_item;
    int assoc_nul_uid;
    int cmd_strip_group_len;
    int cmd_bad_group_len;
    int append_dup_patient_id;
    int append_dup_sq_tag;
    int append_sq_257_items;
    pthread_mutex_t* sync_mu;
    pthread_cond_t* sync_cv;
    int pause_before_assoc_forward;
    int assoc_paused;
    int release_assoc;
    int observed_cli_release_rq;
    size_t max_cli_pdata_plen;
    size_t max_srv_pdata_plen;
    int cli_pdata_count;
    int srv_pdata_count;
    uint32_t override_rq_max_pdu;
    int has_override_rq_max_pdu;
    uint32_t override_ac_max_pdu;
    int has_override_ac_max_pdu;
    const char* rewrite_app_ctx_uid;
    int bad_release_rq_mode;
    int has_override_rq_proto;
    uint16_t override_rq_proto;
    int has_override_ac_proto;
    uint16_t override_ac_proto;
    int dup_rq_max_pdu;
    int dup_ac_max_pdu;
    int malformed_pdata_after_assoc;
    uint8_t observed_cli_abort_payload[4];
    size_t observed_cli_abort_payload_len;
    int observed_cli_abort;
    int send_zero_len_pdata_after_assoc;
    int shrink_rq_to_67;
    int inject_srv_release_rq_on_pdata;
    int send_oversized_pdata_header_16385;
    size_t max_cli_pdv_payload_len;
    int saw_odd_cli_pdv_payload;
    int saw_odd_srv_pdv_payload;
    int capture_cstore_uids;
    char cap_cmd_cls[80];
    char cap_cmd_inst[80];
    char cap_ds_cls[80];
    char cap_ds_inst[80];
    int found_cap_cmd_cls;
    int found_cap_cmd_inst;
    int found_cap_ds_cls;
    int found_cap_ds_inst;
} StatusProxyArg;

typedef struct {
    const char* host;
    int32_t port;
    int32_t ds;
    int32_t rc;
} R24SnapStoreArg;

static void* r24_snap_store_thread(void* raw) {
    R24SnapStoreArg* sa = (R24SnapStoreArg*)raw;
    sa->rc = salus_rt_dimse_c_store(sa->host, sa->port, "PAR_SCU", "R22_SCP", sa->ds, 5000);
    return NULL;
}

static int open_loopback_proxy_listener(uint16_t* out_port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = 0;
    inet_pton(AF_INET, "127.0.0.1", &sin.sin_addr);
    if (bind(fd, (struct sockaddr*)&sin, sizeof(sin)) != 0 || listen(fd, 4) != 0) {
        close(fd);
        return -1;
    }
    socklen_t slen = sizeof(sin);
    if (getsockname(fd, (struct sockaddr*)&sin, &slen) != 0) {
        close(fd);
        return -1;
    }
    *out_port = ntohs(sin.sin_port);
    return fd;
}

static int send_all_fd(int fd, const uint8_t* data, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t w = send(fd, data + off, len - off, 0);
        if (w <= 0) return -1;
        off += (size_t)w;
    }
    return 0;
}

static size_t rewrite_pdata_pdu(const uint8_t* in_pdu, size_t total,
                                uint8_t* out_pdu, size_t out_cap,
                                int is_srv_to_cli, StatusProxyArg* arg) {
    if (total < 6u || out_cap < 6u) return 0u;
    memcpy(out_pdu, in_pdu, 6u);
    size_t out_len = 6u;
    size_t pos = 6u;
    while (pos + 6u <= total) {
        uint32_t pdv_len = ((uint32_t)in_pdu[pos] << 24) | ((uint32_t)in_pdu[pos + 1u] << 16) |
                           ((uint32_t)in_pdu[pos + 2u] << 8) | (uint32_t)in_pdu[pos + 3u];
        if (pdv_len < 2u || pos + 4u + pdv_len > total) return 0u;
        uint8_t pc_id = in_pdu[pos + 4u];
        uint8_t ctrl = in_pdu[pos + 5u];
        int is_cmd = (ctrl & 0x01u) != 0u;
        int is_last = (ctrl & 0x02u) != 0u;
        const uint8_t* pay = in_pdu + pos + 6u;
        size_t pay_len = (size_t)pdv_len - 2u;
        pos += 4u + pdv_len;

        if (!is_srv_to_cli && arg->force_cmd_pc_zero && is_cmd) pc_id = 0x00u;
        if (!is_srv_to_cli && arg->req_release_mid_cmd && is_cmd) ctrl = (uint8_t)(ctrl & ~0x02u);
        if (is_srv_to_cli && arg->rsp_override_pc != 0u) pc_id = arg->rsp_override_pc;

        size_t new_pay_len = (!is_srv_to_cli && arg->strip_ds_payload && !is_cmd) ? 0u : pay_len;
        size_t extra = 0u;
        const char* app_bytes = NULL;
        if (!is_srv_to_cli && is_cmd && is_last && arg->append_cmd_bytes && arg->append_cmd_len > 0u) {
            app_bytes = arg->append_cmd_bytes;
            extra = arg->append_cmd_len;
        } else if (is_srv_to_cli && is_cmd && is_last && arg->rsp_append_cmd_bytes && arg->rsp_append_cmd_len > 0u) {
            app_bytes = arg->rsp_append_cmd_bytes;
            extra = arg->rsp_append_cmd_len;
        }
        if (out_len + 6u + new_pay_len + extra > out_cap) return 0u;

        uint8_t* dst_pay = out_pdu + out_len + 6u;
        if (new_pay_len > 0u) memcpy(dst_pay, pay, new_pay_len);
        if (extra > 0u && new_pay_len >= 12u) {
            memcpy(dst_pay + new_pay_len, app_bytes, extra);
            uint32_t glen = (uint32_t)dst_pay[8] | ((uint32_t)dst_pay[9] << 8) |
                            ((uint32_t)dst_pay[10] << 16) | ((uint32_t)dst_pay[11] << 24);
            glen += (uint32_t)extra;
            dst_pay[8] = (uint8_t)(glen & 0xFFu);
            dst_pay[9] = (uint8_t)((glen >> 8) & 0xFFu);
            dst_pay[10] = (uint8_t)((glen >> 16) & 0xFFu);
            dst_pay[11] = (uint8_t)((glen >> 24) & 0xFFu);
            new_pay_len += extra;
        }
        if (!is_srv_to_cli && !is_cmd && arg->rewrite_ds_from && arg->rewrite_ds_to && new_pay_len > 0u) {
            size_t nlen = arg->rewrite_ds_len ? arg->rewrite_ds_len : strlen(arg->rewrite_ds_from);
            if (nlen > 0u) {
                for (size_t k = 0; k + nlen <= new_pay_len; ++k) {
                    if (memcmp(dst_pay + k, arg->rewrite_ds_from, nlen) == 0) {
                        memcpy(dst_pay + k, arg->rewrite_ds_to, nlen);
                    }
                }
            }
        } else if (!is_srv_to_cli && is_cmd && arg->rewrite_cmd_from && arg->rewrite_cmd_to && new_pay_len > 0u) {
            size_t nlen = arg->rewrite_cmd_len ? arg->rewrite_cmd_len : strlen(arg->rewrite_cmd_from);
            if (nlen > 0u) {
                for (size_t k = 0; k + nlen <= new_pay_len; ++k) {
                    if (memcmp(dst_pay + k, arg->rewrite_cmd_from, nlen) == 0) {
                        memcpy(dst_pay + k, arg->rewrite_cmd_to, nlen);
                    }
                }
            }
        } else if (is_srv_to_cli && is_cmd && arg->rsp_rewrite_cmd_from && arg->rsp_rewrite_cmd_to &&
                   arg->rsp_rewrite_cmd_len > 0u && new_pay_len > 0u) {
            for (size_t k = 0; k + arg->rsp_rewrite_cmd_len <= new_pay_len; ++k) {
                if (memcmp(dst_pay + k, arg->rsp_rewrite_cmd_from, arg->rsp_rewrite_cmd_len) == 0) {
                    memcpy(dst_pay + k, arg->rsp_rewrite_cmd_to, arg->rsp_rewrite_cmd_len);
                }
            }
        }
        if (is_srv_to_cli && is_cmd && arg->rsp_append_dummy_ds) {
            const char ds_tag_orig[10] = "\x00\x00\x00\x08\x02\x00\x00\x00\x01\x01";
            const char ds_tag_flip[10] = "\x00\x00\x00\x08\x02\x00\x00\x00\x00\x00";
            for (size_t k = 0; k + 10u <= new_pay_len; ++k) {
                if (memcmp(dst_pay + k, ds_tag_orig, 10u) == 0) {
                    memcpy(dst_pay + k, ds_tag_flip, 10u);
                }
            }
        }
        if (is_srv_to_cli && is_cmd && (arg->rsp_widen_status_4b || arg->rsp_widen_mid_4b)) {
            const uint8_t st_orig[10] = {0x00u, 0x00u, 0x00u, 0x09u, 0x02u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u};
            const uint8_t mid_orig[10] = {0x00u, 0x00u, 0x20u, 0x01u, 0x02u, 0x00u, 0x00u, 0x00u, 0x01u, 0x00u};
            const uint8_t* pat = arg->rsp_widen_status_4b ? st_orig : mid_orig;
            for (size_t k = 12u; k + 10u <= new_pay_len; ++k) {
                if (memcmp(dst_pay + k, pat, 10u) == 0) {
                    if (out_len + 6u + new_pay_len + 2u > out_cap) return 0u;
                    memmove(dst_pay + k + 12u, dst_pay + k + 10u, new_pay_len - (k + 10u));
                    dst_pay[k + 4u] = 0x04u;
                    dst_pay[k + 10u] = 0x00u;
                    dst_pay[k + 11u] = arg->rsp_widen_status_4b ? 0xC0u : 0x00u;
                    uint32_t glen = (uint32_t)dst_pay[8] | ((uint32_t)dst_pay[9] << 8) |
                                    ((uint32_t)dst_pay[10] << 16) | ((uint32_t)dst_pay[11] << 24);
                    glen += 2u;
                    dst_pay[8] = (uint8_t)(glen & 0xFFu);
                    dst_pay[9] = (uint8_t)((glen >> 8) & 0xFFu);
                    dst_pay[10] = (uint8_t)((glen >> 16) & 0xFFu);
                    dst_pay[11] = (uint8_t)((glen >> 24) & 0xFFu);
                    new_pay_len += 2u;
                    break;
                }
            }
        }
        if (!is_srv_to_cli && is_cmd && arg->req_echo_declare_empty_ds) {
            const uint8_t ds_orig[10] = {0x00u, 0x00u, 0x00u, 0x08u, 0x02u, 0x00u, 0x00u, 0x00u, 0x01u, 0x01u};
            const uint8_t ds_flip[10] = {0x00u, 0x00u, 0x00u, 0x08u, 0x02u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u};
            for (size_t k = 12u; k + 10u <= new_pay_len; ++k) {
                if (memcmp(dst_pay + k, ds_orig, 10u) == 0) {
                    memcpy(dst_pay + k, ds_flip, 10u);
                }
            }
        }
        if (!is_srv_to_cli && is_cmd && (arg->req_echo_strip_dst || arg->cmd_strip_elem != 0u)) {
            uint16_t target_el = arg->req_echo_strip_dst ? 0x0800u : arg->cmd_strip_elem;
            uint8_t lo = (uint8_t)(target_el & 0xFFu);
            uint8_t hi = (uint8_t)((target_el >> 8) & 0xFFu);
            for (size_t k = 12u; k + 8u <= new_pay_len;) {
                uint16_t eg = (uint16_t)(dst_pay[k] | ((uint16_t)dst_pay[k + 1u] << 8));
                uint16_t ee = (uint16_t)(dst_pay[k + 2u] | ((uint16_t)dst_pay[k + 3u] << 8));
                uint32_t evl = (uint32_t)dst_pay[k + 4u] | ((uint32_t)dst_pay[k + 5u] << 8) |
                               ((uint32_t)dst_pay[k + 6u] << 16) | ((uint32_t)dst_pay[k + 7u] << 24);
                size_t elen = 8u + (size_t)evl;
                if (k + elen > new_pay_len) break;
                if (eg == 0x0000u && dst_pay[k + 2u] == lo && dst_pay[k + 3u] == hi) {
                    memmove(dst_pay + k, dst_pay + k + elen, new_pay_len - (k + elen));
                    uint32_t glen = (uint32_t)dst_pay[8] | ((uint32_t)dst_pay[9] << 8) |
                                    ((uint32_t)dst_pay[10] << 16) | ((uint32_t)dst_pay[11] << 24);
                    glen -= (uint32_t)elen;
                    dst_pay[8] = (uint8_t)(glen & 0xFFu);
                    dst_pay[9] = (uint8_t)((glen >> 8) & 0xFFu);
                    dst_pay[10] = (uint8_t)((glen >> 16) & 0xFFu);
                    dst_pay[11] = (uint8_t)((glen >> 24) & 0xFFu);
                    new_pay_len -= elen;
                    break;
                }
                (void)ee;
                k += elen;
            }
        }
        if (!is_srv_to_cli && is_cmd && arg->cmd_strip_group_len) {
            if (new_pay_len >= 12u) {
                memmove(dst_pay, dst_pay + 12u, new_pay_len - 12u);
                new_pay_len -= 12u;
            }
        }
        if (!is_srv_to_cli && is_cmd && arg->cmd_bad_group_len && new_pay_len >= 12u) {
            uint32_t glen = (uint32_t)dst_pay[8] | ((uint32_t)dst_pay[9] << 8) |
                            ((uint32_t)dst_pay[10] << 16) | ((uint32_t)dst_pay[11] << 24);
            glen += 4u;
            dst_pay[8] = (uint8_t)(glen & 0xFFu);
            dst_pay[9] = (uint8_t)((glen >> 8) & 0xFFu);
            dst_pay[10] = (uint8_t)((glen >> 16) & 0xFFu);
            dst_pay[11] = (uint8_t)((glen >> 24) & 0xFFu);
        }
        if (!is_srv_to_cli && is_cmd && arg->store_bad_prio) {
            const uint8_t prio_orig[10] = {0x00u, 0x00u, 0x00u, 0x07u, 0x02u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u};
            for (size_t k = 12u; k + 10u <= new_pay_len; ++k) {
                if (memcmp(dst_pay + k, prio_orig, 10u) == 0) {
                    dst_pay[k + 8u] = 0x03u;
                    break;
                }
            }
        }
        if (!is_srv_to_cli && !is_cmd && is_last && arg->append_dup_patient_id) {
            static const uint8_t kDupPidElem[12] = {
                0x10u, 0x00u, 0x20u, 0x00u, 'L', 'O', 0x04u, 0x00u, 'D', 'U', 'P', '1'
            };
            if (out_len + 6u + new_pay_len + sizeof(kDupPidElem) > out_cap) return 0u;
            memcpy(dst_pay + new_pay_len, kDupPidElem, sizeof(kDupPidElem));
            new_pay_len += sizeof(kDupPidElem);
        }
        if (!is_srv_to_cli && !is_cmd && is_last && arg->append_dup_sq_tag) {
            static const uint8_t kDupSqElem[44] = {
                0x40u, 0x00u, 0x75u, 0x02u, 'S', 'Q', 0x00u, 0x00u,
                0x20u, 0x00u, 0x00u, 0x00u,
                0xFEu, 0xFFu, 0x00u, 0xE0u, 0x18u, 0x00u, 0x00u, 0x00u,
                0x10u, 0x00u, 0x20u, 0x00u, 'L', 'O', 0x04u, 0x00u, 'D', 'U', 'P', '1',
                0x10u, 0x00u, 0x20u, 0x00u, 'L', 'O', 0x04u, 0x00u, 'D', 'U', 'P', '2'
            };
            if (out_len + 6u + new_pay_len + sizeof(kDupSqElem) > out_cap) return 0u;
            memcpy(dst_pay + new_pay_len, kDupSqElem, sizeof(kDupSqElem));
            new_pay_len += sizeof(kDupSqElem);
        }
        if (!is_srv_to_cli && !is_cmd && is_last && arg->append_bad_sq_ds) {
            static const uint8_t kBadSqElem[20] = {
                0x40u, 0x00u, 0x75u, 0x02u, 'S', 'Q', 0x00u, 0x00u,
                0x04u, 0x00u, 0x00u, 0x00u,
                0xFEu, 0xFFu, 0x00u, 0xE0u, 0x00u, 0x00u, 0x00u, 0x00u
            };
            if (out_len + 6u + new_pay_len + sizeof(kBadSqElem) > out_cap) return 0u;
            memcpy(dst_pay + new_pay_len, kBadSqElem, sizeof(kBadSqElem));
            new_pay_len += sizeof(kBadSqElem);
        }
        if (!is_srv_to_cli && !is_cmd && is_last && arg->append_sq_257_items) {
            const size_t sq_bytes = 12u + 257u * 8u;
            if (out_len + 6u + new_pay_len + sq_bytes > out_cap) return 0u;
            uint8_t sq_hdr[12] = {
                0x40u, 0x00u, 0x75u, 0x02u, 'S', 'Q', 0x00u, 0x00u,
                0x08u, 0x08u, 0x00u, 0x00u
            };
            memcpy(dst_pay + new_pay_len, sq_hdr, sizeof(sq_hdr));
            new_pay_len += sizeof(sq_hdr);
            for (size_t it = 0u; it < 257u; ++it) {
                static const uint8_t kEmptyItem[8] = {
                    0xFEu, 0xFFu, 0x00u, 0xE0u, 0x00u, 0x00u, 0x00u, 0x00u
                };
                memcpy(dst_pay + new_pay_len, kEmptyItem, sizeof(kEmptyItem));
                new_pay_len += sizeof(kEmptyItem);
            }
        }

        uint32_t new_pdv_len = (uint32_t)(2u + new_pay_len);
        out_pdu[out_len] = (uint8_t)((new_pdv_len >> 24) & 0xFFu);
        out_pdu[out_len + 1u] = (uint8_t)((new_pdv_len >> 16) & 0xFFu);
        out_pdu[out_len + 2u] = (uint8_t)((new_pdv_len >> 8) & 0xFFu);
        out_pdu[out_len + 3u] = (uint8_t)(new_pdv_len & 0xFFu);
        out_pdu[out_len + 4u] = pc_id;
        out_pdu[out_len + 5u] = ctrl;
        out_len += 6u + new_pay_len;
    }
    if (!is_srv_to_cli && arg->req_append_trailing_pdv) {
        if (out_len + 8u > out_cap) return 0u;
        out_pdu[out_len] = 0x00u;
        out_pdu[out_len + 1u] = 0x00u;
        out_pdu[out_len + 2u] = 0x00u;
        out_pdu[out_len + 3u] = 0x04u;
        out_pdu[out_len + 4u] = 0x01u;
        out_pdu[out_len + 5u] = 0x03u;
        out_pdu[out_len + 6u] = 0x00u;
        out_pdu[out_len + 7u] = 0x00u;
        out_len += 8u;
    }
    uint32_t new_pdu_len = (uint32_t)(out_len - 6u);
    out_pdu[2] = (uint8_t)((new_pdu_len >> 24) & 0xFFu);
    out_pdu[3] = (uint8_t)((new_pdu_len >> 16) & 0xFFu);
    out_pdu[4] = (uint8_t)((new_pdu_len >> 8) & 0xFFu);
    out_pdu[5] = (uint8_t)(new_pdu_len & 0xFFu);
    return out_len;
}

static void* status_proxy_thread(void* raw) {
    StatusProxyArg* arg = (StatusProxyArg*)raw;
    int cli = accept(arg->listen_fd, NULL, NULL);
    if (cli < 0) return NULL;
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) { close(cli); return NULL; }
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons((uint16_t)arg->upstream_port);
    inet_pton(AF_INET, "127.0.0.1", &sin.sin_addr);
    if (connect(srv, (struct sockaddr*)&sin, sizeof(sin)) != 0) {
        close(cli);
        close(srv);
        return NULL;
    }
    uint8_t cli_acc[65536];
    size_t cli_acc_len = 0;
    uint8_t srv_acc[65536];
    size_t srv_acc_len = 0;
    uint8_t srv_cmd_acc[4096];
    size_t srv_cmd_len = 0;
    uint8_t out_pdu[65664];
    uint8_t cli_cmd_acc[4096];
    size_t cli_cmd_len = 0;
    uint8_t cli_ds_acc[4096];
    size_t cli_ds_len = 0;
    struct pollfd pfds[2];
    uint8_t buf[4096];
    int open_mask = 3;
    while (open_mask == 3) {
        pfds[0].fd = cli; pfds[0].events = POLLIN; pfds[0].revents = 0;
        pfds[1].fd = srv; pfds[1].events = POLLIN; pfds[1].revents = 0;
        if (poll(pfds, 2, 3000) <= 0) break;
        if (pfds[0].revents & (POLLIN | POLLHUP)) {
            ssize_t n = recv(cli, buf, sizeof(buf), 0);
            if (n <= 0) {
                if (cli_acc_len > 0u) {
                    (void)send_all_fd(srv, cli_acc, cli_acc_len);
                    cli_acc_len = 0;
                }
                shutdown(srv, SHUT_WR);
                open_mask &= ~1;
            } else {
                if (cli_acc_len + (size_t)n > sizeof(cli_acc)) { open_mask = 0; break; }
                memcpy(cli_acc + cli_acc_len, buf, (size_t)n);
                cli_acc_len += (size_t)n;
                while (cli_acc_len >= 6u) {
                    uint32_t plen = ((uint32_t)cli_acc[2] << 24) | ((uint32_t)cli_acc[3] << 16) |
                                    ((uint32_t)cli_acc[4] << 8) | (uint32_t)cli_acc[5];
                    size_t total = 6u + (size_t)plen;
                    if (cli_acc_len < total) break;
                    if (cli_acc[0] == 0x07u && total > 6u) {
                        size_t raw_len = total - 6u;
                        size_t cpy = (raw_len > sizeof(arg->observed_cli_abort_payload))
                                         ? sizeof(arg->observed_cli_abort_payload)
                                         : raw_len;
                        memcpy(arg->observed_cli_abort_payload, cli_acc + 6u, cpy);
                        arg->observed_cli_abort_payload_len = raw_len;
                        arg->observed_cli_abort = 1;
                    }
                    if (cli_acc[0] == 0x01u && total >= 74u) {
                        if (arg->pause_before_assoc_forward && arg->sync_mu && arg->sync_cv) {
                            pthread_mutex_lock(arg->sync_mu);
                            arg->assoc_paused = 1;
                            pthread_cond_broadcast(arg->sync_cv);
                            while (!arg->release_assoc) {
                                pthread_cond_wait(arg->sync_cv, arg->sync_mu);
                            }
                            pthread_mutex_unlock(arg->sync_mu);
                        }
                        if (arg->has_override_rq_proto) {
                            cli_acc[6] = (uint8_t)((arg->override_rq_proto >> 8) & 0xFFu);
                            cli_acc[7] = (uint8_t)(arg->override_rq_proto & 0xFFu);
                        }
                        if (arg->has_override_rq_max_pdu) {
                            size_t ipos = 74u;
                            while (ipos + 4u <= total) {
                                uint8_t itype = cli_acc[ipos];
                                uint16_t ilen = (uint16_t)(((uint16_t)cli_acc[ipos + 2u] << 8) | cli_acc[ipos + 3u]);
                                if (4u + (size_t)ilen > total - ipos) break;
                                if (itype == 0x50u) {
                                    size_t spos = ipos + 4u;
                                    size_t iend = ipos + 4u + (size_t)ilen;
                                    while (spos + 4u <= iend) {
                                        uint8_t stype = cli_acc[spos];
                                        uint16_t slen = (uint16_t)(((uint16_t)cli_acc[spos + 2u] << 8) | cli_acc[spos + 3u]);
                                        if (4u + (size_t)slen > iend - spos) break;
                                        if (stype == 0x51u && slen == 4u) {
                                            uint32_t mv = arg->override_rq_max_pdu;
                                            cli_acc[spos + 4u] = (uint8_t)((mv >> 24) & 0xFFu);
                                            cli_acc[spos + 5u] = (uint8_t)((mv >> 16) & 0xFFu);
                                            cli_acc[spos + 6u] = (uint8_t)((mv >> 8) & 0xFFu);
                                            cli_acc[spos + 7u] = (uint8_t)(mv & 0xFFu);
                                        }
                                        spos += 4u + (size_t)slen;
                                    }
                                }
                                ipos += 4u + (size_t)ilen;
                            }
                        }
                        if (arg->rewrite_assoc_from && arg->rewrite_assoc_to && arg->rewrite_assoc_len > 0u) {
                            for (size_t k = 6u; k + arg->rewrite_assoc_len <= total; ++k) {
                                if (memcmp(cli_acc + k, arg->rewrite_assoc_from, arg->rewrite_assoc_len) == 0) {
                                    memcpy(cli_acc + k, arg->rewrite_assoc_to, arg->rewrite_assoc_len);
                                }
                            }
                        }
                        int sent_custom = 0;
                        if (arg->echo_bad_assoc_to_ct) {
                            size_t ipos = 74u;
                            while (ipos + 4u <= total) {
                                uint8_t itype = cli_acc[ipos];
                                uint16_t ilen = (uint16_t)(((uint16_t)cli_acc[ipos + 2u] << 8) | cli_acc[ipos + 3u]);
                                if (4u + (size_t)ilen > total - ipos) break;
                                if (itype == 0x20u && ilen >= 8u && cli_acc[ipos + 8u] == 0x30u) {
                                    uint16_t alen = (uint16_t)(((uint16_t)cli_acc[ipos + 10u] << 8) | cli_acc[ipos + 11u]);
                                    if (alen == 17u && memcmp(cli_acc + ipos + 12u, "1.2.840.10008.1.1", 17u) == 0) {
                                        static const char kCtUid[26] = "1.2.840.10008.5.1.4.1.1.2";
                                        uint8_t mod_ac[1024];
                                        if (total + 8u <= sizeof(mod_ac)) {
                                            size_t before = ipos + 12u;
                                            size_t after = before + 17u;
                                            memcpy(mod_ac, cli_acc, before);
                                            memcpy(mod_ac + before, kCtUid, 25u);
                                            memcpy(mod_ac + before + 25u, cli_acc + after, total - after);
                                            uint16_t nilen = (uint16_t)(ilen + 8u);
                                            mod_ac[ipos + 2u] = (uint8_t)((nilen >> 8) & 0xFFu);
                                            mod_ac[ipos + 3u] = (uint8_t)(nilen & 0xFFu);
                                            mod_ac[ipos + 10u] = 0x00u;
                                            mod_ac[ipos + 11u] = 25u;
                                            uint32_t np = plen + 8u;
                                            mod_ac[2] = (uint8_t)((np >> 24) & 0xFFu);
                                            mod_ac[3] = (uint8_t)((np >> 16) & 0xFFu);
                                            mod_ac[4] = (uint8_t)((np >> 8) & 0xFFu);
                                            mod_ac[5] = (uint8_t)(np & 0xFFu);
                                            if (send_all_fd(srv, mod_ac, total + 8u) != 0) open_mask = 0;
                                            sent_custom = 1;
                                        }
                                        break;
                                    }
                                }
                                ipos += 4u + (size_t)ilen;
                            }
                        } else if (arg->assoc_dup_pc_valid_first) {
                            size_t ipos = 74u;
                            while (ipos + 4u <= total) {
                                uint8_t itype = cli_acc[ipos];
                                uint16_t ilen = (uint16_t)(((uint16_t)cli_acc[ipos + 2u] << 8) | cli_acc[ipos + 3u]);
                                if (4u + (size_t)ilen > total - ipos) break;
                                if (itype == 0x20u) {
                                    static const uint8_t kRejPcItem[53] = {
                                        0x20u, 0x00u, 0x00u, 0x31u,
                                        0x01u, 0x00u, 0x00u, 0x00u,
                                        0x30u, 0x00u, 0x00u, 0x12u,
                                        '1','.','2','.','8','4','0','.','9','9','9','.','9','.','9','.','1','0',
                                        0x40u, 0x00u, 0x00u, 0x13u,
                                        '1','.','2','.','8','4','0','.','1','0','0','0','8','.','1','.','2','.','1'
                                    };
                                    size_t after_pc = ipos + 4u + (size_t)ilen;
                                    uint32_t np = plen + 53u;
                                    cli_acc[2] = (uint8_t)((np >> 24) & 0xFFu);
                                    cli_acc[3] = (uint8_t)((np >> 16) & 0xFFu);
                                    cli_acc[4] = (uint8_t)((np >> 8) & 0xFFu);
                                    cli_acc[5] = (uint8_t)(np & 0xFFu);
                                    if (send_all_fd(srv, cli_acc, after_pc) != 0 ||
                                        send_all_fd(srv, kRejPcItem, sizeof(kRejPcItem)) != 0 ||
                                        send_all_fd(srv, cli_acc + after_pc, total - after_pc) != 0) {
                                        open_mask = 0;
                                    }
                                    sent_custom = 1;
                                    break;
                                }
                                ipos += 4u + (size_t)ilen;
                            }
                        } else if (arg->assoc_truncate_item && plen > 6u && total > 9u) {
                            uint32_t np = plen - 3u;
                            cli_acc[2] = (uint8_t)((np >> 24) & 0xFFu);
                            cli_acc[3] = (uint8_t)((np >> 16) & 0xFFu);
                            cli_acc[4] = (uint8_t)((np >> 8) & 0xFFu);
                            cli_acc[5] = (uint8_t)(np & 0xFFu);
                            if (send_all_fd(srv, cli_acc, total - 3u) != 0) open_mask = 0;
                            sent_custom = 1;
                        } else if (arg->assoc_nul_uid) {
                            size_t ipos = 74u;
                            while (ipos + 4u <= total) {
                                uint8_t itype = cli_acc[ipos];
                                uint16_t ilen = (uint16_t)(((uint16_t)cli_acc[ipos + 2u] << 8) | cli_acc[ipos + 3u]);
                                if (4u + (size_t)ilen > total - ipos) break;
                                if (itype == 0x20u && ilen >= 4u) {
                                    size_t spos = ipos + 8u;
                                    size_t iend = ipos + 4u + (size_t)ilen;
                                    while (spos + 4u <= iend) {
                                        uint8_t stype = cli_acc[spos];
                                        uint16_t slen = (uint16_t)(((uint16_t)cli_acc[spos + 2u] << 8) | cli_acc[spos + 3u]);
                                        if (4u + (size_t)slen > iend - spos) break;
                                        if (stype == 0x40u && slen >= 19u &&
                                            memcmp(cli_acc + spos + 4u, "1.2.840.10008.1.2.1", 19u) == 0) {
                                            uint8_t mod_nul[1024];
                                            static const uint8_t kNulSuf[4] = {0x00u, 'X', 'Y', 'Z'};
                                            size_t ins = (slen == 19u) ? 4u : 3u;
                                            size_t ins_at = spos + 4u + (size_t)slen;
                                            if (total + ins <= sizeof(mod_nul)) {
                                                memcpy(mod_nul, cli_acc, ins_at);
                                                memcpy(mod_nul + ins_at, kNulSuf + (slen == 19u ? 0u : 1u), ins);
                                                memcpy(mod_nul + ins_at + ins, cli_acc + ins_at, total - ins_at);
                                                uint16_t nslen = (uint16_t)(slen + ins);
                                                uint16_t nilen = (uint16_t)(ilen + ins);
                                                uint32_t np = plen + (uint32_t)ins;
                                                mod_nul[spos + 2u] = (uint8_t)((nslen >> 8) & 0xFFu);
                                                mod_nul[spos + 3u] = (uint8_t)(nslen & 0xFFu);
                                                mod_nul[ipos + 2u] = (uint8_t)((nilen >> 8) & 0xFFu);
                                                mod_nul[ipos + 3u] = (uint8_t)(nilen & 0xFFu);
                                                mod_nul[2] = (uint8_t)((np >> 24) & 0xFFu);
                                                mod_nul[3] = (uint8_t)((np >> 16) & 0xFFu);
                                                mod_nul[4] = (uint8_t)((np >> 8) & 0xFFu);
                                                mod_nul[5] = (uint8_t)(np & 0xFFu);
                                                if (send_all_fd(srv, mod_nul, total + ins) != 0) open_mask = 0;
                                                sent_custom = 1;
                                            }
                                            break;
                                        }
                                        spos += 4u + (size_t)slen;
                                    }
                                    if (sent_custom) break;
                                }
                                ipos += 4u + (size_t)ilen;
                            }
                        } else if (arg->rewrite_app_ctx_uid) {
                            size_t ipos = 74u;
                            size_t nuid = strlen(arg->rewrite_app_ctx_uid);
                            while (ipos + 4u <= total) {
                                uint8_t itype = cli_acc[ipos];
                                uint16_t ilen = (uint16_t)(((uint16_t)cli_acc[ipos + 2u] << 8) | cli_acc[ipos + 3u]);
                                if (4u + (size_t)ilen > total - ipos) break;
                                if (itype == 0x10u) {
                                    uint8_t mod_app[2048];
                                    size_t after = ipos + 4u + (size_t)ilen;
                                    size_t ntotal = total - (size_t)ilen + nuid;
                                    if (ntotal <= sizeof(mod_app)) {
                                        memcpy(mod_app, cli_acc, ipos + 4u);
                                        memcpy(mod_app + ipos + 4u, arg->rewrite_app_ctx_uid, nuid);
                                        memcpy(mod_app + ipos + 4u + nuid, cli_acc + after, total - after);
                                        mod_app[ipos + 2u] = (uint8_t)((nuid >> 8) & 0xFFu);
                                        mod_app[ipos + 3u] = (uint8_t)(nuid & 0xFFu);
                                        uint32_t np = (uint32_t)(ntotal - 6u);
                                        mod_app[2] = (uint8_t)((np >> 24) & 0xFFu);
                                        mod_app[3] = (uint8_t)((np >> 16) & 0xFFu);
                                        mod_app[4] = (uint8_t)((np >> 8) & 0xFFu);
                                        mod_app[5] = (uint8_t)(np & 0xFFu);
                                        if (send_all_fd(srv, mod_app, ntotal) != 0) open_mask = 0;
                                        sent_custom = 1;
                                    }
                                    break;
                                }
                                ipos += 4u + (size_t)ilen;
                            }
                        } else if (arg->dup_pc_assoc_rejected) {
                            size_t ipos = 74u;
                            while (ipos + 4u <= total) {
                                uint8_t itype = cli_acc[ipos];
                                uint16_t ilen = (uint16_t)(((uint16_t)cli_acc[ipos + 2u] << 8) | cli_acc[ipos + 3u]);
                                if (4u + (size_t)ilen > total - ipos) break;
                                if (itype == 0x20u) {
                                    static const uint8_t kRejPcItem[53] = {
                                        0x20u, 0x00u, 0x00u, 0x31u,
                                        0x01u, 0x00u, 0x00u, 0x00u,
                                        0x30u, 0x00u, 0x00u, 0x12u,
                                        '1','.','2','.','8','4','0','.','9','9','9','.','9','.','9','.','1','0',
                                        0x40u, 0x00u, 0x00u, 0x13u,
                                        '1','.','2','.','8','4','0','.','1','0','0','0','8','.','1','.','2','.','1'
                                    };
                                    uint32_t np = plen + 53u;
                                    cli_acc[2] = (uint8_t)((np >> 24) & 0xFFu);
                                    cli_acc[3] = (uint8_t)((np >> 16) & 0xFFu);
                                    cli_acc[4] = (uint8_t)((np >> 8) & 0xFFu);
                                    cli_acc[5] = (uint8_t)(np & 0xFFu);
                                    if (send_all_fd(srv, cli_acc, ipos) != 0 ||
                                        send_all_fd(srv, kRejPcItem, sizeof(kRejPcItem)) != 0 ||
                                        send_all_fd(srv, cli_acc + ipos, total - ipos) != 0) {
                                        open_mask = 0;
                                    }
                                    sent_custom = 1;
                                    break;
                                }
                                ipos += 4u + (size_t)ilen;
                            }
                        } else if (arg->dup_rq_max_pdu) {
                            size_t ipos = 74u;
                            while (ipos + 4u <= total) {
                                uint8_t itype = cli_acc[ipos];
                                uint16_t ilen = (uint16_t)(((uint16_t)cli_acc[ipos + 2u] << 8) | cli_acc[ipos + 3u]);
                                if (4u + (size_t)ilen > total - ipos) break;
                                if (itype == 0x50u && total + 8u <= sizeof(cli_acc)) {
                                    static const uint8_t kExtraMaxPdu[8] = {
                                        0x51u, 0x00u, 0x00u, 0x04u, 0x00u, 0x00u, 0x10u, 0x00u
                                    };
                                    size_t after_ui = ipos + 4u + (size_t)ilen;
                                    uint16_t nilen = (uint16_t)(ilen + 8u);
                                    uint32_t np = plen + 8u;
                                    cli_acc[ipos + 2u] = (uint8_t)((nilen >> 8) & 0xFFu);
                                    cli_acc[ipos + 3u] = (uint8_t)(nilen & 0xFFu);
                                    cli_acc[2] = (uint8_t)((np >> 24) & 0xFFu);
                                    cli_acc[3] = (uint8_t)((np >> 16) & 0xFFu);
                                    cli_acc[4] = (uint8_t)((np >> 8) & 0xFFu);
                                    cli_acc[5] = (uint8_t)(np & 0xFFu);
                                    if (send_all_fd(srv, cli_acc, after_ui) != 0 ||
                                        send_all_fd(srv, kExtraMaxPdu, sizeof(kExtraMaxPdu)) != 0 ||
                                        send_all_fd(srv, cli_acc + after_ui, total - after_ui) != 0) {
                                        open_mask = 0;
                                    }
                                    sent_custom = 1;
                                    break;
                                }
                                ipos += 4u + (size_t)ilen;
                            }
                        } else if (arg->shrink_rq_to_67) {
                            cli_acc[2] = 0u;
                            cli_acc[3] = 0u;
                            cli_acc[4] = 0u;
                            cli_acc[5] = 67u;
                            if (send_all_fd(srv, cli_acc, 6u + 67u) != 0) open_mask = 0;
                            sent_custom = 1;
                            arg->shrink_rq_to_67 = 0;
                        }
                        if (!sent_custom && open_mask != 0 && send_all_fd(srv, cli_acc, total) != 0) {
                            open_mask = 0;
                        }
                    } else if (cli_acc[0] == 0x04u) {
                        arg->cli_pdata_count++;
                        if ((size_t)plen > arg->max_cli_pdata_plen) arg->max_cli_pdata_plen = (size_t)plen;
                        {
                            size_t spos = 6u;
                            while (spos + 6u <= total) {
                                uint32_t pdv_len = ((uint32_t)cli_acc[spos] << 24) |
                                                   ((uint32_t)cli_acc[spos + 1u] << 16) |
                                                   ((uint32_t)cli_acc[spos + 2u] << 8) |
                                                   (uint32_t)cli_acc[spos + 3u];
                                spos += 4u;
                                if (pdv_len < 2u || (size_t)pdv_len > total - spos) break;
                                uint8_t ctrl = cli_acc[spos + 1u];
                                size_t pay_len = (size_t)pdv_len - 2u;
                                if (pay_len > arg->max_cli_pdv_payload_len) arg->max_cli_pdv_payload_len = pay_len;
                                if ((pay_len & 1u) != 0u) arg->saw_odd_cli_pdv_payload = 1;
                                if (arg->capture_cstore_uids && pay_len > 0u) {
                                    if ((ctrl & 0x01u) != 0u && cli_cmd_len + pay_len <= sizeof(cli_cmd_acc)) {
                                        memcpy(cli_cmd_acc + cli_cmd_len, cli_acc + spos + 2u, pay_len);
                                        cli_cmd_len += pay_len;
                                    } else if ((ctrl & 0x01u) == 0u && cli_ds_len + pay_len <= sizeof(cli_ds_acc)) {
                                        memcpy(cli_ds_acc + cli_ds_len, cli_acc + spos + 2u, pay_len);
                                        cli_ds_len += pay_len;
                                    }
                                }
                                spos += (size_t)pdv_len;
                            }
                            if (arg->capture_cstore_uids) {
                                for (size_t k = 0u; k + 8u <= cli_cmd_len;) {
                                    uint16_t cg = (uint16_t)(cli_cmd_acc[k] | ((uint16_t)cli_cmd_acc[k + 1u] << 8));
                                    uint16_t ce = (uint16_t)(cli_cmd_acc[k + 2u] | ((uint16_t)cli_cmd_acc[k + 3u] << 8));
                                    uint32_t cvl = (uint32_t)cli_cmd_acc[k + 4u] | ((uint32_t)cli_cmd_acc[k + 5u] << 8) |
                                                   ((uint32_t)cli_cmd_acc[k + 6u] << 16) | ((uint32_t)cli_cmd_acc[k + 7u] << 24);
                                    if (8u + (size_t)cvl > cli_cmd_len - k) break;
                                    if (cg == 0x0000u && (ce == 0x0002u || ce == 0x1000u) && cvl < 80u) {
                                        char* dst = (ce == 0x0002u) ? arg->cap_cmd_cls : arg->cap_cmd_inst;
                                        size_t ul = (size_t)cvl;
                                        memcpy(dst, cli_cmd_acc + k + 8u, ul);
                                        while (ul > 0u && (dst[ul - 1u] == '\0' || dst[ul - 1u] == ' ')) --ul;
                                        dst[ul] = '\0';
                                        if (ce == 0x0002u) arg->found_cap_cmd_cls = 1;
                                        else arg->found_cap_cmd_inst = 1;
                                    }
                                    k += 8u + (size_t)cvl;
                                }
                                for (size_t k = 0u; k + 8u <= cli_ds_len;) {
                                    uint16_t dg = (uint16_t)(cli_ds_acc[k] | ((uint16_t)cli_ds_acc[k + 1u] << 8));
                                    uint16_t de = (uint16_t)(cli_ds_acc[k + 2u] | ((uint16_t)cli_ds_acc[k + 3u] << 8));
                                    char vr0 = (char)cli_ds_acc[k + 4u], vr1 = (char)cli_ds_acc[k + 5u];
                                    size_t hdr_sz = 8u;
                                    uint32_t dvl = (uint32_t)(cli_ds_acc[k + 6u] | ((uint32_t)cli_ds_acc[k + 7u] << 8));
                                    if ((vr0 == 'O' && (vr1 == 'B' || vr1 == 'W' || vr1 == 'F' || vr1 == 'D' || vr1 == 'L')) ||
                                        (vr0 == 'S' && vr1 == 'Q') || (vr0 == 'U' && (vr1 == 'C' || vr1 == 'N' || vr1 == 'R' || vr1 == 'T'))) {
                                        if (k + 12u > cli_ds_len) break;
                                        hdr_sz = 12u;
                                        dvl = (uint32_t)cli_ds_acc[k + 8u] | ((uint32_t)cli_ds_acc[k + 9u] << 8) |
                                              ((uint32_t)cli_ds_acc[k + 10u] << 16) | ((uint32_t)cli_ds_acc[k + 11u] << 24);
                                    }
                                    if (dvl == 0xFFFFFFFFu || hdr_sz + (size_t)dvl > cli_ds_len - k) break;
                                    if (dg == 0x0008u && (de == 0x0016u || de == 0x0018u) && hdr_sz == 8u && dvl < 80u) {
                                        char* dst = (de == 0x0016u) ? arg->cap_ds_cls : arg->cap_ds_inst;
                                        size_t ul = (size_t)dvl;
                                        memcpy(dst, cli_ds_acc + k + 8u, ul);
                                        while (ul > 0u && (dst[ul - 1u] == '\0' || dst[ul - 1u] == ' ')) --ul;
                                        dst[ul] = '\0';
                                        if (de == 0x0016u) arg->found_cap_ds_cls = 1;
                                        else arg->found_cap_ds_inst = 1;
                                    }
                                    k += hdr_sz + (size_t)dvl;
                                }
                            }
                        }
                        if (arg->malformed_pdata_after_assoc) {
                            static const uint8_t kMalformedPdata[11] = {
                                0x04u, 0x00u, 0x00u, 0x00u, 0x00u, 0x05u,
                                0x00u, 0x00u, 0x00u, 0x01u, 0x01u
                            };
                            if (send_all_fd(srv, kMalformedPdata, sizeof(kMalformedPdata)) != 0) {
                                open_mask = 0;
                            }
                            arg->malformed_pdata_after_assoc = 0;
                        } else if (arg->send_zero_len_pdata_after_assoc) {
                            static const uint8_t kZeroPdata[6] = {0x04u, 0x00u, 0u, 0u, 0u, 0u};
                            if (send_all_fd(srv, kZeroPdata, sizeof(kZeroPdata)) != 0) open_mask = 0;
                            arg->send_zero_len_pdata_after_assoc = 0;
                        } else if (arg->send_oversized_pdata_header_16385) {
                            static const uint8_t kOver16385Hdr[22] = {
                                0x04u, 0x00u, 0x00u, 0x00u, 0x40u, 0x01u,
                                0x00u, 0x00u, 0x00u, 0x0Cu, 0x01u, 0x03u,
                                0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u
                            };
                            if (send_all_fd(srv, kOver16385Hdr, sizeof(kOver16385Hdr)) != 0) open_mask = 0;
                            arg->send_oversized_pdata_header_16385 = 0;
                        } else if (arg->inject_srv_release_rq_on_pdata) {
                            static const uint8_t kRelRqToCli[10] = {
                                0x05u, 0x00u, 0x00u, 0x00u, 0x00u, 0x04u, 0u, 0u, 0u, 0u
                            };
                            if (send_all_fd(cli, kRelRqToCli, sizeof(kRelRqToCli)) != 0) open_mask = 0;
                            arg->inject_srv_release_rq_on_pdata = 0;
                        } else {
                        size_t out_len = rewrite_pdata_pdu(cli_acc, total, out_pdu, sizeof(out_pdu), 0, arg);
                        if (out_len == 0u || send_all_fd(srv, out_pdu, out_len) != 0) {
                            open_mask = 0;
                        } else if (arg->req_release_mid_cmd) {
                            static const uint8_t kRelRq[10] = {
                                0x05u, 0x00u, 0x00u, 0x00u, 0x00u, 0x04u, 0x00u, 0x00u, 0x00u, 0x00u
                            };
                            if (send_all_fd(srv, kRelRq, sizeof(kRelRq)) != 0) open_mask = 0;
                        } else if (arg->req_echo_declare_empty_ds) {
                            static const uint8_t kEmptyDsPdu[12] = {
                                0x04u, 0x00u, 0x00u, 0x00u, 0x00u, 0x06u,
                                0x00u, 0x00u, 0x00u, 0x02u, 0x01u, 0x02u
                            };
                            if (send_all_fd(srv, kEmptyDsPdu, sizeof(kEmptyDsPdu)) != 0) open_mask = 0;
                        }
                        }
                    } else if (cli_acc[0] == 0x05u) {
                        arg->observed_cli_release_rq = 1;
                        if (arg->bad_release_rq_mode == 1) {
                            static const uint8_t kBadRelShort[11] = {
                                0x05u, 0x00u, 0x00u, 0x00u, 0x00u, 0x05u,
                                0x00u, 0x00u, 0x00u, 0x00u, 0x01u
                            };
                            if (send_all_fd(srv, kBadRelShort, sizeof(kBadRelShort)) != 0) open_mask = 0;
                        } else if (arg->bad_release_rq_mode == 2) {
                            static const uint8_t kBadRelNonZero[10] = {
                                0x05u, 0x00u, 0x00u, 0x00u, 0x00u, 0x04u,
                                0x00u, 0x00u, 0x00u, 0x01u
                            };
                            if (send_all_fd(srv, kBadRelNonZero, sizeof(kBadRelNonZero)) != 0) open_mask = 0;
                        } else if (send_all_fd(srv, cli_acc, total) != 0) {
                            open_mask = 0;
                        }
                    } else if (send_all_fd(srv, cli_acc, total) != 0) {
                        open_mask = 0;
                    }
                    if (open_mask == 0) break;
                    memmove(cli_acc, cli_acc + total, cli_acc_len - total);
                    cli_acc_len -= total;
                }
            }
        }
        if (pfds[1].revents & (POLLIN | POLLHUP)) {
            ssize_t n = recv(srv, buf, sizeof(buf), 0);
            if (n <= 0) {
                if (srv_acc_len > 0u) {
                    (void)send_all_fd(cli, srv_acc, srv_acc_len);
                    srv_acc_len = 0;
                }
                shutdown(cli, SHUT_WR);
                open_mask &= ~2;
            } else {
                if (srv_acc_len + (size_t)n > sizeof(srv_acc)) { open_mask = 0; break; }
                memcpy(srv_acc + srv_acc_len, buf, (size_t)n);
                srv_acc_len += (size_t)n;
                while (srv_acc_len >= 6u) {
                    uint32_t plen = ((uint32_t)srv_acc[2] << 24) | ((uint32_t)srv_acc[3] << 16) |
                                    ((uint32_t)srv_acc[4] << 8) | (uint32_t)srv_acc[5];
                    size_t total = 6u + (size_t)plen;
                    if (srv_acc_len < total) break;
                    arg->observed_srv_pdu_type = srv_acc[0];
                    if ((srv_acc[0] == 0x03u || srv_acc[0] == 0x07u) && total > 6u) {
                        size_t raw_len = total - 6u;
                        size_t cpy = (raw_len > sizeof(arg->observed_srv_pdu_payload))
                                         ? sizeof(arg->observed_srv_pdu_payload)
                                         : raw_len;
                        memcpy(arg->observed_srv_pdu_payload, srv_acc + 6u, cpy);
                        arg->observed_srv_pdu_payload_len = raw_len;
                    }
                    if (srv_acc[0] == 0x02u && arg->delay_ac_ms > 0) {
                        (void)poll(NULL, 0, arg->delay_ac_ms);
                    }
                    if (srv_acc[0] == 0x02u && total >= 74u && arg->has_override_ac_proto) {
                        srv_acc[6] = (uint8_t)((arg->override_ac_proto >> 8) & 0xFFu);
                        srv_acc[7] = (uint8_t)(arg->override_ac_proto & 0xFFu);
                    }
                    if (srv_acc[0] == 0x02u && total >= 74u && arg->has_override_ac_max_pdu) {
                        size_t ipos = 74u;
                        while (ipos + 4u <= total) {
                            uint8_t itype = srv_acc[ipos];
                            uint16_t ilen = (uint16_t)(((uint16_t)srv_acc[ipos + 2u] << 8) | srv_acc[ipos + 3u]);
                            if (4u + (size_t)ilen > total - ipos) break;
                            if (itype == 0x50u) {
                                size_t spos = ipos + 4u;
                                size_t iend = ipos + 4u + (size_t)ilen;
                                while (spos + 4u <= iend) {
                                    uint8_t stype = srv_acc[spos];
                                    uint16_t slen = (uint16_t)(((uint16_t)srv_acc[spos + 2u] << 8) | srv_acc[spos + 3u]);
                                    if (4u + (size_t)slen > iend - spos) break;
                                    if (stype == 0x51u && slen == 4u) {
                                        uint32_t mv = arg->override_ac_max_pdu;
                                        srv_acc[spos + 4u] = (uint8_t)((mv >> 24) & 0xFFu);
                                        srv_acc[spos + 5u] = (uint8_t)((mv >> 16) & 0xFFu);
                                        srv_acc[spos + 6u] = (uint8_t)((mv >> 8) & 0xFFu);
                                        srv_acc[spos + 7u] = (uint8_t)(mv & 0xFFu);
                                    }
                                    spos += 4u + (size_t)slen;
                                }
                            }
                            ipos += 4u + (size_t)ilen;
                        }
                    }
                    if (srv_acc[0] == 0x04u && arg->delay_rsp_ms > 0) {
                        (void)poll(NULL, 0, arg->delay_rsp_ms);
                    }
                    if (srv_acc[0] == 0x02u && total >= 74u && arg->ac_dup_pc1_rejected) {
                        int sent_ac = 0;
                        size_t ipos = 74u;
                        while (ipos + 4u <= total) {
                            uint8_t itype = srv_acc[ipos];
                            uint16_t ilen = (uint16_t)(((uint16_t)srv_acc[ipos + 2u] << 8) | srv_acc[ipos + 3u]);
                            if (4u + (size_t)ilen > total - ipos) break;
                            if (itype == 0x21u) {
                                uint8_t extra_pc[29] = {
                                    0x21u, 0x00u, 0x00u, 0x19u,
                                    0x01u, 0x00u, 0x03u, 0x00u,
                                    0x40u, 0x00u, 0x00u, 0x11u,
                                    '1','.','2','.','8','4','0','.','1','0','0','0','8','.','1','.','2'
                                };
                                if (arg->ac_dup_pc1_rejected == 2) {
                                    extra_pc[4] = 0x03u;
                                    extra_pc[6] = 0x00u;
                                } else if (arg->ac_dup_pc1_rejected == 3) {
                                    extra_pc[4] = 0x03u;
                                    extra_pc[6] = 0x03u;
                                }
                                size_t after = ipos + 4u + (size_t)ilen;
                                uint32_t np = plen + 29u;
                                srv_acc[2] = (uint8_t)((np >> 24) & 0xFFu);
                                srv_acc[3] = (uint8_t)((np >> 16) & 0xFFu);
                                srv_acc[4] = (uint8_t)((np >> 8) & 0xFFu);
                                srv_acc[5] = (uint8_t)(np & 0xFFu);
                                if (send_all_fd(cli, srv_acc, after) != 0 ||
                                    send_all_fd(cli, extra_pc, sizeof(extra_pc)) != 0 ||
                                    send_all_fd(cli, srv_acc + after, total - after) != 0) {
                                    open_mask = 0;
                                }
                                sent_ac = 1;
                                break;
                            }
                            ipos += 4u + (size_t)ilen;
                        }
                        if (!sent_ac && send_all_fd(cli, srv_acc, total) != 0) open_mask = 0;
                    } else if (srv_acc[0] == 0x02u && total >= 74u && arg->ac_ts_mode > 0) {
                        uint8_t out_ac[4096];
                        int sent_ac = 0;
                        if (total + 128u <= sizeof(out_ac)) {
                            memcpy(out_ac, srv_acc, total);
                            size_t mod_len = total;
                            size_t ipos = 74u;
                            while (ipos + 4u <= mod_len) {
                                uint8_t itype = out_ac[ipos];
                                uint16_t ilen = (uint16_t)(((uint16_t)out_ac[ipos + 2u] << 8) | out_ac[ipos + 3u]);
                                if (4u + (size_t)ilen > mod_len - ipos) break;
                                if (itype == 0x21u && ilen >= 4u && out_ac[ipos + 4u] == 1u) {
                                    if (arg->ac_ts_mode == 1) {
                                        static const uint8_t kDupTs[21] = {
                                            0x40u, 0x00u, 0x00u, 0x11u,
                                            '1','.','2','.','8','4','0','.','1','0','0','0','8','.','1','.','2'
                                        };
                                        size_t ins = ipos + 4u + (size_t)ilen;
                                        memmove(out_ac + ins + sizeof(kDupTs), out_ac + ins, mod_len - ins);
                                        memcpy(out_ac + ins, kDupTs, sizeof(kDupTs));
                                        uint16_t nilen = (uint16_t)(ilen + sizeof(kDupTs));
                                        out_ac[ipos + 2u] = (uint8_t)((nilen >> 8) & 0xFFu);
                                        out_ac[ipos + 3u] = (uint8_t)(nilen & 0xFFu);
                                        mod_len += sizeof(kDupTs);
                                    } else if (arg->ac_ts_mode == 2) {
                                        uint8_t kOverTs[69];
                                        kOverTs[0] = 0x40u; kOverTs[1] = 0x00u;
                                        kOverTs[2] = 0x00u; kOverTs[3] = 0x41u;
                                        memcpy(kOverTs + 4u, "1.2.", 4u);
                                        memset(kOverTs + 8u, '1', 61u);
                                        size_t ins = ipos + 4u + (size_t)ilen;
                                        memmove(out_ac + ins + sizeof(kOverTs), out_ac + ins, mod_len - ins);
                                        memcpy(out_ac + ins, kOverTs, sizeof(kOverTs));
                                        uint16_t nilen = (uint16_t)(ilen + sizeof(kOverTs));
                                        out_ac[ipos + 2u] = (uint8_t)((nilen >> 8) & 0xFFu);
                                        out_ac[ipos + 3u] = (uint8_t)(nilen & 0xFFu);
                                        mod_len += sizeof(kOverTs);
                                    } else if (arg->ac_ts_mode == 3) {
                                        size_t spos = ipos + 8u;
                                        size_t item_end = ipos + 4u + (size_t)ilen;
                                        while (spos + 4u <= item_end) {
                                            uint8_t stype = out_ac[spos];
                                            uint16_t slen = (uint16_t)(((uint16_t)out_ac[spos + 2u] << 8) | out_ac[spos + 3u]);
                                            if (4u + (size_t)slen > item_end - spos) break;
                                            if (stype == 0x40u) {
                                                static const uint8_t kNulBad[4] = {0x00u, 'B', 'A', 'D'};
                                                size_t ins = spos + 4u + (size_t)slen;
                                                memmove(out_ac + ins + 4u, out_ac + ins, mod_len - ins);
                                                memcpy(out_ac + ins, kNulBad, 4u);
                                                uint16_t nslen = (uint16_t)(slen + 4u);
                                                uint16_t nilen = (uint16_t)(ilen + 4u);
                                                out_ac[spos + 2u] = (uint8_t)((nslen >> 8) & 0xFFu);
                                                out_ac[spos + 3u] = (uint8_t)(nslen & 0xFFu);
                                                out_ac[ipos + 2u] = (uint8_t)((nilen >> 8) & 0xFFu);
                                                out_ac[ipos + 3u] = (uint8_t)(nilen & 0xFFu);
                                                mod_len += 4u;
                                                break;
                                            }
                                            spos += 4u + (size_t)slen;
                                        }
                                    } else if (arg->ac_ts_mode == 4 || arg->ac_ts_mode == 5) {
                                        size_t spos = ipos + 8u;
                                        size_t item_end = ipos + 4u + (size_t)ilen;
                                        while (spos + 4u <= item_end) {
                                            uint8_t stype = out_ac[spos];
                                            uint16_t slen = (uint16_t)(((uint16_t)out_ac[spos + 2u] << 8) | out_ac[spos + 3u]);
                                            if (4u + (size_t)slen > item_end - spos) break;
                                            if (stype == 0x40u) {
                                                uint16_t new_slen = (arg->ac_ts_mode == 4) ? 65u : 0u;
                                                size_t old_end = spos + 4u + (size_t)slen;
                                                size_t new_end = spos + 4u + (size_t)new_slen;
                                                memmove(out_ac + new_end, out_ac + old_end, mod_len - old_end);
                                                if (arg->ac_ts_mode == 4) {
                                                    memcpy(out_ac + spos + 4u, "1.2.840.10008.1.2", 17u);
                                                    memset(out_ac + spos + 21u, ' ', 48u);
                                                }
                                                uint16_t nilen = (uint16_t)((int)ilen + (int)new_slen - (int)slen);
                                                out_ac[spos + 2u] = (uint8_t)((new_slen >> 8) & 0xFFu);
                                                out_ac[spos + 3u] = (uint8_t)(new_slen & 0xFFu);
                                                out_ac[ipos + 2u] = (uint8_t)((nilen >> 8) & 0xFFu);
                                                out_ac[ipos + 3u] = (uint8_t)(nilen & 0xFFu);
                                                mod_len = (size_t)((ptrdiff_t)mod_len + (ptrdiff_t)new_slen - (ptrdiff_t)slen);
                                                break;
                                            }
                                            spos += 4u + (size_t)slen;
                                        }
                                    }
                                    uint32_t np = (uint32_t)(mod_len - 6u);
                                    out_ac[2] = (uint8_t)((np >> 24) & 0xFFu);
                                    out_ac[3] = (uint8_t)((np >> 16) & 0xFFu);
                                    out_ac[4] = (uint8_t)((np >> 8) & 0xFFu);
                                    out_ac[5] = (uint8_t)(np & 0xFFu);
                                    if (send_all_fd(cli, out_ac, mod_len) != 0) open_mask = 0;
                                    sent_ac = 1;
                                    break;
                                }
                                ipos += 4u + (size_t)ilen;
                            }
                        }
                        if (!sent_ac && send_all_fd(cli, srv_acc, total) != 0) open_mask = 0;
                    } else if (srv_acc[0] == 0x02u && total >= 74u && arg->dup_ac_max_pdu) {
                        int sent_ac = 0;
                        size_t ipos = 74u;
                        while (ipos + 4u <= total) {
                            uint8_t itype = srv_acc[ipos];
                            uint16_t ilen = (uint16_t)(((uint16_t)srv_acc[ipos + 2u] << 8) | srv_acc[ipos + 3u]);
                            if (4u + (size_t)ilen > total - ipos) break;
                            if (itype == 0x50u && total + 8u <= sizeof(srv_acc)) {
                                static const uint8_t kExtraMaxPdu[8] = {
                                    0x51u, 0x00u, 0x00u, 0x04u, 0x00u, 0x00u, 0x10u, 0x00u
                                };
                                size_t after_ui = ipos + 4u + (size_t)ilen;
                                uint16_t nilen = (uint16_t)(ilen + 8u);
                                uint32_t np = plen + 8u;
                                srv_acc[ipos + 2u] = (uint8_t)((nilen >> 8) & 0xFFu);
                                srv_acc[ipos + 3u] = (uint8_t)(nilen & 0xFFu);
                                srv_acc[2] = (uint8_t)((np >> 24) & 0xFFu);
                                srv_acc[3] = (uint8_t)((np >> 16) & 0xFFu);
                                srv_acc[4] = (uint8_t)((np >> 8) & 0xFFu);
                                srv_acc[5] = (uint8_t)(np & 0xFFu);
                                if (send_all_fd(cli, srv_acc, after_ui) != 0 ||
                                    send_all_fd(cli, kExtraMaxPdu, sizeof(kExtraMaxPdu)) != 0 ||
                                    send_all_fd(cli, srv_acc + after_ui, total - after_ui) != 0) {
                                    open_mask = 0;
                                }
                                sent_ac = 1;
                                break;
                            }
                            ipos += 4u + (size_t)ilen;
                        }
                        if (!sent_ac && send_all_fd(cli, srv_acc, total) != 0) open_mask = 0;
                    } else if (srv_acc[0] == 0x04u) {
                        arg->srv_pdata_count++;
                        if ((size_t)plen > arg->max_srv_pdata_plen) arg->max_srv_pdata_plen = (size_t)plen;
                        {
                            size_t spos = 6u;
                            int last_cmd = 0;
                            while (spos + 6u <= total) {
                                uint32_t pdv_len = ((uint32_t)srv_acc[spos] << 24) |
                                                   ((uint32_t)srv_acc[spos + 1u] << 16) |
                                                   ((uint32_t)srv_acc[spos + 2u] << 8) |
                                                   (uint32_t)srv_acc[spos + 3u];
                                spos += 4u;
                                if (pdv_len < 2u || (size_t)pdv_len > total - spos) break;
                                uint8_t ctrl = srv_acc[spos + 1u];
                                size_t pay_len = (size_t)pdv_len - 2u;
                                if ((pay_len & 1u) != 0u) arg->saw_odd_srv_pdv_payload = 1;
                                if ((ctrl & 0x01u) != 0u) {
                                    if (pay_len > 0u && srv_cmd_len + pay_len <= sizeof(srv_cmd_acc)) {
                                        memcpy(srv_cmd_acc + srv_cmd_len, srv_acc + spos + 2u, pay_len);
                                        srv_cmd_len += pay_len;
                                    }
                                    if ((ctrl & 0x02u) != 0u) last_cmd = 1;
                                }
                                spos += (size_t)pdv_len;
                            }
                            for (size_t i = 0u; i + 10u <= srv_cmd_len; ++i) {
                                if (srv_cmd_acc[i] == 0x00u && srv_cmd_acc[i + 1u] == 0x00u &&
                                    srv_cmd_acc[i + 2u] == 0x00u && srv_cmd_acc[i + 3u] == 0x09u &&
                                    srv_cmd_acc[i + 4u] == 0x02u && srv_cmd_acc[i + 5u] == 0x00u &&
                                    srv_cmd_acc[i + 6u] == 0x00u && srv_cmd_acc[i + 7u] == 0x00u) {
                                    arg->observed_status = (uint16_t)(srv_cmd_acc[i + 8u] | ((uint16_t)srv_cmd_acc[i + 9u] << 8));
                                    arg->found_status = 1;
                                    break;
                                }
                            }
                            if (last_cmd) srv_cmd_len = 0u;
                        }
                        size_t out_len = rewrite_pdata_pdu(srv_acc, total, out_pdu, sizeof(out_pdu), 1, arg);
                        if (out_len == 0u || send_all_fd(cli, out_pdu, out_len) != 0) {
                            open_mask = 0;
                        } else if (arg->rsp_append_dummy_ds) {
                            static const uint8_t kDummyDsPdu[24] = {
                                0x04u, 0x00u, 0x00u, 0x00u, 0x00u, 0x12u,
                                0x00u, 0x00u, 0x00u, 0x0Eu,
                                0x01u, 0x02u,
                                0x10u, 0x00u, 0x10u, 0x00u, 0x04u, 0x00u, 0x00u, 0x00u,
                                'B', 'A', 'D', ' '
                            };
                            if (send_all_fd(cli, kDummyDsPdu, sizeof(kDummyDsPdu)) != 0) open_mask = 0;
                        }
                    } else if (send_all_fd(cli, srv_acc, total) != 0) {
                        open_mask = 0;
                    }
                    if (open_mask == 0) break;
                    memmove(srv_acc, srv_acc + total, srv_acc_len - total);
                    srv_acc_len -= total;
                }
            }
        }
    }
    close(srv);
    close(cli);
    return NULL;
}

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
    /* Idempotent identical resend succeeds without error. */
    if (salus_rt_dimse_c_store("127.0.0.1", store_port, "PAR_SCU", "STR_SCP", ds, 3000) != SALUS_PACS_OK) return 45;
    if (salus_rt_dimse_scp_received_count(store_srv) != 2) return 46;
    /* Conflicting content with the same SOP Instance UID must fail with DIMSE 0xC001 and preserve the existing object. */
    int32_t ds_conflict = salus_rt_dicom_new();
    if (ds_conflict <= 0) return 47;
    if (salus_rt_dicom_set_tag(ds_conflict, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 48;
    if (salus_rt_dicom_set_tag(ds_conflict, "00080018", "UI", "1.2.840.999.1.526") != SALUS_PACS_OK) return 49;
    if (salus_rt_dicom_set_tag(ds_conflict, "00100010", "PN", "Conflict^Overwrite") != SALUS_PACS_OK) return 50;
    uint16_t proxy_port = 0;
    int proxy_fd = open_loopback_proxy_listener(&proxy_port);
    if (proxy_fd < 0) return 55;
    StatusProxyArg px = {store_port, proxy_fd, 0, 0, NULL, NULL, 0, NULL, NULL, 0};
    pthread_t px_th;
    if (pthread_create(&px_th, NULL, status_proxy_thread, &px) != 0) return 56;
    if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)proxy_port, "PAR_SCU", "STR_SCP", ds_conflict, 3000) == SALUS_PACS_OK) return 51;
    pthread_join(px_th, NULL);
    close(proxy_fd);
    if (!px.found_status || px.observed_status != 0xC001u) return 57;
    if (salus_rt_dimse_scp_received_count(store_srv) != 2) return 52;
    (void)salus_rt_dicom_free(ds_conflict);
    char stored_dcm[1024];
    snprintf(stored_dcm, sizeof(stored_dcm), "%s/1.2.840.999.1.526.dcm", store_dir);
    int32_t ds_readback = salus_rt_dicom_read_part10(stored_dcm);
    if (ds_readback <= 0) return 53;
    const char* kept_name = salus_rt_dicom_get_tag(ds_readback, "00100010");
    if (!kept_name || strcmp(kept_name, "Kim^Bind") != 0) return 54;
    (void)salus_rt_dicom_free(ds_readback);
    /* Non-regular symlink at archive target must fail with 0xA700 (not 0xC001) and preserve target file. */
    char sym_target[1024], sym_link[1024];
    snprintf(sym_target, sizeof(sym_target), "%s/sentinel.txt", store_dir);
    snprintf(sym_link, sizeof(sym_link), "%s/1.2.840.999.1.527.dcm", store_dir);
    FILE* sf = fopen(sym_target, "wb");
    if (!sf) return 58;
    fwrite("SENTINEL", 1, 8, sf);
    fclose(sf);
    if (symlink(sym_target, sym_link) != 0) return 59;
    int32_t ds_sym = salus_rt_dicom_new();
    if (ds_sym <= 0) return 60;
    if (salus_rt_dicom_set_tag(ds_sym, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 61;
    if (salus_rt_dicom_set_tag(ds_sym, "00080018", "UI", "1.2.840.999.1.527") != SALUS_PACS_OK) return 62;
    if (salus_rt_dicom_set_tag(ds_sym, "00100010", "PN", "Sym^Target") != SALUS_PACS_OK) return 63;
    uint16_t proxy_port2 = 0;
    int proxy_fd2 = open_loopback_proxy_listener(&proxy_port2);
    if (proxy_fd2 < 0) return 64;
    StatusProxyArg px2 = {store_port, proxy_fd2, 0, 0, NULL, NULL, 0, NULL, NULL, 0};
    pthread_t px_th2;
    if (pthread_create(&px_th2, NULL, status_proxy_thread, &px2) != 0) return 65;
    if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)proxy_port2, "PAR_SCU", "STR_SCP", ds_sym, 3000) == SALUS_PACS_OK) return 66;
    pthread_join(px_th2, NULL);
    close(proxy_fd2);
    (void)salus_rt_dicom_free(ds_sym);
    if (!px2.found_status || px2.observed_status != 0xA700u) return 67;
    if (salus_rt_dimse_scp_received_count(store_srv) != 2) return 68;
    FILE* sf_chk = fopen(sym_target, "rb");
    if (!sf_chk) return 69;
    char sbuf[16];
    size_t sr = fread(sbuf, 1, sizeof(sbuf), sf_chk);
    fclose(sf_chk);
    if (sr != 8 || memcmp(sbuf, "SENTINEL", 8) != 0) return 70;

    /* Dataset (0008,0018) SOP Instance UID != command Affected SOP Instance UID -> 0xA900, neither file written. */
    int32_t ds_mis_inst = salus_rt_dicom_new();
    if (ds_mis_inst <= 0) return 71;
    if (salus_rt_dicom_set_tag(ds_mis_inst, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 72;
    if (salus_rt_dicom_set_tag(ds_mis_inst, "00080018", "UI", "1.2.840.999.1.528") != SALUS_PACS_OK) return 73;
    if (salus_rt_dicom_set_tag(ds_mis_inst, "00100010", "PN", "Mis^Inst") != SALUS_PACS_OK) return 74;
    uint16_t proxy_port3 = 0;
    int proxy_fd3 = open_loopback_proxy_listener(&proxy_port3);
    if (proxy_fd3 < 0) return 75;
    StatusProxyArg px3 = {store_port, proxy_fd3, 0, 0, "1.2.840.999.1.528", "1.2.840.999.1.999", 17, NULL, NULL, 0};
    pthread_t px_th3;
    if (pthread_create(&px_th3, NULL, status_proxy_thread, &px3) != 0) return 76;
    if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)proxy_port3, "PAR_SCU", "STR_SCP", ds_mis_inst, 3000) == SALUS_PACS_OK) return 77;
    pthread_join(px_th3, NULL);
    close(proxy_fd3);
    (void)salus_rt_dicom_free(ds_mis_inst);
    if (!px3.found_status || px3.observed_status != 0xA900u) return 78;
    if (salus_rt_dimse_scp_received_count(store_srv) != 2) return 79;
    char mis_a[1024], mis_b[1024];
    snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.528.dcm", store_dir);
    snprintf(mis_b, sizeof(mis_b), "%s/1.2.840.999.1.999.dcm", store_dir);
    { FILE* f = fopen(mis_a, "rb"); if (f) { fclose(f); return 80; } }
    { FILE* f = fopen(mis_b, "rb"); if (f) { fclose(f); return 81; } }

    /* Dataset (0008,0016) SOP Class UID != command Affected SOP Class UID -> 0xA900, not written. */
    int32_t ds_mis_cls = salus_rt_dicom_new();
    if (ds_mis_cls <= 0) return 82;
    if (salus_rt_dicom_set_tag(ds_mis_cls, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 83;
    if (salus_rt_dicom_set_tag(ds_mis_cls, "00080018", "UI", "1.2.840.999.1.530") != SALUS_PACS_OK) return 84;
    if (salus_rt_dicom_set_tag(ds_mis_cls, "00100010", "PN", "Mis^Cls") != SALUS_PACS_OK) return 85;
    uint16_t proxy_port4 = 0;
    int proxy_fd4 = open_loopback_proxy_listener(&proxy_port4);
    if (proxy_fd4 < 0) return 86;
    StatusProxyArg px4 = {store_port, proxy_fd4, 0, 0, "1.2.840.10008.5.1.4.1.1.2", "1.2.840.10008.5.1.4.1.1.4", 25, NULL, NULL, 0};
    pthread_t px_th4;
    if (pthread_create(&px_th4, NULL, status_proxy_thread, &px4) != 0) return 87;
    if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)proxy_port4, "PAR_SCU", "STR_SCP", ds_mis_cls, 3000) == SALUS_PACS_OK) return 88;
    pthread_join(px_th4, NULL);
    close(proxy_fd4);
    (void)salus_rt_dicom_free(ds_mis_cls);
    if (!px4.found_status || px4.observed_status != 0xA900u) return 89;
    if (salus_rt_dimse_scp_received_count(store_srv) != 2) return 90;
    snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.530.dcm", store_dir);
    { FILE* f = fopen(mis_a, "rb"); if (f) { fclose(f); return 91; } }

    /* Embedded NUL in dataset SOP Instance UID ("1.2.840.999.1\0BAD") vs command ("1.2.840.999.1") -> 0xA900, not written. */
    int32_t ds_nul_uid = salus_rt_dicom_new();
    if (ds_nul_uid <= 0) return 92;
    if (salus_rt_dicom_set_tag(ds_nul_uid, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 93;
    if (salus_rt_dicom_set_tag(ds_nul_uid, "00080018", "UI", "1.2.840.999.1.532") != SALUS_PACS_OK) return 94;
    if (salus_rt_dicom_set_tag(ds_nul_uid, "00100010", "PN", "Nul^Uid") != SALUS_PACS_OK) return 95;
    uint16_t proxy_port5 = 0;
    int proxy_fd5 = open_loopback_proxy_listener(&proxy_port5);
    if (proxy_fd5 < 0) return 96;
    StatusProxyArg px5 = {
        store_port, proxy_fd5, 0, 0,
        "1.2.840.999.1.532", "1.2.840.999.1\0BAD", 17,
        "1.2.840.999.1.532", "1.2.840.999.1\0\0\0\0", 17
    };
    pthread_t px_th5;
    if (pthread_create(&px_th5, NULL, status_proxy_thread, &px5) != 0) return 97;
    if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)proxy_port5, "PAR_SCU", "STR_SCP", ds_nul_uid, 3000) == SALUS_PACS_OK) return 98;
    pthread_join(px_th5, NULL);
    close(proxy_fd5);
    (void)salus_rt_dicom_free(ds_nul_uid);
    if (!px5.found_status || px5.observed_status != 0xA900u) return 99;
    if (salus_rt_dimse_scp_received_count(store_srv) != 2) return 100;
    snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.dcm", store_dir);
    snprintf(mis_b, sizeof(mis_b), "%s/1.2.840.999.1.532.dcm", store_dir);
    { FILE* f = fopen(mis_a, "rb"); if (f) { fclose(f); return 101; } }
    { FILE* f = fopen(mis_b, "rb"); if (f) { fclose(f); return 102; } }

    /* Non-UI VR (Explicit-VR 'UN') on (0008,0018) SOP Instance UID -> 0xA900, neither file written. */
    int32_t ds_un_uid = salus_rt_dicom_new();
    if (ds_un_uid <= 0) return 103;
    if (salus_rt_dicom_set_tag(ds_un_uid, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 104;
    if (salus_rt_dicom_set_tag(ds_un_uid, "00080018", "UI", "1.2.840.999.1.534") != SALUS_PACS_OK) return 105;
    if (salus_rt_dicom_set_tag(ds_un_uid, "00100010", "PN", "Un^Vr") != SALUS_PACS_OK) return 106;
    uint16_t proxy_port6 = 0;
    int proxy_fd6 = open_loopback_proxy_listener(&proxy_port6);
    if (proxy_fd6 < 0) return 107;
    const char un_src[27] = "\x08\x00\x18\x00UI\x12\x00" "1.2.840.999.1.534";
    const char un_dst[27] = "\x08\x00\x18\x00UN\x00\x00\x0e\x00\x00\x00" "1.2.840.999.99";
    StatusProxyArg px6 = {
        store_port, proxy_fd6, 0, 0,
        un_src, un_dst, 26,
        NULL, NULL, 0
    };
    pthread_t px_th6;
    if (pthread_create(&px_th6, NULL, status_proxy_thread, &px6) != 0) return 108;
    if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)proxy_port6, "PAR_SCU", "STR_SCP", ds_un_uid, 3000) == SALUS_PACS_OK) return 109;
    pthread_join(px_th6, NULL);
    close(proxy_fd6);
    (void)salus_rt_dicom_free(ds_un_uid);
    if (!px6.found_status || px6.observed_status != 0xA900u) return 110;
    if (salus_rt_dimse_scp_received_count(store_srv) != 2) return 111;
    snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.534.dcm", store_dir);
    snprintf(mis_b, sizeof(mis_b), "%s/1.2.840.999.99.dcm", store_dir);
    { FILE* f = fopen(mis_a, "rb"); if (f) { fclose(f); return 112; } }
    { FILE* f = fopen(mis_b, "rb"); if (f) { fclose(f); return 113; } }

    /* Matching command + dataset SOP Class UID (MR) on CT-negotiated Presentation Context -> 0x0122. */
    int32_t ds_pc_mis = salus_rt_dicom_new();
    if (ds_pc_mis <= 0) return 114;
    if (salus_rt_dicom_set_tag(ds_pc_mis, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 115;
    if (salus_rt_dicom_set_tag(ds_pc_mis, "00080018", "UI", "1.2.840.999.1.536") != SALUS_PACS_OK) return 116;
    if (salus_rt_dicom_set_tag(ds_pc_mis, "00100010", "PN", "Pc^Mis") != SALUS_PACS_OK) return 117;
    uint16_t proxy_port7 = 0;
    int proxy_fd7 = open_loopback_proxy_listener(&proxy_port7);
    if (proxy_fd7 < 0) return 118;
    StatusProxyArg px7 = {
        store_port, proxy_fd7, 0, 0,
        "1.2.840.10008.5.1.4.1.1.2", "1.2.840.10008.5.1.4.1.1.4", 26,
        "1.2.840.10008.5.1.4.1.1.2", "1.2.840.10008.5.1.4.1.1.4", 26
    };
    pthread_t px_th7;
    if (pthread_create(&px_th7, NULL, status_proxy_thread, &px7) != 0) return 119;
    if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)proxy_port7, "PAR_SCU", "STR_SCP", ds_pc_mis, 3000) == SALUS_PACS_OK) return 120;
    pthread_join(px_th7, NULL);
    close(proxy_fd7);
    (void)salus_rt_dicom_free(ds_pc_mis);
    if (!px7.found_status || px7.observed_status != 0x0122u) return 121;
    if (salus_rt_dimse_scp_received_count(store_srv) != 2) return 122;
    snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.536.dcm", store_dir);
    { FILE* f = fopen(mis_a, "rb"); if (f) { fclose(f); return 123; } }

    /* Duplicate top-level (0008,0018) SOP Instance UID element (mismatch then match) -> 0xA900. */
    int32_t ds_dup_uid = salus_rt_dicom_new();
    if (ds_dup_uid <= 0) return 124;
    if (salus_rt_dicom_set_tag(ds_dup_uid, "00080014", "UI", "1.2.840.999.1.999") != SALUS_PACS_OK) return 125;
    if (salus_rt_dicom_set_tag(ds_dup_uid, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 126;
    if (salus_rt_dicom_set_tag(ds_dup_uid, "00080018", "UI", "1.2.840.999.1.538") != SALUS_PACS_OK) return 127;
    if (salus_rt_dicom_set_tag(ds_dup_uid, "00100010", "PN", "Dup^Uid") != SALUS_PACS_OK) return 128;
    uint16_t proxy_port8 = 0;
    int proxy_fd8 = open_loopback_proxy_listener(&proxy_port8);
    if (proxy_fd8 < 0) return 129;
    StatusProxyArg px8 = {
        store_port, proxy_fd8, 0, 0,
        "\x08\x00\x14\x00UI", "\x08\x00\x18\x00UI", 6,
        NULL, NULL, 0
    };
    pthread_t px_th8;
    if (pthread_create(&px_th8, NULL, status_proxy_thread, &px8) != 0) return 130;
    if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)proxy_port8, "PAR_SCU", "STR_SCP", ds_dup_uid, 3000) == SALUS_PACS_OK) return 131;
    pthread_join(px_th8, NULL);
    close(proxy_fd8);
    (void)salus_rt_dicom_free(ds_dup_uid);
    if (!px8.found_status || px8.observed_status != 0xA900u) return 132;
    if (salus_rt_dimse_scp_received_count(store_srv) != 2) return 133;
    snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.538.dcm", store_dir);
    snprintf(mis_b, sizeof(mis_b), "%s/1.2.840.999.1.999.dcm", store_dir);
    { FILE* f = fopen(mis_a, "rb"); if (f) { fclose(f); return 134; } }
    { FILE* f = fopen(mis_b, "rb"); if (f) { fclose(f); return 135; } }

    /* Explicit-VR stray top-level (FFFE,E0DD) delimiter before trailing tag -> 0xC000, not written. */
    int32_t ds_exp_delim = salus_rt_dicom_new();
    if (ds_exp_delim <= 0) return 136;
    if (salus_rt_dicom_set_tag(ds_exp_delim, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 137;
    if (salus_rt_dicom_set_tag(ds_exp_delim, "00080018", "UI", "1.2.840.999.1.540") != SALUS_PACS_OK) return 138;
    if (salus_rt_dicom_set_tag(ds_exp_delim, "00100010", "PN", "") != SALUS_PACS_OK) return 139;
    if (salus_rt_dicom_set_tag(ds_exp_delim, "00100020", "LO", "TRAILING") != SALUS_PACS_OK) return 140;
    uint16_t proxy_port9 = 0;
    int proxy_fd9 = open_loopback_proxy_listener(&proxy_port9);
    if (proxy_fd9 < 0) return 141;
    StatusProxyArg px9 = {
        store_port, proxy_fd9, 0, 0,
        "\x10\x00\x10\x00PN\x00\x00", "\xfe\xff\xdd\xe0\x00\x00\x00\x00", 8,
        NULL, NULL, 0,
        NULL, NULL, 0
    };
    pthread_t px_th9;
    if (pthread_create(&px_th9, NULL, status_proxy_thread, &px9) != 0) return 142;
    if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)proxy_port9, "PAR_SCU", "STR_SCP", ds_exp_delim, 3000) == SALUS_PACS_OK) return 143;
    pthread_join(px_th9, NULL);
    close(proxy_fd9);
    (void)salus_rt_dicom_free(ds_exp_delim);
    if (!px9.found_status || px9.observed_status != 0xC000u) return 144;
    if (salus_rt_dimse_scp_received_count(store_srv) != 2) return 145;
    snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.540.dcm", store_dir);
    { FILE* f = fopen(mis_a, "rb"); if (f) { fclose(f); return 146; } }

    /* Implicit-VR stray top-level (FFFE,E0DD) delimiter before trailing tag -> 0xC000, not written. */
    int32_t ds_imp_delim = salus_rt_dicom_new();
    if (ds_imp_delim <= 0) return 147;
    if (salus_rt_dicom_set_tag(ds_imp_delim, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 148;
    if (salus_rt_dicom_set_tag(ds_imp_delim, "00080018", "UI", "1.2.840.999.1.542") != SALUS_PACS_OK) return 149;
    if (salus_rt_dicom_set_tag(ds_imp_delim, "00100010", "PN", "") != SALUS_PACS_OK) return 150;
    if (salus_rt_dicom_set_tag(ds_imp_delim, "00100020", "LO", "TRAILING") != SALUS_PACS_OK) return 151;
    uint16_t proxy_port10 = 0;
    int proxy_fd10 = open_loopback_proxy_listener(&proxy_port10);
    if (proxy_fd10 < 0) return 152;
    StatusProxyArg px10 = {
        store_port, proxy_fd10, 0, 0,
        "\x10\x00\x10\x00\x00\x00\x00\x00", "\xfe\xff\xdd\xe0\x00\x00\x00\x00", 8,
        NULL, NULL, 0,
        "1.2.840.10008.1.2.1", "1.2.840.10008.1.2.9", 19
    };
    pthread_t px_th10;
    if (pthread_create(&px_th10, NULL, status_proxy_thread, &px10) != 0) return 153;
    if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)proxy_port10, "PAR_SCU", "STR_SCP", ds_imp_delim, 3000) == SALUS_PACS_OK) return 154;
    pthread_join(px_th10, NULL);
    close(proxy_fd10);
    (void)salus_rt_dicom_free(ds_imp_delim);
    if (!px10.found_status || px10.observed_status != 0xC000u) return 155;
    if (salus_rt_dimse_scp_received_count(store_srv) != 2) return 156;
    snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.542.dcm", store_dir);
    { FILE* f = fopen(mis_a, "rb"); if (f) { fclose(f); return 157; } }

    /* Presentation Context ID 0 in A-ASSOCIATE-RQ rejected during negotiation. */
    int32_t ds_pc0 = salus_rt_dicom_new();
    if (ds_pc0 <= 0) return 158;
    if (salus_rt_dicom_set_tag(ds_pc0, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 159;
    if (salus_rt_dicom_set_tag(ds_pc0, "00080018", "UI", "1.2.840.999.1.544") != SALUS_PACS_OK) return 160;
    if (salus_rt_dicom_set_tag(ds_pc0, "00100010", "PN", "PcZero^Test") != SALUS_PACS_OK) return 161;
    uint16_t proxy_port11 = 0;
    int proxy_fd11 = open_loopback_proxy_listener(&proxy_port11);
    if (proxy_fd11 < 0) return 162;
    StatusProxyArg px11 = {
        store_port, proxy_fd11, 0, 0,
        NULL, NULL, 0,
        NULL, NULL, 0,
        "\x01\x00\x00\x00\x30\x00", "\x00\x00\x00\x00\x30\x00", 6
    };
    pthread_t px_th11;
    if (pthread_create(&px_th11, NULL, status_proxy_thread, &px11) != 0) return 163;
    if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)proxy_port11, "PAR_SCU", "STR_SCP", ds_pc0, 3000) == SALUS_PACS_OK) return 164;
    pthread_join(px_th11, NULL);
    close(proxy_fd11);
    (void)salus_rt_dicom_free(ds_pc0);
    if (px11.observed_srv_pdu_type != 0x03u || px11.observed_srv_pdu_payload_len != 4u ||
        memcmp(px11.observed_srv_pdu_payload, "\x00\x01\x01\x01", 4u) != 0) return 167;
    if (salus_rt_dimse_scp_received_count(store_srv) != 2) return 165;
    snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.544.dcm", store_dir);
    { FILE* f = fopen(mis_a, "rb"); if (f) { fclose(f); return 166; } }

    /* Rejected PC ID 1 reused in a later accepted PC proposal -> A-ASSOCIATE-RJ (0x03). */
    int32_t ds_pc_reuse = salus_rt_dicom_new();
    if (ds_pc_reuse <= 0) return 168;
    if (salus_rt_dicom_set_tag(ds_pc_reuse, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 169;
    if (salus_rt_dicom_set_tag(ds_pc_reuse, "00080018", "UI", "1.2.840.999.1.545") != SALUS_PACS_OK) return 170;
    if (salus_rt_dicom_set_tag(ds_pc_reuse, "00100010", "PN", "PcReuse^Test") != SALUS_PACS_OK) return 171;
    uint16_t proxy_port12 = 0;
    int proxy_fd12 = open_loopback_proxy_listener(&proxy_port12);
    if (proxy_fd12 < 0) return 172;
    StatusProxyArg px12 = {0};
    px12.upstream_port = store_port; px12.listen_fd = proxy_fd12; px12.dup_pc_assoc_rejected = 1;
    pthread_t px_th12;
    if (pthread_create(&px_th12, NULL, status_proxy_thread, &px12) != 0) return 173;
    if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)proxy_port12, "PAR_SCU", "STR_SCP", ds_pc_reuse, 3000) == SALUS_PACS_OK) return 174;
    pthread_join(px_th12, NULL);
    close(proxy_fd12);
    (void)salus_rt_dicom_free(ds_pc_reuse);
    if (px12.observed_srv_pdu_type != 0x03u || px12.observed_srv_pdu_payload_len != 4u ||
        memcmp(px12.observed_srv_pdu_payload, "\x00\x01\x01\x01", 4u) != 0) return 175;
    if (salus_rt_dimse_scp_received_count(store_srv) != 2) return 176;
    snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.545.dcm", store_dir);
    { FILE* f = fopen(mis_a, "rb"); if (f) { fclose(f); return 177; } }

    /* Fragmented message with command context_id=0 and dataset context_id=1 -> A-ABORT (0x07). */
    int32_t ds_frag0 = salus_rt_dicom_new();
    if (ds_frag0 <= 0) return 178;
    if (salus_rt_dicom_set_tag(ds_frag0, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 179;
    if (salus_rt_dicom_set_tag(ds_frag0, "00080018", "UI", "1.2.840.999.1.546") != SALUS_PACS_OK) return 180;
    if (salus_rt_dicom_set_tag(ds_frag0, "00100010", "PN", "FragZero^Test") != SALUS_PACS_OK) return 181;
    uint16_t proxy_port13 = 0;
    int proxy_fd13 = open_loopback_proxy_listener(&proxy_port13);
    if (proxy_fd13 < 0) return 182;
    StatusProxyArg px13 = {0};
    px13.upstream_port = store_port; px13.listen_fd = proxy_fd13; px13.force_cmd_pc_zero = 1;
    pthread_t px_th13;
    if (pthread_create(&px_th13, NULL, status_proxy_thread, &px13) != 0) return 183;
    if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)proxy_port13, "PAR_SCU", "STR_SCP", ds_frag0, 3000) == SALUS_PACS_OK) return 184;
    pthread_join(px_th13, NULL);
    close(proxy_fd13);
    (void)salus_rt_dicom_free(ds_frag0);
    if (px13.observed_srv_pdu_type != 0x07u || px13.observed_srv_pdu_payload_len != 4u ||
        memcmp(px13.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 185;
    if (salus_rt_dimse_scp_received_count(store_srv) != 2) return 186;
    snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.546.dcm", store_dir);
    { FILE* f = fopen(mis_a, "rb"); if (f) { fclose(f); return 187; } }

    /* Command-level stray (FFFE,E0DD) delimiter in C-STORE-RQ -> 0xC000, not written. */
    int32_t ds_cmd_delim = salus_rt_dicom_new();
    if (ds_cmd_delim <= 0) return 188;
    if (salus_rt_dicom_set_tag(ds_cmd_delim, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 189;
    if (salus_rt_dicom_set_tag(ds_cmd_delim, "00080018", "UI", "1.2.840.999.1.547") != SALUS_PACS_OK) return 190;
    if (salus_rt_dicom_set_tag(ds_cmd_delim, "00100010", "PN", "CmdDelim^Test") != SALUS_PACS_OK) return 191;
    uint16_t proxy_port14 = 0;
    int proxy_fd14 = open_loopback_proxy_listener(&proxy_port14);
    if (proxy_fd14 < 0) return 192;
    StatusProxyArg px14 = {0};
    px14.upstream_port = store_port; px14.listen_fd = proxy_fd14;
    px14.append_cmd_bytes = "\xfe\xff\xdd\xe0\x00\x00\x00\x00"; px14.append_cmd_len = 8u;
    pthread_t px_th14;
    if (pthread_create(&px_th14, NULL, status_proxy_thread, &px14) != 0) return 193;
    if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)proxy_port14, "PAR_SCU", "STR_SCP", ds_cmd_delim, 3000) == SALUS_PACS_OK) return 194;
    pthread_join(px_th14, NULL);
    close(proxy_fd14);
    (void)salus_rt_dicom_free(ds_cmd_delim);
    if (!px14.found_status || px14.observed_status != 0xC000u) return 195;
    if (salus_rt_dimse_scp_received_count(store_srv) != 2) return 196;
    snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.547.dcm", store_dir);
    { FILE* f = fopen(mis_a, "rb"); if (f) { fclose(f); return 197; } }

    /* Command-level stray (FFFE,E0DD) delimiter in C-ECHO-RQ -> 0xC000. */
    uint16_t proxy_port15 = 0;
    int proxy_fd15 = open_loopback_proxy_listener(&proxy_port15);
    if (proxy_fd15 < 0) return 198;
    StatusProxyArg px15 = {0};
    px15.upstream_port = store_port; px15.listen_fd = proxy_fd15;
    px15.append_cmd_bytes = "\xfe\xff\xdd\xe0\x00\x00\x00\x00"; px15.append_cmd_len = 8u;
    pthread_t px_th15;
    if (pthread_create(&px_th15, NULL, status_proxy_thread, &px15) != 0) return 199;
    if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)proxy_port15, "PAR_SCU", "STR_SCP", 3000) == SALUS_PACS_OK) return 200;
    pthread_join(px_th15, NULL);
    close(proxy_fd15);
    if (!px15.found_status || px15.observed_status != 0xC000u) return 201;

    /* Command-level duplicate (0000,0002) with mismatched MR UID in C-STORE-RQ -> 0xC000 (precedence over 0x0122). */
    int32_t ds_cmd_dup = salus_rt_dicom_new();
    if (ds_cmd_dup <= 0) return 202;
    if (salus_rt_dicom_set_tag(ds_cmd_dup, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 203;
    if (salus_rt_dicom_set_tag(ds_cmd_dup, "00080018", "UI", "1.2.840.999.1.548") != SALUS_PACS_OK) return 204;
    if (salus_rt_dicom_set_tag(ds_cmd_dup, "00100010", "PN", "CmdDup^Test") != SALUS_PACS_OK) return 205;
    const char dup_mr_cmd[34] = "\x00\x00\x02\x00\x1a\x00\x00\x00" "1.2.840.10008.5.1.4.1.1.4";
    uint16_t proxy_port16 = 0;
    int proxy_fd16 = open_loopback_proxy_listener(&proxy_port16);
    if (proxy_fd16 < 0) return 206;
    StatusProxyArg px16 = {0};
    px16.upstream_port = store_port; px16.listen_fd = proxy_fd16;
    px16.append_cmd_bytes = dup_mr_cmd; px16.append_cmd_len = 34u;
    pthread_t px_th16;
    if (pthread_create(&px_th16, NULL, status_proxy_thread, &px16) != 0) return 207;
    if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)proxy_port16, "PAR_SCU", "STR_SCP", ds_cmd_dup, 3000) == SALUS_PACS_OK) return 208;
    pthread_join(px_th16, NULL);
    close(proxy_fd16);
    (void)salus_rt_dicom_free(ds_cmd_dup);
    if (!px16.found_status || px16.observed_status != 0xC000u) return 209;
    if (salus_rt_dimse_scp_received_count(store_srv) != 2) return 210;
    snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.548.dcm", store_dir);
    { FILE* f = fopen(mis_a, "rb"); if (f) { fclose(f); return 211; } }

    /* Command-level duplicate (0000,0002) in C-ECHO-RQ -> 0xC000. */
    const char dup_echo_cmd[26] = "\x00\x00\x02\x00\x12\x00\x00\x00" "1.2.840.10008.1.1";
    uint16_t proxy_port17 = 0;
    int proxy_fd17 = open_loopback_proxy_listener(&proxy_port17);
    if (proxy_fd17 < 0) return 212;
    StatusProxyArg px17 = {0};
    px17.upstream_port = store_port; px17.listen_fd = proxy_fd17;
    px17.append_cmd_bytes = dup_echo_cmd; px17.append_cmd_len = 26u;
    pthread_t px_th17;
    if (pthread_create(&px_th17, NULL, status_proxy_thread, &px17) != 0) return 213;
    if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)proxy_port17, "PAR_SCU", "STR_SCP", 3000) == SALUS_PACS_OK) return 214;
    pthread_join(px_th17, NULL);
    close(proxy_fd17);
    if (!px17.found_status || px17.observed_status != 0xC000u) return 215;

    /* Empty C-STORE dataset (0-byte final dataset PDV) -> 0xC000, not written. */
    int32_t ds_empty_raw = salus_rt_dicom_new();
    if (ds_empty_raw <= 0) return 216;
    if (salus_rt_dicom_set_tag(ds_empty_raw, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) return 217;
    if (salus_rt_dicom_set_tag(ds_empty_raw, "00080018", "UI", "1.2.840.999.1.549") != SALUS_PACS_OK) return 218;
    if (salus_rt_dicom_set_tag(ds_empty_raw, "00100010", "PN", "EmptyRaw^Test") != SALUS_PACS_OK) return 219;
    uint16_t proxy_port18 = 0;
    int proxy_fd18 = open_loopback_proxy_listener(&proxy_port18);
    if (proxy_fd18 < 0) return 220;
    StatusProxyArg px18 = {0};
    px18.upstream_port = store_port; px18.listen_fd = proxy_fd18; px18.strip_ds_payload = 1;
    pthread_t px_th18;
    if (pthread_create(&px_th18, NULL, status_proxy_thread, &px18) != 0) return 221;
    if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)proxy_port18, "PAR_SCU", "STR_SCP", ds_empty_raw, 3000) == SALUS_PACS_OK) return 222;
    pthread_join(px_th18, NULL);
    close(proxy_fd18);
    (void)salus_rt_dicom_free(ds_empty_raw);
    if (!px18.found_status || px18.observed_status != 0xC000u) return 223;
    if (salus_rt_dimse_scp_received_count(store_srv) != 2) return 224;
    snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.1.549.dcm", store_dir);
    { FILE* f = fopen(mis_a, "rb"); if (f) { fclose(f); return 225; } }

    /* SCU malformed response rejection for both C-ECHO and C-STORE (dup SOP, wrong MessageID, wrong PC, unexpected DS, 4B status, 4B mid). */
    const char mid1_bytes[10] = "\x00\x00\x20\x01\x02\x00\x00\x00\x01\x00";
    const char mid2_bytes[10] = "\x00\x00\x20\x01\x02\x00\x00\x00\x02\x00";
    const char dup_ct_cmd[34] = "\x00\x00\x02\x00\x1a\x00\x00\x00" "1.2.840.10008.5.1.4.1.1.2";
    for (int mode = 0; mode < 6; ++mode) {
        uint16_t ep = 0;
        int efd = open_loopback_proxy_listener(&ep);
        if (efd < 0) { fprintf(stderr, "scu mode=%d echo listen\n", mode); return 230 + mode; }
        StatusProxyArg epx = {0};
        epx.upstream_port = store_port; epx.listen_fd = efd;
        if (mode == 0) { epx.rsp_append_cmd_bytes = dup_echo_cmd; epx.rsp_append_cmd_len = 26u; }
        else if (mode == 1) { epx.rsp_rewrite_cmd_from = mid1_bytes; epx.rsp_rewrite_cmd_to = mid2_bytes; epx.rsp_rewrite_cmd_len = 10u; }
        else if (mode == 2) { epx.rsp_override_pc = 3u; }
        else if (mode == 3) { epx.rsp_append_dummy_ds = 1; }
        else if (mode == 4) { epx.rsp_widen_status_4b = 1; }
        else { epx.rsp_widen_mid_4b = 1; }
        pthread_t eth;
        if (pthread_create(&eth, NULL, status_proxy_thread, &epx) != 0) {
            fprintf(stderr, "scu mode=%d echo pthread\n", mode);
            return 230 + mode;
        }
        if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)ep, "PAR_SCU", "STR_SCP", 3000) == SALUS_PACS_OK) {
            fprintf(stderr, "scu mode=%d echo unexpected ok\n", mode);
            return 230 + mode;
        }
        pthread_join(eth, NULL);
        close(efd);
        if (!epx.found_status || epx.observed_status != 0x0000u) {
            fprintf(stderr, "scu mode=%d echo status mismatch\n", mode);
            return 230 + mode;
        }
        if (mode == 2 && (!epx.observed_cli_abort || epx.observed_cli_abort_payload_len != 4u ||
                          memcmp(epx.observed_cli_abort_payload, "\x00\x00\x02\x02", 4u) != 0)) {
            fprintf(stderr, "scu mode=2 echo missing cli abort\n");
            return 232;
        }

        int32_t ds_rsp = salus_rt_dicom_new();
        if (ds_rsp <= 0) { fprintf(stderr, "scu mode=%d ds new\n", mode); return 230 + mode; }
        char sop_i[64];
        snprintf(sop_i, sizeof(sop_i), "1.2.840.999.1.56%d", mode);
        if (salus_rt_dicom_set_tag(ds_rsp, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
            salus_rt_dicom_set_tag(ds_rsp, "00080018", "UI", sop_i) != SALUS_PACS_OK ||
            salus_rt_dicom_set_tag(ds_rsp, "00100010", "PN", "ScuRsp^Test") != SALUS_PACS_OK) {
            fprintf(stderr, "scu mode=%d ds tags\n", mode);
            return 230 + mode;
        }
        uint16_t sp = 0;
        int sfd = open_loopback_proxy_listener(&sp);
        if (sfd < 0) { fprintf(stderr, "scu mode=%d store listen\n", mode); return 230 + mode; }
        StatusProxyArg spx = {0};
        spx.upstream_port = store_port; spx.listen_fd = sfd;
        if (mode == 0) { spx.rsp_append_cmd_bytes = dup_ct_cmd; spx.rsp_append_cmd_len = 34u; }
        else if (mode == 1) { spx.rsp_rewrite_cmd_from = mid1_bytes; spx.rsp_rewrite_cmd_to = mid2_bytes; spx.rsp_rewrite_cmd_len = 10u; }
        else if (mode == 2) { spx.rsp_override_pc = 3u; }
        else if (mode == 3) { spx.rsp_append_dummy_ds = 1; }
        else if (mode == 4) { spx.rsp_widen_status_4b = 1; }
        else { spx.rsp_widen_mid_4b = 1; }
        pthread_t sth;
        if (pthread_create(&sth, NULL, status_proxy_thread, &spx) != 0) {
            fprintf(stderr, "scu mode=%d store pthread\n", mode);
            return 230 + mode;
        }
        if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)sp, "PAR_SCU", "STR_SCP", ds_rsp, 3000) == SALUS_PACS_OK) {
            fprintf(stderr, "scu mode=%d store unexpected ok\n", mode);
            return 230 + mode;
        }
        pthread_join(sth, NULL);
        close(sfd);
        (void)salus_rt_dicom_free(ds_rsp);
        if (!spx.found_status || spx.observed_status != 0x0000u) {
            fprintf(stderr, "scu mode=%d store status mismatch\n", mode);
            return 230 + mode;
        }
        if (mode == 2 && (!spx.observed_cli_abort || spx.observed_cli_abort_payload_len != 4u ||
                          memcmp(spx.observed_cli_abort_payload, "\x00\x00\x02\x02", 4u) != 0)) {
            fprintf(stderr, "scu mode=2 store missing cli abort\n");
            return 232;
        }
    }

    /* Duplicate PC-1 item (1) and unsolicited PC-3 item (2=accepted, 3=rejected) in A-ASSOCIATE-AC -> SCU rejects association. */
    for (int ac_pc_mode = 1; ac_pc_mode <= 3; ++ac_pc_mode) {
        uint16_t p19 = 0;
        int fd19 = open_loopback_proxy_listener(&p19);
        if (fd19 < 0) return 236;
        StatusProxyArg px19 = {0};
        px19.upstream_port = store_port; px19.listen_fd = fd19; px19.ac_dup_pc1_rejected = ac_pc_mode;
        pthread_t th19;
        if (pthread_create(&th19, NULL, status_proxy_thread, &px19) != 0) return 237;
        if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)p19, "PAR_SCU", "STR_SCP", 3000) == SALUS_PACS_OK) return 238;
        pthread_join(th19, NULL);
        close(fd19);
        if (px19.observed_srv_pdu_type != 0x02u || px19.found_status) return 239;
    }

    /* Non-group-0000 element (0010,0010) single and repeated in SCP requests (-> 0xC000) and SCU responses (reject). */
    const char non_cmd_pat[16] = "\x10\x00\x10\x00\x08\x00\x00\x00" "Bad^Cmd ";
    char non_cmd_dup[32];
    memcpy(non_cmd_dup, non_cmd_pat, 16u);
    memcpy(non_cmd_dup + 16u, non_cmd_pat, 16u);
    for (int nc_mode = 0; nc_mode < 2; ++nc_mode) {
        const char* nc_bytes = (nc_mode == 0) ? non_cmd_pat : non_cmd_dup;
        size_t nc_len = (nc_mode == 0) ? 16u : 32u;

        uint16_t ep_nc = 0;
        int fd_ep_nc = open_loopback_proxy_listener(&ep_nc);
        if (fd_ep_nc < 0) return 254;
        StatusProxyArg px_ep_nc = {0};
        px_ep_nc.upstream_port = store_port; px_ep_nc.listen_fd = fd_ep_nc;
        px_ep_nc.append_cmd_bytes = nc_bytes; px_ep_nc.append_cmd_len = nc_len;
        pthread_t th_ep_nc;
        if (pthread_create(&th_ep_nc, NULL, status_proxy_thread, &px_ep_nc) != 0) return 254;
        if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)ep_nc, "PAR_SCU", "STR_SCP", 3000) == SALUS_PACS_OK) return 254;
        pthread_join(th_ep_nc, NULL);
        close(fd_ep_nc);
        if (!px_ep_nc.found_status || px_ep_nc.observed_status != 0xC000u) return 254;

        int32_t ds_nc = salus_rt_dicom_new();
        if (ds_nc <= 0) return 255;
        char sop_nc[64];
        snprintf(sop_nc, sizeof(sop_nc), "1.2.840.999.1.58%d", nc_mode);
        if (salus_rt_dicom_set_tag(ds_nc, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
            salus_rt_dicom_set_tag(ds_nc, "00080018", "UI", sop_nc) != SALUS_PACS_OK ||
            salus_rt_dicom_set_tag(ds_nc, "00100010", "PN", "NonCmd^C") != SALUS_PACS_OK) {
            return 255;
        }
        uint16_t sp_nc = 0;
        int fd_sp_nc = open_loopback_proxy_listener(&sp_nc);
        if (fd_sp_nc < 0) return 255;
        StatusProxyArg px_sp_nc = {0};
        px_sp_nc.upstream_port = store_port; px_sp_nc.listen_fd = fd_sp_nc;
        px_sp_nc.append_cmd_bytes = nc_bytes; px_sp_nc.append_cmd_len = nc_len;
        pthread_t th_sp_nc;
        if (pthread_create(&th_sp_nc, NULL, status_proxy_thread, &px_sp_nc) != 0) return 255;
        if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)sp_nc, "PAR_SCU", "STR_SCP", ds_nc, 3000) == SALUS_PACS_OK) return 255;
        pthread_join(th_sp_nc, NULL);
        close(fd_sp_nc);
        (void)salus_rt_dicom_free(ds_nc);
        if (!px_sp_nc.found_status || px_sp_nc.observed_status != 0xC000u) return 255;
        snprintf(mis_a, sizeof(mis_a), "%s/%s.dcm", store_dir, sop_nc);
        { FILE* f = fopen(mis_a, "rb"); if (f) { fclose(f); return 255; } }

        uint16_t er_nc = 0;
        int fd_er_nc = open_loopback_proxy_listener(&er_nc);
        if (fd_er_nc < 0) return 256;
        StatusProxyArg px_er_nc = {0};
        px_er_nc.upstream_port = store_port; px_er_nc.listen_fd = fd_er_nc;
        px_er_nc.rsp_append_cmd_bytes = nc_bytes; px_er_nc.rsp_append_cmd_len = nc_len;
        pthread_t th_er_nc;
        if (pthread_create(&th_er_nc, NULL, status_proxy_thread, &px_er_nc) != 0) return 256;
        if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)er_nc, "PAR_SCU", "STR_SCP", 3000) == SALUS_PACS_OK) return 256;
        pthread_join(th_er_nc, NULL);
        close(fd_er_nc);
        if (!px_er_nc.found_status || px_er_nc.observed_status != 0x0000u) return 256;

        int32_t ds_rnc = salus_rt_dicom_new();
        if (ds_rnc <= 0) return 257;
        char sop_rnc[64];
        snprintf(sop_rnc, sizeof(sop_rnc), "1.2.840.999.1.59%d", nc_mode);
        if (salus_rt_dicom_set_tag(ds_rnc, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
            salus_rt_dicom_set_tag(ds_rnc, "00080018", "UI", sop_rnc) != SALUS_PACS_OK ||
            salus_rt_dicom_set_tag(ds_rnc, "00100010", "PN", "NonCmdRsp^C") != SALUS_PACS_OK) {
            return 257;
        }
        uint16_t sr_nc = 0;
        int fd_sr_nc = open_loopback_proxy_listener(&sr_nc);
        if (fd_sr_nc < 0) return 257;
        StatusProxyArg px_sr_nc = {0};
        px_sr_nc.upstream_port = store_port; px_sr_nc.listen_fd = fd_sr_nc;
        px_sr_nc.rsp_append_cmd_bytes = nc_bytes; px_sr_nc.rsp_append_cmd_len = nc_len;
        pthread_t th_sr_nc;
        if (pthread_create(&th_sr_nc, NULL, status_proxy_thread, &px_sr_nc) != 0) return 257;
        if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)sr_nc, "PAR_SCU", "STR_SCP", ds_rnc, 3000) == SALUS_PACS_OK) return 257;
        pthread_join(th_sr_nc, NULL);
        close(fd_sr_nc);
        (void)salus_rt_dicom_free(ds_rnc);
        if (!px_sr_nc.found_status || px_sr_nc.observed_status != 0x0000u) return 257;
    }

    /* A-RELEASE-RQ during incomplete DIMSE command assembly -> SCP sends A-ABORT (0x07). */
    {
        uint16_t p20 = 0;
        int fd20 = open_loopback_proxy_listener(&p20);
        if (fd20 < 0) return 240;
        StatusProxyArg px20 = {0};
        px20.upstream_port = store_port; px20.listen_fd = fd20; px20.req_release_mid_cmd = 1;
        pthread_t th20;
        if (pthread_create(&th20, NULL, status_proxy_thread, &px20) != 0) return 241;
        if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)p20, "PAR_SCU", "STR_SCP", 3000) == SALUS_PACS_OK) return 242;
        pthread_join(th20, NULL);
        close(fd20);
        if (px20.found_status || px20.observed_srv_pdu_type != 0x07u ||
            px20.observed_srv_pdu_payload_len != 4u ||
            memcmp(px20.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 243;
    }

    /* C-ECHO-RQ declaring a dataset (CommandDataSetType=0x0000 + empty final dataset PDV) -> A-ABORT (0x07). */
    {
        uint16_t p21 = 0;
        int fd21 = open_loopback_proxy_listener(&p21);
        if (fd21 < 0) return 244;
        StatusProxyArg px21 = {0};
        px21.upstream_port = store_port; px21.listen_fd = fd21; px21.req_echo_declare_empty_ds = 1;
        pthread_t th21;
        if (pthread_create(&th21, NULL, status_proxy_thread, &px21) != 0) return 245;
        if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)p21, "PAR_SCU", "STR_SCP", 3000) == SALUS_PACS_OK) return 246;
        pthread_join(th21, NULL);
        close(fd21);
        if (px21.found_status || px21.observed_srv_pdu_type != 0x07u ||
            px21.observed_srv_pdu_payload_len != 4u ||
            memcmp(px21.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 247;
    }

    /* C-ECHO-RQ missing CommandDataSetType (0000,0800) -> SCP sends A-ABORT (0x07). */
    {
        uint16_t p22 = 0;
        int fd22 = open_loopback_proxy_listener(&p22);
        if (fd22 < 0) return 248;
        StatusProxyArg px22 = {0};
        px22.upstream_port = store_port; px22.listen_fd = fd22; px22.req_echo_strip_dst = 1;
        pthread_t th22;
        if (pthread_create(&th22, NULL, status_proxy_thread, &px22) != 0) return 249;
        if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)p22, "PAR_SCU", "STR_SCP", 3000) == SALUS_PACS_OK) return 250;
        pthread_join(th22, NULL);
        close(fd22);
        if (px22.found_status || px22.observed_srv_pdu_type != 0x07u ||
            px22.observed_srv_pdu_payload_len != 4u ||
            memcmp(px22.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 251;
    }

    /* Malformed A-ASSOCIATE-AC TS subitems: 1=dup valid TS, 2=valid+oversized TS, 3=embedded NUL in TS UID, 4=single 65B TS, 5=single 0B TS. */
    for (int ac_mode = 1; ac_mode <= 5; ++ac_mode) {
        uint16_t pm = 0;
        int fdm = open_loopback_proxy_listener(&pm);
        if (fdm < 0) { fprintf(stderr, "ac_mode=%d listen\n", ac_mode); return 252; }
        StatusProxyArg pxm = {0};
        pxm.upstream_port = store_port; pxm.listen_fd = fdm; pxm.ac_ts_mode = ac_mode;
        pthread_t thm;
        if (pthread_create(&thm, NULL, status_proxy_thread, &pxm) != 0) {
            fprintf(stderr, "ac_mode=%d pthread\n", ac_mode);
            return 252;
        }
        if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pm, "PAR_SCU", "STR_SCP", 3000) == SALUS_PACS_OK) {
            fprintf(stderr, "ac_mode=%d echo unexpected ok\n", ac_mode);
            return 252;
        }
        pthread_join(thm, NULL);
        close(fdm);
        if (pxm.observed_srv_pdu_type != 0x02u || pxm.found_status) {
            fprintf(stderr, "ac_mode=%d bad pdu\n", ac_mode);
            return 252;
        }
    }

    if (salus_rt_dimse_scp_stop(store_srv) != SALUS_PACS_OK) return 37;
    (void)salus_rt_dicom_free(ds);

    /* R22 PACS validation: bounded SQ parser, C-ECHO/C-STORE required elements, trailing PDV abort, and shared SCU timeout budget. */
    {
        /* Part 10 with sq_len=4 containing an 8-byte item header crossing sq_end must fail BAD_DICM. */
        uint8_t bad_sq_p10[256];
        memset(bad_sq_p10, 0, sizeof(bad_sq_p10));
        memcpy(bad_sq_p10 + 128, "DICM", 4);
        size_t p = 132;
        const uint8_t meta_ts[28] = {
            0x02, 0x00, 0x10, 0x00, 'U', 'I', 0x14, 0x00,
            '1','.','2','.','8','4','0','.','1','0','0','0','8','.','1','.','2','.','1','\0'
        };
        memcpy(bad_sq_p10 + p, meta_ts, sizeof(meta_ts)); p += sizeof(meta_ts);
        const uint8_t bad_sq[28] = {
            0x08, 0x00, 0x15, 0x11, 'S', 'Q', 0x00, 0x00,
            0x04, 0x00, 0x00, 0x00,
            0xFE, 0xFF, 0x00, 0xE0, 0x00, 0x00, 0x00, 0x00,
            0x10, 0x00, 0x20, 0x00, 'L', 'O', 0x02, 0x00
        };
        memcpy(bad_sq_p10 + p, bad_sq, sizeof(bad_sq)); p += sizeof(bad_sq);
        bad_sq_p10[p++] = 'P'; bad_sq_p10[p++] = '1';
        char bad_sq_path[512];
        snprintf(bad_sq_path, sizeof(bad_sq_path), "%s/bad_sq_trunc.dcm", store_dir);
        FILE* bsf = fopen(bad_sq_path, "wb");
        if (!bsf) return 260;
        fwrite(bad_sq_p10, 1, p, bsf);
        fclose(bsf);
        if (salus_rt_dicom_read_part10(bad_sq_path) != SALUS_PACS_ERR_BAD_DICM) return 261;

        /* Undefined-length item inside defined-length sq_len=8 without delimitation -> BAD_DICM. */
        const uint8_t bad_sq_undef[28] = {
            0x08, 0x00, 0x15, 0x11, 'S', 'Q', 0x00, 0x00,
            0x08, 0x00, 0x00, 0x00,
            0xFE, 0xFF, 0x00, 0xE0, 0xFF, 0xFF, 0xFF, 0xFF,
            0x10, 0x00, 0x20, 0x00, 'L', 'O', 0x02, 0x00
        };
        p = 132 + sizeof(meta_ts);
        memcpy(bad_sq_p10 + p, bad_sq_undef, sizeof(bad_sq_undef)); p += sizeof(bad_sq_undef);
        bad_sq_p10[p++] = 'P'; bad_sq_p10[p++] = '2';
        snprintf(bad_sq_path, sizeof(bad_sq_path), "%s/bad_sq_undef.dcm", store_dir);
        FILE* buf = fopen(bad_sq_path, "wb");
        if (!buf) return 262;
        fwrite(bad_sq_p10, 1, p, buf);
        fclose(buf);
        if (salus_rt_dicom_read_part10(bad_sq_path) != SALUS_PACS_ERR_BAD_DICM) return 263;

        int32_t r22_store = salus_rt_dimse_store_scp_start_bind("127.0.0.1", "R22_SCP", 0, store_dir);
        if (r22_store <= 0) return 264;
        int32_t r22_port = salus_rt_dimse_scp_port(r22_store);

        /* C-ECHO: strip MessageID (0000,0110) -> A-ABORT (0x07); wrong (0000,0002) -> 0x0122; CT PC -> 0x0122; trailing PDV -> 0x07. */
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 265;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd; px.cmd_strip_elem = 0x0110u;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 265;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) return 265;
            pthread_join(th, NULL); close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 265;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 266;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd;
            px.rewrite_cmd_from = "1.2.840.10008.1.1"; px.rewrite_cmd_to = "1.2.840.10008.5.1"; px.rewrite_cmd_len = 17u;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 266;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) return 266;
            pthread_join(th, NULL); close(pfd);
            if (!px.found_status || px.observed_status != 0x0122u) return 266;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 267;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd; px.echo_bad_assoc_to_ct = 1;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 267;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) return 267;
            pthread_join(th, NULL); close(pfd);
            if (!px.found_status || px.observed_status != 0x0122u) return 267;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 268;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd; px.req_append_trailing_pdv = 1;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 268;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) return 268;
            pthread_join(th, NULL); close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 268;
        }

        /* C-STORE: missing (0000,0110) / truncated SQ -> 0x07; missing (0000,0700) / invalid priority=3 -> 0xC000. */
        int64_t before_r22_cnt = salus_rt_dimse_scp_received_count(r22_store);
        for (int sm = 0; sm < 4; ++sm) {
            int32_t dss = salus_rt_dicom_new();
            if (dss <= 0) return 270 + sm;
            char sop_r22[64];
            snprintf(sop_r22, sizeof(sop_r22), "1.2.840.999.22.%d", sm);
            if (salus_rt_dicom_set_tag(dss, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dss, "00080018", "UI", sop_r22) != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dss, "00100010", "PN", "R22^Case") != SALUS_PACS_OK) return 270 + sm;
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 270 + sm;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd;
            if (sm == 0) px.cmd_strip_elem = 0x0110u;
            else if (sm == 1) px.cmd_strip_elem = 0x0700u;
            else if (sm == 2) px.store_bad_prio = 1;
            else px.append_bad_sq_ds = 1;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 270 + sm;
            if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", dss, 3000) == SALUS_PACS_OK) return 270 + sm;
            pthread_join(th, NULL); close(pfd);
            (void)salus_rt_dicom_free(dss);
            if (sm == 0 || sm == 3) {
                if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                    px.observed_srv_pdu_payload_len != 4u ||
                    memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 270 + sm;
            } else {
                if (!px.found_status || px.observed_status != 0xC000u) return 270 + sm;
            }
            snprintf(mis_a, sizeof(mis_a), "%s/%s.dcm", store_dir, sop_r22);
            FILE* f = fopen(mis_a, "rb"); if (f) { fclose(f); return 270 + sm; }
        }
        if (salus_rt_dimse_scp_received_count(r22_store) != before_r22_cnt) return 275;

        /* Shared SCU timeout budget: 350ms on A-ASSOCIATE-AC + 350ms on DIMSE response = 700ms total. */
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 276;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd;
            px.delay_ac_ms = 350; px.delay_rsp_ms = 350;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 276;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 500) == SALUS_PACS_OK) return 276;
            pthread_join(th, NULL); close(pfd);
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 277;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd;
            px.delay_ac_ms = 350; px.delay_rsp_ms = 350;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 277;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 2500) != SALUS_PACS_OK) return 277;
            pthread_join(th, NULL); close(pfd);
        }
        {
            int32_t dsto = salus_rt_dicom_new();
            if (dsto <= 0) return 278;
            if (salus_rt_dicom_set_tag(dsto, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dsto, "00080018", "UI", "1.2.840.999.22.900") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dsto, "00100010", "PN", "SplitTimeout^Test") != SALUS_PACS_OK) return 278;
            uint16_t pp1 = 0; int pfd1 = open_loopback_proxy_listener(&pp1);
            if (pfd1 < 0) return 278;
            StatusProxyArg px1 = {0}; px1.upstream_port = r22_port; px1.listen_fd = pfd1;
            px1.delay_ac_ms = 350; px1.delay_rsp_ms = 350;
            pthread_t th1; if (pthread_create(&th1, NULL, status_proxy_thread, &px1) != 0) return 278;
            if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)pp1, "PAR_SCU", "R22_SCP", dsto, 500) == SALUS_PACS_OK) return 278;
            pthread_join(th1, NULL); close(pfd1);

            uint16_t pp2 = 0; int pfd2 = open_loopback_proxy_listener(&pp2);
            if (pfd2 < 0) return 279;
            StatusProxyArg px2 = {0}; px2.upstream_port = r22_port; px2.listen_fd = pfd2;
            px2.delay_ac_ms = 350; px2.delay_rsp_ms = 350;
            pthread_t th2; if (pthread_create(&th2, NULL, status_proxy_thread, &px2) != 0) return 279;
            if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)pp2, "PAR_SCU", "R22_SCP", dsto, 2500) != SALUS_PACS_OK) return 279;
            pthread_join(th2, NULL); close(pfd2);
            (void)salus_rt_dicom_free(dsto);
        }
        /* R23: Reversed-order duplicate PC ID -> A-ASSOCIATE-RJ (0x03); truncated / embedded-NUL A-ASSOCIATE-RQ -> A-ABORT (0x07). */
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 281;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd; px.assoc_dup_pc_valid_first = 1;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 281;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) return 281;
            pthread_join(th, NULL); close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x03u ||
                px.observed_srv_pdu_payload_len != 4u ||
                memcmp(px.observed_srv_pdu_payload, "\x00\x01\x01\x01", 4u) != 0) return 281;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 282;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd; px.assoc_truncate_item = 1;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 282;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) return 282;
            pthread_join(th, NULL); close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x06", 4u) != 0) return 282;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 283;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd; px.assoc_nul_uid = 1;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 283;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) return 283;
            pthread_join(th, NULL); close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x06", 4u) != 0) return 283;
        }
        /* R23: Missing/bad (0000,0000) Group Length -> A-ABORT (0x07). */
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 284;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd; px.cmd_strip_group_len = 1;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 284;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) return 284;
            pthread_join(th, NULL); close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 284;
        }
        {
            int32_t dgl = salus_rt_dicom_new();
            if (dgl <= 0) return 285;
            if (salus_rt_dicom_set_tag(dgl, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dgl, "00080018", "UI", "1.2.840.999.23.1") != SALUS_PACS_OK) return 285;
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 285;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd; px.cmd_bad_group_len = 1;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 285;
            if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", dgl, 3000) == SALUS_PACS_OK) return 285;
            pthread_join(th, NULL); close(pfd);
            (void)salus_rt_dicom_free(dgl);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 285;
        }
        /* R23: Duplicate (0010,0020) top-level & inside SQ item, plus leading-zero UID -> 0xC000 & no file persisted. */
        for (int dm = 0; dm < 2; ++dm) {
            int32_t dd = salus_rt_dicom_new();
            if (dd <= 0) return 286 + dm;
            char sop_d[64]; snprintf(sop_d, sizeof(sop_d), "1.2.840.999.23.%d", 10 + dm);
            if (salus_rt_dicom_set_tag(dd, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dd, "00080018", "UI", sop_d) != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dd, "00100020", "LO", "PAT-23") != SALUS_PACS_OK) return 286 + dm;
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 286 + dm;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd;
            if (dm == 0) px.append_dup_patient_id = 1; else px.append_dup_sq_tag = 1;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 286 + dm;
            if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", dd, 3000) == SALUS_PACS_OK) return 286 + dm;
            pthread_join(th, NULL); close(pfd);
            (void)salus_rt_dicom_free(dd);
            if (!px.found_status || px.observed_status != 0xC000u) return 286 + dm;
            snprintf(mis_a, sizeof(mis_a), "%s/%s.dcm", store_dir, sop_d);
            FILE* f = fopen(mis_a, "rb"); if (f) { fclose(f); return 286 + dm; }
        }
        {
            int32_t dlz = salus_rt_dicom_new();
            if (dlz <= 0) return 288;
            if (salus_rt_dicom_set_tag(dlz, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dlz, "00080018", "UI", "1.02.3") != SALUS_PACS_OK) return 288;
            if (salus_rt_dimse_c_store("127.0.0.1", r22_port, "PAR_SCU", "R22_SCP", dlz, 3000) != SALUS_PACS_ERR_INVALID) return 288;
            (void)salus_rt_dicom_free(dlz);

            int32_t dw = salus_rt_dicom_new();
            if (dw <= 0) return 289;
            if (salus_rt_dicom_set_tag(dw, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dw, "00080018", "UI", "1.2.840.999.23.900") != SALUS_PACS_OK) return 289;
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 289;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd;
            px.rewrite_cmd_from = "1.2.840.999.23.900"; px.rewrite_cmd_to = "1.2.840.099.23.900"; px.rewrite_cmd_len = 18u;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 289;
            if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", dw, 3000) == SALUS_PACS_OK) return 289;
            pthread_join(th, NULL); close(pfd);
            (void)salus_rt_dicom_free(dw);
            if (!px.found_status || px.observed_status != 0xC000u) return 289;
        }
        /* R23: >64-byte UID rejected by SCU before connecting. */
        {
            int32_t dlong = salus_rt_dicom_new();
            if (dlong <= 0) return 290;
            const char* long_uid = "1.2.840.1234567890.1234567890.1234567890.1234567890.1234567890.12345";
            if (salus_rt_dicom_set_tag(dlong, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dlong, "00080018", "UI", long_uid) != SALUS_PACS_OK) return 290;
            if (salus_rt_dimse_c_store("127.0.0.1", r22_port, "PAR_SCU", "R22_SCP", dlong, 3000) != SALUS_PACS_ERR_INVALID) return 290;
            (void)salus_rt_dicom_free(dlong);
        }
        /* R23: Continuously-ready slow-stream server stops at deadline. */
        {
            uint16_t sp = 0; int lfd = open_loopback_proxy_listener(&sp);
            if (lfd < 0) return 291;
            R23StreamArg sa = {lfd};
            pthread_t sth;
            if (pthread_create(&sth, NULL, r23_stream_thread, &sa) != 0) return 291;
            struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
            int32_t sr_rc = salus_rt_dimse_c_echo("127.0.0.1", (int32_t)sp, "PAR_SCU", "R22_SCP", 200);
            clock_gettime(CLOCK_MONOTONIC, &t1);
            pthread_join(sth, NULL); close(lfd);
            long elapsed_ms = (t1.tv_sec - t0.tv_sec) * 1000L + (t1.tv_nsec - t0.tv_nsec) / 1000000L;
            if (sr_rc == SALUS_PACS_OK || elapsed_ms > 1500L) return 291;
        }
        /* R24: Wrong Called AE -> A-ASSOCIATE-RJ (0x03) with exact 4-byte payload {0x00, 0x01, 0x01, 0x07}. */
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 295;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd;
            px.rewrite_assoc_from = "R22_SCP         ";
            px.rewrite_assoc_to   = "BAD_SCP         ";
            px.rewrite_assoc_len  = 16u;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 295;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) return 295;
            pthread_join(th, NULL); close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x03u ||
                px.observed_srv_pdu_payload_len != 4u ||
                memcmp(px.observed_srv_pdu_payload, "\x00\x01\x01\x07", 4u) != 0) return 295;
        }
        /* R24: Truncated trailing cmd elem & non-zero (FFFE,E0DD) cmd delimiter -> A-ABORT (0x07);
           C-STORE with 257 SQ items -> 0xA700 and not persisted. */
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 296;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd;
            px.append_cmd_bytes = "\x10\x00\x10\x00"; px.append_cmd_len = 4u;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 296;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) return 296;
            pthread_join(th, NULL); close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 296;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 297;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd;
            px.append_cmd_bytes = "\xfe\xff\xdd\xe0\x04\x00\x00\x00"; px.append_cmd_len = 8u;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 297;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) return 297;
            pthread_join(th, NULL); close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 297;
        }
        {
            int32_t dsq = salus_rt_dicom_new();
            if (dsq <= 0) return 298;
            if (salus_rt_dicom_set_tag(dsq, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dsq, "00080018", "UI", "1.2.840.999.24.257") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dsq, "00100010", "PN", "SqFull^257") != SALUS_PACS_OK) return 298;
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 298;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd; px.append_sq_257_items = 1;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 298;
            if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", dsq, 5000) == SALUS_PACS_OK) return 298;
            pthread_join(th, NULL); close(pfd);
            (void)salus_rt_dicom_free(dsq);
            if (!px.found_status || px.observed_status != 0xA700u) return 299;
            snprintf(mis_a, sizeof(mis_a), "%s/1.2.840.999.24.257.dcm", store_dir);
            FILE* f = fopen(mis_a, "rb"); if (f) { fclose(f); return 299; }
        }
        /* R24: Deterministic proxy-synchronized C-STORE dataset snapshot consistency. */
        {
            int32_t ds_snap = salus_rt_dicom_new();
            if (ds_snap <= 0) return 292;
            if (salus_rt_dicom_set_tag(ds_snap, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(ds_snap, "00080018", "UI", "1.2.840.999.24.700") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(ds_snap, "00100010", "PN", "BEFORE^SNAP") != SALUS_PACS_OK) return 292;
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 292;
            pthread_mutex_t smu = PTHREAD_MUTEX_INITIALIZER;
            pthread_cond_t scv = PTHREAD_COND_INITIALIZER;
            StatusProxyArg px = {0};
            px.upstream_port = r22_port; px.listen_fd = pfd;
            px.sync_mu = &smu; px.sync_cv = &scv; px.pause_before_assoc_forward = 1;
            pthread_t px_th;
            if (pthread_create(&px_th, NULL, status_proxy_thread, &px) != 0) return 292;
            R24SnapStoreArg sa = {"127.0.0.1", (int32_t)pp, ds_snap, -1};
            pthread_t st_th;
            if (pthread_create(&st_th, NULL, r24_snap_store_thread, &sa) != 0) return 292;
            pthread_mutex_lock(&smu);
            while (!px.assoc_paused) {
                pthread_cond_wait(&scv, &smu);
            }
            pthread_mutex_unlock(&smu);
            if (salus_rt_dicom_set_tag(ds_snap, "00080018", "UI", "1.2.840.999.24.701") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(ds_snap, "00100010", "PN", "AFTER^MUT") != SALUS_PACS_OK) return 293;
            pthread_mutex_lock(&smu);
            px.release_assoc = 1;
            pthread_cond_broadcast(&scv);
            pthread_mutex_unlock(&smu);
            pthread_join(st_th, NULL);
            pthread_join(px_th, NULL);
            close(pfd);
            pthread_cond_destroy(&scv);
            pthread_mutex_destroy(&smu);
            if (sa.rc != SALUS_PACS_OK) { (void)salus_rt_dicom_free(ds_snap); return 293; }

            char p700[512], p701[512];
            snprintf(p700, sizeof(p700), "%s/1.2.840.999.24.700.dcm", store_dir);
            snprintf(p701, sizeof(p701), "%s/1.2.840.999.24.701.dcm", store_dir);
            FILE* f701_pre = fopen(p701, "rb");
            if (f701_pre) { fclose(f701_pre); (void)salus_rt_dicom_free(ds_snap); return 294; }
            int32_t rx700 = salus_rt_dicom_read_part10(p700);
            if (rx700 < 1) { (void)salus_rt_dicom_free(ds_snap); return 294; }
            const char* u700 = salus_rt_dicom_get_tag(rx700, "00080018");
            int ok_u700 = (u700 && strcmp(u700, "1.2.840.999.24.700") == 0);
            const char* pn700 = salus_rt_dicom_get_tag(rx700, "00100010");
            int ok700 = ok_u700 && (pn700 && strcmp(pn700, "BEFORE^SNAP") == 0);
            (void)salus_rt_dicom_free(rx700);
            if (!ok700) { (void)salus_rt_dicom_free(ds_snap); return 294; }

            if (salus_rt_dimse_c_store("127.0.0.1", r22_port, "PAR_SCU", "R22_SCP", ds_snap, 5000) != SALUS_PACS_OK) {
                (void)salus_rt_dicom_free(ds_snap);
                return 300;
            }
            (void)salus_rt_dicom_free(ds_snap);
            int32_t rx701 = salus_rt_dicom_read_part10(p701);
            if (rx701 < 1) return 301;
            const char* u701 = salus_rt_dicom_get_tag(rx701, "00080018");
            int ok_u701 = (u701 && strcmp(u701, "1.2.840.999.24.701") == 0);
            const char* pn701 = salus_rt_dicom_get_tag(rx701, "00100010");
            int ok701 = ok_u701 && (pn701 && strcmp(pn701, "AFTER^MUT") == 0);
            (void)salus_rt_dicom_free(rx701);
            if (!ok701) return 302;
        }
        /* R25 (MAJOR-09..13): RQ validation precedence, AE NUL, AppCtx 1.2.840.10008.3.1.1.9, Max PDU 32/8,
           malformed A-RELEASE-RQ, non-success A-RELEASE-RQ, and missing-SOP-UID consecutive stores. */
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 305;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd;
            px.rewrite_assoc_from = "R22_SCP         ";
            px.rewrite_assoc_to   = "BAD_SCP         ";
            px.rewrite_assoc_len  = 16u;
            px.assoc_truncate_item = 1;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 305;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) return 305;
            pthread_join(th, NULL); close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x06", 4u) != 0) return 305;
        }
        {
            static const char kAeNul[17] = "R22\0SCP         ";
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 306;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd;
            px.rewrite_assoc_from = "R22_SCP         ";
            px.rewrite_assoc_to   = kAeNul;
            px.rewrite_assoc_len  = 16u;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 306;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) return 306;
            pthread_join(th, NULL); close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x06", 4u) != 0) return 306;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 307;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd;
            px.rewrite_app_ctx_uid = "1.2.840.10008.3.1.1.9";
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 307;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) return 307;
            pthread_join(th, NULL); close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x03u ||
                px.observed_srv_pdu_payload_len != 4u ||
                memcmp(px.observed_srv_pdu_payload, "\x00\x01\x01\x02", 4u) != 0) return 307;
        }
        {
            int32_t dm = salus_rt_dicom_new();
            if (dm <= 0) return 308;
            char long_desc[141];
            memset(long_desc, 'A', 140);
            long_desc[140] = '\0';
            if (salus_rt_dicom_set_tag(dm, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dm, "00080018", "UI", "1.2.840.999.25.32") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dm, "00081030", "LO", long_desc) != SALUS_PACS_OK) return 308;
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 308;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd;
            px.has_override_rq_max_pdu = 1; px.override_rq_max_pdu = 32u;
            px.has_override_ac_max_pdu = 1; px.override_ac_max_pdu = 32u;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 308;
            if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", dm, 5000) != SALUS_PACS_OK) return 308;
            pthread_join(th, NULL); close(pfd);
            (void)salus_rt_dicom_free(dm);
            if (!px.found_status || px.observed_status != 0x0000u ||
                !px.observed_cli_release_rq ||
                px.cli_pdata_count < 2 || px.max_cli_pdata_plen == 0u || px.max_cli_pdata_plen > 32u ||
                px.srv_pdata_count < 2 || px.max_srv_pdata_plen == 0u || px.max_srv_pdata_plen > 32u) return 308;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 309;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd;
            px.has_override_rq_max_pdu = 1; px.override_rq_max_pdu = 8u;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 309;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) return 309;
            pthread_join(th, NULL); close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x06", 4u) != 0) return 309;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 310;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd;
            px.has_override_ac_max_pdu = 1; px.override_ac_max_pdu = 8u;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 310;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) return 310;
            pthread_join(th, NULL); close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x02u) return 310;
        }
        for (int brm = 1; brm <= 2; ++brm) {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 310 + brm;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd;
            px.bad_release_rq_mode = brm;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 310 + brm;
            (void)salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000);
            pthread_join(th, NULL); close(pfd);
            if (!px.observed_cli_release_rq || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 310 + brm;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 313;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd;
            px.echo_bad_assoc_to_ct = 1;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 313;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) return 313;
            pthread_join(th, NULL); close(pfd);
            if (!px.found_status || px.observed_status != 0x0122u || !px.observed_cli_release_rq) return 313;
        }
        {
            int32_t ds_ns = salus_rt_dicom_new();
            if (ds_ns <= 0) return 314;
            if (salus_rt_dicom_set_tag(ds_ns, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(ds_ns, "00080018", "UI", "1.2.840.999.25.14") != SALUS_PACS_OK) return 314;
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 314;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd;
            px.store_bad_prio = 1;
            pthread_t th; if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 314;
            if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", ds_ns, 3000) == SALUS_PACS_OK) return 314;
            pthread_join(th, NULL); close(pfd);
            (void)salus_rt_dicom_free(ds_ns);
            if (!px.found_status || px.observed_status != 0xC000u || !px.observed_cli_release_rq) return 314;
        }
        {
            int64_t before_uid_cnt = salus_rt_dimse_scp_received_count(r22_store);
            for (int r = 0; r < 2; ++r) {
                int32_t dn = salus_rt_dicom_new();
                if (dn <= 0) return 315;
                if (r == 0) {
                    if (salus_rt_dicom_set_tag(dn, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK) {
                        (void)salus_rt_dicom_free(dn);
                        return 315;
                    }
                }
                if (salus_rt_dicom_set_tag(dn, "00100010", "PN",
                                           (r == 0) ? "MissingUid^One" : "MissingUid^Two") != SALUS_PACS_OK) {
                    (void)salus_rt_dicom_free(dn);
                    return 315;
                }
                uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
                if (pfd < 0) { (void)salus_rt_dicom_free(dn); return 315; }
                StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd;
                px.capture_cstore_uids = 1;
                pthread_t th;
                if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) {
                    close(pfd); (void)salus_rt_dicom_free(dn); return 315;
                }
                if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", dn, 3000) != SALUS_PACS_OK) {
                    pthread_join(th, NULL); close(pfd); (void)salus_rt_dicom_free(dn);
                    return 315;
                }
                pthread_join(th, NULL); close(pfd);
                (void)salus_rt_dicom_free(dn);
                if (!px.found_cap_cmd_cls || !px.found_cap_cmd_inst ||
                    !px.found_cap_ds_cls || !px.found_cap_ds_inst ||
                    strcmp(px.cap_cmd_cls, px.cap_ds_cls) != 0 ||
                    strcmp(px.cap_cmd_inst, px.cap_ds_inst) != 0) {
                    fprintf(stderr, "FAIL code=315 r=%d cmd=(%s,%s) ds=(%s,%s)\n",
                            r, px.cap_cmd_cls, px.cap_cmd_inst, px.cap_ds_cls, px.cap_ds_inst);
                    return 315;
                }
            }
            if (salus_rt_dimse_scp_received_count(r22_store) != before_uid_cnt + 2) return 315;
        }
        /* R26: Protocol version != 0x0001, duplicate 0x51 Max PDU, and malformed P-DATA-TF -> A-ABORT. */
        {
            const uint16_t bad_vers[2] = {0u, 2u};
            for (int vi = 0; vi < 2; ++vi) {
                uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
                if (pfd < 0) { fprintf(stderr, "FAIL code=%d\n", 324 + vi); return 24 + vi; }
                StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd;
                px.has_override_rq_proto = 1; px.override_rq_proto = bad_vers[vi];
                pthread_t th;
                if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) { fprintf(stderr, "FAIL code=%d\n", 324 + vi); return 24 + vi; }
                if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) {
                    fprintf(stderr, "FAIL code=%d rq proto=%u accepted\n", 324 + vi, (unsigned)bad_vers[vi]);
                    return 24 + vi;
                }
                pthread_join(th, NULL); close(pfd);
                if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                    px.observed_srv_pdu_payload_len != 4u ||
                    memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x06", 4u) != 0) {
                    fprintf(stderr, "FAIL code=%d rq proto=%u srv_pdu=%u\n", 324 + vi, (unsigned)bad_vers[vi], (unsigned)px.observed_srv_pdu_type);
                    return 24 + vi;
                }
            }
            for (int vi = 0; vi < 2; ++vi) {
                uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
                if (pfd < 0) { fprintf(stderr, "FAIL code=326\n"); return 26; }
                StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd;
                px.has_override_ac_proto = 1; px.override_ac_proto = bad_vers[vi];
                pthread_t th;
                if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) { fprintf(stderr, "FAIL code=326\n"); return 26; }
                if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) {
                    fprintf(stderr, "FAIL code=326 ac proto=%u accepted\n", (unsigned)bad_vers[vi]);
                    return 26;
                }
                pthread_join(th, NULL); close(pfd);
                if (px.found_status || px.observed_srv_pdu_type != 0x02u) {
                    fprintf(stderr, "FAIL code=326 ac proto=%u bad pdu=%u\n", (unsigned)bad_vers[vi], (unsigned)px.observed_srv_pdu_type);
                    return 26;
                }
            }
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) { fprintf(stderr, "FAIL code=327\n"); return 27; }
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd; px.dup_rq_max_pdu = 1;
            pthread_t th;
            if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) { fprintf(stderr, "FAIL code=327\n"); return 27; }
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) {
                fprintf(stderr, "FAIL code=327 dup rq max_pdu accepted\n");
                return 27;
            }
            pthread_join(th, NULL); close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x06", 4u) != 0) {
                fprintf(stderr, "FAIL code=327 dup rq max_pdu srv_pdu=%u\n", (unsigned)px.observed_srv_pdu_type);
                return 27;
            }
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) { fprintf(stderr, "FAIL code=328\n"); return 28; }
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd; px.dup_ac_max_pdu = 1;
            pthread_t th;
            if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) { fprintf(stderr, "FAIL code=328\n"); return 28; }
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) {
                fprintf(stderr, "FAIL code=328 dup ac max_pdu accepted\n");
                return 28;
            }
            pthread_join(th, NULL); close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x02u) {
                fprintf(stderr, "FAIL code=328 dup ac max_pdu srv_pdu=%u\n", (unsigned)px.observed_srv_pdu_type);
                return 28;
            }
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) { fprintf(stderr, "FAIL code=329\n"); return 29; }
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd; px.malformed_pdata_after_assoc = 1;
            pthread_t th;
            if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) { fprintf(stderr, "FAIL code=329\n"); return 29; }
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) {
                fprintf(stderr, "FAIL code=329 malformed pdata accepted\n");
                return 29;
            }
            pthread_join(th, NULL); close(pfd);
            if (px.found_status || px.observed_srv_pdu_type != 0x07u ||
                px.observed_srv_pdu_payload_len != 4u ||
                memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) {
                fprintf(stderr, "FAIL code=329 malformed pdata srv_pdu=%u\n", (unsigned)px.observed_srv_pdu_type);
                return 29;
            }
        }
        /* R27: zero-len P-DATA, 67B RQ, A-RELEASE-RQ during response wait, 16385B P-DATA prealloc check, odd MaxPDU=17 */
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 330;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd; px.send_zero_len_pdata_after_assoc = 1;
            pthread_t th;
            if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 330;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) return 330;
            pthread_join(th, NULL); close(pfd);
            if (px.observed_srv_pdu_type != 0x07u || px.observed_srv_pdu_payload_len != 4u ||
                memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x02", 4u) != 0) return 330;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 331;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd; px.shrink_rq_to_67 = 1;
            pthread_t th;
            if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 331;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) return 331;
            pthread_join(th, NULL); close(pfd);
            if (px.observed_srv_pdu_type != 0x07u || px.observed_srv_pdu_payload_len != 4u ||
                memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x06", 4u) != 0) return 331;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 332;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd; px.inject_srv_release_rq_on_pdata = 1;
            pthread_t th;
            if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 332;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) return 332;
            pthread_join(th, NULL); close(pfd);
            if (!px.observed_cli_abort || px.observed_cli_abort_payload_len != 4u ||
                memcmp(px.observed_cli_abort_payload, "\x00\x00\x02\x02", 4u) != 0) return 332;
        }
        {
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 333;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd; px.send_oversized_pdata_header_16385 = 1;
            pthread_t th;
            if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 333;
            if (salus_rt_dimse_c_echo("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", 3000) == SALUS_PACS_OK) return 333;
            pthread_join(th, NULL); close(pfd);
            if (px.observed_srv_pdu_type != 0x07u || px.observed_srv_pdu_payload_len != 4u ||
                memcmp(px.observed_srv_pdu_payload, "\x00\x00\x02\x06", 4u) != 0) return 333;
        }
        {
            int32_t d17 = salus_rt_dicom_new();
            if (d17 <= 0) return 334;
            char desc17[128];
            memset(desc17, 'E', sizeof(desc17) - 1u);
            desc17[sizeof(desc17) - 1u] = '\0';
            if (salus_rt_dicom_set_tag(d17, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(d17, "00080018", "UI", "1.2.840.999.27.17") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(d17, "00081030", "LO", desc17) != SALUS_PACS_OK) return 334;
            uint16_t pp = 0; int pfd = open_loopback_proxy_listener(&pp);
            if (pfd < 0) return 334;
            StatusProxyArg px = {0}; px.upstream_port = r22_port; px.listen_fd = pfd;
            px.has_override_rq_max_pdu = 1; px.override_rq_max_pdu = 17u;
            px.has_override_ac_max_pdu = 1; px.override_ac_max_pdu = 17u;
            pthread_t th;
            if (pthread_create(&th, NULL, status_proxy_thread, &px) != 0) return 334;
            if (salus_rt_dimse_c_store("127.0.0.1", (int32_t)pp, "PAR_SCU", "R22_SCP", d17, 5000) != SALUS_PACS_OK) return 334;
            pthread_join(th, NULL); close(pfd);
            (void)salus_rt_dicom_free(d17);
            if (!px.found_status || px.observed_status != 0x0000u ||
                px.saw_odd_cli_pdv_payload || px.saw_odd_srv_pdv_payload ||
                px.max_cli_pdv_payload_len == 0u || px.max_cli_pdv_payload_len > 4u ||
                px.max_cli_pdata_plen == 0u || px.max_cli_pdata_plen > 17u ||
                px.max_srv_pdata_plen == 0u || px.max_srv_pdata_plen > 17u ||
                px.cli_pdata_count < 10 || px.srv_pdata_count < 5) return 334;
        }
        if (salus_rt_dimse_scp_stop(r22_store) != SALUS_PACS_OK) return 280;

        /* R25 (MAJOR-14): 4096-tag hash-index O(1) benchmark + ps315 index-swap verification. */
        {
            struct timespec t0, t1;
            clock_gettime(CLOCK_MONOTONIC, &t0);
            int32_t dh = salus_rt_dicom_new();
            if (dh <= 0) return 316;
            for (int k = 0; k < 4095; ++k) {
                char th[16];
                uint16_t g = (uint16_t)(0x0011u + 2u * (uint16_t)(k / 256));
                uint16_t e = (uint16_t)(0x0010u + (uint16_t)(k % 256));
                snprintf(th, sizeof(th), "%04X%04X", (unsigned)g, (unsigned)e);
                if (salus_rt_dicom_set_tag(dh, th, "LO", "V") != SALUS_PACS_OK) return 316;
            }
            if (salus_rt_dicom_set_tag(dh, "00310010", "LO", "OVER") != SALUS_PACS_ERR_FULL) return 316;
            for (int k = 0; k < 4095; ++k) {
                char th[16];
                uint16_t g = (uint16_t)(0x0011u + 2u * (uint16_t)(k / 256));
                uint16_t e = (uint16_t)(0x0010u + (uint16_t)(k % 256));
                snprintf(th, sizeof(th), "%04X%04X", (unsigned)g, (unsigned)e);
                const char* v = salus_rt_dicom_get_tag(dh, th);
                if (!v || strcmp(v, "V") != 0) return 317;
            }
            for (int k = 0; k < 100; ++k) {
                char th[16];
                uint16_t g = (uint16_t)(0x0011u + 2u * (uint16_t)(k / 256));
                uint16_t e = (uint16_t)(0x0010u + (uint16_t)(k % 256));
                snprintf(th, sizeof(th), "%04X%04X", (unsigned)g, (unsigned)e);
                if (salus_rt_dicom_set_tag(dh, th, "LO", "U") != SALUS_PACS_OK) return 317;
            }
            const char* u0 = salus_rt_dicom_get_tag(dh, "00110010");
            if (!u0 || strcmp(u0, "U") != 0) return 318;
            const char* v4000 = salus_rt_dicom_get_tag(dh, "002F00B0");
            if (!v4000 || strcmp(v4000, "V") != 0) return 318;
            (void)salus_rt_dicom_free(dh);
            clock_gettime(CLOCK_MONOTONIC, &t1);
            long elapsed_ms = (t1.tv_sec - t0.tv_sec) * 1000L + (t1.tv_nsec - t0.tv_nsec) / 1000000L;
            if (elapsed_ms > 1000L) return 319;

            int32_t dh2 = salus_rt_dicom_new();
            if (dh2 <= 0) return 320;
            if (salus_rt_dicom_set_tag(dh2, "00280301", "CS", "NO") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dh2, "00100010", "PN", "Hash^Pat") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dh2, "00100020", "LO", "HASH-ID") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dh2, "00080060", "CS", "CT") != SALUS_PACS_OK ||
                salus_rt_dicom_set_tag(dh2, "00110010", "LO", "DROP-ME") != SALUS_PACS_OK) return 320;
            if (salus_rt_dicom_deidentify_ps315(dh2) != SALUS_PACS_OK) return 321;
            const char* pnv = salus_rt_dicom_get_tag(dh2, "00100010");
            if (!pnv || strcmp(pnv, "ANONYMIZED") != 0) return 322;
            const char* did = salus_rt_dicom_get_tag(dh2, "00120062");
            if (!did || strcmp(did, "YES") != 0) return 322;
            const char* mod = salus_rt_dicom_get_tag(dh2, "00080060");
            if (!mod || strcmp(mod, "CT") != 0) return 322;
            const char* dropped = salus_rt_dicom_get_tag(dh2, "00110010");
            if (!dropped || strcmp(dropped, "") != 0) return 322;
            if (salus_rt_dicom_set_tag(dh2, "00080060", "CS", "MR") != SALUS_PACS_OK) return 323;
            mod = salus_rt_dicom_get_tag(dh2, "00080060");
            if (!mod || strcmp(mod, "MR") != 0) return 323;
            (void)salus_rt_dicom_free(dh2);
        }
    }

    /* IPv6 [::1] bind and SCU check when host loopback IPv6 is enabled. */
    int32_t v6_srv = salus_rt_dimse_store_scp_start_bind("[::1]", "V6_SCP", 0, store_dir);
    if (v6_srv > 0) {
        int32_t v6_port = salus_rt_dimse_scp_port(v6_srv);
        if (v6_port <= 0) return 40;
        if (salus_rt_dimse_c_echo("::1", v6_port, "V6_SCU", "V6_SCP", 3000) != SALUS_PACS_OK) return 41;
        if (salus_rt_dimse_c_echo("[::1]", v6_port, "V6_SCU", "V6_SCP", 3000) != SALUS_PACS_OK) return 43;
        int32_t v6_ds = salus_rt_dicom_new();
        if (v6_ds <= 0) return 44;
        if (salus_rt_dicom_set_tag(v6_ds, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2") != SALUS_PACS_OK ||
            salus_rt_dicom_set_tag(v6_ds, "00080018", "UI", "1.2.840.999.23.600") != SALUS_PACS_OK) return 44;
        if (salus_rt_dimse_c_store("[::1]", v6_port, "V6_SCU", "V6_SCP", v6_ds, 3000) != SALUS_PACS_OK) return 45;
        (void)salus_rt_dicom_free(v6_ds);
        if (salus_rt_dimse_scp_stop(v6_srv) != SALUS_PACS_OK) return 42;
    }
    puts("PACS_BIND_CONC_OK");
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
            self.assertIn("PACS_BIND_CONC_OK", run.stdout)

    def test_cl56_typed_tags_parse_report_and_cl77_part10_ct_hu(self):
        """CL-56 & CL-77: typed PS3.6 tags, ParseReport VR mismatch, strict use-time gate, and Part 10 CT HU extraction."""
        salus_prog = r"""
module pacs_cl56_cl77;
import salus.dicom;
import salus.env;

export fn main() -> i32 {
    let tmp_dir: str = env::arg(0);

    // 1. Typed tag 4-state separation: Absent, Empty, Value, and decode Err
    match dicom::open_new() {
        Ok(ds_in) => {
            var ds = ds_in;
            if ds.set("00080060", "CS", "CT").is_err() { return 10; }
            if ds.set("00081030", "LO", "").is_err() { return 11; }
            if ds.set("00100010", "PN", "Kim^Test").is_err() { return 12; }
            if ds.set("00100020", "LO", "MRN-CL56-1").is_err() { return 13; }
            if ds.set_u16("00280010", 512).is_err() { return 14; }
            if ds.set("00281053", "DS", "1.5").is_err() { return 15; }
            if ds.set("00281052", "DS", "NOT_A_NUM").is_err() { return 16; }

            match ds.get_typed_str(dicom::typed_modality()) {
                Ok(dicom::AttrValue::Value(v)) => { if v != "CT" { return 17; } },
                _ => return 17,
            }
            match ds.get_typed_str(dicom::typed_study_description()) {
                Ok(dicom::AttrValue::Empty) => {},
                _ => return 18,
            }
            match ds.get_typed_str(dicom::typed_study_date()) {
                Ok(dicom::AttrValue::Absent) => {},
                _ => return 19,
            }
            match ds.get_typed_phi(dicom::typed_patient_name()) {
                Ok(dicom::PhiAttrValue::Value(pn)) => {
                    if pn.reveal("cl56_test") != "Kim^Test" { return 20; }
                },
                _ => return 20,
            }
            match ds.get_typed_phi(dicom::typed_patient_birth_date()) {
                Ok(dicom::PhiAttrValue::Absent) => {},
                _ => return 21,
            }
            match ds.get_typed_patient_id(dicom::typed_patient_id()) {
                Ok(dicom::PatientIdAttrValue::Value(pid)) => {
                    let expected = PatientId::new("MRN-CL56-1");
                    if !pid.matches(&expected) { return 22; }
                },
                _ => return 22,
            }
            match ds.get_typed_u16(dicom::typed_rows()) {
                Ok(dicom::U16AttrValue::Value(r)) => { if r != 512 { return 23; } },
                _ => return 23,
            }
            match ds.get_typed_u16(dicom::typed_columns()) {
                Ok(dicom::U16AttrValue::Absent) => {},
                _ => return 24,
            }
            match ds.get_typed_f64(dicom::typed_rescale_slope()) {
                Ok(dicom::F64AttrValue::Value(s)) => { if s < 1.49 || s > 1.51 { return 25; } },
                _ => return 25,
            }
            match ds.get_typed_f64(dicom::typed_rescale_intercept()) {
                Err(e) => { if e.code != -4 { return 26; } },
                Ok(_) => return 26,
            }
            // Conforming dataset passes strict use-time check
            if ds.require_strict_use_time().is_err() { return 27; }

            // 2. Write Explicit VR LE Part 10 with non-PS3.6 VR mismatch on (0008,0020): LO instead of DA
            if ds.set("00080020", "LO", "20261231").is_err() { return 28; }
            let mismatch_dcm = f"{tmp_dir}/vr_mismatch.dcm";
            if ds.write(mismatch_dcm).is_err() { return 29; }
            match dicom::open_part10_with_report(mismatch_dcm) {
                Ok(opened) => {
                    if !opened.report.has_warnings { return 30; }
                    if opened.report.vr_mismatches.len() != 1 { return 31; }
                    let mm = &opened.report.vr_mismatches[0];
                    if mm.tag != "00080020" || mm.expected_vr != "DA" || mm.actual_vr != "LO" { return 32; }
                    // Value was still parsed per file VR (LO), and strict use-time check rejects it
                    match opened.dataset.get_typed_str(dicom::typed_study_date()) {
                        Ok(dicom::AttrValue::Value(d)) => { if d != "20261231" { return 33; } },
                        _ => return 33,
                    }
                    match opened.dataset.require_strict_use_time() {
                        Err(e) => { if e.code != -25 { return 34; } },
                        Ok(_) => return 34,
                    }
                },
                Err(_) => return 35,
            }
        },
        Err(_) => return 36,
    }

    // 3. CL-77: Part 10 Classic CT HU extraction (12-bit signed + high-bit mask + padding + negative intercept)
    match dicom::open_new() {
        Ok(ct_in) => {
            var ct = ct_in;
            if ct.set("00080016", "UI", "1.2.840.10008.5.1.4.1.1.2").is_err() { return 40; }
            if ct.set("00080018", "UI", "1.2.840.999.77.1").is_err() { return 41; }
            if ct.set("00080060", "CS", "CT").is_err() { return 42; }
            if ct.set("00080008", "CS", "ORIGINAL\\PRIMARY\\AXIAL").is_err() { return 43; }
            if ct.set("00280004", "CS", "MONOCHROME2").is_err() { return 44; }
            if ct.set_u16("00280002", 1).is_err() { return 45; }
            if ct.set_u16("00280010", 1).is_err() { return 46; }
            if ct.set_u16("00280011", 3).is_err() { return 47; }
            if ct.set_u16("00280100", 16).is_err() { return 48; }
            if ct.set_u16("00280101", 12).is_err() { return 49; }
            if ct.set_u16("00280102", 11).is_err() { return 50; }
            if ct.set_u16("00280103", 1).is_err() { return 51; }
            if ct.set_i16("00280120", -2048).is_err() { return 52; }
            if ct.set("00281053", "DS", "1").is_err() { return 53; }
            if ct.set("00281052", "DS", "-1024").is_err() { return 54; }
            // Pixels: 0xD800 (-2048 -> pad), 0xE000 (0 -> -1024 HU), 0xC400 (+1024 -> 0 HU)
            if ct.set_bytes_hex("7FE00010", "OW", "00d800e000c4").is_err() { return 55; }
            let ct_path = f"{tmp_dir}/classic_ct.dcm";
            if ct.write(ct_path).is_err() { return 56; }
            match dicom::open_part10(ct_path) {
                Ok(loaded) => {
                    match loaded.extract_classic_ct_hu() {
                        Ok(samples) => {
                            if samples.len() != 3 { return 57; }
                            if !samples[0].is_padding || samples[0].stored != -2048 { return 58; }
                            if samples[1].is_padding || samples[1].stored != 0 || samples[1].hu != -1024.0 { return 59; }
                            if samples[2].is_padding || samples[2].stored != 1024 || samples[2].hu != 0.0 { return 60; }
                        },
                        Err(_) => return 61,
                    }
                },
                Err(_) => return 62,
            }
            // Contradictory RescaleType = "OD" must never emit HU
            if ct.set("00281054", "LO", "OD").is_err() { return 63; }
            let bad_ct_path = f"{tmp_dir}/bad_ct_od.dcm";
            if ct.write(bad_ct_path).is_err() { return 64; }
            match dicom::open_part10(bad_ct_path) {
                Ok(loaded_bad) => {
                    match loaded_bad.extract_classic_ct_hu() {
                        Err(e) => { if e.status != "invalid" || e.reason != "hu-type" { return 65; } },
                        Ok(_) => return 66,
                    }
                },
                Err(_) => return 67,
            }
        },
        Err(_) => return 68,
    }
    io::println("CL56_CL77_OK");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            src = tmpdir / "pacs_cl56_cl77.sal"
            out_bin = tmpdir / "pacs_cl56_cl77"
            src.write_text(salus_prog, encoding="utf-8")
            build = subprocess.run(
                [str(BINARY), "build", "-o", str(out_bin), str(src)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(build.returncode, 0, f"build failed:\n{build.stderr}")
            run = subprocess.run([str(out_bin), str(tmpdir)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, f"cl56/cl77 failed rc={run.returncode} stderr={run.stderr}")
            self.assertIn("CL56_CL77_OK", run.stdout)
        ui_res = subprocess.run(
            [str(BINARY), "test", "--engines=both", str(ROOT / "tests/ui/declarative/dicom_typed_tag_reject.sal")],
            capture_output=True, text=True, timeout=30,
        )
        self.assertEqual(ui_res.returncode, 0, ui_res.stdout + ui_res.stderr)

    def test_cl49_mtls_ae_cert_binding(self):
        """CL-49: PACS mTLS SCP enforces peer certificate CN/SAN == Calling AE Title (A-ASSOCIATE-RJ on mismatch)."""
        ossl = find_openssl_flags()
        if not ossl:
            self.skipTest("OpenSSL 3 development headers not found")
        openssl_cli = shutil.which("openssl")
        if not openssl_cli:
            self.skipTest("openssl CLI not available")

        salus_prog = r"""module pacs_cl49_mtls_ae;
import salus.dicom;
import salus.env;

export fn main() -> i32 {
    let store_dir: str = env::arg(0);
    let ca: str = env::arg(1);
    let srv_cert: str = env::arg(2);
    let srv_key: str = env::arg(3);
    let cn_cert: str = env::arg(4);
    let cn_key: str = env::arg(5);
    let san_cert: str = env::arg(6);
    let san_key: str = env::arg(7);

    // 1. Missing client CA must fail closed on mTLS AE-bound SCP.
    if dicom::store_scp_start_mtls_ae("SALUS_AE_SCP", 0, store_dir, srv_cert, srv_key, "") != -1 {
        return 10;
    }

    // 2. Start mTLS AE-bound SCP.
    match dicom::open_store_scp_mtls_ae("SALUS_AE_SCP", 0, store_dir, srv_cert, srv_key, ca) {
        Err(_) => return 11,
        Ok(scp) => {
            let port = scp.port();
            if port < 1 { return 12; }

            // Matching Subject CN ("SalusPacsClient") succeeds C-ECHO & C-STORE.
            if dicom::c_echo_tls("127.0.0.1", port, "SalusPacsClient", "SALUS_AE_SCP", ca, cn_cert, cn_key, 5000) != 0 {
                return 13;
            }
            // Mismatched Calling AE with valid mTLS cert is rejected via A-ASSOCIATE-RJ.
            if dicom::c_echo_tls("127.0.0.1", port, "SPOOFED_SCU", "SALUS_AE_SCP", ca, cn_cert, cn_key, 5000) == 0 {
                return 14;
            }
            // Matching SAN DNS ("SAN_AE_SCU") succeeds C-ECHO & C-STORE; mismatched AE rejected.
            if dicom::c_echo_tls("127.0.0.1", port, "SAN_AE_SCU", "SALUS_AE_SCP", ca, san_cert, san_key, 5000) != 0 {
                return 15;
            }
            if dicom::c_echo_tls("127.0.0.1", port, "OTHER_CN_ONLY", "SALUS_AE_SCP", ca, san_cert, san_key, 5000) == 0 {
                return 16;
            }

            match dicom::open_new() {
                Err(_) => return 17,
                Ok(ds_in) => {
                    var ds = ds_in;
                    if ds.set("00080016", "UI", "1.2.840.10008.5.1.4.1.1.2").is_err() { return 18; }
                    if ds.set("00080018", "UI", "1.2.840.999.49.1").is_err() { return 19; }
                    if ds.c_store_tls("127.0.0.1", port, "SalusPacsClient", "SALUS_AE_SCP", ca, cn_cert, cn_key, 5000).is_err() {
                        return 20;
                    }
                    if ds.c_store_tls("127.0.0.1", port, "SPOOFED_SCU", "SALUS_AE_SCP", ca, cn_cert, cn_key, 5000).is_ok() {
                        return 21;
                    }
                },
            }
            if scp.received_count() != 1 { return 22; }
        },
    }
    io::println("CL49_MTLS_AE_OK");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            certs = generate_mtls_certs(tmpdir)
            self.assertIsNotNone(certs)
            # Generate second client cert with CN=NOT_AN_AE and SAN DNS:SAN_AE_SCU
            (tmpdir / "san_ext.cnf").write_text(
                "[v3_req]\nsubjectAltName = DNS:SAN_AE_SCU\nextendedKeyUsage = clientAuth\n",
                encoding="utf-8",
            )
            for args in (
                ("req", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=NOT_AN_AE",
                 "-keyout", "san_client.key", "-out", "san_client.csr"),
                ("x509", "-req", "-in", "san_client.csr", "-CA", "ca.pem", "-CAkey", "ca.key",
                 "-CAcreateserial", "-out", "san_client.pem", "-days", "1",
                 "-extfile", str(tmpdir / "san_ext.cnf"), "-extensions", "v3_req"),
            ):
                r = subprocess.run([openssl_cli, *args], cwd=tmpdir, capture_output=True, text=True, timeout=30)
                self.assertEqual(r.returncode, 0, r.stderr)

            store_dir = tmpdir / "store"
            store_dir.mkdir()
            src = tmpdir / "cl49_ae.sal"
            out_bin = tmpdir / "cl49_ae"
            src.write_text(salus_prog, encoding="utf-8")
            build = subprocess.run(
                [str(BINARY), "build", "-o", str(out_bin), str(src)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(build.returncode, 0, f"build failed:\n{build.stderr}")
            run = subprocess.run(
                [str(out_bin), str(store_dir), certs["ca"], certs["server_cert"], certs["server_key"],
                 certs["client_cert"], certs["client_key"],
                 str(tmpdir / "san_client.pem"), str(tmpdir / "san_client.key")],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(run.returncode, 0, f"CL-49 mTLS AE failed rc={run.returncode} out={run.stdout} err={run.stderr}")
            self.assertIn("CL49_MTLS_AE_OK", run.stdout)

    def test_cl75_sandboxed_decoder_and_cl68_det_kernels_both_backends(self):
        """CL-75 & CL-68: Process-isolated sandboxed frame decoder & non-contracted CPU kernels
        across standalone C99 and live kcenon::pacs backends (Debug + --release)."""
        from fractions import Fraction
        import struct

        def oracle_roi_mean_hu(samples: list[int], slope: float, intercept: float) -> float:
            sf = Fraction(slope)
            inf = Fraction(intercept)
            acc = Fraction(0)
            for s in samples:
                prod = float(Fraction(s) * sf)
                hu = float(Fraction(prod) + inf)
                acc = Fraction(float(acc + Fraction(hu)))
            return float(acc / Fraction(len(samples)))

        def oracle_dist3(a, b) -> float:
            import math
            dx = float(Fraction(b[0]) - Fraction(a[0]))
            dy = float(Fraction(b[1]) - Fraction(a[1]))
            dz = float(Fraction(b[2]) - Fraction(a[2]))
            sx = float(Fraction(dx) * Fraction(dx))
            sy = float(Fraction(dy) * Fraction(dy))
            sz = float(Fraction(dz) * Fraction(dz))
            sxy = float(Fraction(sx) + Fraction(sy))
            s = float(Fraction(sxy) + Fraction(sz))
            return math.sqrt(s)

        samples = [1001, 1027, 1053, 1089, 1117, 1141]
        slope = 0.7
        intercept = -1024.3
        expected_mean = oracle_roi_mean_hu(samples, slope, intercept)
        expected_dist = oracle_dist3((1.1, 2.2, 3.3), (4.7, 6.9, 15.1))
        pix_hex = "".join(struct.pack("<H", v).hex() for v in samples)

        salus_prog = f"""module cl75_cl68_test;
import salus.dicom;
import salus.env;

export fn main() -> i32 {{
    let dcm_path: str = env::arg(0);
    // 1. Write 2-frame 2x3 16-bit LE DICOM Part 10 file
    match dicom::open_new() {{
        Err(_) => return 10,
        Ok(ds_in) => {{
            var ds = ds_in;
            if ds.set("00080016", "UI", "1.2.840.10008.5.1.4.1.1.2").is_err() {{ return 11; }}
            if ds.set("00080018", "UI", "1.2.840.999.75.200").is_err() {{ return 12; }}
            if ds.set_u16("00280010", 2).is_err() {{ return 13; }}
            if ds.set_u16("00280011", 3).is_err() {{ return 14; }}
            if ds.set_u16("00280100", 16).is_err() {{ return 15; }}
            if ds.set("00280008", "IS", "2").is_err() {{ return 16; }}
            if ds.set_bytes_hex("7FE00010", "OW", "{pix_hex}{pix_hex}").is_err() {{ return 17; }}
            if ds.write(dcm_path).is_err() {{ return 18; }}
        }},
    }}

    // 2. Valid sandboxed decode in separate child process (frame 0 and frame 1)
    let f0 = match dicom::decode_frame_sandboxed(dcm_path, 0, 5000, 0) {{
        Err(_) => return 20,
        Ok(o) => o,
    }};
    let f1 = match dicom::decode_frame_sandboxed(dcm_path, 1, 5000, 0) {{
        Err(_) => return 21,
        Ok(o) => o,
    }};
    if f0.byte_len != 12 || f1.byte_len != 12 {{ return 22; }}
    if f0.pixel_hex != "{pix_hex}" || f1.pixel_hex != "{pix_hex}" {{ return 23; }}
    if f0.child_pid <= 0 || f1.child_pid <= 0 || f0.child_pid == f1.child_pid {{ return 24; }}

    // 3. Injected child crash (fault_mode=1): parent survives cleanly
    match dicom::decode_frame_sandboxed(dcm_path, 0, 5000, 1) {{
        Ok(_) => return 25,
        Err(e) => {{
            if e.code != -8 || e.op != "SANDBOX_CHILD_CRASHED" {{ return 26; }}
        }},
    }}
    // 4. Unauthorized file access inside child sandbox (fault_mode=2): denied
    match dicom::decode_frame_sandboxed(dcm_path, 0, 5000, 2) {{
        Ok(_) => return 27,
        Err(e) => {{
            if e.code != -8 || e.op != "SANDBOX_ACCESS_DENIED" {{ return 28; }}
        }},
    }}
    // 5. Child hang timeout (fault_mode=3): SIGKILL recovery
    match dicom::decode_frame_sandboxed(dcm_path, 0, 120, 3) {{
        Ok(_) => return 29,
        Err(e) => {{
            if e.code != -8 || e.op != "SANDBOX_TIMEOUT" {{ return 30; }}
        }},
    }}

    // 6. CL-68 deterministic CPU kernels
    let mean = match dicom::det_roi_mean_hu(f0.pixel_hex, false, 0.7, -1024.3) {{
        Err(_) => return 31,
        Ok(v) => v,
    }};
    let dist = match dicom::det_distance3_mm(1.1, 2.2, 3.3, 4.7, 6.9, 15.1) {{
        Err(_) => return 32,
        Ok(v) => v,
    }};
    io::println(f"BACKEND={{dicom::backend_name()}}");
    io::println(f"CHILD_PID={{f0.child_pid}}");
    io::println(f"MEAN={{mean}}");
    io::println(f"DIST={{dist}}");
    return 0;
}}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            src = tmpdir / "cl75_cl68.sal"
            src.write_text(salus_prog, encoding="utf-8")
            dcm_path = tmpdir / "frames.dcm"

            configs = [
                ("standalone-debug", []),
                ("standalone-release", ["--release"]),
            ]
            stamp = ROOT / ".salus-build/kcenon-build/.salus_build_stamp.json"
            if stamp.is_file():
                configs.append(("kcenon-release", ["--backend", "kcenon", "--release"]))

            seen_means = set()
            seen_dists = set()
            for label, extra in configs:
                with self.subTest(config=label):
                    out_bin = tmpdir / f"bin_{label}"
                    build = subprocess.run(
                        [str(BINARY), "build", *extra, "-o", str(out_bin), str(src)],
                        capture_output=True, text=True, timeout=90,
                    )
                    self.assertEqual(build.returncode, 0, f"{label} build failed:\n{build.stderr}")
                    proc = subprocess.Popen(
                        [str(out_bin), str(dcm_path)],
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                    )
                    parent_pid = proc.pid
                    out, err = proc.communicate(timeout=30)
                    self.assertEqual(proc.returncode, 0, f"{label} rc={proc.returncode} out={out} err={err}")
                    kv = dict(line.split("=", 1) for line in out.splitlines() if "=" in line)
                    self.assertNotEqual(int(kv["CHILD_PID"]), parent_pid)
                    mean_val = float(kv["MEAN"])
                    dist_val = float(kv["DIST"])
                    self.assertEqual(
                        struct.pack("<d", mean_val),
                        struct.pack("<d", expected_mean),
                        f"{label} mean ULP mismatch: {mean_val!r} vs {expected_mean!r}",
                    )
                    self.assertEqual(
                        struct.pack("<d", dist_val),
                        struct.pack("<d", expected_dist),
                        f"{label} dist ULP mismatch: {dist_val!r} vs {expected_dist!r}",
                    )
                    seen_means.add(struct.pack("<d", mean_val))
                    seen_dists.add(struct.pack("<d", dist_val))
            self.assertEqual(len(seen_means), 1)
            self.assertEqual(len(seen_dists), 1)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
