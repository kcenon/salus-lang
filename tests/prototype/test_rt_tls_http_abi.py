#!/usr/bin/env python3
"""Unit R2 tests: TLS 1.3 / mTLS and HTTP/1.1 runtime C ABI (salus_rt_tls_*, salus_rt_http_*),
stdlib/salus/{tls,http}.sal, and guarded kcenon::network adapter syntax.
"""
import http.server
import os
import shutil
import socket
import ssl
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
        "subjectAltName = IP:127.0.0.1,IP:::1,DNS:localhost\n"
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
import salus.tls;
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
        // Strict framing rejects trailing smuggled bytes, malformed request lines, and CL/TE in chunked trailers
        match http::parse_body_framed_strict("POST /a HTTP/1.1\\r\\nContent-Length: 5\\r\\n\\r\\nhelloEXTRA") {
            Ok(_) => { return 74; },
            Err(_) => {},
        }
        match http::parse_body_framed_strict("POST /b HTTP/1.1\\r\\nTransfer-Encoding: chunked\\r\\n\\r\\n0\\r\\n\\r\\nSMUGGLED") {
            Ok(_) => { return 75; },
            Err(_) => {},
        }
        match http::parse_body_framed("BADREQUESTLINE\\r\\nContent-Length: 0\\r\\n\\r\\n") {
            Ok(_) => { return 76; },
            Err(_) => {},
        }
        match http::parse_body_framed("POST /g HTTP/1.1\\r\\nTransfer-Encoding: chunked\\r\\n\\r\\n0\\r\\nContent-Length: 5\\r\\n\\r\\n") {
            Ok(_) => { return 77; },
            Err(_) => {},
        }
        // Mismatched partial client mTLS (cert without key) must fail closed (-1)
        if tls::connect("127.0.0.1", 443, "/nonexistent-ca.pem", "/only-cert.pem", "", 0, 100) != -1 {
            return 78;
        }
        // Unknown tls_profile must fail closed (-1)
        if tls::connect("127.0.0.1", 443, "/nonexistent-ca.pem", "", "", 99, 100) != -1 {
            return 79;
        }
        io::println("SALUS_TEST_OK");
        return 0;
    }
    let method: str = if mode == "head" { "HEAD" } else { "GET" };
    let resp: i32 = http::request(method, "127.0.0.1", port, "/probe", "text/plain", "", 400);
    if mode == "timeout" || mode == "reject" {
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
                ("reject", b"HTTP/1.1 200 OK\r\nX: a\rContent-Length: 4\r\n\r\ndone", False),
                ("reject", b"HTTP/1.1 200 OK\r\nTransfer-Encoding : chunked\r\n\r\n1\r\nA\r\n0\r\n\r\n", False),
                ("reject", b"HTTP/1.1 +200 OK\r\nContent-Length: 0\r\n\r\n", False),
                ("reject", b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2 ;ext\r\nhi\r\n0\r\n\r\n", False),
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

    def test_tls13_streaming_utf8_split_and_invalid_utf8(self):
        """N9-M1: 3-byte Korean UTF-8 split across 4096B, 16384B TLS 1.3 records, and 1-byte
        fragmented writes reassembles losslessly; invalid Latin-1 bytes fail closed returning ""."""
        server_c = r"""
#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/ssl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int write_all_ssl(SSL* ssl, const unsigned char* buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        int n = SSL_write(ssl, buf + off, (int)(len - off));
        if (n <= 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

int main(int argc, char** argv) {
    if (argc < 5) return 2;
    const char* cert = argv[1];
    const char* key = argv[2];
    const char* ca = argv[3];
    const char* port_path = argv[4];

    SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
    if (!ctx) return 3;
    SSL_CTX_set_min_proto_version(ctx, TLS1_3_VERSION);
    if (SSL_CTX_use_certificate_file(ctx, cert, SSL_FILETYPE_PEM) != 1 ||
        SSL_CTX_use_PrivateKey_file(ctx, key, SSL_FILETYPE_PEM) != 1 ||
        SSL_CTX_load_verify_locations(ctx, ca, NULL) != 1) {
        SSL_CTX_free(ctx);
        return 4;
    }
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, NULL);

    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (lfd < 0) return 5;
    int one = 1;
    setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(lfd, (struct sockaddr*)&addr, sizeof(addr)) != 0 || listen(lfd, 8) != 0) {
        close(lfd);
        return 6;
    }
    socklen_t alen = sizeof(addr);
    if (getsockname(lfd, (struct sockaddr*)&addr, &alen) != 0) return 7;
    FILE* pf = fopen(port_path, "w");
    if (!pf) return 8;
    fprintf(pf, "%d\n", (int)ntohs(addr.sin_port));
    fclose(pf);

    unsigned char* utf8_big = (unsigned char*)malloc(18000);
    if (!utf8_big) return 9;
    for (size_t i = 0; i < 6000; ++i) {
        utf8_big[i * 3 + 0] = 0xEA;
        utf8_big[i * 3 + 1] = 0xB0;
        utf8_big[i * 3 + 2] = 0x80;
    }

    for (int conn_idx = 0; conn_idx < 7; ++conn_idx) {
        int cfd = accept(lfd, NULL, NULL);
        if (cfd < 0) { free(utf8_big); close(lfd); SSL_CTX_free(ctx); return 10 + conn_idx; }
        if (conn_idx == 6) {
            /* N10-L5: silent TCP peer that never completes TLS handshake -> client must hit deadline (-2). */
            usleep(250000);
            close(cfd);
            continue;
        }
        SSL* ssl = SSL_new(ctx);
        SSL_set_fd(ssl, cfd);
        if (SSL_accept(ssl) == 1) {
            if (conn_idx == 0 || conn_idx == 1) {
                (void)write_all_ssl(ssl, utf8_big, 18000);
            } else if (conn_idx == 2) {
                /* 1-byte-at-a-time fragmented UTF-8 codepoint across 3 TLS records */
                const unsigned char ga[3] = {0xEA, 0xB0, 0x80};
                for (int b = 0; b < 3; ++b) {
                    (void)write_all_ssl(ssl, &ga[b], 1);
                    usleep(10000);
                }
            } else if (conn_idx == 3) {
                const unsigned char bad[2] = {0xB0, 'C'};
                (void)write_all_ssl(ssl, bad, 2);
            } else if (conn_idx == 4) {
                /* N10-L4(a): send first byte of "가", stall past client timeout, then send remaining 2 bytes */
                const unsigned char ga[3] = {0xEA, 0xB0, 0x80};
                (void)write_all_ssl(ssl, &ga[0], 1);
                usleep(220000);
                (void)write_all_ssl(ssl, &ga[1], 2);
            } else if (conn_idx == 5) {
                /* N10-L4(b): send 3-byte "가" for small max_bytes=2 -> max_bytes=1 -> max_bytes=64 */
                const unsigned char ga[3] = {0xEA, 0xB0, 0x80};
                (void)write_all_ssl(ssl, ga, 3);
            }
            SSL_shutdown(ssl);
        }
        SSL_free(ssl);
        close(cfd);
    }
    free(utf8_big);
    close(lfd);
    SSL_CTX_free(ctx);
    return 0;
}
"""
        client_sal = """module utf8_stream_client;
import salus.tls;
import salus.env;
import salus.strings;

fn read_all(port: i32, ca: str, cert: str, key: str, chunk: i32) -> str {
    let st: i32 = tls::connect("127.0.0.1", port, ca, cert, key, tls::profile_tls13(), 5000);
    if st < 1 {
        return "ERR_CONNECT";
    }
    var parts: Vec<str> = Vec::<str>::new();
    while true {
        let piece: str = tls::read_str(st, chunk, 5000);
        if text::byte_len(piece) == 0 {
            break;
        }
        parts.push(piece);
    }
    let _c: i32 = tls::close(st);
    return strings::concat_chunks(&parts);
}

export fn main() -> i32 {
    let port: i32 = text::parse_i32(env::arg(0));
    let ca: str = env::arg(1);
    let cert: str = env::arg(2);
    let key: str = env::arg(3);
    let expected: str = strings::repeat("가", 6000);
    if text::byte_len(expected) != 18000 {
        return 10;
    }

    let r4k: str = read_all(port, ca, cert, key, 4096);
    if text::byte_len(r4k) != 18000 || r4k != expected {
        return 11;
    }
    let r32k: str = read_all(port, ca, cert, key, 32768);
    if text::byte_len(r32k) != 18000 || r32k != expected {
        return 12;
    }
    let rfrag: str = read_all(port, ca, cert, key, 64);
    if rfrag != "가" {
        return 14;
    }
    let rbad: str = read_all(port, ca, cert, key, 64);
    if text::byte_len(rbad) != 0 {
        return 13;
    }
    // N10-L4(a): timeout with 1-byte UTF-8 carry must preserve carry for subsequent read
    let st_to: i32 = tls::connect("127.0.0.1", port, ca, cert, key, tls::profile_tls13(), 5000);
    if st_to < 1 { return 15; }
    let first_to: str = tls::read_str(st_to, 64, 80);
    if text::byte_len(first_to) != 0 { let _c: i32 = tls::close(st_to); return 16; }
    let recovered: str = tls::read_str(st_to, 64, 5000);
    let _c_to: i32 = tls::close(st_to);
    if recovered != "가" { return 17; }

    // N10-L4(b): small max_bytes (< 4) must preserve buffered prefix until caller passes >= 4
    let st_sm: i32 = tls::connect("127.0.0.1", port, ca, cert, key, tls::profile_tls13(), 5000);
    if st_sm < 1 { return 18; }
    if text::byte_len(tls::read_str(st_sm, 2, 5000)) != 0 { let _c: i32 = tls::close(st_sm); return 19; }
    if text::byte_len(tls::read_str(st_sm, 1, 5000)) != 0 { let _c: i32 = tls::close(st_sm); return 20; }
    let sm_ok: str = tls::read_str(st_sm, 64, 5000);
    let _c_sm: i32 = tls::close(st_sm);
    if sm_ok != "가" { return 21; }

    // N10-L5: TLS handshake total monotonic deadline must return SALUS_NET_ERR_TIMEOUT (-2)
    let hs_to: i32 = tls::connect("127.0.0.1", port, ca, cert, key, tls::profile_tls13(), 80);
    if hs_to != -2 { return 22; }

    io::println("SALUS_TEST_OK");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            cc = find_cc()
            flags = find_openssl_flags()
            if not cc or not flags:
                self.skipTest("OpenSSL 3 development headers or C compiler not found")
            cflags, ldflags = flags
            shim_obj, ldflags = self._compile_shim(tmpdir)
            certs = generate_mtls_certs(tmpdir)
            if certs is None:
                self.skipTest("openssl CLI not available")

            srv_c = tmpdir / "utf8_srv.c"
            srv_bin = tmpdir / "utf8_srv"
            srv_c.write_text(server_c, encoding="utf-8")
            sc = subprocess.run(
                [cc, "-O2", *cflags, str(srv_c), "-o", str(srv_bin), *ldflags],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(sc.returncode, 0, f"utf8 test server compile failed:\n{sc.stderr}")

            src = tmpdir / "utf8_client.sal"
            exe = tmpdir / "utf8_client"
            src.write_text(client_sal, encoding="utf-8")
            self._build_salus(src, exe, shim_obj, ldflags)

            port_file = tmpdir / "port.txt"
            srv = subprocess.Popen(
                [str(srv_bin), certs["server_cert"], certs["server_key"], certs["ca"], str(port_file)],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            )
            try:
                deadline = time.time() + 5.0
                while not port_file.is_file() and time.time() < deadline:
                    time.sleep(0.05)
                self.assertTrue(port_file.is_file(), "TLS utf8 test server did not write bound port")
                port = port_file.read_text(encoding="utf-8").strip()

                res = subprocess.run(
                    [str(exe), port, certs["ca"], certs["client_cert"], certs["client_key"]],
                    capture_output=True, text=True, timeout=20,
                )
                self.assertEqual(res.returncode, 0, f"utf8 stream client failed rc={res.returncode}: {res.stderr}")
                self.assertIn("SALUS_TEST_OK", res.stdout, f"stdout={res.stdout!r}\nstderr={res.stderr!r}")
            finally:
                srv.communicate(timeout=5)
                self.assertEqual(srv.returncode, 0, f"utf8 test server failed rc={srv.returncode}")

    def test_tls_slow_drip_record_deadline_and_listen_parity(self):
        """N11-L1 + N11-L3: mid-record 1-byte slow drip must honor total deadline, and tls_listen handles ::1 / EADDRINUSE (-3)."""
        if not BINARY.exists():
            self.skipTest("salus compiler binary not built")
        drip_server_c = r"""
#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/ssl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(int argc, char** argv) {
    if (argc < 5) return 2;
    signal(SIGPIPE, SIG_IGN);
    const char* cert = argv[1];
    const char* key = argv[2];
    const char* ca = argv[3];
    const char* port_path = argv[4];

    SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
    if (!ctx) return 3;
    SSL_CTX_set_min_proto_version(ctx, TLS1_3_VERSION);
    if (SSL_CTX_use_certificate_chain_file(ctx, cert) != 1 ||
        SSL_CTX_use_PrivateKey_file(ctx, key, SSL_FILETYPE_PEM) != 1 ||
        SSL_CTX_load_verify_locations(ctx, ca, NULL) != 1) return 4;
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
    FILE* pf = fopen(port_path, "w");
    if (!pf) return 8;
    fprintf(pf, "%d\n", (int)ntohs(addr.sin_port));
    fclose(pf);

    int cfd = accept(lfd, NULL, NULL);
    if (cfd < 0) return 9;
    SSL* ssl = SSL_new(ctx);
    SSL_set_fd(ssl, cfd);
    if (SSL_accept(ssl) == 1) {
        /* Emit a 5-byte TLS 1.3 record header promising 512 bytes, then drip 1 byte every 35 ms. */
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
    close(lfd);
    SSL_CTX_free(ctx);
    return 0;
}
"""
        client_sal = r"""module slow_drip_client;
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

    // N11-L1: mid-record 1-byte slow drip must return "" at monotonic deadline (~180 ms), not stretch.
    let st: i32 = tls::connect("127.0.0.1", port, ca, cert, key, tls::profile_tls13(), 5000);
    if st < 1 { return 10; }
    let chunk: str = tls::read_str(st, 4096, 180);
    let _c: i32 = tls::close(st);
    if text::byte_len(chunk) != 0 { return 11; }

    // N11-L3: duplicate bind on active 127.0.0.1 listener port returns SALUS_NET_ERR_CONNECT (-3).
    let l1: i32 = tls::listen("127.0.0.1", 0, srv_cert, srv_key, "", tls::profile_tls13());
    if l1 < 1 { return 12; }
    let lport: i32 = tls::listener_port(l1);
    if lport < 1 { let _x: i32 = tls::close(l1); return 13; }
    let dup: i32 = tls::listen("127.0.0.1", lport, srv_cert, srv_key, "", tls::profile_tls13());
    let _c1: i32 = tls::close(l1);
    if dup != -3 { return 14; }

    // N11-L3: IPv6 loopback listener (::1) succeeds on both backends.
    if check_ipv6 == 1 {
        let l6: i32 = tls::listen("::1", 0, srv_cert, srv_key, "", tls::profile_tls13());
        if l6 < 1 { return 15; }
        let p6: i32 = tls::listener_port(l6);
        let _c6: i32 = tls::close(l6);
        if p6 < 1 { return 16; }
    }

    io::println("SALUS_DRIP_AND_LISTEN_OK");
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
            tmpdir = Path(tmp)
            cc = find_cc()
            flags = find_openssl_flags()
            if not cc or not flags:
                self.skipTest("OpenSSL 3 development headers or C compiler not found")
            cflags, ldflags = flags
            shim_obj, ldflags = self._compile_shim(tmpdir)
            certs = generate_mtls_certs(tmpdir)
            if certs is None:
                self.skipTest("openssl CLI not available")

            srv_c = tmpdir / "drip_srv.c"
            srv_bin = tmpdir / "drip_srv"
            srv_c.write_text(drip_server_c, encoding="utf-8")
            sc = subprocess.run(
                [cc, "-O2", *cflags, str(srv_c), "-o", str(srv_bin), *ldflags],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(sc.returncode, 0, f"drip test server compile failed:\n{sc.stderr}")

            src = tmpdir / "drip_client.sal"
            exe = tmpdir / "drip_client"
            src.write_text(client_sal, encoding="utf-8")
            self._build_salus(src, exe, shim_obj, ldflags)

            port_file = tmpdir / "port.txt"
            srv = subprocess.Popen(
                [str(srv_bin), certs["server_cert"], certs["server_key"], certs["ca"], str(port_file)],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            )
            try:
                deadline = time.time() + 5.0
                while not port_file.is_file() and time.time() < deadline:
                    time.sleep(0.05)
                self.assertTrue(port_file.is_file(), "TLS drip test server did not write bound port")
                port = port_file.read_text(encoding="utf-8").strip()

                t0 = time.monotonic()
                res = subprocess.run(
                    [str(exe), port, certs["ca"], certs["client_cert"], certs["client_key"],
                     certs["server_cert"], certs["server_key"], "1" if has_ipv6 else "0"],
                    capture_output=True, text=True, timeout=15,
                )
                elapsed = time.monotonic() - t0
                self.assertEqual(res.returncode, 0, f"drip client failed rc={res.returncode}: {res.stderr}")
                self.assertIn("SALUS_DRIP_AND_LISTEN_OK", res.stdout)
                self.assertLess(
                    elapsed, 0.85,
                    f"mid-record slow drip stretched SSL_read past total deadline: elapsed={elapsed:.3f}s",
                )
            finally:
                srv.communicate(timeout=5)
                self.assertEqual(srv.returncode, 0, f"drip test server failed rc={srv.returncode}")

    def test_ipv6_host_bracketing_and_ip_sni_omission(self):
        """N12-L1: IPv6 Host: [::1]:port bracketing (RFC 9110) and IP-literal SNI omission (RFC 6066)."""
        if not BINARY.is_file():
            self.skipTest(f"salus binary not built at {BINARY}")
        cc = find_cc()
        flags = find_openssl_flags()
        if not cc or not flags:
            self.skipTest("OpenSSL 3 development headers or C compiler not found")
        cflags, ldflags = flags

        has_ipv6 = False
        try:
            s6 = socket.socket(socket.AF_INET6, socket.SOCK_STREAM)
            s6.bind(("::1", 0))
            s6.close()
            has_ipv6 = True
        except OSError:
            has_ipv6 = False

        sni_probe_c = r"""
#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/ssl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(int argc, char** argv) {
    if (argc < 5) return 2;
    const int use_v6 = atoi(argv[4]);
    SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
    if (!ctx) return 3;
    if (SSL_CTX_use_certificate_chain_file(ctx, argv[1]) != 1 ||
        SSL_CTX_use_PrivateKey_file(ctx, argv[2], SSL_FILETYPE_PEM) != 1) return 4;

    int lfd = -1;
    int port = 0;
    if (use_v6) {
        lfd = socket(AF_INET6, SOCK_STREAM, 0);
        if (lfd < 0) return 5;
        int one = 1;
        setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        struct sockaddr_in6 addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin6_family = AF_INET6;
        inet_pton(AF_INET6, "::1", &addr.sin6_addr);
        if (bind(lfd, (struct sockaddr*)&addr, sizeof(addr)) != 0 || listen(lfd, 8) != 0) return 6;
        socklen_t alen = sizeof(addr);
        if (getsockname(lfd, (struct sockaddr*)&addr, &alen) != 0) return 7;
        port = ntohs(addr.sin6_port);
    } else {
        lfd = socket(AF_INET, SOCK_STREAM, 0);
        if (lfd < 0) return 5;
        int one = 1;
        setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(lfd, (struct sockaddr*)&addr, sizeof(addr)) != 0 || listen(lfd, 8) != 0) return 6;
        socklen_t alen = sizeof(addr);
        if (getsockname(lfd, (struct sockaddr*)&addr, &alen) != 0) return 7;
        port = ntohs(addr.sin_port);
    }

    FILE* pf = fopen(argv[3], "w");
    if (!pf) return 8;
    fprintf(pf, "%d", port);
    fclose(pf);

    for (int i = 0; i < 2; ++i) {
        int cfd = accept(lfd, NULL, NULL);
        if (cfd < 0) return 9;
        SSL* ssl = SSL_new(ctx);
        SSL_set_fd(ssl, cfd);
        if (SSL_accept(ssl) != 1) return 10;
        const char* sni = SSL_get_servername(ssl, TLSEXT_NAMETYPE_host_name);
        char req_buf[2048];
        memset(req_buf, 0, sizeof(req_buf));
        int rn = SSL_read(ssl, req_buf, (int)sizeof(req_buf) - 1);
        const char* sni_tag = sni ? sni : "<none>";
        char body[512];
        const char* host_line = strstr(req_buf, "\r\nHost: ");
        char host_val[256];
        memset(host_val, 0, sizeof(host_val));
        if (host_line && rn > 0) {
            host_line += 8;
            const char* eol = strstr(host_line, "\r\n");
            size_t hlen = eol ? (size_t)(eol - host_line) : 0;
            if (hlen >= sizeof(host_val)) hlen = sizeof(host_val) - 1;
            memcpy(host_val, host_line, hlen);
        }
        int blen = snprintf(body, sizeof(body), "sni=%s;host=%s", sni_tag, host_val);
        char resp[1024];
        int rlen = snprintf(
            resp, sizeof(resp),
            "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",
            blen, body);
        SSL_write(ssl, resp, rlen);
        SSL_shutdown(ssl);
        SSL_free(ssl);
        close(cfd);
    }
    close(lfd);
    SSL_CTX_free(ctx);
    return 0;
}
"""
        probe_sal = """
module n12_l1_probe;
import salus.http;
import salus.env;
import salus.strings;

fn parse_port(s: str) -> i32 {
    match strings::parse_i32(s) {
        Some(v) => v,
        None => 0,
    }
}

export fn main() -> i32 {
    let v4_port: i32 = parse_port(env::arg(0));
    let v6_port: i32 = parse_port(env::arg(1));
    let ca: str = env::arg(2);

    let r_ip4: i32 = http::https_request("GET", "127.0.0.1", v4_port, "/p", "text/plain", "", ca, "", "", 3000);
    if r_ip4 < 1 { return 11; }
    let b_ip4: str = http::response_body(r_ip4);
    let _ = http::response_close(r_ip4);
    if !strings::contains(b_ip4, "sni=<none>;host=127.0.0.1:") { return 12; }

    let r_dns: i32 = http::https_request("GET", "localhost", v4_port, "/p", "text/plain", "", ca, "", "", 3000);
    if r_dns < 1 { return 13; }
    let b_dns: str = http::response_body(r_dns);
    let _ = http::response_close(r_dns);
    if !strings::contains(b_dns, "sni=localhost;host=localhost:") { return 14; }

    if v6_port > 0 {
        let r_v6_raw: i32 = http::https_request("GET", "::1", v6_port, "/p", "text/plain", "", ca, "", "", 3000);
        if r_v6_raw < 1 { return 21; }
        let b_v6_raw: str = http::response_body(r_v6_raw);
        let _ = http::response_close(r_v6_raw);
        if !strings::contains(b_v6_raw, "sni=<none>;host=[::1]:") { return 22; }

        let r_v6_brk: i32 = http::https_request("GET", "[::1]", v6_port, "/p", "text/plain", "", ca, "", "", 3000);
        if r_v6_brk < 1 { return 23; }
        let b_v6_brk: str = http::response_body(r_v6_brk);
        let _ = http::response_close(r_v6_brk);
        if !strings::contains(b_v6_brk, "sni=<none>;host=[::1]:") { return 24; }
    }
    io::println("SALUS_N12_L1_OK");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj, ldflags = self._compile_shim(tmpdir)
            certs = generate_mtls_certs(tmpdir)
            if certs is None:
                self.skipTest("openssl CLI not available")

            srv_c = tmpdir / "sni_srv.c"
            srv_bin = tmpdir / "sni_srv"
            srv_c.write_text(sni_probe_c, encoding="utf-8")
            sc = subprocess.run(
                [cc, "-O2", *cflags, str(srv_c), "-o", str(srv_bin), *ldflags],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(sc.returncode, 0, f"sni probe server compile failed:\n{sc.stderr}")

            src = tmpdir / "n12_l1_probe.sal"
            exe = tmpdir / "n12_l1_probe"
            src.write_text(probe_sal, encoding="utf-8")
            self._build_salus(src, exe, shim_obj, ldflags)

            pf4 = tmpdir / "port4.txt"
            srv4 = subprocess.Popen(
                [str(srv_bin), certs["server_cert"], certs["server_key"], str(pf4), "0"],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            )
            srv6 = None
            pf6 = tmpdir / "port6.txt"
            if has_ipv6:
                srv6 = subprocess.Popen(
                    [str(srv_bin), certs["server_cert"], certs["server_key"], str(pf6), "1"],
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                )
            try:
                deadline = time.time() + 5.0
                while not pf4.is_file() and time.time() < deadline:
                    time.sleep(0.05)
                self.assertTrue(pf4.is_file(), "IPv4 SNI probe server did not bind")
                port4 = pf4.read_text(encoding="utf-8").strip()
                port6 = "0"
                if srv6 is not None:
                    while not pf6.is_file() and time.time() < deadline:
                        time.sleep(0.05)
                    self.assertTrue(pf6.is_file(), "IPv6 SNI probe server did not bind")
                    port6 = pf6.read_text(encoding="utf-8").strip()

                res = subprocess.run(
                    [str(exe), port4, port6, certs["ca"]],
                    capture_output=True, text=True, timeout=15,
                )
                self.assertEqual(res.returncode, 0, f"N12-L1 probe failed rc={res.returncode}: {res.stderr}")
                self.assertIn("SALUS_N12_L1_OK", res.stdout)
            finally:
                srv4.communicate(timeout=5)
                if srv6 is not None:
                    srv6.communicate(timeout=5)
                    self.assertEqual(srv6.returncode, 0)
                self.assertEqual(srv4.returncode, 0)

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

    def test_http_custom_headers_binary_payload_and_system_ca(self):
        cc = find_cc()
        ssl_flags = find_openssl_flags()
        if not cc or not ssl_flags:
            self.skipTest("OpenSSL 3 development headers or C compiler not found")

        received = {}

        class ExHandler(http.server.BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, fmt, *args):
                pass

            def do_POST(self):
                cl = int(self.headers.get("Content-Length", "0"))
                body = self.rfile.read(cl)
                received[self.path] = {
                    "auth": self.headers.get("Authorization", ""),
                    "accept": self.headers.get("Accept", ""),
                    "if_match": self.headers.get("If-Match", ""),
                    "ct": self.headers.get("Content-Type", ""),
                    "req_body": body,
                }

                if self.path == "/chunked-bin":
                    payload = b"\x00\xaa\xbb\x00\x7f"
                    self.send_response(200, "OK")
                    self.send_header("Content-Type", "application/octet-stream")
                    self.send_header("Transfer-Encoding", "chunked")
                    self.send_header("ETag", '"chunk-1"')
                    self.send_header("Connection", "close")
                    self.end_headers()
                    chunk = f"{len(payload):x}\r\n".encode("ascii") + payload + b"\r\n0\r\n\r\n"
                    self.wfile.write(chunk)
                    return

                resp_bytes = b"\x00\x01\xfe\x00\xff"
                self.send_response(201, "Created")
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Location", "/Observation/1")
                self.send_header("ETag", '"rev-2"')
                self.send_header("Retry-After", "5")
                self.send_header("Content-Length", str(len(resp_bytes)))
                self.send_header("Connection", "close")
                self.end_headers()
                self.wfile.write(resp_bytes)

        client_sal = """
module http_ex_client;
import salus.http;
import salus.tls;
import salus.env;

export fn main() -> i32 {
    let port: i32 = text::parse_i32(env::arg(0));
    let tls_port: i32 = text::parse_i32(env::arg(1));
    let ca: str = env::arg(2);
    let cert: str = env::arg(3);
    let key: str = env::arg(4);

    // Forbidden header overrides & malformed hex / CRLF injection fail closed (-1).
    if http::request_ex("POST", "127.0.0.1", port, "/bin", "application/json", "Host: evil.local", "{}", false, 2000) != -1 { return 10; }
    if http::request_ex("POST", "127.0.0.1", port, "/bin", "application/json", "Content-Length: 99", "{}", false, 2000) != -1 { return 11; }
    if http::request_ex("POST", "127.0.0.1", port, "/bin", "application/json", "Transfer-Encoding: chunked", "{}", false, 2000) != -1 { return 12; }
    if http::request_ex("POST", "127.0.0.1", port, "/bin", "application/json", "Content-Type: text/plain", "{}", false, 2000) != -1 { return 13; }
    if http::request_ex("POST", "127.0.0.1", port, "/bin", "application/json", "X-Bad: a\\nb", "{}", false, 2000) != -1 { return 14; }
    if http::request_ex("POST", "127.0.0.1", port, "/bin", "application/json", "bad name: v", "{}", false, 2000) != -1 { return 15; }
    if http::request_ex("POST", "127.0.0.1", port, "/bin", "application/octet-stream", "", "abc", true, 2000) != -1 { return 16; }

    let hdrs: str = "Authorization: Bearer tok-99\\r\\nAccept: application/fhir+json\\r\\nIf-Match: W/\\"v1\\"";
    let rh: i32 = http::request_ex("POST", "127.0.0.1", port, "/bin", "application/octet-stream", hdrs, "00ff01007f80", true, 3000);
    if rh < 1 { return 17; }
    if http::response_status(rh) != 201 { return 18; }
    if http::response_header(rh, "location") != "/Observation/1" { return 19; }
    if http::response_header(rh, "ETag") != "\\"rev-2\\"" { return 20; }
    if http::response_header(rh, "Retry-After") != "5" { return 21; }
    if http::response_header(rh, "X-Missing") != "" { return 22; }
    if http::response_body_len(rh) != 5 { return 23; }
    if http::response_body_hex(rh) != "0001fe00ff" { return 24; }
    if http::response_body(rh) != "" { return 25; }
    let all_hdrs: str = http::response_headers(rh);
    if text::index_of(all_hdrs, "Location: /Observation/1") < 0 { return 26; }
    if http::response_close(rh) != 0 { return 27; }

    let ch: i32 = http::request_ex("POST", "127.0.0.1", port, "/chunked-bin", "application/octet-stream", "", "0011", true, 3000);
    if ch < 1 { return 28; }
    if http::response_status(ch) != 200 { return 29; }
    if http::response_header(ch, "ETag") != "\\"chunk-1\\"" { return 30; }
    if http::response_body_hex(ch) != "00aabb007f" { return 31; }
    if http::response_close(ch) != 0 { return 32; }

    // HTTPS mTLS binary + custom response headers
    let sh: i32 = http::https_request_ex(
        "POST", "127.0.0.1", tls_port, "/mtls-bin", "application/octet-stream",
        "Authorization: Bearer m1", "00010200ff", true, ca, cert, key, 3000
    );
    if sh < 1 { return 33; }
    if http::response_status(sh) != 201 { return 34; }
    if http::response_header(sh, "Location") != "/Binary/7" { return 35; }
    if http::response_body_hex(sh) != "ff008000aa" { return 36; }
    if http::response_close(sh) != 0 { return 37; }

    // @system CA sentinel rejects self-signed cert via verification failure (-4), not invalid arg (-1)
    if tls::connect("127.0.0.1", tls_port, tls::system_ca(), "", "", tls::profile_tls13(), 3000) != -4 { return 38; }
    if http::https_request_ex(
        "GET", "127.0.0.1", tls_port, "/", "text/plain", "", "", false, tls::system_ca(), "", "", 3000
    ) != -4 { return 39; }

    io::println("HTTP_EX_AND_SYSTEM_CA_OK");
    return 0;
}
"""
        tls_srv_sal = """
module mtls_ex_srv;
import salus.tls;
import salus.http;
import salus.fs;
import salus.env;

export fn main() -> i32 {
    let cert: str = env::arg(0);
    let key: str = env::arg(1);
    let ca: str = env::arg(2);
    let pf: str = env::arg(3);
    let l: i32 = tls::listen("127.0.0.1", 0, cert, key, ca, tls::profile_tls13());
    if l < 1 { return 10; }
    let p: i32 = tls::listener_port(l);
    let _w: i32 = fs::write_text(pf, f"{p}\\n");

    let c1: i32 = tls::accept(l, 5000);
    if c1 < 1 { let _c: i32 = tls::close(l); return 11; }
    let _req: str = tls::read_str(c1, 4096, 5000);
    let wrc: i32 = http::send_tls_response_ex(
        c1, 201, "application/octet-stream", "Location: /Binary/7\\r\\nETag: \\"mtls-7\\"", "ff008000aa", true, 3000
    );
    let _sc: i32 = tls::close(c1);

    // Next connections: 2 @system CA verification probes failing at handshake
    let _p1: i32 = tls::accept(l, 3000);
    let _p2: i32 = tls::accept(l, 3000);
    let _lc: i32 = tls::close(l);
    if wrc <= 0 { return 12; }
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj, ldflags = self._compile_shim(tmpdir)
            certs = generate_mtls_certs(tmpdir)
            if certs is None:
                self.skipTest("openssl CLI not available")

            cli_src = tmpdir / "http_ex_cli.sal"
            cli_bin = tmpdir / "http_ex_cli"
            srv_src = tmpdir / "mtls_ex_srv.sal"
            srv_bin = tmpdir / "mtls_ex_srv"
            cli_src.write_text(client_sal, encoding="utf-8")
            srv_src.write_text(tls_srv_sal, encoding="utf-8")
            self._build_salus(cli_src, cli_bin, shim_obj, ldflags)
            self._build_salus(srv_src, srv_bin, shim_obj, ldflags)

            http_srv = http.server.HTTPServer(("127.0.0.1", 0), ExHandler)
            http_port = http_srv.server_address[1]
            http_thr = threading.Thread(target=http_srv.serve_forever, daemon=True)
            http_thr.start()

            pf = tmpdir / "tls_port.txt"
            tls_proc = subprocess.Popen(
                [str(srv_bin), certs["server_cert"], certs["server_key"], certs["ca"], str(pf)],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            )
            try:
                deadline = time.time() + 5.0
                while not pf.is_file() and time.time() < deadline:
                    time.sleep(0.05)
                self.assertTrue(pf.is_file())
                tls_port = pf.read_text(encoding="utf-8").strip()
                res = subprocess.run(
                    [str(cli_bin), str(http_port), tls_port, certs["ca"], certs["client_cert"], certs["client_key"]],
                    capture_output=True, text=True, timeout=20,
                )
                self.assertEqual(res.returncode, 0, f"http_ex client failed rc={res.returncode}: {res.stderr}")
                self.assertIn("HTTP_EX_AND_SYSTEM_CA_OK", res.stdout)
                self.assertIn("/bin", received)
                self.assertEqual(received["/bin"]["auth"], "Bearer tok-99")
                self.assertEqual(received["/bin"]["accept"], "application/fhir+json")
                self.assertEqual(received["/bin"]["if_match"], 'W/"v1"')
                self.assertEqual(received["/bin"]["ct"], "application/octet-stream")
                self.assertEqual(received["/bin"]["req_body"], b"\x00\xff\x01\x00\x7f\x80")
                self.assertIn("/chunked-bin", received)
                self.assertEqual(received["/chunked-bin"]["req_body"], b"\x00\x11")
            finally:
                http_srv.shutdown()
                http_srv.server_close()
                tls_proc.communicate(timeout=10)
                self.assertEqual(tls_proc.returncode, 0, f"mtls_ex_srv stderr: {tls_proc.stderr}")

    def test_tls12_profile_negative_timeout_mtls_missing_cert_and_tls10_rejection(self):
        srv_sal = """
module tls_policy_srv;
import salus.tls;
import salus.env;
import salus.fs;

export fn main() -> i32 {
    let cert: str = env::arg(0);
    let key: str = env::arg(1);
    let ca: str = env::arg(2);
    let prof: i32 = text::parse_i32(env::arg(3));
    let pf: str = env::arg(4);

    if tls::listen("127.0.0.1", 0, cert, key, ca, 99) != -1 { return 10; }
    let listener: i32 = tls::listen("127.0.0.1", 0, cert, key, ca, prof);
    if listener < 1 { return 11; }
    if tls::accept(listener, 0) != -1 { let _c = tls::close(listener); return 12; }
    if tls::accept(listener, -1) != -1 { let _c = tls::close(listener); return 13; }

    let port: i32 = tls::listener_port(listener);
    let _w: i32 = fs::write_text(pf, f"{port}\\n");

    // 1. Client without client certificate must fail mTLS accept (< 0).
    let no_cert: i32 = tls::accept(listener, 5000);
    if no_cert >= 0 { let _c1 = tls::close(no_cert); let _c2 = tls::close(listener); return 14; }

    // 2. Legacy TLS 1.0 ClientHello must fail accept (< 0).
    let legacy_ch: i32 = tls::accept(listener, 5000);
    if legacy_ch >= 0 { let _c1 = tls::close(legacy_ch); let _c2 = tls::close(listener); return 15; }

    // 3. Valid mTLS client succeeds and reports negotiated protocol.
    let ok_s: i32 = tls::accept(listener, 5000);
    if ok_s < 1 { let _c = tls::close(listener); return 16; }
    let ver: str = tls::protocol_version(ok_s);
    if prof == tls::profile_tls13() {
        if ver != "TLSv1.3" { let _c1 = tls::close(ok_s); let _c2 = tls::close(listener); return 17; }
    } else {
        if ver != "TLSv1.3" && ver != "TLSv1.2" { let _c1 = tls::close(ok_s); let _c2 = tls::close(listener); return 18; }
    }
    let ping: str = tls::read_str(ok_s, 64, 5000);
    if ping != "PING" { let _c1 = tls::close(ok_s); let _c2 = tls::close(listener); return 19; }
    let wr: i32 = tls::write_str(ok_s, f"PONG:{ver}", 5000);
    let _sc: i32 = tls::close(ok_s);
    let _lc: i32 = tls::close(listener);
    if wr <= 0 { return 20; }
    return 0;
}
"""
        cli_sal = """
module tls_policy_cli;
import salus.tls;
import salus.env;

export fn main() -> i32 {
    let mode: str = env::arg(0);
    let port: i32 = text::parse_i32(env::arg(1));
    let ca: str = env::arg(2);
    let cert: str = env::arg(3);
    let key: str = env::arg(4);
    let prof: i32 = text::parse_i32(env::arg(5));

    if mode == "probes" {
        if tls::connect("127.0.0.1", port, ca, cert, key, 99, 2000) != -1 { return 30; }
        if tls::connect("127.0.0.1", port, ca, cert, key, prof, -1) != -1 { return 31; }
        let no_cert: i32 = tls::connect("127.0.0.1", port, ca, "", "", prof, 3000);
        if no_cert >= 1 {
            let _w: i32 = tls::write_str(no_cert, "NO_CERT", 1500);
            let r: str = tls::read_str(no_cert, 64, 1500);
            let _c: i32 = tls::close(no_cert);
            if r != "" { return 32; }
        }
        io::println("PROBES_OK");
        return 0;
    }

    if mode == "valid" {
        let s: i32 = tls::connect("127.0.0.1", port, ca, cert, key, prof, 5000);
        if s < 1 { return 33; }
        if tls::write_str(s, "PING", 5000) != 4 { let _c = tls::close(s); return 34; }
        let resp: str = tls::read_str(s, 64, 5000);
        let _c: i32 = tls::close(s);
        if !text::starts_with(resp, "PONG:TLSv1.") { return 35; }
        io::println(resp);
        return 0;
    }
    return 39;
}
"""
        # Minimal TLS 1.0 (0x0301) ClientHello without modern versions extension.
        legacy_client_hello = bytes.fromhex(
            "16030100310100002d0301"
            + "00" * 32
            + "000004002f00350100"
            + "0000"
        )
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj, ldflags = self._compile_shim(tmpdir)
            certs = generate_mtls_certs(tmpdir)
            if certs is None:
                self.skipTest("openssl CLI not available")

            srv_src = tmpdir / "tls_policy_srv.sal"
            cli_src = tmpdir / "tls_policy_cli.sal"
            srv_bin = tmpdir / "tls_policy_srv"
            cli_bin = tmpdir / "tls_policy_cli"
            srv_src.write_text(srv_sal, encoding="utf-8")
            cli_src.write_text(cli_sal, encoding="utf-8")
            self._build_salus(srv_src, srv_bin, shim_obj, ldflags)
            self._build_salus(cli_src, cli_bin, shim_obj, ldflags)

            for profile_name, prof_val in (("tls12_min", "1"), ("tls13", "0")):
                with self.subTest(profile=profile_name):
                    pf = tmpdir / f"port_{profile_name}.txt"
                    srv = subprocess.Popen(
                        [str(srv_bin), certs["server_cert"], certs["server_key"], certs["ca"], prof_val, str(pf)],
                        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                    )
                    try:
                        deadline = time.time() + 5.0
                        while not pf.is_file() and time.time() < deadline:
                            time.sleep(0.05)
                        self.assertTrue(pf.is_file(), f"server failed to bind ({profile_name})")
                        port_str = pf.read_text(encoding="utf-8").strip()

                        p_res = subprocess.run(
                            [str(cli_bin), "probes", port_str, certs["ca"], certs["client_cert"], certs["client_key"], prof_val],
                            capture_output=True, text=True, timeout=15,
                        )
                        self.assertEqual(p_res.returncode, 0, f"probes failed ({profile_name}): {p_res.stdout} {p_res.stderr}")
                        self.assertIn("PROBES_OK", p_res.stdout)

                        with socket.create_connection(("127.0.0.1", int(port_str)), timeout=5.0) as sock:
                            sock.sendall(legacy_client_hello)
                            peer_reply = sock.recv(64)
                            if peer_reply:
                                # Expect TLS fatal alert (0x15) rather than a ServerHello (0x16).
                                self.assertEqual(peer_reply[0], 0x15)

                        v_res = subprocess.run(
                            [str(cli_bin), "valid", port_str, certs["ca"], certs["client_cert"], certs["client_key"], prof_val],
                            capture_output=True, text=True, timeout=15,
                        )
                        self.assertEqual(v_res.returncode, 0, f"valid failed ({profile_name}): {v_res.stdout} {v_res.stderr}")
                        self.assertIn("PONG:TLSv1.", v_res.stdout)
                    finally:
                        srv.communicate(timeout=10)
                        self.assertEqual(srv.returncode, 0, f"tls_policy_srv ({profile_name}) rc={srv.returncode} stderr={srv.stderr}")

    def test_tls_binary_bytes_and_read_str_checked(self):
        if not BINARY.is_file():
            self.skipTest("prototype binary not built")
        cli_sal = r"""
module tls_bin_checked;
import salus.tls;
import salus.env;
import salus.strings;

fn main() -> i32 {
    if env::arg_count() < 4 { return 10; }
    let port = strings::parse_i32(env::arg(0)).unwrap_or(0);
    let ca_pem = env::arg(1);
    let c_cert = env::arg(2);
    let c_key = env::arg(3);

    // Connection 1: binary Vec<i32> write_bytes / read_bytes preserving 0x00, 0x80, 0xFF.
    match tls::connect_raii("127.0.0.1", port, ca_pem, c_cert, c_key, tls::profile_tls13(), 3000) {
        Err(_) => { return 20; },
        Ok(raw1) => {
            var s1 = raw1;
            var payload: Vec<i32> = Vec::<i32>::new();
            payload.push(0);
            payload.push(1);
            payload.push(128);
            payload.push(255);
            payload.push(0);
            payload.push(65);
            match s1.write_bytes(&payload, 3000) {
                Err(_) => { return 21; },
                Ok(n) => { if n != 6 { return 22; } },
            }
            match s1.read_bytes(16, 3000) {
                Err(_) => { return 23; },
                Ok(None) => { return 24; },
                Ok(Some(got)) => {
                    if got.len() != 6 || got[0] != 0 || got[2] != 128 || got[3] != 255 || got[4] != 0 || got[5] != 65 {
                        return 25;
                    }
                },
            }
            match s1.read_bytes(16, 3000) {
                Ok(None) => {},
                _ => { return 26; },
            }
        },
    }

    // Connection 2: read_checked valid UTF-8 then clean EOF Ok(None).
    match tls::connect_raii("127.0.0.1", port, ca_pem, c_cert, c_key, tls::profile_tls13(), 3000) {
        Err(_) => { return 30; },
        Ok(raw2) => {
            var s2 = raw2;
            match s2.read_checked(32, 3000) {
                Ok(Some(msg)) => { if msg != "hello-checked" { return 31; } },
                _ => { return 32; },
            }
            match s2.read_checked(32, 3000) {
                Ok(None) => {},
                _ => { return 33; },
            }
        },
    }

    // Connection 3: timeout (-2) then invalid UTF-8 (err_utf8 == -11).
    match tls::connect_raii("127.0.0.1", port, ca_pem, c_cert, c_key, tls::profile_tls13(), 3000) {
        Err(_) => { return 40; },
        Ok(raw3) => {
            var s3 = raw3;
            match s3.read_checked(16, 60) {
                Err(e) => { if e.code != tls::err_timeout() { return 41; } },
                _ => { return 42; },
            }
            match s3.read_checked(16, 3000) {
                Err(e) => { if e.code != tls::err_utf8() { return 43; } },
                _ => { return 44; },
            }
        },
    }

    io::println("TLS_BIN_AND_CHECKED_OK");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj, ldflags = self._compile_shim(tmpdir)
            certs = generate_mtls_certs(tmpdir)
            if certs is None:
                self.skipTest("openssl CLI not available")

            cli_src = tmpdir / "tls_bin_checked.sal"
            cli_bin = tmpdir / "tls_bin_checked"
            cli_src.write_text(cli_sal, encoding="utf-8")
            self._build_salus(cli_src, cli_bin, shim_obj, ldflags)

            ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            ctx.load_cert_chain(certfile=certs["server_cert"], keyfile=certs["server_key"])
            ctx.load_verify_locations(cafile=certs["ca"])
            ctx.verify_mode = ssl.CERT_REQUIRED
            srv = socket.create_server(("127.0.0.1", 0))
            port = srv.getsockname()[1]

            def serve_three():
                for idx in range(3):
                    conn, _ = srv.accept()
                    try:
                        with ctx.wrap_socket(conn, server_side=True) as tls_sock:
                            if idx == 0:
                                data = b""
                                while len(data) < 6:
                                    chunk = tls_sock.recv(16)
                                    if not chunk:
                                        break
                                    data += chunk
                                tls_sock.sendall(data)
                                tls_sock.unwrap()
                            elif idx == 1:
                                tls_sock.sendall(b"hello-checked")
                                tls_sock.unwrap()
                            else:
                                time.sleep(0.30)
                                tls_sock.sendall(b"\xff\xfe")
                    except OSError:
                        pass
                    finally:
                        conn.close()

            th = threading.Thread(target=serve_three, daemon=True)
            th.start()
            try:
                res = subprocess.run(
                    [str(cli_bin), str(port), certs["ca"], certs["client_cert"], certs["client_key"]],
                    capture_output=True, text=True, timeout=20,
                )
                self.assertEqual(res.returncode, 0, f"tls_bin_checked rc={res.returncode} out={res.stdout} err={res.stderr}")
                self.assertIn("TLS_BIN_AND_CHECKED_OK", res.stdout)
            finally:
                srv.close()
                th.join(timeout=5)

    def test_http_and_https_keepalive_early_completion(self):
        if not BINARY.is_file():
            self.skipTest("prototype binary not built")
        cli_sal = r"""
module http_keepalive_cli;
import salus.http;
import salus.env;
import salus.strings;

fn main() -> i32 {
    if env::arg_count() < 3 { return 10; }
    let http_port = strings::parse_i32(env::arg(0)).unwrap_or(0);
    let https_port = strings::parse_i32(env::arg(1)).unwrap_or(0);
    let ca_pem = env::arg(2);

    let r1 = http::request("GET", "127.0.0.1", http_port, "/cl", "text/plain", "", 5000);
    if r1 <= 0 || http::response_status(r1) != 200 || http::response_body(r1) != "KA_CL_OK" { return 21; }
    let _ = http::response_close(r1);

    let r2 = http::request("GET", "127.0.0.1", http_port, "/chunked", "text/plain", "", 5000);
    if r2 <= 0 || http::response_status(r2) != 200 || http::response_body(r2) != "KA_CHUNK_OK" { return 22; }
    let _ = http::response_close(r2);

    let r3 = http::https_request("GET", "127.0.0.1", https_port, "/cl", "text/plain", "", ca_pem, "", "", 5000);
    if r3 <= 0 || http::response_status(r3) != 200 || http::response_body(r3) != "KA_TLS_CL" { return 23; }
    let _ = http::response_close(r3);

    let r4 = http::https_request("GET", "127.0.0.1", https_port, "/chunked", "text/plain", "", ca_pem, "", "", 5000);
    if r4 <= 0 || http::response_status(r4) != 200 || http::response_body(r4) != "KA_TLS_CH" { return 24; }
    let _ = http::response_close(r4);

    io::println("KEEPALIVE_EARLY_OK");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj, ldflags = self._compile_shim(tmpdir)
            certs = generate_mtls_certs(tmpdir)
            if certs is None:
                self.skipTest("openssl CLI not available")

            cli_src = tmpdir / "http_keepalive_cli.sal"
            cli_bin = tmpdir / "http_keepalive_cli"
            cli_src.write_text(cli_sal, encoding="utf-8")
            self._build_salus(cli_src, cli_bin, shim_obj, ldflags)

            stop_evt = threading.Event()
            http_srv = socket.create_server(("127.0.0.1", 0))
            https_srv = socket.create_server(("127.0.0.1", 0))
            http_port = http_srv.getsockname()[1]
            https_port = https_srv.getsockname()[1]

            ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            ctx.load_cert_chain(certfile=certs["server_cert"], keyfile=certs["server_key"])

            def serve_http(sock, use_tls):
                workers = []
                for idx in range(2):
                    conn, _ = sock.accept()
                    def handle(c=conn, is_chunked=(idx == 1)):
                        s = None
                        try:
                            s = ctx.wrap_socket(c, server_side=True) if use_tls else c
                            req = b""
                            while b"\r\n\r\n" not in req:
                                chunk = s.recv(4096)
                                if not chunk:
                                    break
                                req += chunk
                            _ = req
                            if not is_chunked:
                                body = b"KA_TLS_CL" if use_tls else b"KA_CL_OK"
                                hdr = (
                                    f"HTTP/1.1 200 OK\r\nContent-Length: {len(body)}\r\n"
                                    "Connection: keep-alive\r\n\r\n"
                                ).encode("ascii")
                                s.sendall(hdr + body)
                            else:
                                body = b"KA_TLS_CH" if use_tls else b"KA_CHUNK_OK"
                                payload = (
                                    b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n"
                                    b"Connection: keep-alive\r\n\r\n"
                                    + f"{len(body):x}\r\n".encode("ascii")
                                    + body
                                    + b"\r\n0\r\n\r\n"
                                )
                                s.sendall(payload)
                            # Hold connection open well past client fast return; client must NOT stall waiting for EOF.
                            stop_evt.wait(8.0)
                        except OSError:
                            pass
                        finally:
                            if s is not None and s is not c:
                                s.close()
                            c.close()
                    wt = threading.Thread(target=handle, daemon=True)
                    workers.append(wt)
                    wt.start()
                for wt in workers:
                    wt.join(timeout=3)

            t1 = threading.Thread(target=serve_http, args=(http_srv, False), daemon=True)
            t2 = threading.Thread(target=serve_http, args=(https_srv, True), daemon=True)
            t1.start()
            t2.start()
            try:
                t0 = time.monotonic()
                res = subprocess.run(
                    [str(cli_bin), str(http_port), str(https_port), certs["ca"]],
                    capture_output=True, text=True, timeout=15,
                )
                elapsed = time.monotonic() - t0
                self.assertEqual(res.returncode, 0, f"keepalive check failed rc={res.returncode} err={res.stderr}")
                self.assertIn("KEEPALIVE_EARLY_OK", res.stdout)
                self.assertLess(elapsed, 2.5, f"keepalive stalled instead of completing early: {elapsed:.2f}s")
            finally:
                stop_evt.set()
                http_srv.close()
                https_srv.close()
                t1.join(timeout=3)
                t2.join(timeout=3)

    def test_https_request_profile_tls12_endpoint(self):
        if not BINARY.is_file():
            self.skipTest("prototype binary not built")
        cli_sal = r"""
module https_profile_cli;
import salus.http;
import salus.tls;
import salus.env;
import salus.strings;

fn main() -> i32 {
    if env::arg_count() < 2 { return 10; }
    let port = strings::parse_i32(env::arg(0)).unwrap_or(0);
    let ca_pem = env::arg(1);

    // Invalid profile value (2) must fail closed in Salus guard (-1).
    let r_bad = http::https_request_profile("GET", "127.0.0.1", port, "/", "text/plain", "", "", false, ca_pem, "", "", 2, 3000);
    if r_bad != -1 { return 21; }

    // Default TLS 1.3 profile must reject a TLS 1.2-only endpoint.
    let r_13 = http::https_request_profile("GET", "127.0.0.1", port, "/", "text/plain", "", "", false, ca_pem, "", "", tls::profile_tls13(), 3000);
    if r_13 >= 0 { return 22; }

    // Explicit TLS 1.2-min profile succeeds against the TLS 1.2 server.
    let r_12 = http::https_request_profile("GET", "127.0.0.1", port, "/p", "text/plain", "", "", false, ca_pem, "", "", tls::profile_tls12_min(), 3000);
    if r_12 <= 0 || http::response_status(r_12) != 200 || http::response_body(r_12) != "OK_TLS12" {
        return 23;
    }
    let _ = http::response_close(r_12);
    io::println("HTTPS_PROFILE_TLS12_OK");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj, ldflags = self._compile_shim(tmpdir)
            certs = generate_mtls_certs(tmpdir)
            if certs is None:
                self.skipTest("openssl CLI not available")

            cli_src = tmpdir / "https_profile_cli.sal"
            cli_bin = tmpdir / "https_profile_cli"
            cli_src.write_text(cli_sal, encoding="utf-8")
            self._build_salus(cli_src, cli_bin, shim_obj, ldflags)

            ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            ctx.minimum_version = ssl.TLSVersion.TLSv1_2
            ctx.maximum_version = ssl.TLSVersion.TLSv1_2
            ctx.load_cert_chain(certfile=certs["server_cert"], keyfile=certs["server_key"])

            srv = socket.create_server(("127.0.0.1", 0))
            port = srv.getsockname()[1]

            def serve_tls12():
                for _ in range(2):
                    conn, _ = srv.accept()
                    try:
                        with ctx.wrap_socket(conn, server_side=True) as tls_sock:
                            req = b""
                            while b"\r\n\r\n" not in req:
                                chunk = tls_sock.recv(4096)
                                if not chunk:
                                    break
                                req += chunk
                            body = b"OK_TLS12"
                            tls_sock.sendall(
                                f"HTTP/1.1 200 OK\r\nContent-Length: {len(body)}\r\nConnection: close\r\n\r\n".encode("ascii")
                                + body
                            )
                            tls_sock.unwrap()
                    except (OSError, ssl.SSLError):
                        pass
                    finally:
                        conn.close()

            th = threading.Thread(target=serve_tls12, daemon=True)
            th.start()
            try:
                res = subprocess.run(
                    [str(cli_bin), str(port), certs["ca"]],
                    capture_output=True, text=True, timeout=15,
                )
                self.assertEqual(res.returncode, 0, f"https_request_profile failed rc={res.returncode} err={res.stderr}")
                self.assertIn("HTTPS_PROFILE_TLS12_OK", res.stdout)
            finally:
                srv.close()
                th.join(timeout=5)

    def test_tls_abrupt_close_and_tls12_cipher_hardening(self):
        if not BINARY.is_file():
            self.skipTest("prototype binary not built")
        if not ssl.HAS_TLSv1_3:
            self.skipTest("Python ssl module lacks TLS 1.3 support")
        cli_sal = r"""
module tls_hardening_cli;
import salus.tls;
import salus.env;
import salus.strings;

fn main() -> i32 {
    if env::arg_count() < 5 { return 10; }
    let eof_port = strings::parse_i32(env::arg(0)).unwrap_or(0);
    let weak_port = strings::parse_i32(env::arg(1)).unwrap_or(0);
    let ca_pem = env::arg(2);
    let c_cert = env::arg(3);
    let c_key = env::arg(4);

    // Abrupt TCP close without SSL close_notify must report Err(err_io) rather than Ok(None).
    match tls::connect_raii("127.0.0.1", eof_port, ca_pem, c_cert, c_key, tls::profile_tls13(), 3000) {
        Err(_) => { return 20; },
        Ok(raw1) => {
            var s1 = raw1;
            match s1.read_checked(16, 3000) {
                Ok(Some(msg)) => { if msg != "hi" { return 21; } },
                _ => { return 22; },
            }
            match s1.read_checked(16, 3000) {
                Err(e) => { if e.code != tls::err_io() { return 23; } },
                _ => { return 24; },
            }
        },
    }

    match tls::connect_raii("127.0.0.1", eof_port, ca_pem, c_cert, c_key, tls::profile_tls13(), 3000) {
        Err(_) => { return 30; },
        Ok(raw2) => {
            var s2 = raw2;
            match s2.read_bytes(16, 3000) {
                Ok(Some(got)) => { if got.len() != 2 { return 31; } },
                _ => { return 32; },
            }
            match s2.read_bytes(16, 3000) {
                Err(e) => { if e.code != tls::err_io() { return 33; } },
                _ => { return 34; },
            }
        },
    }

    // Weak non-ECDHE CBC cipher on TLS 1.2 endpoint must be rejected by profile_tls12_min.
    match tls::connect_raii("127.0.0.1", weak_port, ca_pem, "", "", tls::profile_tls12_min(), 3000) {
        Ok(_) => { return 40; },
        Err(e) => { if e.code != tls::err_tls_handshake() && e.code != tls::err_io() { return 41; } },
    }

    io::println("TLS_HARDENING_OK");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj, ldflags = self._compile_shim(tmpdir)
            certs = generate_mtls_certs(tmpdir)
            if certs is None:
                self.skipTest("openssl CLI not available")

            cli_src = tmpdir / "tls_hardening_cli.sal"
            cli_bin = tmpdir / "tls_hardening_cli"
            cli_src.write_text(cli_sal, encoding="utf-8")
            self._build_salus(cli_src, cli_bin, shim_obj, ldflags)

            eof_ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            eof_ctx.load_cert_chain(certfile=certs["server_cert"], keyfile=certs["server_key"])
            eof_ctx.load_verify_locations(cafile=certs["ca"])
            eof_ctx.verify_mode = ssl.CERT_REQUIRED
            eof_srv = socket.create_server(("127.0.0.1", 0))
            eof_port = eof_srv.getsockname()[1]

            weak_ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            weak_ctx.minimum_version = ssl.TLSVersion.TLSv1_2
            weak_ctx.maximum_version = ssl.TLSVersion.TLSv1_2
            weak_ctx.set_ciphers("AES128-SHA:@SECLEVEL=1")
            weak_ctx.load_cert_chain(certfile=certs["server_cert"], keyfile=certs["server_key"])
            weak_srv = socket.create_server(("127.0.0.1", 0))
            weak_port = weak_srv.getsockname()[1]

            def serve_eof():
                for _ in range(2):
                    conn, _ = eof_srv.accept()
                    tls_sock = None
                    try:
                        tls_sock = eof_ctx.wrap_socket(conn, server_side=True)
                        tls_sock.sendall(b"hi")
                        # Close TCP transport abruptly without calling tls_sock.unwrap() (no close_notify).
                        tls_sock.close()
                    except (OSError, ssl.SSLError):
                        if tls_sock is not None:
                            tls_sock.close()
                        else:
                            conn.close()

            def serve_weak():
                conn, _ = weak_srv.accept()
                try:
                    with weak_ctx.wrap_socket(conn, server_side=True):
                        pass
                except (OSError, ssl.SSLError):
                    pass
                finally:
                    conn.close()

            t1 = threading.Thread(target=serve_eof, daemon=True)
            t2 = threading.Thread(target=serve_weak, daemon=True)
            t1.start()
            t2.start()
            try:
                res = subprocess.run(
                    [str(cli_bin), str(eof_port), str(weak_port), certs["ca"], certs["client_cert"], certs["client_key"]],
                    capture_output=True, text=True, timeout=15,
                )
                self.assertEqual(res.returncode, 0, f"hardening failed rc={res.returncode} out={res.stdout} err={res.stderr}")
                self.assertIn("TLS_HARDENING_OK", res.stdout)
            finally:
                eof_srv.close()
                weak_srv.close()
                t1.join(timeout=5)
                t2.join(timeout=5)

    def test_http_and_https_raii_wrappers_and_class_b_plaintext_gate(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            # Class B compile-time [E_PHI] gate on plaintext RAII HTTP primitives
            for call_expr in (
                'http::request_raii("GET", "127.0.0.1", 8080, "/", "text/plain", "", 1000)',
                'http::request_ex_raii("GET", "127.0.0.1", 8080, "/", "text/plain", "", "", false, 1000)',
            ):
                bad_src = tmpdir / "bad_plain.sal"
                bad_src.write_text(
                    "#![safety_class(B)]\n"
                    "module b.plain_raii;\n"
                    "import salus.http;\n"
                    f"fn main() {{ let _ = {call_expr}; }}\n",
                    encoding="utf-8",
                )
                chk = subprocess.run([str(BINARY), "check", str(bad_src)], capture_output=True, text=True, timeout=30)
                self.assertNotEqual(chk.returncode, 0, call_expr)
                self.assertIn("[E_PHI]", chk.stderr, chk.stderr)

            shim_obj, ldflags = self._compile_shim(tmpdir)
            certs = generate_mtls_certs(tmpdir)
            if certs is None:
                self.skipTest("openssl CLI not available")

            class HttpHandler(http.server.BaseHTTPRequestHandler):
                def _reply(self, body: bytes):
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)

                def do_GET(self):
                    self._reply(b'{"mode":"raii-get"}')

                def do_POST(self):
                    n = int(self.headers.get("Content-Length", "0"))
                    req_body = self.rfile.read(n).decode("utf-8", "replace")
                    hdr = self.headers.get("X-Test", "")
                    self._reply(f'{{"echo":"{req_body}","hdr":"{hdr}"}}'.encode("utf-8"))

                def log_message(self, format, *args):
                    pass

            httpd = http.server.HTTPServer(("127.0.0.1", 0), HttpHandler)
            http_port = httpd.server_address[1]

            def serve_http():
                for _ in range(3):
                    httpd.handle_request()

            ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            ctx.minimum_version = ssl.TLSVersion.TLSv1_3
            ctx.verify_mode = ssl.CERT_REQUIRED
            ctx.load_verify_locations(certs["ca"])
            ctx.load_cert_chain(certs["server_cert"], certs["server_key"])
            lsock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            lsock.bind(("127.0.0.1", 0))
            lsock.listen(4)
            lsock.settimeout(10.0)
            https_port = lsock.getsockname()[1]

            def serve_https():
                for _ in range(2):
                    conn, _ = lsock.accept()
                    with ctx.wrap_socket(conn, server_side=True) as tls:
                        data = b""
                        while b"\r\n\r\n" not in data:
                            chunk = tls.recv(4096)
                            if not chunk:
                                break
                            data += chunk
                        body = b'{"tls":"raii"}'
                        resp = (
                            f"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                            f"Content-Length: {len(body)}\r\nConnection: close\r\n\r\n"
                        ).encode("ascii") + body
                        tls.sendall(resp)

            sal_code = """
module http_raii_test;
import salus.http;
import salus.tls;
import salus.env;
import salus.json;

export fn main() -> i32 {
    let http_port: i32 = text::parse_i32(env::arg(0));
    let https_port: i32 = text::parse_i32(env::arg(1));
    let ca: str = env::arg(2);
    let cert: str = env::arg(3);
    let key: str = env::arg(4);

    match http::request_raii("GET", "127.0.0.1", http_port, "/bad", "application/json", "", 0) {
        Ok(_) => return 10,
        Err(e) => {
            if e.code != -1 || e.op != "request" { return 11; }
        },
    }

    match http::request_raii("GET", "127.0.0.1", http_port, "/health", "application/json", "", 3000) {
        Err(_) => return 12,
        Ok(r1) => {
            if r1.status() != 200 || r1.body_len() <= 0 || r1.header("Content-Type") != "application/json" {
                return 12;
            }
            if json::get_str(r1.body(), "mode") != "raii-get" { return 13; }
        },
    }
    match http::request_raii("GET", "127.0.0.1", http_port, "/health2", "application/json", "", 3000) {
        Err(_) => return 14,
        Ok(r2) => {
            if r2.status() != 200 || r2.raw_handle() <= 0 { return 14; }
        },
    }
    match http::request_ex_raii(
        "POST", "127.0.0.1", http_port, "/echo", "text/plain",
        "X-Test: raii\\r\\n", "ping", false, 3000
    ) {
        Err(_) => return 15,
        Ok(r3) => {
            if r3.status() != 200 || json::get_str(r3.body(), "echo") != "ping" || json::get_str(r3.body(), "hdr") != "raii" {
                return 15;
            }
        },
    }
    match http::https_request_raii(
        "GET", "127.0.0.1", https_port, "/fhir", "application/json", "", ca, cert, key, 3000
    ) {
        Err(_) => return 16,
        Ok(rt) => {
            if rt.status() != 200 || rt.body_len() <= 0 || json::get_str(rt.body(), "tls") != "raii" {
                return 16;
            }
        },
    }
    match http::https_request_profile_raii(
        "GET", "127.0.0.1", https_port, "/fhir", "application/json", "", "", false,
        ca, cert, key, tls::profile_tls13(), 3000
    ) {
        Err(_) => return 17,
        Ok(rp) => {
            if rp.status() != 200 || json::get_str(rp.body(), "tls") != "raii" {
                return 17;
            }
        },
    }
    io::println("HTTP_RAII_OK");
    return 0;
}
"""
            cli_src = tmpdir / "raii_client.sal"
            cli_bin = tmpdir / "raii_client"
            cli_src.write_text(sal_code, encoding="utf-8")
            self._build_salus(cli_src, cli_bin, shim_obj, ldflags)

            t_http = threading.Thread(target=serve_http, daemon=True)
            t_https = threading.Thread(target=serve_https, daemon=True)
            t_http.start()
            t_https.start()
            try:
                res = subprocess.run(
                    [str(cli_bin), str(http_port), str(https_port), certs["ca"], certs["client_cert"], certs["client_key"]],
                    capture_output=True, text=True, timeout=15,
                )
                self.assertEqual(res.returncode, 0, f"HTTP RAII failed rc={res.returncode} out={res.stdout} err={res.stderr}")
                self.assertIn("HTTP_RAII_OK", res.stdout)
            finally:
                t_http.join(timeout=5)
                t_https.join(timeout=5)
                httpd.server_close()
                lsock.close()

    def test_cl53_fhir_client_write_outcomes_and_fault_injection(self):
        """CL-53: verify salus.clinical.fhir_client Committed / Rejected / Uncertain separation against mock TCP faults."""
        # Reserve an unused port for deterministic pre-send connection refusal.
        probe = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        probe.bind(("127.0.0.1", 0))
        closed_port = probe.getsockname()[1]
        probe.close()

        # Custom raw TCP fault-injection server handling 8 sequential requests:
        # 1. /ok -> 201 Created (Committed)
        # 2. /drop -> reads request then closes socket with zero response bytes (Uncertain)
        # 3. /hang -> reads request then stalls past client timeout (Uncertain)
        # 4. /err503 -> 503 Service Unavailable (Uncertain)
        # 5. /acc202 -> 202 Accepted (Uncertain)
        # 6. /err422 -> 422 Unprocessable Entity (Rejected)
        # 7. /cond-new -> 201 Created (Conditional create Committed)
        # 8. /cond-exists -> 200 OK (Conditional create Rejected)
        srv_sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv_sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv_sock.bind(("127.0.0.1", 0))
        srv_sock.listen(16)
        srv_port = srv_sock.getsockname()[1]

        def serve_faults():
            srv_sock.settimeout(10.0)
            for _ in range(8):
                try:
                    conn, _ = srv_sock.accept()
                except OSError:
                    break
                with conn:
                    conn.settimeout(3.0)
                    raw = b""
                    while b"\r\n\r\n" not in raw:
                        chunk = conn.recv(4096)
                        if not chunk:
                            break
                        raw += chunk
                    first_line = raw.split(b"\r\n", 1)[0].decode("ascii", "replace")
                    parts = first_line.split(" ")
                    path = parts[1] if len(parts) >= 2 else ""
                    if path == "/drop":
                        continue  # close immediately after reading request
                    if path == "/hang":
                        time.sleep(0.55)
                        continue
                    responses = {
                        "/ok": b"HTTP/1.1 201 Created\r\nContent-Type: application/fhir+json\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}",
                        "/err503": b"HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
                        "/acc202": b"HTTP/1.1 202 Accepted\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
                        "/err422": b"HTTP/1.1 422 Unprocessable Entity\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
                        "/cond-new": b"HTTP/1.1 201 Created\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}",
                        "/cond-exists": b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}",
                    }
                    payload = responses.get(path, b"HTTP/1.1 500 Error\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
                    try:
                        conn.sendall(payload)
                    except OSError:
                        pass

        sal_code = r"""module fhir_client_cl53;
import salus.clinical.fhir_client;
import salus.http;
import salus.env;

export fn main() -> i32 {
    let srv_port: i32 = text::parse_i32(env::arg(0));
    let closed_port: i32 = text::parse_i32(env::arg(1));
    let body: str = "{\"resourceType\":\"ImagingStudy\",\"status\":\"available\"}";

    let o_ok = fhir_client::write_fhir_resource("POST", "127.0.0.1", srv_port, "/ok", body, 2000);
    if fhir_client::outcome_kind(&o_ok) != "Committed" { return 10; }

    let o_refused = fhir_client::write_fhir_resource("POST", "127.0.0.1", closed_port, "/ok", body, 1000);
    if fhir_client::outcome_kind(&o_refused) != "Rejected" { return 11; }

    let o_drop = fhir_client::write_fhir_resource("POST", "127.0.0.1", srv_port, "/drop", body, 2000);
    if fhir_client::outcome_kind(&o_drop) != "Uncertain" { return 12; }

    let o_hang = fhir_client::write_fhir_resource("POST", "127.0.0.1", srv_port, "/hang", body, 200);
    if fhir_client::outcome_kind(&o_hang) != "Uncertain" { return 13; }

    let o_503 = fhir_client::write_fhir_resource("POST", "127.0.0.1", srv_port, "/err503", body, 2000);
    if fhir_client::outcome_kind(&o_503) != "Uncertain" { return 14; }

    let o_202 = fhir_client::write_fhir_resource("POST", "127.0.0.1", srv_port, "/acc202", body, 2000);
    if fhir_client::outcome_kind(&o_202) != "Uncertain" { return 15; }

    let o_422 = fhir_client::write_fhir_resource("POST", "127.0.0.1", srv_port, "/err422", body, 2000);
    if fhir_client::outcome_kind(&o_422) != "Rejected" { return 16; }

    let o_cnew = fhir_client::conditional_create_fhir_resource("127.0.0.1", srv_port, "/cond-new", "identifier=s1", body, 2000);
    if fhir_client::outcome_kind(&o_cnew) != "Committed" { return 17; }

    let o_cexs = fhir_client::conditional_create_fhir_resource("127.0.0.1", srv_port, "/cond-exists", "identifier=s1", body, 2000);
    if fhir_client::outcome_kind(&o_cexs) != "Rejected" { return 18; }

    if http::response_active_count() != 0 { return 19; }
    io::println("FHIR_CLIENT_CL53_OK");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmpdir = Path(tmp)
            shim_obj, ldflags = self._compile_shim(tmpdir)
            cli_src = tmpdir / "fhir_cl53.sal"
            cli_bin = tmpdir / "fhir_cl53"
            cli_src.write_text(sal_code, encoding="utf-8")
            self._build_salus(cli_src, cli_bin, shim_obj, ldflags)
            t = threading.Thread(target=serve_faults, daemon=True)
            t.start()
            try:
                res = subprocess.run(
                    [str(cli_bin), str(srv_port), str(closed_port)],
                    capture_output=True, text=True, timeout=15,
                )
                self.assertEqual(res.returncode, 0, f"CL-53 failed rc={res.returncode} out={res.stdout} err={res.stderr}")
                self.assertIn("FHIR_CLIENT_CL53_OK", res.stdout)
            finally:
                t.join(timeout=5)
                srv_sock.close()


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
