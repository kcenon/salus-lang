#!/usr/bin/env python3
"""End-to-end Salus #580 PACS v2 client tests covering V41-V46 over loopback TLS 1.3 / mTLS.

Uses local loopback TLS test servers only (never contacts any external or pacs_system server).
Validates against kcenon/pacs_system validation/phi/w03 @ 28e16bcdd8b7d4c434f447d33536845165563222.
"""
from __future__ import annotations

import json
import os
import re
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import textwrap
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    SALUS = Path(sys.argv[1])
    UNITTEST_ARGV = [sys.argv[0], *sys.argv[2:]]
else:
    SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
    UNITTEST_ARGV = sys.argv

TEST_BACKEND = os.environ.get("SALUS_TEST_BACKEND", "standalone").strip() or "standalone"
SANITIZERS_ENABLED = (
    os.environ.get("SALUS_TEST_SANITIZERS", "").strip() == "1"
    or os.environ.get("SALUS_ENABLE_SANITIZERS", "").strip() == "1"
)
SAN_RUNTIME_LIB = SALUS.parent / "libsalus_rt_sanitized.a"
DEFAULT_KCENON_PREFIX = ROOT / (
    ".salus-build/kcenon-build-asan" if SANITIZERS_ENABLED else ".salus-build/kcenon-build"
)
KCENON_PREFIX = Path(os.environ.get("SALUS_KCENON_PREFIX", str(DEFAULT_KCENON_PREFIX)))
EXPECTED_TLS_BACKEND = "kcenon::network" if TEST_BACKEND == "kcenon" else "standalone-openssl"

CANARY_TOKENS = (
    "TEST-001",
    "TEST-002",
    "TEST-003",
    "SAMPLE^A",
    "SAMPLE^B",
    "합성^시험",
    "pref_syn_",
    "20000101",
    "20010202",
    "20020303",
    "tok-canary-w03-bearer-991",
    "evil.invalid",
)


def sanitizer_env(base: dict[str, str] | None = None) -> dict[str, str]:
    env = dict(os.environ if base is None else base)
    asan_opts = "exitcode=42:abort_on_error=0:halt_on_error=1:detect_container_overflow=0"
    asan_opts += ":detect_leaks=0" if (sys.platform == "darwin" or TEST_BACKEND == "kcenon") else ":detect_leaks=1"
    env["ASAN_OPTIONS"] = asan_opts
    env["UBSAN_OPTIONS"] = "exitcode=43:halt_on_error=1:print_stacktrace=1"
    return env


def find_cc() -> str | None:
    for name in (os.environ.get("CC"), "clang", "cc", "gcc"):
        if name and shutil.which(name):
            return shutil.which(name)
    return None


def generate_mtls_certs(tmpdir: Path) -> dict[str, str]:
    openssl = shutil.which("openssl")
    if not openssl:
        raise RuntimeError("openssl CLI is required for loopback TLS tests")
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

    def run_ossl(*args: str) -> None:
        res = subprocess.run([openssl, *args], cwd=tmpdir, capture_output=True, text=True, timeout=30)
        if res.returncode != 0:
            raise RuntimeError(f"openssl {' '.join(args)} failed:\n{res.stderr}")

    run_ossl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
             "-subj", "/CN=SalusPacsTestCA", "-keyout", "ca.key", "-out", "ca.pem")
    run_ossl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
             "-subj", "/CN=SalusPacsUntrustedCA", "-keyout", "bad_ca.key", "-out", "bad_ca.pem")
    run_ossl("req", "-newkey", "rsa:2048", "-nodes",
             "-subj", "/CN=127.0.0.1", "-keyout", "server.key", "-out", "server.csr")
    run_ossl("x509", "-req", "-in", "server.csr", "-CA", "ca.pem", "-CAkey", "ca.key",
             "-CAcreateserial", "-out", "server.pem", "-days", "1",
             "-extfile", str(ext_cfg), "-extensions", "v3_req")
    run_ossl("req", "-newkey", "rsa:2048", "-nodes",
             "-subj", "/CN=SalusPacsClient", "-keyout", "client.key", "-out", "client.csr")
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


def make_v2_headers(
    request_ref: str,
    release_ref: str | None = None,
    *,
    content_type: str = "application/json; charset=utf-8",
    extra: list[tuple[str, str]] | None = None,
    omit: set[str] | None = None,
) -> list[tuple[str, str]]:
    omit = {k.lower() for k in (omit or set())}
    base = [
        ("Content-Type", content_type),
        ("Cache-Control", "no-store"),
        ("Pragma", "no-cache"),
        ("X-PACS-Contract-Version", "2.0"),
        ("X-PACS-Request-Ref", request_ref),
    ]
    out = [(k, v) for (k, v) in base if k.lower() not in omit]
    if release_ref is not None and "x-pacs-release-ref" not in omit:
        out.append(("X-PACS-Release-Ref", release_ref))
    if extra:
        out.extend(extra)
    return out


def send_http_bytes(
    tls_conn: ssl.SSLSocket,
    status: int,
    reason: str,
    headers: list[tuple[str, str]],
    body: bytes,
    *,
    add_content_length: bool = True,
    chunk_size: int | None = None,
    sleep_per_chunk: float = 0.0,
) -> None:
    hdr_lines = [f"HTTP/1.1 {status} {reason}"]
    for k, v in headers:
        hdr_lines.append(f"{k}: {v}")
    if add_content_length:
        hdr_lines.append(f"Content-Length: {len(body)}")
    hdr_lines.append("Connection: close")
    wire = ("\r\n".join(hdr_lines) + "\r\n\r\n").encode("utf-8") + body
    if chunk_size is None:
        tls_conn.sendall(wire)
        return
    for i in range(0, len(wire), chunk_size):
        tls_conn.sendall(wire[i : i + chunk_size])
        if sleep_per_chunk > 0.0:
            time.sleep(sleep_per_chunk)


def close_tls_gracefully(tls_conn: ssl.SSLSocket) -> None:
    tls_conn.settimeout(1.0)
    try:
        tls_conn.unwrap()
    except (OSError, ssl.SSLError, EOFError):
        pass
    try:
        tls_conn.close()
    except OSError:
        pass


class LoopbackTlsPacsServer:
    """Thread-safe raw TLS HTTP/1.1 loopback test double recording counters & wire details."""

    def __init__(
        self,
        certs: dict[str, str],
        handler,
        *,
        tls12_only: bool = False,
        require_client_cert: bool = False,
    ) -> None:
        self.certs = certs
        self.handler = handler
        self.ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self.ctx.load_cert_chain(certs["server_cert"], certs["server_key"])
        if tls12_only:
            self.ctx.minimum_version = ssl.TLSVersion.TLSv1_2
            self.ctx.maximum_version = ssl.TLSVersion.TLSv1_2
        else:
            self.ctx.minimum_version = ssl.TLSVersion.TLSv1_3
        if require_client_cert:
            self.ctx.load_verify_locations(certs["ca"])
            self.ctx.verify_mode = ssl.CERT_REQUIRED

        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.port = self.sock.getsockname()[1]
        self.sock.listen(32)
        self.sock.settimeout(0.2)

        self._stop = threading.Event()
        self._lock = threading.Lock()
        self.requests: list[tuple[str, str, dict[str, str]]] = []
        self.patient_request_count = 0
        self.v1_request_count = 0
        self.redirect_target_count = 0
        self.handshake_errors = 0
        self._thread = threading.Thread(target=self._serve, daemon=True)

    def start(self) -> int:
        self._thread.start()
        return self.port

    def stop(self) -> None:
        self._stop.set()
        try:
            self.sock.close()
        except OSError:
            pass
        self._thread.join(timeout=3.0)

    def reset_counters(self) -> None:
        with self._lock:
            self.requests.clear()
            self.patient_request_count = 0
            self.v1_request_count = 0
            self.redirect_target_count = 0
            self.handshake_errors = 0

    def snapshot_counters(self) -> dict[str, object]:
        with self._lock:
            return {
                "requests": list(self.requests),
                "patient_request_count": self.patient_request_count,
                "v1_request_count": self.v1_request_count,
                "redirect_target_count": self.redirect_target_count,
                "handshake_errors": self.handshake_errors,
            }

    def _serve(self) -> None:
        while not self._stop.is_set():
            try:
                raw_conn, _ = self.sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            threading.Thread(target=self._handle_conn, args=(raw_conn,), daemon=True).start()

    def _handle_conn(self, raw_conn: socket.socket) -> None:
        tls_conn: ssl.SSLSocket | None = None
        try:
            raw_conn.settimeout(5.0)
            try:
                tls_conn = self.ctx.wrap_socket(raw_conn, server_side=True)
            except (ssl.SSLError, OSError):
                with self._lock:
                    self.handshake_errors += 1
                try:
                    raw_conn.close()
                except OSError:
                    pass
                return

            buf = b""
            while b"\r\n\r\n" not in buf and len(buf) < 65536:
                chunk = tls_conn.recv(4096)
                if not chunk:
                    break
                buf += chunk
            if b"\r\n\r\n" not in buf:
                return
            head_raw = buf.split(b"\r\n\r\n", 1)[0].decode("latin1")
            lines = head_raw.split("\r\n")
            req_parts = lines[0].split(" ")
            method = req_parts[0] if len(req_parts) >= 1 else "GET"
            path = req_parts[1] if len(req_parts) >= 2 else "/"
            headers: dict[str, str] = {}
            for line in lines[1:]:
                if ":" in line:
                    k, v = line.split(":", 1)
                    headers[k.strip().lower()] = v.strip()

            with self._lock:
                self.requests.append((method, path, headers))
                if path.startswith("/api/v2/patients") or path.startswith("/api/v2/dashboard/counts"):
                    self.patient_request_count += 1
                if path.startswith("/api/v1/") or path.startswith("/patients"):
                    self.v1_request_count += 1
                if path.startswith("/redirected"):
                    self.redirect_target_count += 1

            self.handler(method, path, headers, tls_conn)
        except Exception:
            pass
        finally:
            if tls_conn is not None:
                close_tls_gracefully(tls_conn)
            else:
                try:
                    raw_conn.close()
                except OSError:
                    pass


UNWIND_ACTIVE_PROBE_C = r"""
#include <stdint.h>
#include <stdio.h>

extern int32_t salus_rt_http_response_active_count(void);

__attribute__((destructor))
static void salus_report_http_active_on_exit(void) {
    int32_t active = salus_rt_http_response_active_count();
    fprintf(stderr, "UNWIND_HTTP_ACTIVE=%d\n", (int)active);
    fflush(stderr);
}
"""

DEFAULT_CAPS_JSON = json.dumps(
    {
        "contract_version": "2.0",
        "protected_patient_reads": True,
        "endpoints": [
            "/api/v2/capabilities",
            "/api/v2/dashboard/counts",
            "/api/v2/patients",
            "/api/v2/patients/{patient_ref}",
        ],
        "max_limit": 100,
        "default_limit": 20,
        "supported_sorts": [
            "patient_id_asc",
            "patient_name_asc",
        ],
        "supported_filters": [
            "patient_id",
            "patient_name",
            "birth_date",
            "birth_date_from",
            "birth_date_to",
            "sex",
        ],
        "legacy_patient_routes_closed": True,
        "direct_qido_closed": True,
    },
    separators=(",", ":"),
).encode("utf-8")


class PacsV2ClientTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls._cert_dir = tempfile.TemporaryDirectory()
        cls.certs = generate_mtls_certs(Path(cls._cert_dir.name))

    @classmethod
    def tearDownClass(cls) -> None:
        cls._cert_dir.cleanup()

    def run_salus(self, *args: str, cwd: Path | None = None, env: dict[str, str] | None = None) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [str(SALUS), *args],
            cwd=cwd or ROOT,
            env=env,
            capture_output=True,
            text=True,
            timeout=120,
        )

    def write_case(self, tmp: Path, rel: str, code: str) -> Path:
        p = tmp / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(textwrap.dedent(code).lstrip(), encoding="utf-8")
        return p

    def assert_no_canaries(self, *texts: str, port: int | None = None) -> None:
        combined = "\n".join(t for t in texts if t)
        for tok in CANARY_TOKENS:
            self.assertNotIn(tok, combined, f"Canary token leaked: {tok!r}")
        if port is not None:
            self.assertNotIn(f"127.0.0.1:{port}", combined, "Raw loopback host:port URL leaked")

    def runtime_env(
        self,
        *,
        sanitize: bool = False,
        audit_log: Path | None = None,
        extra: dict[str, str] | None = None,
        base: dict[str, str] | None = None,
    ) -> dict[str, str]:
        use_san = sanitize or SANITIZERS_ENABLED
        env = sanitizer_env(base) if use_san else dict(os.environ if base is None else base)
        if audit_log is not None:
            env["SALUS_AUDIT_LOG"] = str(audit_log)
        if extra:
            env.update(extra)
        return env

    def build_salus_binary(
        self,
        tmp: Path,
        name: str,
        code: str,
        *,
        sanitize: bool = False,
        release: bool = True,
        link_args: list[str] | None = None,
    ) -> Path:
        src = self.write_case(tmp, f"{name}.sal", code)
        exe = tmp / name
        use_san = sanitize or SANITIZERS_ENABLED
        cmd = ["build"]
        if use_san and SAN_RUNTIME_LIB.is_file():
            cmd.append("--sanitize-native")
        elif release and not use_san:
            cmd.append("--release")
        if TEST_BACKEND == "kcenon":
            cmd.extend(["--backend=kcenon", "--kcenon-prefix", str(KCENON_PREFIX)])
            adapters_env = os.environ.get("SALUS_KCENON_ADAPTERS", "").strip()
            if adapters_env:
                for tok in adapters_env.split(","):
                    if tok.strip():
                        cmd.extend(["--kcenon-adapter", tok.strip()])
            elif not (KCENON_PREFIX / "libsalus_rt_kcenon_observability.a").is_file():
                cmd.extend(["--kcenon-adapter", "network"])
        for la in (link_args or []):
            cmd.extend(["--link-arg", la])
        cmd.extend(["-o", str(exe), str(src)])
        bld = self.run_salus(*cmd, cwd=tmp)
        self.assertEqual(bld.returncode, 0, f"build failed for {name}:\n{bld.stdout}\n{bld.stderr}")
        return exe

    def build_and_run_release(
        self,
        tmp: Path,
        name: str,
        code: str,
        *,
        audit_log: Path | None = None,
        args: list[str] | None = None,
        env_extra: dict[str, str] | None = None,
        sanitize: bool = False,
        expect_nonzero: bool = False,
        link_args: list[str] | None = None,
    ) -> subprocess.CompletedProcess[str]:
        exe = self.build_salus_binary(
            tmp, name, code, sanitize=sanitize, release=True, link_args=link_args
        )
        base_env = dict(os.environ)
        if audit_log is None:
            base_env.pop("SALUS_AUDIT_LOG", None)
        env = self.runtime_env(sanitize=sanitize, audit_log=audit_log, extra=env_extra, base=base_env)
        run = subprocess.run([str(exe), *(args or [])], env=env, capture_output=True, text=True, timeout=60)
        if expect_nonzero:
            self.assertNotEqual(run.returncode, 0, f"{name} unexpectedly succeeded:\n{run.stdout}")
        else:
            self.assertEqual(run.returncode, 0, f"{name} run failed ({run.returncode}):\nstdout={run.stdout}\nstderr={run.stderr}")
        return run

    def test_v41_destination_capabilities_tls_redirects_cancel_timeout_and_secret_wipe(self) -> None:
        state = {"mode": "ok", "redirect_code": 302}
        caps_variants = {
            "404": (404, b'{"error":"not_found"}'),
            "500": (500, b'{"error":"internal"}'),
            "v1": (200, json.dumps({
                "contract_version": "1.0",
                "protected_patient_reads": True,
                "endpoints": [
                    "/api/v2/capabilities",
                    "/api/v2/dashboard/counts",
                    "/api/v2/patients",
                    "/api/v2/patients/{patient_ref}",
                ],
                "max_limit": 100,
                "default_limit": 20,
                "legacy_patient_routes_closed": True,
                "direct_qido_closed": True,
            }).encode("utf-8")),
            "unprot": (200, json.dumps({
                "contract_version": "2.0",
                "protected_patient_reads": False,
                "endpoints": [
                    "/api/v2/capabilities",
                    "/api/v2/dashboard/counts",
                    "/api/v2/patients",
                    "/api/v2/patients/{patient_ref}",
                ],
                "max_limit": 100,
                "default_limit": 20,
                "legacy_patient_routes_closed": True,
                "direct_qido_closed": True,
            }).encode("utf-8")),
            "missing_ep": (200, json.dumps({
                "contract_version": "2.0",
                "protected_patient_reads": True,
                "endpoints": ["/api/v2/capabilities"],
                "max_limit": 100,
                "default_limit": 20,
                "legacy_patient_routes_closed": True,
                "direct_qido_closed": True,
            }).encode("utf-8")),
            "legacy_open": (200, json.dumps({
                "contract_version": "2.0",
                "protected_patient_reads": True,
                "endpoints": [
                    "/api/v2/capabilities",
                    "/api/v2/dashboard/counts",
                    "/api/v2/patients",
                    "/api/v2/patients/{patient_ref}",
                ],
                "max_limit": 100,
                "default_limit": 20,
                "legacy_patient_routes_closed": False,
                "direct_qido_closed": True,
            }).encode("utf-8")),
        }

        def handler(_method: str, path: str, hdrs: dict[str, str], tls_conn: ssl.SSLSocket) -> None:
            req_ref = hdrs.get("x-pacs-request-ref", "missing")
            mode = state["mode"]
            if mode == "slow_timeout":
                time.sleep(0.45)
                return
            if mode == "redirect":
                code = state["redirect_code"]
                rh = make_v2_headers(req_ref, extra=[("Location", "/redirected")])
                send_http_bytes(tls_conn, code, "Redirect", rh, b"")
                return
            if path == "/api/v2/capabilities":
                if mode in caps_variants:
                    sc, body = caps_variants[mode]
                    send_http_bytes(tls_conn, sc, "Status", make_v2_headers(req_ref), body)
                    return
                send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref), DEFAULT_CAPS_JSON)
                return
            if path == "/api/v2/dashboard/counts":
                send_http_bytes(
                    tls_conn, 200, "OK",
                    make_v2_headers(req_ref, "rel-v41-001"),
                    b'{"total_patients":2,"total_studies":3}',
                )
                return
            if path.startswith("/api/v2/patients"):
                send_http_bytes(
                    tls_conn, 200, "OK",
                    make_v2_headers(req_ref, "rel-v41-002"),
                    b'{"patient_ref":"pref_syn_02","patient_id":"TEST-002"}',
                )
                return
            send_http_bytes(tls_conn, 404, "Not Found", make_v2_headers(req_ref), b'{"error":"not_found"}')

        srv_mtls = LoopbackTlsPacsServer(self.certs, handler, require_client_cert=True)
        srv_tls12 = LoopbackTlsPacsServer(self.certs, handler, tls12_only=True, require_client_cert=False)
        port_mtls = srv_mtls.start()
        port_tls12 = srv_tls12.start()
        self.addCleanup(srv_mtls.stop)
        self.addCleanup(srv_tls12.stop)

        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            audit_phi = tmp / "phi_audit.log"
            corr_log = tmp / "corr_audit.log"

            # Part A: Single compiled --release binary checking capabilities gate, unapproved dests,
            # TLS untrusted CA / missing client cert / TLS 1.2 downgrade, cancellation, and -O3 quarantine!
            sal_v41 = f"""
                module test_v41_probe;
                import salus.pacs.v2;
                import salus.pacs.client;
                import salus.audit;
                import salus.env;
                import salus.http;
                import salus.tls;

                extern "C" {{
                    fn salus_rt_secret_quarantine_begin();
                    fn salus_rt_secret_quarantine_count() -> u64;
                    fn salus_rt_secret_quarantine_any_nonzero() -> i32;
                    fn salus_rt_secret_cstr_wipe_count() -> u64;
                    fn salus_rt_secret_cstr_quarantine_any_nonzero() -> i32;
                    fn salus_rt_secret_quarantine_end();
                }}

                fn err_kind(res: Result<client::FetchedCounts, client::ClientError>) -> str {{
                    match res {{ Ok(_) => "Ok", Err(e) => client::client_error_name(&e.kind) }}
                }}

                fn cap_err_kind(res: Result<v2::Capabilities, client::ClientError>) -> str {{
                    match res {{ Ok(_) => "Ok", Err(e) => client::client_error_name(&e.kind) }}
                }}

                export fn main() -> i32 {{
                    let mode = env::arg(0);
                    let port = text::parse_i32(env::arg(1));
                    let ca = env::arg(2);
                    let cli_cert = env::arg(3);
                    let cli_key = env::arg(4);
                    let corr_path = env::arg(5);

                    let dest = v2::ApprovedDestination {{
                        host: "127.0.0.1", port: port, ca_pem: ca,
                        client_cert_pem: cli_cert, client_key_pem: cli_key,
                        tls_profile: 0, expected_host: "127.0.0.1", expected_port: port,
                    }};
                    let tok = Secret::new("tok-canary-w03-bearer-991");
                    var cli = match client::PacsClient::new(dest, tok, "sess-v41-01", 250) {{
                        Ok(c) => c,
                        Err(e) => {{ io::println(f"NEW_ERR={{client::client_error_name(&e.kind)}}"); return 2; }}
                    }};

                    if mode == "happy" {{
                        #[safety("enable secret quarantine for bearer token wipe verification")]
                        unsafe {{ salus_rt_secret_quarantine_begin(); }}
                        {{
                            let d2 = v2::ApprovedDestination {{
                                host: "127.0.0.1", port: port, ca_pem: ca,
                                client_cert_pem: cli_cert, client_key_pem: cli_key,
                                tls_profile: 0, expected_host: "127.0.0.1", expected_port: port,
                            }};
                            let tok2 = Secret::new("tok-canary-w03-bearer-991");
                            var c2 = client::PacsClient::new(d2, tok2, "sess-v41-happy", 1000).unwrap();
                            let caps = c2.discover_capabilities("req-cap-1").unwrap();
                            assert(caps.contract_version == "2.0" && c2.is_capabilities_verified());
                            let fc = c2.fetch_counts("req-cnt-1").unwrap();
                            var alog = audit::open_raii(corr_path).unwrap();
                            let dc = c2.authorize_reveal_counts(&mut alog, "U1", &fc.receipt, &fc.data, "v41-happy-cnt", 1700000000000).unwrap();
                            let dpol = v2::detail_policy_for_principal("U2").unwrap();
                            let fd = c2.fetch_patient_detail("req-det-1", "pref_syn_02", &dpol).unwrap();
                            let exp_pid = PatientId::new("TEST-002");
                            assert(fd.data.patient_id().matches(&exp_pid));
                            let bk = tls::backend_name();
                            assert(bk == "{EXPECTED_TLS_BACKEND}");
                            io::println(f"BACKEND={{bk}}");
                            io::println(f"HAPPY total={{dc.total_patients}}:{{dc.total_studies}} active={{http::response_active_count()}}");
                        }}
                        var q_cnt: u64 = 0;
                        var q_nz: i32 = -1;
                        var cw_cnt: u64 = 0;
                        var cw_nz: i32 = -1;
                        #[safety("inspect quarantine after PacsClient drop under -O3")]
                        unsafe {{
                            q_cnt = salus_rt_secret_quarantine_count();
                            q_nz = salus_rt_secret_quarantine_any_nonzero();
                            cw_cnt = salus_rt_secret_cstr_wipe_count();
                            cw_nz = salus_rt_secret_cstr_quarantine_any_nonzero();
                            salus_rt_secret_quarantine_end();
                        }}
                        io::println(f"SECRET_WIPE q_ok={{q_cnt >= 1 && q_nz == 0}} cstr_ok={{cw_cnt >= 3 && cw_nz == 0}}");
                        return 0;
                    }}

                    if mode == "no_cap_gate" {{
                        let r1 = err_kind(cli.fetch_counts("req-unverified"));
                        let lpol = v2::policy_without_name();
                        let r2 = match cli.fetch_patients("req-unv-2", 20, 0, "", "", "", &lpol) {{
                            Ok(_) => "Ok", Err(e) => client::client_error_name(&e.kind)
                        }};
                        let dpol = v2::detail_policy_for_principal("U2").unwrap();
                        let r3 = match cli.fetch_patient_detail("req-unv-3", "pref_syn_02", &dpol) {{
                            Ok(_) => "Ok", Err(e) => client::client_error_name(&e.kind)
                        }};
                        io::println(f"NO_CAP={{r1}}:{{r2}}:{{r3}}");
                        return 0;
                    }}

                    if mode == "cap_fail" {{
                        let ce = cap_err_kind(cli.discover_capabilities("req-cap-fail"));
                        let post = err_kind(cli.fetch_counts("req-after-cap-fail"));
                        io::println(f"CAP_FAIL={{ce}}:{{post}}:verified={{cli.is_capabilities_verified()}}");
                        return 0;
                    }}

                    if mode == "redirect" {{
                        let ce = cap_err_kind(cli.discover_capabilities("req-redir"));
                        io::println(f"REDIR={{ce}}");
                        return 0;
                    }}

                    if mode == "tls_err" {{
                        let ce = cap_err_kind(cli.discover_capabilities("req-tls"));
                        io::println(f"TLS_ERR={{ce}}");
                        return 0;
                    }}

                    if mode == "timeout" {{
                        let ce = cap_err_kind(cli.discover_capabilities("req-to"));
                        io::println(f"TIMEOUT={{ce}}");
                        return 0;
                    }}

                    if mode == "cancel" {{
                        let _ = cli.discover_capabilities("req-cap-cancel").unwrap();
                        let fc = cli.fetch_counts("req-pre-cancel").unwrap();
                        cli.cancel();
                        let after_net = err_kind(cli.fetch_counts("req-post-cancel"));
                        var alog = audit::open_raii(corr_path).unwrap();
                        let rev_blk = match cli.authorize_reveal_counts(&mut alog, "U1", &fc.receipt, &fc.data, "v41-blocked", 1700000000001) {{
                            Ok(_) => "Ok",
                            Err(e) => client::client_error_name(&e.kind),
                        }};
                        io::println(f"CANCEL={{after_net}}:{{rev_blk}}");
                        return 0;
                    }}

                    if mode == "bad_dests" {{
                        let d_host = v2::ApprovedDestination {{
                            host: "evil.invalid", port: port, ca_pem: ca,
                            client_cert_pem: "", client_key_pem: "", tls_profile: 0,
                            expected_host: "127.0.0.1", expected_port: port,
                        }};
                        let d_port = v2::ApprovedDestination {{
                            host: "127.0.0.1", port: port + 1, ca_pem: ca,
                            client_cert_pem: "", client_key_pem: "", tls_profile: 0,
                            expected_host: "127.0.0.1", expected_port: port,
                        }};
                        let d_http = v2::ApprovedDestination {{
                            host: "127.0.0.1", port: port, ca_pem: "",
                            client_cert_pem: "", client_key_pem: "", tls_profile: 0,
                            expected_host: "127.0.0.1", expected_port: port,
                        }};
                        let eh = match client::PacsClient::new(d_host, Secret::new("t"), "s", 500) {{ Ok(_) => "Ok", Err(e) => client::client_error_name(&e.kind) }};
                        let ep = match client::PacsClient::new(d_port, Secret::new("t"), "s", 500) {{ Ok(_) => "Ok", Err(e) => client::client_error_name(&e.kind) }};
                        let eca = match client::PacsClient::new(d_http, Secret::new("t"), "s", 500) {{ Ok(_) => "Ok", Err(e) => client::client_error_name(&e.kind) }};
                        let _ = cli.discover_capabilities("req-bad-ref-cap").unwrap();
                        let dpol = v2::detail_policy_for_principal("U2").unwrap();
                        let r_pk = match cli.fetch_patient_detail("req-pk", "12345", &dpol) {{ Ok(_) => "Ok", Err(e) => client::client_error_name(&e.kind) }};
                        let r_raw = match cli.fetch_patient_detail("req-raw", "TEST-001", &dpol) {{ Ok(_) => "Ok", Err(e) => client::client_error_name(&e.kind) }};
                        io::println(f"BAD_DEST={{eh}}:{{ep}}:{{eca}}:{{r_pk}}:{{r_raw}}");
                        return 0;
                    }}
                    return 99;
                }}
            """
            #Wait: avoid .unwrap() just in case — let's inspect Result handling below!
            # Actually let's check if build_and_run_release compiles Result .unwrap() or match!
            sal_v41 = sal_v41.replace(
                'var c2 = client::PacsClient::new(d2, tok2, "sess-v41-happy", 1000).unwrap();',
                'var c2 = match client::PacsClient::new(d2, tok2, "sess-v41-happy", 1000) { Ok(v) => v, Err(_) => return 10 };',
            ).replace(
                'let caps = c2.discover_capabilities("req-cap-1").unwrap();',
                'let caps = match c2.discover_capabilities("req-cap-1") { Ok(v) => v, Err(_) => return 11 };',
            ).replace(
                'let fc = c2.fetch_counts("req-cnt-1").unwrap();',
                'let fc = match c2.fetch_counts("req-cnt-1") { Ok(v) => v, Err(_) => return 12 };',
            ).replace(
                'var alog = audit::open_raii(corr_path).unwrap();',
                'var alog = match audit::open_raii(corr_path) { Ok(v) => v, Err(_) => return 13 };',
            ).replace(
                'let dc = c2.authorize_reveal_counts(&mut alog, "U1", &fc.receipt, &fc.data, "v41-happy-cnt", 1700000000000).unwrap();',
                'let dc = match c2.authorize_reveal_counts(&mut alog, "U1", &fc.receipt, &fc.data, "v41-happy-cnt", 1700000000000) { Ok(v) => v, Err(_) => return 14 };',
            ).replace(
                'let dpol = v2::detail_policy_for_principal("U2").unwrap();',
                'let dpol = match v2::detail_policy_for_principal("U2") { Some(v) => v, None => return 15 };',
            ).replace(
                'let fd = c2.fetch_patient_detail("req-det-1", "pref_syn_02", &dpol).unwrap();',
                'let fd = match c2.fetch_patient_detail("req-det-1", "pref_syn_02", &dpol) { Ok(v) => v, Err(_) => return 16 };',
            ).replace(
                'let _ = cli.discover_capabilities("req-cap-cancel").unwrap();',
                'match cli.discover_capabilities("req-cap-cancel") { Ok(_) => {}, Err(_) => return 17 }',
            ).replace(
                'let fc = cli.fetch_counts("req-pre-cancel").unwrap();',
                'let fc = match cli.fetch_counts("req-pre-cancel") { Ok(v) => v, Err(_) => return 18 };',
            ).replace(
                'let _ = cli.discover_capabilities("req-bad-ref-cap").unwrap();',
                'match cli.discover_capabilities("req-bad-ref-cap") { Ok(_) => {}, Err(_) => return 19 }',
            )

            # Build once, reuse across subtests!
            exe = self.build_salus_binary(tmp, "v41_probe", sal_v41, release=True)

            def run_v41(*cli_args: str) -> subprocess.CompletedProcess[str]:
                env = self.runtime_env(audit_log=audit_phi)
                res = subprocess.run([str(exe), *cli_args], env=env, capture_output=True, text=True, timeout=60)
                self.assertEqual(res.returncode, 0, f"{cli_args} failed:\nstdout={res.stdout}\nstderr={res.stderr}")
                self.assert_no_canaries(res.stdout, res.stderr, port=port_mtls)
                self.assert_no_canaries(res.stdout, res.stderr, port=port_tls12)
                return res

            # 1. Happy path + mTLS + Authorization Bearer verification + -O3 Secret wipe quarantine
            srv_mtls.reset_counters()
            r = run_v41("happy", str(port_mtls), self.certs["ca"], self.certs["client_cert"], self.certs["client_key"], str(corr_log))
            self.assertIn(f"BACKEND={EXPECTED_TLS_BACKEND}\n", r.stdout)
            self.assertIn("HAPPY total=2:3 active=0\n", r.stdout)
            self.assertIn("SECRET_WIPE q_ok=true cstr_ok=true\n", r.stdout)
            snap = srv_mtls.snapshot_counters()
            self.assertEqual([p for (_, p, _) in snap["requests"]], [
                "/api/v2/capabilities", "/api/v2/dashboard/counts", "/api/v2/patients/pref_syn_02",
            ])
            for (_, _, h) in snap["requests"]:
                self.assertEqual(h.get("authorization"), "Bearer tok-canary-w03-bearer-991")

            # 2. Mandatory capabilities gate: 0 patient requests before discover_capabilities
            srv_mtls.reset_counters()
            r = run_v41("no_cap_gate", str(port_mtls), self.certs["ca"], self.certs["client_cert"], self.certs["client_key"], str(corr_log))
            self.assertEqual(r.stdout.strip(), "NO_CAP=CapabilitiesNotVerified:CapabilitiesNotVerified:CapabilitiesNotVerified")
            snap = srv_mtls.snapshot_counters()
            self.assertEqual(snap["patient_request_count"], 0)
            self.assertEqual(snap["v1_request_count"], 0)
            self.assertEqual(snap["requests"], [])

            # 3. T064 capabilities failure modes -> patient_request_count == 0, v1_request_count == 0
            for variant in ("404", "500", "v1", "unprot", "missing_ep", "legacy_open"):
                with self.subTest(t064_variant=variant):
                    state["mode"] = variant
                    srv_mtls.reset_counters()
                    r = run_v41("cap_fail", str(port_mtls), self.certs["ca"], self.certs["client_cert"], self.certs["client_key"], str(corr_log))
                    self.assertEqual(r.stdout.strip(), "CAP_FAIL=UnsupportedServer:CapabilitiesNotVerified:verified=false")
                    snap = srv_mtls.snapshot_counters()
                    self.assertEqual(snap["patient_request_count"], 0)
                    self.assertEqual(snap["v1_request_count"], 0)

            # 4. Redirects forbidden (301, 302, 303, 307, 308): never follow Location!
            state["mode"] = "redirect"
            for rcode in (301, 302, 303, 307, 308):
                with self.subTest(redirect_code=rcode):
                    state["redirect_code"] = rcode
                    srv_mtls.reset_counters()
                    r = run_v41("redirect", str(port_mtls), self.certs["ca"], self.certs["client_cert"], self.certs["client_key"], str(corr_log))
                    self.assertEqual(r.stdout.strip(), "REDIR=RedirectForbidden")
                    self.assertEqual(srv_mtls.snapshot_counters()["redirect_target_count"], 0)

            # 5. TLS errors: untrusted CA, missing client cert against mTLS, TLS 1.2 downgrade against TLS 1.3 policy
            state["mode"] = "ok"
            r_ca = run_v41("tls_err", str(port_mtls), self.certs["bad_ca"], self.certs["client_cert"], self.certs["client_key"], str(corr_log))
            self.assertIn(r_ca.stdout.strip(), ("TLS_ERR=TlsVerifyFailed", "TLS_ERR=TlsHandshakeFailed"))
            srv_mtls.reset_counters()
            r_mtls = run_v41("tls_err", str(port_mtls), self.certs["ca"], "", "", str(corr_log))
            self.assertIn(r_mtls.stdout.strip(), ("TLS_ERR=TlsHandshakeFailed", "TLS_ERR=TransportError"))
            self.assertEqual(srv_mtls.snapshot_counters()["patient_request_count"], 0)
            r_t12 = run_v41("tls_err", str(port_tls12), self.certs["ca"], "", "", str(corr_log))
            self.assertEqual(r_t12.stdout.strip(), "TLS_ERR=TlsHandshakeFailed")

            # 6. Timeout
            state["mode"] = "slow_timeout"
            r_to = run_v41("timeout", str(port_mtls), self.certs["ca"], self.certs["client_cert"], self.certs["client_key"], str(corr_log))
            self.assertEqual(r_to.stdout.strip(), "TIMEOUT=Timeout")

            # 7. Cancel blocks both subsequent fetch AND reveal of previously fetched response
            state["mode"] = "ok"
            srv_mtls.reset_counters()
            r_can = run_v41("cancel", str(port_mtls), self.certs["ca"], self.certs["client_cert"], self.certs["client_key"], str(corr_log))
            self.assertEqual(r_can.stdout.strip(), "CANCEL=Cancelled:Cancelled")
            self.assertEqual(srv_mtls.snapshot_counters()["patient_request_count"], 1)  # only the pre-cancel fetch!

            # 8. Unapproved destination / missing CA / numeric pk / raw patient_id send 0 requests
            srv_mtls.reset_counters()
            r_bd = run_v41("bad_dests", str(port_mtls), self.certs["ca"], self.certs["client_cert"], self.certs["client_key"], str(corr_log))
            self.assertEqual(r_bd.stdout.strip(), "BAD_DEST=UnapprovedDestination:UnapprovedDestination:UnapprovedDestination:DecodeFailed:DecodeFailed")
            self.assertEqual(srv_mtls.snapshot_counters()["patient_request_count"], 0)

            self.assert_no_canaries(audit_phi.read_text("utf-8"), corr_log.read_text("utf-8"), port=port_mtls)

    def test_v42_wire_endpoints_and_header_enforcement(self) -> None:
        state = {"hdr_mode": "ok"}

        def handler(_method: str, path: str, hdrs: dict[str, str], tls_conn: ssl.SSLSocket) -> None:
            req_ref = hdrs.get("x-pacs-request-ref", "missing")
            hm = state["hdr_mode"]
            if path == "/api/v2/capabilities":
                send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref), DEFAULT_CAPS_JSON)
                return
            if path == "/api/v2/dashboard/counts":
                if hm == "missing_rel":
                    send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref, None), b'{"total_patients":2,"total_studies":3}')
                    return
                if hm == "dup_rel":
                    send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref, "rel-a", extra=[("X-PACS-Release-Ref", "rel-b")]), b'{"total_patients":2,"total_studies":3}')
                    return
                if hm == "req_mismatch":
                    send_http_bytes(tls_conn, 200, "OK", make_v2_headers("req-different", "rel-x"), b'{"total_patients":2,"total_studies":3}')
                    return
                if hm == "no_cache_ctrl":
                    send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref, "rel-x", omit={"Cache-Control"}), b'{"total_patients":2,"total_studies":3}')
                    return
                if hm == "bad_ver_hdr":
                    h = [kv for kv in make_v2_headers(req_ref, "rel-x") if kv[0].lower() != "x-pacs-contract-version"]
                    h.append(("X-PACS-Contract-Version", "1.0"))
                    send_http_bytes(tls_conn, 200, "OK", h, b'{"total_patients":2,"total_studies":3}')
                    return
                send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref, "rel-cnt-1"), b'{"total_patients":3,"total_studies":4}')
                return
            if path.startswith("/api/v2/patients?"):
                body = json.dumps({
                    "data": [{"patient_ref": "pref_syn_03", "patient_id": "TEST-003", "patient_name": "합성^시험"}],
                    "pagination": {"count": 1, "total": 1},
                }, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
                send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref, "rel-lst-1"), body)
                return
            if path == "/api/v2/patients/pref_syn_01":
                body = json.dumps({
                    "patient_ref": "pref_syn_01",
                    "patient_id": "TEST-001",
                    "patient_name": "SAMPLE^A",
                    "birth_date": "20000101",
                    "sex": "O",
                }, separators=(",", ":")).encode("utf-8")
                send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref, "rel-det-1"), body)
                return
            if path == "/api/v2/patients/pref_404_leak_rel":
                send_http_bytes(tls_conn, 404, "Not Found", make_v2_headers(req_ref, "rel-leaked-404"), b'{"error":"not_found"}')
                return
            send_http_bytes(tls_conn, 404, "Not Found", make_v2_headers(req_ref), b'{"error":"not_found"}')

        srv = LoopbackTlsPacsServer(self.certs, handler)
        port = srv.start()
        self.addCleanup(srv.stop)

        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            audit_phi = tmp / "phi.log"
            corr_log = tmp / "corr.log"
            sal_v42 = f"""
                module test_v42_wire;
                import salus.pacs.v2;
                import salus.pacs.client;
                import salus.audit;
                import salus.env;

                fn cnt_err(res: Result<client::FetchedCounts, client::ClientError>) -> str {{
                    match res {{ Ok(_) => "Ok", Err(e) => client::client_error_name(&e.kind) }}
                }}

                export fn main() -> i32 {{
                    let mode = env::arg(0);
                    let port = text::parse_i32(env::arg(1));
                    let ca = env::arg(2);
                    let corr_path = env::arg(3);
                    let dest = v2::ApprovedDestination {{
                        host: "127.0.0.1", port: port, ca_pem: ca,
                        client_cert_pem: "", client_key_pem: "", tls_profile: 0,
                        expected_host: "127.0.0.1", expected_port: port,
                    }};
                    var cli = match client::PacsClient::new(dest, Secret::new("tok-canary-w03-bearer-991"), "sess-v42", 2000) {{
                        Ok(c) => c, Err(_) => return 10,
                    }};
                    match cli.discover_capabilities("req-cap") {{ Ok(_) => {{}}, Err(_) => return 11 }}
                    if mode == "ok" {{
                        var alog = match audit::open_raii(corr_path) {{ Ok(v) => v, Err(_) => return 12 }};
                        let fc = match cli.fetch_counts("req-c") {{ Ok(v) => v, Err(_) => return 13 }};
                        let dc = match cli.authorize_reveal_counts(&mut alog, "UA", &fc.receipt, &fc.data, "v42-wire-cnt", 1700000000000) {{ Ok(v) => v, Err(_) => return 14 }};
                        let lpol = v2::policy_with_name();
                        let fl = match cli.fetch_patients("req-l", 20, 0, "patient_id_asc", "patient_name", "%ED%95%A9%EC%84%B1*", &lpol) {{ Ok(v) => v, Err(_) => return 15 }};
                        let exp3 = PatientId::new("TEST-003");
                        assert(fl.data.row_patient_id_or_empty(0).matches(&exp3));
                        let dpol = match v2::detail_policy_for_principal("UA") {{ Some(v) => v, None => return 16 }};
                        let fd = match cli.fetch_patient_detail("req-d", "pref_syn_01", &dpol) {{ Ok(v) => v, Err(_) => return 17 }};
                        let exp1 = PatientId::new("TEST-001");
                        assert(fd.data.patient_id().matches(&exp1));
                        let dm = match cli.authorize_reveal_detail_meta(&mut alog, "UA", &fd.receipt, &fd.data, "v42-wire-det", 1700000000001) {{ Ok(v) => v, Err(_) => return 18 }};
                        let r404 = match cli.fetch_patient_detail("req-404", "pref_missing_01", &dpol) {{
                            Ok(_) => "Ok",
                            Err(e) => f"{{client::client_error_name(&e.kind)}}:{{e.http_status}}",
                        }};
                        let r404_leak = match cli.fetch_patient_detail("req-404l", "pref_404_leak_rel", &dpol) {{
                            Ok(_) => "Ok",
                            Err(e) => client::client_error_name(&e.kind),
                        }};
                        io::println(f"V42_OK cnt={{dc.total_patients}}/{{dc.total_studies}} sex={{dm.has_sex}} r404={{r404}} leak404={{r404_leak}}");
                        return 0;
                    }}
                    let ce = cnt_err(cli.fetch_counts("req-fault"));
                    io::println(f"V42_HDR_FAULT={{ce}}");
                    return 0;
                }}
            """
            exe = self.build_salus_binary(tmp, "v42_wire", sal_v42, release=True)
            env = self.runtime_env(audit_log=audit_phi)

            r_ok = subprocess.run([str(exe), "ok", str(port), self.certs["ca"], str(corr_log)], env=env, capture_output=True, text=True, timeout=60)
            self.assertEqual(r_ok.returncode, 0, r_ok.stderr)
            self.assertEqual(r_ok.stdout.strip(), "V42_OK cnt=3/4 sex=true r404=DecodeFailed:404 leak404=UnexpectedReleaseRef")
            self.assert_no_canaries(r_ok.stdout, r_ok.stderr, port=port)

            for hmode, exp_err in (
                ("missing_rel", "MissingReleaseRef"),
                ("dup_rel", "DuplicateReleaseRef"),
                ("req_mismatch", "RequestRefMismatch"),
                ("no_cache_ctrl", "HeaderValidationFailed"),
                ("bad_ver_hdr", "UnsupportedServer"),
            ):
                with self.subTest(hdr_fault=hmode):
                    state["hdr_mode"] = hmode
                    rf = subprocess.run([str(exe), "fault", str(port), self.certs["ca"], str(corr_log)], env=env, capture_output=True, text=True, timeout=60)
                    self.assertEqual(rf.returncode, 0, rf.stderr)
                    self.assertEqual(rf.stdout.strip(), f"V42_HDR_FAULT={exp_err}")
                    self.assert_no_canaries(rf.stdout, rf.stderr, port=port)

            self.assert_no_canaries(audit_phi.read_text("utf-8"), corr_log.read_text("utf-8"), port=port)

    def test_v43_preallocation_body_and_header_limits(self) -> None:
        base_counts = b'{"total_patients":2,"total_studies":3'
        state = {"case": "cl_exact"}

        def padded_counts(total_len: int) -> bytes:
            pad = total_len - len(base_counts) - 1
            assert pad >= 0
            return base_counts + (b" " * pad) + b"}"

        def handler(_method: str, path: str, hdrs: dict[str, str], tls_conn: ssl.SSLSocket) -> None:
            req_ref = hdrs.get("x-pacs-request-ref", "missing")
            if path == "/api/v2/capabilities":
                send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref), DEFAULT_CAPS_JSON)
                return
            c = state["case"]
            if c == "cl_small_m1":
                send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref, "rel-b1"), padded_counts(511))
            elif c == "cl_small_n":
                send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref, "rel-b2"), padded_counts(512))
            elif c == "cl_small_p1":
                send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref, "rel-b3"), padded_counts(513))
            elif c == "cl_1gib":
                hdr = (
                    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nCache-Control: no-store\r\n"
                    f"Pragma: no-cache\r\nX-PACS-Contract-Version: 2.0\r\nX-PACS-Request-Ref: {req_ref}\r\n"
                    "X-PACS-Release-Ref: rel-big\r\nContent-Length: 1073741824\r\nConnection: close\r\n\r\n"
                ).encode("utf-8")
                tls_conn.sendall(hdr)
            elif c == "cl_1m_m1":
                send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref, "rel-1m1"), padded_counts(1048575))
            elif c == "cl_1m_n":
                send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref, "rel-1m2"), padded_counts(1048576))
            elif c == "cl_1m_p1":
                send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref, "rel-1m3"), padded_counts(1048577))
            elif c == "frag_n":
                send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref, "rel-fn"), padded_counts(512), chunk_size=13)
            elif c == "frag_p1":
                send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref, "rel-fp"), padded_counts(513), chunk_size=13)
            elif c == "decl_short_eof":
                hdr = (
                    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nCache-Control: no-store\r\n"
                    f"Pragma: no-cache\r\nX-PACS-Contract-Version: 2.0\r\nX-PACS-Request-Ref: {req_ref}\r\n"
                    "X-PACS-Release-Ref: rel-short\r\nContent-Length: 120\r\nConnection: close\r\n\r\n"
                ).encode("utf-8") + padded_counts(60)
                tls_conn.sendall(hdr)
            elif c == "decl_extra_bytes":
                hdr = (
                    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nCache-Control: no-store\r\n"
                    f"Pragma: no-cache\r\nX-PACS-Contract-Version: 2.0\r\nX-PACS-Request-Ref: {req_ref}\r\n"
                    "X-PACS-Release-Ref: rel-long\r\nContent-Length: 60\r\nConnection: close\r\n\r\n"
                ).encode("utf-8") + padded_counts(60) + (b" " * 20)
                tls_conn.sendall(hdr)
            elif c in ("chunk_n", "chunk_p1_split", "chunk_p1_single"):
                hdr = (
                    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nCache-Control: no-store\r\n"
                    f"Pragma: no-cache\r\nX-PACS-Contract-Version: 2.0\r\nX-PACS-Request-Ref: {req_ref}\r\n"
                    "X-PACS-Release-Ref: rel-chk\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
                ).encode("utf-8")
                tls_conn.sendall(hdr)
                if c == "chunk_n":
                    p = padded_counts(512)
                    c1, c2 = p[:300], p[300:]
                    tls_conn.sendall(f"{len(c1):x}\r\n".encode() + c1 + b"\r\n")
                    tls_conn.sendall(f"{len(c2):x}\r\n".encode() + c2 + b"\r\n0\r\n\r\n")
                elif c == "chunk_p1_split":
                    p = padded_counts(513)
                    c1, c2 = p[:300], p[300:]
                    tls_conn.sendall(f"{len(c1):x}\r\n".encode() + c1 + b"\r\n")
                    tls_conn.sendall(f"{len(c2):x}\r\n".encode() + c2 + b"\r\n0\r\n\r\n")
                else:
                    p = padded_counts(513)
                    tls_conn.sendall(f"{len(p):x}\r\n".encode() + p + b"\r\n0\r\n\r\n")
            elif c in ("eof_n", "eof_p1"):
                body = padded_counts(512 if c == "eof_n" else 513)
                send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref, "rel-eof"), body, add_content_length=False)
            elif c in ("hdr_exact", "hdr_over"):
                target_hdr = 512 if c == "hdr_exact" else 513
                base = (
                    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nCache-Control: no-store\r\n"
                    f"Pragma: no-cache\r\nX-PACS-Contract-Version: 2.0\r\nX-PACS-Request-Ref: {req_ref}\r\n"
                    "X-PACS-Release-Ref: rel-hdr\r\nContent-Length: 38\r\nConnection: close\r\nX-Pad: "
                ).encode("utf-8")
                pad_len = target_hdr - len(base)
                assert pad_len >= 1
                wire = base + (b"a" * pad_len) + b"\r\n\r\n" + padded_counts(38)
                tls_conn.sendall(wire)
            elif c == "slow_chunk_timeout":
                hdr = (
                    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nCache-Control: no-store\r\n"
                    f"Pragma: no-cache\r\nX-PACS-Contract-Version: 2.0\r\nX-PACS-Request-Ref: {req_ref}\r\n"
                    "X-PACS-Release-Ref: rel-slow\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
                    "12\r\n{\"total_patients\":\r\n"
                ).encode("utf-8")
                tls_conn.sendall(hdr)
                time.sleep(0.45)

        srv = LoopbackTlsPacsServer(self.certs, handler)
        port = srv.start()
        self.addCleanup(srv.stop)

        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            audit_phi = tmp / "phi.log"
            corr_log = tmp / "corr.log"
            sal_v43 = f"""
                module test_v43_limits;
                import salus.pacs.v2;
                import salus.pacs.client;
                import salus.env;
                import salus.http;

                export fn main() -> i32 {{
                    let port = text::parse_i32(env::arg(0));
                    let ca = env::arg(1);
                    let hdr_lim = text::parse_i32(env::arg(2));
                    let body_lim = text::parse_i32(env::arg(3));
                    let to_ms = text::parse_i32(env::arg(4));

                    let dest = v2::ApprovedDestination {{
                        host: "127.0.0.1", port: port, ca_pem: ca,
                        client_cert_pem: "", client_key_pem: "", tls_profile: 0,
                        expected_host: "127.0.0.1", expected_port: port,
                    }};
                    var cli = match client::PacsClient::with_limits(dest, Secret::new("t"), "sess-v43", hdr_lim, body_lim, to_ms) {{
                        Ok(c) => c, Err(_) => return 10,
                    }};
                    match cli.discover_capabilities("req-cap") {{ Ok(_) => {{}}, Err(_) => return 11 }}
                    match cli.fetch_counts("req-v43") {{
                        Ok(fc) => {{
                            let dc = fc.data.counts_phi().reveal("v43-ok");
                            io::println(f"OK {{dc.total_patients}}/{{dc.total_studies}} active={{http::response_active_count()}}");
                        }},
                        Err(e) => io::println(f"ERR {{client::client_error_name(&e.kind)}} code={{e.net_code}} active={{http::response_active_count()}}"),
                    }}
                    return 0;
                }}
            """
            exe = self.build_salus_binary(tmp, "v43_limits", sal_v43, release=True)
            env = self.runtime_env(audit_log=audit_phi)

            matrix = [
                ("cl_small_m1", 512, 512, 2000, "OK 2/3 active=0"),
                ("cl_small_n", 512, 512, 2000, "OK 2/3 active=0"),
                ("cl_small_p1", 512, 512, 2000, "ERR BodyTooLarge code=-12 active=0"),
                ("cl_1gib", 512, 512, 2000, "ERR BodyTooLarge code=-12 active=0"),
                ("cl_1m_m1", 8192, 1048576, 5000, "OK 2/3 active=0"),
                ("cl_1m_n", 8192, 1048576, 5000, "OK 2/3 active=0"),
                ("cl_1m_p1", 8192, 1048576, 5000, "ERR BodyTooLarge code=-12 active=0"),
                ("frag_n", 512, 512, 3000, "OK 2/3 active=0"),
                ("frag_p1", 512, 512, 3000, "ERR BodyTooLarge code=-12 active=0"),
                ("decl_short_eof", 512, 512, 2000, "ERR TransportError code=-9 active=0"),
                ("decl_extra_bytes", 512, 512, 2000, "ERR TransportError code=-9 active=0"),
                ("chunk_n", 512, 512, 2000, "OK 2/3 active=0"),
                ("chunk_p1_split", 512, 512, 2000, "ERR BodyTooLarge code=-12 active=0"),
                ("chunk_p1_single", 512, 512, 2000, "ERR BodyTooLarge code=-12 active=0"),
                ("eof_n", 512, 512, 2000, "OK 2/3 active=0"),
                ("eof_p1", 512, 512, 2000, "ERR BodyTooLarge code=-12 active=0"),
                ("hdr_exact", 512, 512, 2000, "OK 2/3 active=0"),
                ("hdr_over", 512, 512, 2000, "ERR HeaderTooLarge code=-13 active=0"),
                ("slow_chunk_timeout", 512, 512, 150, "ERR Timeout code=-2 active=0"),
            ]
            for cname, hlim, blim, to_ms, expect_out in matrix:
                with self.subTest(body_limit_case=cname):
                    state["case"] = cname
                    r = subprocess.run([str(exe), str(port), self.certs["ca"], str(hlim), str(blim), str(to_ms)], env=env, capture_output=True, text=True, timeout=30)
                    self.assertEqual(r.returncode, 0, r.stderr)
                    self.assertEqual(r.stdout.strip(), expect_out)
                    self.assert_no_canaries(r.stdout, r.stderr, port=port)

    def test_v44_raii_handle_lifecycle_unwind_and_close_suppression(self) -> None:
        cc = find_cc()
        if not cc:
            self.skipTest("no C compiler available")
        state = {"mode": "ok"}

        def handler(_method: str, path: str, hdrs: dict[str, str], tls_conn: ssl.SSLSocket) -> None:
            req_ref = hdrs.get("x-pacs-request-ref", "missing")
            if path == "/api/v2/capabilities":
                send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref), DEFAULT_CAPS_JSON)
                return
            if state["mode"] == "bad_json":
                send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref, "rel-badj"), b"{bad")
                return
            send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref, "rel-v44"), b'{"total_patients":2,"total_studies":3}')

        srv = LoopbackTlsPacsServer(self.certs, handler)
        port = srv.start()
        self.addCleanup(srv.stop)

        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            audit_phi = tmp / "phi.log"
            # Normal + error paths + 80 sequential (> MAX_RESP_SLOTS 64) + single close + close failure suppression
            # Run on BOTH release and ASan/UBSan (--sanitize-native)!
            sal_v44 = """
                module test_v44_handles;
                import salus.pacs.v2;
                import salus.pacs.client;
                import salus.env;
                import salus.http;

                export fn main() -> i32 {
                    let port = text::parse_i32(env::arg(0));
                    let ca = env::arg(1);
                    let mode = env::arg(2);
                    let dest = v2::ApprovedDestination {
                        host: "127.0.0.1", port: port, ca_pem: ca,
                        client_cert_pem: "", client_key_pem: "", tls_profile: 0,
                        expected_host: "127.0.0.1", expected_port: port,
                    };
                    var cli = match client::PacsClient::new(dest, Secret::new("t"), "sess-v44", 3000) {
                        Ok(c) => c, Err(_) => return 10,
                    };
                    match cli.discover_capabilities("req-cap") { Ok(_) => {}, Err(_) => return 11 }

                    if mode == "bad_decode" {
                        match cli.fetch_counts("req-badj") {
                            Ok(_) => return 12,
                            Err(e) => {
                                let ak = client::client_error_name(&e.kind);
                                let ac = http::response_active_count();
                                io::println(f"ERR_DROP={ak} active={ac}");
                            }
                        }
                        return 0;
                    }

                    // 1. Explicit single-close + stale second close
                    var r0 = match cli.fetch_counts_raw("req-raw0") { Ok(r) => r, Err(_) => return 13 };
                    let a1 = http::response_active_count();
                    assert(a1 == 1);
                    let st0 = r0.status();
                    assert(st0 == 200);
                    let c1 = match r0.close() { Ok(v) => v, Err(_) => return 14 };
                    let a2 = http::response_active_count();
                    assert(c1 == 0 && a2 == 0);
                    let c2 = match r0.close() { Ok(_) => 0, Err(e) => e.code };
                    let a3 = http::response_active_count();
                    assert(c2 == -8 && a3 == 0);

                    // 2. Close failure suppresses disclosure (0 disclosures on stale/failed close)
                    var disclosures: i32 = 0;
                    var r_stale = match cli.fetch_counts_raw("req-stale") { Ok(r) => r, Err(_) => return 15 };
                    let raw_h = r_stale.raw_handle();
                    let cr = http::response_close(raw_h);
                    assert(cr == 0);
                    let suppressed = match client::finalize_and_decode_counts(r_stale, "req-stale", "sess-v44") {
                        Ok(_) => { disclosures += 1; "Ok" },
                        Err(e) => client::client_error_name(&e.kind),
                    };
                    let a4 = http::response_active_count();
                    assert(disclosures == 0 && a4 == 0);

                    // 3. 80 sequential requests (> 64 pool capacity) must reuse slots without ERR_FULL
                    var i: i32 = 0;
                    while i < 80 {
                        let fc = match cli.fetch_counts(f"req-seq-{i}") { Ok(v) => v, Err(_) => return 16 };
                        let _s = fc.data.total_patients_phi();
                        i += 1;
                    }
                    let a5 = http::response_active_count();
                    io::println(f"V44_OK suppressed={suppressed} seq=80 active={a5}");
                    return 0;
                }
            """
            sanitize_cases = (True,) if (TEST_BACKEND == "kcenon" and SANITIZERS_ENABLED) else (False, True)
            for sanitize in sanitize_cases:
                with self.subTest(sanitize=sanitize):
                    state["mode"] = "ok"
                    r = self.build_and_run_release(
                        tmp, f"v44_main_{'asan' if sanitize else 'rel'}", sal_v44,
                        audit_log=audit_phi, args=[str(port), self.certs["ca"], "ok"], sanitize=sanitize,
                    )
                    self.assertEqual(r.stdout.strip(), "V44_OK suppressed=ResponseCloseFailed seq=80 active=0")
                    self.assert_no_canaries(r.stdout, r.stderr, port=port)

                    state["mode"] = "bad_json"
                    exe_path = tmp / f"v44_main_{'asan' if sanitize else 'rel'}"
                    env = self.runtime_env(sanitize=sanitize, audit_log=audit_phi)
                    rb = subprocess.run([str(exe_path), str(port), self.certs["ca"], "bad_decode"], env=env, capture_output=True, text=True, timeout=60)
                    self.assertEqual(rb.returncode, 0, rb.stderr)
                    self.assertEqual(rb.stdout.strip(), "ERR_DROP=DecodeFailed active=0")

            # Panic unwind test with C destructor probe proving active_count == 0 after unwind!
            probe_c = tmp / "http_unwind_probe.c"
            probe_o = tmp / "http_unwind_probe.o"
            probe_c.write_text(UNWIND_ACTIVE_PROBE_C, encoding="utf-8")
            cc_cmd = [cc]
            if SANITIZERS_ENABLED:
                cc_cmd.extend(["-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"])
            else:
                cc_cmd.append("-O2")
            cc_cmd.extend(["-c", str(probe_c), "-o", str(probe_o)])
            cc_res = subprocess.run(cc_cmd, capture_output=True, text=True)
            self.assertEqual(cc_res.returncode, 0, cc_res.stderr)

            state["mode"] = "ok"
            sal_unwind = """
                module test_v44_unwind;
                import salus.pacs.v2;
                import salus.pacs.client;
                import salus.env;
                import salus.http;

                fn hold_and_panic(cli: &client::PacsClient) {
                    let resp = match cli.fetch_counts_raw("req-unwind") { Ok(r) => r, Err(_) => { assert(false); return; } };
                    let active_now = http::response_active_count();
                    assert(active_now == 1);
                    let st_now = resp.status();
                    assert(st_now == 200);
                    assert(false);
                }

                export fn main() -> i32 {
                    let port = text::parse_i32(env::arg(0));
                    let ca = env::arg(1);
                    let dest = v2::ApprovedDestination {
                        host: "127.0.0.1", port: port, ca_pem: ca,
                        client_cert_pem: "", client_key_pem: "", tls_profile: 0,
                        expected_host: "127.0.0.1", expected_port: port,
                    };
                    var cli = match client::PacsClient::new(dest, Secret::new("t"), "sess-unwind", 3000) {
                        Ok(c) => c, Err(_) => return 10,
                    };
                    match cli.discover_capabilities("req-cap") { Ok(_) => {}, Err(_) => return 11 }
                    hold_and_panic(&cli);
                    return 0;
                }
            """
            ru = self.build_and_run_release(
                tmp, "v44_unwind", sal_unwind, audit_log=audit_phi,
                args=[str(port), self.certs["ca"]], expect_nonzero=True, link_args=[str(probe_o)],
            )
            m = re.search(r"UNWIND_HTTP_ACTIVE=(\d+)", ru.stderr)
            self.assertIsNotNone(m, f"destructor probe output missing:\n{ru.stderr}")
            self.assertEqual(int(m.group(1)), 0, f"HttpResponse leaked across panic unwind:\n{ru.stderr}")

    def test_v46_reveal_audit_durability_revocation_correlation_and_growth(self) -> None:
        state = {"hdr_mode": "ok"}

        def handler(_method: str, path: str, hdrs: dict[str, str], tls_conn: ssl.SSLSocket) -> None:
            req_ref = hdrs.get("x-pacs-request-ref", "missing")
            if path == "/api/v2/capabilities":
                send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref), DEFAULT_CAPS_JSON)
                return
            if path == "/api/v2/dashboard/counts":
                if state["hdr_mode"] == "t060_missing_rel":
                    send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref, None), b'{"total_patients":2,"total_studies":3}')
                elif state["hdr_mode"] == "t061_dup_rel":
                    send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref, "rel-1", extra=[("X-PACS-Release-Ref", "rel-2")]), b'{"total_patients":2,"total_studies":3}')
                elif state["hdr_mode"] == "t062_wrong_req":
                    send_http_bytes(tls_conn, 200, "OK", make_v2_headers("req-other", "rel-1"), b'{"total_patients":2,"total_studies":3}')
                else:
                    send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref, "rel-w03-58"), b'{"total_patients":2,"total_studies":3}')
                return
            if path == "/api/v2/patients/pref_syn_03":
                send_http_bytes(tls_conn, 200, "OK", make_v2_headers(req_ref, "rel-det-58"), b'{"patient_ref":"pref_syn_03","patient_id":"TEST-003"}')
                return
            send_http_bytes(tls_conn, 404, "Not Found", make_v2_headers(req_ref), b'{"error":"not_found"}')

        srv = LoopbackTlsPacsServer(self.certs, handler)
        port = srv.start()
        self.addCleanup(srv.stop)

        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            sal_v46 = """
                module test_v46_audit_reveal;
                import salus.pacs.v2;
                import salus.pacs.client;
                import salus.audit;
                import salus.env;

                export fn main() -> i32 {
                    let mode = env::arg(0);
                    let port = text::parse_i32(env::arg(1));
                    let ca = env::arg(2);
                    let corr_path = env::arg(3);
                    let dest = v2::ApprovedDestination {
                        host: "127.0.0.1", port: port, ca_pem: ca,
                        client_cert_pem: "", client_key_pem: "", tls_profile: 0,
                        expected_host: "127.0.0.1", expected_port: port,
                    };
                    var cli = match client::PacsClient::new(dest, Secret::new("tok-canary-w03-bearer-991"), "sess-t058", 3000) {
                        Ok(c) => c, Err(_) => return 10,
                    };
                    match cli.discover_capabilities("req-cap") { Ok(_) => {}, Err(_) => return 11 }

                    var alog = match audit::open_raii(corr_path) { Ok(v) => v, Err(_) => return 12 };

                    if mode == "t058_ok" || mode == "fail_runtime_audit" {
                        let fc = match cli.fetch_counts("req-058") { Ok(v) => v, Err(_) => return 13 };
                        let dc = match cli.authorize_reveal_counts(&mut alog, "U0", &fc.receipt, &fc.data, "v46-t058", 1700000000058) {
                            Ok(v) => v,
                            Err(e) => {
                                let ek = client::client_error_name(&e.kind);
                                io::println(f"GATE_ERR={ek}");
                                return 14;
                            }
                        };
                        if mode == "t058_ok" {
                            let dpol = match v2::detail_policy_for_principal("U0") { Some(p) => p, None => return 25 };
                            let fd = match cli.fetch_patient_detail("req-058-d", "pref_syn_03", &dpol) { Ok(v) => v, Err(_) => return 26 };
                            let ref_phi = fd.data.patient_ref_phi();
                            let rev_ref = match cli.authorize_reveal_str(&mut alog, "U0", &fd.receipt, &ref_phi, "v46-t058-ref", 1700000000059) {
                                Ok(s) => text::byte_len(s), Err(_) => return 27,
                            };
                            let rev_name = match cli.authorize_reveal_opt_str(&mut alog, "U0", &fd.receipt, fd.data.patient_name_phi(), "v46-t058-opt", 1700000000060) {
                                Ok(opt) => match opt { Some(_) => 1, None => 0 }, Err(_) => return 28,
                            };
                            assert(rev_ref == 11 && rev_name == 0);
                        }
                        io::println(f"DISCLOSED={dc.total_patients}/{dc.total_studies} rel={fc.receipt.release_ref} sess={fc.receipt.session_id}");
                        return 0;
                    }

                    if mode == "t059_sync_fail" {
                        let fc = match cli.fetch_counts("req-059") { Ok(v) => v, Err(_) => return 15 };
                        // Simulate write/fsync failure by closing correlation audit log handle out-of-band.
                        let cl_rc = audit::close(alog.raw_handle());
                        assert(cl_rc == 0);
                        match cli.authorize_reveal_counts(&mut alog, "U0", &fc.receipt, &fc.data, "v46-t059", 1700000000059) {
                            Ok(_) => { io::println("DISCLOSED_UNEXPECTED"); return 16; },
                            Err(e) => {
                                let ek = client::client_error_name(&e.kind);
                                io::println(f"SYNC_FAIL={ek} req={fc.receipt.request_ref} rel={fc.receipt.release_ref} sess={fc.receipt.session_id}");
                            }
                        }
                        return 0;
                    }

                    if mode == "hdr_reject" {
                        match cli.fetch_counts("req-hdr-blk") {
                            Ok(_) => { io::println("DISCLOSED_UNEXPECTED"); return 17; },
                            Err(e) => {
                                let ek = client::client_error_name(&e.kind);
                                io::println(f"HDR_BLK={ek}");
                            }
                        }
                        return 0;
                    }

                    if mode == "t063_prev_session" {
                        let fc = match cli.fetch_counts("req-063") { Ok(v) => v, Err(_) => return 18 };
                        let old_receipt = client::TransferReceipt {
                            request_ref: fc.receipt.request_ref,
                            release_ref: fc.receipt.release_ref,
                            session_id: "sess-previous-000",
                            endpoint: fc.receipt.endpoint,
                        };
                        match cli.authorize_reveal_counts(&mut alog, "U0", &old_receipt, &fc.data, "v46-t063", 1700000000063) {
                            Ok(_) => { io::println("DISCLOSED_UNEXPECTED"); return 19; },
                            Err(e) => {
                                let ek = client::client_error_name(&e.kind);
                                io::println(f"PREV_SESS={ek} rel={old_receipt.release_ref}");
                            }
                        }
                        return 0;
                    }

                    if mode == "revoke" {
                        let fc = match cli.fetch_counts("req-rev") { Ok(v) => v, Err(_) => return 20 };
                        cli.revoke();
                        let rev_fetch = match cli.fetch_counts("req-rev-2") { Ok(_) => "Ok", Err(e) => client::client_error_name(&e.kind) };
                        match cli.authorize_reveal_counts(&mut alog, "U0", &fc.receipt, &fc.data, "v46-rev", 1700000000064) {
                            Ok(_) => { io::println("DISCLOSED_UNEXPECTED"); return 21; },
                            Err(e) => {
                                let ek = client::client_error_name(&e.kind);
                                io::println(f"REVOKED={ek} next={rev_fetch} rel={fc.receipt.release_ref}");
                            }
                        }
                        return 0;
                    }

                    if mode == "seed_and_verify" {
                        let count = text::parse_i32(env::arg(4));
                        var k: i32 = 0;
                        while k < count {
                            let sr = client::TransferReceipt {
                                request_ref: f"seed-req-{k}",
                                release_ref: f"seed-rel-{k}",
                                session_id: "sess-seed",
                                endpoint: "dashboard_counts",
                            };
                            match client::record_transfer_correlation(&mut alog, "U0", &sr, "ok", 1700000000000 + k.into()) {
                                Ok(_) => {}, Err(_) => return 22,
                            }
                            k += 1;
                        }
                        let fc = match cli.fetch_counts(f"req-grow-{count}") { Ok(v) => v, Err(_) => return 23 };
                        let dc = match cli.authorize_reveal_counts(&mut alog, "U0", &fc.receipt, &fc.data, "v46-grow", 1700000009999) {
                            Ok(v) => v, Err(_) => return 24,
                        };
                        io::println(f"GROW={count} total={dc.total_patients}/{dc.total_studies}");
                        return 0;
                    }
                    return 99;
                }
            """
            # Build BOTH --release (fail-closed runtime audit mandatory) and debug binary
            rel_exe = self.build_salus_binary(tmp, "v46_rel", sal_v46, release=True)
            dbg_exe = self.build_salus_binary(tmp, "v46_dbg", sal_v46, release=False)

            # 1. T058 normal reveal in --release + audit verify_chain == 0
            phi_log_ok = tmp / "phi_ok.log"
            corr_ok = tmp / "corr_ok.log"
            r_ok = subprocess.run(
                [str(rel_exe), "t058_ok", str(port), self.certs["ca"], str(corr_ok)],
                env=self.runtime_env(audit_log=phi_log_ok, extra={"SALUS_AUDIT_REQUIRED": "1"}),
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(r_ok.returncode, 0, r_ok.stderr)
            self.assertEqual(r_ok.stdout.strip(), "DISCLOSED=2/3 rel=rel-w03-58 sess=sess-t058")
            self.assert_no_canaries(r_ok.stdout, r_ok.stderr, phi_log_ok.read_text("utf-8"), corr_ok.read_text("utf-8"), port=port)

            # 2. Missing SALUS_AUDIT_LOG in --release AND in debug+SALUS_AUDIT_REQUIRED=1 -> 0 disclosures!
            corr_miss = tmp / "corr_miss.log"
            clean_env = self.runtime_env()
            clean_env.pop("SALUS_AUDIT_LOG", None)
            clean_env.pop("SALUS_AUDIT_REQUIRED", None)
            missing_cases = [
                ("debug_required_missing", dbg_exe, {"SALUS_AUDIT_REQUIRED": "1"}),
            ]
            if not SANITIZERS_ENABLED:
                missing_cases.insert(0, ("release_missing", rel_exe, {}))
            else:
                missing_cases.insert(0, ("sanitized_required_missing", rel_exe, {"SALUS_AUDIT_REQUIRED": "1"}))
            for exe_tag, exe_p, extra_e in missing_cases:
                with self.subTest(runtime_audit_fail=exe_tag):
                    r_m = subprocess.run(
                        [str(exe_p), "fail_runtime_audit", str(port), self.certs["ca"], str(corr_miss)],
                        env={**clean_env, **extra_e}, capture_output=True, text=True, timeout=60,
                    )
                    self.assertNotEqual(r_m.returncode, 0)
                    self.assertNotIn("DISCLOSED=", r_m.stdout)
                    self.assertIn("SALUS_AUDIT_LOG", r_m.stderr)

            # 3. Unwritable (0444) and directory SALUS_AUDIT_LOG -> 0 disclosures!
            ro_phi = tmp / "phi_ro.log"
            ro_phi.write_text("", encoding="utf-8")
            ro_phi.chmod(0o444)
            dir_phi = tmp / "phi_dir"
            dir_phi.mkdir()
            for bad_label, bad_path in (("ro_file", ro_phi), ("directory", dir_phi)):
                with self.subTest(runtime_audit_path=bad_label):
                    rb = subprocess.run(
                        [str(rel_exe), "fail_runtime_audit", str(port), self.certs["ca"], str(corr_miss)],
                        env={**clean_env, "SALUS_AUDIT_LOG": str(bad_path)}, capture_output=True, text=True, timeout=60,
                    )
                    self.assertNotEqual(rb.returncode, 0)
                    self.assertNotIn("DISCLOSED=", rb.stdout)
                    if bad_label == "ro_file":
                        self.assertEqual(ro_phi.read_text("utf-8"), "")
            ro_phi.chmod(0o600)

            # 4. T059 local_audit_sync_failed -> 0 disclosures, transfer receipt preserved!
            # Also verify correlation AuditLog::open_raii fails on 0444, dir, symlink, /dev/null.
            corr_ro = tmp / "corr_ro.log"
            corr_ro.write_text("", encoding="utf-8")
            corr_ro.chmod(0o444)
            corr_dir = tmp / "corr_dir"
            corr_dir.mkdir()
            corr_lnk = tmp / "corr_symlink.log"
            corr_lnk.symlink_to(tmp / "corr_ok.log")
            sal_open_fail = """
                module test_v46_open_fail;
                import salus.audit;
                import salus.env;
                export fn main() -> i32 {
                    let p = env::arg(0);
                    let rc = match audit::open_raii(p) {
                        Ok(_) => { io::println("UNEXPECTED_OPEN"); 1 },
                        Err(e) => { io::println(f"OPEN_FAIL code={e.code}"); 0 },
                    };
                    return rc;
                }
            """
            open_exe = self.build_salus_binary(tmp, "open_fail", sal_open_fail, release=True)
            for label, target in (("ro", corr_ro), ("dir", corr_dir), ("symlink", corr_lnk), ("missing_parent", tmp / "no_such_dir" / "corr.log")):
                ro_res = subprocess.run([str(open_exe), str(target)], env=clean_env, capture_output=True, text=True, timeout=30)
                self.assertEqual(ro_res.returncode, 0, f"{label}: {ro_res.stdout} {ro_res.stderr}")
                self.assertIn("OPEN_FAIL code=", ro_res.stdout, f"{label}: {ro_res.stdout}")
            corr_ro.chmod(0o600)

            phi_59 = tmp / "phi_59.log"
            corr_59 = tmp / "corr_59.log"
            r59 = subprocess.run(
                [str(rel_exe), "t059_sync_fail", str(port), self.certs["ca"], str(corr_59)],
                env={**clean_env, "SALUS_AUDIT_LOG": str(phi_59)}, capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(r59.returncode, 0, r59.stderr)
            self.assertEqual(r59.stdout.strip(), "SYNC_FAIL=AuditSyncFailed req=req-059 rel=rel-w03-58 sess=sess-t058")
            self.assertNotIn("DISCLOSED", r59.stdout)
            self.assertFalse(phi_59.exists(), "Runtime SALUS_AUDIT_LOG must have 0 disclosures on T059")

            # 5. T060-T062 blocked before reveal (0 runtime disclosures)
            for hdr_m, exp_kind in (
                ("t060_missing_rel", "MissingReleaseRef"),
                ("t061_dup_rel", "DuplicateReleaseRef"),
                ("t062_wrong_req", "RequestRefMismatch"),
            ):
                state["hdr_mode"] = hdr_m
                r_blk = subprocess.run(
                    [str(rel_exe), "hdr_reject", str(port), self.certs["ca"], str(corr_59)],
                    env={**clean_env, "SALUS_AUDIT_LOG": str(phi_59)}, capture_output=True, text=True, timeout=60,
                )
                self.assertEqual(r_blk.returncode, 0, r_blk.stderr)
                self.assertEqual(r_blk.stdout.strip(), f"HDR_BLK={exp_kind}")
                self.assertFalse(phi_59.exists())

            # 6. T063 prior-session response & revocation -> 0 disclosures, receipt preserved
            state["hdr_mode"] = "ok"
            r63 = subprocess.run(
                [str(rel_exe), "t063_prev_session", str(port), self.certs["ca"], str(corr_59)],
                env={**clean_env, "SALUS_AUDIT_LOG": str(phi_59)}, capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(r63.returncode, 0, r63.stderr)
            self.assertEqual(r63.stdout.strip(), "PREV_SESS=SessionMismatch rel=rel-w03-58")
            self.assertFalse(phi_59.exists())

            r_rev = subprocess.run(
                [str(rel_exe), "revoke", str(port), self.certs["ca"], str(corr_59)],
                env={**clean_env, "SALUS_AUDIT_LOG": str(phi_59)}, capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(r_rev.returncode, 0, r_rev.stderr)
            self.assertEqual(r_rev.stdout.strip(), "REVOKED=SessionRevoked next=SessionRevoked rel=rel-w03-58")
            self.assertFalse(phi_59.exists())

            # 7. Growing audit history (0, 100, 1000 pre-seeded hash-chained records) + chain verify
            verify_sal = """
                module test_v46_verify_chain;
                import salus.audit;
                import salus.env;
                export fn main() -> i32 {
                    return audit::verify_chain(env::arg(0));
                }
            """
            ver_exe = self.build_salus_binary(tmp, "verify_chain", verify_sal, release=True)

            for seed_n in (0, 100, 1000):
                with self.subTest(audit_history_size=seed_n):
                    phi_g = tmp / f"phi_grow_{seed_n}.log"
                    corr_g = tmp / f"corr_grow_{seed_n}.log"
                    rg = subprocess.run(
                        [str(rel_exe), "seed_and_verify", str(port), self.certs["ca"], str(corr_g), str(seed_n)],
                        env={**clean_env, "SALUS_AUDIT_LOG": str(phi_g), "SALUS_AUDIT_REQUIRED": "1"},
                        capture_output=True, text=True, timeout=60,
                    )
                    self.assertEqual(rg.returncode, 0, rg.stderr)
                    self.assertEqual(rg.stdout.strip(), f"GROW={seed_n} total=2/3")
                    vc = subprocess.run([str(ver_exe), str(corr_g)], env=clean_env, capture_output=True, text=True, timeout=30)
                    self.assertEqual(vc.returncode, 0, f"audit::verify_chain failed at {seed_n}: {vc.stderr}")
                    lines = [ln for ln in corr_g.read_text("utf-8").splitlines() if ln.strip()]
                    # Magic header + seed_n + 1 reveal entry
                    self.assertEqual(len(lines), seed_n + 2)
                    self.assert_no_canaries(phi_g.read_text("utf-8"), corr_g.read_text("utf-8"), port=port)


if __name__ == "__main__":
    unittest.main(argv=UNITTEST_ARGV)
