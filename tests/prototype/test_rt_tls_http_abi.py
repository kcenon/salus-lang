#!/usr/bin/env python3
"""Unit R2 tests: TLS 1.3 / mTLS and HTTP/1.1 runtime C ABI (salus_rt_tls_*, salus_rt_http_*),
stdlib/salus/{tls,http}.sal, and guarded kcenon::network adapter syntax.
"""
import http.server
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
SHIM_C = ROOT / "stdlib/salus/tls_http_shim.c"
ABI_DIR = ROOT / "runtime/abi"
ADAPTER_SRC = ROOT / "runtime/adapters/kcenon_network_adapter.cpp"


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
    """Returns (cflags, ldflags) for OpenSSL 3, or None if unavailable."""
    pkg = shutil.which("pkg-config")
    if pkg:
        c = subprocess.run([pkg, "--cflags", "openssl"], capture_output=True, text=True)
        l = subprocess.run([pkg, "--libs", "openssl"], capture_output=True, text=True)
        if c.returncode == 0 and l.returncode == 0:
            return c.stdout.split(), l.stdout.split()
    for prefix in ("/opt/homebrew/opt/openssl@3", "/usr/local/opt/openssl@3", "/usr"):
        inc = Path(prefix) / "include" / "openssl" / "ssl.h"
        if inc.is_file():
            cflags = [f"-I{prefix}/include"] if prefix != "/usr" else []
            ldflags = ([f"-L{prefix}/lib"] if prefix != "/usr" else []) + ["-lssl", "-lcrypto"]
            return cflags, ldflags
    return None


def generate_mtls_certs(tmpdir: Path):
    """Generate ephemeral CA, server cert (SAN 127.0.0.1/localhost), client cert, and untrusted CA."""
    openssl = shutil.which("openssl")
    if not openssl:
        return None
    ext_cfg = tmpdir / "server_ext.cnf"
    ext_cfg.write_text(
        "[v3_req]\n"
        "subjectAltName = IP:127.0.0.1,DNS:localhost\n"
        "extendedKeyUsage = serverAuth\n",
        encoding="utf-8",
    )
    cli_ext = tmpdir / "client_ext.cnf"
    cli_ext.write_text(
        "[v3_req]\n"
        "extendedKeyUsage = clientAuth\n",
        encoding="utf-8",
    )

    def run_ossl(*args):
        res = subprocess.run([openssl, *args], cwd=tmpdir, capture_output=True, text=True, timeout=30)
        if res.returncode != 0:
            raise RuntimeError(f"openssl {' '.join(args)} failed:\n{res.stderr}")

    # Trusted CA
    run_ossl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
             "-subj", "/CN=SalusTestCA", "-keyout", "ca.key", "-out", "ca.pem")
    # Untrusted CA (for fail-closed verify test)
    run_ossl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
             "-subj", "/CN=UntrustedCA", "-keyout", "bad_ca.key", "-out", "bad_ca.pem")
    # Server cert signed by Trusted CA
    run_ossl("req", "-newkey", "rsa:2048", "-nodes",
             "-subj", "/CN=127.0.0.1", "-keyout", "server.key", "-out", "server.csr")
    run_ossl("x509", "-req", "-in", "server.csr", "-CA", "ca.pem", "-CAkey", "ca.key",
             "-CAcreateserial", "-out", "server.pem", "-days", "1",
             "-extfile", str(ext_cfg), "-extensions", "v3_req")
    # Client cert signed by Trusted CA (for mTLS)
    run_ossl("req", "-newkey", "rsa:2048", "-nodes",
             "-subj", "/CN=SalusGatewayClient", "-keyout", "client.key", "-out", "client.csr")
    run_ossl("x509", "-req", "-in", "client.csr", "-CA", "ca.pem", "-CAkey", "ca.key",
             "-CAcreateserial", "-out", "client.pem", "-days", "1",
             "-extfile", str(cli_ext), "-extensions", "v3_req")
    return {
        "ca": str(tmpdir / "ca.pem"),
        "bad_ca": str(tmpdir / "bad_ca.pem"),
        "server_cert": str(tmpdir / "server.pem"),
        "server_key": str(tmpdir / "server.key"),
        "client_cert": str(tmpdir / "client.pem"),
        "client_key": str(tmpdir / "client.key"),
    }


MTLS_SERVER_SAL = """
module mtls_fhir_server;
import salus.tls;
import salus.http;
import salus.env;
import salus.fs;

export fn main() -> i32 {
    let cert: str = env::arg(0);
    let key: str = env::arg(1);
    let ca: str = env::arg(2);
    let port_file: str = env::arg(3);

    let listener: i32 = tls::listen("127.0.0.1", 0, cert, key, ca, tls::profile_tls13());
    if listener < 1 {
        return 10;
    }
    let port: i32 = tls::listener_port(listener);
    if port < 1 {
        let _c: i32 = tls::close(listener);
        return 11;
    }
    let _w: i32 = fs::write_text(port_file, f"{port}");

    // First connection attempt is expected to fail TLS verification on client side;
    // ignore negative handshake and proceed to accept the valid mTLS client.
    let s0: i32 = tls::accept(listener, 5000);
    if s0 >= 1 {
        let _c0: i32 = tls::close(s0);
    }

    let s1: i32 = tls::accept(listener, 5000);
    if s1 < 1 {
        let _cl: i32 = tls::close(listener);
        return 12;
    }
    let proto: str = tls::protocol_version(s1);
    if proto != "TLSv1.3" {
        let _c1: i32 = tls::close(s1);
        let _cl: i32 = tls::close(listener);
        return 13;
    }
    let req: str = tls::read_str(s1, 4096, 5000);
    if !text::contains(req, "POST /fhir/Patient") || !text::contains(req, "pat-r2-in") {
        let _c1: i32 = tls::close(s1);
        let _cl: i32 = tls::close(listener);
        return 14;
    }
    let resp_json: str = "{\\"resourceType\\":\\"Patient\\",\\"id\\":\\"pat-r2-01\\",\\"status\\":\\"accepted\\"}";
    let sent: i32 = http::send_tls_response(s1, 201, "application/fhir+json", resp_json, 5000);
    let _c1: i32 = tls::close(s1);
    let _cl: i32 = tls::close(listener);
    if sent < 1 {
        return 15;
    }
    io::println("SALUS_TEST_OK");
    return 0;
}
"""

MTLS_CLIENT_SAL = """
module mtls_fhir_client;
import salus.tls;
import salus.http;
import salus.env;
import salus.json;

export fn main() -> i32 {
    if tls::backend_name() != "standalone-openssl" {
        return 20;
    }
    let port_str: str = env::arg(0);
    let port: i32 = text::parse_i32(port_str);
    let ca: str = env::arg(1);
    let bad_ca: str = env::arg(2);
    let cli_cert: str = env::arg(3);
    let cli_key: str = env::arg(4);

    // CL-09: timeout <= 0 must fail closed with SALUS_NET_ERR_INVALID (-1).
    let bad_to: i32 = tls::connect("127.0.0.1", port, ca, cli_cert, cli_key, tls::profile_tls13(), 0);
    if bad_to != -1 {
        return 21;
    }

    // Fail-closed: untrusted CA must fail verification (-4 or handshake error < 0).
    let bad_verify: i32 = http::https_request(
        "POST", "127.0.0.1", port, "/fhir/Patient", "application/fhir+json",
        "{\\"id\\":\\"untrusted\\"}", bad_ca, cli_cert, cli_key, 3000
    );
    if bad_verify >= 0 {
        let _cl: i32 = http::response_close(bad_verify);
        return 22;
    }

    // Valid TLS 1.3 + mTLS FHIR R4 POST request.
    let body: str = "{\\"resourceType\\":\\"Patient\\",\\"id\\":\\"pat-r2-in\\"}";
    let resp: i32 = http::https_request(
        "POST", "127.0.0.1", port, "/fhir/Patient", "application/fhir+json",
        body, ca, cli_cert, cli_key, 5000
    );
    if resp < 1 {
        return 23;
    }
    let status: i32 = http::response_status(resp);
    let rbody: str = http::response_body(resp);
    let _cl: i32 = http::response_close(resp);

    if status != 201 {
        return 24;
    }
    if !json::is_valid(rbody) {
        return 25;
    }
    if json::get_str(rbody, "id") != "pat-r2-01" {
        return 26;
    }
    if json::get_str(rbody, "status") != "accepted" {
        return 27;
    }
    io::println("SALUS_TEST_OK");
    return 0;
}
"""

HTTP_CLIENT_SAL = """
module plain_http_client;
import salus.http;
import salus.env;
import salus.json;

export fn main() -> i32 {
    let port: i32 = text::parse_i32(env::arg(0));
    let bad: i32 = http::request("GET", "127.0.0.1", port, "/health", "application/json", "", 0);
    if bad != -1 {
        return 30;
    }
    let resp: i32 = http::request("GET", "127.0.0.1", port, "/health", "application/json", "", 3000);
    if resp < 1 {
        return 31;
    }
    let st: i32 = http::response_status(resp);
    let body: str = http::response_body(resp);
    let _c: i32 = http::response_close(resp);
    if st != 200 || json::get_str(body, "ok") != "true" {
        return 32;
    }
    io::println("SALUS_TEST_OK");
    return 0;
}
"""


class TestRtTlsHttpAbi(unittest.TestCase):
    def _compile_shim(self, tmpdir: Path):
        cc = find_cc()
        flags = find_openssl_flags()
        if not cc or not flags:
            self.skipTest("OpenSSL 3 development headers or C compiler not found")
        cflags, ldflags = flags
        obj = tmpdir / "tls_http_shim.o"
        cmd = [cc, "-std=c99", "-O2", f"-I{ABI_DIR}", *cflags, "-c", str(SHIM_C), "-o", str(obj)]
        res = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
        self.assertEqual(res.returncode, 0, f"shim compile failed:\n{res.stderr}")
        return obj, ldflags

    def _build_salus(self, src: Path, out: Path, shim_obj: Path, ldflags):
        cmd = [str(BINARY), "build", "--link-arg", str(shim_obj)]
        for f in ldflags:
            cmd.extend(["--link-arg", f])
        cmd.extend(["-o", str(out), str(src)])
        res = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
        self.assertEqual(res.returncode, 0, f"salus build failed:\n{res.stdout}\n{res.stderr}")

    def test_tls13_mtls_fhir_end_to_end(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj, ldflags = self._compile_shim(tmpdir)
            certs = generate_mtls_certs(tmpdir)
            if certs is None:
                self.skipTest("openssl CLI not available")

            srv_src = tmpdir / "server.sal"
            cli_src = tmpdir / "client.sal"
            srv_bin = tmpdir / "server"
            cli_bin = tmpdir / "client"
            srv_src.write_text(MTLS_SERVER_SAL, encoding="utf-8")
            cli_src.write_text(MTLS_CLIENT_SAL, encoding="utf-8")
            self._build_salus(srv_src, srv_bin, shim_obj, ldflags)
            self._build_salus(cli_src, cli_bin, shim_obj, ldflags)

            port_file = tmpdir / "port.txt"
            srv = subprocess.Popen(
                [str(srv_bin), certs["server_cert"], certs["server_key"], certs["ca"], str(port_file)],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            )
            try:
                deadline = time.time() + 5.0
                while not port_file.is_file() and time.time() < deadline:
                    time.sleep(0.05)
                self.assertTrue(port_file.is_file(), "TLS server did not write bound port")
                port = port_file.read_text(encoding="utf-8").strip()

                cli = subprocess.run(
                    [str(cli_bin), port, certs["ca"], certs["bad_ca"], certs["client_cert"], certs["client_key"]],
                    capture_output=True, text=True, timeout=15,
                )
                srv_out, srv_err = srv.communicate(timeout=10)
                self.assertEqual(cli.returncode, 0, f"mTLS client failed rc={cli.returncode}: {cli.stderr}")
                self.assertIn("SALUS_TEST_OK", cli.stdout, f"mTLS client assertions failed:\n{cli.stdout}\n{cli.stderr}")
                self.assertEqual(srv.returncode, 0, f"mTLS server failed rc={srv.returncode}: {srv_out} {srv_err}")
                self.assertIn("SALUS_TEST_OK", srv_out, f"mTLS server assertions failed:\n{srv_out}\n{srv_err}")
            finally:
                if srv.poll() is None:
                    srv.kill()

    def test_http_client_loopback(self):
        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                body = b'{"ok":"true","service":"salus-r2"}'
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, format, *args):
                pass

        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj, ldflags = self._compile_shim(tmpdir)
            cli_src = tmpdir / "http_client.sal"
            cli_bin = tmpdir / "http_client"
            cli_src.write_text(HTTP_CLIENT_SAL, encoding="utf-8")
            self._build_salus(cli_src, cli_bin, shim_obj, ldflags)

            httpd = http.server.HTTPServer(("127.0.0.1", 0), Handler)
            port = httpd.server_address[1]
            t = threading.Thread(target=httpd.handle_request, daemon=True)
            t.start()
            try:
                res = subprocess.run([str(cli_bin), str(port)], capture_output=True, text=True, timeout=15)
                self.assertEqual(res.returncode, 0, f"HTTP client failed rc={res.returncode}: {res.stderr}")
                self.assertIn("SALUS_TEST_OK", res.stdout, f"HTTP client assertions failed:\n{res.stdout}\n{res.stderr}")
            finally:
                t.join(timeout=5)
                httpd.server_close()

    def test_http_client_chunked_and_smuggling_guard(self):
        import socket

        chunked_client = """
module chunked_http_client;
import salus.http;
import salus.env;
import salus.json;

export fn main() -> i32 {
    let port: i32 = text::parse_i32(env::arg(0));
    let mode: str = env::arg(1);
    let resp: i32 = http::request("GET", "127.0.0.1", port, "/chunked", "application/json", "", 3000);
    if mode == "reject" {
        if resp >= 0 {
            let _c: i32 = http::response_close(resp);
            return 40;
        }
        io::println("SALUS_TEST_OK");
        return 0;
    }
    if resp < 1 {
        return 41;
    }
    let st: i32 = http::response_status(resp);
    let body: str = http::response_body(resp);
    let _c: i32 = http::response_close(resp);
    if st != 200 || !json::is_valid(body) {
        return 42;
    }
    if json::get_str(body, "mode") != "chunked" || json::get_str(body, "ok") != "true" {
        return 43;
    }
    io::println("SALUS_TEST_OK");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj, ldflags = self._compile_shim(tmpdir)
            cli_src = tmpdir / "chunked_client.sal"
            cli_bin = tmpdir / "chunked_client"
            cli_src.write_text(chunked_client, encoding="utf-8")
            self._build_salus(cli_src, cli_bin, shim_obj, ldflags)

            cases = [
                (
                    "ok",
                    b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
                    b"a;ext=1\r\n{\"ok\":\"tru\r\n"
                    b"14\r\ne\",\"mode\":\"chunked\"}\r\n"
                    b"0\r\nX-Trailer: done\r\n\r\n",
                ),
                (
                    "reject",
                    b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nContent-Length: 5\r\n\r\n"
                    b"5\r\nhello\r\n0\r\n\r\n",
                ),
                (
                    "reject",
                    b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                    b"a\r\ntrunc",
                ),
                (
                    "reject",
                    b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\n"
                    b"\xb0C",
                ),
            ]
            for mode, raw_resp in cases:
                srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
                srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                srv.bind(("127.0.0.1", 0))
                srv.listen(1)
                port = srv.getsockname()[1]

                def serve_once(sock=srv, payload=raw_resp):
                    try:
                        conn, _ = sock.accept()
                        with conn:
                            conn.settimeout(3.0)
                            try:
                                conn.recv(4096)
                            except OSError:
                                pass
                            conn.sendall(payload)
                    finally:
                        sock.close()

                t = threading.Thread(target=serve_once, daemon=True)
                t.start()
                res = subprocess.run([str(cli_bin), str(port), mode], capture_output=True, text=True, timeout=15)
                t.join(timeout=5)
                self.assertEqual(res.returncode, 0, f"mode={mode} failed rc={res.returncode}: {res.stderr}")
                self.assertIn("SALUS_TEST_OK", res.stdout, f"mode={mode} assertions failed:\n{res.stdout}\n{res.stderr}")

    def test_http_head_interim_100_timeout_and_server_framing(self):
        import socket

        probe_sal = """
module http_edge_probe;
import salus.http;
import salus.env;

export fn main() -> i32 {
    let port: i32 = text::parse_i32(env::arg(0));
    let mode: str = env::arg(1);
    if mode == "framing" {
        let req_cl = "POST /a HTTP/1.1\\r\\nContent-Length: 5\\r\\n\\r\\nhelloEXTRA";
        let r1 = http::parse_body_framed(req_cl);
        match r1 {
            Ok(b) => { if b != "hello" { return 61; } },
            Err(_) => { return 62; },
        }
        let req_ch = "POST /b HTTP/1.1\\r\\nTransfer-Encoding: chunked\\r\\n\\r\\n2\\r\\nhi\\r\\n0\\r\\n\\r\\n";
        let r2 = http::parse_body_framed(req_ch);
        match r2 {
            Ok(b) => { if b != "hi" { return 63; } },
            Err(_) => { return 64; },
        }
        let req_smug = "POST /c HTTP/1.1\\r\\nTransfer-Encoding: chunked\\r\\nContent-Length: 2\\r\\n\\r\\n0\\r\\n\\r\\n";
        let r3 = http::parse_body_framed(req_smug);
        match r3 {
            Ok(_) => { return 65; },
            Err(_) => {},
        }
        let req_dup_cl = "POST /d HTTP/1.1\\r\\nContent-Length: 2\\r\\nContent-Length: 5\\r\\n\\r\\nhello";
        match http::parse_body_framed(req_dup_cl) {
            Ok(_) => { return 71; },
            Err(_) => {},
        }
        let req_sp_colon = "POST /e HTTP/1.1\\r\\nContent-Length : 5\\r\\n\\r\\nhello";
        match http::parse_body_framed(req_sp_colon) {
            Ok(_) => { return 72; },
            Err(_) => {},
        }
        let req_obs_fold = "POST /f HTTP/1.1\\r\\nContent-Length: 5\\r\\n  continued\\r\\n\\r\\nhello";
        match http::parse_body_framed(req_obs_fold) {
            Ok(_) => { return 73; },
            Err(_) => {},
        }
        io::println("SALUS_TEST_OK");
        return 0;
    }
    let method: str = if mode == "head" { "HEAD" } else { "GET" };
    let resp: i32 = http::request(method, "127.0.0.1", port, "/probe", "text/plain", "", 400);
    if mode == "timeout" {
        if resp >= 0 {
            let _c: i32 = http::response_close(resp);
            return 66;
        }
        io::println("SALUS_TEST_OK");
        return 0;
    }
    if resp < 1 {
        return 67;
    }
    let st: i32 = http::response_status(resp);
    let body: str = http::response_body(resp);
    let _c: i32 = http::response_close(resp);
    if mode == "head" {
        if st != 200 || body != "" { return 68; }
        io::println("SALUS_TEST_OK");
        return 0;
    }
    if mode == "interim100" {
        if st != 200 || body != "done" { return 69; }
        io::println("SALUS_TEST_OK");
        return 0;
    }
    return 70;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj, ldflags = self._compile_shim(tmpdir)
            src = tmpdir / "http_edge_probe.sal"
            exe = tmpdir / "http_edge_probe"
            src.write_text(probe_sal, encoding="utf-8")
            self._build_salus(src, exe, shim_obj, ldflags)

            res_f = subprocess.run([str(exe), "0", "framing"], capture_output=True, text=True, timeout=15)
            self.assertEqual(res_f.returncode, 0, f"server framing failed rc={res_f.returncode}: {res_f.stderr}")
            self.assertIn("SALUS_TEST_OK", res_f.stdout, f"server framing assertions failed:\n{res_f.stdout}\n{res_f.stderr}")

            cases = [
                ("head", b"HTTP/1.1 200 OK\r\nContent-Length: 999\r\nConnection: close\r\n\r\n", False),
                ("interim100", b"HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nContent-Length: 4\r\nConnection: close\r\n\r\ndone", False),
                ("timeout", b"HTTP/1.1 200 OK\r\nConnection: close\r\n\r\npartial", True),
            ]
            for mode, raw_resp, stall in cases:
                srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
                srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                srv.bind(("127.0.0.1", 0))
                srv.listen(1)
                port = srv.getsockname()[1]

                def serve_once(payload=raw_resp, do_stall=stall, sock=srv):
                    try:
                        conn, _ = sock.accept()
                        conn.settimeout(3.0)
                        try:
                            conn.recv(4096)
                        except OSError:
                            pass
                        conn.sendall(payload)
                        if do_stall:
                            time.sleep(1.0)
                        conn.close()
                    finally:
                        sock.close()

                t = threading.Thread(target=serve_once, daemon=True)
                t.start()
                res = subprocess.run([str(exe), str(port), mode], capture_output=True, text=True, timeout=15)
                t.join(timeout=5)
                self.assertEqual(res.returncode, 0, f"mode={mode} failed rc={res.returncode}: {res.stderr}")
                self.assertIn("SALUS_TEST_OK", res.stdout, f"mode={mode} assertions failed:\n{res.stdout}\n{res.stderr}")

    def test_spawn_parallel_rejects_extern_ffi(self):
        src = """module par_ffi_reject;
import salus.tls;

fn bad_worker(h: i32) -> i32 {
    return tls::close(h);
}

async fn main() {
    task::scope(async |s| {
        s.spawn_parallel(bad_worker(1));
    }).await;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            prog = Path(tmp) / "par_ffi_reject.sal"
            prog.write_text(src, encoding="utf-8")
            res = subprocess.run([str(BINARY), "check", str(prog)], capture_output=True, text=True, timeout=15)
            self.assertNotEqual(res.returncode, 0, "spawn_parallel must reject transitive extern C FFI calls")
            self.assertIn('extern "C" FFI', res.stderr)

    def test_kcenon_network_adapter_guarded_syntax(self):
        cxx = find_cxx()
        if not cxx:
            self.skipTest("no C++ compiler found")
        self.assertTrue(ADAPTER_SRC.is_file())
        res = subprocess.run(
            [cxx, "-std=c++20", "-fsyntax-only", "-Wall", "-Wextra", "-Wpedantic", str(ADAPTER_SRC)],
            capture_output=True, text=True, timeout=30,
        )
        self.assertEqual(res.returncode, 0, f"network adapter syntax check failed:\n{res.stderr}")


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
