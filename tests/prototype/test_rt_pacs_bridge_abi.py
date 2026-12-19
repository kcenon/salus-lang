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
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj = tmpdir / "pacs_bridge_shim.o"
            comp = subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", "-c", str(SHIM_C), "-o", str(shim_obj)],
                capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(comp.returncode, 0, f"pacs shim compile failed:\n{comp.stderr}")

            src = tmpdir / "pacs_app.sal"
            out = tmpdir / "pacs_app"
            src.write_text(PACS_PROGRAM, encoding="utf-8")
            build = subprocess.run(
                [str(BINARY), "build", "--link-arg", str(shim_obj), "-o", str(out), str(src)],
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


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
