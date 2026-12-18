"""End-to-end build, execute, and result verification for every runnable Salus example."""

from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
import fcntl
import json
import os
import pty
import re
import runpy
import select
import signal
import struct
import subprocess
import sys
import tempfile
import termios
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
EXAMPLES_MOD = runpy.run_path(str(Path(__file__).resolve().with_name("test_examples.py")))
INVENTORY = EXAMPLES_MOD["INVENTORY"]
RUNS = EXAMPLES_MOD["RUNS"]
NETWORK_SOURCES = EXAMPLES_MOD["NETWORK_SOURCES"]
expand = EXAMPLES_MOD["expand"]
caller_tool = EXAMPLES_MOD["caller_tool"]

BINARY = Path(os.environ.get("SALUS_BIN") or ROOT / "compiler/prototype/build/salus").resolve()

NETWORK_E2E_TARGETS = (
    "examples/mllp_bridge/server.sal",
    "examples/mllp_bridge/client.sal",
    "examples/report_vault/publish_cli.sal",
    "examples/report_vault/verify_cli.sal",
    "examples/med_ops_tui/tui_app.sal",
    "examples/icu_dashboard_tui/tui_app.sal",
    "examples/viewer_state_tui/tui_app.sal",
    "examples/dicom/ct_fixture.sal",
    "examples/dicom/qr_fixture.sal",
    "examples/dicom/echo_scp.sal",
    "examples/dicom/echo_scu.sal",
    "examples/dicom/store_scp.sal",
    "examples/dicom/store_scu.sal",
    "examples/dicom/qr_scp.sal",
    "examples/dicom/find_scu.sal",
    "examples/dicom/move_scu.sal",
    "examples/dicom/get_scu.sal",
)

READY_PORT_RE = re.compile(r"^ready (\d+)$")
MLLP_VALID_ORM = "MSH|^~\\&|HIS|HOSP|RIS|RAD|20261210|ORM^O01|MSG1001"
SYNTHETIC_CT_UID = "2.25.251823734814795433188356063467571808540"


class ExamplesEndToEnd(unittest.TestCase):
    maxDiff = None

    @classmethod
    def setUpClass(cls):
        cls.scratch = tempfile.TemporaryDirectory(prefix="salus-examples-e2e-")
        cls.dir = Path(cls.scratch.name)
        cls.env = dict(os.environ, XDG_STATE_HOME=str(cls.dir / "state"))
        if cls.env.get("SALUS_CLANGXX"):
            cls.env["SALUS_CLANGXX"] = caller_tool(cls.env["SALUS_CLANGXX"])

        cls.release_runs = [
            case for case in RUNS if case.target.startswith("examples/") and "native" in case.engines
        ]
        specs: list[tuple[str, tuple[str, ...], bool]] = []
        seen: set[tuple[str, tuple[str, ...], bool]] = set()
        for case in cls.release_runs:
            spec = (case.target, case.flags, True)
            if spec not in seen:
                seen.add(spec)
                specs.append(spec)
        for target in NETWORK_E2E_TARGETS:
            for release in (False, True):
                spec = (target, (), release)
                if spec not in seen:
                    seen.add(spec)
                    specs.append(spec)

        cls.builds: dict[tuple[str, tuple[str, ...], bool], Path] = {}
        workers = min(8, os.cpu_count() or 4)
        with ThreadPoolExecutor(max_workers=workers) as pool:
            futures = {
                pool.submit(cls._build_one, idx, target, flags, release): (target, flags, release)
                for idx, (target, flags, release) in enumerate(specs)
            }
            for fut, spec in futures.items():
                cls.builds[spec] = fut.result()

    @classmethod
    def tearDownClass(cls):
        cls.scratch.cleanup()

    @classmethod
    def _build_one(cls, idx: int, target: str, flags: tuple[str, ...], release: bool) -> Path:
        mode = "release" if release else "debug"
        exe = cls.dir / f"bin-{idx}-{mode}"
        argv = [str(BINARY), "build"]
        if release:
            argv.append("--release")
        argv.extend([*flags, "-o", str(exe), target])
        proc = subprocess.run(argv, cwd=ROOT, stdin=subprocess.DEVNULL, capture_output=True, text=True,
                              env=cls.env, timeout=120)
        if proc.returncode != 0 or proc.stdout != "" or proc.stderr != "" or not exe.is_file():
            raise AssertionError(
                f"build failed for {target} ({mode}, flags={flags}): rc={proc.returncode}\n"
                f"stdout={proc.stdout!r}\nstderr={proc.stderr!r}"
            )
        return exe

    def _exe(self, target: str, *, flags: tuple[str, ...] = (), release: bool = True) -> Path:
        return self.builds[(target, flags, release)]

    def _run_exe(self, exe: Path, *, args: tuple[str, ...] = (), stdin: bytes = b"",
                 merge: bool = False, timeout: int = 60) -> tuple[int, str, str]:
        proc = subprocess.run(
            [str(exe), *args], cwd=ROOT, input=stdin, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT if merge else subprocess.PIPE, env=self.env, timeout=timeout,
        )
        return proc.returncode, proc.stdout.decode("utf-8"), (proc.stderr or b"").decode("utf-8")

    def _start_ready_server(self, exe: Path, stdin_text: str = "", timeout: float = 15.0) -> tuple[subprocess.Popen[bytes], int]:
        proc = subprocess.Popen(
            [str(exe)], cwd=ROOT, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            bufsize=0, env=self.env,
        )
        try:
            assert proc.stdin is not None and proc.stdout is not None
            if stdin_text:
                proc.stdin.write(stdin_text.encode("utf-8"))
                proc.stdin.flush()
            proc.stdin.close()
            proc.stdin = None

            fd = proc.stdout.fileno()
            deadline = time.monotonic() + timeout
            line = bytearray()
            while True:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError(f"timed out waiting for ready port from {exe.name}: got {bytes(line)!r}")
                ready, _, _ = select.select([fd], [], [], remaining)
                if not ready:
                    raise TimeoutError(f"timed out waiting for ready port from {exe.name}: got {bytes(line)!r}")
                chunk = os.read(fd, 1)
                if not chunk:
                    out_rest = bytes(line).decode("utf-8", errors="replace")
                    err_rest = proc.stderr.read().decode("utf-8", errors="replace") if proc.stderr else ""
                    raise AssertionError(f"{exe.name} exited before ready line: stdout={out_rest!r} stderr={err_rest!r}")
                if chunk == b"\n":
                    break
                line.extend(chunk)
            text_line = line.decode("utf-8").rstrip("\r")
            match = READY_PORT_RE.match(text_line)
            if not match:
                raise AssertionError(f"unexpected ready line from {exe.name}: {text_line!r}")
            return proc, int(match.group(1))
        except Exception:
            self._abort_proc(proc)
            raise

    @staticmethod
    def _abort_proc(proc: subprocess.Popen[bytes]) -> None:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=3)
        for pipe in (proc.stdin, proc.stdout, proc.stderr):
            if pipe is not None:
                pipe.close()

    def _finish_server(self, proc: subprocess.Popen[bytes], timeout: float = 15.0) -> tuple[int, str, str]:
        try:
            out_b, err_b = proc.communicate(timeout=timeout)
            return proc.returncode, out_b.decode("utf-8"), err_b.decode("utf-8")
        except Exception:
            self._abort_proc(proc)
            raise

    def _drain_until(self, fd: int, buf: bytearray, marker: bytes, start: int, timeout: float = 5.0) -> None:
        deadline = time.monotonic() + timeout
        while marker not in buf[start:]:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise AssertionError(f"timed out waiting for PTY marker {marker!r}; tail={bytes(buf[start:])!r}")
            ready, _, _ = select.select([fd], [], [], remaining)
            if not ready:
                raise AssertionError(f"PTY idle waiting for {marker!r}; tail={bytes(buf[start:])!r}")
            try:
                chunk = os.read(fd, 4096)
            except OSError:
                break
            if not chunk:
                break
            buf.extend(chunk)
        if marker not in buf[start:]:
            raise AssertionError(f"PTY closed before marker {marker!r}; tail={bytes(buf[start:])!r}")

    def _run_pty_tui(self, exe: Path, initial_markers: tuple[bytes, ...],
                     steps: tuple[tuple[bytes | tuple[int, int], tuple[bytes, ...]], ...],
                     *, quit_bytes: bytes = b"q") -> bytes:
        master_fd, slave_fd = pty.openpty()
        proc: subprocess.Popen[bytes] | None = None
        transcript = bytearray()
        try:
            fcntl.ioctl(slave_fd, termios.TIOCSWINSZ, struct.pack("HHHH", 30, 100, 0, 0))
            proc = subprocess.Popen(
                [str(exe)], cwd=ROOT, stdin=slave_fd, stdout=slave_fd, stderr=slave_fd,
                close_fds=True, env=self.env,
            )
            os.close(slave_fd)
            slave_fd = -1

            self._drain_until(master_fd, transcript, b"\x1b[?1049h", 0)
            for marker in initial_markers:
                self._drain_until(master_fd, transcript, marker, 0)

            for action, markers in steps:
                mark = len(transcript)
                if isinstance(action, tuple):
                    rows, cols = action
                    fcntl.ioctl(master_fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
                    os.kill(proc.pid, signal.SIGWINCH)
                else:
                    os.write(master_fd, action)
                for marker in markers:
                    self._drain_until(master_fd, transcript, marker, mark)

            q_mark = len(transcript)
            os.write(master_fd, quit_bytes)
            self._drain_until(master_fd, transcript, b"\x1b[?1049l", q_mark, timeout=10.0)
            deadline = time.monotonic() + 2.0
            while time.monotonic() < deadline:
                ready, _, _ = select.select([master_fd], [], [], 0.05)
                if not ready:
                    if proc.poll() is not None:
                        break
                    continue
                try:
                    chunk = os.read(master_fd, 4096)
                except OSError:
                    break
                if not chunk:
                    break
                transcript.extend(chunk)
            rc = proc.wait(timeout=5)
            self.assertEqual(rc, 0, f"PTY exit rc={rc}, tail={bytes(transcript[-300:])!r}")
            return bytes(transcript)
        finally:
            if slave_fd >= 0:
                os.close(slave_fd)
            os.close(master_fd)
            if proc is not None and proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait(timeout=3)

    def test_all_runnable_examples_are_covered(self):
        run_inventory = {f"examples/{rel}" for rel, role in INVENTORY.items() if role == "run"}
        net_inventory = {f"examples/{rel}" for rel, role in INVENTORY.items() if role == "network"}
        covered_runs = {case.target for case in self.release_runs if case.target.endswith(".sal")}
        covered_net = set(NETWORK_E2E_TARGETS)
        self.assertEqual(covered_runs, run_inventory)
        self.assertEqual(covered_net, net_inventory)
        self.assertEqual(covered_net, set(NETWORK_SOURCES))
        self.assertEqual(covered_runs & covered_net, set())
        self.assertEqual(len(covered_runs | covered_net), 73)

    def test_release_build_and_execute_all_run_examples(self):
        for case in self.release_runs:
            with self.subTest(case.id, target=case.target, flags=case.flags):
                exe = self._exe(case.target, flags=case.flags, release=True)
                rc, out_tpl, err_tpl = case.expect
                want = (rc, expand(out_tpl), expand(err_tpl))
                got = self._run_exe(exe, args=case.native_args, stdin=case.stdin)
                self.assertEqual(got, want)
                if case.merged is not None:
                    merged_got = self._run_exe(exe, args=case.native_args, stdin=case.stdin, merge=True)
                    self.assertEqual(merged_got, (want[0], expand(case.merged), ""))

        repl = subprocess.run(
            [str(BINARY), "repl", "--engine", "native", "examples/clinical_math_lib/demo.sal"],
            cwd=ROOT,
            input=b"dosing::vancomycin_loading(70.0[kg])\nevaluate_patient_tier(50.0, 172.0[cm], 70.0[kg], 0.9, 0)\n:quit\n",
            capture_output=True, env=self.env, timeout=30,
        )
        self.assertEqual((repl.returncode, repl.stdout.decode("utf-8"), repl.stderr.decode("utf-8")), (0, "1750 mg\n0\n", ""))

    def test_freestanding_no_salus_runtime_build_and_execute(self):
        emit = subprocess.run(
            [str(BINARY), "emit-llvm", "--no-salus-runtime", "examples/embedded_pid/standalone_cutoff.sal"],
            cwd=ROOT, stdin=subprocess.DEVNULL, capture_output=True, text=True, env=self.env, timeout=30,
        )
        self.assertEqual((emit.returncode, emit.stderr), (0, ""))
        self.assertTrue(emit.stdout.strip())
        self.assertNotIn("salus_native_main", emit.stdout)
        self.assertNotIn("salus_fail", emit.stdout)

        clangxx = self.env.get("SALUS_CLANGXX") or "clang++"
        work = self.dir / "freestanding"
        work.mkdir(exist_ok=True)
        ll_path = work / "standalone_cutoff.ll"
        exe_path = work / "standalone_cutoff"
        ll_path.write_text(emit.stdout, encoding="utf-8")

        link = subprocess.run(
            [clangxx, "-Wno-override-module", str(ll_path), "-o", str(exe_path)],
            cwd=ROOT, stdin=subprocess.DEVNULL, capture_output=True, text=True, env=self.env, timeout=60,
        )
        self.assertEqual((link.returncode, link.stdout, link.stderr), (0, "", ""))
        self.assertEqual(self._run_exe(exe_path), (0, "", ""))

        refused = self._run_exe(exe_path, args=("--record", str(work / "refused.salrec")))
        self.assertEqual(refused[0], 2)
        self.assertEqual(refused[1], "")
        self.assertIn("--no-salus-runtime", refused[2])
        self.assertFalse((work / "refused.salrec").exists())

    def test_mllp_bridge_loopback_e2e(self):
        scenarios = (
            ("release-orm", True, MLLP_VALID_ORM, "ack-ok MSA|AA|MSG1001|ACCEPTED:ORM^O01\n",
             "served MSA|AA|MSG1001|ACCEPTED:ORM^O01\n"),
            ("debug-orm", False, MLLP_VALID_ORM, "ack-ok MSA|AA|MSG1001|ACCEPTED:ORM^O01\n",
             "served MSA|AA|MSG1001|ACCEPTED:ORM^O01\n"),
            ("release-malformed", True, "BAD|HEADER", "ack-err MSA|AE|UNKNOWN|MALFORMED_MSH\n",
             "served MSA|AE|UNKNOWN|MALFORMED_MSH\n"),
            ("release-unsupported", True, "MSH|^~\\&|HIS|HOSP|RIS|RAD|20261210|ZZZ^Z99|MSG1002",
             "ack-err MSA|AE|MSG1002|UNSUPPORTED_TYPE\n", "served MSA|AE|MSG1002|UNSUPPORTED_TYPE\n"),
        )
        for label, release, msg, want_client, want_server in scenarios:
            with self.subTest(label):
                srv_exe = self._exe("examples/mllp_bridge/server.sal", release=release)
                cli_exe = self._exe("examples/mllp_bridge/client.sal", release=release)
                srv_proc, port = self._start_ready_server(srv_exe)
                try:
                    cli_res = self._run_exe(cli_exe, stdin=f"{port}\n{msg}\n".encode("utf-8"))
                except Exception:
                    self._abort_proc(srv_proc)
                    raise
                srv_res = self._finish_server(srv_proc)
                self.assertEqual(cli_res, (0, want_client, ""))
                self.assertEqual(srv_res, (0, want_server, ""))

        empty = self._run_exe(self._exe("examples/mllp_bridge/client.sal", release=True), stdin=b"\n\n")
        self.assertEqual(empty, (0, "invalid input\n", ""))

    def test_report_vault_cli_e2e(self):
        vault_dir = self.dir / "vault"
        vault_dir.mkdir(exist_ok=True)
        for release in (True, False):
            tag = "release" if release else "debug"
            with self.subTest(mode=tag):
                pub = self._exe("examples/report_vault/publish_cli.sal", release=release)
                ver = self._exe("examples/report_vault/verify_cli.sal", release=release)
                report_path = vault_dir / f"case_{tag}.slvr"
                payload = "REPORT|2026-12-18|CT-CHEST|SYNTHETIC-OK"

                self.assertEqual(
                    self._run_exe(pub, stdin=f"{report_path}\n{payload}\n".encode("utf-8")),
                    (0, f"published {report_path}\n", ""),
                )
                original = report_path.read_bytes()
                self.assertEqual(
                    self._run_exe(ver, stdin=f"{report_path}\n".encode("utf-8")),
                    (0, f"verified {payload}\n", ""),
                )
                if release:
                    dup = self._run_exe(pub, stdin=f"{report_path}\nOVERWRITE\n".encode("utf-8"))
                    self.assertEqual(dup[0], 0)
                    self.assertEqual(dup[2], "")
                    self.assertTrue(dup[1].startswith("publish-refused "), dup[1])
                    self.assertEqual(report_path.read_bytes(), original)

                    corrupt_path = vault_dir / "corrupt.slvr"
                    tampered = bytearray(original)
                    tampered[-1] ^= 0x01
                    corrupt_path.write_bytes(bytes(tampered))
                    self.assertEqual(
                        self._run_exe(ver, stdin=f"{corrupt_path}\n".encode("utf-8")),
                        (0, "corrupt-or-missing\n", ""),
                    )

                    swapped_path = vault_dir / "swapped.slvr"
                    swapped = bytearray(original)
                    swapped[7], swapped[8] = swapped[8], swapped[7]
                    swapped_path.write_bytes(bytes(swapped))
                    self.assertEqual(
                        self._run_exe(ver, stdin=f"{swapped_path}\n".encode("utf-8")),
                        (0, "corrupt-or-missing\n", ""),
                    )

                    canceled_path = vault_dir / "canceled.slvr"
                    canceled = bytearray(original)
                    canceled[7] = (canceled[7] + 1) & 0xFF
                    canceled[8] = (canceled[8] - 1) & 0xFF
                    canceled_path.write_bytes(bytes(canceled))
                    self.assertEqual(
                        self._run_exe(ver, stdin=f"{canceled_path}\n".encode("utf-8")),
                        (0, "corrupt-or-missing\n", ""),
                    )

                    legacy_path = vault_dir / "legacy_v1.slvr"
                    legacy = bytearray(original)
                    legacy[4] = 1
                    legacy_path.write_bytes(bytes(legacy))
                    self.assertEqual(
                        self._run_exe(ver, stdin=f"{legacy_path}\n".encode("utf-8")),
                        (0, "corrupt-or-missing\n", ""),
                    )

        self.assertEqual(
            self._run_exe(self._exe("examples/report_vault/publish_cli.sal", release=True), stdin=b"\n\n"),
            (0, "invalid-input\n", ""),
        )
        self.assertEqual(
            self._run_exe(self._exe("examples/report_vault/verify_cli.sal", release=True), stdin=b"\n"),
            (0, "invalid-input\n", ""),
        )

    def test_audit_stream_cli_record_replay_and_input_file_e2e(self):
        work = self.dir / "audit_stream"
        work.mkdir(exist_ok=True)
        in_file = work / "audit_in.txt"
        rec_file = work / "audit.salrec"
        in_file.write_bytes(b"ALARM|CRIT|VENT-02|apnea-15s\nACCESS|INFO|PUMP-01|ok\nBADLINE\nEND\n")
        want_out = (
            "ESCALATE VENT-02 ALARM/CRIT apnea-15s\n"
            "ARCHIVE PUMP-01 ACCESS/INFO ok\n"
            "REJECT malformed\n"
            "SUMMARY total=3 escalate=1 warn=0 archive=1 reject=1\n"
        )
        want_err = "audit:audit.stream.summary SUMMARY total=3 escalate=1 warn=0 archive=1 reject=1\n"

        rec = subprocess.run(
            [str(BINARY), "run", "--record", str(rec_file), "--embed-input", "--input", str(in_file),
             "examples/audit_stream_cli/main.sal"],
            cwd=ROOT, stdin=subprocess.DEVNULL, capture_output=True, text=True, env=self.env, timeout=30,
        )
        self.assertEqual((rec.returncode, rec.stdout, rec.stderr), (0, want_out, want_err))
        self.assertTrue(rec_file.is_file())

        replay = subprocess.run(
            [str(BINARY), "replay", str(rec_file), "--source", "examples/audit_stream_cli/audit_stream_cli.salproj"],
            cwd=ROOT, stdin=subprocess.DEVNULL, capture_output=True, text=True, env=self.env, timeout=30,
        )
        self.assertEqual((replay.returncode, replay.stdout, replay.stderr), (0, want_out, want_err))

        exe = self._exe("examples/audit_stream_cli/main.sal", release=True)
        in_bytes = in_file.read_bytes()
        self.assertEqual(
            self._run_exe(exe, stdin=in_bytes),
            (0, want_out, want_err),
        )
        native_rec = work / "native_audit.salrec"
        dbg_exe = work / "audit_stream_dbg"
        dbg_build = subprocess.run(
            [str(BINARY), "build", "-o", str(dbg_exe), "examples/audit_stream_cli/main.sal"],
            cwd=ROOT, stdin=subprocess.DEVNULL, capture_output=True, text=True, env=self.env, timeout=60,
        )
        self.assertEqual((dbg_build.returncode, dbg_build.stdout, dbg_build.stderr), (0, "", ""))
        self.assertEqual(
            self._run_exe(dbg_exe, args=("--record", str(native_rec), "--embed-input", "--input", str(in_file))),
            (0, want_out, want_err),
        )
        self.assertTrue(native_rec.is_file())
        native_replay = subprocess.run(
            [str(BINARY), "replay", str(native_rec), "--source", "examples/audit_stream_cli/audit_stream_cli.salproj"],
            cwd=ROOT, stdin=subprocess.DEVNULL, capture_output=True, text=True, env=self.env, timeout=30,
        )
        self.assertEqual((native_replay.returncode, native_replay.stdout, native_replay.stderr), (0, want_out, want_err))

    def test_signal_batch_explore_schedules_and_workers_e2e(self):
        explore = subprocess.run(
            [str(BINARY), "run", "--explore-schedules", "examples/signal_batch/main.sal"],
            cwd=ROOT, stdin=subprocess.DEVNULL, capture_output=True, text=True, env=self.env, timeout=60,
        )
        self.assertIn(explore.returncode, (0, 3), explore.stderr)
        self.assertEqual(explore.stderr, "")
        report = json.loads(explore.stdout)
        self.assertIn(report["status"], ("complete", "limited"))
        self.assertGreaterEqual(report["runs"], 1)
        self.assertEqual(len(report["outcomes"]), 1)
        self.assertNotIn("failure", report)

        exe = self._exe("examples/signal_batch/main.sal", release=True)
        want = (
            0,
            "batch ppg=30(NORMAL) ward=450(WARN) icu=880(CRITICAL) offset=15\n",
            "audit:signal.batch.done batch ppg=30(NORMAL) ward=450(WARN) icu=880(CRITICAL) offset=15\n",
        )
        for workers in ("auto", "2"):
            with self.subTest(job_workers=workers):
                self.assertEqual(self._run_exe(exe, args=("--job-workers", workers)), want)

    def test_tui_apps_non_tty_and_pty_e2e(self):
        cases = (
            (
                "examples/med_ops_tui/tui_app.sal",
                "med_ops_tui/tui_app.sal requires an interactive TTY\n",
                (b"SALUS MED.OPS TUI", b"notice=READY"),
                (
                    (b"a", (b"[CONFIRM y/n]",)),
                    (b"n", (b"notice=CANCELLED",)),
                    ((24, 80), (b"80x24",)),
                    (b"a", (b"[CONFIRM y/n]",)),
                    (b"y", (b"notice=ASSIGNED", b"[OK]")),
                    (b"l", (b"IDLE SESSION LOCKED", b"notice=IDLE_LOCKED")),
                    (b"u", (b"notice=UNLOCKED",)),
                ),
            ),
            (
                "examples/icu_dashboard_tui/tui_app.sal",
                "icu_dashboard_tui/tui_app.sal requires an interactive TTY\n",
                (b"SALUS ICU MULTI-BED MONITOR", b"UNACKED CRITICAL: 1"),
                (
                    (b"a", (b"ALL CRITICALS ACKED", b"(ACK)")),
                    (b"w", (b"BED-02", b"UNACKED CRITICAL: 1")),
                ),
            ),
            (
                "examples/viewer_state_tui/tui_app.sal",
                "viewer_state_tui/tui_app.sal requires an interactive TTY\n",
                (b"SALUS 4-PANEL VIEWER TUI", b"Preset=SOFT"),
                (
                    (b"2", (b"LUNG", b"Preset=LUNG")),
                    (b"s", (b"[BLANKED] PATIENT CONTEXT UNVERIFIED", b"CTX-PT-502")),
                    (b"v", (b"CTX=CTX-PT-502", b"Preset=SOFT")),
                ),
            ),
        )
        for target, non_tty_msg, init_markers, pty_steps in cases:
            for release in (False, True):
                with self.subTest(target=target, release=release, kind="non-tty"):
                    self.assertEqual(
                        self._run_exe(self._exe(target, release=release)),
                        (0, non_tty_msg, ""),
                    )
            with self.subTest(target=target, kind="pty"):
                self._run_pty_tui(self._exe(target, release=True), init_markers, pty_steps)
        with self.subTest(target="examples/med_ops_tui/tui_app.sal", kind="pty-ctrl-c"):
            self._run_pty_tui(
                self._exe("examples/med_ops_tui/tui_app.sal", release=True),
                (b"SALUS MED.OPS TUI", b"notice=READY"),
                (),
                quit_bytes=b"\x03",
            )

    def test_dicom_loopback_suite_e2e(self):
        # 1. Verification C-ECHO in both Debug and Release
        for release in (False, True):
            with self.subTest(op="c-echo", release=release):
                scp_proc, port = self._start_ready_server(self._exe("examples/dicom/echo_scp.sal", release=release))
                try:
                    scu_res = self._run_exe(
                        self._exe("examples/dicom/echo_scu.sal", release=release),
                        stdin=f"{port}\nSALUS\n".encode("utf-8"),
                    )
                except Exception:
                    self._abort_proc(scp_proc)
                    raise
                scp_res = self._finish_server(scp_proc)
                self.assertEqual(scu_res, (0, "status 0 id 51966 released\n", ""))
                self.assertEqual(scp_res, (0, "released\n", ""))

        work = self.dir / "dicom"
        archive_dir = work / "archive"
        received_dir = work / "received"
        moved_dir = work / "moved"
        got_dir = work / "got"
        for sub in (archive_dir, received_dir, moved_dir, got_dir):
            sub.mkdir(parents=True, exist_ok=True)

        # 2. Synthetic CT fixture + C-STORE
        ct_path = work / "input.dcm"
        ct_res = self._run_exe(
            self._exe("examples/dicom/ct_fixture.sal", release=True),
            stdin=f"{ct_path}\nexplicit\n".encode("utf-8"),
        )
        self.assertEqual(ct_res, (0, "fixture written\n", ""))
        store_scp_proc, store_port = self._start_ready_server(
            self._exe("examples/dicom/store_scp.sal", release=True),
            stdin_text=f"{received_dir}\n",
        )
        try:
            store_scu_res = self._run_exe(
                self._exe("examples/dicom/store_scu.sal", release=True),
                stdin=f"{store_port}\nSALUS\n{ct_path}\n".encode("utf-8"),
            )
        except Exception:
            self._abort_proc(store_scp_proc)
            raise
        store_scp_res = self._finish_server(store_scp_proc)
        self.assertEqual(store_scu_res, (0, "status 0 id 51966 released\n", ""))
        self.assertEqual(store_scp_res, (0, "released\n", ""))
        stored_file = received_dir / f"{SYNTHETIC_CT_UID}.dcm"
        self.assertTrue(stored_file.is_file())
        self.assertEqual(stored_file.read_bytes(), ct_path.read_bytes())

        # 2b. Implicit VR Little Endian CT fixture + C-STORE
        received_implicit = work / "received_implicit"
        received_implicit.mkdir(parents=True, exist_ok=True)
        imp_path = work / "input_implicit.dcm"
        self.assertEqual(
            self._run_exe(
                self._exe("examples/dicom/ct_fixture.sal", release=True),
                stdin=f"{imp_path}\nimplicit\n".encode("utf-8"),
            ),
            (0, "fixture written\n", ""),
        )
        imp_scp_proc, imp_port = self._start_ready_server(
            self._exe("examples/dicom/store_scp.sal", release=True),
            stdin_text=f"{received_implicit}\n",
        )
        try:
            imp_scu_res = self._run_exe(
                self._exe("examples/dicom/store_scu.sal", release=True),
                stdin=f"{imp_port}\nSALUS\n{imp_path}\n".encode("utf-8"),
            )
        except Exception:
            self._abort_proc(imp_scp_proc)
            raise
        imp_scp_res = self._finish_server(imp_scp_proc)
        self.assertEqual(imp_scu_res, (0, "status 0 id 51966 released\n", ""))
        self.assertEqual(imp_scp_res, (0, "released\n", ""))
        imp_stored = received_implicit / f"{SYNTHETIC_CT_UID}.dcm"
        self.assertTrue(imp_stored.is_file())
        self.assertEqual(imp_stored.read_bytes(), imp_path.read_bytes())

        # 3. Study Root Q/R fixture (4 CT files) + C-FIND
        qr_res = self._run_exe(
            self._exe("examples/dicom/qr_fixture.sal", release=True),
            stdin=f"{archive_dir}\nexplicit\n".encode("utf-8"),
        )
        self.assertEqual((qr_res[0], qr_res[2]), (0, ""))
        archive_paths = qr_res[1].splitlines()
        self.assertEqual(len(archive_paths), 4)
        paths_stdin = "".join(f"{p}\n" for p in archive_paths)

        qr_scp = self._exe("examples/dicom/qr_scp.sal", release=True)
        find_proc, find_port = self._start_ready_server(qr_scp, stdin_text=f"4\n{paths_stdin}0\n")
        try:
            find_res = self._run_exe(
                self._exe("examples/dicom/find_scu.sal", release=True),
                stdin=f"{find_port}\nSALUS\nSTUDY\nPatientName=SYNTHETIC^QR*\nPatientID=\n\n".encode("utf-8"),
            )
        except Exception:
            self._abort_proc(find_proc)
            raise
        self.assertEqual(self._finish_server(find_proc), (0, "released\n", ""))
        self.assertEqual(
            find_res,
            (
                0,
                "match QueryRetrieveLevel=STUDY RetrieveAETitle=SALUS PatientName=SYNTHETIC^QR1 "
                "PatientID=SYNTHETIC-1 StudyInstanceUID=2.25.902.1\n"
                "match QueryRetrieveLevel=STUDY RetrieveAETitle=SALUS PatientName=SYNTHETIC^QR2 "
                "PatientID=SYNTHETIC-2 StudyInstanceUID=2.25.902.2\n"
                "status 0 released\n",
                "",
            ),
        )

        # 3b. Negative zero-match C-FIND query
        neg_find_proc, neg_find_port = self._start_ready_server(qr_scp, stdin_text=f"4\n{paths_stdin}0\n")
        try:
            neg_find_res = self._run_exe(
                self._exe("examples/dicom/find_scu.sal", release=True),
                stdin=f"{neg_find_port}\nSALUS\nSTUDY\nPatientName=SYNTHETIC^NO_SUCH_PATIENT\nPatientID=\n\n".encode("utf-8"),
            )
        except Exception:
            self._abort_proc(neg_find_proc)
            raise
        self.assertEqual(self._finish_server(neg_find_proc), (0, "released\n", ""))
        self.assertEqual(neg_find_res, (0, "status 0 released\n", ""))

        # 4. C-MOVE via QR SCP -> destination Store SCP
        dest_proc, dest_port = self._start_ready_server(
            self._exe("examples/dicom/store_scp.sal", release=True),
            stdin_text=f"{moved_dir}\n",
        )
        try:
            move_qr_proc, move_port = self._start_ready_server(
                qr_scp, stdin_text=f"4\n{paths_stdin}1\nSALUS\n{dest_port}\n"
            )
            try:
                move_res = self._run_exe(
                    self._exe("examples/dicom/move_scu.sal", release=True),
                    stdin=f"{move_port}\nSALUS\nSALUS\nIMAGE\n2.25.902.1\n2.25.903.1\n2.25.901.1\n".encode("utf-8"),
                )
            except Exception:
                self._abort_proc(move_qr_proc)
                raise
            move_qr_res = self._finish_server(move_qr_proc)
        except Exception:
            self._abort_proc(dest_proc)
            raise
        dest_res = self._finish_server(dest_proc)
        self.assertEqual(move_res, (0, "status 0 completed 1 failed 0 warning 0 released\n", ""))
        self.assertEqual(move_qr_res, (0, "released\n", ""))
        self.assertEqual(dest_res, (0, "released\n", ""))
        self.assertEqual((moved_dir / "2.25.901.1.dcm").read_bytes(), (archive_dir / "2.25.901.1.dcm").read_bytes())

        # 5. C-GET over single association (SERIES -> 2 CT files)
        get_qr_proc, get_port = self._start_ready_server(qr_scp, stdin_text=f"4\n{paths_stdin}0\n")
        try:
            get_res = self._run_exe(
                self._exe("examples/dicom/get_scu.sal", release=True),
                stdin=f"{get_port}\nSALUS\n{got_dir}\nSERIES\n2.25.902.1\n2.25.903.1\n".encode("utf-8"),
            )
        except Exception:
            self._abort_proc(get_qr_proc)
            raise
        self.assertEqual(self._finish_server(get_qr_proc), (0, "released\n", ""))
        self.assertEqual(get_res, (0, "status 0 completed 2 failed 0 warning 0 released\n", ""))
        for uid in ("2.25.901.1.dcm", "2.25.901.2.dcm"):
            self.assertEqual((got_dir / uid).read_bytes(), (archive_dir / uid).read_bytes())


if __name__ == "__main__":
    if len(sys.argv) > 1 and Path(sys.argv[1]).is_file():
        BINARY = Path(sys.argv.pop(1)).resolve()
    elif len(sys.argv) > 1 and not sys.argv[1].startswith("-") and "/" in sys.argv[1]:
        sys.exit(f"Not a salus compiler binary: {sys.argv[1]}")
    unittest.main(verbosity=2)
