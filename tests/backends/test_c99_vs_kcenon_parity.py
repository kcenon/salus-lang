"""Cross-backend differential parity tests: standalone C99 vs kcenon C++20 live-link (K-10)."""

from __future__ import annotations

import importlib.util
import os
import socket
import sqlite3
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))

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
    fn salus_rt_dicom_set_tag(h: i32, tag: str, vr: str, val: str) -> i32;
    fn salus_rt_dicom_get_tag(h: i32, tag: str) -> str;
    fn salus_rt_dicom_deidentify_ps315(h: i32) -> i32;
    fn salus_rt_dicom_free(h: i32) -> i32;

    fn salus_rt_pool_create(workers: i32) -> i32;
    fn salus_rt_pool_queued_count(h: i32) -> i32;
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

    io::println(salus_rt_dicom_deidentify_ps315(ds) < 0);
    io::println(salus_rt_dicom_set_tag(ds, "00280301", "CS", "NO"));
    io::println(salus_rt_dicom_deidentify_ps315(ds));
    io::println(salus_rt_dicom_free(ds));

    // 3. Thread pool parity
    let ph: i32 = salus_rt_pool_create(2);
    io::println(salus_rt_pool_queued_count(ph));
    io::println(salus_rt_pool_run_i32(ph, 1, 7, 5) >= 0);
    io::println(salus_rt_pool_destroy(ph));
    io::println("SALUS_BACKEND_PARITY_OK");
    }
}
'''


class C99VsKcenonParityTests(unittest.TestCase):
    def setUp(self) -> None:
        if "SALUS_BIN" in os.environ:
            self.assertTrue(SALUS.is_file() and os.access(SALUS, os.X_OK), f"invalid SALUS_BIN: {SALUS}")
        elif not SALUS.is_file():
            self.skipTest(f"salus binary not built at {SALUS}")

    def _pacs_helpers(self):
        spec = importlib.util.spec_from_file_location(
            "salus_pacs_test_helpers",
            str(ROOT / "tests/prototype/test_rt_pacs_bridge_abi.py"),
        )
        assert spec and spec.loader
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        return mod

    def _build_and_run_standalone(self, sal_path: Path, out_bin: Path, args: list[str] | None = None) -> subprocess.CompletedProcess[str]:
        helpers = self._pacs_helpers()
        ssl_flags = helpers.find_openssl_flags()
        if ssl_flags:
            cflags, ldflags = ssl_flags
        else:
            cflags, ldflags = ["-DSALUS_PACS_NO_TLS=1"], []
        with tempfile.TemporaryDirectory() as obj_dir:
            objs = []
            for shim in ("framing_shim.c", "pacs_bridge_shim.c"):
                obj = Path(obj_dir) / (shim + ".o")
                extra_c = cflags if shim == "pacs_bridge_shim.c" else []
                subprocess.run(
                    ["cc", "-std=c99", "-O2", "-I", str(ROOT / "runtime/abi"), *extra_c, "-c",
                     str(ROOT / "stdlib/salus" / shim), "-o", str(obj)],
                    check=True,
                )
                objs.append(str(obj))
            cmd = [str(SALUS), "build", "-o", str(out_bin)]
            for o in objs:
                cmd.extend(["--link-arg", o])
            for lf in ldflags:
                cmd.extend(["--link-arg", lf])
            cmd.extend(["--link-arg", "-lpthread", str(sal_path)])
            subprocess.run(cmd, check=True, capture_output=True, text=True)
            return subprocess.run([str(out_bin), *(args or [])], capture_output=True, text=True, check=True)

    def _build_and_run_kcenon(self, sal_path: Path, out_bin: Path, args: list[str] | None = None) -> subprocess.CompletedProcess[str]:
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
        return subprocess.run([str(out_bin), *(args or [])], capture_output=True, text=True, check=True)

    def test_standalone_c99_vs_kcenon_parity(self) -> None:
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
    if db::put(h, "empty_kv", "", 1700000001) != 0 { return 19; }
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
    if db::count(h) != 2 { return 22; }
    if db::journal_state(h, "job-done") != db::journal_done() { return 23; }
    if db::journal_state(h, "job-pend") != db::journal_pending() { return 24; }
    if db::journal_pending_count(h) != 1 { return 25; }
    if db::journal_done_count(h) != 1 { return 26; }
    if db::journal_mark_done(h, "job-missing") != -5 { return 27; }
    if db::journal_state(h, "job-bogus-state") != 0 { return 29; }
    if db::journal_state(h, "job-text-hex") != 0 { return 31; }
    if db::journal_state(h, "job-text-pfx") != 0 { return 32; }
    if db::journal_state(h, "job-float") != 0 { return 33; }
    if db::journal_state(h, "job-blob") != 0 { return 34; }
    if db::journal_state(h, "job-i64-trunc") != 0 { return 35; }
    if db::journal_pending_count(h) != 1 { return 36; }
    if db::journal_done_count(h) != 1 { return 37; }
    match db::get_checked(h, "patient:1") {
        Ok(o) => match o { Some(v) => { if v != "Kim" { return 38; } }, None => { return 39; } },
        Err(_) => { return 40; },
    }
    match db::get_checked(h, "empty_kv") {
        Ok(o) => match o { Some(v) => { if v != "" { return 41; } }, None => { return 42; } },
        Err(_) => { return 43; },
    }
    match db::get_checked(h, "missing-key") {
        Ok(o) => match o { Some(_) => { return 44; }, None => {} },
        Err(_) => { return 45; },
    }
    match db::journal_list_pending(h) {
        Ok(items) => {
            if items.len() != 1 || items[0].key != "job-pend" || items[0].payload != "ADT^A08" {
                return 46;
            }
        },
        Err(_) => { return 47; },
    }
    match db::journal_list_pending_keys(h) {
        Ok(keys) => {
            if keys.len() != 1 || keys[0] != "job-pend" { return 48; }
        },
        Err(_) => { return 49; },
    }
    if db::rollback(h) != -4 { return 30; }
    if db::close(h) != 0 { return 28; }
    match db::get_checked(h, "patient:1") {
        Ok(_) => { return 50; },
        Err(e) => { if e.code >= 0 { return 51; } },
    }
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
            # Inject an out-of-range workflow_journal.state (99) and verify WAL mode on disk.
            conn = sqlite3.connect(str(db_path))
            try:
                mode = conn.execute("PRAGMA journal_mode;").fetchone()[0]
                self.assertEqual(str(mode).lower(), "wal")
                conn.execute(
                    "INSERT INTO workflow_journal (idempotency_key, payload, state, ts) VALUES (?, ?, ?, ?);",
                    ("job-bogus-state", "x", 99, 1700000004),
                )
                conn.execute(
                    "INSERT INTO workflow_journal (idempotency_key, payload, state, ts) VALUES "
                    "('job-text-hex', 'x', '0x1', 1700000005),"
                    "('job-text-pfx', 'x', '1abc', 1700000005),"
                    "('job-float', 'x', 1.9, 1700000005),"
                    "('job-blob', 'x', X'31', 1700000005),"
                    "('job-i64-trunc', 'x', 4294967297, 1700000005);"
                )
                conn.commit()
            finally:
                conn.close()
            r_res = subprocess.run([str(r_bin), str(db_path)], capture_output=True, text=True, check=True)
            self.assertIn("READER_OK", r_res.stdout)
            if os.name == "posix":
                self.assertEqual(db_path.stat().st_mode & 0o777, 0o600)

    def test_tls_listen_and_slow_drip_deadline_parity(self) -> None:
        """N11-L1 + N11-L3: slow-drip mid-record TLS deadline & tls_listen parity across standalone and kcenon."""
        if os.environ.get("SALUS_TEST_KCENON_LIVE") != "1":
            self.skipTest("SALUS_TEST_KCENON_LIVE != 1")
        if os.environ.get("SALUS_TEST_KCENON_SKIP_NETWORK", "").strip() == "1":
            self.skipTest("SALUS_TEST_KCENON_SKIP_NETWORK == 1")

        spec = importlib.util.spec_from_file_location(
            "salus_tls_test_helpers",
            str(ROOT / "tests/prototype/test_rt_tls_http_abi.py"),
        )
        assert spec and spec.loader
        helpers = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(helpers)
        cc = helpers.find_cc()
        ssl_flags = helpers.find_openssl_flags()
        if not cc or not ssl_flags:
            self.skipTest("OpenSSL 3 development headers or C compiler not found")
        cflags, ldflags = ssl_flags

        drip_server_c = r"""
#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/ssl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(int argc, char** argv) {
    if (argc < 5) return 2;
    signal(SIGPIPE, SIG_IGN);
    SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
    if (!ctx) return 3;
    SSL_CTX_set_min_proto_version(ctx, TLS1_3_VERSION);
    if (SSL_CTX_use_certificate_chain_file(ctx, argv[1]) != 1 ||
        SSL_CTX_use_PrivateKey_file(ctx, argv[2], SSL_FILETYPE_PEM) != 1 ||
        SSL_CTX_load_verify_locations(ctx, argv[3], NULL) != 1) return 4;
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, NULL);

    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) return 5;
    int yes = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(lfd, (struct sockaddr*)&addr, sizeof(addr)) != 0 || listen(lfd, 8) != 0) return 6;
    socklen_t alen = sizeof(addr);
    if (getsockname(lfd, (struct sockaddr*)&addr, &alen) != 0) return 7;
    FILE* pf = fopen(argv[4], "w");
    if (!pf) return 8;
    fprintf(pf, "%d\n", (int)ntohs(addr.sin_port));
    fclose(pf);

    for (int c = 0; c < 2; ++c) {
        int cfd = accept(lfd, NULL, NULL);
        if (cfd < 0) return 9 + c;
        SSL* ssl = SSL_new(ctx);
        SSL_set_fd(ssl, cfd);
        if (SSL_accept(ssl) == 1) {
            const unsigned char hdr[5] = {0x17, 0x03, 0x03, 0x02, 0x00};
            if (send(cfd, hdr, sizeof(hdr), 0) == (ssize_t)sizeof(hdr)) {
                const unsigned char b = 0xAA;
                for (int i = 0; i < 35; ++i) {
                    usleep(35000);
                    if (send(cfd, &b, 1, 0) <= 0) break;
                }
            }
        }
        SSL_free(ssl);
        close(cfd);
    }
    close(lfd);
    SSL_CTX_free(ctx);
    return 0;
}
"""
        client_sal = r"""module tls.parity.drip;
import salus.tls;
import salus.env;

export fn main() -> i32 {
    let port: i32 = text::parse_i32(env::arg(0));
    let ca: str = env::arg(1);
    let cert: str = env::arg(2);
    let key: str = env::arg(3);
    let srv_cert: str = env::arg(4);
    let srv_key: str = env::arg(5);
    let check_ipv6: i32 = text::parse_i32(env::arg(6));

    let st: i32 = tls::connect("127.0.0.1", port, ca, cert, key, tls::profile_tls13(), 5000);
    if st < 1 { return 10; }
    let chunk: str = tls::read_str(st, 4096, 180);
    let _c: i32 = tls::close(st);
    if text::byte_len(chunk) != 0 { return 11; }

    let l1: i32 = tls::listen("127.0.0.1", 0, srv_cert, srv_key, "", tls::profile_tls13());
    if l1 < 1 { return 12; }
    let lport: i32 = tls::listener_port(l1);
    let dup: i32 = tls::listen("127.0.0.1", lport, srv_cert, srv_key, "", tls::profile_tls13());
    let _c1: i32 = tls::close(l1);
    if dup != -3 { return 13; }

    if check_ipv6 == 1 {
        let l6: i32 = tls::listen("::1", 0, srv_cert, srv_key, "", tls::profile_tls13());
        if l6 < 1 { return 14; }
        let p6: i32 = tls::listener_port(l6);
        let _c6: i32 = tls::close(l6);
        if p6 < 1 { return 15; }
    }

    io::println("TLS_PARITY_OK");
    return 0;
}
"""
        has_ipv6 = False
        try:
            with socket.socket(socket.AF_INET6, socket.SOCK_STREAM) as s6:
                s6.bind(("::1", 0))
                has_ipv6 = True
        except OSError:
            has_ipv6 = False

        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            certs = helpers.generate_mtls_certs(tdir)
            if certs is None:
                self.skipTest("openssl CLI not available")

            srv_c = tdir / "drip_srv.c"
            srv_bin = tdir / "drip_srv"
            srv_c.write_text(drip_server_c, encoding="utf-8")
            subprocess.run(
                [cc, "-O2", *cflags, str(srv_c), "-o", str(srv_bin), *ldflags],
                check=True, capture_output=True, text=True,
            )

            cli_sal = tdir / "cli.sal"
            cli_c99 = tdir / "cli_c99"
            cli_kc = tdir / "cli_kc"
            cli_sal.write_text(client_sal, encoding="utf-8")

            shim_obj = tdir / "tls_http_shim.o"
            subprocess.run(
                [cc, "-std=c99", "-O2", "-I", str(ROOT / "runtime/abi"), *cflags,
                 "-c", str(ROOT / "stdlib/salus/tls_http_shim.c"), "-o", str(shim_obj)],
                check=True, capture_output=True, text=True,
            )
            cmd_c99 = [str(SALUS), "build", "-o", str(cli_c99), "--link-arg", str(shim_obj)]
            for flag in ldflags:
                cmd_c99.extend(["--link-arg", flag])
            cmd_c99.append(str(cli_sal))
            subprocess.run(cmd_c99, check=True, capture_output=True, text=True)

            deps = subprocess.run(
                [sys.executable, "-B", str(ROOT / "tools/kcenon_deps.py"),
                 "--build", "--cached", "--adapter", "network", "--emit-link-args"],
                capture_output=True, text=True, check=True,
            )
            kc_flags = [ln.strip() for ln in deps.stdout.splitlines() if ln.strip()]
            cmd_kc = [str(SALUS), "build", "-o", str(cli_kc)]
            for flag in kc_flags:
                cmd_kc.extend(["--link-arg", flag])
            cmd_kc.append(str(cli_sal))
            subprocess.run(cmd_kc, check=True, capture_output=True, text=True)

            port_file = tdir / "port.txt"
            srv = subprocess.Popen(
                [str(srv_bin), certs["server_cert"], certs["server_key"], certs["ca"], str(port_file)],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            )
            try:
                deadline = time.time() + 5.0
                while not port_file.is_file() and time.time() < deadline:
                    time.sleep(0.05)
                self.assertTrue(port_file.is_file())
                port = port_file.read_text(encoding="utf-8").strip()
                args = [port, certs["ca"], certs["client_cert"], certs["client_key"],
                        certs["server_cert"], certs["server_key"], "1" if has_ipv6 else "0"]

                for label, exe in (("standalone", cli_c99), ("kcenon", cli_kc)):
                    t0 = time.monotonic()
                    res = subprocess.run([str(exe), *args], capture_output=True, text=True, timeout=15)
                    elapsed = time.monotonic() - t0
                    self.assertEqual(res.returncode, 0, f"{label} failed rc={res.returncode}: {res.stderr}")
                    self.assertIn("TLS_PARITY_OK", res.stdout)
                    self.assertLess(
                        elapsed, 0.85,
                        f"{label} mid-record slow drip stretched past deadline: {elapsed:.3f}s",
                    )
            finally:
                srv.communicate(timeout=5)
                self.assertEqual(srv.returncode, 0)

    def test_observability_checkpoint_and_redaction_parity(self) -> None:
        obs_sal = r'''module obs.parity;
import salus.audit;
import salus.log as opslog;
import salus.crypto;
import salus.env;

export fn main() -> i32 {
    let mode: str = env::arg(0);
    let audit_path: str = env::arg(1);
    let cp_path: str = env::arg(2);
    let log_path: str = env::arg(3);
    let key_hex: str = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

    if mode == "run" {
        let ah: i32 = audit::open(audit_path);
        if ah < 1 { return 10; }
        if audit::append(ah, "gw", "INGEST", "Study/1", 1000) != 0 { return 11; }
        if audit::append(ah, "gw", "LINK", "Study/2", 1001) != 0 { return 12; }
        if audit::append(ah, "gw", "STORE", "Study/3", 1002) != 0 { return 13; }
        if audit::close(ah) != 0 { return 14; }
        if audit::write_checkpoint(audit_path, audit_path, key_hex) != -3 { return 15; }
        if audit::write_checkpoint(audit_path, cp_path, key_hex) != 0 { return 16; }
        if audit::verify_with_checkpoint(audit_path, cp_path, key_hex) != 0 { return 17; }
        let ah2: i32 = audit::open(audit_path);
        if ah2 < 1 { return 18; }
        if audit::append(ah2, "gw", "REG", "Study/4", 1003) != 0 { return 19; }
        if audit::close(ah2) != 0 { return 20; }
        if audit::verify_with_checkpoint(audit_path, cp_path, key_hex) != 0 { return 21; }
        let wrong_key: str = crypto::random_bytes_hex(32);
        if audit::verify_with_checkpoint(audit_path, cp_path, wrong_key) != -4 { return 22; }

        let lh: i32 = opslog::open(log_path);
        if lh < 1 { return 23; }
        if opslog::write(lh, opslog::level_info(), "gw", "req PHI:Kim ssn=123-45-6789 rrn=900101-1234567 Bearer secret-jwt-xyz") != 0 {
            return 24;
        }
        io::println(opslog::redaction_count(lh));
        if opslog::close(lh) != 0 { return 25; }
        io::println("OBS_PARITY_OK");
        return 0;
    }
    if mode == "verify" {
        io::println(audit::verify_with_checkpoint(audit_path, cp_path, key_hex));
        return 0;
    }
    return 99;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            sal_path = tdir / "obs_parity.sal"
            sal_path.write_text(obs_sal, encoding="utf-8")

            shim_obj = tdir / "observability_shim.o"
            subprocess.run(
                ["cc", "-std=c99", "-O2", "-I", str(ROOT / "runtime/abi"), "-c",
                 str(ROOT / "stdlib/salus/observability_shim.c"), "-o", str(shim_obj)],
                check=True,
            )
            c99_bin = tdir / "obs_c99"
            subprocess.run(
                [str(SALUS), "build", "-o", str(c99_bin), "--link-arg", str(shim_obj),
                 "--link-arg", "-lpthread", str(sal_path)],
                check=True, capture_output=True, text=True,
            )
            bins = [("standalone", c99_bin)]
            if os.environ.get("SALUS_TEST_KCENON_LIVE") == "1":
                deps = subprocess.run(
                    [sys.executable, "-B", str(ROOT / "tools/kcenon_deps.py"),
                     "--build", "--cached", "--adapter", "observability", "--emit-link-args"],
                    capture_output=True, text=True, check=True,
                )
                kc_bin = tdir / "obs_kcenon"
                cmd = [str(SALUS), "build", "-o", str(kc_bin)]
                for f in [ln.strip() for ln in deps.stdout.splitlines() if ln.strip()]:
                    cmd.extend(["--link-arg", f])
                cmd.append(str(sal_path))
                subprocess.run(cmd, check=True, capture_output=True, text=True)
                bins.append(("kcenon", kc_bin))

            outs = []
            for label, exe in bins:
                sub = tdir / label
                sub.mkdir()
                audit_f = sub / "audit.log"
                cp_f = sub / "audit.cp"
                log_f = sub / "ops.log"
                res = subprocess.run(
                    [str(exe), "run", str(audit_f), str(cp_f), str(log_f)],
                    capture_output=True, text=True, check=True, timeout=15,
                )
                self.assertIn("OBS_PARITY_OK", res.stdout)
                outs.append(res.stdout)
                log_txt = log_f.read_text(encoding="utf-8")
                self.assertIn("[REDACTED_PHI]", log_txt)
                self.assertIn("ssn=[REDACTED_SSN]", log_txt)
                self.assertIn("[REDACTED_RRN]", log_txt)
                self.assertIn("Bearer [REDACTED_TOKEN]", log_txt)
                self.assertNotIn("Kim", log_txt)
                self.assertNotIn("123-45-6789", log_txt)
                self.assertNotIn("900101-1234567", log_txt)
                self.assertNotIn("secret-jwt-xyz", log_txt)
                # Tail truncation before checkpoint seq=3 -> -4 on both backends
                lines = audit_f.read_text(encoding="utf-8").splitlines()
                audit_f.write_text("\n".join(lines[:3]) + "\n", encoding="utf-8")
                vres = subprocess.run(
                    [str(exe), "verify", str(audit_f), str(cp_f), str(log_f)],
                    capture_output=True, text=True, check=True, timeout=15,
                )
                self.assertEqual(vres.stdout.strip(), "-4")
            if len(outs) == 2:
                self.assertEqual(outs[0], outs[1])

    def test_http_headers_and_binary_body_parity(self) -> None:
        import http.server
        import threading

        spec = importlib.util.spec_from_file_location(
            "salus_tls_test_helpers",
            str(ROOT / "tests/prototype/test_rt_tls_http_abi.py"),
        )
        assert spec and spec.loader
        helpers = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(helpers)
        cc = helpers.find_cc()
        ssl_flags = helpers.find_openssl_flags()
        if not cc or not ssl_flags:
            self.skipTest("OpenSSL 3 development headers or C compiler not found")
        cflags, ldflags = ssl_flags

        seen = []

        class ParityHandler(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, fmt, *args):
                pass

            def do_POST(self):
                cl = int(self.headers.get("Content-Length", "0"))
                body = self.rfile.read(cl)
                seen.append((self.headers.get("Authorization", ""), self.headers.get("If-Match", ""), body))
                out = b"\x00\xff\x10\x00\xaa"
                self.send_response(201, "Created")
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Location", "/Patient/42")
                self.send_header("ETag", '"r42"')
                self.send_header("Content-Length", str(len(out)))
                self.send_header("Connection", "close")
                self.end_headers()
                self.wfile.write(out)

        sal_src = r'''module http.ex.parity;
import salus.http;
import salus.env;

export fn main() -> i32 {
    let port: i32 = text::parse_i32(env::arg(0));
    if http::request_ex("POST", "127.0.0.1", port, "/p", "application/octet-stream", "Host: bad", "00", true, 2000) != -1 {
        return 10;
    }
    let h: i32 = http::request_ex(
        "POST", "127.0.0.1", port, "/p", "application/octet-stream",
        "Authorization: Bearer parity-tok\r\nIf-Match: \"v1\"", "0001fe00", true, 3000
    );
    if h < 1 { return 11; }
    io::println(http::response_status(h));
    io::println(http::response_header(h, "location"));
    io::println(http::response_header(h, "ETag"));
    io::println(http::response_body_len(h));
    io::println(http::response_body_hex(h));
    io::println(http::response_body(h) == "");
    if http::response_close(h) != 0 { return 12; }
    io::println("HTTP_EX_PARITY_OK");
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            sp = tdir / "http_parity.sal"
            sp.write_text(sal_src, encoding="utf-8")
            shim_obj = tdir / "tls_http_shim.o"
            subprocess.run(
                [cc, "-std=c99", "-O2", "-I", str(ROOT / "runtime/abi"), *cflags,
                 "-c", str(ROOT / "stdlib/salus/tls_http_shim.c"), "-o", str(shim_obj)],
                check=True, capture_output=True, text=True,
            )
            c99_bin = tdir / "http_c99"
            cmd_c99 = [str(SALUS), "build", "-o", str(c99_bin), "--link-arg", str(shim_obj)]
            for flag in ldflags:
                cmd_c99.extend(["--link-arg", flag])
            cmd_c99.append(str(sp))
            subprocess.run(cmd_c99, check=True, capture_output=True, text=True)
            bins = [("standalone", c99_bin)]
            if (os.environ.get("SALUS_TEST_KCENON_LIVE") == "1" and
                    os.environ.get("SALUS_TEST_KCENON_SKIP_NETWORK", "").strip() != "1"):
                deps = subprocess.run(
                    [sys.executable, "-B", str(ROOT / "tools/kcenon_deps.py"),
                     "--build", "--cached", "--adapter", "network", "--emit-link-args"],
                    capture_output=True, text=True, check=True,
                )
                kc_bin = tdir / "http_kcenon"
                cmd_kc = [str(SALUS), "build", "-o", str(kc_bin)]
                for f in [ln.strip() for ln in deps.stdout.splitlines() if ln.strip()]:
                    cmd_kc.extend(["--link-arg", f])
                cmd_kc.append(str(sp))
                subprocess.run(cmd_kc, check=True, capture_output=True, text=True)
                bins.append(("kcenon", kc_bin))

            srv = http.server.HTTPServer(("127.0.0.1", 0), ParityHandler)
            port = srv.server_address[1]
            thr = threading.Thread(target=srv.serve_forever, daemon=True)
            thr.start()
            try:
                outs = []
                for label, exe in bins:
                    res = subprocess.run([str(exe), str(port)], capture_output=True, text=True, timeout=15)
                    self.assertEqual(res.returncode, 0, f"{label} failed rc={res.returncode}: {res.stderr}")
                    self.assertIn("HTTP_EX_PARITY_OK", res.stdout)
                    outs.append(res.stdout)
                if len(outs) == 2:
                    self.assertEqual(outs[0], outs[1])
                for item in seen:
                    self.assertEqual(item, ("Bearer parity-tok", '"v1"', b"\x00\x01\xfe\x00"))
            finally:
                srv.shutdown()
                srv.server_close()

    def test_wave5a_pacs_streaming_corpus_and_mtls_parity(self) -> None:
        import hashlib
        helpers = self._pacs_helpers()
        ssl_flags = helpers.find_openssl_flags()

        prog = r'''
module wave5a.pacs.parity;
import salus.framing;
import salus.dicom;
import salus.env;

export fn main() -> i32 {
    let corpus_dir: str = env::arg(0);
    let run_dir: str = env::arg(1);
    let expected_sha: str = env::arg(2);
    let euckr_hex: str = env::arg(3);
    let ca_pem: str = env::arg(4);
    let bad_ca_pem: str = env::arg(5);
    let srv_cert: str = env::arg(6);
    let srv_key: str = env::arg(7);
    let cli_cert: str = env::arg(8);
    let cli_key: str = env::arg(9);

    // 1. Streaming MLLP parity
    let fh: i32 = framing::new_buf(256);
    let _c1: i32 = framing::append_hex(fh, "0b");
    let _c2: i32 = framing::append_str(fh, "MSH|1");
    let _c3: i32 = framing::append_hex(fh, "1c");
    io::println(framing::mllp_pop_status(fh));
    let _c4: i32 = framing::append_hex(fh, "0d0b");
    let _c5: i32 = framing::append_str(fh, "PID|2");
    io::println(framing::mllp_pop_status(fh));
    io::println(framing::mllp_pop_payload(fh));
    let _c6: i32 = framing::append_hex(fh, "1c0d");
    io::println(framing::mllp_pop_status(fh));
    io::println(framing::mllp_pop_payload(fh));
    io::println(framing::len(fh));
    let _c7: i32 = framing::append_hex(fh, "0b410b421c0d");
    io::println(framing::mllp_pop_status(fh));
    let _fr: i32 = framing::free_buf(fh);

    // 2. Real corpus fixtures (UTF-8 + ISO 2022 IR 149, Explicit + Implicit VR LE)
    let h_u_exp: i32 = dicom::read_part10(f"{corpus_dir}/ct-utf8-explicit.dcm");
    let h_u_imp: i32 = dicom::read_part10(f"{corpus_dir}/ct-utf8-implicit.dcm");
    let h_i_exp: i32 = dicom::read_part10(f"{corpus_dir}/ct-iso2022-explicit.dcm");
    let h_i_imp: i32 = dicom::read_part10(f"{corpus_dir}/ct-iso2022-implicit.dcm");
    io::println(dicom::get_tag(h_u_exp, "00100010"));
    io::println(dicom::get_tag(h_u_imp, "00100010"));
    io::println(dicom::get_tag(h_i_exp, "00100010"));
    io::println(dicom::get_tag(h_i_imp, "00100010"));
    io::println(dicom::tag_state(h_i_imp, "00100010"));
    let _fu1: i32 = dicom::free_dataset(h_u_exp);
    let _fu2: i32 = dicom::free_dataset(h_u_imp);
    let _fi1: i32 = dicom::free_dataset(h_i_exp);
    let _fi2: i32 = dicom::free_dataset(h_i_imp);

    // 3. CL-56 Empty/Absent, numeric/binary, SQ PS3.15, Implicit VR round-trip, >2 MiB PixelData SHA-256
    let ds: i32 = dicom::new_dataset();
    let _s1: i32 = dicom::set_tag(ds, "00081030", "LO", "");
    io::println(dicom::tag_state(ds, "00081030"));
    io::println(dicom::tag_state(ds, "00089999"));
    let _su: i32 = dicom::set_tag_u16(ds, "00280010", 512);
    io::println(dicom::get_tag_str_status(ds, "00280010"));
    io::println(dicom::get_tag_vr(ds, "00280010"));
    io::println(dicom::get_tag_len(ds, "00280010"));
    let _s32: i32 = dicom::set_tag_i32(ds, "00200013", -11);
    let _sz0: i32 = dicom::set_tag_i16(ds, "00280121", 0);
    let _sf0: i32 = dicom::set_tag_f64(ds, "00181161", 0.0);
    let _sfnan: i32 = dicom::set_tag_bytes_hex(ds, "00180051", "FL", "0000c07f");
    let _sat: i32 = dicom::set_tag_at(ds, "00280009", "00200013");
    match dicom::get_tag_i64(ds, "00200013") {
        Ok(v) => io::println(v),
        Err(e) => io::println(f"err:{e.code}"),
    }
    match dicom::get_tag_i64(ds, "00280121") {
        Ok(v) => io::println(v),
        Err(e) => io::println(f"err:{e.code}"),
    }
    match dicom::get_tag_f64(ds, "00181161") {
        Ok(v) => io::println(v == 0.0),
        Err(e) => io::println(f"err:{e.code}"),
    }
    match dicom::get_tag_i64(ds, "00089999") {
        Ok(v) => io::println(f"unexpected:{v}"),
        Err(e) => io::println(f"absent:{e.code}"),
    }
    match dicom::get_tag_f64(ds, "00180051") {
        Ok(_) => io::println("unexpected-nan"),
        Err(e) => io::println(f"nan:{e.code}"),
    }
    match dicom::get_tag_at(ds, "00280009") {
        Ok(v) => io::println(v),
        Err(e) => io::println(f"err:{e.code}"),
    }
    let _q1: i32 = dicom::seq_add_item(ds, "00081115");
    let _qs1: i32 = dicom::seq_set_tag(ds, "00081115", 0, "00081150", "UI", "1.2.840.10008.5.1.4.1.1.2");
    let _qs2: i32 = dicom::seq_set_tag(ds, "00081115", 0, "00100010", "PN", "LEAK^PHI");
    let _q2: i32 = dicom::seq_add_item(ds, "00400275");
    let _qs3: i32 = dicom::seq_set_tag(ds, "00400275", 0, "00400007", "LO", "PHI-REQ");
    let _spx: i32 = dicom::set_tag_bytes_from_file(ds, "7FE00010", "OW", f"{run_dir}/px.raw");
    io::println(dicom::get_tag_sha256(ds, "7FE00010").unwrap_or("") == expected_sha);
    let _sn: i32 = dicom::set_tag(ds, "00100010", "PN", "Choi^Yuna");
    let _sb: i32 = dicom::set_tag(ds, "00280301", "CS", "NO");
    io::println(dicom::deidentify_ps315(ds));
    io::println(dicom::seq_count(ds, "00081115"));
    io::println(dicom::seq_get_tag(ds, "00081115", 0, "00100010") == "");
    io::println(dicom::seq_count(ds, "00400275"));
    io::println(dicom::get_tag_u16(ds, "00280010"));
    io::println(dicom::get_tag_sha256(ds, "7FE00010").unwrap_or("") == expected_sha);

    let imp_p: str = f"{run_dir}/imp.dcm";
    io::println(dicom::write_part10_ts(ds, imp_p, dicom::ts_implicit_vr_le()));
    let imp_ds: i32 = dicom::read_part10(imp_p);
    io::println(dicom::get_tag_u16(imp_ds, "00280010"));
    io::println(dicom::get_tag_sha256(imp_ds, "7FE00010").unwrap_or("") == expected_sha);
    let _fi3: i32 = dicom::free_dataset(imp_ds);

    // 4. Raw hex EUC-KR ORM -> MWL
    let dk: i32 = dicom::new_dataset();
    io::println(dicom::bridge_hl7_orm_hex_to_mwl(euckr_hex, dk));
    io::println(dicom::get_tag(dk, "00080005"));
    io::println(dicom::get_tag(dk, "00100010"));
    let _fdk: i32 = dicom::free_dataset(dk);

    // 5. Live TLS 1.3 mTLS C-ECHO & C-STORE
    if text::byte_len(ca_pem) > 0 {
        let srv: i32 = dicom::store_scp_start_tls("PARITY_SCP", 0, f"{run_dir}/store", srv_cert, srv_key, ca_pem);
        let p: i32 = dicom::scp_port(srv);
        io::println(srv > 0 && p > 0);
        io::println(dicom::c_echo_tls("127.0.0.1", p, "PAR_SCU", "PARITY_SCP", bad_ca_pem, cli_cert, cli_key, 5000) < 0);
        io::println(dicom::c_echo_tls("127.0.0.1", p, "PAR_SCU", "PARITY_SCP", ca_pem, cli_cert, cli_key, 5000));
        io::println(dicom::c_store_tls("127.0.0.1", p, "PAR_SCU", "PARITY_SCP", ds, ca_pem, cli_cert, cli_key, 10000));
        io::println(dicom::scp_received_count(srv));
        io::println(dicom::scp_stop(srv));
    }
    let _fds: i32 = dicom::free_dataset(ds);
    io::println("WAVE5A_PARITY_OK");
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            td = Path(tmp)
            sal_path = td / "w5a_parity.sal"
            sal_path.write_text(prog, encoding="utf-8")
            px_bytes = bytes(((i * 17 + 5) & 0xFF) for i in range(2100000))
            px_file = td / "px.raw"
            px_file.write_bytes(px_bytes)
            px_sha = hashlib.sha256(px_bytes).hexdigest()
            euckr_hex = (
                b"MSH|^~\\&|HIS|HOSP|RIS|PACS|20261211||ORM^O01|MK1|P|2.5||||||EUC-KR\r"
                b"PID|1||P-KR-1||" + "홍길동".encode("euc-kr") + b"^Hong\r"
                b"OBR|1||ACC-KR|CHEST||||||||||||||||||||CT\r"
            ).hex()
            certs = helpers.generate_mtls_certs(td) if ssl_flags else None

            outs = []
            runners = [("c99", self._build_and_run_standalone)]
            if os.environ.get("SALUS_TEST_KCENON_LIVE") == "1":
                runners.append(("kcenon", self._build_and_run_kcenon))

            for label, fn in runners:
                rdir = td / f"run_{label}"
                (rdir / "store").mkdir(parents=True)
                import shutil
                shutil.copy2(px_file, rdir / "px.raw")
                args = [
                    str(ROOT / "review/m1-dicom/corpus"),
                    str(rdir),
                    px_sha,
                    euckr_hex,
                    certs["ca"] if certs else "",
                    certs["bad_ca"] if certs else "",
                    certs["server_cert"] if certs else "",
                    certs["server_key"] if certs else "",
                    certs["client_cert"] if certs else "",
                    certs["client_key"] if certs else "",
                ]
                res = fn(sal_path, td / f"bin_{label}", args)
                self.assertIn("WAVE5A_PARITY_OK", res.stdout)
                self.assertIn("-11\n0\ntrue\nabsent:-6\nnan:-1\n00200013\n", res.stdout)
                outs.append(res.stdout)
                if certs:
                    self.assertEqual(len(list((rdir / "store").glob("*.dcm"))), 1)
            if len(outs) == 2:
                self.assertEqual(outs[0], outs[1])

    def test_pacs_dimse_cross_backend_interop(self) -> None:
        if os.environ.get("SALUS_TEST_KCENON_LIVE") != "1":
            self.skipTest("SALUS_TEST_KCENON_LIVE != 1")
        helpers = self._pacs_helpers()
        if not helpers.find_openssl_flags():
            self.skipTest("OpenSSL 3 development headers not found")

        scp_sal = r'''
module xinterop.scp;
import salus.dicom;
import salus.env;
import salus.fs;

export fn main() -> i32 {
    let store_dir: str = env::arg(0);
    let cert: str = env::arg(1);
    let key: str = env::arg(2);
    let ca: str = env::arg(3);
    let ready_file: str = env::arg(4);
    let stop_file: str = env::arg(5);
    let srv: i32 = dicom::store_scp_start_tls("X_SCP", 0, store_dir, cert, key, ca);
    if srv < 1 { return 10; }
    let port: i32 = dicom::scp_port(srv);
    let _w: i32 = fs::write_text(ready_file, f"{port}");
    while !fs::exists(stop_file) {
        let _u: i32 = 0;
        let _rc: i32 = dicom::scp_received_count(srv);
    }
    let rx: i32 = dicom::scp_received_count(srv);
    let _st: i32 = dicom::scp_stop(srv);
    if rx != 1 { return 11; }
    io::println("SCP_OK");
    return 0;
}
'''
        scu_sal = r'''
module xinterop.scu;
import salus.dicom;
import salus.env;

export fn main() -> i32 {
    let port: i32 = text::parse_i32(env::arg(0));
    let ca: str = env::arg(1);
    let bad_ca: str = env::arg(2);
    let cert: str = env::arg(3);
    let key: str = env::arg(4);
    if dicom::c_echo_tls("127.0.0.1", port, "X_SCU", "X_SCP", bad_ca, cert, key, 5000) >= 0 {
        return 20;
    }
    if dicom::c_echo_tls("127.0.0.1", port, "X_SCU", "X_SCP", ca, cert, key, 5000) != 0 {
        return 21;
    }
    let ds: i32 = dicom::new_dataset();
    let _s0: i32 = dicom::set_tag(ds, "00080016", "UI", "1.2.840.10008.5.1.4.1.1.2");
    let _s1: i32 = dicom::set_tag(ds, "00080018", "UI", "1.2.840.10008.99.777.1");
    let _s2: i32 = dicom::set_tag(ds, "00100010", "PN", "\u{D64D}\u{AE38}\u{B3D9}^XInterop");
    let _su: i32 = dicom::set_tag_u16(ds, "00280010", 256);
    let _q0: i32 = dicom::seq_add_item(ds, "00081115");
    let _qs: i32 = dicom::seq_set_tag(ds, "00081115", 0, "00081150", "UI", "1.2.840.10008.5.1.4.1.1.2");
    if dicom::c_store_tls("127.0.0.1", port, "X_SCU", "X_SCP", ds, ca, cert, key, 10000) != 0 {
        let _f: i32 = dicom::free_dataset(ds);
        return 22;
    }
    let _f: i32 = dicom::free_dataset(ds);
    io::println("SCU_OK");
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            td = Path(tmp)
            certs = helpers.generate_mtls_certs(td)
            assert certs is not None
            scp_src = td / "scp.sal"
            scu_src = td / "scu.sal"
            scp_src.write_text(scp_sal, encoding="utf-8")
            scu_src.write_text(scu_sal, encoding="utf-8")

            ssl_cflags, ssl_ldflags = helpers.find_openssl_flags()
            shim_obj = td / "pacs_bridge_shim.o"
            subprocess.run(
                ["cc", "-std=c99", "-O2", "-I", str(ROOT / "runtime/abi"), *ssl_cflags,
                 "-c", str(ROOT / "stdlib/salus/pacs_bridge_shim.c"), "-o", str(shim_obj)],
                check=True,
            )

            bins = {}
            for kind, sal in (("scp", scp_src), ("scu", scu_src)):
                # Compile standalone C99 + kcenon binaries via helper build command
                deps = subprocess.run(
                    [sys.executable, "-B", str(ROOT / "tools/kcenon_deps.py"),
                     "--build", "--cached", "--adapter", "pool,container,pacs", "--emit-link-args"],
                    capture_output=True, text=True, check=True,
                )
                kc_bin = td / f"{kind}_kcenon"
                kc_cmd = [str(SALUS), "build", "-o", str(kc_bin)]
                for f in [ln.strip() for ln in deps.stdout.splitlines() if ln.strip()]:
                    kc_cmd.extend(["--link-arg", f])
                kc_cmd.append(str(sal))
                subprocess.run(kc_cmd, check=True, capture_output=True, text=True)
                bins[(kind, "kcenon")] = kc_bin

                c99_bin = td / f"{kind}_c99"
                c99_cmd = [str(SALUS), "build", "-o", str(c99_bin), "--link-arg", str(shim_obj)]
                for lf in ssl_ldflags:
                    c99_cmd.extend(["--link-arg", lf])
                c99_cmd.extend(["--link-arg", "-lpthread", str(sal)])
                subprocess.run(c99_cmd, check=True, capture_output=True, text=True)
                bins[(kind, "c99")] = c99_bin

            for idx, (scp_be, scu_be) in enumerate((("c99", "kcenon"), ("kcenon", "c99"))):
                case_dir = td / f"case_{idx}"
                sdir = case_dir / "store"
                sdir.mkdir(parents=True)
                ready = case_dir / "port.txt"
                stop = case_dir / "stop.flag"
                proc = subprocess.Popen(
                    [str(bins[("scp", scp_be)]), str(sdir), certs["server_cert"], certs["server_key"],
                     certs["ca"], str(ready), str(stop)],
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                )
                try:
                    deadline = time.time() + 10.0
                    while not ready.exists() or not ready.read_text(encoding="utf-8").strip():
                        if time.time() > deadline:
                            self.fail(f"{scp_be} SCP failed to write port")
                        time.sleep(0.05)
                    port_str = ready.read_text(encoding="utf-8").strip()
                    scu_res = subprocess.run(
                        [str(bins[("scu", scu_be)]), port_str, certs["ca"], certs["bad_ca"],
                         certs["client_cert"], certs["client_key"]],
                        capture_output=True, text=True, timeout=15,
                    )
                    self.assertEqual(scu_res.returncode, 0, f"{scu_be} SCU -> {scp_be} SCP failed: {scu_res.stderr}")
                    self.assertIn("SCU_OK", scu_res.stdout)
                finally:
                    stop.write_text("stop", encoding="utf-8")
                    out_s, err_s = proc.communicate(timeout=15)
                self.assertEqual(proc.returncode, 0, f"{scp_be} SCP failed: {err_s}")
                self.assertIn("SCP_OK", out_s)
                stored = sdir / "1.2.840.10008.99.777.1.dcm"
                self.assertTrue(stored.is_file(), f"missing stored file in {sdir}")
                raw = stored.read_bytes()
                self.assertIn(b"XInterop", raw)

    def test_cl49_mtls_ae_and_cl56_parse_report_parity(self) -> None:
        """CL-49 & CL-56 parity: mTLS cert-CN/AE binding and ParseReport VR mismatch across standalone and kcenon."""
        if os.environ.get("SALUS_TEST_KCENON_LIVE") != "1":
            self.skipTest("SALUS_TEST_KCENON_LIVE != 1")
        if os.environ.get("SALUS_TEST_KCENON_SKIP_NETWORK", "").strip() == "1":
            self.skipTest("SALUS_TEST_KCENON_SKIP_NETWORK == 1")
        spec = importlib.util.spec_from_file_location(
            "salus_pacs_test_helpers",
            str(ROOT / "tests/prototype/test_rt_pacs_bridge_abi.py"),
        )
        assert spec and spec.loader
        helpers = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(helpers)
        cc = helpers.find_cc()
        ssl_flags = helpers.find_openssl_flags()
        if not cc or not ssl_flags:
            self.skipTest("OpenSSL 3 development headers or C compiler not found")
        ssl_cflags, ssl_ldflags = ssl_flags

        prog = r"""module pacs_cl49_cl56_parity;
import salus.dicom;
import salus.env;

export fn main() -> i32 {
    let td: str = env::arg(0);
    let ca: str = env::arg(1);
    let srv_cert: str = env::arg(2);
    let srv_key: str = env::arg(3);
    let cli_cert: str = env::arg(4);
    let cli_key: str = env::arg(5);

    if dicom::store_scp_start_mtls_ae("PARITY_AE_SCP", 0, td, srv_cert, srv_key, "") != -1 { return 10; }
    match dicom::open_store_scp_mtls_ae("PARITY_AE_SCP", 0, td, srv_cert, srv_key, ca) {
        Err(_) => return 11,
        Ok(scp) => {
            let port = scp.port();
            if dicom::c_echo_tls("127.0.0.1", port, "SalusPacsClient", "PARITY_AE_SCP", ca, cli_cert, cli_key, 5000) != 0 { return 12; }
            if dicom::c_echo_tls("127.0.0.1", port, "WRONG_AE", "PARITY_AE_SCP", ca, cli_cert, cli_key, 5000) == 0 { return 13; }
        },
    }
    match dicom::open_new() {
        Err(_) => return 14,
        Ok(ds_in) => {
            var ds = ds_in;
            if ds.set("00080020", "LO", "20261231").is_err() { return 15; }
            let dcm = f"{td}/parity_vr.dcm";
            if ds.write(dcm).is_err() { return 16; }
            match dicom::open_part10_with_report(dcm) {
                Err(_) => return 17,
                Ok(op) => {
                    if !op.report.has_warnings || op.report.vr_mismatches.len() != 1 { return 18; }
                    if op.dataset.require_strict_use_time().is_ok() { return 19; }
                },
            }
        },
    }
    io::println("CL49_CL56_PARITY_OK");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            td = Path(tmp)
            certs = helpers.generate_mtls_certs(td)
            if not certs:
                self.skipTest("openssl CLI not available")
            src = td / "parity.sal"
            src.write_text(prog, encoding="utf-8")
            shim_obj = td / "pacs_shim.o"
            subprocess.run(
                [cc, "-std=c99", "-O2", f"-I{ROOT / 'runtime/abi'}", *ssl_cflags,
                 "-c", str(ROOT / "stdlib/salus/pacs_bridge_shim.c"), "-o", str(shim_obj)],
                check=True, capture_output=True, text=True,
            )
            deps = subprocess.run(
                [sys.executable, "-B", str(ROOT / "tools/kcenon_deps.py"),
                 "--build", "--cached", "--adapter", "pool,container,pacs", "--emit-link-args"],
                capture_output=True, text=True, check=True,
            )
            c99_bin = td / "p_c99"
            subprocess.run(
                [str(SALUS), "build", "-o", str(c99_bin), "--link-arg", str(shim_obj),
                 *[x for f in ssl_ldflags for x in ("--link-arg", f)],
                 "--link-arg", "-lpthread", str(src)],
                check=True, capture_output=True, text=True,
            )
            kc_bin = td / "p_kc"
            kc_cmd = [str(SALUS), "build", "-o", str(kc_bin)]
            for f in [ln.strip() for ln in deps.stdout.splitlines() if ln.strip()]:
                kc_cmd.extend(["--link-arg", f])
            kc_cmd.append(str(src))
            subprocess.run(kc_cmd, check=True, capture_output=True, text=True)
            for tag, b in (("c99", c99_bin), ("kcenon", kc_bin)):
                sdir = td / f"s_{tag}"
                sdir.mkdir()
                res = subprocess.run(
                    [str(b), str(sdir), certs["ca"], certs["server_cert"], certs["server_key"],
                     certs["client_cert"], certs["client_key"]],
                    capture_output=True, text=True, timeout=20,
                )
                self.assertEqual(res.returncode, 0, f"{tag} failed: {res.stderr}")
                self.assertIn("CL49_CL56_PARITY_OK", res.stdout)


if __name__ == "__main__":
    unittest.main()
