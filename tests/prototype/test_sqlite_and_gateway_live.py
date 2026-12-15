"""End-to-end tests for live TCP MLLP/JSON hospital gateway (3 engines) and native SQLite3 WAL bridge."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
SQLITE_SHIM = ROOT / "stdlib/salus/sqlite_shim.c"


LIVE_GATEWAY_PROGRAM = """module live_hospital_gateway;

import salus.env;
import salus.fs;
import salus.json;
import salus.net;

export fn main() {
    let work = env::arg(0);
    let cfg_path = f"{work}/gateway_cfg.json";
    let cfg_json = "{\\"ae\\":\\"SALUS_GW\\",\\"bind\\":\\"127.0.0.1\\",\\"timeout_ms\\":2000}";
    let _ = fs::write_text(cfg_path, cfg_json);
    let cfg = fs::read_text(cfg_path, 512);
    let ae = json::get_str(cfg, "ae");
    let bind_host = json::get_str(cfg, "bind");
    let timeout_ms: i32 = 2000;

    let _ = fs::mkdir_all(f"{work}/quarantine");
    let dedup = map::new();

    let listener = net::listen(bind_host, 0);
    let port = net::port(listener);
    let client = net::connect("localhost", port, timeout_ms);
    let server = net::accept(listener, timeout_ms);

    let hl7_msg = "MSH|^~\\\\&|HIS|HOSP|SALUS|GW|20261211||ADT^A01|MSG-9001|P|2.5.1";
    let frame = bytes::from_text(hl7_msg, 256);
    let _ = net::write(client, frame, timeout_ms);

    let incoming = bytes::new(256);
    let n = net::read(server, incoming, text::byte_len(hl7_msg), timeout_ms);
    let raw = text::trim(bytes::to_text(incoming));
    let is_msh = text::starts_with(raw, "MSH|");
    let msg_type = text::field(raw, "|", 8);
    let ctrl_id = text::field(raw, "|", 9);

    let seen_before = map::has(dedup, ctrl_id);
    map::set(dedup, ctrl_id, msg_type);
    let q_path = f"{work}/quarantine/{ctrl_id}.hl7";
    let _ = fs::write_text(q_path, raw);
    let audit_line = bytes::from_text(f"{{\\"ae\\":\\"{ae}\\",\\"ctrl\\":\\"{ctrl_id}\\",\\"type\\":\\"{msg_type}\\"}}\\n", 256);
    let _ = file::append(f"{work}/audit.ndjson", audit_line);

    let ack = f"MSA|AA|{ctrl_id}";
    let ack_bytes = bytes::from_text(ack, 128);
    let _ = net::write(server, ack_bytes, timeout_ms);

    let ack_buf = bytes::new(128);
    let ack_n = net::read(client, ack_buf, text::byte_len(ack), timeout_ms);
    let ack_text = bytes::to_text(ack_buf);

    io::println(f"recv_n={n} is_msh={is_msh} type={msg_type} ctrl={ctrl_id}");
    io::println(f"dedup_before={seen_before} dedup_after={map::has(dedup, ctrl_id)}");
    io::println(f"quarantined={fs::exists(q_path)} audit_exists={fs::exists(f"{work}/audit.ndjson")}");
    io::println(f"ack_n={ack_n} ack={ack_text}");
    map::drop(dedup);
}
"""

SQLITE_JOURNAL_PROGRAM = """module sqlite_wal_journal;

import salus.db;
import salus.env;

export fn main() {
    let mode = env::arg(0);
    let db_path = env::arg(1);
    let h = db::open_wal(db_path);
    assert(h > 0);
    if mode == "write" {
        let ts = time::now_unix_ms();
        let stored = db::put(h, "MSG-9001", "STORED_AND_REGISTERED", ts);
        assert(stored == 0);
        let quarantined = db::put(h, "MSG-9002", "QUARANTINED_ORDER_MISSING", ts);
        assert(quarantined == 0);
        io::println(f"written count={db::count(h)}");
    } else {
        let v1 = db::get(h, "MSG-9001");
        let v2 = db::get(h, "MSG-9002");
        let v3 = db::get(h, "MISSING");
        io::println(f"reopened count={db::count(h)} v1={v1} v2={v2} v3={v3}");
    }
    let closed = db::close(h);
    assert(closed == 0);
}
"""


class SqliteAndLiveGatewayTest(unittest.TestCase):
    EXPECTED_GW = (
        "recv_n=61 is_msh=true type=ADT^A01 ctrl=MSG-9001\n"
        "dedup_before=0 dedup_after=1\n"
        "quarantined=true audit_exists=true\n"
        "ack_n=15 ack=MSA|AA|MSG-9001\n"
    )

    def test_three_engines_live_hospital_gateway(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            src = tmp_path / "gateway.sal"
            src.write_text(LIVE_GATEWAY_PROGRAM, encoding="utf-8")

            for engine in ("ast", "mir"):
                work = tmp_path / f"gw_{engine}"
                work.mkdir()
                res = subprocess.run(
                    [str(BINARY), "run", "--engine", engine, str(src), "--", str(work)],
                    cwd=ROOT, text=True, capture_output=True, check=False,
                )
                self.assertEqual(res.returncode, 0, res.stderr)
                self.assertEqual(res.stdout, self.EXPECTED_GW)

            exe = tmp_path / "gateway_native"
            built = subprocess.run(
                [str(BINARY), "build", "-o", str(exe), str(src)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(built.returncode, 0, built.stderr)
            nat_work = tmp_path / "gw_native"
            nat_work.mkdir()
            nat = subprocess.run(
                [str(exe), str(nat_work)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(nat.returncode, 0, nat.stderr)
            self.assertEqual(nat.stdout, self.EXPECTED_GW)

    def test_contract_cannot_call_sqlite_ffi(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "effect.sal"
            src.write_text('module effect;\nimport salus.db;\nfn main() { assert(db::close(0) == 0); }\n',
                           encoding="utf-8")
            result = subprocess.run([str(BINARY), "check", str(src)], cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn('[E_TYPE] contract predicate calls `close`, which can call extern "C" FFI', result.stderr)

    def test_native_sqlite_wal_persistence_across_restarts(self):
        cc = shutil.which("cc") or shutil.which("clang")
        ar = shutil.which("ar")
        if not cc or not ar:
            self.skipTest("cc or ar not available")

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            o_file = tmp_path / "sqlite_shim.o"
            a_file = tmp_path / "libsqlite_shim.a"
            header = subprocess.run([cc, "-E", "-x", "c", "-"], input="#include <sqlite3.h>\n",
                                    capture_output=True, text=True)
            if header.returncode != 0:
                self.skipTest("sqlite3 development headers unavailable: " + header.stderr.strip())
            comp = subprocess.run(
                [cc, "-c", "-O2", str(SQLITE_SHIM), "-o", str(o_file)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(comp.returncode, 0, comp.stderr)
            arch = subprocess.run(
                [ar, "rcs", str(a_file), str(o_file)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(arch.returncode, 0, arch.stderr)

            src = tmp_path / "journal.sal"
            src.write_text(SQLITE_JOURNAL_PROGRAM, encoding="utf-8")
            exe = tmp_path / "journal_native"
            built = subprocess.run(
                [str(BINARY), "build", "--link-arg", str(a_file), "--link-lib", "sqlite3",
                 "-o", str(exe), str(src)],
                cwd=ROOT, capture_output=True, text=True, check=False,
            )
            self.assertEqual(built.returncode, 0, built.stderr)

            db_path = tmp_path / "workflow.sqlite3"
            run1 = subprocess.run(
                [str(exe), "write", str(db_path)],
                cwd=ROOT, capture_output=True, text=True, check=False,
            )
            self.assertEqual(run1.returncode, 0, run1.stderr)
            self.assertEqual(run1.stdout, "written count=2\n")

            run2 = subprocess.run(
                [str(exe), "read", str(db_path)],
                cwd=ROOT, capture_output=True, text=True, check=False,
            )
            self.assertEqual(run2.returncode, 0, run2.stderr)
            self.assertEqual(
                run2.stdout,
                "reopened count=2 v1=STORED_AND_REGISTERED v2=QUARANTINED_ORDER_MISSING v3=\n",
            )


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
