#!/usr/bin/env python3
"""CL-67 verification: release operational/diagnostic output channels stay within
declared allowlist paths, contain zero synthetic PHI canaries, rogue unlisted
channels are flagged by the allowlist verifier, and Phi/PatientId passed to
general operational logs/metrics is statically rejected with [E_PHI].
"""
from __future__ import annotations

import socket
import subprocess
import sys
import tempfile
import threading
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BINARY = (
    Path(sys.argv[1]).resolve()
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-")
    else ROOT / "compiler/prototype/build/salus"
)

CANARIES = ("SYN-PHI-MRN-7741", "HONG^GILDONG^CL67")


def snapshot_files(root: Path) -> set[Path]:
    return {p.resolve() for p in root.rglob("*") if p.is_file()}


def verify_allowlist(
    before: set[Path],
    after: set[Path],
    allowed_paths: set[Path],
    observed_sockets: set[int],
    allowed_sockets: set[int],
) -> tuple[list[Path], list[int]]:
    created = after - before
    unexpected_files = sorted(p for p in created if p not in allowed_paths)
    unexpected_sockets = sorted(p for p in observed_sockets if p not in allowed_sockets)
    return unexpected_files, unexpected_sockets


class ReleaseOutputChannelTests(unittest.TestCase):
    def test_release_binary_writes_only_allowlisted_channels_with_zero_phi_canaries(self) -> None:
        release_program = r"""module cl67.release_ops;
import salus.env;
import salus.fs;
import salus.log as slog;

fn main() {
    let ops_log = env::arg(0);
    let metrics_out = env::arg(1);
    let biz_port = text::parse_i32(env::arg(2));

    // Synthetic PHI stays strictly inside Phi<str> and PatientId; never written to ops sinks.
    let pat_name: Phi<str> = Phi::new("HONG^GILDONG^CL67");
    let pid: PatientId = PatientId::new("SYN-PHI-MRN-7741");
    let expected: PatientId = PatientId::new("SYN-PHI-MRN-7741");
    let matched: bool = pid.matches(&expected);
    let _kept_name = &pat_name;

    let lh = slog::open(ops_log);
    assert(lh >= 1);
    let msg = if matched { "event=study_matched status=ok" } else { "event=mismatch" };
    let wrc = slog::write(lh, slog::level_info(), "gateway", msg);
    assert(wrc == 0);
    let irc = slog::counter_inc("gateway_studies_total", 1);
    assert(irc == 0);
    let cnt = slog::try_counter_get("gateway_studies_total").unwrap_or(0);
    let crc = slog::close(lh);
    assert(crc == 0);
    let _w = fs::write_text(metrics_out, f"gateway_studies_total {cnt}\n");
    log::info("release_ops_ok");

    // Declared business-data socket connection (loopback)
    let conn = tcp::connect_addr("127.0.0.1", biz_port, 3000);
    let payload = bytes::from_text("PING_BIZ\n", 32);
    let _written = tcp::write(conn, payload, 3000);
    tcp::close_stream(conn);
}
"""
        with tempfile.TemporaryDirectory(prefix="salus-cl67-rel-") as td:
            root = Path(td)
            allowed_dir = root / "allowed"
            allowed_dir.mkdir()
            ops_log = (allowed_dir / "ops.jsonl").resolve()
            metrics_out = (allowed_dir / "metrics.prom").resolve()

            src = root / "release_ops.sal"
            bin_path = root / "release_ops"
            src.write_text(release_program, encoding="utf-8")
            build = subprocess.run(
                [str(BINARY), "build", "--release", "-o", str(bin_path), str(src)],
                capture_output=True, text=True, timeout=90,
            )
            self.assertEqual(build.returncode, 0, build.stderr)

            biz_sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            biz_sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            biz_sock.bind(("127.0.0.1", 0))
            biz_sock.listen(4)
            biz_port = biz_sock.getsockname()[1]
            observed_ports: set[int] = set()
            received_payloads: list[bytes] = []

            def accept_biz() -> None:
                biz_sock.settimeout(10.0)
                try:
                    conn, _ = biz_sock.accept()
                    with conn:
                        observed_ports.add(biz_port)
                        received_payloads.append(conn.recv(1024))
                except OSError:
                    pass

            before = snapshot_files(root)
            t = threading.Thread(target=accept_biz, daemon=True)
            t.start()
            try:
                run = subprocess.run(
                    [str(bin_path), str(ops_log), str(metrics_out), str(biz_port)],
                    capture_output=True, text=True, timeout=30,
                )
            finally:
                t.join(timeout=5)
                biz_sock.close()
            self.assertEqual(run.returncode, 0, run.stderr)
            after = snapshot_files(root)

            bad_files, bad_socks = verify_allowlist(
                before, after, {ops_log, metrics_out}, observed_ports, {biz_port}
            )
            self.assertEqual(bad_files, [], f"unexpected files written: {bad_files}")
            self.assertEqual(bad_socks, [], f"unexpected sockets contacted: {bad_socks}")
            self.assertEqual(received_payloads, [b"PING_BIZ\n"])

            all_outputs = [
                run.stdout,
                run.stderr,
                ops_log.read_text(encoding="utf-8"),
                metrics_out.read_text(encoding="utf-8"),
                b"".join(received_payloads).decode("utf-8", "replace"),
            ]
            for text in all_outputs:
                for canary in CANARIES:
                    self.assertNotIn(canary, text)
            self.assertIn("gateway_studies_total 1", metrics_out.read_text(encoding="utf-8"))

    def test_rogue_unlisted_file_and_socket_are_flagged_by_harness(self) -> None:
        rogue_program = r"""module cl67.rogue;
import salus.env;
import salus.fs;

fn main() {
    let allowed_log = env::arg(0);
    let rogue_file = env::arg(1);
    let rogue_port = text::parse_i32(env::arg(2));
    let _w1 = fs::write_text(allowed_log, "ok\n");
    let _w2 = fs::write_text(rogue_file, "undeclared-side-channel\n");
    let conn = tcp::connect_addr("127.0.0.1", rogue_port, 3000);
    let msg = bytes::from_text("ROGUE\n", 32);
    let _w = tcp::write(conn, msg, 3000);
    tcp::close_stream(conn);
}
"""
        with tempfile.TemporaryDirectory(prefix="salus-cl67-rogue-") as td:
            root = Path(td)
            allowed_log = (root / "allowed.log").resolve()
            rogue_file = (root / "undeclared.dump").resolve()

            src = root / "rogue.sal"
            bin_path = root / "rogue"
            src.write_text(rogue_program, encoding="utf-8")
            build = subprocess.run(
                [str(BINARY), "build", "--release", "-o", str(bin_path), str(src)],
                capture_output=True, text=True, timeout=90,
            )
            self.assertEqual(build.returncode, 0, build.stderr)

            rogue_sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            rogue_sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            rogue_sock.bind(("127.0.0.1", 0))
            rogue_sock.listen(4)
            rogue_port = rogue_sock.getsockname()[1]
            observed_ports: set[int] = set()

            def accept_rogue() -> None:
                rogue_sock.settimeout(10.0)
                try:
                    conn, _ = rogue_sock.accept()
                    with conn:
                        observed_ports.add(rogue_port)
                        conn.recv(1024)
                except OSError:
                    pass

            before = snapshot_files(root)
            t = threading.Thread(target=accept_rogue, daemon=True)
            t.start()
            try:
                run = subprocess.run(
                    [str(bin_path), str(allowed_log), str(rogue_file), str(rogue_port)],
                    capture_output=True, text=True, timeout=30,
                )
            finally:
                t.join(timeout=5)
                rogue_sock.close()
            self.assertEqual(run.returncode, 0, run.stderr)
            after = snapshot_files(root)

            bad_files, bad_socks = verify_allowlist(
                before, after, {allowed_log}, observed_ports, set()
            )
            self.assertEqual(bad_files, [rogue_file])
            self.assertEqual(bad_socks, [rogue_port])

    def test_phi_and_patient_id_rejected_in_general_ops_logs_and_metrics(self) -> None:
        cases = (
            (
                "log_phi_str",
                'module cl67.bad1;\nfn main() {\n    let p: Phi<str> = Phi::new("SYN-PHI-MRN-7741");\n    log::info(f"pat={p}");\n}\n',
            ),
            (
                "log_patient_id",
                'module cl67.bad2;\nfn main() {\n    let pid: PatientId = PatientId::new("SYN-PHI-MRN-7741");\n    log::info(f"pid={pid}");\n}\n',
            ),
            (
                "metric_label_phi",
                'module cl67.bad3;\nimport salus.log as slog;\nfn main() {\n    let p: Phi<str> = Phi::new("SYN-PHI-MRN-7741");\n    let _ = slog::counter_inc(f"m_{p}", 1);\n}\n',
            ),
        )
        with tempfile.TemporaryDirectory(prefix="salus-cl67-phi-") as td:
            for name, src_text in cases:
                with self.subTest(case=name):
                    src = Path(td) / f"{name}.sal"
                    src.write_text(src_text, encoding="utf-8")
                    chk = subprocess.run(
                        [str(BINARY), "check", str(src)],
                        capture_output=True, text=True, timeout=30,
                    )
                    self.assertEqual(chk.returncode, 1, chk.stdout + chk.stderr)
                    self.assertIn("[E_PHI]", chk.stderr)
                    for canary in CANARIES:
                        self.assertNotIn(canary, chk.stdout + chk.stderr)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
