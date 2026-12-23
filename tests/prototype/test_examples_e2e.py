"""End-to-end build, execute, and result verification for every runnable Salus example."""

from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
import codecs
import fcntl
import hashlib
import hmac
import json
import os
import pty
import re
import runpy
import select
import shutil
import signal
import socket
import sqlite3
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
    "examples/dicom/pacs_scp.sal",
    "examples/dicom/pacs_scu.sal",
    "examples/dicom_deid/deid_cli.sal",
    "examples/dicom_mwl/mwl_scp.sal",
    "examples/dicom_mwl/mwl_scu.sal",
    "examples/dicom_stgcmt/journal_cli.sal",
    "examples/dicom_stgcmt/stgcmt_scp.sal",
    "examples/dicom_stgcmt/stgcmt_scu.sal",
    "examples/hospital_gateway/gateway_server.sal",
    "examples/hospital_gateway/gateway_client.sal",
)

READY_PORT_RE = re.compile(r"^ready (\d+)$")
RELEASE_DIAG_PATH_RE = re.compile(r"(?m)^[^\n:]+[/\\]([^/\\\n:]+\.sal)(:\d+:\d+: \[E_RUNTIME\] )")
MLLP_VALID_ORM = "MSH|^~\\&|HIS|HOSP|RIS|RAD|20261210|ORM^O01|MSG1001"
SYNTHETIC_CT_UID = "2.25.251823734814795433188356063467571808540"


class ExamplesEndToEnd(unittest.TestCase):
    maxDiff = None

    @classmethod
    def setUpClass(cls):
        cls.scratch = tempfile.TemporaryDirectory(prefix="salus-examples-e2e-")
        cls.dir = Path(cls.scratch.name)
        cache_dir = cls.dir / "cache"
        (cache_dir / "obj-cache").mkdir(parents=True, mode=0o700, exist_ok=True)
        cls.env = dict(
            os.environ,
            XDG_STATE_HOME=str(cls.dir / "state"),
            SALUS_CACHE_DIR=str(cache_dir),
        )
        if cls.env.get("SALUS_CLANGXX"):
            cls.env["SALUS_CLANGXX"] = caller_tool(cls.env["SALUS_CLANGXX"])

        cls.release_runs = [
            case for case in RUNS if case.target.startswith("examples/") and "native" in case.engines
        ]
        specs: list[tuple[str, tuple[str, ...], bool]] = []
        seen: set[tuple[str, tuple[str, ...], bool]] = set()
        for case in cls.release_runs:
            is_traced = "--trace-result" in case.flags or "--trace-tasks" in case.flags
            spec = (case.target, case.flags, not is_traced)
            if spec not in seen:
                seen.add(spec)
                specs.append(spec)
            if is_traced:
                rel_spec = (case.target, (), True)
                if rel_spec not in seen:
                    seen.add(rel_spec)
                    specs.append(rel_spec)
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
                 merge: bool = False, timeout: int = 60,
                 extra_env: dict[str, str] | None = None) -> tuple[int, str, str]:
        env = {**self.env, **extra_env} if extra_env else self.env
        proc = subprocess.run(
            [str(exe), *args], cwd=ROOT, input=stdin, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT if merge else subprocess.PIPE, env=env, timeout=timeout,
        )
        return proc.returncode, proc.stdout.decode("utf-8"), (proc.stderr or b"").decode("utf-8")

    def _start_ready_server(self, exe: Path, stdin_text: str = "", timeout: float = 15.0,
                            args: tuple[str, ...] = ()) -> tuple[subprocess.Popen[bytes], int]:
        proc = subprocess.Popen(
            [str(exe), *args], cwd=ROOT, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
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

    @staticmethod
    def _new_vt_screen(cols: int = 100, rows: int = 30):
        class _VtScreen:
            def __init__(self, c: int, r: int) -> None:
                self.cols = c
                self.rows = r
                self.grid = [[" "] * c for _ in range(r)]
                self.cx = 0
                self.cy = 0
                self.alt_active = False
                self.titles: list[str] = []
                self.normal_buf: list[str] = []
                self._dec = codecs.getincrementaldecoder("utf-8")("replace")
                self._state = "N"
                self._buf = ""

            def resize(self, c: int, r: int) -> None:
                self.cols = max(1, c)
                self.rows = max(1, r)
                self.grid = [[" "] * self.cols for _ in range(self.rows)]
                self.cx = 0
                self.cy = 0

            def _clear(self) -> None:
                for y in range(self.rows):
                    self.grid[y] = [" "] * self.cols
                self.cx = 0
                self.cy = 0

            def _handle_csi(self, body: str, final: str) -> None:
                if body == "?1049" and final == "h":
                    self.alt_active = True
                    self._clear()
                elif body == "?1049" and final == "l":
                    self.alt_active = False
                elif final == "J" and body in ("2", ""):
                    self._clear()
                elif final in ("H", "f"):
                    parts = body.split(";") if body else []
                    r = int(parts[0]) if len(parts) >= 1 and parts[0].isdigit() else 1
                    c = int(parts[1]) if len(parts) >= 2 and parts[1].isdigit() else 1
                    self.cy = max(0, min(self.rows - 1, r - 1))
                    self.cx = max(0, min(self.cols - 1, c - 1))

            @staticmethod
            def _char_width(ch: str) -> int:
                cp = ord(ch)
                if (0x2E80 <= cp <= 0xA4CF or 0xAC00 <= cp <= 0xD7AF
                        or 0xF900 <= cp <= 0xFAFF or 0xFF01 <= cp <= 0xFF60 or cp >= 0x1F300):
                    return 2
                return 1

            def feed(self, data: bytes) -> None:
                for ch in self._dec.decode(data, final=False):
                    if self._state == "N":
                        if ch == "\x1b":
                            self._state = "E"
                        elif not self.alt_active:
                            self.normal_buf.append(ch)
                        elif ch == "\r":
                            self.cx = 0
                        elif ch == "\n":
                            if self.cy + 1 < self.rows:
                                self.cy += 1
                        elif ord(ch) >= 32:
                            w = self._char_width(ch)
                            if 0 <= self.cy < self.rows and 0 <= self.cx < self.cols:
                                self.grid[self.cy][self.cx] = ch
                                if w == 2 and self.cx + 1 < self.cols:
                                    self.grid[self.cy][self.cx + 1] = ""
                            self.cx += w
                    elif self._state == "E":
                        if ch == "[":
                            self._state = "C"
                            self._buf = ""
                        elif ch == "]":
                            self._state = "O"
                            self._buf = ""
                        else:
                            self._state = "N"
                    elif self._state == "C":
                        if "\x40" <= ch <= "\x7e":
                            self._handle_csi(self._buf, ch)
                            self._state = "N"
                        else:
                            self._buf += ch
                    elif self._state == "O":
                        if ch == "\x07":
                            if self._buf.startswith("0;"):
                                self.titles.append(self._buf[2:])
                            self._state = "N"
                        elif ch == "\x1b":
                            self._state = "OE"
                        else:
                            self._buf += ch
                    elif self._state == "OE":
                        if ch == "\\":
                            if self._buf.startswith("0;"):
                                self.titles.append(self._buf[2:])
                        self._state = "N"

            def text(self) -> str:
                return "\n".join("".join(row) for row in self.grid)

            def normal_text(self) -> str:
                return "".join(self.normal_buf)

        return _VtScreen(cols, rows)

    def _drain_screen_markers(self, fd: int, buf: bytearray, vt, markers: tuple[str, ...],
                              timeout: float = 5.0) -> None:
        deadline = time.monotonic() + timeout
        while True:
            screen_txt = vt.text()
            if all(m in screen_txt for m in markers):
                break
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise AssertionError(f"timed out waiting for screen markers {markers!r}; screen:\n{screen_txt}")
            ready, _, _ = select.select([fd], [], [], remaining)
            if not ready:
                raise AssertionError(f"PTY idle waiting for screen markers {markers!r}; screen:\n{screen_txt}")
            try:
                chunk = os.read(fd, 4096)
            except OSError:
                break
            if not chunk:
                break
            buf.extend(chunk)
            vt.feed(chunk)
        # Drain any trailing buffered bytes of the same frame before issuing the next input.
        while True:
            ready, _, _ = select.select([fd], [], [], 0.02)
            if not ready:
                break
            try:
                chunk = os.read(fd, 4096)
            except OSError:
                break
            if not chunk:
                break
            buf.extend(chunk)
            vt.feed(chunk)

    def _run_pty_tui(self, exe: Path, initial_markers: tuple[str, ...],
                     steps: tuple[tuple[bytes | tuple[int, int], tuple[str, ...]], ...],
                     *, args: tuple[str, ...] = (), quit_bytes: bytes = b"q",
                     env: dict[str, str] | None = None) -> tuple[bytes, str, list[str]]:
        master_fd, slave_fd = pty.openpty()
        proc: subprocess.Popen[bytes] | None = None
        transcript = bytearray()
        vt = self._new_vt_screen(100, 30)
        try:
            fcntl.ioctl(slave_fd, termios.TIOCSWINSZ, struct.pack("HHHH", 30, 100, 0, 0))
            proc = subprocess.Popen(
                [str(exe), *args], cwd=ROOT, stdin=slave_fd, stdout=slave_fd, stderr=slave_fd,
                close_fds=True, env=self.env if env is None else env,
            )
            os.close(slave_fd)
            slave_fd = -1

            self._drain_until(master_fd, transcript, b"\x1b[?1049h", 0)
            vt.feed(bytes(transcript))
            self._drain_screen_markers(master_fd, transcript, vt, initial_markers)

            for action, markers in steps:
                mark = len(transcript)
                is_resize = isinstance(action, tuple)
                if is_resize:
                    rows, cols = action
                    vt.resize(cols, rows)
                    vt.alt_active = True
                    fcntl.ioctl(master_fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
                    os.kill(proc.pid, signal.SIGWINCH)
                else:
                    os.write(master_fd, action)
                self._drain_screen_markers(master_fd, transcript, vt, markers)
                delta = bytes(transcript[mark:])
                if is_resize:
                    self.assertIn(b"\x1b[2J", delta, "resize frame must emit full clear")
                else:
                    self.assertNotIn(b"\x1b[2J", delta, f"incremental frame emitted full clear: {delta!r}")

            q_mark = len(transcript)
            os.write(master_fd, quit_bytes)
            self._drain_until(master_fd, transcript, b"\x1b[?1049l", q_mark, timeout=10.0)
            vt.feed(bytes(transcript[q_mark:]))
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
                vt.feed(chunk)
            rc = proc.wait(timeout=5)
            self.assertEqual(rc, 0, f"PTY exit rc={rc}, tail={bytes(transcript[-300:])!r}")
            return bytes(transcript), vt.normal_text(), list(vt.titles)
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
        self.assertEqual(len(covered_runs | covered_net), 85)

    def test_release_build_and_execute_all_run_examples(self):
        for case in self.release_runs:
            is_traced = "--trace-result" in case.flags or "--trace-tasks" in case.flags
            with self.subTest(case.id, target=case.target, flags=case.flags):
                exe = self._exe(case.target, flags=case.flags, release=not is_traced)
                rc, out_tpl, err_tpl = case.expect
                exp_err = expand(err_tpl)
                want_err = exp_err if is_traced else RELEASE_DIAG_PATH_RE.sub(r"\1\2", exp_err)
                want = (rc, expand(out_tpl), want_err)
                got = self._run_exe(exe, args=case.native_args, stdin=case.stdin)
                self.assertEqual(got, want)
                if not is_traced:
                    self.assertNotIn(str(ROOT), got[2])
                if case.merged is not None:
                    merged_got = self._run_exe(exe, args=case.native_args, stdin=case.stdin, merge=True)
                    exp_merged = expand(case.merged)
                    want_merged = exp_merged if is_traced else RELEASE_DIAG_PATH_RE.sub(r"\1\2", exp_merged)
                    self.assertEqual(merged_got, (want[0], want_merged, ""))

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

    @staticmethod
    def _read_mllp_frame(sock: socket.socket) -> str:
        buf = bytearray()
        while len(buf) < 8192:
            chunk = sock.recv(1)
            if not chunk:
                raise AssertionError(f"unexpected EOF reading MLLP frame: {bytes(buf)!r}")
            buf.extend(chunk)
            if len(buf) >= 4 and buf[-2:] == b"\x1c\x0d":
                if buf[0] != 0x0B:
                    raise AssertionError(f"missing MLLP start byte: {bytes(buf)!r}")
                return bytes(buf[1:-2]).decode("utf-8")
        raise AssertionError(f"MLLP reply frame exceeded limit: {bytes(buf)!r}")

    def test_mllp_bridge_loopback_e2e(self):
        scenarios = (
            ("release-orm", True, MLLP_VALID_ORM, "ack-ok MSA|AA|MSG1001|ACCEPTED:ORM^O01\n",
             "served MSA|AA|MSG1001|ACCEPTED:ORM^O01\n",
             "audit:mllp.ack code=AA ctrl=MSG1001 type=ORM^O01 segs=1\n"),
            ("debug-orm", False, MLLP_VALID_ORM, "ack-ok MSA|AA|MSG1001|ACCEPTED:ORM^O01\n",
             "served MSA|AA|MSG1001|ACCEPTED:ORM^O01\n",
             "audit:mllp.ack code=AA ctrl=MSG1001 type=ORM^O01 segs=1\n"),
            ("release-malformed", True, "BAD|HEADER", "ack-err MSA|AE|UNKNOWN|MALFORMED_MSH\n",
             "served MSA|AE|UNKNOWN|MALFORMED_MSH\n",
             "audit:mllp.ack code=AE reason=MALFORMED_MSH\n"),
            ("release-unsupported", True, "MSH|^~\\&|HIS|HOSP|RIS|RAD|20261210|ZZZ^Z99|MSG1002",
             "ack-err MSA|AE|MSG1002|UNSUPPORTED_TYPE\n", "served MSA|AE|MSG1002|UNSUPPORTED_TYPE\n",
             "audit:mllp.ack code=AE ctrl=MSG1002 reason=UNSUPPORTED_TYPE\n"),
        )
        for label, release, msg, want_client, want_server, want_srv_err in scenarios:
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
                self.assertEqual(srv_res, (0, want_server, want_srv_err))

        empty = self._run_exe(self._exe("examples/mllp_bridge/client.sal", release=True), stdin=b"\n\n")
        self.assertEqual(empty, (0, "invalid input\n", ""))

        srv_exe = self._exe("examples/mllp_bridge/server.sal", release=True)

        with self.subTest("multisegment-phi-isolation"):
            multi_payload = (
                b"MSH|^~\\&|HIS|HOSP|RIS|RAD|20261210||ADT^A01|MSG2001|P|2.5.1\r"
                b"PID|1||MRN-PHI-8821||HONG^GILDONG"
            )
            srv_proc, port = self._start_ready_server(srv_exe)
            try:
                with socket.create_connection(("127.0.0.1", port), timeout=5.0) as sock:
                    sock.sendall(b"\x0b" + multi_payload + b"\x1c\x0d")
                    reply = self._read_mllp_frame(sock)
            except Exception:
                self._abort_proc(srv_proc)
                raise
            srv_res = self._finish_server(srv_proc)
            self.assertEqual(reply, "MSA|AA|MSG2001|ACCEPTED:ADT^A01")
            self.assertEqual(
                srv_res,
                (0, "served MSA|AA|MSG2001|ACCEPTED:ADT^A01\n",
                 "audit:mllp.ack code=AA ctrl=MSG2001 type=ADT^A01 segs=2\n"),
            )
            for phi in ("MRN-PHI-8821", "HONG", "GILDONG"):
                self.assertNotIn(phi, reply)
                self.assertNotIn(phi, srv_res[1])
                self.assertNotIn(phi, srv_res[2])

        with self.subTest("single-conn-pipelining"):
            msgs = (
                b"MSH|^~\\&|HIS|HOSP|RIS|RAD|20261210||ORM^O01|MSG3001|P|2.5.1",
                b"MSH|^~\\&|HIS|HOSP|RIS|RAD|20261210||ADT^A01|MSG3002|P|2.5.1",
                b"MSH|^~\\&|HIS|HOSP|RIS|RAD|20261210||ORU^R01|MSG3003|P|2.5.1",
            )
            srv_proc, port = self._start_ready_server(srv_exe)
            replies: list[str] = []
            try:
                with socket.create_connection(("127.0.0.1", port), timeout=5.0) as sock:
                    sock.sendall(b"".join(b"\x0b" + m + b"\x1c\x0d" for m in msgs))
                    for _ in range(3):
                        replies.append(self._read_mllp_frame(sock))
            except Exception:
                self._abort_proc(srv_proc)
                raise
            srv_res = self._finish_server(srv_proc)
            self.assertEqual(
                replies,
                [
                    "MSA|AA|MSG3001|ACCEPTED:ORM^O01",
                    "MSA|AA|MSG3002|ACCEPTED:ADT^A01",
                    "MSA|AA|MSG3003|ACCEPTED:ORU^R01",
                ],
            )
            self.assertEqual(
                srv_res[1],
                "served MSA|AA|MSG3001|ACCEPTED:ORM^O01\n"
                "served MSA|AA|MSG3002|ACCEPTED:ADT^A01\n"
                "served MSA|AA|MSG3003|ACCEPTED:ORU^R01\n",
            )
            self.assertEqual(srv_res[0], 0)

        with self.subTest("fragmented-3byte-chunks"):
            frame = b"\x0bMSH|^~\\&|HIS|HOSP|RIS|RAD|20261210||ORM^O01|MSG4001|P|2.5.1\x1c\x0d"
            srv_proc, port = self._start_ready_server(srv_exe)
            try:
                with socket.create_connection(("127.0.0.1", port), timeout=5.0) as sock:
                    sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                    for i in range(0, len(frame), 3):
                        sock.sendall(frame[i:i + 3])
                        time.sleep(0.005)
                    reply = self._read_mllp_frame(sock)
            except Exception:
                self._abort_proc(srv_proc)
                raise
            srv_res = self._finish_server(srv_proc)
            self.assertEqual(reply, "MSA|AA|MSG4001|ACCEPTED:ORM^O01")
            self.assertEqual(srv_res[0], 0)

        with self.subTest("frame-smuggling-0x0b"):
            smuggled = b"\x0bMSH|^~\\&|HIS|HOSP|RIS|RAD|20261210||ORM^O01|MSG5001\x0bMSH|^~\\&|BAD\x1c\x0d"
            srv_proc, port = self._start_ready_server(srv_exe)
            try:
                with socket.create_connection(("127.0.0.1", port), timeout=5.0) as sock:
                    sock.sendall(smuggled)
                    reply = self._read_mllp_frame(sock)
            except Exception:
                self._abort_proc(srv_proc)
                raise
            srv_res = self._finish_server(srv_proc)
            self.assertEqual(reply, "MSA|AE|UNKNOWN|BAD_FRAME")
            self.assertEqual(srv_res, (0, "served MSA|AE|UNKNOWN|BAD_FRAME\n", ""))

        with self.subTest("oversized-over-4200B"):
            oversized = b"\x0bMSH|^~\\&|" + (b"A" * 4200) + b"\x1c\x0d"
            srv_proc, port = self._start_ready_server(srv_exe)
            try:
                with socket.create_connection(("127.0.0.1", port), timeout=5.0) as sock:
                    sock.sendall(oversized)
                    reply = self._read_mllp_frame(sock)
            except Exception:
                self._abort_proc(srv_proc)
                raise
            srv_res = self._finish_server(srv_proc)
            self.assertEqual(reply, "MSA|AE|UNKNOWN|BAD_FRAME")
            self.assertEqual(srv_res, (0, "served MSA|AE|UNKNOWN|BAD_FRAME\n", ""))

        with self.subTest("boundary-4098B-and-empty-3byte-frame"):
            boundary_4098 = b"\x0bMSH|^~\\&|" + (b"B" * (4098 - 9)) + b"\x1c\x0d"
            for label, payload in (("exact-4098B", boundary_4098), ("empty-3B", b"\x0b\x1c\x0d")):
                with self.subTest(case=label):
                    srv_proc, port = self._start_ready_server(srv_exe)
                    try:
                        with socket.create_connection(("127.0.0.1", port), timeout=5.0) as sock:
                            sock.sendall(payload)
                            reply = self._read_mllp_frame(sock)
                    except Exception:
                        self._abort_proc(srv_proc)
                        raise
                    srv_res = self._finish_server(srv_proc)
                    self.assertEqual(reply, "MSA|AE|UNKNOWN|BAD_FRAME")
                    self.assertEqual(srv_res, (0, "served MSA|AE|UNKNOWN|BAD_FRAME\n", ""))

        with self.subTest("bounded-multi-connection-daemon"):
            m_phi1 = (
                b"MSH|^~\\&|HIS|HOSP|RIS|RAD|20261210||ADT^A01|MSG-M3-1|P|2.5.1\r"
                b"PID|1||MRN-M3-999||KIM^MINJAE"
            )
            m_orm2 = b"MSH|^~\\&|HIS|HOSP|RIS|RAD|20261210||ORM^O01|MSG-M3-2|P|2.5.1"
            m_oru3 = b"MSH|^~\\&|HIS|HOSP|RIS|RAD|20261210||ORU^R01|MSG-M3-3|P|2.5.1"
            srv_proc, port = self._start_ready_server(srv_exe, args=("3",))
            replies_1: list[str] = []
            try:
                # Conn 1: fragmented 3-byte chunks carrying two pipelined frames
                pipelined = b"\x0b" + m_phi1 + b"\x1c\x0d\x0b" + m_orm2 + b"\x1c\x0d"
                with socket.create_connection(("127.0.0.1", port), timeout=5.0) as s1:
                    s1.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                    for idx in range(0, len(pipelined), 3):
                        s1.sendall(pipelined[idx:idx + 3])
                        time.sleep(0.002)
                    replies_1.append(self._read_mllp_frame(s1))
                    replies_1.append(self._read_mllp_frame(s1))

                # Conn 2: smuggled 0x0B triggers BAD_FRAME without stopping the daemon
                with socket.create_connection(("127.0.0.1", port), timeout=5.0) as s2:
                    s2.sendall(b"\x0bMSH|^~\\&|HIS|HOSP|RIS|RAD|20261210|ORM^O01|BAD\x0bSMUG\x1c\x0d")
                    reply_2 = self._read_mllp_frame(s2)

                # Conn 3: subsequent clean connection still served normally
                with socket.create_connection(("127.0.0.1", port), timeout=5.0) as s3:
                    s3.sendall(b"\x0b" + m_oru3 + b"\x1c\x0d")
                    reply_3 = self._read_mllp_frame(s3)
            except Exception:
                self._abort_proc(srv_proc)
                raise
            srv_res = self._finish_server(srv_proc)
            self.assertEqual(replies_1, ["MSA|AA|MSG-M3-1|ACCEPTED:ADT^A01", "MSA|AA|MSG-M3-2|ACCEPTED:ORM^O01"])
            self.assertEqual(reply_2, "MSA|AE|UNKNOWN|BAD_FRAME")
            self.assertEqual(reply_3, "MSA|AA|MSG-M3-3|ACCEPTED:ORU^R01")
            self.assertEqual(srv_res[0], 0, srv_res)
            self.assertEqual(
                srv_res[1],
                "served MSA|AA|MSG-M3-1|ACCEPTED:ADT^A01\n"
                "served MSA|AA|MSG-M3-2|ACCEPTED:ORM^O01\n"
                "served MSA|AE|UNKNOWN|BAD_FRAME\n"
                "served MSA|AA|MSG-M3-3|ACCEPTED:ORU^R01\n",
            )
            for phi in ("MRN-M3-999", "KIM", "MINJAE"):
                self.assertNotIn(phi, "".join(replies_1))
                self.assertNotIn(phi, srv_res[1])
                self.assertNotIn(phi, srv_res[2])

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
                "[WARN QUARANTINE] sel=0 IMAGE=IMG-ACC-101(CT) | ORDER=ORD-ACC-101(CT) notice=READY\n",
                ("SALUS MED.OPS TUI", "notice=READY"),
                (
                    (b"a", ("[CONFIRM y/n]",)),
                    (b"n", ("notice=CANCELLED",)),
                    ((24, 80), ("80x24",)),
                    (b"a", ("[CONFIRM y/n]",)),
                    (b"y", ("notice=ASSIGNED", "[OK]")),
                    (b"l", ("IDLE SESSION LOCKED", "notice=IDLE_LOCKED")),
                    (b"u", ("notice=UNLOCKED",)),
                ),
                (),
                ("+- IMAGE SIDE (PACS QUARANTINE) -", "+- ORDER SIDE (HIS WORKLIST) -"),
            ),
            (
                "examples/icu_dashboard_tui/tui_app.sal",
                (
                    "ICU MONITOR sel=BED-03 unacked-crit=1\n"
                    "  BED-01 [OK]   (-) HR=76 SpO2=98% SBP=122\n"
                    "  BED-02 [WARN] (NEW) HR=118 SpO2=94% SBP=106\n"
                    "> BED-03 [CRIT] (NEW) HR=136 SpO2=89% SBP=86\n"
                ),
                ("SALUS ICU MULTI-BED MONITOR", "UNACKED CRITICAL: 1"),
                (
                    (b"a", ("ALL CRITICALS ACKED", "(ACK)")),
                    (b"w", ("BED-02", "UNACKED CRITICAL: 1")),
                ),
                (),
                ("+- BED VITALS (HR / SpO2 / SBP) -",),
            ),
            (
                "examples/viewer_state_tui/tui_app.sal",
                "[4-PANEL] ctx=CTX-PT-501 preset=SOFT(W400/L40) lps=Point3<Lps>(12 mm, -24 mm, 100 mm) ras=Point3<Ras>(-12 mm, 24 mm, 100 mm)\n",
                ("SALUS 4-PANEL VIEWER TUI", "Preset=SOFT"),
                (
                    (b"2", ("LUNG", "Preset=LUNG")),
                    (b"s", ("[BLANKED] PATIENT CONTEXT UNVERIFIED", "CTX-PT-502")),
                    (b"v", ("CTX=CTX-PT-502", "Preset=SOFT")),
                ),
                ((b"s", ("[BLANKED] PATIENT CONTEXT UNVERIFIED", "CTX-PT-502")),),
                ("+- Clinical Viewports Blanked -", "+- 1: AXIAL MPR -", "+- 4: 3D VOLUME -"),
            ),
        )
        base_env = {
            k: v for k, v in self.env.items()
            if k not in ("NO_COLOR", "TERM", "COLORTERM", "TERM_PROGRAM", "TMUX", "SSH_TTY")
        }
        for target, non_tty_msg, init_markers, pty_steps, dumb_steps, dumb_markers in cases:
            for release in (False, True):
                with self.subTest(target=target, release=release, kind="non-tty"):
                    self.assertEqual(
                        self._run_exe(self._exe(target, release=release)),
                        (0, non_tty_msg, ""),
                    )
            exe = self._exe(target, release=True)
            with self.subTest(target=target, kind="pty"):
                self._run_pty_tui(exe, init_markers, pty_steps)
            with self.subTest(target=target, kind="pty-no-color"):
                raw, _, _ = self._run_pty_tui(
                    exe,
                    init_markers,
                    (),
                    quit_bytes=b"q",
                    env={**base_env, "TERM": "xterm-256color", "COLORTERM": "truecolor", "NO_COLOR": "1"},
                )
                alt_body = raw.split(b"\x1b[?1049h", 1)[1].split(b"\x1b[0m\x1b[?25h\x1b[?1049l", 1)[0]
                self.assertIsNone(re.search(rb"\x1b\[[0-9;]*m", alt_body))
            with self.subTest(target=target, kind="pty-term-dumb-ascii"):
                raw, _, _ = self._run_pty_tui(
                    exe,
                    init_markers,
                    dumb_steps,
                    quit_bytes=b"q",
                    env={**base_env, "TERM": "dumb"},
                )
                alt_body = raw.split(b"\x1b[?1049h", 1)[1].split(b"\x1b[0m\x1b[?25h\x1b[?1049l", 1)[0]
                self.assertNotIn(b"\x1b[?2026h", raw)
                self.assertIsNone(re.search(rb"\x1b\[[0-9;]*m", alt_body))
                self.assertNotIn(b"\xe2\x95\xad", alt_body)
                for dm in dumb_markers:
                    self.assertIn(dm.encode("utf-8"), alt_body)
        with self.subTest(target="examples/med_ops_tui/tui_app.sal", kind="pty-ctrl-c"):
            self._run_pty_tui(
                self._exe("examples/med_ops_tui/tui_app.sal", release=True),
                ("SALUS MED.OPS TUI", "notice=READY"),
                (),
                quit_bytes=b"\x03",
            )

    def test_hybrid_tui_cli_and_pty_e2e(self):
        target = "examples/hybrid_tui/main.sal"
        debug_exe = self._build_one("hybrid-dbg", target, (), False)
        release_exe = self._exe(target, release=True)
        for release, exe in ((False, debug_exe), (True, release_exe)):
            with self.subTest(release=release, kind="cli-positional-and-note"):
                self.assertEqual(
                    self._run_exe(exe, args=("production", "--note", "hotfix")),
                    (0, "deploy target=production note=hotfix mode=cli\n", ""),
                )
            with self.subTest(release=release, kind="cli-short-flag"):
                self.assertEqual(
                    self._run_exe(exe, args=("preview", "-n", "canary")),
                    (0, "deploy target=preview note=canary mode=cli\n", ""),
                )
            with self.subTest(release=release, kind="non-tty-default"):
                self.assertEqual(
                    self._run_exe(exe),
                    (0, "deploy target=staging note=default mode=cli\n", ""),
                )

        exe = self._exe(target, release=True)
        with self.subTest(kind="pty-no-tui-flag"):
            master_fd, slave_fd = pty.openpty()
            proc = None
            out = bytearray()
            try:
                proc = subprocess.Popen(
                    [str(exe), "--no-tui"], cwd=ROOT, stdin=slave_fd, stdout=slave_fd, stderr=slave_fd,
                    close_fds=True, env=self.env,
                )
                os.close(slave_fd)
                slave_fd = -1
                self._drain_until(master_fd, out, b"deploy target=staging note=default mode=cli", 0)
                rc = proc.wait(timeout=5)
                self.assertEqual(rc, 0)
                self.assertNotIn(b"\x1b[?1049h", bytes(out))
            finally:
                if slave_fd >= 0:
                    os.close(slave_fd)
                os.close(master_fd)
                if proc is not None and proc.poll() is None:
                    proc.kill()
                    proc.wait(timeout=3)

        with self.subTest(kind="pty-interactive-commit"):
            raw, normal, titles = self._run_pty_tui(
                exe,
                ("SALUS HYBRID DEPLOY TUI", "> staging", "pane=Target", "[Tab] Note"),
                (
                    (b"\x1b[F", ("> preview", "Target : preview")),
                    (b"\x1b[H", ("> staging", "Target : staging")),
                    (b"\x1b[B", ("> production", "Target : production")),
                    (b"\t", ("pane=Note", "[Type] Note")),
                    (b"\x1b[3~\x1b[15~\x1b[1;5Cv2", ("note=v2", "100% note=v2")),
                    ((28, 92), ("92x28", "deploy target=production note=v2 mode=tui")),
                ),
                quit_bytes=b"\r",
            )
            self.assertIn("salus deploy", titles)
            self.assertIn("deploy target=production note=v2 mode=tui", normal.replace("\r\n", "\n"))
            self.assertIn(b"\x1b[?1049l", raw)

        with self.subTest(kind="pty-utf8-hangul-note"):
            _, normal, _ = self._run_pty_tui(
                exe,
                ("SALUS HYBRID DEPLOY TUI", "> staging", "pane=Target"),
                (
                    (b"\t", ("pane=Note", "[Type] Note")),
                    ("한".encode("utf-8") + b"1", ("note=한1", "100% note=한1", "deploy target=staging note=한1 mode=tui")),
                ),
                quit_bytes=b"\r",
            )
            self.assertIn("deploy target=staging note=한1 mode=tui", normal.replace("\r\n", "\n"))

        for cancel_name, cancel_key in (("esc", b"\x1b"), ("ctrl-c", b"\x03")):
            with self.subTest(kind=f"pty-cancel-{cancel_name}"):
                _, normal, _ = self._run_pty_tui(
                    exe,
                    ("SALUS HYBRID DEPLOY TUI", "> staging"),
                    (),
                    quit_bytes=cancel_key,
                )
                self.assertIn("deploy cancelled mode=tui", normal.replace("\r\n", "\n"))

        base_env = {
            k: v for k, v in self.env.items()
            if k not in ("NO_COLOR", "TERM", "COLORTERM", "TERM_PROGRAM", "TMUX", "SSH_TTY")
        }

        with self.subTest(kind="pty-no-color"):
            raw, _, _ = self._run_pty_tui(
                exe,
                ("SALUS HYBRID DEPLOY TUI", "> staging"),
                (),
                quit_bytes=b"q",
                env={**base_env, "TERM": "xterm-256color", "COLORTERM": "truecolor", "NO_COLOR": "1"},
            )
            alt_body = raw.split(b"\x1b[?1049h", 1)[1].split(b"\x1b[0m\x1b[?25h\x1b[?1049l", 1)[0]
            self.assertIsNone(re.search(rb"\x1b\[[0-9;]*m", alt_body))

        with self.subTest(kind="pty-term-dumb-ascii"):
            raw, _, _ = self._run_pty_tui(
                exe,
                ("SALUS HYBRID DEPLOY TUI", "+- Deploy Target -", "+- Release Summary", "[="),
                (),
                quit_bytes=b"q",
                env={**base_env, "TERM": "dumb"},
            )
            alt_body = raw.split(b"\x1b[?1049h", 1)[1].split(b"\x1b[0m\x1b[?25h\x1b[?1049l", 1)[0]
            self.assertNotIn(b"\x1b[?2026h", raw)
            self.assertIsNone(re.search(rb"\x1b\[[0-9;]*m", alt_body))
            self.assertIn(b"+- Deploy Target -", alt_body)

        with self.subTest(kind="pty-wezterm-sync-and-compact"):
            raw, _, _ = self._run_pty_tui(
                exe,
                ("SALUS HYBRID DEPLOY TUI", "> staging"),
                (((18, 48), ("48x18", "Deploy Target", "Release Summary")),),
                quit_bytes=b"q",
                env={**base_env, "TERM": "xterm-256color", "COLORTERM": "truecolor", "TERM_PROGRAM": "WezTerm"},
            )
            self.assertIn(b"\x1b[?2026h", raw)
            self.assertIn(b"\x1b[?2026l", raw)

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

    def test_dicom_store_scp_idempotent_conflict_restart_and_uid_rejection_e2e(self):
        work = self.dir / "dicom_store_hardening"
        store_dir = work / "store"
        store_dir.mkdir(parents=True, exist_ok=True)
        ct_orig = work / "ct_orig.dcm"
        ct_conflict = work / "ct_conflict.dcm"

        ct_res = self._run_exe(
            self._exe("examples/dicom/ct_fixture.sal", release=True),
            stdin=f"{ct_orig}\nexplicit\n".encode("utf-8"),
        )
        self.assertEqual(ct_res, (0, "fixture written\n", ""))
        orig_bytes = ct_orig.read_bytes()
        # Flip the last pixel byte while preserving the SOP Instance UID.
        ct_conflict.write_bytes(orig_bytes[:-1] + bytes([(orig_bytes[-1] + 1) & 0xFF]))

        store_scp = self._exe("examples/dicom/store_scp.sal", release=True)
        store_scu = self._exe("examples/dicom/store_scu.sal", release=True)
        stored_file = store_dir / f"{SYNTHETIC_CT_UID}.dcm"

        def run_scu_against_restarted_scp(input_file: Path, expected_status: int) -> None:
            scp_proc, port = self._start_ready_server(store_scp, stdin_text=f"{store_dir}\n")
            try:
                scu_res = self._run_exe(store_scu, stdin=f"{port}\nSALUS\n{input_file}\n".encode("utf-8"))
            except Exception:
                self._abort_proc(scp_proc)
                raise
            scp_res = self._finish_server(scp_proc)
            self.assertEqual(scu_res, (0, f"status {expected_status} id 51966 released\n", ""))
            self.assertEqual(scp_res, (0, "released\n", ""))

        # 1. Initial C-STORE persists file; identical retry after SCP restart returns 0x0000;
        #    conflicting payload after SCP restart returns 0xC211 (49681) and preserves original bytes.
        run_scu_against_restarted_scp(ct_orig, 0)
        self.assertTrue(stored_file.is_file())
        self.assertEqual(stored_file.read_bytes(), orig_bytes)
        run_scu_against_restarted_scp(ct_orig, 0)
        self.assertEqual(stored_file.read_bytes(), orig_bytes)
        run_scu_against_restarted_scp(ct_conflict, 0xC211)
        self.assertEqual(stored_file.read_bytes(), orig_bytes)

        # 2. Invalid / path-traversal AffectedSOPInstanceUID in C-STORE-RQ aborts without writing files.
        ct_sop = b"1.2.840.10008.5.1.4.1.1.2"
        explicit_ts = b"1.2.840.10008.1.2.1"
        app_ctx = b"1.2.840.10008.3.1.1.1"
        impl_uid = b"2.25.251823734814795433188356063467571808538"

        def pdu(kind: int, body: bytes) -> bytes:
            return struct.pack(">BBi", kind, 0, len(body)) + body

        def sub_item(kind: int, body: bytes) -> bytes:
            return struct.pack(">BBH", kind, 0, len(body)) + body

        assoc_rq = pdu(
            1,
            struct.pack(">H2x16s16s32x", 1, b"SALUS".ljust(16), b"RAW_SCU".ljust(16))
            + sub_item(16, app_ctx)
            + sub_item(32, bytes((1, 0, 0, 0)) + sub_item(48, ct_sop) + sub_item(64, explicit_ts))
            + sub_item(80, sub_item(81, struct.pack(">I", 16384)) + sub_item(82, impl_uid)),
        )

        for bad_uid in (b"../1.2", b"1.2.03", b"1..2"):
            with self.subTest(bad_uid=bad_uid):
                padded_uid = bad_uid + (b"\x00" if len(bad_uid) % 2 else b"")
                padded_cls = ct_sop + (b"\x00" if len(ct_sop) % 2 else b"")
                elements = b"".join(
                    struct.pack("<HHI", 0, tag, len(val)) + val
                    for tag, val in (
                        (2, padded_cls),
                        (0x100, struct.pack("<H", 1)),
                        (0x110, struct.pack("<H", 9)),
                        (0x700, struct.pack("<H", 0)),
                        (0x800, struct.pack("<H", 0)),
                        (0x1000, padded_uid),
                    )
                )
                cmd_bytes = struct.pack("<HHII", 0, 0, 4, len(elements)) + elements
                p_data = pdu(4, struct.pack(">IBB", len(cmd_bytes) + 2, 1, 3) + cmd_bytes)

                scp_proc, port = self._start_ready_server(store_scp, stdin_text=f"{store_dir}\n")
                try:
                    with socket.create_connection(("127.0.0.1", port), timeout=5.0) as peer:
                        peer.sendall(assoc_rq)
                        hdr = peer.recv(6)
                        self.assertEqual(len(hdr), 6)
                        kind, _, length = struct.unpack(">BBI", hdr)
                        self.assertEqual(kind, 2)
                        rest = bytearray()
                        while len(rest) < length:
                            chunk = peer.recv(length - len(rest))
                            if not chunk:
                                break
                            rest.extend(chunk)
                        peer.sendall(p_data)
                        abort_hdr = peer.recv(6)
                        self.assertEqual(abort_hdr[0], 7)
                except Exception:
                    self._abort_proc(scp_proc)
                    raise
                scp_res = self._finish_server(scp_proc)
                self.assertEqual(scp_res, (0, "protocol-error\n", ""))
                self.assertEqual(sorted(p.name for p in store_dir.iterdir()), [f"{SYNTHETIC_CT_UID}.dcm"])
                self.assertFalse((work / "1.2").exists())

    @staticmethod
    def _generate_mtls_certs(cert_dir: Path) -> dict[str, str] | None:
        openssl = shutil.which("openssl")
        if not openssl:
            return None
        cert_dir.mkdir(parents=True, exist_ok=True)
        ext_cfg = cert_dir / "server_ext.cnf"
        ext_cfg.write_text(
            "[v3_req]\n"
            "subjectAltName = IP:127.0.0.1,IP:::1,DNS:localhost\n"
            "extendedKeyUsage = serverAuth\n",
            encoding="utf-8",
        )
        cli_ext = cert_dir / "client_ext.cnf"
        cli_ext.write_text(
            "[v3_req]\n"
            "extendedKeyUsage = clientAuth\n",
            encoding="utf-8",
        )

        def run_ossl(*args: str) -> None:
            res = subprocess.run([openssl, *args], cwd=cert_dir, capture_output=True, text=True, timeout=30)
            if res.returncode != 0:
                raise RuntimeError(f"openssl {' '.join(args)} failed:\n{res.stderr}")

        run_ossl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
                 "-subj", "/CN=SalusGatewayCA", "-keyout", "ca.key", "-out", "ca.pem")
        run_ossl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
                 "-subj", "/CN=UntrustedGatewayCA", "-keyout", "bad_ca.key", "-out", "bad_ca.pem")
        run_ossl("req", "-newkey", "rsa:2048", "-nodes",
                 "-subj", "/CN=127.0.0.1", "-keyout", "server.key", "-out", "server.csr")
        run_ossl("x509", "-req", "-in", "server.csr", "-CA", "ca.pem", "-CAkey", "ca.key",
                 "-CAcreateserial", "-out", "server.pem", "-days", "1",
                 "-extfile", str(ext_cfg), "-extensions", "v3_req")
        run_ossl("req", "-newkey", "rsa:2048", "-nodes",
                 "-subj", "/CN=SalusGatewayClient", "-keyout", "client.key", "-out", "client.csr")
        run_ossl("x509", "-req", "-in", "client.csr", "-CA", "ca.pem", "-CAkey", "ca.key",
                 "-CAcreateserial", "-out", "client.pem", "-days", "1",
                 "-extfile", str(cli_ext), "-extensions", "v3_req")
        return {
            "ca": str(cert_dir / "ca.pem"),
            "bad_ca": str(cert_dir / "bad_ca.pem"),
            "server_cert": str(cert_dir / "server.pem"),
            "server_key": str(cert_dir / "server.key"),
            "client_cert": str(cert_dir / "client.pem"),
            "client_key": str(cert_dir / "client.key"),
        }

    @staticmethod
    def _wait_port_file(port_file: Path, proc: subprocess.Popen[bytes], timeout: float = 10.0) -> int:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if proc.poll() is not None:
                out_b, err_b = proc.communicate(timeout=3)
                raise AssertionError(
                    f"hospital gateway exited early ({proc.returncode}): "
                    f"stdout={out_b.decode('utf-8', errors='replace')!r} "
                    f"stderr={err_b.decode('utf-8', errors='replace')!r}"
                )
            if port_file.is_file():
                text_val = port_file.read_text(encoding="utf-8").strip()
                if text_val.isdigit() and int(text_val) > 0:
                    return int(text_val)
            time.sleep(0.02)
        raise TimeoutError(f"timed out waiting for port file {port_file}")

    def test_hospital_gateway_mtls_sqlite_audit_e2e(self):
        hl7_payload = (
            "MSH|^~\\&|HIS|HOSP|GW|CLINIC|20261218090000||ADT^A01|MSG-GW-E2E-1|P|2.5.1\r"
            "PID|1||MRN-SECRET-9001||HONG^GILDONG||19850412|M"
        )
        idem_key = "3:HIS|7:ADT^A01|12:MSG-GW-E2E-1"
        phi_tokens = ("MRN-SECRET-9001", "HONG", "GILDONG")
        mrn_key = "salus-e2e-mrn-hmac-key-0001"
        mrn_key_alt = "salus-e2e-mrn-hmac-key-0002"
        canonical_mrn = b"salus-gw-mrn-v1|15:MRN-SECRET-9001|0:"
        expected_fhir_id = "pat-" + hmac.new(mrn_key.encode("utf-8"), canonical_mrn, hashlib.sha256).hexdigest()[:32]
        expected_alt_id = "pat-" + hmac.new(mrn_key_alt.encode("utf-8"), canonical_mrn, hashlib.sha256).hexdigest()[:32]
        self.assertNotEqual(expected_fhir_id, expected_alt_id)

        for release in (False, True):
            tag = "release" if release else "debug"
            with self.subTest(mode=tag):
                work = self.dir / f"hospital_gw_{tag}"
                certs = self._generate_mtls_certs(work / "certs")
                if certs is None:
                    self.skipTest("openssl CLI required for mTLS E2E")
                db_path = work / "gateway.db"
                audit_path = work / "gateway.audit"
                port_file = work / "port.txt"
                gw_env = {**self.env, "SALUS_GW_MRN_KEY": mrn_key}

                srv_exe = self._exe("examples/hospital_gateway/gateway_server.sal", release=release)
                cli_exe = self._exe("examples/hospital_gateway/gateway_client.sal", release=release)

                srv_proc = subprocess.Popen(
                    [
                        str(srv_exe), "serve", certs["server_cert"], certs["server_key"], certs["ca"],
                        str(db_path), str(audit_path), str(port_file),
                    ],
                    cwd=ROOT, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                    env=gw_env,
                )
                try:
                    port = self._wait_port_file(port_file, srv_proc)
                    cli_res = self._run_exe(
                        cli_exe,
                        args=(
                            str(port), certs["ca"], certs["bad_ca"], certs["client_cert"], certs["client_key"],
                            hl7_payload,
                        ),
                    )
                except Exception:
                    self._abort_proc(srv_proc)
                    raise
                srv_res = self._finish_server(srv_proc)

                self.assertEqual(cli_res[0], 0, cli_res)
                self.assertEqual(cli_res[2], "", cli_res)
                self.assertIn("tls-rejected\n", cli_res[1])
                cli_match = re.search(r"client-ok status=201 sha256=([0-9a-f]{64})\n", cli_res[1])
                self.assertIsNotNone(cli_match, cli_res[1])
                digest = cli_match.group(1)

                self.assertEqual(srv_res[0], 0, srv_res)
                self.assertIn(f"server-ok proto=TLSv1.3 fhir_id={expected_fhir_id} sha256={digest}\n", srv_res[1])
                self.assertIn(f"audit:gw.ingest ctrl=MSG-GW-E2E-1 type=ADT^A01 fhir_id={expected_fhir_id}\n", srv_res[2])

                audit_bytes = audit_path.read_bytes()
                db_bytes = db_path.read_bytes()
                wal_path = Path(str(db_path) + "-wal")
                wal_bytes = wal_path.read_bytes() if wal_path.is_file() else b""
                for tok in phi_tokens:
                    self.assertNotIn(tok, cli_res[1])
                    self.assertNotIn(tok, cli_res[2])
                    self.assertNotIn(tok, srv_res[1])
                    self.assertNotIn(tok, srv_res[2])
                    self.assertNotIn(tok.encode("utf-8"), audit_bytes)
                    self.assertNotIn(tok.encode("utf-8"), db_bytes)
                    self.assertNotIn(tok.encode("utf-8"), wal_bytes)

                rec_ok = self._run_exe(srv_exe, args=("recover", str(db_path), str(audit_path), idem_key))
                self.assertEqual(rec_ok[0], 0, rec_ok)
                self.assertEqual(
                    rec_ok[1],
                    f"recover state=done done=1 pending=0 sha256={digest} chain=ok chain_rc=0\n",
                )

                # Replay with identical idempotency key must refuse overwriting committed journal/KV
                port_file2 = work / "port2.txt"
                srv_proc2 = subprocess.Popen(
                    [
                        str(srv_exe), "serve", certs["server_cert"], certs["server_key"], certs["ca"],
                        str(db_path), str(audit_path), str(port_file2),
                    ],
                    cwd=ROOT, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                    env=gw_env,
                )
                try:
                    port2 = self._wait_port_file(port_file2, srv_proc2)
                    dup_res = self._run_exe(
                        cli_exe,
                        args=(
                            str(port2), certs["ca"], certs["bad_ca"], certs["client_cert"], certs["client_key"],
                            hl7_payload,
                        ),
                    )
                except Exception:
                    self._abort_proc(srv_proc2)
                    raise
                srv_res2 = self._finish_server(srv_proc2)
                self.assertEqual(dup_res[0], 0, dup_res)
                self.assertIn("tls-rejected\nclient-err bad-response status=409\n", dup_res[1])
                self.assertEqual(srv_res2[0], 0, srv_res2)
                self.assertIn("server-err duplicate-idempotency-key\n", srv_res2[1])
                rec_after_dup = self._run_exe(srv_exe, args=("recover", str(db_path), str(audit_path), idem_key))
                self.assertEqual(
                    rec_after_dup[1],
                    f"recover state=done done=1 pending=0 sha256={digest} chain=ok chain_rc=0\n",
                )

                tampered = bytearray(audit_bytes)
                self.assertGreater(len(tampered), 16)
                tampered[len(tampered) // 2] ^= 0x01
                audit_path.write_bytes(bytes(tampered))
                rec_bad = self._run_exe(srv_exe, args=("recover", str(db_path), str(audit_path), idem_key))
                self.assertEqual(rec_bad[0], 0, rec_bad)
                self.assertEqual(rec_bad[2], "", rec_bad)
                self.assertEqual(
                    rec_bad[1],
                    f"recover state=done done=1 pending=0 sha256={digest} chain=tampered chain_rc=-4\n",
                )

                if release:
                    # Different MRN HMAC key produces a distinct pseudonym for the exact same patient MRN
                    port_file_alt = work / "port_alt.txt"
                    srv_alt = subprocess.Popen(
                        [
                            str(srv_exe), "serve", certs["server_cert"], certs["server_key"], certs["ca"],
                            str(work / "alt.db"), str(work / "alt.audit"), str(port_file_alt),
                        ],
                        cwd=ROOT, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                        env={**self.env, "SALUS_GW_MRN_KEY": mrn_key_alt},
                    )
                    try:
                        port_alt = self._wait_port_file(port_file_alt, srv_alt)
                        alt_cli = self._run_exe(
                            cli_exe,
                            args=(str(port_alt), certs["ca"], "-", certs["client_cert"], certs["client_key"], hl7_payload),
                        )
                    except Exception:
                        self._abort_proc(srv_alt)
                        raise
                    alt_srv = self._finish_server(srv_alt)
                    self.assertIn("client-ok status=201 ", alt_cli[1])
                    self.assertIn(f"fhir_id={expected_alt_id} ", alt_srv[1])

                    # Missing/weak MRN key and CLI-passed secrets fail closed
                    no_key_res = self._run_exe(
                        srv_exe,
                        args=("serve", certs["server_cert"], certs["server_key"], certs["ca"],
                              str(work / "nk.db"), str(work / "nk.audit"), str(work / "nk_port.txt")),
                    )
                    self.assertEqual(no_key_res[1], "server-err missing-mrn-key\n")
                    weak_key_res = self._run_exe(
                        srv_exe,
                        args=("serve", certs["server_cert"], certs["server_key"], certs["ca"],
                              str(work / "wk.db"), str(work / "wk.audit"), str(work / "wk_port.txt")),
                        extra_env={"SALUS_GW_MRN_KEY": "too-short"},
                    )
                    self.assertEqual(weak_key_res[1], "server-err missing-mrn-key\n")
                    cli_secret_srv = self._run_exe(
                        srv_exe,
                        args=("serve", certs["server_cert"], certs["server_key"], certs["ca"],
                              str(work / "cs.db"), str(work / "cs.audit"), str(work / "cs_port.txt"),
                              "1", str(work / "ckpt"), "extra-secret-arg"),
                        extra_env={"SALUS_GW_MRN_KEY": mrn_key},
                    )
                    self.assertEqual(cli_secret_srv[1], "server-err usage\n")
                    cli_secret_cli = self._run_exe(
                        cli_exe,
                        args=("12345", certs["ca"], "-", certs["client_cert"], certs["client_key"],
                              hl7_payload, "secret-token-on-cli"),
                    )
                    self.assertEqual(cli_secret_cli[1], "client-err usage\n")

        with self.subTest("multi-request-bearer-checkpoint-pending-recovery"):
            work = self.dir / "hospital_gw_multi"
            certs = self._generate_mtls_certs(work / "certs")
            if certs is None:
                self.skipTest("openssl CLI required for mTLS E2E")
            db_path = work / "gateway.db"
            audit_path = work / "gateway.audit"
            ckpt_path = work / "gateway.ckpt"
            port_file = work / "port.txt"
            mrn_key_file = work / "mrn.key"
            bearer_file = work / "bearer.tok"
            hmac_file = work / "hmac.key"
            bearer = "tok-gw-alpha-503"
            hmac_key = "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff"
            mrn_key_file.write_text(f"{mrn_key}\n", encoding="utf-8")
            bearer_file.write_text(f"{bearer}\n", encoding="utf-8")
            hmac_file.write_text(f"{hmac_key}\n", encoding="utf-8")
            for p in (mrn_key_file, bearer_file, hmac_file):
                os.chmod(p, 0o600)
            srv_env = {
                **self.env,
                "SALUS_GW_MRN_KEY_FILE": str(mrn_key_file),
                "SALUS_GW_BEARER_TOKEN_FILE": str(bearer_file),
                "SALUS_GW_HMAC_KEY_FILE": str(hmac_file),
            }
            hl7_2 = (
                "MSH|^~\\&|HIS|HOSP|GW|CLINIC|20261220090000||ORM^O01|MSG-GW-E2E-2|P|2.5.1\r"
                "PID|1||MRN-SECRET-9002||LEE^SUJIN||19900105|F"
            )
            phi_all = phi_tokens + ("MRN-SECRET-9002", "LEE", "SUJIN")

            srv_exe = self._exe("examples/hospital_gateway/gateway_server.sal", release=True)
            cli_exe = self._exe("examples/hospital_gateway/gateway_client.sal", release=True)

            srv_proc = subprocess.Popen(
                [
                    str(srv_exe), "serve", certs["server_cert"], certs["server_key"], certs["ca"],
                    str(db_path), str(audit_path), str(port_file),
                    "7", str(ckpt_path),
                ],
                cwd=ROOT, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                env=srv_env,
            )
            try:
                port = self._wait_port_file(port_file, srv_proc)
                res_health = self._run_exe(
                    cli_exe,
                    args=(str(port), certs["ca"], "-", certs["client_cert"], certs["client_key"], "@health"),
                )
                res_unauth = self._run_exe(
                    cli_exe,
                    args=(str(port), certs["ca"], "-", certs["client_cert"], certs["client_key"], hl7_payload),
                )
                res_bad_same_len = self._run_exe(
                    cli_exe,
                    args=(str(port), certs["ca"], "-", certs["client_cert"], certs["client_key"], hl7_payload, "--ext"),
                    extra_env={"SALUS_GW_BEARER_TOKEN": "tok-gw-alpha-504"},
                )
                res_bad_diff_len = self._run_exe(
                    cli_exe,
                    args=(str(port), certs["ca"], "-", certs["client_cert"], certs["client_key"], hl7_payload, "--ext"),
                    extra_env={"SALUS_GW_BEARER_TOKEN": "short"},
                )
                res_ok1 = self._run_exe(
                    cli_exe,
                    args=(
                        str(port), certs["ca"], certs["bad_ca"], certs["client_cert"], certs["client_key"],
                        hl7_payload, "--ext",
                    ),
                    extra_env={"SALUS_GW_BEARER_TOKEN_FILE": str(bearer_file)},
                )
                res_dup = self._run_exe(
                    cli_exe,
                    args=(str(port), certs["ca"], "-", certs["client_cert"], certs["client_key"], hl7_payload, "--ext"),
                    extra_env={"SALUS_GW_BEARER_TOKEN": bearer},
                )
                res_ok2 = self._run_exe(
                    cli_exe,
                    args=(str(port), certs["ca"], "-", certs["client_cert"], certs["client_key"], hl7_2, "--ext"),
                    extra_env={"SALUS_GW_BEARER_TOKEN_FILE": str(bearer_file)},
                )
            except Exception:
                self._abort_proc(srv_proc)
                raise
            srv_res = self._finish_server(srv_proc)

            self.assertEqual(res_health[0], 0, res_health)
            self.assertIn('client-health status=200 body={"status":"ok"}\n', res_health[1])
            self.assertEqual(res_unauth, (0, "client-err bad-response status=401\n", ""))
            self.assertEqual(res_bad_same_len, (0, "client-err bad-response status=401\n", ""))
            self.assertEqual(res_bad_diff_len, (0, "client-err bad-response status=401\n", ""))
            self.assertIn("tls-rejected\n", res_ok1[1])
            m1 = re.search(
                r'client-ok status=201 sha256=([0-9a-f]{64}) location=/fhir/Patient/(pat-[0-9a-f]{32}) etag=W/"([0-9a-f]{64})"\n',
                res_ok1[1],
            )
            self.assertIsNotNone(m1, res_ok1[1])
            self.assertEqual(m1.group(2), expected_fhir_id)
            digest1 = m1.group(1)
            self.assertEqual(digest1, m1.group(3))
            self.assertEqual(res_dup, (0, "client-err bad-response status=409\n", ""))
            self.assertEqual(res_ok2[0], 0, res_ok2)
            m2 = re.search(
                r'client-ok status=201 sha256=([0-9a-f]{64}) location=/fhir/Patient/(pat-[0-9a-f]{32}) etag=W/"([0-9a-f]{64})"\n',
                res_ok2[1],
            )
            self.assertIsNotNone(m2, res_ok2[1])
            self.assertEqual(srv_res[0], 0, srv_res)
            self.assertIn("server-health-ok\n", srv_res[1])
            self.assertEqual(srv_res[1].count("server-auth-rejected\n"), 3)
            self.assertIn("server-err duplicate-idempotency-key\n", srv_res[1])
            self.assertIn(f"server-ok proto=TLSv1.3 fhir_id={m1.group(2)} sha256={digest1}\n", srv_res[1])
            self.assertIn(f"server-ok proto=TLSv1.3 fhir_id={m2.group(2)} sha256={m2.group(1)}\n", srv_res[1])

            audit_bytes = audit_path.read_bytes()
            db_bytes = db_path.read_bytes()
            wal_path = Path(str(db_path) + "-wal")
            wal_bytes = wal_path.read_bytes() if wal_path.is_file() else b""
            ckpt_bytes = ckpt_path.read_bytes()
            for tok in phi_all:
                self.assertNotIn(tok, srv_res[1])
                self.assertNotIn(tok, srv_res[2])
                self.assertNotIn(tok.encode("utf-8"), audit_bytes)
                self.assertNotIn(tok.encode("utf-8"), db_bytes)
                self.assertNotIn(tok.encode("utf-8"), wal_bytes)
                self.assertNotIn(tok.encode("utf-8"), ckpt_bytes)

            rec_ckpt_ok = self._run_exe(
                srv_exe,
                args=("recover", str(db_path), str(audit_path), idem_key, str(ckpt_path)),
                extra_env={"SALUS_GW_HMAC_KEY_FILE": str(hmac_file)},
            )
            self.assertEqual(
                rec_ckpt_ok,
                (0, f"recover state=done done=2 pending=0 sha256={digest1} chain=ok chain_rc=0\n", ""),
            )

            # CL-54 pre-checkpoint tail truncation detection: keep magic header + line 1 while checkpoint covers lines 1..2
            lines = audit_path.read_text(encoding="utf-8").splitlines(keepends=True)
            self.assertEqual(len(lines), 3)
            audit_path.write_text("".join(lines[:2]), encoding="utf-8")
            rec_trunc = self._run_exe(
                srv_exe,
                args=("recover", str(db_path), str(audit_path), idem_key, str(ckpt_path)),
                extra_env={"SALUS_GW_HMAC_KEY_FILE": str(hmac_file)},
            )
            self.assertEqual(rec_trunc[0], 0, rec_trunc)
            self.assertIn("chain=tampered ", rec_trunc[1])
            audit_path.write_bytes(audit_bytes)

            # Seed an unknown-key crash-interrupted PENDING row directly into workflow_journal and recover it
            seed_key = "3:HIS|7:ADT^A04|11:MSG-CRASH-1"
            seed_payload = '{"resourceType":"Patient","id":"pat-crash-1"}'
            seed_sha = hashlib.sha256(seed_payload.encode("utf-8")).hexdigest()
            conn = sqlite3.connect(str(db_path))
            try:
                conn.execute(
                    "INSERT INTO workflow_journal (idempotency_key, payload, state, ts) VALUES (?, ?, 1, ?);",
                    (seed_key, seed_payload, 1734600000000),
                )
                conn.commit()
            finally:
                conn.close()

            pend_rec = self._run_exe(
                srv_exe,
                args=("recover-pending", str(db_path), str(audit_path), str(ckpt_path)),
                extra_env={"SALUS_GW_HMAC_KEY_FILE": str(hmac_file)},
            )
            self.assertEqual(
                pend_rec,
                (0, "recover-pending recovered=1 done=3 pending=0 chain=ok chain_rc=0\n", ""),
            )
            rec_seeded = self._run_exe(
                srv_exe,
                args=("recover", str(db_path), str(audit_path), seed_key, str(ckpt_path)),
                extra_env={"SALUS_GW_HMAC_KEY_FILE": str(hmac_file)},
            )
            self.assertEqual(
                rec_seeded,
                (0, f"recover state=done done=3 pending=0 sha256={seed_sha} chain=ok chain_rc=0\n", ""),
            )

        with self.subTest("db-rollback-and-outbox-atomicity"):
            work = self.dir / "hospital_gw_atomicity"
            certs = self._generate_mtls_certs(work / "certs")
            if certs is None:
                self.skipTest("openssl CLI required for mTLS E2E")
            srv_exe = self._exe("examples/hospital_gateway/gateway_server.sal", release=True)
            cli_exe = self._exe("examples/hospital_gateway/gateway_client.sal", release=True)
            atom_env = {**self.env, "SALUS_GW_MRN_KEY": mrn_key}

            # A. SQLite WAL rollback before commit must leave zero bogus audit log entries
            rb_db = work / "rb.db"
            rb_audit = work / "rb.audit"
            rb_port_file = work / "rb_port.txt"
            conn = sqlite3.connect(str(rb_db))
            try:
                conn.executescript(
                    "PRAGMA journal_mode=WAL;"
                    "CREATE TABLE IF NOT EXISTS kv_journal (k TEXT PRIMARY KEY NOT NULL, v TEXT NOT NULL, ts INTEGER NOT NULL);"
                    "CREATE TABLE IF NOT EXISTS workflow_journal (idempotency_key TEXT PRIMARY KEY NOT NULL, payload TEXT NOT NULL, state INTEGER NOT NULL, ts INTEGER NOT NULL);"
                    "CREATE TRIGGER abort_kv_insert BEFORE INSERT ON kv_journal BEGIN SELECT RAISE(ABORT, 'simulated-tx-failure'); END;"
                )
                conn.commit()
            finally:
                conn.close()

            rb_srv = subprocess.Popen(
                [
                    str(srv_exe), "serve", certs["server_cert"], certs["server_key"], certs["ca"],
                    str(rb_db), str(rb_audit), str(rb_port_file),
                ],
                cwd=ROOT, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                env=atom_env,
            )
            try:
                rb_port = self._wait_port_file(rb_port_file, rb_srv)
                rb_cli = self._run_exe(
                    cli_exe,
                    args=(str(rb_port), certs["ca"], "-", certs["client_cert"], certs["client_key"], hl7_payload),
                )
            except Exception:
                self._abort_proc(rb_srv)
                raise
            rb_srv_res = self._finish_server(rb_srv)
            self.assertEqual(rb_cli, (0, "client-err bad-response status=500\n", ""))
            self.assertIn("server-err put op=put ", rb_srv_res[1])
            self.assertFalse(rb_audit.exists(), "failed SQLite transaction must not write audit entries")
            rb_rec = self._run_exe(srv_exe, args=("recover", str(rb_db), str(work / "missing.audit"), idem_key))
            self.assertIn("recover state=missing done=0 pending=0 sha256=MISSING ", rb_rec[1])

            # B. Audit write failure after Tx1 commit leaves journal PENDING (not DONE) for recover-pending
            out_db = work / "outbox.db"
            blocked_audit_dir = work / "audit_is_dir"
            blocked_audit_dir.mkdir(parents=True, exist_ok=True)
            out_port_file = work / "out_port.txt"
            out_srv = subprocess.Popen(
                [
                    str(srv_exe), "serve", certs["server_cert"], certs["server_key"], certs["ca"],
                    str(out_db), str(blocked_audit_dir), str(out_port_file),
                ],
                cwd=ROOT, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                env=atom_env,
            )
            try:
                out_port = self._wait_port_file(out_port_file, out_srv)
                out_cli = self._run_exe(
                    cli_exe,
                    args=(str(out_port), certs["ca"], "-", certs["client_cert"], certs["client_key"], hl7_payload),
                )
            except Exception:
                self._abort_proc(out_srv)
                raise
            out_srv_res = self._finish_server(out_srv)
            self.assertEqual(out_cli, (0, "client-err bad-response status=500\n", ""))
            self.assertIn("server-err audit-", out_srv_res[1])
            out_audit = work / "outbox_recovered.audit"
            rec_before = self._run_exe(srv_exe, args=("recover", str(out_db), str(out_audit), idem_key))
            self.assertIn("recover state=pending done=0 pending=1 ", rec_before[1])
            rec_pend = self._run_exe(srv_exe, args=("recover-pending", str(out_db), str(out_audit)))
            self.assertEqual(
                rec_pend,
                (0, "recover-pending recovered=1 done=1 pending=0 chain=ok chain_rc=0\n", ""),
            )
            rec_after = self._run_exe(srv_exe, args=("recover", str(out_db), str(out_audit), idem_key))
            self.assertIn("recover state=done done=1 pending=0 ", rec_after[1])
            self.assertIn(" chain=ok chain_rc=0\n", rec_after[1])

    def test_dicom_deid_part10_cli_e2e(self):
        work = self.dir / "dicom_deid_cli"
        work.mkdir(exist_ok=True)
        in_dcm = work / "ct_in.dcm"
        ct_res = self._run_exe(
            self._exe("examples/dicom/ct_fixture.sal", release=True),
            stdin=f"{in_dcm}\nexplicit\n".encode("utf-8"),
        )
        self.assertEqual(ct_res, (0, "fixture written\n", ""))
        raw_in = in_dcm.read_bytes()
        for phi_bytes in (b"SYNTHETIC^CT", b"SALUS_SYNTHETIC", b"20260101"):
            self.assertIn(phi_bytes, raw_in)

        bad_in = work / "not_dicom.bin"
        bad_in.write_bytes(b"NOT_A_DICOM_FILE_PAYLOAD")

        for release in (False, True):
            tag = "release" if release else "debug"
            with self.subTest(mode=tag):
                deid_exe = self._exe("examples/dicom_deid/deid_cli.sal", release=release)
                out_dcm = work / f"ct_deid_{tag}.dcm"
                res = self._run_exe(deid_exe, args=(str(in_dcm), str(out_dcm)))
                self.assertEqual(res, (0, "deid-ok modality=CT deid=YES method=PS3.15-Basic-Profile\n", ""))
                self.assertTrue(out_dcm.is_file())
                raw_out = out_dcm.read_bytes()
                for phi_bytes in (b"SYNTHETIC^CT", b"SALUS_SYNTHETIC", b"20260101"):
                    self.assertNotIn(phi_bytes, raw_out)
                self.assertIn(b"ANONYMIZED", raw_out)
                self.assertIn(b"PS3.15-Basic-Profile", raw_out)

                bad_out = work / f"bad_out_{tag}.dcm"
                bad_res = self._run_exe(deid_exe, args=(str(bad_in), str(bad_out)))
                self.assertEqual(bad_res[0], 0, bad_res)
                self.assertEqual(bad_res[2], "", bad_res)
                self.assertTrue(bad_res[1].startswith("deid-err op=read_part10 "), bad_res[1])
                self.assertFalse(bad_out.exists())

    def test_dicom_stgcmt_journal_recovery_e2e(self):
        work = self.dir / "stgcmt_journal"
        work.mkdir(exist_ok=True)
        for release in (False, True):
            tag = "release" if release else "debug"
            with self.subTest(mode=tag):
                cli = self._exe("examples/dicom_stgcmt/journal_cli.sal", release=release)
                db_path = work / f"stgcmt_{tag}.db"

                c_allow = self._run_exe(cli, args=("commit", str(db_path), "2.25.950.1", "1", "1", "1"))
                self.assertEqual(c_allow, (0, "committed tx=2.25.950.1 event_type=1 committed=3 failed=0\n", ""))
                r_allow = self._run_exe(cli, args=("recover", str(db_path), "2.25.950.1"))
                self.assertEqual(
                    r_allow,
                    (
                        0,
                        "recover tx=2.25.950.1 phase=RECOVERED_AFTER_BOOT gate=ALLOW_ALL committed=3 failed=0 jstate=2\n",
                        "audit:stgcmt.recovery phase=RECOVERED_AFTER_BOOT tx=2.25.950.1 committed=3 failed=0\n",
                    ),
                )

                c_dup = self._run_exe(cli, args=("commit", str(db_path), "2.25.950.1", "0", "0", "0"))
                self.assertEqual(c_dup, (0, "stgcmt-err duplicate-tx\n", ""))

                c_hold = self._run_exe(cli, args=("commit", str(db_path), "2.25.950.2", "1", "0", "1"))
                self.assertEqual(c_hold, (0, "committed tx=2.25.950.2 event_type=2 committed=2 failed=1\n", ""))
                r_hold = self._run_exe(cli, args=("recover", str(db_path), "2.25.950.2"))
                self.assertEqual(
                    r_hold,
                    (
                        0,
                        "recover tx=2.25.950.2 phase=RECOVERED_AFTER_BOOT gate=HOLD committed=2 failed=1 jstate=1\n",
                        "audit:stgcmt.recovery phase=RECOVERED_AFTER_BOOT tx=2.25.950.2 committed=2 failed=1\n",
                    ),
                )

    @staticmethod
    def _dcm_elem_evr(group: int, elem: int, vr: bytes, value: bytes) -> bytes:
        long_vrs = (b"OB", b"OD", b"OF", b"OL", b"OW", b"SQ", b"UC", b"UN", b"UR", b"UT")
        pad = b"\x00" if vr in (b"UI", b"OB") else b" "
        if len(value) % 2 == 1:
            value = value + pad
        if vr in long_vrs:
            return struct.pack("<HH2sHI", group, elem, vr, 0, len(value)) + value
        return struct.pack("<HH2sH", group, elem, vr, len(value)) + value

    def _build_large_sq_ct_dcm(self, path: Path, sop_uid: str, pixel_bytes: bytes) -> None:
        ct_sop_class = b"1.2.840.10008.5.1.4.1.1.2"
        evr_ts = b"1.2.840.10008.1.2.1"
        meta_body = b"".join([
            self._dcm_elem_evr(0x0002, 0x0002, b"UI", ct_sop_class),
            self._dcm_elem_evr(0x0002, 0x0003, b"UI", sop_uid.encode("ascii")),
            self._dcm_elem_evr(0x0002, 0x0010, b"UI", evr_ts),
        ])
        meta_hdr = (
            b"\x00" * 128
            + b"DICM"
            + struct.pack("<HH2sHI", 0x0002, 0x0000, b"UL", 4, len(meta_body))
            + meta_body
        )

        safe_sq_item_body = b"".join([
            self._dcm_elem_evr(0x0008, 0x1155, b"UI", sop_uid.encode("ascii")),
            self._dcm_elem_evr(0x0010, 0x0010, b"PN", b"INNER^SQ^PHI"),
        ])
        safe_sq_item = struct.pack("<HHI", 0xFFFE, 0xE000, len(safe_sq_item_body)) + safe_sq_item_body

        drop_sq_item_body = self._dcm_elem_evr(0x0040, 0x0006, b"PN", b"DROPPED^SQ^PHI")
        drop_sq_item = struct.pack("<HHI", 0xFFFE, 0xE000, len(drop_sq_item_body)) + drop_sq_item_body

        ds_elems = [
            self._dcm_elem_evr(0x0008, 0x0016, b"UI", ct_sop_class),
            self._dcm_elem_evr(0x0008, 0x0018, b"UI", sop_uid.encode("ascii")),
            self._dcm_elem_evr(0x0008, 0x0020, b"DA", b"20261220"),
            self._dcm_elem_evr(0x0008, 0x0060, b"CS", b"CT"),
            self._dcm_elem_evr(0x0008, 0x1115, b"SQ", safe_sq_item),
            self._dcm_elem_evr(0x0010, 0x0010, b"PN", b"SECRET^PATIENT^ZERO"),
            self._dcm_elem_evr(0x0010, 0x0020, b"LO", b"PHI-MRN-998877"),
            self._dcm_elem_evr(0x0020, 0x000D, b"UI", b"2.25.8801.1"),
            self._dcm_elem_evr(0x0020, 0x000E, b"UI", b"2.25.8801.2"),
            self._dcm_elem_evr(0x0028, 0x0010, b"US", struct.pack("<H", 1028)),
            self._dcm_elem_evr(0x0028, 0x0011, b"US", struct.pack("<H", 1024)),
            self._dcm_elem_evr(0x0028, 0x0100, b"US", struct.pack("<H", 16)),
            self._dcm_elem_evr(0x0028, 0x0301, b"CS", b"NO"),
            self._dcm_elem_evr(0x0040, 0x0100, b"SQ", drop_sq_item),
            self._dcm_elem_evr(0x7FE0, 0x0010, b"OW", pixel_bytes),
        ]
        path.write_bytes(meta_hdr + b"".join(ds_elems))

    def test_dicom_pacs_tls_multirequest_e2e(self):
        pixel_bytes = bytes(((i * 31 + 7) & 0xFF) for i in range(1028 * 1024 * 2))
        pixel_sha = hashlib.sha256(pixel_bytes).hexdigest()
        large_uid = "2.25.8801.99"
        corpus_dir = ROOT / "review/m1-dicom/corpus"
        iso_corpus = corpus_dir / "ct-iso2022-implicit.dcm"
        utf8_corpus = corpus_dir / "ct-utf8-explicit.dcm"

        for release in (False, True):
            tag = "release" if release else "debug"
            with self.subTest(mode=tag):
                work = self.dir / f"dicom_pacs_tls_{tag}"
                certs = self._generate_mtls_certs(work / "certs")
                if certs is None:
                    self.skipTest("openssl CLI required for DICOM TLS E2E")
                store_dir = work / "stored"
                store_dir.mkdir(parents=True, exist_ok=True)
                port_file = work / "scp.port"
                large_dcm = work / "large_sq_ct.dcm"
                self._build_large_sq_ct_dcm(large_dcm, large_uid, pixel_bytes)

                scp_exe = self._exe("examples/dicom/pacs_scp.sal", release=release)
                scu_exe = self._exe("examples/dicom/pacs_scu.sal", release=release)

                scp_proc = subprocess.Popen(
                    [
                        str(scp_exe), "tls", "SALUS", str(store_dir), str(port_file), "3",
                        certs["server_cert"], certs["server_key"], certs["ca"],
                    ],
                    cwd=ROOT, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                    env=self.env,
                )
                try:
                    port = self._wait_port_file(port_file, scp_proc)
                    bad_echo = self._run_exe(
                        scu_exe,
                        args=("echo-tls", str(port), "SCU_T", "SALUS", certs["bad_ca"], certs["client_cert"], certs["client_key"]),
                    )
                    self.assertEqual(bad_echo[0], 0, bad_echo)
                    self.assertIn("pacs-echo-err code=", bad_echo[1])

                    ok_echo = self._run_exe(
                        scu_exe,
                        args=("echo-tls", str(port), "SCU_T", "SALUS", certs["ca"], certs["client_cert"], certs["client_key"]),
                    )
                    self.assertEqual(ok_echo, (0, "pacs-echo-ok status=0\n", ""))

                    s1 = self._run_exe(
                        scu_exe,
                        args=(
                            "store-tls", str(port), "SCU_T", "SALUS", str(large_dcm), "1",
                            certs["ca"], certs["client_cert"], certs["client_key"],
                        ),
                    )
                    self.assertEqual(
                        s1,
                        (0, f"pacs-scu-ok mode=tls status=0 modality=CT pixel_len={len(pixel_bytes)} pixel_sha256={pixel_sha}\n", ""),
                    )

                    s2 = self._run_exe(
                        scu_exe,
                        args=(
                            "store-tls", str(port), "SCU_T", "SALUS", str(iso_corpus), "1",
                            certs["ca"], certs["client_cert"], certs["client_key"],
                        ),
                    )
                    self.assertEqual(s2[0], 0, s2)
                    self.assertIn("pacs-scu-ok mode=tls status=0 modality=CT ", s2[1])

                    s3 = self._run_exe(
                        scu_exe,
                        args=(
                            "store-tls", str(port), "SCU_T", "SALUS", str(utf8_corpus), "0",
                            certs["ca"], certs["client_cert"], certs["client_key"],
                        ),
                    )
                    self.assertEqual(s3[0], 0, s3)
                    self.assertIn("pacs-scu-ok mode=tls status=0 modality=CT ", s3[1])

                    assert scp_proc.stdin is not None
                    scp_proc.stdin.write(b"count\nstop\n")
                    scp_proc.stdin.flush()
                    scp_proc.stdin.close()
                    scp_proc.stdin = None
                except Exception:
                    self._abort_proc(scp_proc)
                    raise
                scp_res = self._finish_server(scp_proc)
                self.assertEqual(scp_res, (0, "received 3\npacs-scp-ok mode=tls ae=SALUS received=3\n", ""))

                stored_files = sorted(store_dir.glob("*.dcm"))
                self.assertEqual(len(stored_files), 3)
                large_stored = max(stored_files, key=lambda p: p.stat().st_size)
                raw_large = large_stored.read_bytes()
                self.assertGreater(len(raw_large), len(pixel_bytes))
                self.assertEqual(raw_large[-len(pixel_bytes):], pixel_bytes)
                for phi_tok in (b"SECRET^PATIENT^ZERO", b"PHI-MRN-998877", b"INNER^SQ^PHI", b"DROPPED^SQ^PHI"):
                    self.assertNotIn(phi_tok, raw_large)
                self.assertIn(b"ANONYMIZED", raw_large)
                self.assertIn(b"PS3.15-Basic-Profile", raw_large)

                # Both de-identified files and the unmasked UTF-8 fixture (...560) are persisted distinctly
                iso_raw_name = "가람".encode("euc-kr")
                for sf in stored_files:
                    raw_sf = sf.read_bytes()
                    if "2.25.251823734814795433188356063467571808560" not in sf.name:
                        self.assertNotIn(iso_raw_name, raw_sf)

    def test_dicom_mwl_wire_loopback_e2e(self):
        cases = (
            (
                "explicit_utf8_ct_range",
                "explicit",
                (
                    "SpecificCharacterSet=ISO_IR 192",
                    "Modality=CT",
                    "ScheduledStationAETitle=CT_SCANNER_01",
                    "ScheduledProcedureStepStartDate=20261211-20261212",
                ),
                (
                    "match sps=SPS-1001 acc=ACC-2026-001 mod=CT aet=CT_SCANNER_01 date=20261211 "
                    "pid=P-9001 name=KIM^MINJUN=김^민준 dob=19840512 study=2.25.97001.1 charset=ISO_IR 192",
                    "match sps=SPS-1002 acc=ACC-2026-002 mod=CT aet=CT_SCANNER_01 date=20261212 "
                    "pid=P-9002 name=KIM^MINJUN=김^민준 dob=19950820 study=2.25.97001.2 charset=ISO_IR 192",
                    "status 0 syntax explicit released",
                ),
            ),
            (
                "implicit_iso2022_korean_mr",
                "implicit",
                (
                    "SpecificCharacterSet=\\ISO 2022 IR 149",
                    "Modality=MR",
                    "PatientName=PARK^*",
                ),
                (
                    "match sps=SPS-1003 acc=ACC-2026-003 mod=MR aet=MR_SCANNER_02 date=20261211 "
                    "pid=P-9003 name=PARK^JIYUN=박^지윤 dob=19651102 study=2.25.97001.3 charset=\\ISO 2022 IR 149",
                    "status 0 syntax implicit released",
                ),
            ),
            (
                "wildcard_guard_0xc001",
                "explicit",
                ("SpecificCharacterSet=ISO_IR 192", "Modality=CT", "PatientID=*"),
                ("status 49153 syntax explicit released",),
            ),
            (
                "unsupported_charset_0xc001",
                "implicit",
                ("SpecificCharacterSet=ISO_IR 100", "Modality=CT", "ScheduledProcedureStepStartDate=20261211"),
                ("status 49153 syntax implicit released",),
            ),
        )
        for release in (False, True):
            scp_exe = self._exe("examples/dicom_mwl/mwl_scp.sal", release=release)
            scu_exe = self._exe("examples/dicom_mwl/mwl_scu.sal", release=release)
            for label, syntax, query_lines, expected_lines in cases:
                with self.subTest(release=release, case=label):
                    scp_proc, port = self._start_ready_server(scp_exe)
                    try:
                        payload = "\n".join([str(port), "SALUS", syntax, *query_lines, ""]) + "\n"
                        scu_res = self._run_exe(scu_exe, stdin=payload.encode("utf-8"))
                    except Exception:
                        self._abort_proc(scp_proc)
                        raise
                    scp_res = self._finish_server(scp_proc)
                    self.assertEqual(scp_res, (0, "released\n", ""))
                    self.assertEqual(scu_res[0], 0, scu_res)
                    self.assertEqual(scu_res[2], "")
                    self.assertEqual(scu_res[1].splitlines(), list(expected_lines))

    def test_dicom_stgcmt_wire_loopback_e2e(self):
        work = self.dir / "stgcmt_wire"
        work.mkdir(exist_ok=True)
        ct_cls = "1.2.840.10008.5.1.4.1.1.2"
        mr_cls = "1.2.840.10008.5.1.4.1.1.4"
        u_ok = "2.25.8810.1"
        u_no_fsync = "2.25.8810.2"
        for release in (False, True):
            tag = "release" if release else "debug"
            with self.subTest(release=release):
                scp_exe = self._exe("examples/dicom_stgcmt/stgcmt_scp.sal", release=release)
                scu_exe = self._exe("examples/dicom_stgcmt/stgcmt_scu.sal", release=release)
                archive = work / f"arch_{tag}"
                archive.mkdir(exist_ok=True)

                p1 = self._run_exe(
                    scp_exe,
                    stdin=f"publish\n{archive}\n{u_ok}\nCT_DURABLE_BODY\n1\n".encode("utf-8"),
                )
                self.assertEqual(p1[0], 0, p1)
                self.assertIn("fsync=1", p1[1])
                self.assertEqual(p1[2], "")

                p2 = self._run_exe(
                    scp_exe,
                    stdin=f"publish\n{archive}\n{u_no_fsync}\nMR_UNFLUSHED\n0\n".encode("utf-8"),
                )
                self.assertEqual(p2[0], 0, p2)
                self.assertIn("fsync=0", p2[1])

                scp_proc, port = self._start_ready_server(
                    scp_exe, stdin_text=f"serve_same\n{archive}\n-\n",
                )
                try:
                    scu_res = self._run_exe(
                        scu_exe,
                        stdin=(
                            f"same\n{port}\nSALUS\nexplicit\nboth\n2.25.9910.1\n"
                            f"{ct_cls}|{u_ok}\n{mr_cls}|{u_no_fsync}\n\n"
                        ).encode("utf-8"),
                    )
                except Exception:
                    self._abort_proc(scp_proc)
                    raise
                scp_res = self._finish_server(scp_proc)
                self.assertEqual(scp_res, (0, "released\n", ""))
                self.assertEqual(scu_res[0], 0, scu_res)
                self.assertEqual(scu_res[2], "")
                self.assertEqual(
                    scu_res[1].splitlines(),
                    [
                        f"item state=COMMITTED class={ct_cls} inst={u_ok} reason=0 delete=true",
                        f"item state=FAIL_0110_PROCESSING_FAILURE class={mr_cls} inst={u_no_fsync} reason=272 delete=false",
                        "report tx=2.25.9910.1 event=2 committed=1 failed=1 gate=HOLD syntax=explicit released",
                    ],
                )

                scp_j = work / f"scp_{tag}.j"
                scu_j = work / f"scu_{tag}.j"
                scp_async, async_port = self._start_ready_server(
                    scp_exe, stdin_text=f"serve_async\n{archive}\n{scp_j}\n",
                )
                try:
                    req_res = self._run_exe(
                        scu_exe,
                        stdin=(
                            f"request\n{async_port}\nSALUS\nimplicit\n{scu_j}\n"
                            f"2.25.9910.2\n100\n300\n{ct_cls}|{u_ok}\n\n"
                        ).encode("utf-8"),
                    )
                except Exception:
                    self._abort_proc(scp_async)
                    raise
                self.assertEqual(self._finish_server(scp_async), (0, "released\n", ""))
                self.assertEqual(req_res, (0, "requested tx=2.25.9910.2 status=0 syntax=implicit released\n", ""))

                cb_proc, cb_port = self._start_ready_server(
                    scu_exe, stdin_text=f"listen\n{scu_j}\n520\n1\n1\n",
                )
                try:
                    not_res = self._run_exe(
                        scp_exe,
                        stdin=f"notify\n{scp_j}\n{cb_port}\nSALUS_SCU\nimplicit\nscp\n".encode("utf-8"),
                    )
                except Exception:
                    self._abort_proc(cb_proc)
                    raise
                cb_res = self._finish_server(cb_proc)
                self.assertEqual(not_res, (0, "notified tx=2.25.9910.2 event=1 committed=1 failed=0 status=0 syntax=implicit released\n", ""))
                self.assertEqual(cb_res[0], 0, cb_res)
                self.assertEqual(cb_res[2], "")
                self.assertEqual(
                    cb_res[1].splitlines(),
                    [
                        f"item state=COMMITTED class={ct_cls} inst={u_ok} reason=0 delete=true",
                        "reconciled tx=2.25.9910.2 phase=RECOVERED_AFTER_BOOT event=1 committed=1 failed=0 gate=ALLOW_ALL role_scp=1 released",
                    ],
                )


if __name__ == "__main__":
    if len(sys.argv) > 1 and Path(sys.argv[1]).is_file():
        BINARY = Path(sys.argv.pop(1)).resolve()
    elif len(sys.argv) > 1 and not sys.argv[1].startswith("-") and "/" in sys.argv[1]:
        sys.exit(f"Not a salus compiler binary: {sys.argv[1]}")
    unittest.main(verbosity=2)
