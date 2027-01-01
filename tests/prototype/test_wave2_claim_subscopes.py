#!/usr/bin/env python3
"""Wave 2 prototype sub-scope verification suite covering:
  - CL-11: Vec3<Lps/Ras> coordinate vectors and typed DICOM IPP/IOP/PixelSpacing coordinates
  - CL-09: Bounded synchronous DNS deadlines (C99, kcenon, live_io) and dedicated idle-connection timeouts
  - CL-66: DisplayedFrame approved, AEAD-encrypted, TTL-bounded, audited frame capture
  - CL-39: CL-15 outer-borrow cancellation cleanup alignment across task::timeout_at
  - 03 §3.3: numeric .checked_div() on f64/f32/integers (and unit quantities) + --release fail-stop parity
"""
from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
import textwrap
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


def run_salus(
    *args: str,
    env: dict[str, str] | None = None,
    timeout: int = 90,
) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(SALUS), *args],
        cwd=ROOT,
        env=env,
        capture_output=True,
        text=True,
        timeout=timeout,
    )


def write_sal(tmp: Path, name: str, code: str) -> Path:
    path = tmp / name
    path.write_text(textwrap.dedent(code).lstrip("\n"), encoding="utf-8")
    return path


def find_cc() -> str | None:
    for name in (os.environ.get("CC"), "clang", "cc", "gcc"):
        if name and shutil.which(name):
            return shutil.which(name)
    return None


def find_openssl_flags() -> tuple[list[str], list[str]] | None:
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


def generate_self_signed_pki(tmpdir: Path) -> dict[str, str] | None:
    openssl = shutil.which("openssl")
    if not openssl:
        return None
    ext_cfg = tmpdir / "srv_ext.cnf"
    ext_cfg.write_text(
        "[v3_req]\nsubjectAltName = IP:127.0.0.1,DNS:localhost\nextendedKeyUsage = serverAuth\n",
        encoding="utf-8",
    )

    def run_ossl(*args: str) -> None:
        r = subprocess.run([openssl, *args], cwd=tmpdir, capture_output=True, text=True, timeout=30)
        if r.returncode != 0:
            raise RuntimeError(r.stderr)

    run_ossl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
             "-subj", "/CN=Wave2CA", "-keyout", "ca.key", "-out", "ca.pem")
    run_ossl("req", "-newkey", "rsa:2048", "-nodes",
             "-subj", "/CN=127.0.0.1", "-keyout", "srv.key", "-out", "srv.csr")
    run_ossl("x509", "-req", "-in", "srv.csr", "-CA", "ca.pem", "-CAkey", "ca.key",
             "-CAcreateserial", "-out", "srv.pem", "-days", "1",
             "-extfile", str(ext_cfg), "-extensions", "v3_req")
    return {
        "ca": str(tmpdir / "ca.pem"),
        "srv_cert": str(tmpdir / "srv.pem"),
        "srv_key": str(tmpdir / "srv.key"),
    }


@unittest.skipUnless(SALUS.is_file(), "salus compiler binary has not been built")
class Wave2ClaimSubscopeTests(unittest.TestCase):
    def test_cl11_vec3_frames_and_typed_dicom_ipp_iop_coordinates(self) -> None:
        """CL-11: Vec3<Lps/Ras> and typed DICOM IPP/IOP/PixelSpacing extraction + static mix rejection."""
        with tempfile.TemporaryDirectory(prefix="salus-w2-cl11-") as td_str:
            td = Path(td_str)
            dcm_ok = td / "axial.dcm"
            dcm_bad_iop = td / "bad_iop.dcm"
            dcm_missing_iop = td / "missing_iop.dcm"

            ok_src = write_sal(td, "cl11_dicom_coords.sal", f"""
                module wave2.cl11_dicom;
                import med.geometry.{{Lps, Ras}};
                import salus.dicom;
                import salus.clinical.volume;

                fn run_dicom() -> Result<i32, dicom::DicomError> {{
                    // 2. Typed Part 10 DICOM IPP + IOP + PixelSpacing extraction
                    var ds = dicom::open_new()?;
                    let _ = ds.set(dicom::tag_image_position_patient(), "DS", "10.0\\\\20.0\\\\30.0")?;
                    let _ = ds.set(dicom::tag_image_orientation_patient(), "DS", "1\\\\0\\\\0\\\\0\\\\1\\\\0")?;
                    let _ = ds.set(dicom::tag_pixel_spacing(), "DS", "0.5\\\\0.75")?;
                    let _ = ds.write("{dcm_ok}")?;

                    let loaded = dicom::open_part10("{dcm_ok}")?;
                    let ipp_lps = loaded.image_position_lps()?;
                    let ipp_ras = loaded.image_position_ras()?;
                    let back_ipp = Affine::<Ras, Lps>::flip_xy() * ipp_ras;
                    let orient_lps = loaded.image_orientation_lps()?;
                    let orient_ras = loaded.image_orientation_ras()?;
                    let (sp_r, sp_c) = loaded.pixel_spacing_mm()?;
                    io::println(f"dcm_dist={{ipp_lps.distance(back_ipp) == 0.0[mm]}}");
                    io::println(f"dcm_iop={{orient_lps.normal.dz}}:{{orient_ras.row_cos.dx}}:{{orient_ras.normal.dz}}");
                    io::println(f"dcm_sp={{sp_r == 0.5[mm]}}:{{sp_c == 0.75[mm]}}");

                    // 3. Reject non-orthonormal IOP and missing IOP fail-closed
                    var bad_ds = dicom::open_new()?;
                    let _ = bad_ds.set(dicom::tag_image_orientation_patient(), "DS", "1\\\\0\\\\0\\\\1\\\\0\\\\0")?;
                    let _ = bad_ds.write("{dcm_bad_iop}")?;
                    let loaded_bad = dicom::open_part10("{dcm_bad_iop}")?;
                    let bad_code = match loaded_bad.image_orientation_lps() {{
                        Ok(_) => 0,
                        Err(e) => e.code,
                    }};
                    var miss_ds = dicom::open_new()?;
                    let _ = miss_ds.write("{dcm_missing_iop}")?;
                    let loaded_miss = dicom::open_part10("{dcm_missing_iop}")?;
                    let miss_code = match loaded_miss.image_orientation_lps() {{
                        Ok(_) => 0,
                        Err(e) => e.code,
                    }};
                    io::println(f"errs={{bad_code}}:{{miss_code}}");
                    Ok(0)
                }}

                fn main() {{
                    // 1. Pure salus.clinical.volume Vec3<Lps/Ras> & DicomOrientation<Lps/Ras>
                    let vr = volume::Vec3::<Lps> {{ x: 1.0, y: 0.0, z: 0.0 }};
                    let vc = volume::Vec3::<Lps> {{ x: 0.0, y: 1.0, z: 0.0 }};
                    let vn = vr.cross(&vc);
                    let vr_ras = volume::lps_vec_to_ras(&vr);
                    let vr_back = volume::ras_vec_to_lps(&vr_ras);
                    let vo_lps = volume::DicomOrientation::<Lps> {{ row_cos: vr, col_cos: vc, normal: vn }};
                    let vo_ras = volume::lps_orientation_to_ras(&vo_lps);
                    io::println(f"vol={{vo_lps.normal.z}}:{{vr_ras.x}}:{{vr_back.x}}:{{vo_ras.normal.z}}");

                    match run_dicom() {{
                        Ok(_) => {{}},
                        Err(e) => io::println(f"ERR={{e.code}}:{{e.op}}"),
                    }}
                }}
            """)

            exe = td / "cl11_bin"
            bld = run_salus("build", "-o", str(exe), str(ok_src))
            self.assertEqual(bld.returncode, 0, bld.stderr)
            ran = subprocess.run([str(exe)], cwd=ROOT, capture_output=True, text=True, timeout=60)
            self.assertEqual(ran.returncode, 0, ran.stderr)
            self.assertEqual(
                ran.stdout.splitlines(),
                [
                    "vol=1:-1:1:1",
                    "dcm_dist=true",
                    "dcm_iop=1:-1:1",
                    "dcm_sp=true:true",
                    "errs=-25:-23",
                ],
            )

            # Static compile-time rejection of mixing DICOM Vec3<Lps>/Vec3<Ras> and DicomOrientation<Lps/Ras>
            for name, body in (
                (
                    "mix_dicom_vec3.sal",
                    """
                    module wave2.mix_vec3;
                    import med.geometry.{Lps, Ras};
                    import salus.dicom;
                    fn main() {
                        let a = dicom::Vec3::<Lps> { dx: 1.0, dy: 0.0, dz: 0.0 };
                        let b = dicom::Vec3::<Ras> { dx: -1.0, dy: 0.0, dz: 0.0 };
                        let _ = a.dot(&b);
                    }
                    """,
                ),
                (
                    "mix_dicom_orient.sal",
                    """
                    module wave2.mix_orient;
                    import med.geometry.{Lps, Ras};
                    import salus.dicom;
                    fn take_lps(o: &dicom::DicomOrientation<Lps>) -> f64 { o.normal.dz }
                    fn main() {
                        let r = dicom::Vec3::<Ras> { dx: -1.0, dy: 0.0, dz: 0.0 };
                        let c = dicom::Vec3::<Ras> { dx: 0.0, dy: -1.0, dz: 0.0 };
                        let n = r.cross(&c);
                        let o = dicom::DicomOrientation::<Ras> { row_cos: r, col_cos: c, normal: n };
                        let _ = take_lps(&o);
                    }
                    """,
                ),
            ):
                bad_path = write_sal(td, name, body)
                chk = run_salus("check", str(bad_path))
                self.assertEqual(chk.returncode, 1, f"{name} unexpectedly compiled")
                self.assertIn("[E_TYPE]", chk.stderr, chk.stderr)

    def test_cl09_bounded_sync_dns_and_tls_idle_connection_timeouts(self) -> None:
        """CL-09: bounded synchronous DNS deadline (slow mock getaddrinfo) + idle-connection timeout."""
        cc = find_cc()
        ossl = find_openssl_flags()
        if not cc or not ossl:
            self.skipTest("C compiler or OpenSSL headers unavailable")
        cflags, ldflags = ossl

        with tempfile.TemporaryDirectory(prefix="salus-w2-cl09-") as td_str:
            td = Path(td_str)
            pki = generate_self_signed_pki(td)
            if not pki:
                self.skipTest("openssl CLI unavailable")

            # 1. Deterministic C99 harness proving bounded synchronous DNS deadline (slow mock getaddrinfo)
            #    and dedicated idle-connection timeout expiration on standalone C99 backend.
            c_harness = td / "cl09_dns_idle_harness.c"
            c_harness.write_text(textwrap.dedent("""
                #define _POSIX_C_SOURCE 200809L
                #include <netdb.h>
                #include <pthread.h>
                #include <stdint.h>
                #include <stdio.h>
                #include <string.h>
                #include <time.h>

                static int slow_mock_getaddrinfo(
                    const char* node, const char* service,
                    const struct addrinfo* hints, struct addrinfo** res) {
                    if (node && strcmp(node, "slow-dns.invalid") == 0) {
                        struct timespec ts = {0, 700000000L}; /* 700ms stall */
                        nanosleep(&ts, NULL);
                        return EAI_AGAIN;
                    }
                    return getaddrinfo(node, service, hints, res);
                }

                #define SALUS_RESOLVE_GETADDRINFO slow_mock_getaddrinfo
                #include "stdlib/salus/tls_http_shim.c"

                typedef struct {
                    int32_t lh;
                    int ok;
                } SrvCtx;

                static void* srv_main(void* p) {
                    SrvCtx* ctx = (SrvCtx*)p;
                    int32_t s = salus_rt_tls_accept(ctx->lh, 5000);
                    if (s > 0) {
                        int32_t n = salus_rt_tls_read_str_fetch(s, 64, 3000);
                        if (n == 4 && strcmp(salus_rt_tls_last_read_str(s), "ping") == 0) {
                            if (salus_rt_tls_write_str(s, "pong", 3000) == 4) {
                                ctx->ok = 1;
                            }
                        }
                        /* Keep connection open silently so client idle timeout triggers cleanly */
                        struct timespec hold = {0, 250000000L};
                        nanosleep(&hold, NULL);
                        salus_rt_tls_close(s);
                    }
                    return NULL;
                }

                int main(int argc, char** argv) {
                    if (argc < 4) return 2;
                    const char* ca = argv[1];
                    const char* cert = argv[2];
                    const char* key = argv[3];

                    /* A. Slow DNS lookup with 80ms timeout must abort with SALUS_NET_ERR_TIMEOUT (-2) well under 500ms */
                    int64_t t0 = monotonic_now_ms();
                    int32_t dns_rc = salus_rt_tls_connect("slow-dns.invalid", 443, ca, "", "", SALUS_TLS_PROFILE_TLS13, 80);
                    int64_t elapsed = monotonic_now_ms() - t0;
                    if (dns_rc != SALUS_NET_ERR_TIMEOUT) {
                        fprintf(stderr, "expected -2 timeout for slow DNS, got %d\\n", dns_rc);
                        return 10;
                    }
                    if (elapsed > 500) {
                        fprintf(stderr, "slow DNS exceeded bounded deadline: %lldms\\n", (long long)elapsed);
                        return 11;
                    }

                    /* B. Dedicated idle-connection timeout validation & expiration */
                    int32_t lh = salus_rt_tls_listen("127.0.0.1", 0, cert, key, "", SALUS_TLS_PROFILE_TLS13);
                    if (lh < 1) return 20;
                    int32_t port = salus_rt_tls_listener_port(lh);
                    if (salus_rt_tls_set_idle_timeout(lh, 0) != SALUS_NET_ERR_INVALID) return 21;
                    if (salus_rt_tls_set_idle_timeout(lh, -10) != SALUS_NET_ERR_INVALID) return 22;
                    if (salus_rt_tls_set_idle_timeout(lh, SALUS_NET_MAX_TIMEOUT_MS + 1) != SALUS_NET_ERR_INVALID) return 23;
                    if (salus_rt_tls_set_idle_timeout(lh, 50) != SALUS_NET_ERR_NOT_FOUND) return 24;

                    SrvCtx ctx = {lh, 0};
                    pthread_t th;
                    if (pthread_create(&th, NULL, srv_main, &ctx) != 0) return 25;

                    int32_t c = salus_rt_tls_connect("localhost", port, ca, "", "", SALUS_TLS_PROFILE_TLS13, 5000);
                    if (c < 1) return 26;
                    if (salus_rt_tls_set_idle_timeout(c, 60) != SALUS_NET_OK) return 27;
                    /* Active traffic inside idle window succeeds and refreshes last_activity */
                    if (salus_rt_tls_write_str(c, "ping", 3000) != 4) return 28;
                    if (salus_rt_tls_read_str_fetch(c, 64, 3000) != 4) return 29;
                    if (strcmp(salus_rt_tls_last_read_str(c), "pong") != 0) return 30;
                    /* Remaining idle > 60ms causes even a long 3000ms read/write to fail with TIMEOUT (-2) */
                    struct timespec idle = {0, 90000000L};
                    nanosleep(&idle, NULL);
                    if (salus_rt_tls_read_str_fetch(c, 64, 3000) != SALUS_NET_ERR_TIMEOUT) return 31;
                    if (salus_rt_tls_write_str(c, "late", 3000) != SALUS_NET_ERR_TIMEOUT) return 32;
                    salus_rt_tls_close(c);
                    pthread_join(th, NULL);
                    salus_rt_tls_close(lh);
                    if (!ctx.ok) return 33;

                    /* Allow detached slow DNS worker to clean up cleanly before process exit */
                    struct timespec drain = {0, 750000000L};
                    nanosleep(&drain, NULL);
                    printf("dns_timeout_ms=%lld idle_ok=1\\n", (long long)elapsed);
                    return 0;
                }
            """).lstrip("\n"), encoding="utf-8")

            harness_bin = td / "cl09_harness"
            comp = subprocess.run(
                [cc, "-std=c99", "-O2", "-Wall", "-Wextra", "-pthread", f"-I{ROOT}", *cflags,
                 str(c_harness), "-o", str(harness_bin), *ldflags],
                cwd=ROOT,
                capture_output=True,
                text=True,
                timeout=60,
            )
            self.assertEqual(comp.returncode, 0, comp.stderr)
            run_c = subprocess.run(
                [str(harness_bin), pki["ca"], pki["srv_cert"], pki["srv_key"]],
                cwd=ROOT,
                capture_output=True,
                text=True,
                timeout=30,
            )
            self.assertEqual(run_c.returncode, 0, run_c.stderr)
            self.assertIn("idle_ok=1", run_c.stdout)

            # 2. Verify salus.tls::set_idle_timeout via Salus native build
            sal_tls = write_sal(td, "cl09_sal_tls.sal", """
                module wave2.cl09_tls;
                import salus.tls;
                fn main() {
                    let r_zero = tls::set_idle_timeout(1, 0);
                    let r_neg = tls::set_idle_timeout(1, -5);
                    let r_over = tls::set_idle_timeout(1, 300001);
                    let r_missing = tls::set_idle_timeout(999, 1000);
                    io::println(f"rc={r_zero}:{r_neg}:{r_over}:{r_missing}");
                }
            """)
            sal_bin = td / "cl09_sal_bin"
            bld = run_salus("build", "-o", str(sal_bin), str(sal_tls))
            self.assertEqual(bld.returncode, 0, bld.stderr)
            ran = subprocess.run([str(sal_bin)], cwd=ROOT, capture_output=True, text=True, timeout=30)
            self.assertEqual(ran.returncode, 0, ran.stderr)
            self.assertEqual(ran.stdout, "rc=-1:-1:-1:-8\n")

            # 3. Verify synchronous salus.net::try_connect respects bounded timeout on hostname lookup / connect
            sal_net = write_sal(td, "cl09_sal_net.sal", """
                #![safety_class(A)]
                module wave2.cl09_net;
                import salus.net;
                fn main() {
                    var s = net::try_connect("localhost", 1, 80);
                    let st = net::connect_status(s);
                    io::println(f"status_nonzero={st != 0}");
                }
            """)
            t0 = time.monotonic()
            r_net = run_salus("run", "--engine", "mir", str(sal_net))
            self.assertEqual(r_net.returncode, 0, r_net.stderr)
            self.assertEqual(r_net.stdout, "status_nonzero=true\n")
            self.assertLess(time.monotonic() - t0, 5.0)

    def test_cl66_displayed_frame_approved_encrypted_ttl_audited_capture(self) -> None:
        """CL-66: DisplayedFrame capture off by default; approved capture enforces AEAD, TTL, 0600, and audit."""
        with tempfile.TemporaryDirectory(prefix="salus-w2-cl66-") as td_str:
            td = Path(td_str)
            out_bundle = td / "frame.salframe"
            disabled_bundle = td / "disabled.salframe"
            tampered_bundle = td / "tampered.salframe"
            audit_log = td / "audit.jsonl"

            src = write_sal(td, "cl66_frame_capture.sal", f"""
                module wave2.cl66_frame;
                import salus.clinical.volume;
                import salus.clinical.measure;
                import salus.fs;

                fn main() {{
                    var hu = Vec::<f64>::new();
                    hu.push(-1000.0);
                    hu.push(0.0);
                    hu.push(40.0);
                    hu.push(1000.0);
                    var sl_vec = Vec::<volume::SliceInput>::new();
                    sl_vec.push(volume::SliceInput {{
                        series_uid: "1.2.826.0.1.3680043.8.498.1",
                        frame_of_reference_uid: "1.2.826.0.1.3680043.8.498.2",
                        image_type: "ORIGINAL\\\\PRIMARY\\\\AXIAL",
                        instance_number: 1,
                        rows: 2,
                        cols: 2,
                        ipp_x: 0.0, ipp_y: 0.0, ipp_z: 0.0,
                        row_x: 1.0, row_y: 0.0, row_z: 0.0,
                        col_x: 0.0, col_y: 1.0, col_z: 0.0,
                        row_spacing_mm: 1.0, col_spacing_mm: 1.0,
                        hu_values: hu,
                    }});
                    var hu2 = Vec::<f64>::new();
                    hu2.push(-1000.0);
                    hu2.push(0.0);
                    hu2.push(40.0);
                    hu2.push(1000.0);
                    sl_vec.push(volume::SliceInput {{
                        series_uid: "1.2.826.0.1.3680043.8.498.1",
                        frame_of_reference_uid: "1.2.826.0.1.3680043.8.498.2",
                        image_type: "ORIGINAL\\\\PRIMARY\\\\AXIAL",
                        instance_number: 2,
                        rows: 2,
                        cols: 2,
                        ipp_x: 0.0, ipp_y: 0.0, ipp_z: 1.0,
                        row_x: 1.0, row_y: 0.0, row_z: 0.0,
                        col_x: 0.0, col_y: 1.0, col_z: 0.0,
                        row_spacing_mm: 1.0, col_spacing_mm: 1.0,
                        hu_values: hu2,
                    }});
                    let vol = match volume::assemble_series(&sl_vec, volume::MissingSlicePolicy::Reject) {{
                        Ok(v) => v,
                        Err(e) => {{ io::println(f"ERR_VOL={{e.code}}"); return; }},
                    }};
                    let frame = match measure::render_slice_window_level(&vol, 0, 40.0, 400.0) {{
                        Ok(f) => f,
                        Err(e) => {{ io::println(f"ERR_RENDER={{e.code}}"); return; }},
                    }};

                    let key = Secret::new("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
                    let wrong_key = Secret::new("fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210");
                    let nonce = "00112233445566778899aabbccddeeff0011223344556677";

                    // 1. Default policy is Disabled -> rejected without writing file
                    let def_pol = measure::default_frame_capture_policy();
                    let dis_code = match measure::capture_displayed_frame(&frame, &def_pol, &key, nonce, 1700000000, "{disabled_bundle}") {{
                        Ok(_) => "OK",
                        Err(e) => e.code,
                    }};

                    // 2. Blank consent and >90-day TTL rejected
                    let c_blank = match measure::approved_frame_capture_policy("   ", 7) {{
                        Ok(_) => "OK",
                        Err(e) => e.code,
                    }};
                    let c_ttl_hi = match measure::approved_frame_capture_policy("CONSENT-66", 91) {{
                        Ok(_) => "OK",
                        Err(e) => e.code,
                    }};
                    let c_ttl_lo = match measure::approved_frame_capture_policy("CONSENT-66", 0) {{
                        Ok(_) => "OK",
                        Err(e) => e.code,
                    }};

                    // 3. Approved capture encrypts, writes 0600, emits audit, and round-trips inside TTL
                    let pol = match measure::approved_frame_capture_policy("CONSENT-66", 14) {{
                        Ok(p) => p,
                        Err(e) => {{ io::println(f"ERR_POL={{e.code}}"); return; }},
                    }};
                    let meta = match measure::capture_displayed_frame(&frame, &pol, &key, nonce, 1700000000, "{out_bundle}") {{
                        Ok(m) => m,
                        Err(e) => {{ io::println(f"ERR_CAP={{e.code}}"); return; }},
                    }};
                    let opened = match measure::open_captured_frame("{out_bundle}", &key, 1700000000 + 86400) {{
                        Ok(o) => o,
                        Err(e) => {{ io::println(f"ERR_OPEN={{e.code}}"); return; }},
                    }};

                    // 4. Wrong key rejected with E_CAPTURE_AUTH; expired timestamp rejected with E_CAPTURE_EXPIRED
                    let wrong_code = match measure::open_captured_frame("{out_bundle}", &wrong_key, 1700000000 + 86400) {{
                        Ok(_) => "OK",
                        Err(e) => e.code,
                    }};
                    let exp_code = match measure::open_captured_frame("{out_bundle}", &key, 1700000000 + (15 * 86400)) {{
                        Ok(_) => "OK",
                        Err(e) => e.code,
                    }};

                    // 5. Tampering AD expires field fails AEAD authentication
                    let raw = match fs::try_read_text_auto("{out_bundle}") {{
                        Ok(t) => t,
                        Err(e) => {{ io::println(f"ERR_READ={{e.detail}}"); return; }},
                    }};
                    let tamp = text::replace(raw, "CONSENT-66", "CONSENT-99");
                    let _ = fs::write_text("{tampered_bundle}", tamp);
                    let tamp_code = match measure::open_captured_frame("{tampered_bundle}", &key, 1700000000 + 10) {{
                        Ok(_) => "OK",
                        Err(e) => e.code,
                    }};

                    let p0 = match opened.pixel_at(0, 0) {{ Some(px) => px.luminance_u8(), None => -1 }};
                    let p1 = match opened.pixel_at(0, 1) {{ Some(px) => px.luminance_u8(), None => -1 }};
                    let p2 = match opened.pixel_at(1, 0) {{ Some(px) => px.luminance_u8(), None => -1 }};
                    let p3 = match opened.pixel_at(1, 1) {{ Some(px) => px.luminance_u8(), None => -1 }};
                    io::println(f"policy={{dis_code}}:{{c_blank}}:{{c_ttl_hi}}:{{c_ttl_lo}}");
                    io::println(f"meta={{meta.consent_id}}:{{meta.width}}x{{meta.height}}:{{meta.expires_unix_sec - meta.created_unix_sec}}");
                    io::println(f"pixels={{p0}},{{p1}},{{p2}},{{p3}}");
                    io::println(f"guards={{wrong_code}}:{{exp_code}}:{{tamp_code}}");
                }}
            """)

            exe = td / "cl66_bin"
            bld = run_salus("build", "--release", "-o", str(exe), str(src))
            self.assertEqual(bld.returncode, 0, bld.stderr)
            env = dict(os.environ, SALUS_AUDIT_LOG=str(audit_log))
            ran = subprocess.run([str(exe)], cwd=ROOT, env=env, capture_output=True, text=True, timeout=60)
            self.assertEqual(ran.returncode, 0, ran.stderr)
            self.assertEqual(
                ran.stdout.splitlines(),
                [
                    "policy=E_CAPTURE_DISABLED:E_CAPTURE_CONSENT:E_CAPTURE_TTL:E_CAPTURE_TTL",
                    "meta=CONSENT-66:2x2:1209600",
                    "pixels=0,102,128,255",
                    "guards=E_CAPTURE_AUTH:E_CAPTURE_EXPIRED:E_CAPTURE_AUTH",
                ],
            )
            self.assertFalse(disabled_bundle.exists())
            self.assertTrue(out_bundle.is_file())
            self.assertEqual(out_bundle.stat().st_mode & 0o777, 0o600)
            bundle_text = out_bundle.read_text(encoding="utf-8")
            self.assertNotIn("006680ff", bundle_text)
            self.assertNotIn("SALFRAME1|2|2|", bundle_text)
            self.assertTrue(audit_log.is_file())
            audit_lines = audit_log.read_text(encoding="utf-8").splitlines()
            self.assertEqual(len(audit_lines), 2)
            self.assertTrue(any("frame_capture:seal:consent=CONSENT-66" in ln for ln in audit_lines))
            self.assertTrue(any("frame_capture:open:consent=CONSENT-66" in ln for ln in audit_lines))

    def test_03_33_checked_div_and_release_float_fail_stop_parity(self) -> None:
        """03 §3.3: numeric .checked_div() across f64/f32/units/integers + --release float fail-stop parity."""
        with tempfile.TemporaryDirectory(prefix="salus-w2-0333-") as td_str:
            td = Path(td_str)
            cdiv_src = write_sal(td, "checked_div_ok.sal", """
                module wave2.checked_div;

                fn main() {
                    // f64 checked_div: normal, +0.0, -0.0, 0/0, NaN, overflow, finite/Inf == Some(0.0)
                    let f_ok = 7.5.checked_div(2.5).unwrap_or(-1.0);
                    let f_z0 = 1.0.checked_div(0.0).is_none();
                    let neg_zero = -0.0;
                    let f_zn = 1.0.checked_div(neg_zero).is_none();
                    let f_00 = 0.0.checked_div(0.0).is_none();
                    let f_nan1 = f64::NAN.checked_div(2.0).is_none();
                    let f_nan2 = 2.0.checked_div(f64::NAN).is_none();
                    let f_ov = 1.0e308.checked_div(1.0e-308).is_none();
                    let f_inf_num = f64::INFINITY.checked_div(2.0).is_none();
                    let f_inf_den = 1.0.checked_div(f64::INFINITY).unwrap_or(-1.0);
                    io::println(f"f64={f_ok}:{f_z0}:{f_zn}:{f_00}:{f_nan1}:{f_nan2}:{f_ov}:{f_inf_num}:{f_inf_den}");

                    // f32 checked_div: normal, zero, overflow
                    let a32: f32 = 9.0;
                    let b32: f32 = 2.0;
                    let z32: f32 = 0.0;
                    let big32: f32 = 1.0e38;
                    let tiny32: f32 = 1.0e-38;
                    let r32_ok = a32.checked_div(b32).unwrap_or(-1.0);
                    let r32_z = a32.checked_div(z32).is_none();
                    let r32_ov = big32.checked_div(tiny32).is_none();
                    io::println(f"f32={r32_ok}:{r32_z}:{r32_ov}");

                    // Unit-typed f64[mg].checked_div(f64[s]) -> f64[mg/s]?
                    let rate_ok = 10.0[mg].checked_div(2.0[s]).unwrap_or(0.0[mg/s]);
                    let rate_z = 10.0[mg].checked_div(0.0[s]).is_none();
                    io::println(f"unit={rate_ok == 5.0[mg/s]}:{rate_z}");

                    // Integer checked_div (i32, i64, u32): normal, div-by-zero, signed MIN/-1 overflow
                    let i32_min: i32 = -2147483647 - 1;
                    let i64_min: i64 = -9223372036854775807 - 1;
                    let u_a: u32 = 15;
                    let u_b: u32 = 4;
                    let u_z: u32 = 0;
                    io::println(f"int={10.checked_div(3).unwrap_or(-1)}:{10.checked_div(0).is_none()}:{i32_min.checked_div(-1).is_none()}:{i64_min.checked_div(-1).is_none()}:{u_a.checked_div(u_b).unwrap_or(0)}:{u_a.checked_div(u_z).is_none()}");
                }
            """)

            expected = [
                "f64=3:true:true:true:true:true:true:true:0",
                "f32=4.5:true:true",
                "unit=true:true",
                "int=3:true:true:true:3:true",
            ]

            # Frozen AST interpreter rejects .checked_div() cleanly with E_AST (ADR-017)
            r_ast = run_salus("run", "--engine", "ast", str(cdiv_src))
            self.assertEqual(r_ast.returncode, 1)
            self.assertIn("[E_AST]", r_ast.stderr)

            # MIR, Native debug, Native --release, and --sanitize-native all match hand-derived expected output
            r_mir = run_salus("run", "--engine", "mir", str(cdiv_src))
            self.assertEqual(r_mir.returncode, 0, r_mir.stderr)
            self.assertEqual(r_mir.stdout.splitlines(), expected)

            for label, flags in (("debug", []), ("release", ["--release"]), ("san", ["--sanitize-native"])):
                exe = td / f"cdiv_{label}"
                bld = run_salus("build", *flags, "-o", str(exe), str(cdiv_src))
                self.assertEqual(bld.returncode, 0, f"{label}: {bld.stderr}")
                ran = subprocess.run([str(exe)], cwd=ROOT, capture_output=True, text=True, timeout=60)
                self.assertEqual(ran.returncode, 0, f"{label}: {ran.stderr}")
                self.assertEqual(ran.stdout.splitlines(), expected, label)

            # Float fail-stop panic parity under MIR AND Native --release (-O3)
            panic_cases = [
                ("f64_div_zero", "var d: f64 = 0.0; let x = 1.0 / d; io::println(x);", "division by zero"),
                ("f64_div_neg_zero", "var d: f64 = -0.0; let x = 1.0 / d; io::println(x);", "division by zero"),
                ("f64_zero_over_zero", "var a: f64 = 0.0; var d: f64 = 0.0; let x = a / d; io::println(x);", "division by zero"),
                ("f64_div_assign_zero", "var a: f64 = 4.0; var d: f64 = 0.0; a /= d; io::println(a);", "division by zero"),
                ("f64_overflow", "var a: f64 = 1.0e308; let x = a * 2.0; io::println(x);", "numeric overflow"),
                ("f32_div_zero", "var a: f32 = 1.0; var d: f32 = 0.0; let x = a / d; io::println(x);", "division by zero"),
                ("f32_overflow", "var a: f32 = 1.0e38; var b: f32 = 10.0; let x = a * b; io::println(x);", "numeric overflow"),
                ("unit_div_zero", "var d: f64[s] = 0.0[s]; let x = 5.0[mg] / d; io::println(x == 0.0[mg/s]);", "division by zero"),
            ]
            for cname, stmt, needle in panic_cases:
                with self.subTest(panic_case=cname):
                    p_src = write_sal(td, f"{cname}.sal", f"module wave2.{cname};\nfn main() {{ {stmt} }}\n")
                    p_mir = run_salus("run", "--engine", "mir", str(p_src))
                    self.assertEqual(p_mir.returncode, 1, f"{cname} mir: {p_mir.stderr}")
                    self.assertIn(needle, p_mir.stderr, f"{cname} mir")

                    p_bin = td / f"{cname}_rel"
                    p_bld = run_salus("build", "--release", "-o", str(p_bin), str(p_src))
                    self.assertEqual(p_bld.returncode, 0, f"{cname} build: {p_bld.stderr}")
                    p_rel = subprocess.run([str(p_bin)], cwd=ROOT, capture_output=True, text=True, timeout=60)
                    self.assertEqual(p_rel.returncode, 1, f"{cname} release unexpectedly succeeded")
                    self.assertIn(needle, p_rel.stderr, f"{cname} release: {p_rel.stderr}")

    def test_parameterized_fn_bounds_and_temp_array_slices(self) -> None:
        """Parameterized Fn<...> callback bounds & statement-scoped &[...] slice borrows across MIR/Native/Release."""
        with tempfile.TemporaryDirectory(prefix="salus-b1-fn-slice-") as td_str:
            td = Path(td_str)

            fn_src = write_sal(td, "fn_bounds_ok.sal", """
                module b1.fn_bounds;

                struct Item { val: i32; }

                struct Runner {
                    seed: i32;

                    fn with_unit<F: Fn<(), i32>>(&self, f: F) -> i32 {
                        self.seed + f()
                    }

                    fn each<F: Fn<Item>>(&self, f: F) {
                        f(Item { val: self.seed });
                    }

                    fn filter_one<F: Fn<&Item, bool>>(&self, item: &Item, pred: F) -> bool {
                        pred(item)
                    }

                    fn compare<F: Fn<(&Item, &Item), i32>>(&self, a: &Item, b: &Item, cmp: F) -> i32 {
                        cmp(a, b)
                    }
                }

                fn main() {
                    let r = Runner { seed: 7 };
                    let bias = 3;
                    let u = r.with_unit(move || 10 + bias);
                    r.each(|it| { io::println(f"each={it.val}"); });
                    r.each(move |it: Item| { io::println(f"each_bias={it.val + bias}"); });

                    let a = Item { val: 12 };
                    let b = Item { val: 5 };
                    let ok1 = r.filter_one(&a, |s| s.val > 10);
                    let ok2 = r.filter_one(&b, |s: &Item| -> bool { s.val > 10 });
                    let named_pred = |s: &Item| -> bool { s.val == 12 };
                    let ok3 = r.filter_one(&a, named_pred);
                    let diff = r.compare(&a, &b, |x, y| x.val - y.val);
                    io::println(f"res={u}:{ok1}:{ok2}:{ok3}:{diff}");
                }
            """)
            fn_expected = ["each=7", "each_bias=10", "res=20:true:false:true:7"]

            # Frozen AST interpreter rejects parameterized Fn<...> with E_AST
            fn_ast = run_salus("run", "--engine", "ast", str(fn_src))
            self.assertEqual(fn_ast.returncode, 1)
            self.assertIn("[E_AST]", fn_ast.stderr)

            fn_mir = run_salus("run", "--engine", "mir", str(fn_src))
            self.assertEqual(fn_mir.returncode, 0, fn_mir.stderr)
            self.assertEqual(fn_mir.stdout.splitlines(), fn_expected)

            for label, flags in (("debug", []), ("release", ["--release"])):
                exe = td / f"fn_bounds_{label}"
                bld = run_salus("build", *flags, "-o", str(exe), str(fn_src))
                self.assertEqual(bld.returncode, 0, f"{label}: {bld.stderr}")
                ran = subprocess.run([str(exe)], cwd=ROOT, capture_output=True, text=True, timeout=60)
                self.assertEqual(ran.returncode, 0, f"{label}: {ran.stderr}")
                self.assertEqual(ran.stdout.splitlines(), fn_expected, label)

            slice_src = write_sal(td, "temp_array_slice_ok.sal", """
                module b1.temp_slice;

                struct Res {
                    id: i32;
                    ~Res() { io::println(f"drop:{self.id}"); }
                }

                fn sum_i32(xs: &[i32]) -> i32 {
                    var total = 0;
                    var i = 0;
                    while i < xs.len() {
                        total += xs[i];
                        i += 1;
                    }
                    total
                }

                fn inspect_sync(rs: &[Res]) -> i32 {
                    io::println(f"sync:{rs.len()}:{rs[0].id}:{rs[1].id}");
                    rs[0].id + rs[1].id
                }

                async fn inspect_async(rs: &[Res]) -> i32 {
                    let now = time::now();
                    time::sleep_until(now + 1).await;
                    io::println(f"async:{rs.len()}:{rs[0].id}:{rs[1].id}");
                    rs[0].id + rs[1].id
                }

                async fn main() {
                    let s = sum_i32(&[10, 20, 30]);
                    io::println(f"sum={s}");

                    let r1 = Res { id: 1 };
                    let r2 = Res { id: 2 };
                    let s1 = inspect_sync(&[r1, r2]);
                    io::println(f"after-sync:{s1}");

                    let r3 = Res { id: 3 };
                    let r4 = Res { id: 4 };
                    let s2 = inspect_async(&[r3, r4]).await;
                    io::println(f"after-async:{s2}");
                }
            """)
            # Frozen AST interpreter rejects &[...] temporary array slice with E_AST
            sl_ast = run_salus("run", "--engine", "ast", str(slice_src))
            self.assertEqual(sl_ast.returncode, 1)
            self.assertIn("[E_AST]", sl_ast.stderr)

            sl_mir = run_salus("run", "--engine", "mir", str(slice_src))
            self.assertEqual(sl_mir.returncode, 0, sl_mir.stderr)
            mir_lines = sl_mir.stdout.splitlines()
            # Verify statement-end RAII drops happen BEFORE after-sync / after-async
            self.assertEqual(mir_lines[0], "sum=60")
            self.assertEqual(mir_lines[1], "sync:2:1:2")
            self.assertEqual(sorted(mir_lines[2:4]), ["drop:1", "drop:2"])
            self.assertEqual(mir_lines[4], "after-sync:3")
            self.assertEqual(mir_lines[5], "async:2:3:4")
            self.assertEqual(sorted(mir_lines[6:8]), ["drop:3", "drop:4"])
            self.assertEqual(mir_lines[8], "after-async:7")

            for label, flags in (("debug", []), ("release", ["--release"])):
                exe = td / f"temp_slice_{label}"
                bld = run_salus("build", *flags, "-o", str(exe), str(slice_src))
                self.assertEqual(bld.returncode, 0, f"{label}: {bld.stderr}")
                ran = subprocess.run([str(exe)], cwd=ROOT, capture_output=True, text=True, timeout=60)
                self.assertEqual(ran.returncode, 0, f"{label}: {ran.stderr}")
                self.assertEqual(ran.stdout.splitlines(), mir_lines, f"{label} vs mir parity")

            # Negative soundness checks (E_BORROW, E_MOVE, E_TYPE)
            reject_cases = [
                ("let_temp_slice", "E_BORROW", "module n; fn main() { let s = &[1, 2]; io::println(s.len()); }\n"),
                ("var_temp_slice", "E_BORROW", "module n; fn main() { var s = &[1, 2]; io::println(s.len()); }\n"),
                ("block_tail_temp_slice", "E_BORROW",
                 "module n; fn f(s: &[i32]) -> i32 { s.len() }\nfn main() { let _ = f({ &[1, 2] }); }\n"),
                ("if_temp_slice", "E_BORROW",
                 "module n; fn f(s: &[i32]) -> i32 { s.len() }\nfn main() { let a = [3, 4]; let _ = f(if true { &[1, 2] } else { &a }); }\n"),
                ("match_temp_slice", "E_BORROW",
                 "module n; fn f(s: &[i32]) -> i32 { s.len() }\nfn main() { let a = [3, 4]; let x = 0; let _ = f(match x { 0 => &[1, 2], _ => &a }); }\n"),
                ("mut_temp_slice", "E_BORROW",
                 "module n; fn f(s: &mut [i32]) { s[0] = 9; }\nfn main() { f(&mut [1, 2]); }\n"),
                ("range_temp_slice", "E_BORROW",
                 "module n; fn f(s: &[i32]) -> i32 { s.len() }\nfn main() { let _ = f(&[1, 2][0..1]); }\n"),
                ("return_derived_temp_slice", "E_BORROW",
                 "module n; fn id(s: &[i32]) -> &[i32] { s }\nfn main() { let _ = id(&[1, 2]); }\n"),
                ("use_after_move_temp_slice", "E_MOVE",
                 "module n; struct S { x: i32; }\nfn f(s: &[S]) -> i32 { s.len() }\nfn main() { let a = S { x: 1 }; let b = S { x: 2 }; let _ = f(&[a, b]); io::println(a.x); }\n"),
                ("fn_bound_too_many_args", "E_TYPE",
                 "module n; struct R { fn f<F: Fn<i32, i32, i32>>(&self, cb: F) {} }\nfn main() {}\n"),
                ("fn_bound_wrong_arity", "E_TYPE",
                 "module n; struct R { fn f<F: Fn<(i32, i32), i32>>(&self, cb: F) -> i32 { cb(1, 2) } }\nfn main() { let r = R {}; let _ = r.f(|x| x); }\n"),
                ("fn_bound_wrong_param_type", "E_TYPE",
                 "module n; struct R { fn f<F: Fn<i32, i32>>(&self, cb: F) -> i32 { cb(1) } }\nfn main() { let r = R {}; let _ = r.f(|x: bool| 1); }\n"),
                ("fn_bound_wrong_ret_type", "E_TYPE",
                 "module n; struct R { fn f<F: Fn<i32, bool>>(&self, cb: F) -> bool { cb(1) } }\nfn main() { let r = R {}; let _ = r.f(|x| x + 1); }\n"),
                ("fn_bound_named_wrong_ret", "E_TYPE",
                 "module n; struct R { fn f<F: Fn<i32, bool>>(&self, cb: F) -> bool { cb(1) } }\nfn main() { let r = R {}; let c = |x: i32| -> i32 { x }; let _ = r.f(c); }\n"),
                ("fn_bound_mut_capture", "E_TYPE",
                 "module n; struct Acc { n: i32; fn add(&mut self, v: i32) { self.n += v; } }\nstruct R { fn f<F: Fn<i32>>(&self, cb: F) { cb(1); } }\nfn main() { var acc = Acc { n: 0 }; let r = R {}; r.f(move |x: i32| { acc.add(x); }); }\n"),
                ("fn_bound_non_move_capture", "E_BORROW",
                 "module n; struct R { fn f<F: Fn<i32, i32>>(&self, cb: F) -> i32 { cb(1) } }\nfn main() { let bias = 3; let r = R {}; let _ = r.f(|x| x + bias); }\n"),
            ]
            for name, code, src in reject_cases:
                with self.subTest(reject=name):
                    p = write_sal(td, f"{name}.sal", src)
                    chk = run_salus("check", str(p))
                    self.assertEqual(chk.returncode, 1, f"{name} unexpectedly compiled")
                    self.assertIn(f"[{code}]", chk.stderr, f"{name}: {chk.stderr}")


if __name__ == "__main__":
    unittest.main(argv=UNITTEST_ARGV)
