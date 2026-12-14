"""Cross-backend differential parity tests: standalone C99 vs kcenon C++20 live-link (K-10)."""

from __future__ import annotations

import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler/prototype/build/salus"

PARITY_PROGRAM = r'''
module backend.parity;

extern "C" {
    fn salus_rt_bytes_new(max_bytes: i32) -> i32;
    fn salus_rt_bytes_mllp_encode(h: i32, payload: str) -> i32;
    fn salus_rt_bytes_mllp_validate(h: i32) -> i32;
    fn salus_rt_bytes_mllp_decode(h: i32) -> str;
    fn salus_rt_bytes_dicom_pdu_encode(h: i32, pdu_type: i32, payload: str) -> i32;
    fn salus_rt_bytes_dicom_pdu_type(h: i32) -> i32;
    fn salus_rt_bytes_dicom_pdu_payload_len(h: i32) -> i32;
    fn salus_rt_bytes_free(h: i32) -> i32;

    fn salus_rt_dicom_new() -> i32;
    fn salus_rt_bridge_hl7_orm_to_mwl(hl7: str, dst: i32) -> i32;
    fn salus_rt_dicom_get_tag(h: i32, tag: str) -> str;
    fn salus_rt_dicom_deidentify_ps315(h: i32) -> i32;
    fn salus_rt_dicom_free(h: i32) -> i32;

    fn salus_rt_pool_create(workers: i32) -> i32;
    fn salus_rt_pool_run_i32(h: i32, prio: i32, payload: i32, iters: i32) -> i32;
    fn salus_rt_pool_destroy(h: i32) -> i32;
}

fn main() {
    #[safety("C ABI parity verification across standalone and kcenon backends")]
    unsafe {
    // 1. MLLP & DICOM PDU framing parity
    let fh: i32 = salus_rt_bytes_new(2048);
    let hl7: str = "MSH|^~\\&|HIS|HOSP|RIS|PACS|20261213||ORM^O01|M1|P|2.5\rPID|1||P100||DOE^JOHN^Q^JR^DR\rOBR|1||ACC-100|CT";
    let enc_len: i32 = salus_rt_bytes_mllp_encode(fh, hl7);
    let val_rc: i32 = salus_rt_bytes_mllp_validate(fh);
    let dec: str = salus_rt_bytes_mllp_decode(fh);
    io::println(enc_len);
    io::println(val_rc);
    io::println(dec == hl7);

    let pdu_len: i32 = salus_rt_bytes_dicom_pdu_encode(fh, 4, "DICOM-PAYLOAD");
    io::println(pdu_len);
    io::println(salus_rt_bytes_dicom_pdu_type(fh));
    io::println(salus_rt_bytes_dicom_pdu_payload_len(fh));
    io::println(salus_rt_bytes_free(fh));
    // Stale handle must return negative status identically
    io::println(salus_rt_bytes_mllp_validate(fh) < 0);

    // 2. HL7 ORM -> DICOM MWL + fail-closed PN validation + PS3.15 deidentification parity
    let ds: i32 = salus_rt_dicom_new();
    io::println(salus_rt_bridge_hl7_orm_to_mwl(hl7, ds));
    io::println(salus_rt_dicom_get_tag(ds, "00100010"));
    io::println(salus_rt_dicom_get_tag(ds, "00100020"));
    io::println(salus_rt_dicom_get_tag(ds, "00080050"));

    // Fail-closed negative check: '=' in PN component must fail on both backends
    let bad_pn: str = "MSH|^~\\&|HIS|HOSP|RIS|PACS|20261213||ORM^O01|M2|P|2.5\rPID|1||P200||DOE=X^JOHN\rOBR|1||ACC-200|CT";
    io::println(salus_rt_bridge_hl7_orm_to_mwl(bad_pn, ds) < 0);

    io::println(salus_rt_dicom_deidentify_ps315(ds));
    io::println(salus_rt_dicom_free(ds));

    // 3. Thread pool parity
    let ph: i32 = salus_rt_pool_create(2);
    io::println(salus_rt_pool_run_i32(ph, 1, 7, 5) >= 0);
    io::println(salus_rt_pool_destroy(ph));
    io::println("SALUS_BACKEND_PARITY_OK");
    }
}
'''


class C99VsKcenonParityTests(unittest.TestCase):
    def _build_and_run_standalone(self, sal_path: Path, out_bin: Path) -> subprocess.CompletedProcess[str]:
        with tempfile.TemporaryDirectory() as obj_dir:
            objs = []
            for shim in ("framing_shim.c", "pacs_bridge_shim.c"):
                obj = Path(obj_dir) / (shim + ".o")
                subprocess.run(
                    ["cc", "-std=c99", "-O2", "-I", str(ROOT / "runtime/abi"), "-c",
                     str(ROOT / "stdlib/salus" / shim), "-o", str(obj)],
                    check=True,
                )
                objs.append(str(obj))
            cmd = [str(SALUS), "build", "-o", str(out_bin)]
            for o in objs:
                cmd.extend(["--link-arg", o])
            cmd.extend(["--link-arg", "-lpthread", str(sal_path)])
            subprocess.run(cmd, check=True, capture_output=True, text=True)
            return subprocess.run([str(out_bin)], capture_output=True, text=True, check=True)

    def _build_and_run_kcenon(self, sal_path: Path, out_bin: Path) -> subprocess.CompletedProcess[str]:
        deps = subprocess.run(
            [sys.executable, "-B", str(ROOT / "tools/kcenon_deps.py"),
             "--build", "--cached", "--adapter", "pool,container,pacs", "--emit-link-args"],
            capture_output=True, text=True, check=True,
        )
        flags = [ln.strip() for ln in deps.stdout.splitlines() if ln.strip()]
        cmd = [str(SALUS), "build", "-o", str(out_bin)]
        for f in flags:
            cmd.extend(["--link-arg", f])
        cmd.append(str(sal_path))
        subprocess.run(cmd, check=True, capture_output=True, text=True)
        return subprocess.run([str(out_bin)], capture_output=True, text=True, check=True)

    def test_standalone_c99_vs_kcenon_parity(self) -> None:
        if not SALUS.is_file():
            self.skipTest(f"salus binary not built at {SALUS}")
        with tempfile.TemporaryDirectory() as tmp:
            sal_path = Path(tmp) / "parity.sal"
            sal_path.write_text(PARITY_PROGRAM, encoding="utf-8")

            c99_res = self._build_and_run_standalone(sal_path, Path(tmp) / "parity_c99")
            self.assertIn("SALUS_BACKEND_PARITY_OK", c99_res.stdout)
            self.assertEqual(c99_res.stderr, "")

            if os.environ.get("SALUS_TEST_KCENON_LIVE") == "1":
                kcenon_res = self._build_and_run_kcenon(sal_path, Path(tmp) / "parity_kcenon")
                self.assertEqual(c99_res.returncode, kcenon_res.returncode)
                self.assertEqual(c99_res.stdout, kcenon_res.stdout)
                self.assertEqual(c99_res.stderr, kcenon_res.stderr)

    def test_sqlite_cross_backend_on_disk_schema_interop(self) -> None:
        """N10-L6: standalone sqlite_shim.c and kcenon::database share identical on-disk schema."""
        if not SALUS.is_file():
            self.skipTest(f"salus binary not built at {SALUS}")
        if os.environ.get("SALUS_TEST_KCENON_LIVE") != "1":
            self.skipTest("SALUS_TEST_KCENON_LIVE != 1")

        writer_sal = r'''
module db.interop.writer;
import salus.db;
import salus.env;

export fn main() -> i32 {
    let db_path: str = env::arg(0);
    let h: i32 = db::open_wal(db_path);
    if h < 1 { return 10; }
    if db::put(h, "patient:1", "Kim", 1700000001) != 0 { return 11; }
    if db::begin(h) != 0 { return 12; }
    if db::journal_append(h, "job-done", "ADT^A01", 1700000002) != 1 { return 13; }
    if db::journal_mark_done(h, "job-done") != 0 { return 14; }
    if db::journal_append(h, "job-pend", "ADT^A08", 1700000003) != 1 { return 15; }
    if db::journal_mark_done(h, "job-missing") != -5 { return 16; }
    if db::commit(h) != 0 { return 17; }
    if db::close(h) != 0 { return 18; }
    io::println("WRITER_OK");
    return 0;
}
'''
        reader_sal = r'''
module db.interop.reader;
import salus.db;
import salus.env;

export fn main() -> i32 {
    let db_path: str = env::arg(0);
    let h: i32 = db::open_wal(db_path);
    if h < 1 { return 20; }
    if db::get(h, "patient:1") != "Kim" { return 21; }
    if db::count(h) != 1 { return 22; }
    if db::journal_state(h, "job-done") != db::journal_done() { return 23; }
    if db::journal_state(h, "job-pend") != db::journal_pending() { return 24; }
    if db::journal_pending_count(h) != 1 { return 25; }
    if db::journal_done_count(h) != 1 { return 26; }
    if db::journal_mark_done(h, "job-missing") != -5 { return 27; }
    if db::close(h) != 0 { return 28; }
    io::println("READER_OK");
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            db_path = tdir / "interop.db"
            w_sal = tdir / "writer.sal"
            r_sal = tdir / "reader.sal"
            w_bin = tdir / "writer_c99"
            r_bin = tdir / "reader_kcenon"
            w_sal.write_text(writer_sal, encoding="utf-8")
            r_sal.write_text(reader_sal, encoding="utf-8")

            shim_obj = tdir / "sqlite_shim.o"
            subprocess.run(
                ["cc", "-std=c99", "-O2", "-I", str(ROOT / "runtime/abi"), "-c",
                 str(ROOT / "stdlib/salus/sqlite_shim.c"), "-o", str(shim_obj)],
                check=True,
            )
            subprocess.run(
                [str(SALUS), "build", "-o", str(w_bin), "--link-arg", str(shim_obj),
                 "--link-lib", "sqlite3", str(w_sal)],
                check=True, capture_output=True, text=True,
            )
            deps = subprocess.run(
                [sys.executable, "-B", str(ROOT / "tools/kcenon_deps.py"),
                 "--build", "--cached", "--adapter", "database", "--emit-link-args"],
                capture_output=True, text=True, check=True,
            )
            flags = [ln.strip() for ln in deps.stdout.splitlines() if ln.strip()]
            cmd = [str(SALUS), "build", "-o", str(r_bin)]
            for f in flags:
                cmd.extend(["--link-arg", f])
            cmd.append(str(r_sal))
            subprocess.run(cmd, check=True, capture_output=True, text=True)

            w_res = subprocess.run([str(w_bin), str(db_path)], capture_output=True, text=True, check=True)
            self.assertIn("WRITER_OK", w_res.stdout)
            r_res = subprocess.run([str(r_bin), str(db_path)], capture_output=True, text=True, check=True)
            self.assertIn("READER_OK", r_res.stdout)


if __name__ == "__main__":
    unittest.main()
