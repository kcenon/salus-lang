"""Tests for Unit M5 (#223): salus.codec, salus.datetime, and deadline-bounded poll/timeout worker pattern."""
from __future__ import annotations

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler/prototype/build/salus"


class StdlibCodecDatetimeWorkerTests(unittest.TestCase):
    def test_codec_and_datetime_three_engines(self) -> None:
        src = """\
module codec_dt_test;

import salus.codec;
import salus.datetime;

fn main() -> i32 {
    if codec::hex_encode_u32(0xDEADBEEF) != "deadbeef" { return 1; }
    if codec::pack_be32(0x01, 0x02, 0x03, 0x04) != 0x01020304 { return 2; }

    // RFC 4648 Base64 vectors: "Man" -> "TWFu", "Ma" -> "TWE=", "M" -> "TQ=="
    var man = Vec::<u32>::new();
    man.push(77);
    man.push(97);
    man.push(110);
    if codec::base64_encode_bytes(&man) != "TWFu" { return 3; }
    if codec::hex_encode_bytes(&man) != "4d616e" { return 4; }

    var ma = Vec::<u32>::new();
    ma.push(77);
    ma.push(97);
    if codec::base64_encode_bytes(&ma) != "TWE=" { return 5; }

    var m_only = Vec::<u32>::new();
    m_only.push(77);
    if codec::base64_encode_bytes(&m_only) != "TQ==" { return 6; }

    // IEEE 802.3 CRC-32 of "123456789" == 0xCBF43926
    var digits = Vec::<u32>::new();
    var d: u32 = 49;
    while d <= 57 {
        digits.push(d);
        d += 1;
    }
    let crc: u32 = codec::crc32_bytes(&digits);
    if crc != 0xCBF43926 { return 7; }
    if codec::hex_encode_u32(crc) != "cbf43926" { return 8; }

    // Datetime calculations & DICOM DA/TM conversions
    if !datetime::is_leap_year(2024) { return 9; }
    if datetime::is_leap_year(2026) { return 10; }
    if datetime::days_in_month(2024, 2) != 29 { return 11; }
    if datetime::days_in_month(2026, 2) != 28 { return 12; }
    if datetime::days_from_civil(1970, 1, 1) != 0 { return 13; }
    if datetime::unix_ms(2026, 4, 17, 14, 30, 5) != 1776436205000 { return 14; }
    if datetime::format_iso8601(2026, 4, 17, 14, 30, 5) != "2026-04-17T14:30:05Z" { return 15; }
    if datetime::format_dicom_da(2026, 4, 17) != "20260417" { return 16; }
    if datetime::format_dicom_tm(14, 30, 5) != "143005" { return 17; }
    if datetime::iso_date_to_dicom_da("2026-04-17") != "20260417" { return 18; }
    if datetime::iso_time_to_dicom_tm("14:30:05Z") != "143005" { return 19; }
    if datetime::iso_datetime_to_unix_ms("2026-04-17T14:30:05Z") != 1776436205000 { return 20; }
    io::println("ok");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            prog = tmp_path / "codec_dt.sal"
            exe = tmp_path / "codec_dt"
            prog.write_text(src, encoding="utf-8")

            for engine in ("ast", "mir"):
                res = subprocess.run([str(SALUS), "run", "--engine", engine, str(prog)], capture_output=True, text=True)
                self.assertEqual(res.returncode, 0, f"{engine} failed (rc={res.returncode}):\n{res.stderr}")
                self.assertEqual(res.stdout.strip(), "ok", f"{engine} did not pass all checks")

            bld = subprocess.run([str(SALUS), "build", "-o", str(exe), str(prog)], capture_output=True, text=True)
            self.assertEqual(bld.returncode, 0, f"build failed:\n{bld.stderr}")
            nat = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(nat.returncode, 0, f"native failed (rc={nat.returncode}):\n{nat.stderr}")
            self.assertEqual(nat.stdout.strip(), "ok", "native did not pass all checks")

    def test_deadline_poll_worker_pattern_native(self) -> None:
        src = """\
module poll_worker;

import salus.pool;
import salus.framing;
import salus.codec;
import salus.datetime;

fn main() -> i32 {
    let p: i32 = pool::create(2);
    if p < 0 { return 1; }

    let buf: i32 = framing::new_buf(4096);
    if buf < 0 { return 2; }

    let da: str = datetime::format_dicom_da(2026, 4, 17);
    let tm: str = datetime::format_dicom_tm(9, 5, 3);
    let hl7: str = f"MSH|^~\\\\&|SALUS|ICU|PACS|HOSP|{da}{tm}||ORM^O01|1|P|2.5";
    if framing::mllp_encode(buf, hl7) <= 0 { return 3; }
    if framing::mllp_validate(buf) != 0 { return 4; }

    // Non-blocking deadline-bounded worker poll loop
    let start_ms: i64 = time::monotonic_ms();
    let deadline_ms: i64 = start_ms + 2000;
    var completed: i32 = 0;
    var timed_out: bool = false;
    while completed < 4 {
        if time::monotonic_ms() >= deadline_ms {
            timed_out = true;
            break;
        }
        let r: i32 = pool::run_i32(p, pool::prio_high(), completed + 1, 50);
        if r <= 0 { return 5; }
        completed += 1;
    }
    if timed_out { return 6; }
    if pool::claims(p) < 4 { return 7; }

    var header_bytes = Vec::<u32>::new();
    header_bytes.push(0x0B);
    header_bytes.push(0x4D);
    header_bytes.push(0x53);
    header_bytes.push(0x48);
    let checksum: str = codec::hex_encode_u32(codec::crc32_bytes(&header_bytes));
    if text::byte_len(checksum) != 8 { return 8; }

    let _ = framing::free_buf(buf);
    let _ = pool::destroy(p);
    io::println(f"ok:{da}:{tm}:{checksum}");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            prog = tmp_path / "poll_worker.sal"
            exe = tmp_path / "poll_worker"
            prog.write_text(src, encoding="utf-8")

            bld = subprocess.run([str(SALUS), "build", "-o", str(exe), str(prog)], capture_output=True, text=True)
            self.assertEqual(bld.returncode, 0, f"build failed:\n{bld.stderr}")
            nat = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(nat.returncode, 0, f"native failed (rc={nat.returncode}):\n{nat.stderr}")
            self.assertTrue(nat.stdout.strip().startswith("ok:20260417:090503:"), f"unexpected output: {nat.stdout}")


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        SALUS = Path(sys.argv.pop(1)).resolve()
    unittest.main()
