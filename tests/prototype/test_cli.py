"""Salus 프로토타입을 공개 CLI로 실행하여 독립적인 기댓값과 대조한다."""
import itertools
import hashlib
import json
from contextlib import contextmanager
from fractions import Fraction
import operator
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
SANITIZE_NATIVE_REPL = os.environ.get("SALUS_TEST_NATIVE_REPL_SANITIZE") == "1"
GUARDS = '''module resources;
struct Guard { label: str; ~Guard() { trace::audit(self.label); } }
fn make(label: str) -> Guard { Guard { label } }
'''


def invoke(*args):
    return subprocess.run([str(BINARY), *map(str, args)], capture_output=True, text=True, timeout=12)


def program(body):
    return "module experiment;\nexport fn main() {\n" + body + "\n}\n"


# ----- 실행 기록 형식의 독립 작성기 --------------------------------------------------------------
# 컴파일러의 직렬화 코드를 쓰지 않고 문서의 형식대로 평문 페이로드를 만든다. 실제 기록을 풀어 이 값과 비교한다.

RECORDING_CASES = ROOT / "tests/prototype/cases/recording"
# 위 디렉터리의 single-v1.salrec(변경 전 컴파일러)과 linked-v2.salrec을 봉인한 합성 테스트 키다. 다른 자료를 보호하지 않는다.
FIXTURE_KEY = bytes.fromhex("d4516c2586738bb00d5970b286a36f72f5b198b9e455009a2afbc68d5040a563")
# 회귀 자료 linked/의 로더 순서다. ward.left가 ward.base를 먼저 가져오므로 ward.right보다 앞 번호다.
LINKED_ORDER = [("", "app.sal"), ("ward.left", "ward/left.sal"), ("ward.base", "ward/base.sal"),
                ("ward.right", "ward/right.sal")]


def sha_hex(data):
    return hashlib.sha256(data).hexdigest().encode()


def linked_digest(texts):
    """modules::digest와 같은 규칙이다. 파일이 하나면 그 파일의 SHA-256이다."""
    if len(texts) == 1:
        return sha_hex(texts[0])
    return sha_hex(b"salus-linked-sources-v1\n" + b"".join(str(len(t)).encode() + b":" + t for t in texts))


def record_field(data):
    return struct.pack("<I", len(data)) + data


def record_payload(path, texts, consumed=b"", *, sources=None, flags=0, embed=False, outcome=None, events=(),
                   tail=None):
    """v1(sources is None이고 소스 하나) 또는 v2 평문이다. sources는 (논리 이름, 해시) 목록이고 outcome은 바이트다."""
    combined = linked_digest(texts)
    plain = record_field(os.fsencode(path))
    plain += record_field(b"v1." + combined + b"." + sha_hex(b"salus-replay-input-v1\n" + combined + consumed))
    if sources is not None:
        plain += struct.pack("<I", len(sources)) + b"".join(record_field(name) + digest for name, digest in sources)
    plain += struct.pack("<BI", flags | (8 if embed else 0), len(consumed)) + (consumed if embed else b"")
    plain += outcome if outcome is not None else struct.pack("<Bi", 1, 0)
    plain += struct.pack("<I", len(events)) + b"".join(struct.pack("<BQQ", *event) for event in events)
    return plain + (tail if tail is not None else struct.pack("<I", 0))


def revision_tail(markers, sequences=None):
    """여러 판 v2 기록의 교체 지점 목록과 예약 개수다. markers는 (태스크, 편집 시점의 프레임 리비전, 파일 번호, 행, 열,
    게시한 판의 파일 번호 순서 바이트)이다. 교체 지점마다 그 판의 결합 식별값과 파일별 SHA-256을 붙인다.
    sequences가 있으면(순번 표지 128) 교체 지점마다 열 뒤, 해시 앞에 그 정지의 실행 순번 8바이트를 넣는다."""
    tail = struct.pack("<I", len(markers))
    for i, (task, revision, file, line, column, texts) in enumerate(markers):
        tail += struct.pack("<QIIII", task, revision, file, line, column)
        if sequences is not None:
            tail += struct.pack("<Q", sequences[i])
        tail += linked_digest(texts) + b"".join(sha_hex(text) for text in texts)
    return tail + struct.pack("<I", 0)


def linked_sources(root, order=LINKED_ORDER):
    texts = [(root / file).read_bytes() for _, file in order]
    return texts, [(name.encode(), sha_hex(text)) for (name, _), text in zip(order, texts)]


class EditorChannel:
    """salus를 편집기 브리지(mir_debug.cpp)의 FD 3(명령)·FD 4(JSON 이벤트) 파이프로 직접 구동한다.
    표준 입력은 프로그램 입력이고 표준 출력·오류는 따로 모은다. 키는 env의 XDG_STATE_HOME에서만 읽는다.
    stdin이 None이면 프로그램 입력을 열어 두고 feed·end_input으로 나중에 보낸다. control="socket"이면 명령 채널이
    소켓 쌍(Node의 stdio 파이프와 같은 전송)이고 close()는 쓰기 방향만 닫는다(half-close). binary는 띄울 실행 파일이다
    (없으면 시험 대상 BINARY, 직전 판 CLI와 대조할 때만 준다). raw는 받은 이벤트 줄의 바이트(줄바꿈 제외)이고 seen과 나란하다."""

    def __init__(self, args, env, stdin=b"", control="pipe", binary=None):
        import fcntl
        import socket
        import threading

        def lifted(pair):  # 자식의 0–4번으로 옮기기 전에 그 번호와 겹치지 않게 둔다(원래 번호는 닫는다).
            moved = tuple(fcntl.fcntl(fd, fcntl.F_DUPFD_CLOEXEC, 32) for fd in pair)
            for fd in pair: os.close(fd)
            return moved
        (in_r, in_w), (out_r, out_w), (err_r, err_w), (cmd_r, self.commands), (self.events, ev_w) = \
            (lifted(os.pipe()) for _ in range(5))
        self.socket = None
        if control == "socket":
            os.close(cmd_r)
            os.close(self.commands)
            self.socket, child = socket.socketpair()
            raw = child.detach()
            cmd_r = fcntl.fcntl(raw, fcntl.F_DUPFD_CLOEXEC, 32)
            os.close(raw)
            self.commands = self.socket.fileno()
        actions = [(os.POSIX_SPAWN_DUP2, fd, number) for number, fd in enumerate((in_r, out_w, err_w, cmd_r, ev_w))]
        tool = str(binary or BINARY)
        self.pid = os.posix_spawn(tool, [tool, *map(str, args)], env, file_actions=actions)
        for fd in (out_w, err_w, cmd_r, ev_w): os.close(fd)
        # 읽기 끝의 사본은 남겨 둔다. 처리계가 보낸 입력을 실제로 읽어 갔는지(파이프가 비었는지) drained로 본다.
        self.program_input, self.input_probe = in_w, in_r
        self.output, self.buffer, self.code, self.seen, self.raw = {}, b"", None, [], []
        if stdin is not None:
            self.feed(stdin)
            self.end_input()

        def drain(fd, key):
            chunks = []
            while chunk := os.read(fd, 65536): chunks.append(chunk)
            os.close(fd)
            self.output[key] = b"".join(chunks)
        self.readers = [threading.Thread(target=drain, args=pair, daemon=True)
                        for pair in ((out_r, "stdout"), (err_r, "stderr"))]
        for reader in self.readers: reader.start()

    def feed(self, data):
        os.write(self.program_input, data)

    def end_input(self):
        """프로그램 입력의 EOF다."""
        if self.program_input is not None:
            os.close(self.program_input)
            self.program_input = None

    def drained(self, timeout=10):
        """보낸 프로그램 입력을 처리계가 모두 읽어 갈 때까지 기다린다."""
        import array
        import fcntl
        import termios
        import time
        deadline = time.monotonic() + timeout
        while True:
            pending = array.array("i", [0])
            fcntl.ioctl(self.input_probe, termios.FIONREAD, pending, True)
            if pending[0] == 0: return
            if time.monotonic() > deadline: raise AssertionError("the program did not read its pending input")
            time.sleep(0.005)

    def send(self, *lines):
        if not lines: return
        try:
            os.write(self.commands, b"".join(line.encode() + b"\n" for line in lines))
        except BrokenPipeError:
            pass  # 처리계가 이미 채널을 닫았다. 종료 상태로 확인한다.

    def close(self):
        """명령 채널의 EOF다. 편집기가 세션을 끝낸 것과 같다. 소켓이면 쓰기 방향만 닫는다."""
        import socket
        if self.commands is not None:
            if self.socket: self.socket.shutdown(socket.SHUT_WR)
            else: os.close(self.commands)
            self.commands = None

    def next(self, timeout=10):
        """다음 이벤트 객체다. 이벤트 채널이 닫혔으면 None이다."""
        import select
        while b"\n" not in self.buffer:
            if not select.select([self.events], [], [], timeout)[0]:
                raise AssertionError("no editor event within the timeout; pending " + repr(self.buffer[-200:]))
            chunk = os.read(self.events, 65536)
            if not chunk: return None
            self.buffer += chunk
        line, _, self.buffer = self.buffer.partition(b"\n")
        self.raw.append(line)
        self.seen.append(json.loads(line))
        return self.seen[-1]

    def drive(self, stop=None):
        """go로 진행한다. stop(이벤트)가 참인 이벤트에서 멈춰 그 이벤트를 돌려주고, 채널이 닫히면 None이다."""
        while (event := self.next()) is not None:
            if stop and stop(event): return event
            if event["event"] in ("site", "panic", "data"): self.send("go")
        return None

    def wait(self, timeout=10):
        """(종료 코드, 표준 출력, 표준 오류)다."""
        import time
        deadline = time.monotonic() + timeout
        while self.code is None:
            pid, status = os.waitpid(self.pid, os.WNOHANG)
            if pid: self.code = os.waitstatus_to_exitcode(status)
            elif time.monotonic() > deadline: raise AssertionError("the editor session did not end")
            else: time.sleep(0.01)
        self.close()
        for reader in self.readers: reader.join(5)
        return self.code, self.output.get("stdout"), self.output.get("stderr")

    def dispose(self):
        if self.code is None:
            try:
                os.kill(self.pid, 9)
                os.waitpid(self.pid, 0)
            except (ProcessLookupError, ChildProcessError):
                pass
        self.close()
        self.end_input()
        os.close(self.input_probe)
        os.close(self.events)
        if self.socket: self.socket.close()


class PrototypeCLI(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.source = Path(scratch.name) / "case.sal"

    def write(self, source):
        self.source.write_text(source, encoding="utf-8")

    def test_project_selects_entry_and_checks_from_the_manifest_directory(self):
        root = self.source.parent
        checks = root / "검증 자료"
        checks.mkdir()
        entry = checks / "batch result.sal"
        entry.write_bytes((ROOT / "examples/traceability.sal").read_bytes())
        extra = checks / "other.sal"
        extra.write_text("module other; #[test] fn extra() {}", encoding="utf-8")
        ids = root / "ids.txt"
        ids.write_text("REQ-BATCH-SIZE\n", encoding="utf-8")
        proj = root / "배치.salproj"
        proj.write_text('\ufeff/* outer /* inner */ */ requirements "ids.txt";\r\n'
                        'checks "검증 자료"; // scope\r\nentry "검증 자료/batch result.sal";', encoding="utf-8")
        info = invoke("project", proj)
        self.assertEqual(json.loads(info.stdout), {"salusProject": 1, "entry": str(entry.absolute()),
                         "checks": str(checks.absolute()), "requirements": str(ids.absolute())})
        self.assertEqual(invoke("check", proj).returncode, 0)
        for engine in ("ast", "mir"):
            run = invoke("run", "--engine", engine, proj)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "true\n", ""))
        binary = root / "native result"
        self.assertEqual(invoke("build", "-o", binary, proj).returncode, 0)
        self.assertEqual(subprocess.check_output([binary], timeout=10), b"true\n")
        self.assertEqual({c["name"] for c in self.suite("--list", target=proj)["cases"]},
                         {"accepts_endpoints", "rejects_outside_range", "extra"})
        verified = invoke("verify", proj)
        self.assertEqual(verified.returncode, 0, verified)
        self.assertIn("2 IDs, 0 issues", verified.stdout)
        self.assertIn("3 passed, 0 failed", verified.stdout)
        ids.write_text("REQ-MISSING\n", encoding="utf-8")
        self.assertEqual(invoke("trace", proj).returncode, 1)
        linked = invoke("verify", proj)
        self.assertEqual(linked.returncode, 1)
        self.assertIn("E_TRACE_IMPLEMENTATION", linked.stderr)
        self.assertNotIn(" passed,", linked.stdout)
        ids.write_text("REQ-BATCH-SIZE\n", encoding="utf-8")
        extra.write_text("module other; #[test] fn extra() { assert(false); }", encoding="utf-8")
        self.assertEqual(invoke("verify", proj).returncode, 1)

    def test_project_schema_rejects_typos_and_keeps_direct_source_and_stdin(self):
        proj = self.source.with_suffix(".salproj")
        self.write("module direct; fn main() { let entry = true; let checks = entry; io::println(checks); } "
                   "#[test] fn smoke() {}")
        proj.write_text('entry "case.sal";', encoding="utf-8")
        info = json.loads(invoke("project", proj).stdout)
        self.assertEqual((info["checks"], info["requirements"]), (info["entry"], None))
        self.assertEqual(invoke("verify", proj).returncode, 0)
        for text, line, col in [("", 1, 1), ('entry "case.sal";\nentry "case.sal";', 2, 1),
                                ('source "case.sal";', 1, 1), ('entry "x.toml";', 1, 7),
                                ('entry "";', 1, 7), ('entry "x\\0.sal";', 1, 7),
                                ('entry case;', 1, 7), ('entry "case.sal"', 1, 17)]:
            with self.subTest(text=text):
                proj.write_text(text, encoding="utf-8")
                bad = invoke("check", proj)
                self.assertEqual(bad.returncode, 1, bad)
                self.assertIn(f"{proj}:{line}:{col}: [E_", bad.stderr)
        self.assertEqual(self.suite(target=proj, status=1)["errors"][0]["code"], "E_PROJECT")
        self.assertFalse(self.trace_report(target=proj, status=1)["allInputsChecked"])
        stdin = subprocess.run([str(BINARY), "check", "--stdin", str(proj)], input=self.source.read_bytes(),
                               capture_output=True, timeout=5)
        self.assertEqual((stdin.returncode, stdin.stderr), (0, b""))
        self.assertEqual(invoke("run", self.source).stdout, "true\n")

    # ----- 로컬 모듈 사이의 호출 -----------------------------------------------------------

    def modules(self, files):
        """시작 소스(self.source)의 디렉터리, 곧 모듈 뿌리 아래에 상대 경로별 소스를 쓴다."""
        root = self.source.parent
        for name, text in files.items():
            path = root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")
        return root

    def entry(self, header, body=""):
        """main이 본문보다 먼저 출력하는 시작 소스를 쓴다. 정적 진단에서는 이 출력이 나오면 안 된다."""
        self.write("module experiment;\n" + header + "\nfn main() {\n    io::println(\"OUTPUT-CANARY\");\n    "
                   + body + "\n}\n")
        return 5 + header.count("\n")  # body가 있는 줄 번호

    def native(self, target, *args):
        binary = self.source.parent / "native-module"
        built = invoke("build", "-o", binary, target)
        self.assertEqual(built.returncode, 0, built)
        return subprocess.run([binary, *args], capture_output=True, text=True, timeout=10)

    def test_local_modules_run_the_repository_example_in_all_engines_and_project_commands(self):
        example = ROOT / "examples/modules"
        expected = ("250 mL over 120 min\n125 mL/h\nwithin the pump limit\n25\naccepted at 125 mL/h\n"
                    "1000 mL/h exceeds 500 mL/h\nnothing to infuse\n17\ntrue\nsegments 125, 1000 mL/h\n"
                    "pressure 40, 90 at tick 4\nhigh pressure 1\ntrue\n")
        audit = "audit:sensor 1 stopped\naudit:sensor 4 stopped\n"  # dose.pump의 센서마다 정확히 한 번이다.
        self.assertEqual((invoke("check", example / "app.sal").returncode), 0)
        # dose.pump의 스코프·CPU 잡·채널·타이머·원자 변수는 모든 스케줄에서 같은 출력과 같은 참조 트레이스를 낸다.
        binary = self.source.parent / "infusion"
        self.assertEqual(invoke("build", "-o", binary, "--trace-tasks", example / "infusion.salproj").returncode, 0)
        for order in ("receiver-first", "sender-first", "deadline-first", "store-first", "load-first"):
            observed = []
            for engine in ("ast", "mir"):
                observed.append(invoke("run", "--engine", engine, "--schedule", order, "--trace-tasks",
                                       example / "app.sal"))
            observed.append(subprocess.run([binary, "--schedule", order], capture_output=True, text=True, timeout=10))
            for run in observed:
                self.assertEqual((run.returncode, run.stdout), (0, expected), (order, run.stderr))
                self.assertEqual(run.stderr, observed[0].stderr, order)
                self.assertEqual([line for line in run.stderr.splitlines() if line.startswith("audit:")],
                                 audit.splitlines())
        for workers in ((), ("--job-workers", "0"), ("--job-workers", "2"), ("--job-worker-order", "Low,High")):
            native = self.native(example / "infusion.salproj", *workers)
            self.assertEqual((native.returncode, native.stdout, native.stderr), (0, expected, audit), workers)
        self.assertEqual(invoke("run", example / "infusion.salproj").stdout, expected)
        verified = invoke("verify", example / "infusion.salproj")
        self.assertEqual(verified.returncode, 0, verified)
        self.assertIn("5 IDs, 0 issues", verified.stdout)
        self.assertIn("6 passed, 0 failed, 0 errors", verified.stdout)
        # 디렉터리를 범위로 주면 그 디렉터리가 모듈 뿌리다. 가져온 모듈의 테스트는 그 모듈 파일에서만 센다.
        listed = self.suite("--list", target=example)
        self.assertEqual(sorted((Path(c["file"]).name, c["name"]) for c in listed["cases"]),
                         [("app.sal", "a_late_sensor_is_cancelled_at_the_deadline"),
                          ("app.sal", "labels_come_from_each_module"), ("app.sal", "rounds_to_the_nearest_ml_per_hour"),
                          ("app.sal", "short_infusion_exceeds_the_pump_limit"),
                          ("app.sal", "verdicts_keep_their_payload_across_modules"), ("round.sal", "rounds_half_up")])
        single = self.suite("--engines=both", target=example / "app.sal")
        self.assertEqual([c["status"] for c in single["cases"]], ["passed"] * 5)
        rows = {r["id"]: r for r in self.trace_report(target=example / "infusion.salproj")["rows"]}
        self.assertEqual(sorted(Path(i["file"]).name for i in rows["REQ-INF-RATE"]["implementations"]),
                         ["rate.sal", "round.sal"])
        self.assertEqual([Path(t["file"]).name for t in rows["REQ-INF-LABEL"]["tests"]], ["app.sal"])
        # 판정 타입은 dose.order가 정의하고, 그 타입을 쓰는 구현은 limit.sal과 시작 소스에 있다.
        self.assertEqual(sorted(Path(i["file"]).name for i in rows["REQ-INF-VERDICT"]["implementations"]),
                         ["app.sal", "limit.sal"])
        self.assertEqual([Path(i["file"]).name for i in rows["REQ-INF-MONITOR"]["implementations"]], ["pump.sal"])

    def test_module_diagnostics_name_the_original_file_and_stop_before_output(self):
        root = self.modules({
            "lib/a.sal": "module lib.a;\nimport lib.b;\nexport fn f() -> i32 { 1 }\n",
            "lib/b.sal": "module lib.b;\nimport lib.a;\nexport fn g() -> i32 { 2 }\n",
            "lib/back.sal": "module lib.back;\nimport experiment;\nexport fn f() -> i32 { 1 }\n",
            "lib/named.sal": "module wrong.name;\nexport fn f() -> i32 { 1 }\n",
            "lib/bad.sal": "module lib.bad;\n\nexport fn f() -> i32 { true }\n",
            "lib/broken.sal": "module lib.broken;\nexport fn f() -> i32 { let = 1; }\n",
            "lib/priv.sal": "module lib.priv;\nfn hidden() -> i32 { 1 }\nexport fn shown() -> i32 { hidden() }\n",
            "lib/outer.sal": "module lib.outer;\nimport lib.priv;\nexport fn outer() -> i32 { priv::shown() }\n",
            "a/util.sal": "module a.util;\nexport fn f() -> i32 { 1 }\n",
            "b/util.sal": "module b.util;\nexport fn f() -> i32 { 2 }\n",
            "my/io.sal": "module my.io;\nexport fn f() -> i32 { 1 }\n",
        })
        here = self.source
        cases = [
            ("import lib.missing;", "", here, 2, 8, "E_MODULE_NOT_FOUND", "lib/missing.sal"),
            ("import lib.named;", "", root / "lib/named.sal", 1, 8, "E_MODULE_NAME", "module lib.named;"),
            ("import lib.a;", "", root / "lib/b.sal", 2, 8, "E_MODULE_CYCLE", "`lib.a` -> `lib.b` -> `lib.a`"),
            ("import lib.back;", "", root / "lib/back.sal", 2, 8, "E_MODULE_CYCLE",
             "`experiment` -> `lib.back` -> `experiment`"),
            ("import a.util;\nimport b.util;", "", here, 3, 8, "E_MODULE_QUALIFIER", "import a.util;"),
            ("import std.io;\nimport my.io;", "", here, 3, 8, "E_MODULE_QUALIFIER", "import std.io;"),
            ("import my.io;", "", here, 2, 8, "E_MODULE_QUALIFIER", "built-in namespace"),
            ("import a.util;\nenum util { One }", "", here, 2, 8, "E_MODULE_QUALIFIER", "struct or enum"),
            ("import lib.priv;", "let x = priv::hidden();", here, 5, 13, "E_MODULE_PRIVATE", "export fn hidden"),
            ("import lib.priv;", "let x = priv::absent();", here, 5, 13, "E_NAME", "has no function `absent`"),
            # 간접으로 연결된 모듈은 이 파일에서 보이지 않는다. 메시지도 그 모듈의 존재를 알리지 않는다.
            ("import lib.outer;", "let x = priv::shown();", here, 5, 13, "E_NAME", "direct import"),
            ("import lib.priv;", "let x = hidden();", here, 5, 13, "E_NAME", "check the spelling"),
            ("import lib.bad;", "", root / "lib/bad.sal", 3, 24, "E_TYPE", "expects i32"),
            ("import lib.broken;", "", root / "lib/broken.sal", 2, 28, "E_SYNTAX", None),
        ]
        for header, body, path, line, column, code, text in cases:
            with self.subTest(header=header, body=body):
                self.entry(header, body)
                prefix = f"{path}:{line}:{column}: [{code}] "
                for args in (("check",), ("run",), ("run", "--engine", "mir"), ("emit-llvm",)):
                    result = invoke(*args, self.source)
                    self.assertEqual((result.returncode, result.stdout), (1, ""), result)
                    self.assertTrue(result.stderr.startswith(prefix) and result.stderr.count("\n") == 1, result.stderr)
                    if text: self.assertIn(text, result.stderr)
                if "outer" in header: self.assertNotIn("lib.priv", result.stderr)
        self.entry("import lib.priv;", "let x = shown();")
        self.assertIn("exports it as `priv::shown`", invoke("check", self.source).stderr)
        # 내장 라이브러리 import는 파일에서 찾지 않으며, 서로 겹쳐도 예전처럼 받아들인다.
        self.entry("import std.io;\nimport std.io;\nimport med.io;")
        self.assertEqual(invoke("run", self.source).stdout, "OUTPUT-CANARY\n")
        # 여러 진단을 모을 때도 각 진단은 자기 파일의 위치를 쓴다.
        self.entry("import lib.priv;\nimport lib.bad;", "let x = priv::hidden();")
        many = invoke("check", "--max-errors", "5", self.source)
        self.assertEqual(many.stderr.splitlines(), [
            f"{here}:6:13: [E_MODULE_PRIVATE] `hidden` is private to module `lib.priv`; declare it `export fn hidden` "
            "to call it from another module",
            f"{root / 'lib/bad.sal'}:3:24: [E_TYPE] return value of `f` expects i32 but receives bool"])

    def test_runtime_failures_inside_imported_modules_report_the_module_in_every_engine(self):
        root = self.modules({"lib/calc.sal": "module lib.calc;\nexport fn checked(x: i32) -> i32\n    pre(x >= 0)\n"
                                             "{\n    x * 1000000\n}\n"})
        library = root / "lib/calc.sal"
        self.write("module experiment;\nimport lib.calc;\nfn main() {\n    io::println(\"before\");\n"
                   "    io::println(calc::checked(5000));\n}\n#[test]\nfn negative() { let v = calc::checked(-1); }\n")
        overflow = f"{library}:5:7: [E_RUNTIME] i32 overflow in `*`\n"
        for engine in ("ast", "mir"):
            run = invoke("run", "--engine", engine, self.source)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (1, "before\n", overflow))
        native = self.native(self.source)
        self.assertEqual((native.returncode, native.stdout, native.stderr), (1, "before\n", overflow))
        # 행·열은 테스트 파일의 위치로 남기고, 가져온 모듈의 실제 위치는 origin에 둔다.
        report = self.suite("--engines=both", status=1)
        self.assertEqual(report["cases"][0]["failure"], {
            "line": 8, "column": 4, "code": "E_RUNTIME", "message": "precondition failed in `checked`",
            "origin": {"file": str(library), "line": 3, "column": 5}})
        # 네이티브 단독 실행은 런타임 출력 대신 종료 레코드의 위치만 읽는다. 그 위치도 가져온 모듈의 파일이다.
        text = invoke("test", "--engines=native", self.source)
        self.assertIn(f"{library}:3:5: [E_RUNTIME] native test panicked\n", text.stderr)
        self.assertIn(f"{library}:3:5: [E_RUNTIME] precondition failed in `checked`\n",
                      invoke("test", "--engines=mir", self.source).stderr)
        explored = invoke("run", "--explore-schedules", self.source)
        self.assertEqual(explored.returncode, 1)
        failure = json.loads(explored.stdout)["failure"]
        self.assertEqual((failure["file"], failure["line"], failure["column"]), (str(library), 5, 7))
        self.assertTrue(explored.stderr.endswith(overflow))

    # 시작 소스의 스코프가 가져온 모듈의 동기 함수를 CPU 잡으로 제출한다. 네이티브 워커에서 실행해도 실패 위치는 그 모듈이다.
    def test_cpu_jobs_run_imported_functions_and_report_their_failures(self):
        root = self.modules({"lib/work.sal": "module lib.work;\nexport fn square(x: i32) -> i32\n    pre(x < 100)\n"
                                             "{\n    x * x\n}\n"})
        program = ("module experiment;\nimport lib.work;\nexport async fn main() {\n    task::scope(async |s| {\n"
                   "        s.spawn_parallel(work::square(3), task::Priority::Low);\n"
                   "        s.spawn_parallel(work::square(ARG), task::Priority::High);\n"
                   "        let a = s.join_next().await;\n        let b = s.join_next().await;\n"
                   "        io::println(a + b);\n    }).await;\n}\n")
        failure = f"{root / 'lib/work.sal'}:3:5: [E_RUNTIME] precondition failed in `square`\n"
        for argument, status, stdout, stderr in (("4", 0, "25\n", ""), ("400", 1, "", failure)):
            with self.subTest(argument=argument):
                self.write(program.replace("ARG", argument))
                for engine in ("ast", "mir"):
                    run = invoke("run", "--engine", engine, self.source)
                    self.assertEqual((run.returncode, run.stdout, run.stderr), (status, stdout, stderr))
                for workers in ((), ("--job-workers", "2")):
                    native = self.native(self.source, *workers)
                    self.assertEqual((native.returncode, native.stdout, native.stderr), (status, stdout, stderr))

    # ----- 가져온 모듈의 태스크 연산 ------------------------------------------------------------
    #
    # 아래 행·열은 기댓값에 쓰인다. left와 right는 같은 3:15에서 받기를 기다리므로, 교착 진단은 행·열이 아니라
    # 스케줄러가 고른 대기자의 파일로만 구별된다.
    TASK_MODULES = {
        "lib/ops.sal": (
            "module lib.ops;\n"
            "struct Guard { label: str; ~Guard() { trace::audit(self.label); } }\n"
            "export async fn capacity(n: i32) { let c = channel::bounded(n); }\n"
            "export async fn sleep(t: i32) { time::sleep_until(t).await; }\n"
            "export async fn deadline(t: i32) { let ok = task::timeout_at(t, async |s| { }).await; }\n"
            "export async fn empty() { task::scope(async |s| { let v = s.join_next().await; }).await; }\n"
            "async fn child(n: i32) { let g = Guard { label: \"child\" }; let q = 10 / n; }\n"
            "export async fn spawn_fail(n: i32) { let g = Guard { label: \"parent\" }; "
            "task::scope(async |s| { s.spawn(child(n)); }).await; }\n"
            "fn kernel(n: i32) -> i32 pre(n > 0) { n }\n"
            "export async fn job_fail(n: i32) { task::scope(async |s| { s.spawn_parallel(kernel(n)); "
            "let v = s.join_next().await; }).await; }\n"),
        "lib/left.sal": "module lib.left;\nexport async fn wait(c: Channel<i32>) {\n    let v = c.recv().await;\n}\n",
        "lib/right.sal": "module lib.right;\nexport async fn wait(c: Channel<i32>) {\n    let v = c.recv().await;\n}\n",
    }

    def task_entry(self, body):
        """세 태스크 모듈을 가져오고 출력 한 줄 뒤에 body를 실행하는 async 시작 소스를 쓴다."""
        self.write("module experiment;\nimport lib.ops;\nimport lib.left;\nimport lib.right;\nasync fn main() {\n"
                   "    io::println(\"before\");\n    " + body + "\n}\n")

    def assert_engines(self, expected, *native_modes, schedule=()):
        """AST, MIR와 네이티브(각 실행 인수 묶음)가 같은 종료 상태·출력·오류를 내는지 대조한다."""
        for engine in ("ast", "mir"):
            run = invoke("run", "--engine", engine, *schedule, self.source)
            self.assertEqual((run.returncode, run.stdout, run.stderr), expected, engine)
        binary = self.source.parent / "native-tasks"
        self.assertEqual(invoke("build", "-o", binary, self.source).returncode, 0)
        for args in native_modes or ((),):
            run = subprocess.run([binary, *schedule, *args], capture_output=True, text=True, timeout=10)
            self.assertEqual((run.returncode, run.stdout, run.stderr), expected, args)

    def test_task_operations_in_imported_modules_fail_at_their_own_file_in_every_engine(self):
        root = self.modules(self.TASK_MODULES)
        ops = root / "lib/ops.sal"
        for body, line, column, message, audit in (
                ("ops::capacity(0).await;", 3, 44, "channel capacity must be positive", ""),
                ("ops::sleep(-1).await;", 4, 33, "timer tick must be nonnegative", ""),
                ("ops::deadline(-2).await;", 5, 45, "timer tick must be nonnegative", ""),
                ("ops::empty().await;", 6, 61, "no CPU job to collect in this scope", ""),
                # 자식의 실패는 두 소멸자를 한 번씩 실행한 뒤 자식 파일의 위치로 보고한다.
                ("ops::spawn_fail(0).await;", 7, 71, "i32 division by zero", "audit:child\naudit:parent\n"),
                ("ops::job_fail(0).await;", 9, 26, "precondition failed in `kernel`", "")):
            with self.subTest(body=body):
                self.task_entry(body)
                expected = (1, "before\n", f"{audit}{ops}:{line}:{column}: [E_RUNTIME] {message}\n")
                self.assert_engines(expected, (), ("--job-workers", "2"))
        # 두 대기자의 행·열이 같다. 기본 순서는 먼저 멈춘 left를, load-first는 마지막 자식인 right를 고른다.
        self.task_entry("let a = channel::bounded(1);\n    let b = channel::bounded(1);\n"
                        "    task::scope(async |s| { s.spawn(left::wait(a)); s.spawn(right::wait(b)); }).await;")
        for order, name, task in (("receiver-first", "left", 1), ("load-first", "right", 2)):
            with self.subTest(order=order):
                stderr = (f"{root / 'lib' / name}.sal:3:15: [E_RUNTIME] task deadlock: task {task} blocked on "
                          "receive (3 task(s) blocked)\n")
                self.assert_engines((1, "before\n", stderr), schedule=("--schedule", order))
        # 테스트 보고서는 행·열을 테스트 함수에 두고, 실제 파일·행·열은 세 엔진 모두 origin에 둔다.
        self.write("module experiment;\nimport lib.ops;\nimport lib.left;\nimport lib.right;\n"
                   "#[test]\nasync fn bad_capacity() { ops::capacity(0).await; }\n"
                   "#[test]\nasync fn stuck() {\n    let a = channel::bounded(1);\n    let b = channel::bounded(1);\n"
                   "    task::scope(async |s| { s.spawn(left::wait(a)); s.spawn(right::wait(b)); }).await;\n}\n")
        for engines in ("ast", "mir", "native", "both"):
            report = self.suite("--engines=" + engines, status=1)
            self.assertEqual([(c["line"], c["failure"]["line"], c["failure"]["origin"]) for c in report["cases"]], [
                (6, 6, {"file": str(ops), "line": 3, "column": 44}),
                (8, 8, {"file": str(root / "lib/left.sal"), "line": 3, "column": 15})], engines)
        # 다중 파일 모듈만 `_at` 진입점을 쓴다. 단일 파일 모듈의 태스크 연산은 이전 행·열 ABI 그대로다. 기록 가능한
        # 진입 래퍼는 둘 다 경로 표를 받으며, 단일 파일 모듈의 표에는 시작 소스 하나만 있다.
        self.task_entry("ops::capacity(1).await;")
        linked = invoke("emit-llvm", self.source).stdout
        self.assertIn("@salus.sources = private unnamed_addr constant [4 x ptr]", linked)
        self.assertIn("call i32 @salus_channel_new_at(i32 %", linked)
        self.assertRegex(linked, r"call i32 @salus_tasks_main_native\(i32 %argc, ptr %argv, ptr @salus\.entry, "
                                 r"ptr @salus\.sources, i32 4, ")
        single = invoke("emit-llvm", ROOT / "examples/cpu_jobs.sal").stdout
        self.assertIn("@salus.sources = private unnamed_addr constant [1 x ptr]", single)
        self.assertIn("ptr @salus.sources, i32 1, ", single)
        self.assertNotRegex(single, r"@salus_(?:channel|scope|job|timed|task|sleep|clock|atomic)_\w*_at\(|"
                                    r"@salus_tasks_main(?:_sources|_located|_path|_pinned)?\(")

    # 가져온 모듈 안의 원자 변수 경쟁을 탐색하고, 목격한 실패 경로를 지문과 함께 네이티브 실행 파일에 고정한다.
    def test_witnessed_schedules_of_imported_tasks_replay_natively_without_their_sources(self):
        root = self.modules({"lib/race.sal": (
            "module lib.race;\nasync fn write(cell: AtomicI32) { cell.store(1); }\n"
            "async fn read(cell: AtomicI32, out: Channel<i32>) { out.send(cell.load()).await; }\n"
            "export async fn observe() -> i32 {\n    let cell = AtomicI32::new(0);\n"
            "    let out = channel::bounded(1);\n"
            "    task::scope(async |s| { s.spawn(write(cell)); s.spawn(read(cell, out)); }).await;\n"
            "    let v = out.recv().await;\n    100 / v\n}\n")})
        library = root / "lib/race.sal"
        self.write("module experiment;\nimport lib.race;\nasync fn main() {\n    io::println(race::observe().await);\n}\n")
        failure = f"{library}:9:9: [E_RUNTIME] i32 division by zero\n"
        reports = []
        for engine in ("ast", "mir"):
            explored = invoke("run", "--engine", engine, "--explore-schedules", "--fingerprint", self.source)
            self.assertEqual((explored.returncode, explored.stderr), (1, failure), explored)
            reports.append(json.loads(explored.stdout))
        self.assertEqual(reports[0], reports[1])
        report = reports[0]
        self.assertEqual(report["linked"], {"debugger": False, "sources": [str(self.source), str(library)]})
        self.assertEqual(report["outcomes"], [{"result": None, "runs": 2, "schedulePath": "v1"}])
        self.assertEqual({k: report["failure"][k] for k in ("file", "line", "column")},
                         {"file": str(library), "line": 9, "column": 9})
        pinned = ["--expect-replay", report["fingerprint"]]
        for path, expected in ((report["failure"]["schedulePath"], (1, "", failure)), ("v1", (0, "100\n", ""))):
            binary = self.source.parent / f"pinned {len(path)}"
            built = invoke("build", "-o", binary, "--schedule-path", path, *pinned, self.source)
            self.assertEqual(built.returncode, 0, built)
            for engine in ("ast", "mir"):
                run = invoke("run", "--engine", engine, "--schedule-path", path, *pinned, self.source)
                self.assertEqual((run.returncode, run.stdout, run.stderr), expected)
            run = subprocess.run([binary], capture_output=True, text=True, timeout=10)
            self.assertEqual((run.returncode, run.stdout, run.stderr), expected)
        # 의존 모듈만 바뀌어도 지문이 다르므로 고정 빌드를 거부한다.
        original = library.read_text(encoding="utf-8")
        library.write_text(original.replace("100 / v", "1000 / v"), encoding="utf-8")
        changed = self.source.parent / "changed"
        refused = invoke("build", "-o", changed, "--schedule-path", "v1", *pinned, self.source)
        self.assertEqual((refused.returncode, refused.stderr), (2, "salus: replay source has changed\n"))
        self.assertFalse(changed.exists())
        # 실행 파일은 원래 경로를 문자열로 담으므로, 소스를 지우거나 옮겨도 같은 진단을 낸다.
        library.unlink()
        self.source.rename(self.source.with_name("moved.sal"))
        binary = self.source.parent / f"pinned {len(report['failure']['schedulePath'])}"
        run = subprocess.run([binary], capture_output=True, text=True, timeout=10)
        self.assertEqual((run.returncode, run.stdout, run.stderr), (1, "", failure))

    # 파일 소유권 제한만 없앴다. 계약·단언·소멸자·동기 함수·CPU 잡의 효과 규칙과 spawn의 이동 규칙은 모듈을 건너도 같다.
    def test_task_rules_still_apply_inside_and_across_imported_modules(self):
        root = self.modules({
            "lib/clock.sal": "module lib.clock;\nexport fn tick() -> i32 { time::now() }\n"
                             "export fn later() -> i32 { tick() + 1 }\n",
            "rules/contract.sal": "module rules.contract;\nimport lib.clock;\n"
                                  "export fn guarded(n: i32) -> i32 pre(clock::later() >= 0) { n }\n",
            "rules/probe.sal": "module rules.probe;\nexport fn checked() { assert(time::now() == 0); }\n",
            "rules/drop.sal": "module rules.drop;\nstruct Hold { ~Hold() { task::scope(async |s| { }).await; } }\n",
            "rules/sync.sal": "module rules.sync;\nexport fn run() { task::scope(async |s| { }).await; }\n",
            "rules/moves.sal": "module rules.moves;\nstruct Token { v: i32; }\nasync fn take(t: Token) { }\n"
                               "export async fn run() { let t = Token { v: 1 }; "
                               "task::scope(async |s| { s.spawn(take(t)); }).await; }\n",
        })
        for header, body, path, line, column, code, text in (
                ("import rules.contract;", "", "rules/contract.sal", 3, 38, "E_TYPE",
                 "contract predicate calls `later`, which can run tasks"),
                ("import rules.probe;", "", "rules/probe.sal", 2, 30, "E_TYPE", "cannot read the clock"),
                ("import rules.drop;", "", "rules/drop.sal", 2, 52, "E_TYPE", "a destructor cannot use"),
                ("import rules.sync;", "", "rules/sync.sal", 2, 46, "E_TYPE", "declare `async fn run`"),
                ("import rules.moves;", "", "rules/moves.sal", 4, 86, "E_MOVE", "spawned tasks receive copies only"),
                ("import lib.clock;\nasync fn job() { task::scope(async |s| { s.spawn_parallel(clock::later()); }).await; }",
                 "", None, 3, 59, "E_TYPE", "CPU job submission calls `later`")):
            with self.subTest(header=header):
                self.entry(header, body)
                result = invoke("check", self.source)
                where = root / path if path else self.source
                self.assertEqual(result.returncode, 1, result)
                self.assertTrue(result.stderr.startswith(f"{where}:{line}:{column}: [{code}] "), result.stderr)
                self.assertIn(text, result.stderr)

    # 즉시 실행되는 채널 생성·원자 연산·시계 읽기는 async가 필요 없다. 가져온 모듈의 동기 함수와 소멸자에서도 쓴다.
    def test_immediate_task_effects_run_in_synchronous_imported_functions_and_destructors(self):
        self.modules({"lib/now.sal": (
            "module lib.now;\n"
            "struct Guard { ~Guard() { let t = time::now(); trace::audit(f\"tick {t}\"); } }\n"
            "export fn seven() -> i32 {\n    let g = Guard {};\n    let c = channel::bounded(1);\n"
            "    let cell = AtomicI32::new(9);\n    cell.store(7);\n    cell.load() + time::now()\n}\n")})
        self.write("module experiment;\nimport lib.now;\nfn main() {\n    io::println(now::seven());\n}\n")
        self.assert_engines((0, "7\n", "audit:tick 0\n"))

    def test_modules_keep_identical_names_apart_and_never_use_a_library_main(self):
        self.modules({
            "lib/shape.sal": "module lib.shape;\nstruct Pair { a: i32; b: i32; }\nenum Kind { One, Two }\n"
                             "fn make() -> Pair { Pair { a: 1, b: 2 } }\n"
                             "export fn total() -> i32 { let p = make(); match Kind::Two { Kind::One => p.a, Kind::Two => p.a + p.b } }\n"
                             "export fn println(x: i32) -> i32 { x }\n"
                             "export fn main() { io::println(\"library main\"); }\n"
                             "#[test]\nfn library_case() { assert(total() == 3); }\n",
            "lib/other.sal": "module lib.other;\nexport fn total() -> i32 { 100 }\nfn make() -> i32 { 0 }\n",
        })
        self.write("module experiment;\nimport lib.shape;\nimport lib.other;\nstruct Pair { left: i32; }\n"
                   "enum Kind { Two, One }\nfn total() -> i32 { 1000 }\nfn make() -> i32 { 4 }\n"
                   "fn main() {\n    let p = Pair { left: make() };\n"
                   "    io::println(shape::total() + other::total() + total() + p.left + shape::println(1));\n"
                   "    match Kind::Two { Kind::Two => io::println(\"entry Two\"), Kind::One => io::println(\"entry One\") }\n}\n")
        expected = "1108\nentry Two\n"
        for engine in ("ast", "mir"):
            run = invoke("run", "--engine", engine, self.source)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, expected, ""))
        self.assertEqual(self.native(self.source).stdout, expected)
        self.assertEqual(self.suite("--list")["cases"], [])  # 가져온 모듈의 테스트는 시작 소스의 테스트가 아니다.
        self.write("module experiment;\nimport lib.shape;\nfn main() { shape::main(); }\n")
        self.assertEqual(invoke("run", self.source).stdout, "library main\n")
        # 라이브러리의 main과 #[test]는 시작 소스의 main을 대신하지 않는다.
        self.write("module experiment;\nimport lib.shape;\nfn helper() -> i32 { shape::total() }\n")
        missing = invoke("run", self.source)
        self.assertEqual((missing.returncode, missing.stdout), (1, ""))
        self.assertEqual(missing.stderr, f"{self.source}:1:1: [E_NAME] the program has no entry point; add `fn main() {{ ... }}`\n")
        self.assertEqual(invoke("check", self.source).returncode, 1)
        self.assertEqual(invoke("check", "--library", self.source).returncode, 0)

    def test_import_aliases_distinguish_equal_suffixes_and_preserve_nominal_identity(self):
        def rate(module, n):
            return (f"module {module};\nexport struct Dose {{ export value: i32; secret: i32; }}\n"
                    f"export fn get() -> Dose {{ Dose {{ value: {n}, secret: 0 }} }}\n"
                    "fn hidden() {}\nexport enum Mode { Off, On(i32) }\n")

        self.modules({
            "east/rate.sal": rate("east.rate", 2),
            "west/rate.sal": rate("west.rate", 33),
            "helper.sal": ("module helper;\nimport east.rate as upstream;\n"
                           "export fn forward() -> upstream::Dose { upstream::get() }\n"),
        })
        header = "import east.rate as clinic;\nimport west.rate as lab;\nimport east.rate as again;\nimport helper;"
        def entry(body):
            self.entry(header, body)

        entry("let a: again::Dose = helper::forward(); let b: lab::Dose = lab::get();\n"
              "    let mode: clinic::Mode = again::Mode::On(a.value);\n"
              "    let value = match mode { clinic::Mode::Off => 0, again::Mode::On(n) => n };\n"
              "    io::println(value); io::println(clinic::get().value); io::println(b.value);")
        good = self.source.read_bytes()
        formatted = self.fmt(good.replace(b"east.rate as clinic", b"east . rate /* bind */as   clinic"))
        self.assertEqual(formatted.returncode, 0, formatted.stderr)
        self.assertIn(b"import east.rate /* bind */ as clinic;\n", formatted.stdout)
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
        self.source.write_bytes(formatted.stdout)
        self.assertEqual(invoke("check", self.source).returncode, 0)
        expected = (0, "OUTPUT-CANARY\n2\n2\n33\n", "")
        for run in (invoke("run", "--engine", "ast", self.source), invoke("run", "--engine", "mir", self.source),
                    self.native(self.source)):
            self.assertEqual((run.returncode, run.stdout, run.stderr), expected)

        alias_hint = "this file uses `again`, `clinic`, `lab` for imports with that last name component"
        for body, code, clue in (
            ("rate::get();", "E_NAME", alias_hint),
            ("let x: rate::Dose = clinic::get();", "E_NAME", alias_hint),
            ("let x = rate::Mode::On(3);", "E_NAME", alias_hint),
            ("upstream::get();", "E_NAME", "`upstream`"),
            ("clinic::hidden();", "E_MODULE_PRIVATE", "`east.rate`"),
            ("let x = lab::get().secret;", "E_MODULE_PRIVATE", "`lab::Dose`"),
            ("let x: clinic::Dose = lab::get();", "E_TYPE", "east.rate::Dose but receives west.rate::Dose"),
        ):
            with self.subTest(body=body):
                entry(body)
                run = invoke("run", self.source)
                self.assertEqual((run.returncode, run.stdout), (1, ""), run.stderr)
                self.assertIn(f"[{code}]", run.stderr)
                self.assertIn(clue, run.stderr)

        if os.name == "posix":
            self.source.write_bytes(good)
            with self.live_debugger() as (child, prompt):
                self.source.write_bytes(good.replace(b"clinic", b"renamed"))
                self.assertIn("the linked source files, their module names, imports or load order changed", prompt("reload"))
                out, err = child.communicate(b"c\n", timeout=10)
                self.assertEqual((child.returncode, out.decode()), expected[:2], err)

    def test_named_reexports_preserve_identity_and_original_execution_across_engines(self):
        root = self.modules({
            "lib/model.sal": """module lib.model;
export struct Dose { export n: i32; secret: i32; }
export struct Plain { export n: i32; }
export enum Mode { Data(Dose), Idle }
export fn make() -> Dose { Dose { n: 7, secret: 99 } }
export fn crash() { assert(false); }
fn hidden() {}
struct Secret { n: i32; }
export fn exposes_secret() -> Secret { Secret { n: 1 } }
""",
            "api/core.sal": ("module api.core;\n"
                             "export import lib.model.{make as obtain, Dose as Reading, Mode, Plain, crash, exposes_secret};\n"),
            "api/report.sal": ("module api.report;\n"
                               "export import api.core.{obtain as get, Reading as Dose, Mode as Status, Plain, crash, exposes_secret};\n"),
        })
        manifest = root / "example.salproj"
        manifest.write_text(f'entry "{self.source.name}";\n', encoding="utf-8")
        original = """module experiment;
import api.report as front;
fn transport(d: front::Dose) -> front::Status { front::Status::Data(d) }
fn main() {
    io::println(front::Plain { n: 3 }.n);
    match transport(front::get()) {
        front::Status::Data(x) => io::println(x.n),
        front::Status::Idle => io::println(0),
    }
}
"""
        self.write(original)
        self.assertEqual(invoke("check", self.source).returncode, 0)
        for document, token, target in (
            (self.source, "get()", "api/report.sal"),
            (root / "api/report.sal", "obtain", "api/core.sal"),
            (root / "api/core.sal", "make", "lib/model.sal"),
        ):
            with self.subTest(document=document):
                inspected = invoke("inspect", "--project", manifest, document)
                self.assertEqual(inspected.returncode, 0, inspected.stderr)
                data = json.loads(inspected.stdout)
                row, column = next((i, line.index(token)) for i, line in enumerate(document.read_text().splitlines())
                                   if token in line)
                target_def = next(o["definition"] for o in data["occurrences"]
                                  if o["range"]["start"] == {"line": row, "character": column} and "definition" in o)
                self.assertEqual(data["definitionSources"][str(target_def["source"])]["path"], target)
        for run in (invoke("run", "--engine", "ast", self.source), invoke("run", "--engine", "mir", self.source),
                    self.native(self.source)):
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "3\n7\n", ""))
        self.write(original.replace("fn transport", "import lib.model as origin;\n"
                                    "fn same(value: origin::Dose) -> front::Dose { value }\nfn transport")
                   .replace("transport(front::get())", "transport(same(front::get()))"))
        self.assertEqual(invoke("run", self.source).stdout, "3\n7\n")
        for body, code, hint in (
            ("front::hidden();", "E_NAME", "api.report"),
            ("get();", "E_NAME", "front::get"),
            ("model::make();", "E_NAME", "not a built-in namespace"),
            ("let n = front::get().secret;", "E_MODULE_PRIVATE", "field `secret` of `front::Dose`"),
            ("let n = front::exposes_secret();", "E_MODULE_PRIVATE", "`lib.model::Secret`"),
        ):
            self.entry("import api.report as front;", body)
            run = invoke("run", self.source)
            self.assertEqual((run.returncode, run.stdout), (1, ""), run.stderr)
            self.assertIn(f"[{code}]", run.stderr)
            self.assertIn(hint, run.stderr)

        self.write("module experiment;\nimport api.report as front;\nfn main() { front::crash(); }\n")
        for run in (invoke("run", "--engine", "ast", self.source), invoke("run", "--engine", "mir", self.source),
                    self.native(self.source)):
            self.assertEqual((run.returncode, run.stdout), (1, ""), run.stderr)
            self.assertRegex(run.stderr, r"lib/model\.sal:6:\d+: \[E_RUNTIME\]")

        self.write(original)
        report = root / "api/report.sal"
        unformatted = report.read_bytes().replace(b".{", b" .  {  ").replace(b" as ", b"  as  ")
        formatted = self.fmt(unformatted)
        self.assertEqual(formatted.returncode, 0, formatted.stderr)
        self.assertIn(b"export import api.core.{ obtain as get, Reading as Dose,", formatted.stdout)
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
        report.write_bytes(formatted.stdout)
        self.assertEqual(invoke("run", manifest).stdout, "3\n7\n")
        self.assertEqual(invoke("check", "--library", "--project", manifest, report).returncode, 0)
        if os.name == "posix":
            with self.live_debugger(program=manifest) as (child, prompt):
                origin = root / "lib/model.sal"
                origin.write_bytes(origin.read_bytes().replace(b"n: 7", b"n: 8"))
                self.assertIn("(revision 2)", prompt("reload"))
                report.write_bytes(formatted.stdout.replace(b"as get", b"as changed"))
                self.assertIn("linked source files, their module names, imports or load order changed", prompt("reload"))
                out, err = child.communicate(b"c\n", timeout=10)
                self.assertEqual((child.returncode, out), (0, b"3\n8\n"), err)

    def test_named_reexport_diagnostics_use_exposed_and_requested_names(self):
        self.modules({
            "origin.sal": ("module origin;\nexport fn show() {}\nfn hidden() {}\n"
                           "export struct Ambiguous { value: i32; }\nexport fn Ambiguous() {}\n"),
            "bridge.sal": "module bridge;\nimport origin;\nexport fn local() {}\n",
            "cycle.sal": "module cycle;\nexport import experiment.{x};\n",
        })
        for declaration, code, hint in (
            ("export import origin.{hidden};", "E_MODULE_PRIVATE", "private to module `origin`"),
            ("export import origin.{missing};", "E_NAME", "no member `missing` to re-export"),
            ("export import bridge.{show};", "E_NAME", "no member `show` to re-export"),
            ("export import origin.{Ambiguous};", "E_NAME", "both a function and a type"),
            ("export import origin.{show as x, show as x};", "E_NAME", "re-export `x` conflicts"),
            ("export import origin.{show as main};", "E_NAME", "re-export `main` conflicts"),
            ("export import cycle.{x};", "E_MODULE_CYCLE", "`experiment` -> `cycle` -> `experiment`"),
            ("export import std.io.{println};", "E_MODULE_UNSUPPORTED", "only supported for local modules"),
            ("export import origin;", "E_SYNTAX", "named re-exports"),
            ("export import origin.{};", "E_SYNTAX", "a name to re-export"),
            ("export import origin.*;", "E_SYNTAX", "import name"),
        ):
            with self.subTest(declaration=declaration):
                self.entry(declaration)
                run = invoke("run", self.source)
                self.assertEqual((run.returncode, run.stdout), (1, ""), run.stderr)
                self.assertIn(f"[{code}]", run.stderr)
                self.assertIn(hint, run.stderr)
                if "origin.{hidden}" in declaration or "as main" in declaration:
                    token = "hidden" if "origin.{hidden}" in declaration else "main"
                    self.assertTrue(run.stderr.startswith(f"{self.source}:2:{declaration.index(token) + 1}: "),
                                    run.stderr)

    def test_project_checks_resolve_from_the_entry_directory_and_link_a_diamond_once(self):
        root = self.modules({
            "lib/base.sal": "module lib.base;\nexport fn one() -> i32 { 1 }\n",
            "lib/left.sal": "module lib.left;\nimport lib.base;\nexport fn value() -> i32 { base::one() + 10 }\n",
            "lib/right.sal": "module lib.right;\nimport lib.base;\nexport fn value() -> i32 { base::one() + 20 }\n",
            "checks/extra.sal": "module extra;\nimport lib.left;\n#[test]\nfn left_value() { assert(left::value() == 11); }\n",
        })
        self.write("module experiment;\nimport lib.left;\nimport lib.right;\n"
                   "fn main() { io::println(left::value() + right::value()); }\n")
        ir = invoke("emit-llvm", self.source)
        self.assertEqual(ir.returncode, 0, ir)
        # main, left::value, right::value, base::one이다. base를 두 번 읽으면 함수가 하나 더 생긴다.
        self.assertEqual(len(re.findall(r"^define internal \S+ @salus\.fn\.\d+\(", ir.stdout, re.M)), 4)
        self.assertEqual(invoke("run", self.source).stdout, "32\n")
        proj = root / "modules.salproj"
        proj.write_text('entry "case.sal";\nchecks "checks";\n', encoding="utf-8")
        report = self.suite("--engines=both", target=proj)
        self.assertEqual([(c["name"], c["status"]) for c in report["cases"]], [("left_value", "passed")])
        self.assertEqual(invoke("verify", proj).returncode, 0)
        # 같은 파일을 직접 주면 그 파일의 디렉터리가 모듈 뿌리다. 프로젝트 밖의 실행은 명시적으로 실패한다.
        direct = self.suite(target=root / "checks/extra.sal", status=1)
        self.assertEqual([(e["line"], e["column"], e["code"]) for e in direct["errors"]], [(2, 8, "E_MODULE_NOT_FOUND")])

    # 편집기의 선택 실행은 test --project로 프로젝트의 모듈 뿌리만 빌린다. 고른 파일·이름 밖의 테스트는
    # 실행하지 않으며, 이 프로젝트에 속하지 않는 대상이나 두 번째 프로젝트는 명시적으로 거부한다.
    def test_project_option_runs_only_the_selected_check_with_the_entry_module_root(self):
        top = self.source.parent / "작업 dir"
        files = {
            "src/app.sal": "module app;\nimport mods.b;\nfn main() { io::println(b::two()); }\n",
            "src/mods/b.sal": "module mods.b;\nexport fn two() -> i32 { 2 }\n#[test]\nfn valid() { assert(false); }\n",
            "src/mods/a.sal": "module mods.a;\nimport mods.b;\n#[test]\nfn valid() { assert(b::two() == 2); }\n"
                              "#[test]\nfn broken() { assert(false); }\n",
            "elsewhere/c.sal": "module c;\n#[test]\nfn valid() { }\n",
            "p.salproj": 'entry "src/app.sal";\nchecks "src/mods";\n',
            "q.salproj": 'entry "elsewhere/c.sal";\nchecks "elsewhere";\n',
        }
        for name, text in files.items():
            (top / name).parent.mkdir(parents=True, exist_ok=True)
            (top / name).write_text(text, encoding="utf-8")
        chosen, proj = top / "src/mods/a.sal", top / "p.salproj"
        # 프로젝트 없이 고르면 a.sal의 디렉터리가 뿌리라서 mods/mods/b.sal을 찾는다.
        alone = self.suite("--filter", "valid", target=chosen, status=1)
        self.assertEqual([e["code"] for e in alone["errors"]], ["E_MODULE_NOT_FOUND"])
        for engines in ("ast", "mir", "native", "both"):
            report = self.suite("--engines=" + engines, "--project", proj, "--filter", "valid", target=chosen)
            self.assertEqual([(c["file"], c["name"], c["status"]) for c in report["cases"]],
                             [(str(chosen), "valid", "passed")], engines)
            self.assertEqual(report["errors"], [])
        # 필터가 없으면 고른 파일의 테스트만 돈다. b.sal의 같은 이름 실패 테스트는 섞이지 않는다.
        whole = self.suite("--project", proj, target=chosen, status=1)
        self.assertEqual([(c["name"], c["status"]) for c in whole["cases"]], [("valid", "passed"), ("broken", "failed")])
        # 디렉터리를 주면 그 디렉터리 안의 checks 소스만 실행하며 뿌리는 여전히 entry의 디렉터리다.
        folder = self.suite("--project", proj, "--filter", "valid", target=top / "src/mods", status=1)
        self.assertEqual(sorted((Path(c["file"]).name, c["status"]) for c in folder["cases"]),
                         [("a.sal", "passed"), ("b.sal", "failed")])
        # 상대 경로 대상도 같은 소속 규칙을 따른다.
        relative = subprocess.run([str(BINARY), "test", "--json", "--project", "p.salproj", "--filter", "valid",
                                   "src/mods/a.sal"], capture_output=True, text=True, timeout=12, cwd=top)
        self.assertEqual(relative.returncode, 0, relative)
        self.assertEqual(json.loads(relative.stdout)["cases"][0]["status"], "passed")
        listed = self.suite("--list", "--project", proj, target=chosen)
        self.assertEqual([c["name"] for c in listed["cases"]], ["valid", "broken"])
        missing = self.suite("--project", proj, "--filter", "absent", target=chosen, status=1)
        self.assertEqual([e["code"] for e in missing["errors"]], ["E_TEST_NONE"])
        # 모순된 조합은 실행 전에 거부한다.
        for args, text in ((["--project", proj, top / "elsewhere/c.sal"], "neither the project entry"),
                           (["--project", top / "q.salproj", chosen], "neither the project entry"),
                           (["--project", proj, top / "q.salproj"], "cannot be combined"),
                           (["--project", chosen, chosen], "expects a .salproj"),
                           (["--project", proj, "--project", proj, chosen], "invalid test option")):
            refused = invoke("test", "--json", *args)
            self.assertEqual((refused.returncode, refused.stdout), (2, ""), refused)
            self.assertIn(text, refused.stderr)
        broken = invoke("test", "--json", "--project", top / "absent.salproj", chosen)
        self.assertEqual(broken.returncode, 2)
        self.assertEqual([e["code"] for e in json.loads(broken.stdout)["errors"]], ["E_PROJECT_IO"])
        # 매니페스트를 대상으로 주는 기존 방식은 checks 전체를 실행한다.
        self.assertEqual(len(self.suite(target=proj, status=1)["cases"]), 3)

    # 가져온 모듈의 쓰지 않는 공개 구조체·열거형과 async 도우미는 다른 공개 함수의 사용을 막지 않는다.
    def test_independent_declarations_coexist_with_an_exported_scalar_function(self):
        root = self.modules({"lib/util.sal": (
            "module lib.util;\nexport struct Pair { a: i32; b: i32; }\nexport enum Mode { On, Off }\n"
            "async fn helper(n: i32) -> i32 { return 10 / n; }\n"
            "export async fn fetch(n: i32) -> i32 { return helper(n).await + 1; }\n"
            "export fn make(n: i32) -> Pair { Pair { a: n, b: n } }\n"
            "export fn sum(n: i32) -> i32 {\n    let p = make(n);\n"
            "    match Mode::On { Mode::On => p.a + p.b, Mode::Off => 0 }\n}\n")})
        library = root / "lib/util.sal"
        self.entry("import std.io;\nimport lib.util;", "io::println(util::sum(21));")
        for engine in ("ast", "mir"):
            run = invoke("run", "--engine", engine, self.source)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "OUTPUT-CANARY\n42\n", ""))
        native = self.native(self.source)
        self.assertEqual((native.returncode, native.stdout, native.stderr), (0, "OUTPUT-CANARY\n42\n", ""))
        # 다른 모듈의 async fn도 await로 부를 수 있고, 그 안의 실패는 모듈의 위치로 보고한다.
        self.write("module experiment;\nimport std.io;\nimport lib.util;\n"
                   "export async fn main() { io::println(util::fetch(ARG).await); }\n".replace("ARG", "5"))
        for engine in ("ast", "mir"):
            self.assertEqual(invoke("run", "--engine", engine, self.source).stdout, "3\n")
        self.assertEqual(self.native(self.source).stdout, "3\n")
        self.write(self.source.read_text(encoding="utf-8").replace("fetch(5)", "fetch(0)"))
        failure = f"{library}:4:44: [E_RUNTIME] i32 division by zero\n"
        for engine in ("ast", "mir"):
            self.assertEqual(invoke("run", "--engine", engine, self.source).stderr, failure)
        self.assertEqual(self.native(self.source).stderr, failure)
        # 함수 본문은 쓰지 않아도 검사한다.
        text = library.read_text(encoding="utf-8")
        library.write_text(text + "async fn unused() -> i32 { return true; }\n", encoding="utf-8")
        unused = invoke("check", self.source)
        self.assertTrue(unused.stderr.startswith(f"{library}:11:35: [E_TYPE] "), unused.stderr)

    # 편집기는 저장한 경로를 이름으로 주고 편집 버퍼를 표준 입력으로 보낸다. 디스크의 시작 파일은 읽지 않는다.
    def test_stdin_with_a_saved_path_checks_the_buffer_against_modules_on_disk(self):
        root = self.source.parent / "작업 dir"
        (root / "lib").mkdir(parents=True)
        library = root / "lib/util.sal"
        library.write_text("module lib.util;\nexport fn twice(n: i32) -> i32 { n + n }\n", encoding="utf-8")
        entry = root / "app.sal"
        entry.write_text("module app;\nfn main() { let stale = missing; }\n", encoding="utf-8")
        buffer = b"module app;\nimport std.io;\nimport lib.util;\nfn main() { io::println(util::twice(1)); }\n"
        def check(name, data=buffer, cwd=None, *flags):
            return subprocess.run([str(BINARY), "check", *flags, "--stdin", str(name)], input=data,
                                  capture_output=True, text=False, cwd=cwd, timeout=5)
        self.assertEqual(check(entry).returncode, 0, check(entry))
        self.assertEqual(check(Path("작업 dir") / "app.sal", cwd=self.source.parent).returncode, 0)
        wrong = check(entry, buffer.replace(b"twice(1)", b"twice(true)"))
        self.assertTrue(wrong.stderr.decode().startswith(f"{entry}:4:37: [E_TYPE] "), wrong.stderr)
        library.write_text("module lib.util;\nexport fn twice(n: i32) -> i32 { true }\n", encoding="utf-8")
        foreign = check(entry)
        self.assertEqual(foreign.stderr.decode(),
                         f"{library}:2:34: [E_TYPE] return value of `twice` expects i32 but receives bool\n")
        # 디렉터리 없는 이름은 작업 디렉터리를 모듈 뿌리로 쓰지 않는다.
        self.assertIn(b"[E_MODULE_UNSUPPORTED]", check("app.sal", cwd=root).stderr)
        library.write_text("module lib.util;\nexport fn twice(n: i32) -> i32 { n + n }\n", encoding="utf-8")
        # 프로젝트의 checks 소스는 entry의 디렉터리에서 모듈을 찾는다.
        (root / "checks").mkdir()
        extra = root / "checks/extra.sal"
        test = b"module extra;\nimport lib.util;\n#[test]\nfn doubled() { assert(util::twice(2) == 4); }\n"
        proj = root / "app.salproj"
        proj.write_text('entry "app.sal";\nchecks "checks";\n', encoding="utf-8")
        alone = check(extra, test, None, "--library")
        self.assertTrue(alone.stderr.decode().startswith(f"{extra}:2:8: [E_MODULE_NOT_FOUND] "), alone.stderr)
        self.assertEqual(check(extra, test, None, "--library", "--project", str(proj)).returncode, 0)
        extra.write_bytes(test)
        self.assertEqual(invoke("check", "--library", "--project", proj, extra).returncode, 0)
        usage = invoke("check", "--project", root / "app.sal", extra)
        self.assertEqual(usage.returncode, 2)

    # 연결한 프로그램의 탐색 보고서는 실패가 시작 소스에서 났어도 연결 정보와 실패 파일을 담는다.
    def test_schedule_reports_mark_linked_programs_for_command_line_replay(self):
        root = self.modules({"lib/calc.sal": "module lib.calc;\nexport fn divide(n: i32) -> i32 {\n    100 / n\n}\n"})
        library = root / "lib/calc.sal"
        for body, file, line in (("let q = calc::divide(0);", library, 3),
                                 ("let q = calc::divide(1); assert(q == 1);", self.source, 5)):
            with self.subTest(body=body):
                self.entry("import lib.calc;", body)
                explored = invoke("run", "--engine", "mir", "--explore-schedules", "--fingerprint", self.source)
                report = json.loads(explored.stdout)
                self.assertEqual(report["linked"], {"debugger": False, "sources": [str(self.source), str(library)]})
                self.assertEqual((report["failure"]["file"], report["failure"]["line"]), (str(file), line))
                replay = invoke("run", "--engine", "mir", "--schedule-path", report["failure"]["schedulePath"],
                                "--expect-replay", report["fingerprint"], self.source)
                self.assertEqual(replay.returncode, 1)
                self.assertTrue(replay.stderr.startswith(f"{file}:{line}:"), replay.stderr)
                # 탐색기는 여전히 debugger:false를 보고하지만, 일반 디버거는 같은 경로·지문을 고정해 실패한 파일의 줄에서 멈춘다.
                debug = subprocess.run([str(BINARY), "debug", "--schedule-path", report["failure"]["schedulePath"],
                                        "--expect-replay", report["fingerprint"], str(self.source)],
                                       input="panic on\nc\nbt\nc\n", capture_output=True, text=True, timeout=10)
                self.assertEqual((debug.returncode, debug.stdout), (1, "OUTPUT-CANARY\n"), debug)
                self.assertNotIn("[E_MODULE_UNSUPPORTED]", debug.stderr)
                self.assertRegex(debug.stderr, rf"\[panic\] \[E_RUNTIME\] \w+ \S+ at {re.escape(str(file))}:{line}:")
        self.write("module single;\nfn main() { assert(false); }\n")
        single = json.loads(invoke("run", "--explore-schedules", self.source).stdout)
        self.assertNotIn("linked", single)
        self.assertNotIn("file", single["failure"])

    # 소스 목록 판 1을 협상한 탐색(--fingerprint --debug-sources 1)만 연결 보고서에 debugger:true를 쓴다. 다른 바이트·종료
    # 코드·진단은 협상하지 않은 탐색과 같고, 기본 엔진(AST)·명시한 AST·MIR이 같은 보고서를 낸다. 그 경로·지문은 MIR
    # 디버거가 실패한 모듈의 줄에서 재생한다. 실제 부모 판 CLI(SALUS_BASELINE_SCHEDULE_COMPILER)가 있으면 기본 바이트와
    # 새 문법의 거부 모양을 대조한다.
    def test_negotiated_schedule_reports_open_linked_paths_in_the_debugger_for_both_engines(self):
        check = "module lib.NAME;\nexport fn check(count: i32) {\n    assert(count == 2);\n}\n"
        root = self.modules({
            "lib/race.sal": "module lib.race;\n\nexport fn increment(cell: AtomicI32) {\n    let previous = cell.load();\n"
                            "    cell.store(previous + 1);\n}\n\nexport async fn update(cell: AtomicI32) { increment(cell); }\n",
            "lib/left.sal": check.replace("NAME", "left"), "lib/right.sal": check.replace("NAME", "right")})
        self.write("module app;\nimport std.io;\nimport lib.race;\nimport lib.left;\nimport lib.right;\n\n"
                   "export async fn main() -> i32 {\n    let gate = text::field(io::read_line(), \"|\", 0);\n"
                   "    let cell = AtomicI32::new(0);\n    task::scope(async |s| {\n        s.spawn(race::update(cell));\n"
                   "        s.spawn(race::update(cell));\n    }).await;\n    let count = cell.load();\n"
                   "    if gate == \"LEFT\" { left::check(count); }\n    if gate == \"RIGHT\" { right::check(count); }\n"
                   "    io::println(count);\n    count\n}\n")
        fixture = root / "input ${x}.txt"
        baseline = os.environ.get("SALUS_BASELINE_SCHEDULE_COMPILER")
        def invoke(*args):  # 보고서 바이트를 그대로 비교한다.
            return subprocess.run([str(BINARY), *map(str, args)], capture_output=True, timeout=30)
        for data, code, failed in ((b"", 3, None), (b"LEFT|EXPLORE-CANARY\n", 1, "left"), (b"RIGHT|EXPLORE-CANARY\n", 1, "right")):
            fixture.write_bytes(data)
            reports = []
            for engine in ([], ["--engine", "ast"], ["--engine", "mir"]):
                with self.subTest(data=data, engine=engine):
                    base = ["run", *engine, "--explore-schedules", "--input", fixture]
                    plain = invoke(*base, "--fingerprint", self.source)
                    for order in (["--debug-sources", "1", "--fingerprint"], ["--fingerprint", "--debug-sources", "1"]):
                        negotiated = invoke(*base, *order, self.source)
                        self.assertEqual((negotiated.returncode, negotiated.stderr), (plain.returncode, plain.stderr))
                        self.assertEqual(negotiated.stdout, plain.stdout.replace(b'"linked":{"debugger":false,',
                                                                                b'"linked":{"debugger":true,', 1))
                    self.assertEqual(plain.returncode, code)
                    self.assertNotIn(b"EXPLORE-CANARY", plain.stdout + plain.stderr)
                    if baseline:
                        before = subprocess.run([baseline, *map(str, base), "--fingerprint", str(self.source)],
                                                capture_output=True, timeout=30)
                        self.assertEqual((before.returncode, before.stdout, before.stderr),
                                         (plain.returncode, plain.stdout, plain.stderr))
                    reports.append(json.loads(negotiated.stdout))
            self.assertEqual(reports[0], reports[1])
            self.assertEqual(reports[1], reports[2])
            report = reports[0]
            self.assertEqual(report["linked"]["debugger"], True)
            if failed:
                module = str(root / f"lib/{failed}.sal")
                self.assertEqual((report["failure"]["file"], report["failure"]["line"]), (module, 3))
                path = report["failure"]["schedulePath"]
            else:
                # 상한(종료 코드 3)에 걸린 탐색이 찾은 드문 결과 1도 그 경로로 디버거에서 같은 결과가 된다.
                self.assertTrue(report["runLimit"])
                path = next(o["schedulePath"] for o in report["outcomes"] if o["result"] == 1)
            debug = subprocess.run([str(BINARY), "debug", "--schedule-path", path, "--expect-replay", report["fingerprint"],
                                    "--input", str(fixture), str(self.source)], input="panic on\nc\nbt\nc\n",
                                   capture_output=True, text=True, timeout=10)
            if failed:
                self.assertEqual(debug.returncode, 1, debug)
                self.assertRegex(debug.stderr, rf"\[panic\] \[E_RUNTIME\] \w+ lib\.{failed}::check at {re.escape(module)}:3:")
            else:
                self.assertEqual((debug.returncode, debug.stdout), (0, "1\n"), debug)
            # 입력 한 바이트를 바꾸면 그 지문은 첫 정지·출력 전에 거부한다.
            fixture.write_bytes(data[:-2] + b"X\n" if data else b"\n")
            stale = subprocess.run([str(BINARY), "debug", "--schedule-path", path, "--expect-replay", report["fingerprint"],
                                    "--input", str(fixture), str(self.source)], input="c\n", capture_output=True, text=True,
                                   timeout=10)
            self.assertEqual((stale.returncode, stale.stdout, stale.stderr), (2, "", "salus: replay input has changed\n"))
        # 단일 소스 보고서는 협상해도 바이트가 같다(linked가 없다).
        self.write("module single;\nfn main() { assert(false); }\n")
        for engine in ([], ["--engine", "mir"]):
            plain = invoke("run", *engine, "--explore-schedules", "--fingerprint", self.source)
            negotiated = invoke("run", *engine, "--explore-schedules", "--fingerprint", "--debug-sources", "1", self.source)
            self.assertEqual((negotiated.returncode, negotiated.stdout, negotiated.stderr),
                             (plain.returncode, plain.stdout, plain.stderr))
        # 값·중복·오용은 사용법 오류(종료 코드 2, 빈 출력)이고, AST의 --trace-mir 거부와 replay --info의 별도 문법은 그대로다.
        for args, problem in (
                (["--explore-schedules", "--debug-sources", "1"], "--debug-sources requires --fingerprint"),
                (["--debug-sources", "1"], "--debug-sources requires --explore-schedules"),
                (["--explore-schedules", "--fingerprint", "--debug-sources", "2"],
                 "unsupported --debug-sources protocol (this salus supports 1)"),
                (["--explore-schedules", "--fingerprint", "--debug-sources", "1", "--debug-sources", "1"],
                 "unknown, incomplete or repeated option '--debug-sources'"),
                (["--explore-schedules", "--fingerprint", "--debug-sources"],
                 "unknown, incomplete or repeated option '--debug-sources'"),
                (["--explore-schedules", "--fingerprint", "--debug-sources", "1", "--trace-mir"],
                 "--trace-mir requires a MIR backend")):
            with self.subTest(args=args):
                refused = invoke("run", *args, self.source)
                self.assertEqual((refused.returncode, refused.stdout), (2, b""))
                self.assertTrue(refused.stderr.startswith(f"salus: {problem}\nusage: salus check ".encode()), refused.stderr)
        for command in ("debug", "build", "emit-llvm"):
            refused = invoke(command, "--debug-sources", "1", self.source)
            self.assertTrue(refused.stderr.startswith(b"salus: unknown, incomplete or repeated option '--debug-sources'\n"))
        self.assertEqual(invoke("replay", self.source, "--debug-sources", "1").stderr.splitlines()[0],
                         b"salus: --debug-sources requires --info")
        if baseline:
            old = subprocess.run([baseline, "run", "--engine", "mir", "--explore-schedules", "--debug-sources", "1",
                                  "--fingerprint", str(self.source)], capture_output=True, timeout=10)
            self.assertEqual((old.returncode, old.stdout), (2, b""))
            self.assertTrue(old.stderr.startswith(
                b"salus: unknown, incomplete or repeated option '--debug-sources'\nusage: salus check "))

    # ----- 로컬 모듈을 연결한 프로그램의 디버거 -----------------------------------------------------
    # review/g2-coverage/linked의 ward/left.sal과 ward/right.sal은 5행 5열에 같은 지역 이름 n을 가진 같은 문장이 있다.
    # 로더 순서(진단·--trace-mir와 같다)는 0 app.sal, 1 ward/left.sal, 2 care/res.sal, 3 ward/right.sal이다.

    def linked_debug(self, entry, commands, *flags, tree=None):
        root = tree or self.source.parent / "linked"
        if not root.exists():
            shutil.copytree(ROOT / "review/g2-coverage/linked", root,
                            ignore=shutil.ignore_patterns("*.py", "__pycache__"))
        return root, subprocess.run([str(BINARY), "debug", *map(str, flags), str(root / entry)], input=commands,
                                    capture_output=True, text=True, timeout=10)

    def test_linked_terminal_breakpoints_keep_same_coordinates_in_different_modules_apart(self):
        root, first = self.linked_debug("app.sal", "sources\nb 1:5 if n == 3\nb 3:5 if n == 3\nb 5\nb 2:5 if n == 3\n"
                                        "b 9:5\nb 0:7\nb\nc\nbt\nlocals\nc\nbt\nlocals\nd 3:5\nd 3:5\nb\nc\n")
        app, left, res, right = (str(root / name) for name in ("app.sal", "ward/left.sal", "care/res.sal", "ward/right.sal"))
        self.assertEqual((first.returncode, first.stdout), (0, "body\n"), first)
        transcript = first.stderr.replace("(salus) ", "")
        self.assertTrue(transcript.startswith(f"Salus debugger: {app}, 14 executable lines in 4 linked source files "
                                              "(type 'sources')."), transcript)
        for expected in [
                f"0 {app} (entry)\n1 {left} (module ward.left)\n2 {res} (module care.res)\n3 {right} (module ward.right)\n",
                f"breakpoint at {left}:5 [conditional]\nbreakpoint at {right}:5 [conditional]\nbreakpoint at {app}:5\n",
                # 소멸자의 5행에는 n이 없다. 조건은 그 파일의 그 줄에서 보이는 이름으로만 검사한다.
                "a condition name is outside the scope of this line\n",
                "unknown source ID '9'; type 'sources' to list them\n",
                f"{app}:7 has no executable statement\n",
                f"breakpoints at {app}:5, {left}:5 [conditional], {right}:5 [conditional]\n",
                f"[breakpoint] twice at {app}:5:5 (task 1, frame 4)\n#0 twice at {app}:5:5 (frame 4)\n"
                f"#1 main at {app}:11:5 (frame 1)\n  n: i32 = 1\n",
                # 왼쪽 모듈의 같은 줄(n == 2)은 지나간다. 줄 번호만 비교했다면 여기서 멈췄다.
                f"[breakpoint] ward.right::twice at {right}:5:5 (task 1, frame 6)\n"
                f"#0 ward.right::twice at {right}:5:5 (frame 6)\n#1 main at {app}:11:5 (frame 1)\n  n: i32 = 3\n"
                f"deleted the breakpoint at {right}:5\nno breakpoint at {right}:5\n"
                f"breakpoints at {app}:5, {left}:5 [conditional]\n"]:
            self.assertIn(expected, transcript)
        self.assertEqual(transcript.count("[breakpoint]"), 2)
        self.assertNotIn("ward.left::twice at", transcript)
        # 적중 횟수도 파일마다 따로 센다. 같은 줄 번호를 공유하면 오른쪽 규칙은 두 번째 방문이 되어 멈추지 않는다.
        _, counted = self.linked_debug("app.sal", "b 1:5 hit 1\nb 3:5 hit 1\nc\nc\nc\n")
        self.assertEqual(counted.returncode, 0, counted)
        self.assertEqual(re.findall(r"\[breakpoint\] (\S+) at (\S+?):(\d+):", counted.stderr),
                         [("ward.left::twice", left, "5"), ("ward.right::twice", right, "5")])
        # 조건의 실행 오류는 규칙이 걸린 파일의 위치로 한 번 알리고 그 방문을 건너뛴다.
        _, faulted = self.linked_debug("app.sal", "b 1:5 if 8 / (n - 2) == 1\nb 3:5 if 8 / (n - 2) == 8\nc\nc\n")
        self.assertEqual(faulted.returncode, 0, faulted)
        self.assertIn(f"condition error at {left}:5; skipped this visit\n", faulted.stderr)
        self.assertEqual(re.findall(r"\[breakpoint\] (\S+) at (\S+?):", faulted.stderr), [("ward.right::twice", right)])
        # 시작 소스만 쓰는 b LINE은 이전 의미 그대로다. 디버거 없는 MIR 실행과 같은 출력이다.
        _, entry = self.linked_debug("app.sal", "b 11 if true\nc\nc\n")
        self.assertIn(f"[breakpoint] main at {app}:11:5", entry.stderr)
        self.assertEqual(entry.stdout, invoke("run", "--engine", "mir", root / "app.sal").stdout)

    def test_linked_terminal_steps_across_modules_and_stops_on_library_panics_and_writes(self):
        root, unwind = self.linked_debug("unwind.sal", "panic on\ns\ns\no\nn\ns\nc\nbt\nlocals\nreload\nc\n")
        main, left, right = (str(root / name) for name in ("unwind.sal", "ward/left.sal", "ward/right.sal"))
        self.assertEqual((unwind.returncode, unwind.stdout), (1, "body\n"), unwind)
        steps = re.findall(r"\[(step|panic)\][^\n]*? (\S+) at (\S+?):(\d+):(\d+) ", unwind.stderr)
        self.assertEqual(steps, [("step", "main", main, "5", "5"), ("step", "ward.left::make", left, "7", "44"),
                                 ("step", "main", main, "6", "5"), ("step", "main", main, "7", "5"),
                                 ("step", "ward.right::check", right, "9", "58"),
                                 ("panic", "ward.right::check", right, "9", "58")])
        self.assertIn(f"#0 ward.right::check at {right}:9:58 (frame 3)\n#1 main at {main}:7:13 (frame 1)\n"
                      "(salus)   g: care.res::Guard = <opaque>\n  ok: bool = false\n", unwind.stderr)
        # 바뀐 바이트가 없으면 같은 판이다(여러 파일 핫 리로드는 아래 시험들).
        self.assertIn("source is unchanged", unwind.stderr)
        self.assertTrue(unwind.stderr.endswith(f"audit:unwound\n{right}:9:58: [E_RUNTIME] assertion failed\n"), unwind.stderr)
        _, tasks = self.linked_debug("tasks.sal", "b 7\nc\nwatch cell\nc\nbt\nc\n")
        clock = str(root / "care/clock.sal")
        self.assertEqual((tasks.returncode, tasks.stdout), (0, "timeout\n"), tasks)
        self.assertRegex(tasks.stderr, r"\[data breakpoint\] cell \(#\d+\) 0 -> 1 care\.clock::write at "
                                       + re.escape(clock) + r":15:10 \(task 3, frame \d+\)\n\(salus\) #0 care\.clock::write")
        # 디버거의 --trace-mir는 같은 파일 번호의 JSON 적중을 쓴다.
        _, traced = self.linked_debug("app.sal", "c\n", "--trace-mir", "--schedule", "store-first")
        self.assertEqual(traced.returncode, 0, traced)
        hits = [json.loads(line[4:]) for line in traced.stderr.splitlines() if line.startswith("hit {")]
        self.assertEqual({(hit["file"], hit["path"]) for hit in hits} >= {(1, str(root / "ward/left.sal")),
                                                                         (3, str(root / "ward/right.sal"))}, True)

    def test_linked_debug_pins_a_cooperative_schedule_and_rejects_changed_modules_before_any_stop(self):
        root = self.modules({
            "lib/race.sal": "module lib.race;\n\nexport fn increment(cell: AtomicI32) {\n    let previous = cell.load();\n"
                            "    cell.store(previous + 1);\n}\n\nexport async fn update(cell: AtomicI32) { increment(cell); }\n"})
        self.write("module app;\nimport lib.race;\nimport std.io;\n\nexport async fn main() -> i32 {\n"
                   "    let gate = io::read_line();\n    let cell = AtomicI32::new(0);\n    task::scope(async |s| {\n"
                   "        s.spawn(race::update(cell));\n        s.spawn(race::update(cell));\n    }).await;\n"
                   "    let count = cell.load();\n    assert(count == 2);\n    count\n}\n")
        fixture = root / "input.txt"
        fixture.write_text("GO|LINKED-INPUT-CANARY\n", encoding="utf-8")
        explored = invoke("run", "--engine", "mir", "--explore-schedules", "--fingerprint", "--input", fixture, self.source)
        report = json.loads(explored.stdout)
        self.assertEqual((report["status"], report["linked"]["debugger"]), ("panic", False))
        pinned = ["--schedule-path", report["failure"]["schedulePath"], "--expect-replay", report["fingerprint"],
                  "--input", fixture]
        race = str(root / "lib/race.sal")
        commands = "b 1:5 hit 2\npanic on\nc\nbt\nlocals\nc\nbt\nlocals\nc\n"
        debug = subprocess.run([str(BINARY), "debug", *map(str, pinned), str(self.source)], input=commands,
                               capture_output=True, text=True, timeout=10)
        self.assertEqual(debug.returncode, 1, debug)
        stops = re.findall(r"\[(breakpoint|panic)\][^\n]*? (\S+) at (\S+?):(\d+):\d+ \(task (\d+)", debug.stderr)
        # 두 번째 방문(작업 3)만 멈추고, 두 작업이 모두 0을 읽은 뒤 시작 소스의 단언이 실패한다.
        self.assertEqual(stops, [("breakpoint", "lib.race::increment", race, "5", "3"),
                                 ("panic", "main", str(self.source), "13", "1")])
        self.assertIn("  cell: AtomicI32 = <opaque>\n  previous: i32 = 0\n", debug.stderr)
        self.assertIn("  gate: str = <masked>\n", debug.stderr)
        self.assertIn("count: i32 = 1\n", debug.stderr)
        self.assertNotIn("LINKED-INPUT-CANARY", debug.stdout + debug.stderr)
        # 가져온 모듈을 바꾸면 결합 지문이 달라 디버거 배너·첫 정지·프로그램 효과 전에 거부한다.
        (root / "lib/race.sal").write_text((root / "lib/race.sal").read_text(encoding="utf-8") + "// edited\n",
                                           encoding="utf-8")
        changed = subprocess.run([str(BINARY), "debug", *map(str, pinned), str(self.source)], input=commands,
                                 capture_output=True, text=True, timeout=10)
        self.assertEqual((changed.returncode, changed.stdout, changed.stderr), (2, "", "salus: replay source has changed\n"))

    def test_linked_debug_record_saves_a_v2_session_and_keeps_terminal_wording(self):
        root, plain = self.linked_debug("app.sal", "c\n")
        state = root / "isolated key state"
        record = root / "debug.salrec"
        # 기록하는 세션도 같은 터미널 대화다. 끝까지 실행하면 v2 기록을 게시하고, 그 기록은 디버거 없이 같은 출력으로 재생한다.
        saved = subprocess.run([str(BINARY), "debug", "--record", str(record), str(root / "app.sal")], input="c\n",
                               capture_output=True, text=True, timeout=10, env=dict(os.environ, XDG_STATE_HOME=str(state)))
        self.assertEqual((saved.returncode, saved.stdout, saved.stderr), (0, plain.stdout, plain.stderr))
        self.assertEqual(record.read_bytes()[:8], b"SALREC02")
        again = self.recorded("replay", record, state=state)
        self.assertEqual((again.returncode, again.stdout), (0, plain.stdout.encode()), again.stderr)
        # 도움말은 소스 목록 명령과 FILE_ID:LINE 문법을 알린다.
        _, helped = self.linked_debug("app.sal", "help\nq\n")
        self.assertIn("  sources       list the linked source files and their FILE_IDs (0 is the entry source)\n",
                      helped.stderr)
        self.assertIn("  b FILE_ID:LINE [hit ...] [if ...] break on a line of a linked source", helped.stderr)
        # 단일 소스 프로그램의 배너와 중단점 문구는 이전과 같다.
        self.write("module solo;\nfn main() {\n    io::println(1);\n}\n")
        solo = subprocess.run([str(BINARY), "debug", str(self.source)], input="b 3\nb\nd 3\nb 0:3\nc\nc\n",
                              capture_output=True, text=True, timeout=10)
        self.assertEqual((solo.returncode, solo.stdout), (0, "1\n"))
        self.assertEqual(solo.stderr.replace("(salus) ", ""),
                         f"Salus debugger: {self.source}, 1 executable line. Type 'help' for commands; 'c' starts the "
                         "program.\nbreakpoint on line 3\nbreakpoints on line 3\ndeleted the breakpoint on line 3\n"
                         f"breakpoint on line 3\n[breakpoint] main at {self.source}:3:5 (task 1, frame 1)\n"
                         "[program finished]\n")

    def test_module_boundaries_and_unsupported_commands_fail_explicitly(self):
        root = self.modules({
            "lib/shape.sal": "module lib.shape;\nstruct Pair { a: i32; }\nexport fn leak() -> Pair { Pair { a: 1 } }\n"
                             "export fn take(p: [Pair; 1]) -> i32 { 0 }\n",
            "lib/opened.sal": "module lib.opened;\nexport enum Open { A }\nexport fn leak() -> Open { Open::A }\n",
            "lib/plain.sal": "module lib.plain;\nexport fn value() -> i32 { 7 }\n",
        })
        here = self.source
        for header, body, path, line, column, code in [
                # 비공개 구조체가 서명에 있는 공개 함수는 선언할 수 있지만 다른 모듈에서 부를 수 없다. 배열 원소도 본다.
                ("import lib.shape;", "let p = shape::leak();", here, 5, 13, "E_MODULE_PRIVATE"),
                ("import lib.shape;", "let n = shape::take(0);", here, 5, 13, "E_MODULE_PRIVATE")]:
            with self.subTest(header=header, body=body):
                self.entry(header, body)
                result = invoke("run", self.source)
                self.assertEqual((result.returncode, result.stdout), (1, ""))
                self.assertTrue(result.stderr.startswith(f"{path}:{line}:{column}: [{code}] "), result.stderr)
        # 공개 열거형의 값은 이제 경계를 넘는다. 한정 변형 패턴으로 받은 값을 검사한다.
        self.entry("import lib.opened;", "match opened::leak() { opened::Open::A => io::println(\"A\") }")
        self.assertEqual(invoke("run", self.source).stdout, "OUTPUT-CANARY\nA\n")
        self.entry("import lib.plain;", "io::println(plain::value());")
        source = self.source.read_bytes()
        # 디렉터리 없는 이름에는 모듈 디렉터리가 없으므로 현재 작업 디렉터리에서 모듈을 찾지 않는다.
        stdin = subprocess.run([str(BINARY), "check", "--stdin", "editor.sal"], input=source, capture_output=True,
                               cwd=root, timeout=5)
        self.assertEqual(stdin.returncode, 1)
        self.assertTrue(stdin.stderr.startswith(b"editor.sal:2:8: [E_MODULE_UNSUPPORTED] "), stdin.stderr)
        plain = subprocess.run([str(BINARY), "check", "--stdin", "editor.sal"], cwd=root, capture_output=True, timeout=5,
                               input=b"module solo;\nimport std.io;\nfn main() { io::println(1); }\n")
        self.assertEqual((plain.returncode, plain.stderr), (0, b""))
        state = root / "isolated key state"
        # 일반 debug(--trace-mir 포함)는 연결한 프로그램을 디버깅하며 키 디렉터리를 만들지 않는다.
        traced = subprocess.run([str(BINARY), "debug", "--trace-mir", str(self.source)], input="c\n", capture_output=True,
                                text=True, timeout=10, env=dict(os.environ, XDG_STATE_HOME=str(state)))
        self.assertEqual((traced.returncode, traced.stdout), (0, "OUTPUT-CANARY\n7\n"), traced)
        self.assertIn('hit {"point":', traced.stderr)
        self.assertIn('"file":1,', traced.stderr)
        self.assertFalse(state.exists())
        # 기록하는 디버그 세션은 다른 옵션과 함께 써도 시작한다. 첫 프롬프트에서 명령이 끝나면(EOF) 프로그램 효과 없이
        # 중단 기록만 남고, 그 기록은 결정적 재생에서 제외된다.
        for i, args in enumerate((("debug", "--record"), ("debug", "--trace-mir", "--trace-tasks", "--record"))):
            with self.subTest(args=args):
                record = root / f"session-{i}.salrec"
                result = subprocess.run([str(BINARY), *args, str(record), str(self.source)], capture_output=True, text=True,
                                        stdin=subprocess.DEVNULL, timeout=10,
                                        env=dict(os.environ, XDG_STATE_HOME=str(state)))
                self.assertEqual((result.returncode, result.stdout), (0, ""), result.stderr)
                self.assertTrue(result.stderr.endswith("(salus) \n[session ended]\n"), result.stderr)
                info = json.loads(self.recorded("replay", record, "--info", state=state).stdout)
                self.assertEqual((info["version"], info["interrupted"], info["events"]), (2, True, 0))
        # 로더를 거치지 않는 REPL은 가져온 모듈의 함수를 다른 함수로 해석하지 않는다.
        repl = subprocess.run([str(BINARY), "repl", str(self.source)], input=":quit\n", capture_output=True, text=True,
                              timeout=10)
        self.assertIn("[E_MODULE_UNSUPPORTED]", repl.stdout + repl.stderr)
        # 재현 지문은 가져온 모듈의 내용도 식별한다.
        explored = json.loads(invoke("run", "--explore-schedules", "--fingerprint", self.source).stdout)
        guard = ["--schedule-path", "v1", "--expect-replay", explored["fingerprint"]]
        self.assertEqual(invoke("run", *guard, self.source).stdout, "OUTPUT-CANARY\n7\n")
        (root / "lib/plain.sal").write_text("module lib.plain;\nexport fn value() -> i32 { 8 }\n", encoding="utf-8")
        changed = invoke("run", *guard, self.source)
        self.assertEqual((changed.returncode, changed.stdout, changed.stderr), (2, "", "salus: replay source has changed\n"))
        if os.name == "posix":
            self.git("init", "-q")
            self.revision()
            impact = self.impact("HEAD", status=1)
            self.assertIn("E_MODULE_UNSUPPORTED", {e["code"] for e in impact["errors"]})

    # ----- 연결한 프로그램의 --trace-mir ---------------------------------------------------------

    @staticmethod
    def linked_hits(stderr):
        """stderr의 적중 줄을 JSON으로 읽어 (지점, 파일, 경로, 행, 열) 목록으로 돌려준다. 나머지 줄은 따로 돌려준다."""
        hits, other = [], []
        # 적중 줄은 LF로 끝난다. splitlines()는 경로의 U+2028 같은 문자에서도 끊으므로 쓰지 않는다.
        lines = stderr.split("\n")
        if lines[-1] == "":
            lines.pop()
        for line in lines:
            if not line.startswith("hit "):
                other.append(line)
                continue
            record = json.loads(line[4:])
            assert list(record) == ["point", "file", "path", "line", "column"], line
            hits.append(tuple(record.values()))
        return hits, other

    def test_linked_trace_mir_names_the_owner_file_in_every_backend_and_mode(self):
        # G2 연결 사례(review/g2-coverage/linked)를 구분자로 오해하기 쉬운 이름의 디렉터리에 복사해 쓴다.
        root = self.source.parent / 'dir "q" a:b\\c {x},y 검증 ✓'
        shutil.copytree(ROOT / "review/g2-coverage/linked", root)
        app, left, res, right = (str(root / n) for n in ("app.sal", "ward/left.sal", "care/res.sal",
                                                          "ward/right.sal"))
        plain = invoke("run", "--engine", "mir", app)
        self.assertEqual((plain.returncode, plain.stdout, plain.stderr), (0, "body\n", "audit:moved\n"))
        result = invoke("run", "--engine", "mir", "--trace-result", app)
        self.assertEqual(result.stderr, "audit:moved\nresult i32:12\n")
        traced = invoke("run", "--engine", "mir", "--trace-mir", "--trace-result", app)
        self.assertEqual((traced.returncode, traced.stdout), (0, "body\n"))
        hits, other = self.linked_hits(traced.stderr)
        self.assertEqual(other, ["audit:moved", "result i32:12"])
        paths = [app, left, res, right]
        self.assertTrue(all(paths[file] == path for _, file, path, _, _ in hits))
        # 세 파일의 twice는 같은 지점·행·열이며 파일 번호와 경로로만 구별된다. 시작 소스는 0번이다.
        self.assertEqual([(f, p) for point, f, p, row, col in hits if (point, row, col) == ("mir.arithmetic", 5, 18)],
                         [(0, app), (1, left), (3, right)])
        # left에서 만든 값은 right를 거쳐 app에서 해제되며, 소멸 적중은 생성 위치를 가리킨다.
        self.assertIn(("mir.drop.normal", 1, left, 7, 44), hits)
        native = self.native(app)
        self.assertEqual((native.returncode, native.stdout, native.stderr),
                         (0, "body\n", "audit:moved\n"))
        built = invoke("build", "-o", self.source.parent / "traced", "--trace-mir", "--trace-result", app)
        self.assertEqual((built.returncode, built.stderr), (0, ""))
        # 패닉 순서와 위치: right의 단언 뒤 left에서 만든 값의 되감기 해제, 그다음 패닉 파일의 진단이다.
        unwind = str(root / "unwind.sal")
        failed = invoke("run", "--engine", "mir", "--trace-mir", unwind)
        hits, other = self.linked_hits(failed.stderr)
        self.assertEqual(failed.returncode, 1)
        self.assertEqual(hits[-3:], [("panic.assert", 3, right, 9, 58), ("mir.drop.unwind", 1, left, 7, 44),
                                     ("mir.return", 2, res, 5, 16)])
        self.assertEqual(other, ["audit:unwound", f"{right}:9:58: [E_RUNTIME] assertion failed"])
        self.assertEqual(invoke("build", "-o", self.source.parent / "unwind", "--trace-mir", unwind).returncode, 0)
        # 상대 경로로 실행하면 진단과 같은 상대 경로를 쓴다. 프로젝트 entry는 프로젝트가 정한 절대 경로다.
        parent = self.source.parent
        relative = subprocess.run([str(BINARY), "run", "--engine", "mir", "--trace-mir", str(Path(root.name) / "app.sal")],
                                  cwd=parent, capture_output=True, text=True, timeout=12)
        names = ("app.sal", "ward/left.sal", "care/res.sal", "ward/right.sal")
        self.assertEqual({(f, p) for _, f, p, _, _ in self.linked_hits(relative.stderr)[0]},
                         {(i, str(Path(root.name) / n)) for i, n in enumerate(names)})
        (root / "app.salproj").write_text('entry "app.sal";\n', encoding="utf-8")
        project = invoke("run", "--engine", "mir", "--trace-mir", "--trace-result", root / "app.salproj")
        self.assertEqual((project.returncode, project.stdout, project.stderr), (0, "body\n", traced.stderr))
        from_project = invoke("build", "-o", parent / "project", "--trace-mir", "--trace-result", root / "app.salproj")
        self.assertEqual(from_project.returncode, 0, from_project.stderr)
        # 실행 파일은 경로를 상수로 담는다. 소스 디렉터리를 옮긴 뒤에도 VM과 같은 바이트를 쓴다.
        root.rename(parent / "moved")
        for binary, expected in (("traced", traced), ("project", traced), ("unwind", failed)):
            with self.subTest(binary=binary):
                ran = subprocess.run([parent / binary], capture_output=True, text=True, timeout=10)
                self.assertEqual((ran.returncode, ran.stdout, ran.stderr),
                                 (expected.returncode, expected.stdout, expected.stderr))
        (parent / "moved").rename(root)
        # 내장 모듈만 가져온 단일 파일은 이전 형식을 바이트 그대로 유지한다.
        self.write("module solo;\nimport std.io;\nfn main() { io::println(1 + 2); }\n")
        single = invoke("run", "--engine", "mir", "--trace-mir", self.source)
        self.assertEqual(single.stderr, "hit mir.arithmetic 3:27\nhit mir.return 3:13\n")
        self.assertEqual(self.native(self.source).stderr, "")
        legacy = invoke("build", "-o", parent / "solo", "--trace-mir", self.source)
        self.assertEqual(legacy.returncode, 0)
        self.assertEqual(subprocess.run([parent / "solo"], capture_output=True, text=True, timeout=10).stderr,
                         single.stderr)
        self.assertEqual(invoke("run", "--trace-mir", app).returncode, 2)  # AST 실행기는 이전과 같이 거부한다.

    # 줄바꿈·탭이 든 디렉터리와, 파일 시스템이 허용하면 UTF-8이 아닌 이름도 한 줄의 유효한 JSON으로 쓴다.
    @unittest.skipUnless(os.name == "posix", "POSIX directory names")
    # 탐색 보고서(stdout)도 엄격한 UTF-8 JSON이다. UTF-8이 아닌 경로는 적중의 pathEncoding과 같은 16진 표기로
    # 쓰고, linked.sources는 문자열 배열 그대로 두며 그런 항목의 번호만 hexSources에 적는다.
    def test_linked_schedule_reports_keep_non_utf8_paths_reversible_on_success_and_panic(self):
        clang = os.environ.get("SALUS_CLANGXX") or "clang++"
        driver = self.source.parent / "report_paths.cpp"
        driver.write_text("""#include "trace_hit.hpp"
#include <iostream>
int main() {
    const std::string_view bad = "lib/bad\\xff\\xfe.sal", plain = "dir \\"q\\" \\xe2\\x9c\\x93\\xe2\\x80\\xa8/x.sal";
    std::cout << "{\\"linked\\":" << salus::linked_report({"app.sal", bad, plain}) << ",\\"failure\\":{"
              << salus::json_file_field(bad) << "}}\\n";
    std::cout << "{\\"linked\\":" << salus::linked_report({"app.sal", plain}) << ",\\"failure\\":{"
              << salus::json_file_field(plain) << "}}\\n";
}
""", encoding="utf-8")
        binary = self.source.parent / "report_paths"
        built = subprocess.run([clang, "-std=c++20", "-I", ROOT / "compiler/prototype", driver,
                                BINARY.with_name("libsalus_rt.a"), "-o", binary], capture_output=True, text=True,
                               timeout=120)
        self.assertEqual(built.returncode, 0, built.stderr)
        raw = subprocess.run([binary], capture_output=True, timeout=10).stdout
        hexed, plain = [json.loads(line) for line in raw.decode("utf-8", errors="strict").split("\n")[:-1]]
        bad = b"lib/bad\xff\xfe.sal".hex()
        self.assertEqual(hexed, {"linked": {"debugger": False, "sources": ["app.sal", bad, "dir \"q\" ✓\u2028/x.sal"],
                                            "hexSources": [1]},
                                 "failure": {"file": bad, "fileEncoding": "hex"}})
        self.assertEqual(bytes.fromhex(hexed["linked"]["sources"][1]), b"lib/bad\xff\xfe.sal")
        # 유효한 경로만 있으면 이전 바이트 그대로다. 보고서의 U+2028은 적중 줄과 달리 이스케이프하지 않는다.
        self.assertEqual(raw.split(b"\n")[1], '{"linked":{"debugger":false,"sources":["app.sal","dir \\"q\\" ✓\u2028/x.sal"]},'
                         '"failure":{"file":"dir \\"q\\" ✓\u2028/x.sal"}}'.encode())
        self.assertEqual(plain["failure"], {"file": "dir \"q\" ✓\u2028/x.sal"})
        # 파일 시스템이 받으면 실제 이름으로 탐색 보고서의 성공·패닉 경로를 확인한다. APFS는 EILSEQ로 거부한다.
        root = os.path.join(os.fsencode(self.source.parent), b"bytes\xff")
        try:
            os.mkdir(root)
        except OSError:
            return
        os.mkdir(os.path.join(root, b"lib"))
        entry, library = os.path.join(root, b"app.sal"), os.path.join(root, b"lib/calc.sal")
        with open(library, "w", encoding="utf-8") as handle:
            handle.write("module lib.calc;\nexport fn divide(n: i32) -> i32 {\n    100 / n\n}\n")
        for body, status in (("let q = calc::divide(1); assert(q == 100);", 0), ("let q = calc::divide(0);", 1)):
            with self.subTest(status=status):
                with open(entry, "w", encoding="utf-8") as handle:
                    handle.write("module experiment;\nimport lib.calc;\nfn main() {\n    " + body + "\n}\n")
                explored = subprocess.run([os.fsencode(BINARY), b"run", b"--engine", b"mir", b"--explore-schedules",
                                           b"--trace-mir", b"--fingerprint", entry], capture_output=True, timeout=12)
                self.assertEqual(explored.returncode, status, explored.stderr)
                report = json.loads(explored.stdout.decode("utf-8", errors="strict"))
                self.assertEqual(report["linked"], {"debugger": False, "sources": [entry.hex(), library.hex()],
                                                    "hexSources": [0, 1]})
                hits = [json.loads(line[4:]) for line in explored.stderr.split(b"\n") if line.startswith(b"hit ")]
                self.assertTrue(hits and all(h["pathEncoding"] == "hex" and
                                             bytes.fromhex(h["path"]) == (entry, library)[h["file"]] for h in hits))
                if status:
                    self.assertEqual((report["failure"]["file"], report["failure"]["fileEncoding"],
                                      report["failure"]["line"]), (library.hex(), "hex", 3))
                    self.assertTrue(explored.stderr.endswith(library + b":3:9: [E_RUNTIME] i32 division by zero\n"),
                                    explored.stderr)
                else:
                    self.assertNotIn("failure", report)

    def test_linked_trace_mir_keeps_control_and_non_utf8_paths_on_one_json_line(self):
        names = [b"line\nbreak\ttab"]
        probe = os.path.join(os.fsencode(self.source.parent), b"probe\xff")
        try:
            os.mkdir(probe)
            names.append(b"bytes\xff\xfe")
        except OSError:
            pass  # APFS처럼 유효한 UTF-8 이름만 받는 파일 시스템이다.
        for name in names:
            with self.subTest(name=name):
                root = os.path.join(os.fsencode(self.source.parent), name)
                shutil.copytree(os.fsencode(ROOT / "review/g2-coverage/linked"), root)
                entry = os.path.join(root, b"app.sal")
                binary = os.path.join(root, b"traced")
                vm = subprocess.run([os.fsencode(BINARY), b"run", b"--engine", b"mir", b"--trace-mir", entry],
                                    capture_output=True, timeout=12)
                built = subprocess.run([os.fsencode(BINARY), b"build", b"-o", binary, b"--trace-mir", entry],
                                       capture_output=True, timeout=60)
                self.assertEqual(built.returncode, 0, built.stderr)
                native = subprocess.run([binary], capture_output=True, timeout=10)
                self.assertEqual((vm.returncode, vm.stdout), (0, b"body\n"))
                self.assertEqual(native.stderr, vm.stderr)
                lines = [line for line in vm.stderr.decode("ascii" if b"\xff" in name else "utf-8").splitlines()
                         if line.startswith("hit ")]
                self.assertEqual(len(lines), vm.stderr.count(b"\nhit ") + 1)
                left = os.path.join(root, b"ward/left.sal")
                for record in map(lambda line: json.loads(line[4:]), lines):
                    if record["file"] != 1:
                        continue
                    if b"\xff" in name:
                        self.assertEqual((record["path"], record["pathEncoding"]), (left.hex(), "hex"))
                    else:
                        self.assertEqual(os.fsencode(record["path"]), left)
                        self.assertNotIn("pathEncoding", record)

    def test_linked_trace_mir_follows_scheduler_choices_paths_and_emitted_ir(self):
        root = self.source.parent / "linked"
        shutil.copytree(ROOT / "review/g2-coverage/linked", root)
        tasks, clock, app = root / "tasks.sal", str(root / "care/clock.sal"), root / "app.sal"
        untraced = invoke("run", "--engine", "mir", "--trace-tasks", tasks)
        mixed = invoke("run", "--engine", "mir", "--trace-mir", "--trace-tasks", "--trace-result", tasks)
        hits, other = self.linked_hits(mixed.stderr)
        # 태스크 추적 줄, 감사, 표준 출력은 적중을 켜도 같다.
        self.assertEqual((mixed.stdout, other), (untraced.stdout, untraced.stderr.splitlines() + ["result i32:1"]))
        self.assertFalse(any(line.startswith("hit ") for line in untraced.stderr.splitlines()))
        # 스케줄러가 고른 타이머·취소·원자 쓰기의 위치는 가져온 모듈, 원자 읽기는 시작 소스다.
        chosen = [(p, f, row, col) for p, f, _, row, col in hits if p.startswith(("task.timer", "task.cancel", "task.seqcst"))]
        self.assertEqual(chosen, [("task.timer", 1, 10, 5), ("task.timer", 1, 6, 5), ("task.cancel", 1, 10, 5),
                                  ("task.seqcst-store", 1, 15, 10), ("task.seqcst-load", 0, 8, 10)])
        native = self.native(tasks)
        self.assertEqual(native.stdout, untraced.stdout)
        # 탐색 보고서는 stdout의 JSON 하나이고, 적중은 stderr에만 있다.
        explored = invoke("run", "--engine", "mir", "--explore-schedules", "--fingerprint", "--trace-mir", tasks)
        report = json.loads(explored.stdout)
        self.assertEqual((explored.returncode, report["status"]), (0, "complete"))
        self.assertEqual(report["linked"]["sources"], [str(tasks), clock, str(root / "care/res.sal")])
        explored_hits, explored_other = self.linked_hits(explored.stderr)
        self.assertEqual(explored_other, [])
        self.assertGreaterEqual(len(explored_hits), len(hits))
        path = report["outcomes"][0]["schedulePath"]
        guard = ["--schedule-path", path, "--expect-replay", report["fingerprint"]]
        fixed = invoke("run", "--engine", "mir", "--trace-mir", *guard, tasks)
        self.assertEqual(fixed.returncode, 0, fixed.stderr)
        built = invoke("build", "-o", root / "fixed", "--trace-mir", *guard, tasks)
        self.assertEqual(built.returncode, 0, built.stderr)
        replayed = subprocess.run([root / "fixed"], capture_output=True, text=True, timeout=10)
        self.assertEqual((replayed.stdout, replayed.stderr), (fixed.stdout, fixed.stderr))
        # 바뀐 의존 모듈은 적중을 쓰기 전에 재현을 거부한다.
        with open(clock, "a", encoding="utf-8") as handle:
            handle.write("// changed\n")
        stale = invoke("run", "--engine", "mir", "--trace-mir", *guard, tasks)
        self.assertEqual((stale.returncode, stale.stdout, stale.stderr), (2, "", "salus: replay source has changed\n"))
        # 스케줄러가 고른 실패(교착)도 원래 파일의 적중 뒤에 그 파일의 진단으로 끝난다.
        self.modules({"lib/wait.sal": "module lib.wait;\n"
                                      "export async fn stuck(c: Channel<i32>) -> i32 {\n    c.recv().await\n}\n"})
        self.write("module experiment;\nimport lib.wait;\n"
                   "export async fn main() -> i32 {\n    let c = channel::bounded(1);\n    wait::stuck(c).await\n}\n")
        wait = str(self.source.parent / "lib/wait.sal")
        stuck = invoke("run", "--engine", "mir", "--trace-mir", self.source)
        hits, other = self.linked_hits(stuck.stderr)
        self.assertEqual(stuck.returncode, 1)
        self.assertEqual(hits[-1], ("task.await-suspend", 1, wait, 3, 7))
        self.assertEqual(len(other), 1)
        self.assertTrue(other[0].startswith(f"{wait}:3:7: [E_RUNTIME] task deadlock"), other)
        binary = self.source.parent / "stuck"
        self.assertEqual(invoke("build", "-o", binary, "--trace-mir", self.source).returncode, 0)
        ran = subprocess.run([binary], capture_output=True, text=True, timeout=10)
        self.assertEqual((ran.returncode, ran.stderr), (1, stuck.stderr))
        pooled = subprocess.run([binary, "--job-workers", "2"], capture_output=True, text=True, timeout=10)
        self.assertEqual(pooled.returncode, 2)
        self.assertIn("MIR hit traces require the reference executor", pooled.stderr)
        # 적중 호출과 위치 인식 래퍼는 --trace-mir에서만 방출한다. 소멸 훅은 생성 파일마다 하나다.
        # 태스크 모듈의 진입 래퍼는 이전 적중 훅과 위치 인식 훅 자리를 따로 받는다. 연결한 모듈은 위치 인식 훅만 넘긴다.
        hooks = r"call i32 @salus_tasks_main_native\(.*, i32 [01], ptr (\S+), ptr (\S+), ptr \S+, ptr null, ptr null, ptr @\.str\.\d+, i64 \d+\)"
        for target, wrapper in ((tasks, True), (app, False)):
            with self.subTest(target=target.name):
                quiet = invoke("emit-llvm", target).stdout
                loud = invoke("emit-llvm", "--trace-mir", target).stdout
                self.assertNotRegex(quiet, r"salus_hit|salus\.drop_hit|salus_tasks_main_located")
                self.assertIn("@salus_hit_at(", loud)
                self.assertNotIn("@salus_hit(", loud)
                if wrapper:
                    self.assertEqual(re.search(hooks, quiet).groups(), ("null", "null"))
                    self.assertEqual(re.search(hooks, loud).groups(), ("null", "@salus_hit_at"))
        loud = invoke("emit-llvm", "--trace-mir", app).stdout
        # left(1)와 right(3)만 Guard를 만든다. 정의 모듈 care.res(2)와 시작 소스(0)에는 생성 위치가 없다.
        self.assertEqual(re.findall(r"define internal void (@salus\.drop_hit[.\w]*)", loud),
                         ["@salus.drop_hit.1", "@salus.drop_hit.3"])

    # ----- 모듈 사이의 명목 구조체·열거형 ------------------------------------------------------
    #
    # 줄 번호는 아래 정적 진단 기댓값에 쓰인다. model의 Key는 비공개이며, Key를 서명에 둔 공개 함수 open은
    # 쓰지 않으면 오류가 아니다. lab.specimen의 Sample은 model의 Sample과 이름·레이아웃이 같은 다른 타입이다.
    NOMINAL_MODULES = {
        "clinic/model.sal": (
            "module clinic.model;\n"
            "export struct Sample { export id: i32; export dose: i32; }\n"
            "export enum Event { Idle, Count(i32), Reading { id: i32, value: i32 } }\n"
            "export struct Batch { export rows: [[Sample; 2]; 1]; export last: Event; }\n"
            "export struct Sealed { export id: i32; code: i32; }\n"
            "struct Key { v: i32; }\n"
            "export struct Vault { export key: Key; export n: i32; }\n"
            "export enum Slot { Empty, Full(Key), Named { key: Key, n: i32 } }\n"
            "export fn seal(id: i32) -> Sealed { Sealed { id, code: id * 3 } }\n"
            "export fn code(s: Sealed) -> i32 { s.code }\n"
            "export fn vault() -> Vault { Vault { key: Key { v: 1 }, n: 2 } }\n"
            "export fn slot(n: i32) -> Slot { if n == 0 { Slot::Empty } else { Slot::Named { key: Key { v: n }, n } } }\n"
            "export fn keys() -> [[Key; 1]; 1] { [[Key { v: 4 }]] }\n"
            "export fn open(k: Key) -> i32 { unlock(k) }\n"
            "fn unlock(k: Key) -> i32 { k.v }\n"
            "export fn weigh(v: Vault) -> i32 { v.n }\n"),
        "ward/left.sal": (
            "module ward.left;\nimport clinic.model;\n"
            "export fn admit(id: i32) -> model::Sample { model::Sample { id, dose: id * 10 } }\n"
            "export fn batch() -> model::Batch {\n"
            "    model::Batch { rows: [[admit(1), admit(2)]], last: model::Event::Reading { id: 7, value: 8 } }\n}\n"),
        "ward/right.sal": (
            "module ward.right;\nimport clinic.model;\n"
            "export fn dose_of(s: model::Sample) -> i32 { s.dose }\n"
            "export fn score(e: model::Event) -> i32 {\n"
            "    match e { model::Event::Idle => 0, model::Event::Count(n) => n, "
            "model::Event::Reading { id, value } => id * value }\n}\n"),
        "ward/bad.sal": "module ward.bad;\nimport clinic.model;\nexport fn f(k: [model::Key; 2]) -> i32 { 0 }\n",
        "lab/specimen.sal": (
            "module lab.specimen;\nexport struct Sample { export id: i32; export dose: i32; }\n"
            "export fn make(id: i32) -> Sample { Sample { id, dose: id } }\n"
            "export enum Event { Idle, Count(i32) }\n"),
    }

    def test_exported_nominal_types_cross_modules_in_every_engine_and_project_command(self):
        root = self.modules(self.NOMINAL_MODULES)
        full = (
            "module experiment;\nimport clinic.model;\nimport ward.left;\nimport ward.right;\nimport lab.specimen;\n"
            "struct Sample { id: i32; dose: i32; }\nenum Mode { On, Off }\n"
            # 지역 Sample과 두 모듈의 Sample은 서로 다른 세 타입이다. 한정하지 않은 이름은 이 파일의 선언이다.
            "fn mine(s: Sample) -> i32 { s.id + s.dose }\n"
            # 다이아몬드: left가 만든 model 값을 right가 받는다. 구조체 필드와 중첩 배열에도 한정 타입이 있다.
            "fn rows(b: model::Batch) -> i32 {\n    var t: i32 = 0;\n"
            "    for row in b.rows { for s in row { t += right::dose_of(s); } }\n    t + right::score(b.last)\n}\n"
            "fn kind(e: model::Event) -> i32 {\n    if let model::Event::Count(n) = e { return n; }\n    0\n}\n"
            "fn main() {\n"
            "    io::println(mine(Sample { id: 1, dose: 2 }) + specimen::make(5).dose);\n"
            "    let s = left::admit(4);\n    io::println(s.id);\n    io::println(right::dose_of(s));\n"
            "    io::println(rows(left::batch()));\n"
            "    let events: [model::Event; 3] = [model::Event::Idle, model::Event::Count(6), "
            "model::Event::Reading { id: 2, value: 3 }];\n"
            "    var total: i32 = 0;\n    for e in events { total += right::score(e); }\n    io::println(total);\n"
            "    io::println(kind(model::Event::Count(11)));\n"
            "    while let model::Event::Count(n) = model::Event::Count(12) { io::println(n); break; }\n"
            "    let model::Event::Reading { value, .. } = (model::Event::Reading { id: 1, value: 13 }) else { return; };\n"
            "    io::println(value);\n"
            # 비공개 필드가 있는 값은 그 모듈의 함수가 만들고, 받는 쪽은 공개 필드를 읽고 통째로 넘긴다.
            "    let sealed = model::seal(5);\n    io::println(sealed.id);\n    io::println(model::code(sealed));\n"
            # 비공개 타입의 필드가 있어도 공개 구조체를 통째로 넘기는 일은 막지 않는다.
            "    io::println(model::weigh(model::vault()));\n"
            "    let n = match model::slot(3) { model::Slot::Empty => 0, model::Slot::Full(_) => 1, "
            "model::Slot::Named { n, .. } => n };\n    io::println(n);\n"
            "    match task::Priority::High { task::Priority::High => io::println(\"high\"), _ => io::println(\"other\") }\n"
            "    match Mode::Off { Mode::On => io::println(\"on\"), Mode::Off => io::println(\"off\") }\n}\n"
            "#[test]\nfn forwarded_values_keep_their_module() {\n"
            "    assert(right::dose_of(left::admit(2)) == 20);\n"
            "    assert(right::score(left::batch().last) == 56);\n}\n")
        self.write(full)
        expected = "8\n4\n40\n86\n12\n11\n12\n13\n5\n15\n2\n3\nhigh\noff\n"
        self.assertEqual(invoke("check", self.source).returncode, 0)
        for engine in ("ast", "mir"):
            run = invoke("run", "--engine", engine, self.source)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, expected, ""))
        native = self.native(self.source)
        self.assertEqual((native.returncode, native.stdout, native.stderr), (0, expected, ""))
        # 다른 모듈을 거쳐 받은 값은 그 정의 모듈을 직접 가져오지 않아도 추론하고 공개 필드를 읽는다.
        self.entry("import ward.left;\nimport ward.right;",
                   "let s = left::admit(3); io::println(s.dose + right::dose_of(left::admit(1)));")
        self.assertEqual(invoke("run", self.source).stdout, "OUTPUT-CANARY\n40\n")
        # 프로젝트의 test·verify와 편집기의 저장 경로 검사도 같은 연결 규칙을 쓴다.
        self.write(full + "#[test]\nfn reading() {\n"
                   "    let model::Event::Reading { id, value } = left::batch().last else { assert(false); };\n"
                   "    assert(id == 7 && value == 8);\n}\n")
        report = self.suite("--engines=both")
        self.assertEqual([(c["name"], c["status"]) for c in report["cases"]],
                         [("forwarded_values_keep_their_module", "passed"), ("reading", "passed")])
        proj = root / "nominal.salproj"
        proj.write_text('entry "case.sal";\n', encoding="utf-8")
        self.assertEqual(invoke("run", proj).stdout, expected)
        verified = invoke("verify", proj)
        self.assertEqual(verified.returncode, 0, verified)
        self.assertIn("2 passed, 0 failed", verified.stdout)
        buffer = self.source.read_bytes()
        stdin = subprocess.run([str(BINARY), "check", "--stdin", str(self.source)], input=buffer,
                               capture_output=True, timeout=5)
        self.assertEqual((stdin.returncode, stdin.stderr), (0, b""))
        wrong = subprocess.run([str(BINARY), "check", "--stdin", str(self.source)], capture_output=True, timeout=5,
                               input=buffer.replace(b"value == 8", b"value == model::Event::Idle"))
        self.assertIn(b"[E_TYPE]", wrong.stderr)
        # 포맷터는 한정 타입·생성자·패턴을 그대로 두고 두 번 적용해도 같다.
        for name in ("ward/left.sal", "ward/right.sal"):
            formatted = self.fmt((root / name).read_bytes())
            self.assertEqual((formatted.returncode, formatted.stderr), (0, b""))
            self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
            self.assertIn(b"model::Event::", formatted.stdout)
        self.assertIn(b"-> model::Batch", self.fmt((root / "ward/left.sal").read_bytes()).stdout)
        # 로더를 거치지 않는 편집기 탐색은 실패하지 않고, REPL은 다른 이름으로 해석하지 않고 거부한다.
        self.assertEqual(self.inspect(self.source.read_text(encoding="utf-8"))["version"], 1)
        repl = subprocess.run([str(BINARY), "repl", str(self.source)], input=":quit\n", capture_output=True, text=True,
                              timeout=10)
        self.assertIn("[E_MODULE_UNSUPPORTED]", repl.stdout + repl.stderr)

    def test_nominal_module_boundaries_reject_private_types_fields_and_mismatches_before_output(self):
        root = self.modules(self.NOMINAL_MODULES)
        here = self.source
        imports = "import clinic.model;\nimport ward.left;\nimport lab.specimen;"
        cases = [
            # 같은 이름과 레이아웃이라도 정의 모듈이 다르면 다른 타입이다. 배열 원소도 같다.
            (imports, "let x: model::Sample = specimen::make(1);", here, 7, 28, "E_TYPE",
             "expects clinic.model::Sample but receives lab.specimen::Sample; these are distinct types declared in "
             "module `clinic.model` (line 2) and module `lab.specimen` (line 2)"),
            (imports, "let x: [model::Sample; 1] = [specimen::make(1)];", here, 7, 34, "E_TYPE",
             "element expects clinic.model::Sample"),
            (imports + "\nstruct Sample { id: i32; dose: i32; }", "let x: Sample = left::admit(1);", here, 8, 21,
             "E_TYPE", "declared in module `experiment` (line 5) and module `clinic.model` (line 2)"),
            # 비공개 필드는 추론한 값이든 적은 값이든 읽을 수 없고, 다른 모듈의 리터럴로도 채울 수 없다.
            (imports, "let s = model::seal(1); io::println(s.code);", here, 7, 43, "E_MODULE_PRIVATE",
             "field `code` of `model::Sealed` is private"),
            (imports, "io::println(model::seal(1).code);", here, 7, 32, "E_MODULE_PRIVATE", "field `code`"),
            (imports, "let s = model::Sealed { id: 1, code: 2 };", here, 7, 13, "E_MODULE_PRIVATE",
             "has the private field `code`"),
            # 비공개 타입은 필드 읽기, 함수 결과와 매개변수(배열 안까지), 변형의 생성·분해에서 드러나지 않는다.
            (imports, "let v = model::vault(); let k = v.key;", here, 7, 39, "E_MODULE_PRIVATE",
             "field `key` of `model::Vault` exposes `clinic.model::Key`"),
            (imports, "let k = model::keys();", here, 7, 13, "E_MODULE_PRIVATE",
             "the result of `model::keys` exposes `[[clinic.model::Key; 1]; 1]`"),
            (imports, "let n = model::open(model::vault().key);", here, 7, 13, "E_MODULE_PRIVATE",
             "parameter `k` of `model::open`"),
            (imports, "let n = match model::slot(1) { model::Slot::Named { key, .. } => 1, _ => 0 };", here, 7, 57,
             "E_MODULE_PRIVATE", "pattern binding `key`"),
            (imports, "let s = model::Slot::Full(model::vault().key);", here, 7, 13, "E_MODULE_PRIVATE",
             "payload 1 of `model::Slot::Full`"),
            (imports, "let k: model::Key = model::keys()[0][0];", here, 7, 12, "E_MODULE_PRIVATE",
             "`Key` is private to module `clinic.model`; declare it `export struct Key`"),
            # 모듈 파일 안의 표기도 그 파일의 위치로 보고한다. 쓰지 않는 함수의 서명이어도 비공개 타입은 적을 수 없다.
            ("import ward.bad;", "", root / "ward/bad.sal", 3, 16, "E_MODULE_PRIVATE", "`Key` is private"),
            # 소진성과 이동 검사는 같은 모듈 안의 열거형·구조체와 같다.
            (imports, "match left::batch().last { model::Event::Idle => io::println(0), "
                      "model::Event::Count(n) => io::println(n) }", here, 7, 5, "E_MATCH",
             "non-exhaustive match: missing model::Event::Reading"),
            (imports, "let model::Event::Count(n) = left::batch().last;", here, 7, 9, "E_MATCH",
             "refutable let pattern: missing model::Event::Idle"),
            (imports, "let s = left::admit(1); let t = s; io::println(s.id);", here, 7, 52, "E_MOVE", None),
            (imports, "let e = model::Event::Count;", here, 7, 13, "E_TYPE", "constructor form does not match"),
            (imports, "let e = model::Event::Missing;", here, 7, 13, "E_NAME", "unknown enum variant"),
            (imports, "let e = model::Sample::Idle;", here, 7, 13, "E_TYPE", "is a struct"),
            (imports, "let x: model::Nope = 1;", here, 7, 12, "E_NAME", "module `clinic.model` has no struct or enum `Nope`"),
            # 한정자 없는 이름은 이 파일의 선언만 가리킨다. 직접 가져온 모듈이 공개하면 한정한 표기를 알린다.
            (imports, "let e: Event = model::Event::Idle;", here, 7, 12, "E_NAME", "exports it as `model::Event`"),
            (imports, "let e = Event::Count(1);", here, 7, 13, "E_NAME", "exports it as `model::Event`"),
            # 다른 모듈을 거쳐 받은 값이라도 그 타입의 이름을 쓰려면 직접 import가 필요하다. 보이지 않는 모듈은 알리지 않는다.
            ("import ward.left;", "let s: model::Sample = left::admit(1);", here, 5, 12, "E_NAME",
             "`model` is not the qualifier of a module imported by this file"),
            # 패턴의 한정자도 같다. 식과 같은 이름 진단이며 기대 타입의 정의 모듈을 드러내지 않는다.
            ("import ward.left;", "match left::batch().last { model::Event::Idle => io::println(0), _ => io::println(1) }",
             here, 5, 32, "E_NAME", "unknown enum variant `model::Event::Idle`; `model` is not the qualifier of a "
             "module imported by this file; a variant of another module's enum needs a direct import whose last "
             "name component is `model`"),
            ("import ward.left;", "if let model::Event::Count(n) = left::batch().last { io::println(n); }",
             here, 5, 12, "E_NAME", "needs a direct import whose last name component is `model`"),
            ("import ward.left;", "let model::Event::Reading { id, .. } = left::batch().last else { return; };",
             here, 5, 9, "E_NAME", "needs a direct import whose last name component is `model`"),
            # 해석된 다른 모듈의 같은 이름 열거형은 타입 불일치이며 두 정의를 알린다.
            (imports, "match left::batch().last { specimen::Event::Idle => io::println(0), _ => io::println(1) }",
             here, 7, 32, "E_TYPE", "expected a variant of `model::Event`, got `specimen::Event::Idle`; these are "
             "distinct types declared in module `clinic.model` (line 3) and module `lab.specimen` (line 4)"),
            (imports, "if let specimen::Event::Count(n) = left::batch().last { io::println(n); }",
             here, 7, 12, "E_TYPE", "expected a variant of `model::Event`, got `specimen::Event::Count`"),
            # 문법은 한정자 하나만 받는다.
            (imports, "let x: model::Sample::Inner = 1;", here, 7, 25, "E_SYNTAX", "module::Type"),
            (imports, "match 1 { model::Event::Idle::More => 1, _ => 0 };", here, 7, 33, "E_SYNTAX",
             "module::Type::Variant"),
        ]
        for header, body, path, line, column, code, text in cases:
            with self.subTest(body=body or header):
                self.entry(header, body)
                prefix = f"{path}:{line}:{column}: [{code}] "
                for args in (("check",), ("run",), ("run", "--engine", "mir"), ("emit-llvm",)):
                    result = invoke(*args, self.source)
                    self.assertEqual((result.returncode, result.stdout), (1, ""), result)
                    self.assertTrue(result.stderr.startswith(prefix) and result.stderr.count("\n") == 1, result.stderr)
                    if text: self.assertIn(text, result.stderr)
                # 이름을 찾지 못한 진단은 이 파일에서 보이지 않는 모듈의 이름을 드러내지 않는다.
                if header == "import ward.left;" and code == "E_NAME": self.assertNotIn("clinic", result.stderr)

    def test_module_qualifiers_spelled_like_builtin_type_words_name_imported_types(self):
        # 모듈 이름의 마지막 성분은 스칼라·단위·문자열·제네릭·미지원 기본 타입 철자여도 되며, 타입 자리의
        # `한정자::이름`은 그 철자의 내장 타입보다 먼저 모듈 경로로 읽는다.
        words = ("i32", "f64", "bool", "str", "String", "Range", "Channel", "PatientId", "u32")
        for word in words:
            self.modules({f"lib/{word}.sal": (
                f"module lib.{word};\nexport struct Data {{ export x: i32; }}\nexport enum E {{ A, B(i32) }}\n"
                "export fn get() -> Data { Data { x: 1 } }\n")})
        for word in words:
            with self.subTest(word=word):
                q = word
                self.write(
                    f"module experiment;\nimport lib.{q};\n"
                    f"fn f(x: [{q}::Data; 1]) -> {q}::Data {{ {q}::get() }}\n"
                    f"fn g(e: {q}::E) -> i32 {{ match e {{ {q}::E::A => 0, {q}::E::B(n) => n }} }}\n"
                    "fn main() {\n"
                    f"    let d: {q}::Data = f([{q}::get()]);\n    let c = {q}::Data {{ x: 2 }};\n"
                    f"    let a: [[{q}::Data; 1]; 1] = [[c]];\n    io::println(d.x + a[0][0].x + g({q}::E::B(4)));\n}}\n")
                for engine in ("ast", "mir"):
                    run = invoke("run", "--engine", engine, self.source)
                    self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "7\n", ""))
                if word == "i32":
                    native = self.native(self.source)
                    self.assertEqual((native.returncode, native.stdout), (0, "7\n"))
                    formatted = self.fmt(self.source.read_bytes())
                    self.assertEqual(formatted.returncode, 0)
                    self.assertIn(b"fn f(x: [i32::Data; 1]) -> i32::Data", formatted.stdout)
        # 한 파일의 내장 표기와 미지원·예약 타입, 내장 이름공간 진단은 그대로다.
        self.write("module experiment;\nfn c(ch: Channel<i32>) -> i32 { 0 }\nfn main() {\n"
                   "    let p: task::Priority = task::Priority::High;\n    let r: Range<i32> = 0..3;\n"
                   "    let m: f64[mg] = 1.0[mg];\n    let b: bool = true;\n}\n")
        self.assertEqual(invoke("check", self.source).returncode, 0)
        for body, column, text in [
            ("let x: u32 = 1;", 12, "unsupported type 'u32'"),
            ("let x: self::Data = 1;", 12, "unsupported type 'self'"),
            ("let x: Phi::Data = 1;", 15, "expected '<' after Phi"),
            ("let x: i32::Data::More = 1;", 21, "a type path is written Type or module::Type"),
            ("let x: i32::Data<i32> = 1;", 21, "generic type arguments are not supported on struct type 'i32::Data'"),
            ("let x: i32::Data[mg] = 1;", 21, "unit annotations in this prototype require f64[unit]"),
        ]:
            with self.subTest(body=body):
                self.write("module experiment;\nfn main() {\n    " + body + "\n}\n")
                bad = invoke("check", self.source)
                self.assertEqual(bad.returncode, 1)
                self.assertIn(f"{self.source}:3:{column}: [E_SYNTAX] {text}", bad.stderr)
        # 가져오지 않은 한정자는 이름 진단이며 내장 타입으로 읽지 않는다.
        self.write("module experiment;\nfn main() {\n    let x: u32::Data = 1;\n}\n")
        self.assertIn(":3:12: [E_NAME] unknown type `u32::Data`; `u32` is not the qualifier",
                      invoke("check", self.source).stderr)
        # 한 파일의 `Type::Variant` 패턴 불일치는 타입 진단 그대로이고, 가져오지 않은 한정자는 식과 같은 이름 진단이다.
        for pattern, code, text in [
            ("Other::A", "E_TYPE", "expected a variant of `Mode`, got `Other::A`"),
            ("Nope::A", "E_TYPE", "expected a variant of `Mode`, got `Nope::A`"),
            ("u32::Mode::On", "E_NAME", "unknown enum variant `u32::Mode::On`; `u32` is not the qualifier"),
        ]:
            with self.subTest(pattern=pattern):
                self.write("module experiment;\nenum Mode { On, Off }\nenum Other { A }\nfn main() {\n"
                           f"    match Mode::On {{ {pattern} => io::println(0), _ => io::println(1) }}\n}}\n")
                bad = invoke("check", self.source)
                self.assertEqual((bad.returncode, bad.stdout), (1, ""))
                self.assertTrue(bad.stderr.startswith(f"{self.source}:5:22: [{code}] {text}"), bad.stderr)

    def test_module_qualifier_wins_over_a_foreign_enum_with_the_same_name(self):
        # other가 한정자 `model`과 같은 이름의 열거형을 공개해도 `model::이름`은 model 모듈의 공개 항목이다.
        self.modules({
            "model.sal": ("module model;\nexport struct Point { export x: i32; }\nexport enum Shape { Dot, Size(i32) }\n"
                          "export fn make() -> Point { Point { x: 5 } }\n"),
            "other.sal": "module other;\nexport enum model { Value, Pair(i32), Rec { v: i32 } }\n",
        })
        header = "import model;\nimport other;"
        line = self.entry(header, (
            "let p: model::Point = model::Point { x: 3 };\n    let s = model::Shape::Size(4);\n"
            "    let o = other::model::Pair(2);\n"
            "    let n = match s { model::Shape::Dot => 0, model::Shape::Size(k) => k };\n"
            "    let m = match o { other::model::Pair(k) => k, _ => 0 };\n"
            "    io::println(p.x + model::make().x + n + m);"))
        for engine in ("ast", "mir"):
            run = invoke("run", "--engine", engine, self.source)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "OUTPUT-CANARY\n14\n", ""))
        # 실제로 없는 항목은 모듈 쪽 진단이고, 다른 모듈의 열거형 힌트로 바뀌지 않는다. 한정하지 않은 이름의 힌트는 남는다.
        for body, column, code, text in [
            ("let p = model::Rec { v: 1 };", 13, "E_NAME", "module `model` has no struct or enum `Rec`"),
            ("let p = model::Pair(1);", 13, "E_NAME", "module `model` has no function `Pair`"),
            ("let p = model::Value;", 13, "E_SYNTAX", "qualified function path `model::Value` requires an argument list"),
            ("let x: model = other::model::Value;", 12, "E_NAME", "exports it as `other::model`"),
            ("match other::model::Value { model::Value => io::println(1), _ => io::println(0) }", 33, "E_TYPE",
             "expected a variant of `other::model`, got `model::Value`"),
        ]:
            with self.subTest(body=body):
                self.entry(header, body)
                bad = invoke("check", self.source)
                self.assertEqual((bad.returncode, bad.stdout), (1, ""))
                self.assertTrue(bad.stderr.startswith(f"{self.source}:{line}:{column}: [{code}] "), bad.stderr)
                self.assertIn(text, bad.stderr)
                if "other" not in body: self.assertNotIn("other::model", bad.stderr)

    # 가져온 모듈의 소멸자와 실행 오류는 세 실행 방식에서 같은 감사 순서와 원래 위치를 낸다.
    def test_imported_destructors_and_failures_unwind_identically_across_modules(self):
        root = self.modules({"clinic/guard.sal": (
            "module clinic.guard;\n"
            "export struct Guard { export label: str; ~Guard() { trace::audit(self.label); } }\n"
            "export enum Held { Nothing, One(Guard) }\n"
            "export fn make(label: str) -> Guard { Guard { label } }\n"
            "export fn weigh(g: Guard, n: i32) -> i32 {\n    n * 1000000000\n}\n")})
        library = root / "clinic/guard.sal"
        program = ("module experiment;\nimport clinic.guard;\nfn main() {\n    let outer = guard::make(\"outer\");\n"
                   "    let held = guard::Held::One(guard::make(\"held\"));\n    io::println(\"before\");\n"
                   "    io::println(guard::weigh(guard::make(\"inner\"), ARG));\n"
                   "    if let guard::Held::One(g) = held { io::println(g.label); }\n}\n"
                   "#[test]\nfn heavy() {\n    let g = guard::make(\"test\");\n"
                   "    let w = guard::weigh(guard::make(\"arg\"), 5);\n}\n")
        overflow = f"{library}:6:7: [E_RUNTIME] i32 overflow in `*`\n"
        for argument, status, stdout, stderr in (
                ("1", 0, "before\n1000000000\nheld\n", "audit:inner\naudit:held\naudit:outer\n"),
                ("3", 1, "before\n", "audit:inner\naudit:held\naudit:outer\n" + overflow)):
            with self.subTest(argument=argument):
                self.write(program.replace("ARG", argument))
                for engine in ("ast", "mir"):
                    run = invoke("run", "--engine", engine, self.source)
                    self.assertEqual((run.returncode, run.stdout, run.stderr), (status, stdout, stderr))
                native = self.native(self.source)
                self.assertEqual((native.returncode, native.stdout, native.stderr), (status, stdout, stderr))
        report = self.suite("--engines=both", status=1)
        self.assertEqual(report["cases"][0]["failure"]["origin"], {"file": str(library), "line": 6, "column": 7})

    def test_inspect_hints_only_for_a_single_missing_module_declaration(self):
        prefix = "\ufeff/* 한😀 */ "
        for code in ("fn main() {}", "async fn main() {}", "export struct A;", "enum E { A }",
                     "#[test] fn check_it() {}", "import example; fn f() { missing(); }"):
            with self.subTest(code=code):
                at = self.inspect(prefix + code)["missingModule"]
                self.assertEqual(at, {"line": 0, "character": len(prefix.encode("utf-16-le")) // 2})
                self.assertNotIn("missingModule", self.inspect(prefix + "module demo;\n" + code))
        for code in ("", "// comment", "mod demo; fn main() {}", "module ; fn main() {}",
                     "import only;", "fn main() {} module late;", "fn bad() { let x = ; }"):
            self.assertNotIn("missingModule", self.inspect(code))
        self.assertEqual(self.inspect("// 😀\r\n  fn f() {}")["missingModule"], {"line": 1, "character": 2})

    def suite(self, *args, status=0, target=None):
        run = invoke("test", "--json", *args, target or self.source)
        self.assertEqual(run.returncode, status, run)
        report = json.loads(run.stdout)
        self.assertEqual(report["salusTests"], 1)
        return report

    def trace_report(self, *args, status=0, target=None):
        run = invoke("trace", "--json", *args, target or self.source)
        self.assertEqual((run.returncode, run.stderr), (status, ""), run)
        report = json.loads(run.stdout)
        self.assertEqual(report["salusTrace"], 1)
        return report

    def git(self, *args):
        if os.name != "posix":
            self.skipTest("Git impact analysis uses the POSIX driver")
        return subprocess.run(["git", "-C", str(self.source.parent), "-c", "user.name=Salus Test",
                               "-c", "user.email=salus@example.invalid", "-c", "commit.gpgsign=false",
                               "-c", "core.hooksPath=/dev/null", *args], check=True, capture_output=True,
                              text=True, timeout=10).stdout.strip()

    def revision(self):
        self.git("add", "-A")
        self.git("commit", "-qm", "fixture")
        return self.git("rev-parse", "HEAD")

    def impact(self, span, status=0, target=None):
        run = invoke("trace", "--json", "--impact", span, target or self.source.parent)
        self.assertEqual((run.returncode, run.stderr), (status, ""), run)
        report = json.loads(run.stdout)
        self.assertEqual((report["salusImpact"], report["complete"]), (1, status == 0))
        return report

    # indirect↔bounce 상호 재귀와 pre 계약을 거쳐 ID를 추적한다. .cache·node_modules의 깨진 파일은 무시해야 한다.
    def test_impact_tracks_checked_callers_contracts_and_cross_file_ids_in_commits(self):
        self.git("init", "-q")
        source = '''module capacity;
fn leaf(n: i32) -> bool { n > 0 }
fn indirect(n: i32) -> bool { if n < 1 { leaf(n) } else { bounce(n - 1) } }
fn bounce(n: i32) -> bool { indirect(n) }
#[req("REQ")] #[risk_control("RC", hazard="HZ")] fn accept(n: i32) -> i32 pre(indirect(n)) { n }
#[test] fn local_case() { let x = accept(2); }
fn plain() -> str { "OUTPUT-CANARY" }
#[test] fn plain_case() { let s = plain(); }'''
        self.write(source)
        root = self.source.parent
        extra = root / "nested"
        extra.mkdir()
        (extra / "other.sal").write_text('module other; #[verifies("RC")] #[test] fn local_case() { assert(false); }')
        for hidden in (".cache", "node_modules"):
            (root / hidden).mkdir()
            (root / hidden / "broken.sal").write_text("malformed")
        (root / "link.sal").symlink_to(extra / "other.sal")
        base = self.revision()
        self.write(source.replace("n > 0", "n >= 0").replace("fn plain()", "/* shifted */\nfn plain()"))
        head = self.revision()
        self.write("staged buffer")
        self.git("add", "case.sal")
        self.write("unstaged buffer")
        dirty = self.git("status", "--porcelain")
        report = self.impact(base + ".." + head)
        self.assertEqual((report["base"], report["head"]), (base, head))
        self.assertEqual([(c["kind"], c["after"]["name"]) for c in report["changes"]], [("modified", "leaf")])
        self.assertEqual([e["id"] for e in report["ids"]], ["RC", "REQ"])
        self.assertEqual(report["ids"][0]["after"], {"requirement": False, "hazards": ["HZ"], "hasTests": True})
        self.assertEqual([(s["file"], s["name"]) for s in report["retest"]],
                         [("case.sal", "local_case"), ("nested/other.sal", "local_case")])
        self.assertNotIn("OUTPUT-CANARY", str(report))
        self.assertEqual(self.impact("HEAD"), report)
        self.assertEqual(self.git("status", "--porcelain"), dirty)
        self.assertEqual(self.source.read_text(), "unstaged buffer")
        scoped = self.impact("HEAD", target=self.source)
        self.assertEqual([s["file"] for s in scoped["retest"]], ["case.sal"])
        self.assertEqual(self.impact("HEAD..HEAD")["changes"], [])

    def test_impact_follows_renames_deletions_and_both_versions_of_links(self):
        self.git("init", "-q")
        root = self.source.parent
        self.write('module api; #[req("OLD")] #[risk_control("RC", hazard="H1")] fn measure() {}')
        tests = root / "units.sal"
        tests.write_text('module units; #[test] #[verifies("OLD")] fn legacy() {}\n'
                         '#[test] #[verifies("RC")] fn removed() {}')
        moved = root / "old file.sal"
        moved.write_text('module floating; #[test] #[verifies("RC")] fn movable() {}')
        base = self.revision()
        initial = self.impact(base)
        self.assertIsNone(initial["base"])
        self.assertEqual({c["kind"] for c in initial["changes"]}, {"added"})
        dest = root / "새 [%] '$'\nfile.sal"
        self.git("mv", moved.name, dest.name)
        self.write('module api; #[req("NEW")] #[risk_control("RC", hazard="H2")] fn measure() {}')
        tests.write_text('module units; #[test] #[verifies("OLD")] fn legacy() {}\n'
                         '#[test] #[verifies("NEW")] fn fresh() {}')
        head = self.revision()
        report = self.impact(base + ".." + head)
        changed = {c["kind"]: c for c in report["changes"]}
        self.assertEqual(set(changed), {"added", "modified", "moved", "removed"})
        self.assertEqual((changed["moved"]["before"]["file"], changed["moved"]["after"]["file"]), (moved.name, dest.name))
        self.assertEqual((changed["removed"]["before"]["name"], changed["removed"]["after"]), ("removed", None))
        ids = {e["id"]: e for e in report["ids"]}
        self.assertEqual((ids["OLD"]["before"]["requirement"], ids["OLD"]["after"]["requirement"]), (True, False))
        self.assertEqual((ids["RC"]["before"]["hazards"], ids["RC"]["after"]["hazards"]), (["H1"], ["H2"]))
        self.assertEqual({(t["name"], t["file"]) for t in report["retest"]},
                         {("legacy", "units.sal"), ("fresh", "units.sal"), ("movable", dest.name)})
        added = self.impact("HEAD", target=dest)
        self.assertEqual((added["changes"][0]["kind"], added["retest"][0]["file"]), ("added", dest.name))
        removed = self.impact("HEAD", target=moved)
        self.assertEqual((removed["changes"][0]["kind"], removed["retest"]), ("removed", []))

    def test_impact_uses_merge_base_and_ignores_pure_source_reformatting(self):
        self.git("init", "-q")
        self.write("module a; fn one() -> i32 { 1 } fn two() -> i32 { 2 }")
        base = self.revision()
        self.git("checkout", "-qb", "topic")
        self.write("module a; fn two() -> i32 { 3 } fn one() -> i32 { 1 }")
        right = self.revision()
        self.git("checkout", "-qb", "other", base)
        self.write("module a; fn one() -> i32 { 0 } fn two() -> i32 { 2 }")
        left = self.revision()
        report = self.impact("other...topic")
        self.assertEqual((report["base"], report["head"]), (base, right))
        self.assertEqual([c["after"]["name"] for c in report["changes"]], ["two"])
        self.assertEqual([c["after"]["name"] for c in self.impact(left + ".." + right)["changes"]], ["one", "two"])
        self.write("module a; fn two() -> i32 { /* changed comment only */ 2 }\nfn one() -> i32 { 0 }")
        self.revision()
        same = self.impact("HEAD")
        self.assertEqual((same["changes"], same["ids"], same["retest"]), ([], [], []))

    def test_impact_distinguishes_a_missing_shallow_parent_from_an_initial_commit(self):
        self.git("init", "-q")
        self.write("module a; fn first() {}")
        self.revision()
        self.write("module a; fn second() {}")
        self.revision()
        with tempfile.TemporaryDirectory() as temp:
            clone = Path(temp) / "shallow"
            self.git("clone", "-q", "--no-local", "--depth=1", str(self.source.parent), str(clone))
            error = self.impact("HEAD", target=clone, status=2)
            self.assertEqual((error["errors"][0]["code"], error["retest"]), ("E_IMPACT_GIT", []))
            self.assertEqual(self.impact("HEAD..HEAD", target=clone)["changes"], [])

    def test_impact_serializes_git_paths_that_cannot_be_represented_in_utf8(self):
        self.git("init", "-q")
        self.write("module names; #[test] fn t() {}")
        blob = self.git("hash-object", "-w", "case.sal")
        name = b"byte-\xff.sal"
        record = b"100644 blob " + blob.encode("ascii") + b"\t" + name + b"\0"
        tree = subprocess.run(["git", "-C", str(self.source.parent), "mktree", "-z"], input=record,
                              check=True, capture_output=True).stdout.decode("ascii").strip()
        commit = self.git("commit-tree", tree, "-m", "raw name")
        report = self.impact(commit)
        for site in (report["changes"][0]["after"], report["retest"][0]):
            self.assertEqual((site["fileEncoding"], bytes.fromhex(site["file"])), ("hex", name))

    def test_impact_reports_unreadable_revisions_and_rejects_incomplete_selection(self):
        self.write("not tracked")
        self.assertEqual(self.impact("HEAD", status=2)["errors"][0]["code"], "E_IMPACT_GIT")
        self.git("init", "-q")
        self.write('module base; fn helper() {}')
        self.revision()
        self.write('module base; fn helper() { absent(); }')
        bad = self.revision()
        for span in ("HEAD", "HEAD..HEAD^"):
            report = self.impact(span, status=1)
            self.assertEqual([(e["revision"], e["file"], e["code"]) for e in report["errors"]], [(bad, "case.sal", "E_NAME")])
            self.assertEqual((report["changes"], report["ids"], report["retest"]), ([], [], []))
        self.assertEqual(self.impact("NO-SUCH-REV", status=2)["errors"][0]["code"], "E_IMPACT_GIT")
        self.assertEqual(self.impact("HEAD", target=self.source.with_name("untracked.sal"), status=2)["errors"][0]["code"], "E_IMPACT_GIT")
        for args in (("--impact",), ("--impact", "--json"), ("--impact", "HEAD", "--requirements", "ids")):
            self.assertEqual(invoke("trace", *args).returncode, 2)

    def test_impact_attributes_each_retest_to_the_changed_function_that_reaches_it(self):
        self.git("init", "-q")
        source = '''module split;
#[req("A")] fn alpha() -> i32 { 10 }
#[req("B")] fn beta() -> i32 { 20 }
#[test] #[verifies("A")] fn only_alpha() {}
#[test] #[verifies("B")] fn only_beta() {}
#[test] fn calls_both() { let n = alpha() + beta(); }'''
        self.write(source)
        self.revision()
        self.write(source.replace("10", "11").replace("20", "22"))
        self.revision()
        report = self.impact("HEAD")
        per_function = {c["after"]["name"]: (c["ids"], [s["name"] for s in c["retest"]]) for c in report["changes"]}
        self.assertEqual(per_function, {"alpha": (["A"], ["calls_both", "only_alpha"]),
                                        "beta": (["B"], ["calls_both", "only_beta"])})
        self.assertEqual([s["name"] for s in report["retest"]], ["calls_both", "only_alpha", "only_beta"])

    def test_impact_handles_implicit_destructor_calls_and_module_layout_changes(self):
        self.git("init", "-q")
        source = '''module resources;
fn note() { io::println("old"); }
struct Guard { label: str; ~Guard() { note(); } }
#[req("REQ-DROP")] fn use_guard() { let guard = Guard { label: "label" }; }
#[test] fn lifetime() { use_guard(); }
#[test] fn unrelated() {}'''
        self.write(source)
        self.revision()
        self.write(source.replace('"old"', '"new"'))
        self.revision()
        report = self.impact("HEAD")
        self.assertEqual([c["after"]["name"] for c in report["changes"]], ["note"])
        self.assertEqual(([i["id"] for i in report["ids"]], [t["name"] for t in report["retest"]]), (["REQ-DROP"], ["lifetime"]))
        self.write(self.source.read_text().replace("module resources", "module renamed"))
        self.revision()
        context = self.impact("HEAD")
        self.assertEqual({c["kind"] for c in context["changes"]}, {"module"})
        self.assertEqual({s["name"] for s in context["retest"]}, {"lifetime", "unrelated"})

    def test_trace_joins_checked_files_and_compares_only_the_selected_tests(self):
        self.write('''module suite;
/* #[verifies("COMMENT")] */
#[test] #[verifies("REQ-1", "RC-9")] fn first() { io::println("TRACE-OUTPUT-CANARY"); }
#[verifies("RC-9")] #[test] fn second() { assert(false); }
#[test] fn other() { assert(false); }''')
        implementation = self.source.with_name("z.sal")
        implementation.write_text('''module implementation;
#[req("REQ-1")] #[risk_control("RC-9", hazard = "HZ-2")] export fn alpha() {}
#[req("REQ-1")] fn beta() {}''')
        inventory = self.source.with_suffix(".txt")
        inventory.write_bytes(b"\xef\xbb\xbf  REQ-1\r\n\r\nREQ-1\n")
        args = ("--requirements", inventory)
        target = self.source.parent
        for hidden in (".cache", "node_modules"):
            (target / hidden).mkdir()
            (target / hidden / "unused.sal").write_text("not a module")
        report = self.trace_report(*args, target=target)
        self.assertTrue(report["allInputsChecked"])
        self.assertEqual(report["errors"], [])
        self.assertEqual(self.trace_report(*args, target=target), report)
        risk, req = report["rows"]
        self.assertEqual((risk["id"], risk["kind"], risk["hazard"]), ("RC-9", "risk_control", "HZ-2"))
        self.assertEqual([(t["name"], t["file"], t["line"]) for t in risk["tests"]],
                         [("first", str(self.source), 3), ("second", str(self.source), 4)])
        self.assertEqual((req["id"], req["kind"], req["inventory"]["line"]), ("REQ-1", "requirement", 1))
        self.assertEqual([i["name"] for i in req["implementations"]], ["alpha", "beta"])
        self.assertEqual([i["name"] for i in req["tests"]], ["first"])
        self.assertNotIn("TRACE-OUTPUT-CANARY", str(report))
        actual = self.suite("--engines=both", "--verifies", "RC-9", status=1, target=target)
        self.assertEqual([(t["name"], t["status"], t["verifies"]) for t in actual["cases"]],
                         [("first", "passed", ["RC-9", "REQ-1"]), ("second", "failed", ["RC-9"])])
        self.assertEqual(actual["cases"][1]["failure"]["code"], "E_RUNTIME")
        self.assertNotIn("TRACE-OUTPUT-CANARY", str(actual))
        selected = self.suite("--filter", "first", "--verifies", "REQ-1", target=target)["cases"]
        self.assertEqual([t["name"] for t in selected], ["first"])
        self.assertEqual(self.suite("--list", "--verifies", "rc-9", status=1)["errors"][0]["code"], "E_TEST_NONE")

    def test_trace_reports_orphans_public_functions_and_conflicting_hazards(self):
        self.write('''module graph;
#[req("S1")] #[risk_control("R1", hazard="H1")] export fn one() {}
#[risk_control("R1", hazard="H2")] fn two() {}
export fn unlinked() {}
#[test] #[verifies("ORPHAN", "R1")] fn verify() {}''')
        inventory = self.source.with_suffix(".ids")
        inventory.write_text("EXTERNAL\n")
        report = self.trace_report("--requirements", inventory, status=1)
        self.assertTrue(report["allInputsChecked"])
        self.assertEqual({(i["code"], i.get("id"), i["line"]) for i in report["errors"]}, {
            ("E_TRACE_PUBLIC", None, 4), ("E_TRACE_CONFLICT", "R1", 3),
            ("E_TRACE_IMPLEMENTATION", "EXTERNAL", 1), ("E_TRACE_TEST", "EXTERNAL", 1),
            ("E_TRACE_IMPLEMENTATION", "ORPHAN", 5), ("E_TRACE_TEST", "S1", 2)})
        self.assertEqual(next(i for i in report["errors"] if i.get("id") == "EXTERNAL")["file"], str(inventory))
        for first, second in (("req", "risk"), ("risk", "req")):
            attrs = {"req": '#[req("S1")]', "risk": '#[risk_control("S1", hazard="H1")]'}
            self.write(f'module collide; {attrs[first]} fn a() {{}} {attrs[second]} fn b() {{}} '
                       '#[test] #[verifies("S1")] fn t() {}')
            inventory.write_text("S1\n")
            errors = self.trace_report("--requirements", inventory, status=1)["errors"]
            self.assertEqual([(i["code"], i["name"]) for i in errors],
                             [("E_TRACE_CONFLICT", "a" if first == "risk" else "b")])

    def test_trace_distinguishes_missing_input_invalid_source_and_absent_links(self):
        self.write('module implementation; #[req("R")] fn helper() {}')
        target = self.source.parent
        self.source.with_name("z.sal").write_text('module invalid; fn bad() { unknown(); }')
        report = self.trace_report(target=target, status=1)
        self.assertFalse(report["allInputsChecked"])
        self.assertEqual([e["code"] for e in report["errors"]], ["E_NAME"])
        inventory = target / "list"
        io = self.trace_report("--requirements", inventory, target=target, status=2)
        self.assertFalse(io["allInputsChecked"])
        self.assertEqual([e["code"] for e in io["errors"]], ["E_TRACE_IO", "E_NAME"])
        inventory.write_text("R\nnot an ID\n")
        invalid = self.trace_report("--requirements", inventory, status=1)
        self.assertEqual([(e["file"], e["line"], e["code"]) for e in invalid["errors"]],
                         [(str(inventory), 2, "E_TRACE_INVENTORY")])
        self.write('module unlinked; fn main() {}')
        self.assertEqual(self.trace_report(status=1)["errors"][0]["code"], "E_TRACE_EMPTY")
        for args in (("trace", "--requirements"), ("trace", "--json", "--json"), ("test", "--verifies", "-x")):
            self.assertEqual(invoke(*args).returncode, 2)

    def test_trace_attributes_validate_roles_and_remain_visible_while_editing(self):
        for declaration in (
            '#[req("")] fn t() {}', '#[req("a b")] fn t() {}', '#[req(7)] fn t() {}',
            '#[risk_control("R")] fn t() {}', '#[risk_control("R", other="H")] fn t() {}',
            '#[verifies("R")] fn t() {}', '#[verifies()] #[test] fn t() {}',
            '#[test] #[req("R")] fn t() {}', '#[req("R")] struct S {}',
            '#[req("R")] #[risk_control("R", hazard="H")] fn t() {}',
            '#[verifies("R", "R")] #[test] fn t() {}'):
            with self.subTest(declaration=declaration):
                self.write("module bad; " + declaration)
                self.assertEqual(self.trace_report(status=1)["errors"][0]["code"], "E_SYNTAX")
        source = 'module edit; #[verifies("R")] #[test] fn broken() { missing + ; }\n#[test] fn next() {}'
        found = [(s["name"], s.get("verifies")) for s in self.inspect(source)["symbols"] if s.get("test")]
        self.assertCountEqual(found, [("broken", ["R"]), ("next", None)])
        example = ROOT / "examples/traceability.sal"
        self.assertEqual(invoke("fmt", "--check", example).returncode, 0)
        self.assertEqual(invoke("run", example).stdout, "true\n")
        report = self.suite("--verifies", "RC-CAPACITY", "--engines=both", target=example)
        self.assertEqual([case["status"] for case in report["cases"]], ["passed", "passed"])

    def test_unit_runner_discovers_attributes_and_keeps_program_entry_separate(self):
        self.write('''module tests;
/* #[test] fn commented() {} */
fn main() { io::println("ordinary main"); }
fn helper() -> str { "#[test] fn in_string() {}" }
#[ /* whitespace */ test ] export fn first() { assert(true); }
#[test]
async fn later() { time::sleep_until(3).await; assert(true); }''')
        listed = self.suite("--list")["cases"]
        self.assertEqual([(c["name"], c["line"], c["status"]) for c in listed],
                         [("first", 5, "listed"), ("later", 7, "listed")])
        self.assertEqual([c["name"] for c in self.suite("--filter", "later")["cases"]], ["later"])
        self.assertEqual(invoke("run", self.source).stdout, "ordinary main\n")
        bad = self.suite("--filter", "main", status=1)
        self.assertEqual((bad["cases"], bad["errors"][0]["code"]), ([], "E_TEST_NONE"))
        self.write("module lib; #[test] fn works() {}")
        self.assertEqual(invoke("check", self.source).returncode, 0)
        self.assertIn("E_NAME", invoke("run", self.source).stderr)
        self.assertIn(b"#[test]\nfn works()", self.fmt(self.source.read_bytes()).stdout)
        wrapped = b"module lib; #[\n test\n] fn works() {}"
        formatted = self.fmt(wrapped).stdout
        self.assertIn(b"#[\n    test\n]\nfn works()", formatted)
        self.assertEqual(self.fmt(formatted).stdout, formatted)
        self.write("module ordinary; fn helper() {}")
        self.assertIn("E_NAME", invoke("check", self.source).stderr)
        self.assertEqual(self.suite("--list")["cases"], [])
        self.assertEqual(self.suite(status=1)["errors"][0]["code"], "E_TEST_NONE")

    def test_unit_runner_compares_results_and_panics_continues_and_isolates_input(self):
        self.write('''module differential;
#[test] fn before() { let line = io::read_line(); assert(line == "once\\n"); }
#[test] fn broken() {
    io::println("PRIVATE-SENTINEL");
    assert(false);
}
#[test] fn value() -> i32 { -7 }
#[test] async fn after() -> i32 {
    time::sleep_until(2).await;
    let line = io::read_line(); assert(line == "once\\n"); 0
}''')
        fixture = self.source.with_suffix(".input")
        fixture.write_bytes(b"once\n")
        for engines in ("ast", "mir", "native", "both"):
            with self.subTest(engines=engines):
                report = self.suite("--engines=" + engines, "--input", fixture, status=1)
                self.assertEqual(report["errors"], [])
                self.assertEqual([(c["name"], c["status"]) for c in report["cases"]],
                                 [("before", "passed"), ("broken", "failed"), ("value", "failed"), ("after", "passed")])
                panic = report["cases"][1]["failure"]
                self.assertEqual((panic["line"], panic["column"], panic["code"]), (5, 5, "E_RUNTIME"))
                self.assertEqual(report["cases"][2]["failure"]["code"], "E_TEST_RESULT")
                self.assertNotIn("PRIVATE-SENTINEL", json.dumps(report))
        plain = invoke("test", "--input", fixture, self.source)
        self.assertIn("2 passed, 2 failed, 0 errors", plain.stdout)
        self.assertIn("assertion failed", plain.stderr)
        self.assertNotIn("PRIVATE-SENTINEL", plain.stdout + plain.stderr)

    # 선언 하나가 잘못되면 --filter로 고른 시험도 실행하지 않고 cases가 비어야 한다.
    def test_unit_runner_validates_modules_before_execution_and_scans_directories(self):
        for decl, code in (("#[test] fn t(x: i32) {}", "E_TYPE"), ("#[test] fn t() -> bool { true }", "E_TYPE"),
                           ("#[test] struct S {}", "E_SYNTAX"), ("#[test()] fn t() {}", "E_SYNTAX"),
                           ("#[other] fn t() {}", "E_SYNTAX"), ("#[test] #[test] fn t() {}", "E_SYNTAX"),
                           ("# [test] fn t() {}", "E_SYNTAX"), ("#/*gap*/[test] fn t() {}", "E_SYNTAX"),
                           ("fn broken() { absent; }", "E_NAME")):
            with self.subTest(decl=decl):
                self.write('module invalid; #[test] fn first() { io::println("early"); }\n' + decl)
                report = self.suite("--filter", "first", status=1)
                self.assertEqual((report["cases"], report["errors"][0]["code"]), ([], code))
        self.write("module a; #[test] fn one() {}")
        sub = self.source.parent / "tests"
        sub.mkdir()
        (sub / "more.sal").write_text("module b; #[test] fn two() {}")
        hidden = self.source.parent / ".salus-build"
        hidden.mkdir()
        (hidden / "unused.sal").write_text("not source")
        self.assertEqual([c["name"] for c in self.suite(target=self.source.parent)["cases"]], ["one", "two"])
        default = subprocess.run([str(BINARY), "test", "--list"], cwd=self.source.parent, capture_output=True, text=True)
        self.assertEqual((default.returncode, default.stdout.count("listed ")), (0, 2))
        missing = self.source.parent / "not here.sal"
        self.assertEqual(self.suite(target=missing, status=2)["errors"][0]["code"], "E_TEST_TOOL")
        for args in (["--engines==bad"], ["--filter"], ["--json", "--json"], ["--input", missing, self.source]):
            self.assertEqual(invoke("test", *args).returncode, 2)

    def test_unit_runner_detects_actual_native_divergence_without_revealing_data(self):
        self.write('module mixed;\n#[test] fn probe() { io::println("HIDDEN-ALPHA"); }\n'
                   '#[test] fn value() -> i32 { 0 }\n#[test] fn stops() { assert(false); }\n'
                   '#[test] fn audited() { trace::audit("HIDDEN-AUDIT"); }')
        # 실제 링커 경계에서 테스트마다 관찰 가능한 값 하나를 바꾼다. 두 인터프리터는 모두 원래 값을 유지한다.
        wrapper = self.source.parent / "linker with spaces"
        wrapper.write_text("#!" + sys.executable + "\nimport os, sys\nfrom pathlib import Path\n"
                           "p = next(Path(arg) for arg in sys.argv if arg.endswith('.ll'))\n"
                           "data = p.read_bytes(); assert b'HIDDEN-ALPHA' in data\n"
                           "data = data.replace(b'HIDDEN-ALPHA', b'HIDDEN-OMEGA').replace(b'HIDDEN-AUDIT', b'HIDDEN-OTHER')\n"
                           "data = data.replace(b'call void @salus_result_i32(i32 %result)', b'call void @salus_result_i32(i32 9)')\n"
                           "p.write_bytes(data.replace(b'i32 4, i32 22', b'i32 4, i32 23'))\n"
                           "os.execvp('clang++', ['clang++', *sys.argv[1:]])\n")
        wrapper.chmod(0o700)
        run = subprocess.run([str(BINARY), "test", "--json", "--engines=both", self.source],
                             env=dict(os.environ, SALUS_CLANGXX=str(wrapper)), text=True, capture_output=True, timeout=20)
        self.assertEqual((run.returncode, run.stderr), (1, ""), run)
        self.assertEqual([(c["name"], c["failure"]["code"]) for c in json.loads(run.stdout)["cases"]],
                         [(name, "E_TEST_DIFF") for name in ("probe", "value", "stops", "audited")])
        self.assertNotIn("HIDDEN-", run.stdout)

    @unittest.skipUnless(os.name == "posix", "native testing uses a POSIX child process")
    def test_unit_runner_handles_large_binary_streams_and_closed_parent_stdin(self):
        self.write("module binary; #[test] fn echo() { let value = io::read_line(); io::println(value); trace::audit(value); }")
        fixture = self.source.with_suffix(".input")
        fixture.write_bytes(b"chunk\x00" * 50000 + b"\n")
        run = subprocess.run([str(BINARY), "test", "--json", "--engines=both", "--input", fixture, self.source],
                             capture_output=True, preexec_fn=lambda: os.close(0), timeout=30)
        self.assertEqual((run.returncode, run.stderr), (0, b""), run)
        self.assertEqual(json.loads(run.stdout)["cases"][0]["status"], "passed")
        self.assertNotIn(b"chunk", run.stdout)

    def fmt(self, source, *args):
        return subprocess.run([str(BINARY), "fmt", *args, "--stdin"], input=source, capture_output=True, timeout=12)

    def test_fmt_preserves_source_spelling_comments_and_grammar(self):
        source = ('\ufeffmodule x;import std.io;\r\n/// 문서 😀\r\n'
                  'fn main(){let a:Phi<str>=Phi::new("a  b"); // 뒤 😀\r\n'
                  'let q= /* outer /* nested */ 그대로 */ 3[[degR]/h];'
                  'let b=[1,2];let x=if(b[0]<b[1]){-b[0]}else{0};'
                  'io::println(f"{{문자}}  { b [ 0 ] + 1 }\r\n  둘");}').encode()
        expected = ('\ufeffmodule x;\r\nimport std.io;\r\n\r\n/// 문서 😀\r\nfn main() {\r\n'
                    '    let a: Phi<str> = Phi::new("a  b"); // 뒤 😀\r\n'
                    '    let q = /* outer /* nested */ 그대로 */ 3[[degR]/h];\r\n'
                    '    let b = [1, 2];\r\n    let x = if (b[0] < b[1]) {\r\n'
                    '        -b[0]\r\n    } else {\r\n        0\r\n    };\r\n'
                    '    io::println(f"{{문자}}  { b [ 0 ] + 1 }\r\n  둘");\r\n}\r\n').encode()
        result = self.fmt(source)
        self.assertEqual((result.returncode, result.stdout, result.stderr), (0, expected, b""))
        self.assertEqual(self.fmt(expected).stdout, expected)
        for literal in (b'"a  \nb\\u{41}"', b'f"{{}}{ f"x" }"'):
            text = b'module m;fn main(){let s=' + literal + b';}'
            self.assertIn(literal, self.fmt(text).stdout)
        for ending in (b"\r", b"\r\r\n"):
            result = self.fmt(b"module x;\nfn main() {} // tail" + ending)
            self.assertEqual(self.fmt(result.stdout).stdout, result.stdout)

    def test_fmt_cli_check_tabs_invalid_input_and_editor_protocol(self):
        source = b'module x;fn lib(a:[i32;2])->i32{a[0]}'
        tabs = b'module x;\n\nfn lib(a: [i32; 2]) -> i32 {\n\ta[0]\n}\n'
        self.assertEqual(self.fmt(source, "--use-tabs").stdout, tabs)
        spaces = tabs.replace(b"\t", b"  ")
        self.assertEqual(self.fmt(source, "--indent-width", "2").stdout, spaces)
        self.assertEqual(json.loads(self.fmt(source, "--editor", "--use-tabs").stdout),
                         {"salusFormat": 1, "text": tabs.decode()})
        self.source.write_bytes(source)
        checked = invoke("fmt", "--check", self.source)
        self.assertEqual((checked.returncode, checked.stdout, checked.stderr), (1, "", ""))
        self.assertEqual(self.source.read_bytes(), source)
        self.assertEqual(self.fmt(tabs, "--check", "--use-tabs").returncode, 0)
        self.assertEqual(invoke("fmt", "--indent-width", "2", self.source).stdout.encode(), spaces)
        invalid = b'module x;fn broken(){let x="PRIVATE-SENTINEL'
        for opts in ([], ["--check"], ["--editor"]):
            result = self.fmt(invalid, *opts)
            self.assertEqual((result.returncode, result.stdout), (1, b""))
            self.assertIn(b"E_SYNTAX", result.stderr)
            self.assertNotIn(b"PRIVATE-SENTINEL", result.stderr)
        for opts in (["--indent-width", "0"], ["--indent-width", "17"], ["--indent-width", "x"],
                     ["--use-tabs", "--indent-width", "2"], ["--editor", "--check"], ["--other"]):
            self.assertEqual(self.fmt(source, *opts).returncode, 2)

    def test_fmt_preserves_execution_across_backends_and_adds_no_side_effects(self):
        data = (b'module live;struct N{val:i32;}fn twice(n:N)->i32 post(r:r>=0){n.val*2}'
                b'fn main(){let val:i32=7;let n=N{val};io::println(f"answer  { twice(n) }");}')
        self.source.write_bytes(data)
        formatted = self.fmt(data)
        self.assertEqual((formatted.returncode, formatted.stderr), (0, b""))
        self.assertNotEqual(formatted.stdout, data)
        for content in (data, formatted.stdout):
            self.source.write_bytes(content)
            for engine in ("ast", "mir"):
                result = invoke("run", "--engine", engine, self.source)
                self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "answer  14\n", ""))
            native = self.source.with_suffix("")
            self.assertEqual(invoke("build", "-o", native, self.source).returncode, 0)
            self.assertEqual(subprocess.check_output([str(native)]), b"answer  14\n")
        # 포매팅은 문법적으로 올바른 라이브러리를 받아들이며 그 본문은 결코 실행하지 않는다.
        broken = self.fmt(b'module x;fn unused(){assert(false);let n=unknown;}')
        self.assertEqual((broken.returncode, broken.stderr), (0, b""))

    def test_fmt_preserves_parser_boundaries_and_is_idempotent_for_repository_examples(self):
        compact = (b'module x; fn f(p:Channel<Channel<i32>>,q:Phi<str>)->bool {'
                   b' let a: [i32;2] = [1;2]; let b=1 . /* keep */ method();'
                   b' task::scope(async |s| { s.spawn(work()); }).await;'
                   b' (q as Phi<str>==q) }')
        out = self.fmt(compact)
        self.assertEqual((out.returncode, out.stderr), (0, b""))
        for token in (b'Channel<Channel<i32>>', b'[i32; 2] = [1; 2]', b'1 . /* keep */ method()',
                      b'async |s| {\n        s.spawn(work());\n    }).await;', b'Phi<str> == q'):
            self.assertIn(token, out.stdout)
        examples = [f.read_bytes() for f in sorted((ROOT / "examples").glob("*.sal"))]
        self.assertTrue(examples)
        for source in [out.stdout, *examples]:
            if source.startswith((b"// doc: requires ", b"// doc: roadmap(")):
                continue  # 설계 예제는 프로토타입 범위 밖의 언어 기능을 사용한다.
            first = self.fmt(source)
            self.assertEqual((first.returncode, first.stderr), (0, b""))
            self.assertEqual(self.fmt(first.stdout).stdout, first.stdout)

    def inspect(self, source):
        result = subprocess.run([str(BINARY), "inspect", "--stdin"], input=source, text=True,
                                capture_output=True, timeout=12)
        self.assertEqual((result.returncode, result.stderr), (0, ""), result)
        self.assertNotIn("PRIVATE-SENTINEL", result.stdout)
        data = json.loads(result.stdout)
        self.assertEqual(data["version"], 1)
        return data

    def test_inspect_uses_checked_scopes_and_utf16_source_ranges(self):
        source = ("\ufeffmodule nav; /* 한😀 */ struct Dose { mg: f64[mg]; }\r\n"
                  "fn value(d: Dose) -> f64[mg] post(result: result >= 0[mg]) {\r\n"
                  " let mg = d.mg;\r\n let box = { let mg = mg + 1[mg]; Dose { mg } };\r\n"
                  ' let hidden = "PRIVATE-SENTINEL";\r\n box.mg\r\n}\r\n')
        doc = self.inspect(source)
        symbols = doc["symbols"]
        def at(line, col):
            return [symbols[o["symbol"]]["selectionRange"]["start"] for o in doc["occurrences"]
                    if "symbol" in o and o["range"]["start"] == {"line": line, "character": col}]
        def pos(line, column):
            return {"line": line, "character": column}
        prefix = source.split("Dose", 1)[0]
        self.assertEqual(symbols[0]["selectionRange"]["start"], pos(0, len(prefix.encode("utf-16-le")) // 2))
        self.assertEqual(symbols[0]["range"]["start"]["character"], len(prefix.encode("utf-16-le")) // 2 - 7)
        root_field = symbols[1]["selectionRange"]["start"]
        lines = source.splitlines()
        self.assertEqual(at(3, lines[3].index("mg +")), [pos(2, 5)])
        self.assertEqual(at(3, lines[3].index("mg }")), [pos(3, lines[3].index("mg =")), root_field])
        self.assertEqual(at(5, lines[5].index("mg")), [root_field])
        self.assertEqual(at(1, lines[1].index("result >=")), [pos(1, lines[1].index("result:"))])
        self.assertEqual([s["detail"] for s in symbols if s["name"] == "box"], ["let box: Dose"])
        self.source.write_bytes(source.encode("utf8"))
        self.assertEqual(json.loads(invoke("inspect", self.source).stdout), doc)
        self.assertEqual(self.inspect(source.replace("\r\n", "\r")), doc)

    def test_named_inspect_types_local_imports_without_foreign_navigation_ranges(self):
        root = self.source.parent
        library = root / "ward" / "rate.sal"
        library.parent.mkdir()
        library.write_text("module ward.rate; export struct Dose { export value: i32; } "
                           "export fn get() -> Dose { Dose { value: 7 } } fn foreign() {}\n")
        source = ("module app;\nimport ward.rate;\nstruct Dose { value: bool; }\n"
                  "fn work(d: rate:: Dose) {\n  let sample = rate::get();\n  let amount = sample.value;\n}\n"
                  "fn solo() { let stable = true; }\n")
        self.write(source)
        manifest = root / "program.salproj"
        manifest.write_text(f'entry "{self.source.name}";\n')

        def indexed(*args, stdin=None):
            result = subprocess.run([str(BINARY), "inspect", *map(str, args)], input=stdin, text=True,
                                    capture_output=True, cwd=root, timeout=4)
            self.assertEqual((result.returncode, result.stderr), (0, ""), result)
            return json.loads(result.stdout)

        linked = indexed(self.source)
        self.assertEqual(indexed(self.source.name), linked)
        self.assertEqual(indexed(manifest), linked)
        self.write("module saved; fn saved_only() {}\n")
        self.assertEqual(indexed("--stdin", self.source, stdin=source), linked)
        self.assertEqual(indexed("--stdin", "./" + self.source.name, stdin=source), linked)
        self.assertEqual(indexed("--project", manifest, "--stdin", root / "nested" / "open.sal", stdin=source), linked)
        self.assertEqual(indexed("--stdin", self.source, stdin=source + 'fn broken() { "'), linked)
        self.assertEqual(linked["version"], 1)
        self.assertEqual([symbol["name"] for symbol in linked["symbols"]],
                         ["Dose", "value", "work", "solo", "d", "sample", "amount", "stable"])
        self.assertEqual({symbol["name"]: symbol["detail"] for symbol in linked["symbols"]}["sample"], "let sample: ward.rate::Dose")
        self.assertIn("let amount: i32", [symbol["detail"] for symbol in linked["symbols"]])
        details = {item.get("detail"): item for item in linked["occurrences"]}
        for name in ("struct ward.rate::Dose", "rate::get -> ward.rate::Dose", "value: i32"):
            self.assertNotIn("symbol", details[name])
        self.assertEqual(details["struct ward.rate::Dose"]["range"]["start"], {"line": 3, "character": 18})

        anonymous = self.inspect(source)
        self.assertEqual(indexed("--stdin", self.source.name, stdin=source), anonymous)
        self.assertNotIn("let amount: i32", [symbol["detail"] for symbol in anonymous["symbols"]])
        independent_source = source.replace("work(d: rate:: Dose)", "work()")
        independent = self.inspect(independent_source)
        self.assertIn("let stable: bool", [symbol["detail"] for symbol in independent["symbols"]])
        for invalid in ("struct Broken { item: Nope; }", "export fn bad() -> Nope { 2 }"):
            library.write_text("module ward.rate; " + invalid + "\n")
            self.assertEqual(indexed("--stdin", self.source, stdin=independent_source), independent)
        library.unlink()
        self.assertEqual(indexed("--stdin", self.source, stdin=source), anonymous)
        if hasattr(os, "mkfifo"):
            os.mkfifo(library)
            self.assertEqual(indexed("--stdin", self.source, stdin=source), anonymous)

    def test_inspect_foreign_definitions_use_exact_utf16_identifier_ranges(self):
        library = self.source.parent / "ward" / "rate.sal"
        library.parent.mkdir()
        saved = ["module ward.rate; /* 😀 */ export fn get() -> Dose { Dose { value: 1, secret: 2 } }",
                 "export struct Dose { /* 😀 */ export value: i32; secret: i32; }",
                 "export enum Mode { Ready }", "export struct Open { export value: i32; }",
                 "fn hidden() {} struct Secret;"]
        disk = "\ufeff" + "\r".join(saved[:2]) + "\r\n" + "\r\n".join(saved[2:])
        library.write_bytes(disk.encode())
        lines = ["module current;", "import ward.rate;", "fn get() -> bool { true }",
                 "struct Dose { value: bool; }", "fn work(mode: rate::Mode) {", "  let local = get();",
                 "  let foreign = rate::get();", "  let amount = foreign.value;", "  let explicit = rate::Open { value: 3 };", "}",
                 "fn inaccessible(x: rate::Dose) { let wrong = x.secret; }", "fn hidden_call() { rate::hidden(); }",
                 "fn private_type() { let wrong: rate::Secret = false; }"]

        def indexed():
            result = subprocess.run([str(BINARY), "inspect", "--stdin", str(self.source)], input="\n".join(lines),
                                    capture_output=True, text=True, timeout=5)
            self.assertEqual((result.returncode, result.stderr), (0, ""), result.stderr)
            return json.loads(result.stdout)

        def at(index, line, name, content):
            offset = content.index(name)
            return [item for item in index["occurrences"] if item["range"]["start"] == {"line": line, "character": offset}]

        index = indexed()
        self.assertEqual(index["version"], 1)
        self.assertEqual(index["definitionSources"], {"1": {"path": "ward/rate.sal",
                         "sha256": hashlib.sha256("\n".join(saved).encode()).hexdigest()}})
        for use_line, token, decl_line, decl_token in [(4, "Mode", 2, "Mode"), (6, "get", 0, "get"),
                                                      (7, "value", 1, "value"), (8, "Open", 3, "Open"),
                                                      (8, "value", 3, "value"), (10, "Dose", 1, "Dose")]:
            [item] = at(index, use_line, token, lines[use_line])
            prefix = saved[decl_line][:saved[decl_line].index(decl_token)]
            start = len(prefix.encode("utf-16-le")) // 2
            self.assertNotIn("symbol", item)
            self.assertEqual(item["definition"], {"source": 1, "range": {
                "start": {"line": decl_line, "character": start},
                "end": {"line": decl_line, "character": start + len(decl_token)}}})
        [local] = at(index, 5, "get", lines[5])
        self.assertNotIn("definition", local)
        self.assertEqual(index["symbols"][local["symbol"]]["name"], "get")
        for line, token in [(10, "secret"), (11, "hidden"), (12, "Secret")]:
            self.assertFalse(any("definition" in item for item in at(index, line, token, lines[line])))
        library.write_bytes(disk.encode().replace("😀".encode(), b"\xff"))
        self.assertNotIn("definitionSources", indexed())

    # inspect는 assert(false)를 실행하지 않는다. 닫히지 않은 문자열 뒤에도 앞 선언의 심볼을 유지한다.
    def test_inspect_recovers_valid_declarations_without_executing(self):
        valid = "module nav; fn danger() { assert(false); } fn good(n: i32) -> i32 { let k = n + 1; k }"
        before = self.inspect(valid)
        self.assertEqual(self.inspect(valid + ' fn unfinished() { let s = "PRIVATE-SENTINEL'), before)
        broken = self.inspect(valid.replace("assert(false);", "unknown;"))
        self.assertIn("let k: i32", [s["detail"] for s in broken["symbols"]])
        self.assertEqual(self.inspect("module nav; fn unfinished(")["symbols"], [])
        self.assertEqual(self.inspect(valid + " @")["symbols"], before["symbols"])
        damaged = ('module nav; fn first() {} fn broken() { let x = ; '
                   '/* fn PRIVATE-SENTINEL() {} */ f"fn PRIVATE-SENTINEL() {{}} {5}"; } '
                   'export async fn recovered() { let count: i32 = 1; }')
        recovered = self.inspect(damaged)
        self.assertEqual([s["name"] for s in recovered["symbols"]], ["first", "recovered", "count"])
        self.assertEqual(recovered["symbols"][-1]["detail"], "let count: i32")

    def test_library_check_allows_missing_main_and_still_checks_all_bodies(self):
        self.write("module lib; fn helper() -> i32 { 1 }")
        self.assertEqual(invoke("check", self.source).returncode, 1)
        self.assertEqual(invoke("check", "--library", self.source).returncode, 0)
        self.assertEqual(invoke("run", self.source).returncode, 1)
        for body, code in (("fn helper() { unknown; }", "E_NAME"), ("fn main(n: i32) {}", "E_TYPE")):
            p = subprocess.run([str(BINARY), "check", "--library", "--stdin", "buffer.sal"],
                               input="module lib; " + body, text=True, capture_output=True)
            self.assertEqual((p.returncode, p.stdout), (1, ""))
            self.assertIn("buffer.sal:1:", p.stderr)
            self.assertIn(code, p.stderr)

    def repl_command(self, *args):
        if SANITIZE_NATIVE_REPL and args[:2] == ("--engine", "native"):
            args = (*args[:2], "--sanitize-native", *args[2:])
        return [str(BINARY), "repl", *map(str, args)]

    def repl(self, cells, *args):
        return subprocess.run(self.repl_command(*args), input=cells, text=True, capture_output=True, timeout=12)

    NATIVE_REPL_FUNCTIONS = [
        "fn adjust(n: i32) -> i32 { n + 10 }",
        "fn sum(n: i32, choose: bool) -> i32 { if choose { adjust(n) } else { n } }",
        "fn negate(yes: bool) -> bool { !yes }",
        "fn quotient(n: i32, d: i32) -> i32 { n / d }",
        "fn recurse(n: i32) -> i32 { recurse(n) }",
        "fn checked(n: i32) pre(n >= 0) {}",
        "fn series(n: i32) -> i32 { var total: i32 = 0; for i in 1..=n { total += i; } total }",
    ]

    @contextmanager
    def live_native_repl(self, program, input_file=None, *, ir_snapshot=None):
        import select
        import shlex

        clang = os.environ.get("SALUS_CLANGXX") or "clang++"
        if not shutil.which(clang):
            self.skipTest("clang++ is not available")
        scratch = self.source.with_name("build temp")
        scratch.mkdir()
        mode = self.source.with_name("driver mode")
        log = self.source.with_name("driver log")
        missing = self.source.with_name("missing.c")
        missing.write_text("int only_unrelated_symbol(void) { return 1; }\n")
        driver = self.source.with_name("clang++ wrapper")
        snapshot = ""
        if ir_snapshot is not None:
            snapshot = f"""for word in "$@"; do
  case "$word" in
    *.ll) cp "$word" {shlex.quote(str(ir_snapshot))} ;;
  esac
done
"""
        driver.write_text(f"""#!/bin/sh
printf '%s\n' "$*" >> {shlex.quote(str(log))}
case "$(cat {shlex.quote(str(mode))} 2>/dev/null)" in
  fail) exit 1 ;;
  cell-fail)
    printf '%s\n' 'PRIVATE-DRIVER-CANARY'
    printf '%s\n' 'PRIVATE-DRIVER-CANARY' >&2
    exit 1 ;;
  missing|unloadable)
    for word in "$@"; do destination=$word; done
    if [ "$(cat {shlex.quote(str(mode))})" = unloadable ]; then
      printf '%s' 'invalid native module' > "$destination"
      exit 0
    fi
    exec {shlex.quote(clang)} -shared -fPIC -x c {shlex.quote(str(missing))} -o "$destination" ;;
esac
{snapshot}exec {shlex.quote(clang)} "$@"
""")
        driver.chmod(0o700)
        env = dict(os.environ, TMPDIR=str(scratch), SALUS_CLANGXX=str(driver))
        input_args = ["--input", input_file] if input_file is not None else []
        with subprocess.Popen(self.repl_command("--engine", "native", *input_args, program), stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env) as child:
            def console(commands, expected):
                child.stdin.write(commands.encode())
                child.stdin.flush()
                self.assertTrue(select.select([child.stdout], [], [], 10)[0], commands)
                self.assertEqual(child.stdout.readline(), (expected + "\n").encode(), commands)
                self.assertEqual(list(scratch.iterdir()), [], "temporary generation files must be removed")

            try:
                yield child, console, mode, log
            finally:
                if child.poll() is None:
                    child.kill()

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_swaps_complete_generations_and_retains_the_last_good_module(self):
        self.source = self.source.with_name("native module 한국어.sal")
        def declarations(functions):
            return "module live;\n" + "\n".join(functions) + "\n"
        original = declarations(self.NATIVE_REPL_FUNCTIONS)
        new = declarations(reversed(self.NATIVE_REPL_FUNCTIONS)).replace("n + 10", "n * 10")
        self.write(original)
        with self.live_native_repl(self.source) as (child, console, mode, log):
            console("sum(2,true)\n", "12")
            console("sum(-2147483648, false)\n", "-2147483648")
            console(":type quotient(2, 0)\n", "i32")
            console(":type checked(-1)\n", "unit")
            console("checked(0)\nseries(4)\n", "10")
            console("quotient(2,0)\nsum(3,true)\n", "13")
            console("sum(2147483647,true)\nsum(3,false)\n", "3")
            console("checked(-1)\nrecurse(0)\nnegate(true)\n", "false")
            console("sum(true,false)\nsum(2 + true,true)\nlet _ = sum(2,true);\nmissing()\nnegate(false)\n", "true")
            console(":reload\nsum(2,true)\n", "12")
            for bad in (
                original.replace("n + 10", "n + ;"),
                original.replace("n + 10", "undefined"),
                original.replace("fn adjust(n: i32)", "fn adjust(n: bool)"),
                original.replace("n + 10", "log::info(n); n + 1"),
            ):
                self.write(bad)
                console(":reload\nsum(2,true)\n", "12")
            self.source.unlink()
            console(":reload\nsum(2,true)\n", "12")
            self.write(new)
            for failure in ("fail", "unloadable", "missing"):
                mode.write_text(failure)
                console(":reload\nsum(2,true)\n", "12")
            mode.unlink()
            console(":reload\nsum(2,true)\n", "20")
            console("sum(2,true);\nnegate(true)\n", "false")
            out, err = child.communicate(timeout=10)
        self.assertEqual((child.returncode, out), (0, b""), err)
        self.assertEqual(err.count(b"[E_RUNTIME]"), 4, err)
        for message in (b"i32 division by zero", b"i32 overflow", b"precondition failed", b"recursion limit",
                        b"module interface changed", b"cannot read module file", b"native compilation or linking failed",
                        b"cannot load the native REPL module: ", b"missing its panic entry point",
                        b"unsupported runtime operations", b"Native module unchanged",
                        b"Native module reloaded"):
            self.assertIn(message, err)
        self.assertEqual(err.count(b"previous native module kept"), 8, err)
        self.assertEqual(len(log.read_text().splitlines()), 5)
        self.assertEqual(list(self.source.with_name("build temp").iterdir()), [])

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_links_project_qualifiers_and_reexports_and_rolls_back_failed_reloads(self):
        src = self.source.parent / "모듈 sources"
        lib = src / "lib"
        lib.mkdir(parents=True)
        manifest = self.source.with_name("sample project.salproj")
        entry, east, west, bridge, facade = src / "entry.sal", *(lib / (name + ".sal")
                                 for name in ("east", "west", "bridge", "facade"))
        original_manifest = f'entry "{src.name}/entry.sal";\n'
        original_entry = """module project;
import lib.east as left;
import lib.west as right;
import lib.facade as front;
fn adjust(n: i32) -> i32 { n + 1 }
fn both(n: i32) -> i32 { left::adjust(n) + right::adjust(n) }
"""
        original_east = """module lib.east;
export fn adjust(n: i32) -> i32 { n + 10 }
export fn alternate(n: i32) -> i32 { n + 40 }
export fn checked(n: i32) -> i32 { 10 / n }
fn secret() -> i32 { 9 }
"""
        original_bridge = ("module lib.bridge;\n"
                           "export import lib.east.{adjust as step, checked as checked_again};\n")
        original_facade = ("module lib.facade;\n"
                           "export import lib.bridge.{step as revised, checked_again as verify};\n")
        for file, text in ((manifest, original_manifest), (entry, original_entry), (east, original_east),
                           (west, "module lib.west; export fn adjust(n: i32) -> i32 { n + 100 }"),
                           (bridge, original_bridge), (facade, original_facade)):
            file.write_text(text)

        with self.live_native_repl(manifest) as (child, console, mode, log):
            for call, result in (("adjust(2)", "3"), ("left::adjust(2)", "12"), ("right::adjust(2)", "102"),
                                 ("both(2)", "114"), ("front::revised(2)", "12"), (":type front::verify(0)", "i32")):
                console(call + "\n", result)
            console("left::secret()\nsecret()\nbridge::step(2)\nlib::east::adjust(2)\nrevised(2)\n"
                    'left::adjust("synthetic-cell-literal")\n'
                    "front::verify(0)\nleft::adjust(2)\n", "12")
            console(":reload\nleft::adjust(2)\n", "12")

            def reject(path, bad):
                original = path.read_bytes()
                path.write_text(bad)
                console(":reload\nboth(2)\n", "114")
                path.write_bytes(original)

            reject(manifest, 'entry "broken.sal"')
            reject(manifest, f'entry "{src.name}/another.sal";')
            reject(entry, original_entry.replace("lib.east as left", "lib.east as renamed"))
            reject(entry, original_entry.replace("import lib.east as left;", "import lib.missing as left;"))
            reject(entry, original_entry.replace("import lib.east as left;\nimport lib.west as right;",
                                                "import lib.west as right;\nimport lib.east as left;"))
            reject(bridge, original_bridge.replace("adjust as step", "alternate as step"))
            reject(east, original_east.replace("n + 10", "n + ;"))
            reject(east, original_east.replace("n + 10", "unknown"))
            reject(west, "module lib.west; export fn adjust(n: i32, extra: i32) -> i32 { n + extra }")
            reject(east, original_east.replace("export fn adjust", "fn adjust").replace("n + 10", "n + 50"))
            # The runtime reader must neither wait on an unreadable FIFO nor publish a partial candidate.
            for blocked_path in (manifest, west):
                original = blocked_path.read_bytes()
                blocked_path.unlink()
                os.mkfifo(blocked_path)
                console(":reload\nfront::revised(2)\n", "12")
                blocked_path.unlink()
                blocked_path.write_bytes(original)
            # An editor can atomically replace the source inode without changing the file's logical identity.
            candidate = east.with_suffix(".tmp")
            candidate.write_text(original_east.replace("n + 10", "n * 10").replace("export fn checked", "\nexport fn checked"))
            candidate.replace(east)
            for failure in ("fail", "unloadable"):
                mode.write_text(failure)
                console(":reload\nfront::revised(2)\n", "12")
            mode.unlink()
            console(":reload\nfront::revised(2)\n", "20")
            console("both(2)\n", "122")
            console("front::verify(0)\nfront::verify(5)\n", "2")
            out, err = child.communicate(input=b":quit\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b""), err)
        report = err.decode()
        self.assertNotIn("synthetic-cell-literal", report)
        self.assertIn(f"{east}:4:39: [E_RUNTIME] i32 division by zero", report)
        self.assertIn(f"{east}:5:39: [E_RUNTIME] i32 division by zero", report)
        self.assertIn(f"{east}:2:", report)
        self.assertIn(f"{manifest}:1:", report)
        self.assertEqual(report.count("[E_MODULE_PRIVATE]"), 2, report)
        self.assertEqual(report.count("cell:1:1: [E_NAME]"), 4, report)
        for message in ("module graph changed", "project entry changed", f"interface changed; restart the native REPL ({west})",
                        "[E_PROJECT_IO]", "[E_MODULE_NOT_FOUND]",
                        "[E_SYNTAX]", "native compilation or linking failed", "cannot load the native REPL module",
                        "Native module unchanged", "Native module reloaded"):
            self.assertIn(message, report)
        self.assertEqual(report.count("previous native module kept"), 14, report)
        self.assertEqual(len(log.read_text().splitlines()), 4)

        # Direct .sal uses the entry's directory for the same graph, without a manifest.
        direct = self.repl("front::revised(2)\nboth(2)\n", "--engine", "native", entry)
        self.assertEqual((direct.returncode, direct.stdout, direct.stderr), (0, "20\n122\n", ""))
        failed = self.repl("", "--engine", "native", manifest.with_name("missing.salproj"))
        self.assertEqual(failed.returncode, 2)
        self.assertIn("[E_PROJECT_IO]", failed.stderr)

    def native_repl_diagnostic(self, child, commands, marker):
        import select

        child.stdin.write(commands.encode())
        child.stdin.flush()
        seen = b""
        while marker not in seen:
            self.assertTrue(select.select([child.stderr], [], [], 10)[0], commands)
            chunk = os.read(child.stderr.fileno(), 4096)
            self.assertTrue(chunk, seen)
            seen += chunk
        return seen

    def native_pause(self, child, commands, target, depth):
        marker = f"Paused before native call: {target} (depth {depth}).\n".encode()
        return self.native_repl_diagnostic(child, commands, marker)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_reloads_at_nested_call_without_replacing_active_frames(self):

        entry = self.source
        model, twin, facade = (entry.with_name(name + ".sal") for name in ("model", "twin", "facade"))
        caller = """module entry;
import model as left;
import twin as right;
import facade as front;
fn run(n: i32) -> i32 { body(n) }
fn body(n: i32) -> i32 {
    let r = right::work(n, true);
    let a = front::revised(n, true);
    let kept = 1000 + n;
    let b = left::work(n, false);
    marker();
    kept + (r + a) * 10 + b
}
fn marker() {}
fn recurse(n: i32) -> i32 { if n == 0 { 0 } else { recurse(n - 1) + 1 } }
"""
        original = """module model;
export fn work(n: i32, first: bool) -> i32 {
    if gate(first) { n + 1 } else { n + 2 }
}
fn secret() -> i32 { 9 }
fn gate(value: bool) -> bool { value }
"""
        entry.write_text(caller)
        model.write_text(original)
        twin.write_text("module twin; export fn work(n: i32, first: bool) -> i32 { n + 100 }")
        facade.write_text("module facade; export import model.{work as revised};")
        transcript = bytearray()
        snapshot = entry.with_name("generated LLVM.ll")
        with self.live_native_repl(entry, ir_snapshot=snapshot) as (child, console, mode, log):
            def pause(commands, target="model::work", depth=3):
                transcript.extend(self.native_pause(child, commands, target, depth))

            pause(":break front::revised\n:break left::secret\n:break indirect::work\nrun(2)\n")
            pause(":continue\n")
            for path, bad in (
                (model, original.replace("n + 1", "n + ;")),
                (model, original.replace("fn work(", "fn renamed(")),
                (model, "\n".join(original.splitlines()[0:1] + original.splitlines()[4:])),
                (model, original.replace("first: bool", "first: i32")),
                (entry, caller.replace("import model as left;\nimport twin as right;",
                                       "import twin as right;\nimport model as left;")),
            ):
                old = path.read_bytes()
                path.write_text(bad)
                transcript.extend(self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept\n"))
                path.write_bytes(old)
            console(":continue\n", "2056")

            # The old caller's first callee and local computation survive the swap. The pending call enters 2.
            pause("run(2)\n")
            pause(":continue\n")
            model.write_text(original.replace("n + 1", "n + 10").replace("n + 2", "n + 20"))
            entry.write_text(caller.replace("1000 + n", "2000 + n"))
            mode.write_text("unloadable")
            console(":reload\n:continue\n", "2056")
            mode.unlink()
            pause("run(2)\n")
            pause(":continue\n")
            console(":reload\n:continue\n", "2074")

            # A fresh caller now uses generation 2 for its locals and both calls.
            pause("run(2)\n")
            pause(":continue\n")
            console(":continue\n", "3164")

            # Cancel unwinds the invocation but keeps an accepted reload. Direct calls do not stop.
            pause("run(2)\n")
            model.write_text(original.replace("n + 1", "n + 100").replace("n + 2", "n + 200")
                             .replace("    if gate(first)", "    if n == 0 { 1 / n } else if gate(first)"))
            console(":reload\n:cancel\nfront::revised(2,false)\n", "202")
            pause("run(0)\n")
            console(":continue\nfront::revised(2,true)\n", "102")

            pause(":break recurse\nrecurse(2)\n", "entry::recurse", 2)
            pause(":continue\n", "entry::recurse", 3)
            console(":continue\n", "2")
            console(":clear\nrecurse(300)\nrecurse(0)\n", "0")
            out, err = child.communicate(timeout=10)
        report = (transcript + err).decode()
        self.assertEqual((child.returncode, out), (0, b""), report)
        self.assertEqual(report.count("Native module reloaded."), 2, report)
        self.assertEqual(report.count("previous native module kept"), 6, report)
        self.assertEqual(report.count("Native call cancelled."), 1, report)
        self.assertEqual(report.count("Paused before native call: model::work (depth 3)."), 10, report)
        self.assertIn(f"{model}:3:19: [E_RUNTIME] i32 division by zero", report)
        self.assertIn("recursion limit of 256", report)
        self.assertIn("[E_MODULE_PRIVATE]", report)
        self.assertIn("[E_NAME]", report)
        generations = log.read_text().splitlines()
        self.assertEqual(len(generations), 4)
        for generation in generations:
            self.assertEqual("-fsanitize=address,undefined" in generation.split(), SANITIZE_NATIVE_REPL)

        ir = snapshot.read_text().splitlines()
        functions = [line for line in ir if line.startswith("define ")]
        for name in ("@salus.fn.", "@salus_repl_call_", "@salus_repl_set_dispatch(", "@salus_read_line(", "@salus_fail("):
            self.assertTrue(any(name in definition for definition in functions), name)
        for definition in functions:
            self.assertEqual(" sanitize_address " in definition, SANITIZE_NATIVE_REPL, definition)
        pooled_bytes = [line for line in ir if line.startswith("@.str.")]
        self.assertTrue(pooled_bytes)
        for constant in pooled_bytes:
            self.assertEqual('section "__DATA_CONST,__salus_const"' in constant,
                             SANITIZE_NATIVE_REPL and sys.platform == "darwin", constant)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_keeps_multiple_active_generations_until_unwind(self):
        def version(caller, next_step, base):
            return ("module live;\n"
                    f"fn run() -> i32 {{ {caller} + step(1) }}\n"
                    f"fn step(n: i32) -> i32 {{ if n == 0 {{ {base} }} else {{ {next_step} + step(n - 1) }} }}")

        self.write(version(100, 10, 1))
        with self.live_native_repl(self.source) as (child, console, _, log):
            first = self.native_pause(child, ":break step\nrun()\n", "live::step", 2)
            self.write(version(200, 20, 2))
            second = self.native_pause(child, ":reload\n:continue\n", "live::step", 3)
            self.write(version(300, 30, 7))
            console(":reload\n:continue\n", "127")
            console(":clear\nrun()\n", "337")
            out, err = child.communicate(timeout=10)
        self.assertEqual((child.returncode, out), (0, b""), err)
        self.assertEqual((first + second + err).count(b"Native module reloaded."), 2)
        self.assertEqual(len(log.read_text().splitlines()), 3)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_pause_quit_or_eof_unwinds_without_entering_pending_call(self):
        clang = os.environ.get("SALUS_CLANGXX") or "clang++"
        if not shutil.which(clang):
            self.skipTest("clang++ is not available")
        self.write("module entry; fn panic(n: i32) -> i32 { 1 / n } fn outer() -> i32 { panic(0) }")
        for ending in ("", ":quit\n", "panic(0)\n:help\n"):
            result = self.repl(":break panic\nouter()\n" + ending, "--engine", "native", self.source)
            self.assertEqual((result.returncode, result.stdout), (0, ""), result.stderr)
            self.assertEqual(result.stderr.count("Paused before native call: entry::panic (depth 2)."), 1, result.stderr)
            self.assertNotIn("[E_RUNTIME]", result.stderr)
            if ending.startswith("panic"):
                self.assertIn("invalid paused command", result.stderr)
                self.assertIn(":continue", result.stderr)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_output_matches_mir_and_built_program_bytes(self):
        clang = os.environ.get("SALUS_CLANGXX") or "clang++"
        if not shutil.which(clang):
            self.skipTest("clang++ is not available")
        self.write(r'''module sample;
fn emit(n: i32, yes: bool) {
    io::println(n);
    io::println(yes);
    io::println("한\0글 😀\r\nline");
    io::println("");
}
fn main() { emit(-2147483648, true); emit(2147483647, false); }
''')
        binary = self.source.with_name("native")
        built = invoke("build", "-o", binary, self.source)
        self.assertEqual(built.returncode, 0, built)
        expected = ("-2147483648\ntrue\n한\0글 😀\r\nline\n\n"
                    "2147483647\nfalse\n한\0글 😀\r\nline\n\n").encode()
        for args, stdin, prefix in (
            ([BINARY, "run", "--engine", "mir", self.source], b"", b""),
            ([binary], b"", b""),
            (self.repl_command("--engine", "native", self.source), b":type main()\nmain()\n", b"unit\n"),
        ):
            run = subprocess.run(args, input=stdin, capture_output=True, timeout=12)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, prefix + expected, b""), args)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_flushes_output_before_pause_and_never_repeats_it_on_reload_or_unwind(self):
        import select

        old = r'''module live;
fn emit(n: i32, boom: bool) -> i32 {
    io::println("판1\0leaf");
    io::println(n);
    io::println(boom);
    if boom { assert(false); }
    n
}
fn run(boom: bool) -> i32 {
    io::println("caller-old");
    let first = emit(1, false);
    let last = emit(2, boom);
    io::println("tail-old");
    first + last
}
'''
        new = old.replace("판1", "판2").replace("caller-old", "caller-new").replace("tail-old", "tail-new")
        self.write(old)
        with self.live_native_repl(self.source) as (child, _, mode, log):
            def got_output(expected):
                actual = b""
                while len(actual) < len(expected):
                    self.assertTrue(select.select([child.stdout], [], [], 10)[0], (expected, actual))
                    data = os.read(child.stdout.fileno(), 8192)
                    self.assertTrue(data, (expected, actual))
                    actual += data
                self.assertEqual(actual, expected)

            def send(commands):
                child.stdin.write(commands.encode())
                child.stdin.flush()

            def paused(commands, already_printed):
                self.native_pause(child, commands, "live::emit", 2)
                got_output(already_printed)

            def output(version, value, boom):
                return f"판{version}\0leaf\n{value}\n{'true' if boom else 'false'}\n".encode()

            send(":type run(false)\n")
            got_output(b"i32\n")
            paused(":break emit\nrun(false)\n", b"caller-old\n")
            paused(":continue\n", output(1, 1, False))
            self.write(new)
            mode.write_text("unloadable")
            self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept\n")
            mode.unlink()
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.\n")
            self.assertFalse(select.select([child.stdout], [], [], 0)[0], "loading emitted program output")
            send(":continue\n")
            got_output(output(2, 2, False) + b"tail-old\n3\n")

            paused("run(false)\n", b"caller-new\n")
            self.native_repl_diagnostic(child, ":cancel\n", b"Native call cancelled.\n")
            send("emit(9,false)\n")
            got_output(output(2, 9, False) + b"9\n")

            paused("run(true)\n", b"caller-new\n")
            paused(":continue\n", output(2, 1, False))
            self.native_repl_diagnostic(child, ":continue\n", b"[E_RUNTIME]")
            got_output(output(2, 2, True))
            send(":type run(true)\n")
            got_output(b"i32\n")

            paused("run(false)\n", b"caller-new\n")
            remaining, diagnostics = child.communicate(timeout=10)
        self.assertEqual((child.returncode, remaining, diagnostics), (0, b"", b""))
        self.assertEqual(len(log.read_text().splitlines()), 3)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_output_failure_unwinds_without_waiting_at_a_breakpoint(self):
        clang = os.environ.get("SALUS_CLANGXX") or "clang++"
        if not shutil.which(clang):
            self.skipTest("clang++ is not available")
        self.write('module sample; fn leaf() {} fn run() { io::println("before"); leaf(); }')
        unavailable = self.source.with_suffix(".out")
        unavailable.touch()
        with unavailable.open("rb") as read_only:
            with subprocess.Popen(self.repl_command("--engine", "native", self.source), stdin=subprocess.PIPE,
                                  stdout=read_only, stderr=subprocess.PIPE) as child:
                try:
                    child.stdin.write(b":break leaf\nrun()\n")
                    child.stdin.flush()
                    # Leave the command pipe open so an accidental pause will not see EOF.
                    self.assertEqual(child.wait(timeout=10), 1)
                    _, diagnostics = child.communicate(timeout=5)
                finally:
                    if child.poll() is None:
                        child.kill()
        self.assertNotIn(b"Paused before native call", diagnostics)
        self.assertIn(b"console input/output failed", diagnostics)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_keeps_protected_values_and_out_of_scope_effects_unavailable(self):
        for source, status, message in (
            ('fn f() { io::println(Phi::new("PRIVATE-NATIVE-SENTINEL")); }', 1, "[E_PHI]"),
            ('fn f() { io::println(f"{Phi::new(\"PRIVATE-NATIVE-SENTINEL\")}"); }', 1, "[E_PHI]"),
            ('fn f() { let point = Point3::<Lps>::new(0[mm], 0[mm], 0[mm]); }', 2,
             "integer range values inside functions"),
            ('fn f() { text::field(Phi::new("PRIVATE-NATIVE-SENTINEL"), "|", 0); }', 1, "[E_PHI]"),
            ('fn f() { text::field_count("ok", Phi::new("PRIVATE-NATIVE-SENTINEL")); }', 1, "[E_PHI]"),
            ('fn f() { text::byte_len(Phi::new("PRIVATE-NATIVE-SENTINEL")); }', 1, "[E_PHI]"),
            ('fn f() { text::contains_only("ok", Phi::new("PRIVATE-NATIVE-SENTINEL")); }', 1, "[E_PHI]"),
            ('fn f() { trace::audit("line"); }', 2, "unsupported runtime operations"),
            ('fn f() { log::info(true); }', 2, "unsupported runtime operations"),
        ):
            with self.subTest(source=source):
                self.write("module sample; " + source)
                run = self.repl("f()\n", "--engine", "native", self.source)
                self.assertEqual((run.returncode, run.stdout), (status, ""), run.stderr)
                self.assertIn(message, run.stderr)
                self.assertNotIn("PRIVATE-NATIVE-SENTINEL", run.stderr)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_text_and_file_input_match_mir_and_built_program(self):
        clang = os.environ.get("SALUS_CLANGXX") or "clang++"
        if not shutil.which(clang):
            self.skipTest("clang++ is not available")
        self.write(r'''module sample;
fn decorate(label: str, count: i32, ok: bool) -> str {
    let line = io::read_line();
    if line == "" { f"EOF:{label}:{ok}" } else { f"{label}:{count}:{ok}:{line}" }
}
fn identity(value: str) -> str { value }
fn main() {
    io::println(decorate("한\0글", 7, true));
    io::println(decorate("tail", -8, false));
    io::println(decorate("", 0, false));
    io::println(identity("😀\0"));
}
''')
        binary = self.source.with_name("native")
        built = invoke("build", "-o", binary, self.source)
        self.assertEqual(built.returncode, 0, built)
        contents = "line\0😀\r\nlast".encode()
        fixture = self.source.with_name("입력 test.txt")
        fixture.write_bytes(contents)
        expected = ("한\0글:7:true:line\0😀\r\n\ntail:-8:false:last\nEOF::false\n😀\0\n").encode()
        for args, stdin, prefix in (
            ([BINARY, "run", "--engine", "mir", self.source], contents, b""),
            ([binary], contents, b""),
            (self.repl_command("--engine", "native", "--input", fixture, self.source),
             b':type decorate("check",1,true)\nidentity("hidden")\nidentity("also hidden");\nmain()\n',
             b"str\n<masked>\n"),
        ):
            run = subprocess.run(args, input=stdin, capture_output=True, timeout=12)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, prefix + expected, b""), args)
        unavailable = self.repl("main()\n", "--engine", "native", "--input", fixture.with_suffix(".missing"), self.source)
        self.assertEqual((unavailable.returncode, unavailable.stdout), (2, ""))
        self.assertIn("cannot open program input file", unavailable.stderr)
        empty = self.repl("main()\n", "--engine", "native", self.source)
        self.assertEqual((empty.returncode, empty.stdout, empty.stderr),
                         (0, "EOF:한\0글:true\nEOF:tail:false\nEOF::false\n😀\0\n", ""))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_text_field_patterns_run_the_published_example(self):
        example = ROOT / "examples/string_patterns.sal"
        binary = self.source.with_name("string-patterns")
        built = invoke("build", "-o", binary, example)
        self.assertEqual(built.returncode, 0, built)
        expected = b"accepted\nretry\nhold\nunknown\nempty\nskipped\n"
        for args, commands in (
            ([BINARY, "run", "--engine", "ast", example], b""),
            ([BINARY, "run", "--engine", "mir", example], b""),
            ([binary], b""),
            (self.repl_command("--engine", "native", example),
             b"main()\nreads_exact_codes()\nhandles_empty_codes_and_other_records()\n"),
        ):
            run = subprocess.run(args, input=commands, capture_output=True, timeout=12)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, expected, b""), args)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_text_helpers_match_linked_dynamic_input_across_engines(self):
        self.write('''module sample;
import details as helpers;
fn main() {
    helpers::report(io::read_line());
    helpers::report(io::read_line());
    helpers::report(io::read_line());
}
''')
        self.source.with_name("details.sal").write_text(r'''module details;
export fn report(value: str) {
    let segment = text::field(value, "💡", 1);
    let count = text::field_count(value, "💡");
    let size = text::byte_len(segment);
    let allowed = text::contains_only(segment, "한\0");
    let only_letters = text::contains_only(segment, "한");
    io::println(f"{count}:{size}:{allowed}:{only_letters}:{segment}");
    assert(text::field(value, "💡", -1) == "");
    assert(text::field(value, "💡", 99) == "");
    assert(text::field(value, "", 0) == value);
    assert(text::field(value, "", 1) == "");
    assert(text::field_count(value, "") == 1);
    assert(text::contains_only("", ""));
}
''', encoding="utf-8")
        binary = self.source.with_name("text-helpers")
        built = invoke("build", "-o", binary, self.source)
        self.assertEqual(built.returncode, 0, built)
        contents = "α💡한\0💡💡\r\n💡".encode()
        fixture = self.source.with_suffix(".input")
        fixture.write_bytes(contents)
        expected = "4:4:true:false:한\0\n2:0:true:true:\n1:0:true:true:\n".encode()
        for args, stdin in (
            ([BINARY, "run", "--engine", "ast", self.source], contents),
            ([BINARY, "run", "--engine", "mir", self.source], contents),
            ([binary], contents),
            (self.repl_command("--engine", "native", "--input", fixture, self.source), b"main()\n"),
        ):
            run = subprocess.run(args, input=stdin, capture_output=True, timeout=12)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, expected, b""), args)

        direct = self.repl(
            'text::field("left|right", "|", 1)\n'
            ':type text::field_count("left|right", "|")\n'
            'text::byte_len("한")\n'
            'text::contains_only("한", "한글")\n',
            "--engine", "native", self.source,
        )
        self.assertEqual((direct.returncode, direct.stdout, direct.stderr), (0, "<masked>\ni32\n3\ntrue\n", ""))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_cells_check_every_expression_before_effects_and_type_never_compiles(self):
        self.write("""module cells;
fn bump(value: i32) -> i32 { value + 10 }
fn effect() -> bool { io::println(io::read_line()); true }
""")
        fixture = self.source.with_suffix(".input")
        fixture.write_bytes("한\0글\nnext\n".encode())
        with self.live_native_repl(self.source, fixture) as (child, console, mode, log):
            console("bump(0)\n", "10")
            self.source.unlink()
            mode.write_text("cell-fail")
            console(':type { io::println("PRIVATE-CELL"); effect() }\n', "bool")
            console(":type 1 + 2\n", "f64")
            console(":type text::byte_len(io::read_line());\n", "i32")
            self.native_repl_diagnostic(child, '{ io::println("PRIVATE-CELL"); missing() }\n', b"[E_NAME]")
            self.native_repl_diagnostic(child, 'text::byte_len(Phi::new("PRIVATE-CELL"))\n', b"[E_PHI]")
            self.native_repl_diagnostic(child, 'Phi::new("PRIVATE-CELL")\n', b"[E_PHI]")
            self.native_repl_diagnostic(child, 'log::info("PRIVATE-CELL")\n', b"[E_TYPE]")
            self.native_repl_diagnostic(child, "1[mg] + 2[s]\n", b"[E_UNIT]")
            self.assertEqual(len(log.read_text().splitlines()), 1)

            error = self.native_repl_diagnostic(child, 'text::byte_len("PRIVATE-CELL")\n',
                                                b"cannot compile or load the native cell")
            self.assertNotIn(b"PRIVATE-", error)
            self.assertEqual(len(log.read_text().splitlines()), 2)
            mode.unlink()
            console("false && effect()\n", "false")
            console("true || effect()\n", "true")
            console("text::byte_len(io::read_line())\n", "8")
            console("text::byte_len(io::read_line())\n", "5")
            console("io::println(1 + 2)\n", "3")
            console("bump((2 + 3) * 2)\n", "20")
            console("1 / 8\n", "0.125")
            console('f"PRIVATE-CELL {bump(2)}"\n', "<masked>")
            console('f"PRIVATE-CELL {bump(2)}";\n{ let x: i32 = 2; bump(x) }\n', "12")
            self.native_repl_diagnostic(child, "x\n", b"[E_NAME]")
            failure = self.native_repl_diagnostic(child, "1 / 0\n", b"division by zero")
            self.assertIn(b"cell:1:3: [E_RUNTIME]", failure)
            console("1 + 2\n", "3")
            out, err = child.communicate(timeout=10)
        self.assertEqual((child.returncode, out, err), (0, b"", b""))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_prompt_bindings_match_ast_for_supported_values_and_scopes(self):
        self.write("module bindings; fn add(n: i32) -> i32 { n + 10 }")
        commands = r'''var number: i32 = 2;
let message = f"한\0{number}";
let enabled = true;
var ratio = 1.5;
number += 3;
number *= 2;
ratio /= 2;
number
message
enabled
ratio
:type { number += 7; number }
number
{ var number: i32 = 40; number += 2; number }
number
let number = 8;
message = "private replacement";
text::byte_len(message)
add(number)
'''
        ast = self.repl(commands, self.source)
        native = self.repl(commands, "--engine", "native", self.source)
        expected = ("number : i32\nmessage : str\nenabled : bool\nratio : f64\n"
                    "10\n<masked>\ntrue\n0.75\ni32\n10\n42\n10\n5\n20\n")
        self.assertEqual((native.returncode, native.stdout, native.stderr), (0, expected, ast.stderr))
        self.assertEqual((ast.returncode, ast.stdout), (0, expected))
        self.assertIn("[E_NAME]", native.stderr)
        self.assertIn("[E_TYPE]", native.stderr)
        self.assertNotIn("private replacement", native.stderr)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_prompt_binding_panics_keep_state_and_preserve_io(self):
        import select

        self.write("module bindings; fn loaded() -> i32 { 1 }")
        fixture = self.source.with_suffix(".input")
        fixture.write_bytes(b"first\nsecond\n")
        with self.live_native_repl(self.source, fixture) as (child, console, mode, log):
            console("var count: i32 = 2;\n", "count : i32")
            console('var text = "old";\n', "text : str")
            baseline = log.read_text().splitlines()
            mode.write_text("cell-fail")
            console(":type { count += 100; text = io::read_line(); count }\n", "i32")
            self.assertEqual(log.read_text().splitlines(), baseline)
            failure = self.native_repl_diagnostic(child, 'text = "compiler secret";\n',
                                                 b"cannot compile or load the native cell")
            self.assertNotIn(b"PRIVATE-DRIVER-CANARY", failure)
            mode.unlink()

            # The draft assigns both existing slots and would declare another. Its I/O stays observable.
            error = self.native_repl_diagnostic(
                child, "let unpublished = { count += 5; text = io::read_line(); "
                "io::println(text::byte_len(text)); assert(count < 0); text };\n", b"[E_RUNTIME]")
            self.assertIn(b"assertion failed", error)
            self.assertTrue(select.select([child.stdout], [], [], 10)[0])
            self.assertEqual(child.stdout.readline(), b"6\n")
            self.native_repl_diagnostic(child, "unpublished\n", b"[E_NAME]")
            console("count\n", "2")
            console('text == "old"\n', "true")
            console('text = io::read_line();\ntext == "second\\n"\n', "true")
            # A successful write and a new declaration in one cell publish together.
            console("let committed = { count += 4; text };\n", "committed : str")
            console("count\n", "6")
            console("committed == text\n", "true")
            out, err = child.communicate(timeout=10)
        self.assertEqual((child.returncode, out, err), (0, b"", b""))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_prompt_bindings_commit_after_resume_and_survive_generation_unload(self):
        original = r'''module bindings;
fn step(n: i32) -> i32 { n + 1 }
fn stamp(n: i32) -> str { f"generation-one:{n}\0" }
'''
        self.write(original)
        with self.live_native_repl(self.source) as (child, console, _, _):
            console("var count: i32 = 2;\n", "count : i32")
            console("var text = stamp(count);\n", "text : str")
            pending = 'let new_value = { count += 3; text = stamp(count); step(count) };\n'
            self.native_pause(child, ":break step\n" + pending, "bindings::step", 1)
            self.write(original.replace("n + 1", "n + ;"))
            self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            second = original.replace("n + 1", "n + 100").replace("generation-one", "generation-two")
            self.write(second)
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            self.native_repl_diagnostic(child, ":cancel\n", b"Native call cancelled.")
            self.native_repl_diagnostic(child, "new_value\n", b"[E_NAME]")
            console("count\n", "2")
            console('text == "generation-one:2\\0"\n', "true")
            console("step(count)\n", "102")

            self.native_pause(child, pending, "bindings::step", 1)
            self.write(second.replace("n + 100", "n + 1000").replace("generation-two", "generation-three"))
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            console(":continue\n", "new_value : i32")
            console("new_value\n", "1005")
            console("count\n", "5")
            console('text == "generation-two:5\\0"\n', "true")
            out, err = child.communicate(timeout=10)
        self.assertEqual((child.returncode, out, err), (0, b"", b""))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_quantities_run_the_published_temperature_example(self):
        example = ROOT / "examples/temperature.sal"
        binary = self.source.with_name("temperature")
        built = invoke("build", "-o", binary, example)
        self.assertEqual(built.returncode, 0, built)
        expected = b"25 Cel\n77 [degF]\n5 K\n0 Cel\n"
        for args, stdin in (
            ([BINARY, "run", "--engine", "ast", example], b""),
            ([BINARY, "run", "--engine", "mir", example], b""),
            ([binary], b""),
            (self.repl_command("--engine", "native", example),
             b"main()\nmoving_a_point_recovers_the_signed_interval()\n"),
        ):
            run = subprocess.run(args, input=stdin, capture_output=True, timeout=12)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, expected, b""), args)
        for engine in ("ast", "both"):
            cases = self.suite("--engines=" + engine, target=example)["cases"]
            self.assertEqual([(case["name"], case["status"]) for case in cases],
                             [("moving_a_point_recovers_the_signed_interval", "passed")])

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_quantities_match_ast_for_scaled_and_dimensionless_values(self):
        self.write("""module measurements;
fn grams(mass: f64[mg]) -> f64[g] { mass as f64[g] }
fn double_mass(mass: f64[mg]) -> f64[mg] { mass * 2 }
fn fraction(percentage: f64[%]) -> f64[1] { percentage as f64[1] }
fn either(scale: f64, value: f64[mg], enabled: bool) -> f64[mg] {
    if enabled { scale * value } else { value }
}
""")
        commands = '''var dose: f64[mg] = 500[mg];
dose += 250[mg];
dose
:type grams(double_mass(dose))
grams(double_mass(dose))
dose += 1[g];
dose = 2[s];
dose
let share = fraction(25[%]);
:type share
share
io::println(share)
let ratio = 2[mg] / 4[mg];
:type ratio
ratio
ratio as f64[%]
var plain = 0.25;
:type plain
plain = share;
plain
either(plain, dose, true)
f"{dose} / {ratio} / {ratio as f64[%]}" == "750 mg / 0.5 / 50 %"
20[Cel] + 20[Cel]
Cel::from_absolute(273.15[K])
'''
        ast = self.repl(commands, self.source)
        native = self.repl(commands, "--engine", "native", self.source)
        expected = ("dose : f64[mg]\n750 mg\nf64[g]\n1.5 g\n750 mg\nshare : f64[1]\n"
                    "f64[1]\n0.25\n0.25\nratio : f64[1]\nf64[1]\n0.5\n50 %\nplain : f64\n"
                    "f64\n0.25\n187.5 mg\ntrue\n0 Cel\n")
        self.assertEqual((ast.returncode, ast.stdout), (0, expected), ast.stderr)
        self.assertEqual(ast.stderr.count("[E_UNIT]"), 4, ast.stderr)
        self.assertEqual((native.returncode, native.stdout, native.stderr), (0, expected, ast.stderr))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_quantities_keep_typed_values_across_linked_hot_reload(self):
        entry = """module temperatures;
import facade as adjustments;
fn caller(point: f64[Cel], enabled: bool, size: i32, label: str, delta: f64[K]) -> f64[Cel] {
    let prior = point + 1[K];
    let moved = adjustments::heat(prior, enabled, size, label, delta);
    moved + (prior - point)
}
"""
        original = """module worker;
export fn shift(point: f64[Cel], enabled: bool, size: i32, label: str, delta: f64[K]) -> f64[Cel] {
    if enabled && text::byte_len(label) == size { point + delta + 1[K] } else { point }
}
"""
        self.write(entry)
        worker = self.source.with_name("worker.sal")
        worker.write_text(original)
        self.source.with_name("facade.sal").write_text("module facade; export import worker.{shift as heat};")
        with self.live_native_repl(self.source) as (child, console, _, log):
            console("var room = 20[Cel];\n", "room : f64[Cel]")
            console('let label = "한";\n', "label : str")
            call = "caller(room, true, 3, label, 5[K])"
            before = log.read_text()
            console(":type " + call + "\n", "f64[Cel]")
            self.assertEqual(log.read_text(), before)
            pending = "let snapshot = { room += 1[K]; " + call + " };\n"
            self.native_pause(child, ":break adjustments::heat\n" + pending, "worker::shift", 2)
            # A different quantity still occupies the same double ABI slot. It is an incompatible interface.
            worker.write_text(original.replace("-> f64[Cel]", "-> f64[[degF]]"))
            rejected = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            self.assertIn(b"module interface changed", rejected)
            worker.write_text(original.replace("delta: f64[K]", "delta: f64[1]"))
            rejected = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            self.assertIn(b"module interface changed", rejected)
            worker.write_text(original.replace("+ 1[K]", "+ 10[K]"))
            self.write(entry.replace("+ 1[K]", "+ 100[K]"))
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            console(":continue\n", "snapshot : f64[Cel]")
            console("snapshot\n", "38 Cel")
            console("room\n", "21 Cel")

            error = self.native_repl_diagnostic(
                child, "var discarded = { room += 5[K]; 2[K] / 0 };\n", b"division by zero")
            self.assertIn(b"[E_RUNTIME]", error)
            console("room\n", "21 Cel")
            self.native_repl_diagnostic(child, "discarded\n", b"[E_NAME]")
            self.native_pause(child, pending.replace("snapshot", "cancelled"), "worker::shift", 2)
            self.native_repl_diagnostic(child, ":cancel\n", b"Native call cancelled.")
            console("room\n", "21 Cel")
            console(":clear\n" + call + "\n", "236 Cel")
            out, err = child.communicate(timeout=10)
        self.assertEqual((child.returncode, out), (0, b""), err)
        self.assertIn(b"Native breakpoint cleared.", err)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_cell_calls_use_latest_revision_without_a_cell_frame(self):
        self.write("""module cells;
import facade as api;
import worker as implementation;
fn left(n: i32) -> i32 { n + 10 }
fn right(n: i32) -> i32 { n + 20 }
""")
        worker = self.source.with_name("worker.sal")
        original = """module worker;
export fn work(n: i32) -> i32 { n + 30 }
fn private_value() -> i32 { 1 }
"""
        worker.write_text(original)
        self.source.with_name("facade.sal").write_text("module facade; export import worker.{work as adjusted};")
        expression = "left(2) + api::adjusted(left(1)) + right(4)"
        with self.live_native_repl(self.source) as (child, console, mode, log):
            console(":type " + expression + "\n", "i32")
            self.native_repl_diagnostic(child, "left(2) + implementation::private_value()\n", b"[E_MODULE_PRIVATE]")
            self.assertEqual(len(log.read_text().splitlines()), 1)
            console(":break left\nleft(1 + 1)\n", "12")
            self.native_pause(child, "left(left(1))\n", "cells::left", 1)
            console(":continue\n", "21")
            paused = self.native_pause(child, ":break api::adjusted\n" + expression + "\n", "worker::work", 1)
            self.assertNotIn(b"<repl>", paused)
            worker.write_text(original.replace("n + 30", "n + 300"))
            self.write(self.source.read_text().replace("n + 10", "n + 100").replace("n + 20", "n + 200"))
            mode.write_text("fail")
            self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            mode.unlink()
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            # First left value and the pending work argument came from the old module. Right runs in the new one.
            console(":continue\n", "527")
            self.native_pause(child, expression + "\n", "worker::work", 1)
            self.native_repl_diagnostic(child, ":cancel\n", b"Native call cancelled.")
            console(":clear\n" + expression + "\n", "707")
            out, err = child.communicate(timeout=10)
        self.assertEqual((child.returncode, out), (0, b""), err)
        self.assertIn(b"Native breakpoint cleared.", err)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_cell_predicates_keep_old_and_new_transitive_effect_requirements(self):
        original = """module cells;
fn noisy() -> bool { io::println(io::read_line()); true }
fn wrapping() -> bool { noisy() }
fn predicate() -> bool { leaf() }
fn leaf() -> bool { true }
fn unrelated() -> bool { false }
"""
        self.write(original)
        fixture = self.source.with_suffix(".input")
        fixture.write_bytes(b"first\nsecond\n")
        checks = "assert(wrapping())\n:type assert(wrapping())\n"
        ast = self.repl(checks, "--input", fixture, self.source)
        self.assertEqual((ast.returncode, ast.stdout), (0, ""), ast.stderr)
        self.assertEqual(ast.stderr.count("[E_TYPE]"), 2, ast.stderr)
        with self.live_native_repl(self.source, fixture) as (child, console, _, log):
            console("predicate()\n", "true")
            for command in checks.splitlines(keepends=True):
                self.native_repl_diagnostic(child, command, b"[E_TYPE]")
            self.assertEqual(len(log.read_text().splitlines()), 1)

            self.native_pause(child, ":break predicate\nassert(predicate())\n", "cells::predicate", 1)
            self.write(original.replace("{ leaf() }", "{ wrapping() }"))
            failed = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            self.assertIn(b"reload would change effects required by the active native cell", failed)
            console(":continue\ntext::byte_len(io::read_line())\n", "6")

            self.native_pause(child, ":break leaf\nassert(predicate())\n", "cells::leaf", 2)
            # Old predicate still calls leaf even though the candidate predicate no longer does.
            self.write(original.replace("{ leaf() }", "{ true }").replace(
                "fn leaf() -> bool { true }", "fn leaf() -> bool { noisy() }"))
            failed = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            self.assertIn(b"reload would change effects required by the active native cell", failed)

            # An unrelated function may gain effects without changing the active predicate.
            self.write(original.replace("fn unrelated() -> bool { false }", "fn unrelated() -> bool { noisy() }"))
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            console(":continue\ntext::byte_len(io::read_line())\n", "7")
            out, err = child.communicate(timeout=10)
        self.assertEqual((child.returncode, out, err), (0, b"", b""))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_text_survives_producer_unload_and_input_survives_unwind(self):
        import select

        original = r'''module live;
fn harvest(prefix: str, literal: bool) -> str {
    if literal {
        "A-literal\0"
    } else {
        let value = f"A[{prefix}|{io::read_line()}]";
        if prefix == "한\0글" {
            text::field(f"discard⟪{value}⟪trailer", "⟪", 1)
        } else {
            value
        }
    }
}
fn run() {
    let literal = harvest("label", true);
    let heap = harvest("한\0글", false);
    let tail = harvest(heap, false);
    io::println(f"A caller:{literal}|{heap}|{tail}");
}
fn echo() { io::println(io::read_line()); }
fn failed(value: str) { let message = f"owned {value}"; assert(false); }
'''
        self.write(original)
        fixture = self.source.with_name("program input")
        fixture.write_bytes("first\0😀\r\nsecond\nconsumed\nretained\n".encode() + b"\xff\nlast")
        with self.live_native_repl(self.source, fixture) as (child, _, mode, log):
            def pause(commands):
                self.native_pause(child, commands, "live::harvest", 2)

            def send(commands):
                child.stdin.write(commands.encode())
                child.stdin.flush()

            def output(expected):
                expected = expected.encode()
                got = b""
                while len(got) < len(expected):
                    self.assertTrue(select.select([child.stdout], [], [], 10)[0], (expected, got))
                    chunk = os.read(child.stdout.fileno(), 8192)
                    self.assertTrue(chunk, (expected, got))
                    got += chunk
                self.assertEqual(got, expected)

            def version(label):
                return original.replace("A-literal", label + "-literal").replace("A[", label + "[").replace("A caller", label + " caller")

            pause(":break harvest\nrun()\n")
            self.write(version("B"))
            pause(":reload\n:continue\n")
            pause(":continue\n")
            # The A caller holds B's literal and owned substring after B unloads. Pass the substring to C.
            self.write(version("C"))
            mode.write_text("unloadable")
            self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept\n")
            mode.unlink()
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.\n")
            send(":continue\n")
            heap = "B[한\0글|first\0😀\r\n]"
            output(f"A caller:B-literal\0|{heap}|C[{heap}|second\n]\n")

            pause("run()\n")
            pause(":continue\n")
            pause(":continue\n")  # The first read during this call consumed "consumed".
            self.native_repl_diagnostic(child, ":cancel\n", b"Native call cancelled.\n")
            send("echo()\n")
            output("retained\n\n")
            self.native_repl_diagnostic(child, "echo()\n", b"cannot read a UTF-8 input line")
            self.native_repl_diagnostic(child, 'failed("literal argument")\n', b"assertion failed")
            send("echo()\necho()\n")
            output("last\n\n")

            pause("run()\n")
            pause(":continue\n")  # EOF during the pause unwinds the caller holding a literal.
            end, err = child.communicate(timeout=10)
        self.assertEqual((child.returncode, end, err), (0, b"", b""))
        self.assertEqual(len(log.read_text().splitlines()), 4)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_repl_native_rejects_unsupported_module_interfaces_and_options(self):
        for source, message in (
            ("module sample; fn bad(x: Point3<Lps>) -> Point3<Lps> { x }",
             "requires i32, f64, bool or str parameters"),
            ("module sample; struct Data { value: i32; } fn f() -> i32 { 1 }", "does not support nominal types"),
            ("module sample; async fn f() -> i32 { 1 }", "only synchronous scalar modules"),
        ):
            self.write(source)
            rejected = self.repl(":help\n", "--engine", "native", self.source)
            self.assertEqual((rejected.returncode, rejected.stdout), (2, ""))
            self.assertIn(message, rejected.stderr)
        for args in ((), ("--input", self.source)):
            rejected = self.repl("", "--engine", "native", *args)
            self.assertEqual((rejected.returncode, rejected.stdout, rejected.stderr),
                             (2, "", "usage: salus repl --engine native [--sanitize-native] [--input FILE] MODULE.sal|FILE.salproj\n"))
        for args in (("--engine",), ("--engine", "unknown"), ("--engine", "native", "--engine", "native"),
                     ("--sanitize-native", self.source),
                     ("--sanitize-native", "--engine", "native", "--sanitize-native", self.source)):
            rejected = self.repl("", *args)
            self.assertEqual((rejected.returncode, rejected.stdout, rejected.stderr),
                             (2, "", "usage: salus repl --engine native [--sanitize-native] [--input FILE] MODULE.sal|FILE.salproj\n"))

    def test_repl_loads_functions_and_preserves_checked_bindings(self):
        result = self.repl("let mass = total(250[mg], 750[mg]);\n:type mass\nmass\n:own mass\n"
                           "mass + 2[s]\nmass\n:{\n{ let n = 2;\n n * 3 }\n:}\n:quit\n",
                           ROOT / "examples/prototype.sal")
        self.assertEqual(result.returncode, 0, result)
        self.assertEqual(result.stdout.splitlines(),
                         ["mass : f64[g]", "f64[g]", "1 g", "mass : f64[g] (copy)", "1 g", "6"])
        self.assertIn("E_UNIT", result.stderr)
        self.assertNotIn("salus>", result.stderr)

    def test_repl_side_effects_input_and_traces_are_per_session(self):
        data = self.source.with_suffix(".txt")
        data.write_text("first\nsecond\n", encoding="utf-8")
        self.write("""module helpers;
fn side(c: AtomicI32) -> i32 { c.store(c.load() + 1); c.load() }
async fn child() { log::info("PRIVATE-SENTINEL"); trace::audit("PRIVATE-SENTINEL"); }
fn impure() -> bool { io::println("PRIVATE-SENTINEL"); true }
""")
        cells = (":type io::read_line()\nlet line = io::read_line()\nline\n"
                 'text::field(line, "\\n", 0) == "first"\n'
                 'text::field(io::read_line(), "\\n", 0) == "second"\n'
                 "let c = AtomicI32::new(0)\n:type side(c)\nside(c)\nc.load()\n"
                 ":trace on\ntime::sleep_until(7).await\ntime::now()\n:trace off\n"
                 "task::scope(async |s| { s.spawn(child()); }).await\n"
                 'Phi::new("PRIVATE-SENTINEL")\nio::println("PRIVATE-SENTINEL")\n'
                 'assert(impure())\nc.load()\n')
        result = self.repl(cells, "--input", data, self.source)
        self.assertEqual(result.returncode, 0, result)
        self.assertEqual(result.stdout.splitlines(), ["str", "line : str", "<masked>", "true", "true",
                         "c : AtomicI32", "i32", "1", "1", "7", "<masked>", "<masked>", "<masked>", "1"])
        self.assertIn("clock tick=7", result.stderr)
        self.assertIn("E_TYPE", result.stderr)
        self.assertIn("<masked>", result.stderr)
        self.assertNotIn("PRIVATE-SENTINEL", result.stdout + result.stderr)

    def test_repl_moves_queries_panics_and_destructors(self):
        self.write("""module resources;
struct G { id: i32; ~G() { io::println(self.id); } }
struct Pair { a: G; b: G; }
fn take(g: G) {}
fn main() { assert(false); }
""")
        result = self.repl("let p = Pair { a: G { id: 11 }, b: G { id: 22 } }\n"
                           ":type take(p.a)\n:own p\ntake(p.a)\n:own p\ntake(p.a)\n"
                           "let b = p.b\nlet moved = b\n:own b\nassert(false)\n:own moved\n"
                           "let fresh = G { id: 33 }\n:quit\n", self.source)
        self.assertEqual(result.returncode, 0, result)
        self.assertEqual(result.stdout.splitlines(), ["p : Pair", "void", "p : Pair (owned)", "11",
                         "p : Pair (partially moved)", "b : G", "moved : G", "b : G (moved)", "22", "fresh : G", "33"])
        for code in ("E_MOVE", "E_RUNTIME", "E_NAME"):
            self.assertIn(code, result.stderr)

    def test_repl_load_is_transactional_and_reset_keeps_the_loaded_module(self):
        lib = self.source.with_name("작업 $lib name.sal")
        lib.write_text("module example; fn twice(n: f64) -> f64 { n + n }", encoding="utf-8")
        self.write("module bad; fn broken() { missing; }")
        result = self.repl("let old = 4\n:load " + str(self.source) + "\nold\n:load " + str(lib) +
                           "\nold\nlet answer = twice(3)\nanswer\n:reset\nanswer\ntwice(5)\n"
                           ":{\nio::println(987654321)\n")
        self.assertEqual(result.returncode, 0, result)
        self.assertIn("E_NAME", result.stderr)
        for line in ("4", "6", "10"):
            self.assertIn(line, result.stdout.splitlines())
        self.assertNotIn("987654321", result.stdout + result.stderr)
        self.assertEqual(self.repl("", self.source).returncode, 1)
        self.assertEqual(self.repl("", "--input", lib.parent / "missing").returncode, 2)
        for args in (("--input",), ("--bogus",), (lib, lib), ("--input", lib, "--input", lib)):
            self.assertEqual(self.repl("", *args).returncode, 2)

    def test_repl_channel_and_input_cursor_survive_cells(self):
        self.write("module lib; fn bytes(s: str) -> i32 { text::byte_len(s) }")
        data = self.source.with_suffix(".txt")
        data.write_bytes(b"a\nbb\nccc\n")
        result = self.repl("let q = channel::bounded(1)\nq.send(19).await\nq.recv().await\n"
                           "bytes(io::read_line())\n:reset\nbytes(io::read_line())\n"
                           f":load {self.source}\nbytes(io::read_line())\n", self.source, "--input", data)
        self.assertEqual((result.returncode, result.stderr), (0, ""), result)
        self.assertEqual(result.stdout.splitlines(), ["q : Channel<i32>", "19", "2", "3", "4"])

    # 비동기 패닉과 Bomb 소멸자 실패가 각각 E_RUNTIME으로 보고된다. keep의 정리는 그래도 실행된다.
    def test_repl_async_panic_and_close_failure_run_cleanup(self):
        self.write("""module cleanup;
struct G { id: i32; ~G() { io::println(self.id); } }
struct Bomb { ~Bomb() { assert(false); } }
async fn explode() { assert(false); }
""")
        result = self.repl("let keep = G { id: 71 }\n"
                           "task::scope(async |s| { s.spawn(explode()); }).await\n"
                           ":own keep\n{ return; }\nlet last = Bomb {}\n:quit\n", self.source)
        self.assertEqual(result.returncode, 1, result)
        self.assertEqual(result.stdout.splitlines(), ["keep : G", "71", "last : Bomb"])
        self.assertEqual(result.stderr.count("E_RUNTIME"), 2)
        self.assertIn("E_NAME", result.stderr)
        self.assertIn("E_TYPE", result.stderr)

    def test_repl_multiline_cells_do_not_dispatch_commands_or_echo_literals(self):
        result = self.repl(":{\r\n:quit\r\n:}\r\n"
                           ':{\n{ let text = "PRIVATE-SENTINEL"; text }\n:}\n'
                           ':type "\nPRIVATE-SENTINEL\n:own PRIVATE-SENTINEL\n42\n')
        self.assertEqual(result.returncode, 0, result)
        self.assertEqual(result.stdout.splitlines(), ["<masked>", "42"])
        self.assertIn("E_SYNTAX", result.stderr)
        self.assertNotIn("PRIVATE-SENTINEL", result.stderr)

    def valid(self, source, expected):
        self.write(source)
        checked = invoke("check", self.source)
        self.assertEqual((checked.returncode, checked.stdout, checked.stderr), (0, "", ""))
        ran = invoke("run", self.source)
        self.assertEqual((ran.returncode, ran.stderr, ran.stdout), (0, "", expected))

    def reject(self, source, code, line=None):
        self.write(source)
        for action in ("check", "run"):
            result = invoke(action, self.source)
            self.assertEqual((result.returncode, result.stdout), (1, ""), result)
            at_line = str(line) if line is not None else "[1-9][0-9]*"
            self.assertRegex(result.stderr, re.escape(str(self.source)) + ":" + at_line
                             + r":[1-9][0-9]*: \[" + code + r"\] .+")
            self.assertNotIn("PRIVATE-SENTINEL", result.stderr)
        return result.stderr

    def runtime_error(self, source, before, line, column, reason):
        self.write(source)
        checked = invoke("check", self.source)
        self.assertEqual((checked.returncode, checked.stdout, checked.stderr), (0, "", ""))
        run = invoke("run", self.source)
        self.assertEqual((run.returncode, run.stdout, run.stderr),
                         (1, before, f"{self.source}:{line}:{column}: [E_RUNTIME] {reason}\n"))

    def effects(self, source, events, panic=None):
        self.write(source)
        checked = invoke("check", self.source)
        self.assertEqual((checked.returncode, checked.stdout, checked.stderr), (0, "", ""))
        stdout = "".join(e.removeprefix("stdout:") + "\n" for e in events if e.startswith("stdout:"))
        audit = "".join(e + "\n" for e in events if e.startswith("audit:"))
        ordered = "".join(e.removeprefix("stdout:") + "\n" for e in events)
        diagnostic = ""
        if panic:
            site, message = panic
            self.assertEqual(source.count(site), 1)
            prefix = source[:source.index(site)]
            line = prefix.count("\n") + 1
            column = len(prefix.rsplit("\n", 1)[-1]) + 1
            diagnostic = f"{self.source}:{line}:{column}: [E_RUNTIME] {message}\n"
        run = invoke("run", self.source)
        self.assertEqual((run.returncode, run.stdout, run.stderr), (int(bool(panic)), stdout, audit + diagnostic))
        merged = subprocess.run([str(BINARY), "run", str(self.source)], text=True, timeout=12,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.assertEqual((merged.returncode, merged.stdout), (run.returncode, ordered + diagnostic))

    def test_temperature_points_reject_invalid_arithmetic_and_casts_before_output(self):
        for expression in ("p + p", "p * 1", "1 * p", "1 / p", "p / p", "d - p", "-p",
                           "p + 1[[degR]]", "p - 1[[degF]]", "p == d", "p == 32[[degF]]",
                           "1[Cel/1]", "1[1.Cel]", "1[Cel/Cel]", "1[/[degF]]", "1[[degF]/h]",
                           "Cel::from_absolute(p)", "DegF::from_absolute(3.0)", "Cel::from_absolute(1[mg])"):
            with self.subTest(expression=expression):
                self.reject(program('let p = 3[Cel]; let d = 2[K]; io::println("early");\n' + expression + ";"), "E_UNIT", 4)
        for point, constructor in (("Cel", "Cel"), ("[degF]", "DegF")):
            msg = self.reject(program(f"let d = 7[Cel] - 2[Cel]; d as f64[{point}];"), "E_UNIT", 3)
            self.assertIn(constructor + "::from_absolute", msg)
        self.reject(program('Cel::from_absolute(Phi::new("PRIVATE-SENTINEL"));'), "E_PHI")
        for bad in ("[ degF]", "[degF ]", "[deg F]"):
            with self.subTest(bad=bad):
                self.reject(program(f"io::println(3[{bad}]);"), "E_SYNTAX")

    def test_text_operations_keep_protected_types_and_input_out_of_predicates(self):
        for action, code in (
            ('text::field(Phi::new("PRIVATE-SENTINEL"), "|", 0);', "E_PHI"),
            ('text::field("a", Phi::new("PRIVATE-SENTINEL"), 0);', "E_PHI"),
            ('text::field_count(Phi::new("PRIVATE-SENTINEL"), "|");', "E_PHI"),
            ('text::byte_len(Phi::new("PRIVATE-SENTINEL"));', "E_PHI"),
            ('text::contains_only("x", Phi::new("PRIVATE-SENTINEL"));', "E_PHI"),
            ('text::field("a", "|", 1.5);', "E_TYPE"),
            ('text::field("a", "|");', "E_TYPE"),
            ('text::field_count("a", true);', "E_TYPE"),
            ('io::read_line("extra");', "E_TYPE"),
            ('assert(io::read_line() == "");', "E_TYPE"),
        ):
            with self.subTest(action=action):
                self.reject(program(action), code)
        for clause in ("pre(via())", "post(via())"):
            self.reject('module predicate; fn f() ' + clause + ' {} '
                        'fn via() -> bool { reads() } fn reads() -> bool { io::read_line() == "" } fn main() {}',
                        "E_TYPE")
        self.valid('module pure; fn middle(x: str) -> str post(r: text::byte_len(r) == 1) '
                   '{ text::field(x, "|", 1) } fn main(){ io::println(middle("a|b")); }', "b\n")

    def test_atomic_handles_share_identity_and_independent_cells_keep_their_values(self):
        self.valid('''module aliases;
struct Owner { cell: AtomicI32; }
struct Atomic_i32 { n: i32; }
fn atomicI32(n: i32) -> i32 { n }
fn set(cell: AtomicI32, n: i32) { cell.store(n); }
fn alias(cell: AtomicI32) -> AtomicI32 { cell.clone() }
fn main() {
    let initial = Atomic_i32 { n: atomicI32(-4) };
    let a = AtomicI32::new(initial.n);
    let cells = [alias(a), AtomicI32::new(3)];
    let owner = Owner { cell: cells[0] };
    io::println(owner.cell.load());
    set(owner.cell, -2147483648);
    io::println(a.load()); io::println(cells[1].load());
    cells[1].store(2147483647); io::println(cells[1].load()); io::println(cells[0].load());
}''', "-4\n-2147483648\n3\n2147483647\n-2147483648\n")

    def test_atomic_receiver_and_argument_are_evaluated_once_in_order(self):
        self.effects('''module once;
fn receiver(c: AtomicI32) -> AtomicI32 { trace::audit("cell"); c }
fn argument() -> i32 { trace::audit("value"); 12 }
struct OnExit { cell: AtomicI32; ~OnExit() { self.cell.store(17); } }
fn main() {
    let c = AtomicI32::new(1);
    receiver(c).store(argument());
    { let g = OnExit { cell: c }; io::println(c.load()); }
    io::println(c.load());
}''', ["audit:cell", "audit:value", "stdout:12", "stdout:17"])

    def test_safe_atomics_reject_bad_payloads_orderings_and_observation_in_contracts(self):
        for body, code in (("c.store(true);", "E_TYPE"), ("c.store();", "E_TYPE"),
                           ("c.store(1, 0);", "E_TYPE"), ("c.load(0);", "E_TYPE"),
                           ("c.store_relaxed(1);", "E_NAME"), ("AtomicI32::new(1.5);", "E_TYPE"),
                           ("AtomicI32::new(2147483648);", "E_TYPE"),
                           ('c.store(Phi::new("PRIVATE-SENTINEL"));', "E_PHI"),
                           ('AtomicI32::new(Phi::new("PRIVATE-SENTINEL"));', "E_PHI"),
                           ("io::println(c);", "E_TYPE"), ('log::info(f"{c}");', "E_TYPE"),
                           ("let n = c as i32;", "E_TYPE"), ("let yes = c == c;", "E_TYPE"),
                           ("assert(c.load() == 0);", "E_TYPE"), ("assert({ c.store(2); true });", "E_TYPE")):
            with self.subTest(body=body):
                self.reject("module atomic; fn main() { let c = AtomicI32::new(0); " + body + " }", code)
        for helper in ("fn active(c: AtomicI32) -> bool { c.load() == 1 }",
                       "fn active(c: AtomicI32) -> bool { c.store(1); true }",
                       "fn active(c: AtomicI32) -> bool { let other = AtomicI32::new(3); true }",
                       "struct G { c: AtomicI32; ~G() { self.c.store(2); } } "
                       "fn active(c: AtomicI32) -> bool { let g = G { c }; true }"):
            with self.subTest(helper=helper):
                self.reject("module ax; " + helper + " fn test(c: AtomicI32) pre(active(c)) {} fn main() {}", "E_TYPE")

    def test_cpu_jobs_check_captures_effects_and_job_priorities(self):
        prefix = "module jobs; fn id(x: i32) -> i32 { x } "
        for decl, operation, code, why in (
            ("", "s.spawn_parallel(id(1), 2);", "E_TYPE", "CPU job priority"),
            ("", "s.spawn_parallel(id(1), task::Priority::Urgent);", "E_NAME", "unknown job priority"),
            ("", "s.spawn_parallel(id(1), task::Priority::Low, task::Priority::High);", "E_TYPE", "one optional"),
            ("async fn worker() {}", "s.spawn(worker(), task::Priority::High);", "E_TYPE", ".spawn"),
            ("async fn read() -> i32 { 3 }", "s.spawn_parallel(read());", "E_TYPE", "synchronous"),
            ("fn read() -> bool { true }", "s.spawn_parallel(read());", "E_TYPE", "returning i32"),
            ("", "s.join_next();", "E_TYPE", "join_next().await"),
            ("fn read(x: [[AtomicI32; 1]; 1]) -> i32 { 0 }",
             "s.spawn_parallel(read([[AtomicI32::new(2)]]));", "E_TYPE", "shared"),
            ("fn read(x: [Channel<i32>; 1]) -> i32 { 0 }",
             "s.spawn_parallel(read([channel::bounded(1)]));", "E_TYPE", "shared"),
            ("fn read(x: [&str; 1]) -> i32 { 1 }", 's.spawn_parallel(read(["x"]));', "E_TYPE", "value parameter"),
            ("struct G {} fn read(g: G) -> i32 { 0 }", "s.spawn_parallel(read(G {}));", "E_MOVE", "move-only"),
            ("fn read() -> i32 { helper() } fn helper() -> i32 { io::println(1); 1 }",
             "s.spawn_parallel(read());", "E_TYPE", "write output"),
            ("fn read() -> i32 { text::byte_len(io::read_line()) }",
             "s.spawn_parallel(read());", "E_TYPE", "read input"),
            ("fn read() -> i32 { clock() } fn clock() -> i32 { time::now() }",
             "s.spawn_parallel(read());", "E_TYPE", "read the clock"),
            ('struct G { ~G() { trace::audit("drop"); } } fn read() -> i32 { let g = G {}; 0 }',
             "s.spawn_parallel(read());", "E_TYPE", "write output"),
        ):
            with self.subTest(operation=operation, decl=decl):
                program = prefix + decl + " async fn main() { task::scope(async |s| { " + operation + " }).await; }"
                self.assertIn(why, self.reject(program, code))

    def test_fixed_atomic_schedules_choose_runnable_tasks_instead_of_inspecting_function_names(self):
        source = (ROOT / "examples/atomic.sal").read_text(encoding="utf-8")
        first, second = "s.spawn(write(cell));", "s.spawn(read(cell, result));"
        self.assertEqual((source.count(first), source.count(second)), (1, 1))
        self.write(source.replace(first, "SWAP").replace(second, first).replace("SWAP", second))
        for schedule, value in (("store-first", 0), ("load-first", 1)):
            run = invoke("run", "--trace-result", "--schedule", schedule, self.source)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "", f"result i32:{value}\n"))

    def test_i32_entry_return_is_separate_from_exit_status_and_effects(self):
        for ret in ("-2147483648", "1", "2147483647"):
            self.write("module result; fn main() -> i32 { io::println(\"body\"); return " + ret + "; }")
            plain = invoke("run", self.source)
            self.assertEqual((plain.returncode, plain.stdout, plain.stderr), (0, "body\n", ""))
            traced = invoke("run", "--trace-result", self.source)
            self.assertEqual((traced.returncode, traced.stdout, traced.stderr), (0, "body\n", f"result i32:{ret}\n"))
        self.write("module unit; fn main() {}")
        self.assertEqual(invoke("run", "--trace-result", self.source).stderr, "result unit\n")
        self.write("module result; async fn main() -> i32 { io::println(\"before\"); assert(false); 5 }")
        failed = invoke("run", "--trace-result", self.source)
        self.assertEqual((failed.returncode, failed.stdout), (1, "before\n"))
        self.assertIn("[E_RUNTIME]", failed.stderr)
        self.assertNotIn("result i32:", failed.stderr)
        self.reject("module result; fn main() -> bool { true }", "E_TYPE")

    def test_ordered_atomic_operations_before_and_after_a_channel_wait(self):
        self.valid('''module across;
async fn writer(a: AtomicI32, b: AtomicI32, sent: Channel<i32>, ack: Channel<i32>) {
    a.store(3); sent.send(0).await; ack.recv().await; b.store(7);
}
async fn reader(a: AtomicI32, b: AtomicI32, sent: Channel<i32>, ack: Channel<i32>) {
    sent.recv().await; io::println(a.load()); io::println(b.load()); ack.send(0).await;
}
async fn main() {
    let a = AtomicI32::new(0); let b = AtomicI32::new(0);
    let sent = channel::bounded(1); let ack = channel::bounded(1);
    task::scope(async |s| { s.spawn(writer(a, b, sent, ack)); s.spawn(reader(a, b, sent, ack)); }).await;
    io::println(b.load());
}''', "3\n0\n7\n")

    def test_virtual_clock_starts_at_zero_and_never_moves_backwards(self):
        self.valid('''module clock;
fn stamp() -> i32 { time::now() }
async fn main() {
    io::println(stamp());
    time::sleep_until(2147483647).await;
    time::sleep_until(2).await;
    let expired = task::timeout_at(2147483647, async |s| { io::println("late"); }).await;
    io::println(expired);
    io::println(stamp());
}''', "0\nfalse\n2147483647\n")

    def test_completed_scope_disarms_its_deadline_and_expired_scope_skips_the_body(self):
        self.write('''module disarm;
fn once(x: i32) -> i32 { trace::audit("deadline"); x }
async fn main() {
    let s: i32 = 7;
    let ok = task::timeout_at(once(s), async |s| { time::sleep_until(2).await; }).await;
    io::println(ok);
    let expired = task::timeout_at(once(1), async |s| { io::println("late"); }).await;
    io::println(expired);
    time::sleep_until(9).await;
}''')
        run = invoke("run", "--schedule", "deadline-first", "--trace-tasks", self.source)
        self.assertEqual((run.returncode, run.stdout), (0, "true\nfalse\n"), run.stderr)
        lines = run.stderr.splitlines()
        self.assertEqual(lines.count("audit:deadline"), 2)
        self.assertEqual([s for s in lines if s.startswith("clock ")], ["clock tick=2", "clock tick=9"])

    def test_outer_timeout_waits_for_nested_descendants_and_spares_peer(self):
        self.write(GUARDS + '''
async fn leaf() { let g = make("leaf"); time::sleep_until(7).await; io::println("late leaf"); }
async fn tree() {
    let g = make("tree");
    let inner = task::timeout_at(5, async |s| {
        task::scope(async |branch| { branch.spawn(leaf()); time::sleep_until(8).await; }).await;
    }).await;
    io::println(inner);
}
async fn peer() { time::sleep_until(4).await; io::println("peer"); }
async fn main() {
    task::scope(async |all| {
        all.spawn(peer());
        let done = task::timeout_at(3, async |s| { s.spawn(tree()); }).await;
        io::println(done);
        time::sleep_until(7).await;
    }).await;
}''')
        for order in ("receiver-first", "sender-first", "deadline-first"):
            run = subprocess.run([str(BINARY), "run", "--schedule", order, "--trace-tasks", str(self.source)],
                                 text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=5)
            self.assertEqual(run.returncode, 0, run.stdout)
            lines = run.stdout.splitlines()
            effects = [s for s in lines if not s.startswith(("clock ", "task="))]
            self.assertCountEqual(effects[:2], ["audit:tree", "audit:leaf"])
            self.assertEqual(effects[2:], ["false", "peer"])
            self.assertEqual([s for s in lines if s.startswith("clock ")],
                             ["clock tick=3", "clock tick=4", "clock tick=7"])

    def test_inner_timeout_spares_a_task_spawned_into_the_outer_scope(self):
        self.effects(GUARDS + '''
async fn outer_work() { time::sleep_until(4).await; io::println("peer"); }
async fn inner_work() { let g = make("inner"); time::sleep_until(6).await; io::println("late"); }
async fn main() {
    let outer_done = task::timeout_at(9, async |outer| {
        let inner_done = task::timeout_at(3, async |inner| {
            outer.spawn(outer_work());
            inner.spawn(inner_work());
            time::sleep_until(8).await;
        }).await;
        io::println(inner_done);
    }).await;
    io::println(outer_done);
    io::println(time::now());
}''', ["audit:inner", "stdout:false", "stdout:peer", "stdout:true", "stdout:4"])

    # 깨어남과 마감이 같은 틱이면 마감이 이긴다. 바깥도 끝나므로 inner_ok 출력은 건너뛰고 false만 남는다.
    def test_deadline_at_the_wake_tick_wins_even_in_nested_scopes(self):
        self.effects(GUARDS + '''
async fn main() {
    let ok = task::timeout_at(3, async |outer| {
        let inner_ok = task::timeout_at(3, async |inner| {
            let guard = make("inline");
            time::sleep_until(3).await;
            io::println("late");
        }).await;
        io::println(inner_ok);
    }).await;
    io::println(ok);
}''', ["audit:inline", "stdout:false"])

    def test_cancelled_channel_waiters_cannot_consume_or_send_later(self):
        self.valid('''module channels;
async fn put(ch: Channel<i32>) { ch.send(77).await; io::println("late"); }
async fn main() {
    let ch = channel::bounded(1);
    let received = task::timeout_at(2, async |s| { ch.recv().await; }).await;
    ch.send(10).await;
    let sent = task::timeout_at(4, async |s| { s.spawn(put(ch)); }).await;
    io::println(received); io::println(sent);
    io::println(ch.recv().await);
    ch.send(23).await; io::println(ch.recv().await);
}''', "false\nfalse\n10\n23\n")

    def test_child_wakes_parent_before_the_deadline_and_a_later_receive_can_expire(self):
        self.valid('''module reply;
async fn reply(ch: Channel<i32>) { time::sleep_until(2).await; ch.send(17).await; }
async fn main() {
    let ch = channel::bounded(1);
    let first = task::timeout_at(3, async |s| { s.spawn(reply(ch)); io::println(ch.recv().await); }).await;
    let second = task::timeout_at(4, async |s| { ch.recv().await; }).await;
    io::println(first); io::println(second); io::println(time::now());
}''', "17\ntrue\nfalse\n4\n")

    def test_independent_scopes_expire_at_the_same_tick(self):
        self.valid('''module peers;
async fn wait(name: str) {
    let ok = task::timeout_at(3, async |s| { time::sleep_until(3).await; io::println("late"); }).await;
    io::println(name); io::println(ok);
}
async fn main() { task::scope(async |s| { s.spawn(wait("a")); s.spawn(wait("b")); }).await; }
''', "a\nfalse\nb\nfalse\n")

    def test_timeout_drops_moved_arguments_and_skipped_captures_once(self):
        template = GUARDS + '''
async fn hold(g: Guard) { time::sleep_until(10).await; }
async fn main() {
    let g = make("resource");
    let ok = task::timeout_at(TICK, async |s| { hold(g).await; }).await;
    io::println(ok);
}'''
        self.effects(template.replace("TICK", "3"), ["audit:resource", "stdout:false"])
        self.effects(template.replace("TICK", "0"), ["stdout:false", "audit:resource"])
        self.reject(template.replace("TICK", "3").replace("io::println(ok)", "io::println(g.label)"), "E_MOVE")

    def test_destructor_panic_during_timeout_is_reported(self):
        self.effects('''module panic;
struct Bomb { ~Bomb() { trace::audit("drop"); assert(false); } }
async fn child() { let b = Bomb {}; time::sleep_until(9).await; }
async fn main() {
    let done = task::timeout_at(1, async |s| { s.spawn(child()); }).await;
    io::println(done);
}''', ["audit:drop"], ("assert(false)", "assertion failed"))

    def test_child_panic_preempts_a_pending_timeout(self):
        self.write(GUARDS + '''
async fn parked() { let g = make("parked"); time::sleep_until(9).await; io::println("late"); }
async fn fail_soon() { time::sleep_until(1).await; assert(false); }
async fn main() {
    let done = task::timeout_at(3, async |s| { s.spawn(parked()); s.spawn(fail_soon()); }).await;
    io::println(done);
}''')
        run = invoke("run", "--schedule", "deadline-first", "--trace-tasks", self.source)
        self.assertEqual((run.returncode, run.stdout), (1, ""), run.stderr)
        lines = run.stderr.splitlines()
        self.assertEqual([s for s in lines if s.startswith("clock ")], ["clock tick=1"])
        self.assertEqual(lines.count("audit:parked"), 1)
        self.assertIn("[E_RUNTIME] assertion failed", lines[-1])

    def test_timer_diagnostics_and_pure_predicates(self):
        for expr, site in (("time::sleep_until(-1).await", "time::sleep_until"),
                           ("task::timeout_at(-1, async |s| {}).await", "task::timeout_at")):
            self.effects(f"module clock; async fn main() {{ {expr}; }}", [],
                         (site, "timer tick must be nonnegative"))
        for body in ("time::now(1);", "time::sleep_until(true).await;", "time::sleep_until(1);",
                     "let t = task::timeout_at(2, async |s| {});",
                     "task::timeout_at(false, async |s| {}).await;",
                     "task::timeout_at(2, async |s| { 7 }).await;",
                     "task::timeout_at(2, async |s| { return; }).await;",
                     "task::timeout_at(2, async |s| { s.spawn(time::sleep_until(1)); }).await;",
                     "assert(time::now() == 0);"):
            with self.subTest(body=body):
                self.reject(f"module clock; async fn main() {{ {body} }}", "E_TYPE")
        self.reject("module clock; fn main() { time::sleep_until(1).await; }", "E_TYPE")
        self.reject("module clock; fn now() -> i32 { time::now() } fn main() pre(now() == 0) {}", "E_TYPE")

    def test_channel_backpressure_resumes_nested_expressions_once(self):
        self.write(GUARDS + '''
fn once(n: i32) -> i32 { trace::audit("arg"); n }
async fn produce(ch: Channel<i32>, n: i32) {
    let guard = make("child");
    ch.send(n).await;
    ch.send(n + 1).await;
}
async fn plus(ch: Channel<i32>) -> i32 {
    let guard = make("call");
    let ten: i32 = 10;
    ten + ch.recv().await
}
async fn main() {
    let ch = channel::bounded(1);
    task::scope(async |scope| {
        scope.spawn(produce(ch, once(4)));
        io::println(plus(ch).await);
        io::println(ch.recv().await);
    }).await;
}''')
        for schedule in ("sender-first", "receiver-first"):
            with self.subTest(schedule=schedule):
                run = invoke("run", "--schedule", schedule, "--trace-tasks", self.source)
                self.assertEqual((run.returncode, run.stdout), (0, "14\n5\n"), run.stderr)
                audit = [line for line in run.stderr.splitlines() if line.startswith("audit:")]
                self.assertCountEqual(audit, ["audit:arg", "audit:child", "audit:call"])
                if schedule == "sender-first":
                    self.assertIn("task=1 await-suspend op=send", run.stderr)
                    self.assertIn("task=1 wake op=send", run.stderr)

    def test_channel_fifo_multiple_waiters_and_distinct_channels(self):
        self.write('''module fifo;
async fn take(inbox: Channel<i32>, replies: Channel<i32>, tag: i32) {
    let value = inbox.recv().await;
    replies.send(tag + value).await;
}
async fn main() {
    let inbox = channel::bounded(1);
    let replies = channel::bounded(1);
    task::scope(async |s| {
        s.spawn(take(inbox, replies, 100));
        s.spawn(take(inbox, replies, 200));
        inbox.send(4).await;
        inbox.send(8).await;
        io::println(replies.recv().await);
        io::println(replies.recv().await);
    }).await;
}''')
        for schedule in ("sender-first", "receiver-first"):
            run = invoke("run", "--schedule", schedule, self.source)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "104\n208\n", ""), schedule)

    def test_nested_scopes_join_before_the_caller_continues(self):
        self.valid('''module joins;
async fn leaf() { io::println("leaf"); }
async fn child() {
    task::scope(async |inner| { inner.spawn(leaf()); }).await;
    io::println("child joined");
}
async fn main() {
    task::scope(async |outer| { outer.spawn(child()); io::println("parent"); }).await;
    io::println("all joined");
}''', "parent\nleaf\nchild joined\nall joined\n")

    def test_full_channel_releases_two_blocked_senders_in_fifo_order(self):
        self.write('''module senders;
async fn send(ch: Channel<i32>, v: i32) { ch.send(v).await; }
async fn main() {
    let ch = channel::bounded(1);
    ch.send(0).await;
    task::scope(async |s| {
        s.spawn(send(ch, 9)); s.spawn(send(ch, 8));
        io::println(ch.recv().await);
        io::println(ch.recv().await);
        io::println(ch.recv().await);
    }).await;
}''')
        run = invoke("run", "--trace-tasks", "--schedule", "sender-first", self.source)
        self.assertEqual((run.returncode, run.stdout), (0, "0\n9\n8\n"), run.stderr)
        events = [line for line in run.stderr.splitlines() if line.endswith("op=send")
                  and ("await-suspend" in line or "wake" in line)]
        self.assertEqual(events, ["task=1 await-suspend op=send", "task=2 await-suspend op=send",
                                  "task=1 wake op=send", "task=2 wake op=send"])

    def test_awaited_owned_argument_survives_suspension_and_return(self):
        self.effects(GUARDS + '''
async fn signal(ch: Channel<i32>) { ch.send(7).await; }
async fn take(ch: Channel<i32>, item: Guard) -> Guard post(r: r.label == "payload") {
    let n = ch.recv().await;
    if n == 7 { return item; }
    item
}
async fn main() {
    let ch = channel::bounded(1);
    let resource = make("payload");
    task::scope(async |s| {
        s.spawn(signal(ch));
        let received = take(ch, resource).await;
        io::println(received.label);
    }).await;
}''', ["stdout:payload", "audit:payload"])

    def test_channel_check_rejects_escaped_handles_and_unpolled_futures(self):
        definitions = '''module types;
async fn child(ch: Channel<i32>) { ch.send(1).await; }
async fn result() -> i32 { 2 }
fn sync() {}
'''
        for body in ("let task = child(ch);", "ch.send(7);", "ch.recv();",
                     "sync().await;", "7.await;", "s.spawn(sync());", "s.spawn(result());",
                     "let escaping = s;", "s.clone();", "io::println(ch);", "ch.send(true).await;",
                     "let wrong: Channel<str> = ch;", "return;"):
            with self.subTest(body=body):
                self.reject(definitions + "async fn main() { let ch = channel::bounded(1); "
                            + "task::scope(async |s| { " + body + " }).await; }", r"E_(?:TYPE|NAME|SYNTAX)")
        for tail in ("fn main() { result().await; }",
                     "fn main() { task::scope(async |s| {}).await; }",
                     "async fn main() { task::scope(async |s| {}); }",
                     "async fn main() { task::scope(async |s| {}).await; s.spawn(result()); }",
                     "async fn main() { let ch = channel::bounded(1); assert(ch.recv().await == 7); }",
                     "struct A { ~A() { result().await; } } fn main() {}",
                     "fn side() -> bool { let c = channel::bounded(2); true } fn main() pre(side()) {}"):
            with self.subTest(tail=tail):
                self.reject(definitions + tail, r"E_(?:TYPE|NAME)")
        self.reject(GUARDS + '''
async fn child(g: Guard) {}
async fn main() { let g = make("moved"); task::scope(async |s| { s.spawn(child(g)); }).await; }
''', r"E_(?:TYPE|MOVE)")

    # 용량 0·음수는 실행 중 진단이다. 수신 교착은 check를 통과하고, run에서 guard 정리 뒤 보고된다.
    def test_invalid_capacity_and_deadlock_are_runtime_diagnostics(self):
        for capacity in ("0", "-1"):
            self.runtime_error(f"module ch;\nasync fn main() {{\n    let c = channel::bounded({capacity});\n}}",
                               "", 3, 13, "channel capacity must be positive")
        self.write(GUARDS + '''
async fn main() {
    let ch = channel::bounded(1);
    let g = make("main");
    ch.recv().await;
    io::println("late");
}''')
        self.assertEqual(invoke("check", self.source).returncode, 0)
        ran = invoke("run", self.source)
        self.assertEqual((ran.returncode, ran.stdout), (1, ""))
        self.assertRegex(ran.stderr, r"^audit:main\n.+:8:8: \[E_RUNTIME\] task deadlock[^\n]*\n$")

    def test_failed_task_unwinds_parked_frames_and_skips_unstarted_tasks(self):
        self.write(GUARDS + '''
async fn wait(ch: Channel<i32>) {
    let g = make("waiting");
    ch.recv().await;
    io::println("late");
}
async fn fail_child() { assert(false); }
async fn never_started() { io::println("late"); }
async fn main() {
    let g = make("main");
    let ch = channel::bounded(1);
    task::scope(async |s| {
        s.spawn(wait(ch));
        s.spawn(fail_child());
        s.spawn(never_started());
        ch.recv().await;
    }).await;
}''')
        for schedule in ("receiver-first", "sender-first"):
            run = invoke("run", "--schedule", schedule, self.source)
            self.assertEqual((run.returncode, run.stdout), (1, ""), run.stderr)
            lines = run.stderr.splitlines()
            self.assertCountEqual(lines[:-1], ["audit:waiting", "audit:main"])
            self.assertRegex(lines[-1], r":10:25: \[E_RUNTIME\] assertion failed$")

    # ----- 여러 파일 프로그램의 핫 리로드 -------------------------------------------------------------
    # 두 모듈은 같은 줄·열에 같은 함수 이름, 지역 이름과 같은 이름의 명목 타입(소멸자 포함)을 둔다. 판이나 소유 모듈을
    # 이름만으로 고르면 다른 모듈의 본문·소멸자를 실행한다. .salproj의 entry는 하위 디렉터리에 있다(모듈 뿌리는 src).
    TWIN = ("module ward.{0};\n\nexport fn twice(n: i32) -> i32 {{\n    let k: i32 = n + n;\n    k\n}}\n"
            "export struct Item {{ export n: i32; ~Item() {{ io::println(100 + self.n); }} }}\n"
            "export fn make(n: i32) -> Item {{ Item {{ n }} }}\n"
            "export fn check(item: Item, ok: bool) -> Item {{ assert(ok); item }}\n")
    TWIN_APP = ("module app;\nimport ward.left;\nimport ward.right;\nfn main() {{\n"
                "    let a = left::make(1);\n    let b = right::make(2);\n"
                "    io::println(left::twice(1));\n    io::println(right::twice(1));\n"
                "    io::println(left::twice(2));\n    io::println(right::twice(2));\n"
                "    let c = right::check(b, {0});\n}}\n")

    def twins(self, ok="true"):
        root = self.source.parent / "twins"
        (root / "src/ward").mkdir(parents=True)
        (root / "src/app.sal").write_text(self.TWIN_APP.format(ok))
        for side in ("left", "right"):
            (root / f"src/ward/{side}.sal").write_text(self.TWIN.format(side))
        (root / "src/ward/spare.sal").write_text(self.TWIN.format("spare"))
        (root / "twins.salproj").write_text('entry "src/app.sal";\n')
        return root

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_linked_reload_applies_one_revision_across_modules_and_keeps_old_frames(self):
        root = self.twins()
        left, right, app = (root / "src" / name for name in ("ward/left.sal", "ward/right.sal", "app.sal"))
        texts = {path: path.read_text() for path in (left, right)}
        with self.live_debugger("--trace-mir", program=root / "twins.salproj") as (child, prompt):
            self.assertIn(f"breakpoint at {left}:5", prompt("b 1:5"))
            self.assertIn(f"[breakpoint] ward.left::twice at {left}:5:5", prompt("c"))
            self.assertIn("source is unchanged", prompt("reload"))
            # 두 모듈의 본문과 같은 이름 타입의 소멸자를 함께 고친다. 왼쪽은 줄을 하나 밀어 새 바이트의 줄이 다르다.
            left.write_text(texts[left].replace("let k: i32 = n + n;", "let k: i32 =\n        n * 10;")
                            .replace("100 + self.n", "200 + self.n"))
            right.write_text(texts[right].replace("n + n", "n * 100").replace("100 + self.n", "300 + self.n"))
            # 새 판의 왼쪽 5행은 문장의 이어진 줄이다. 터미널의 중단점은 같은 파일의 같은 줄로 다시 걸고 그 결과를 알린다.
            applied = prompt("reload")
            self.assertIn(f"breakpoint on {left}:5: line has no executable statement\n"
                          "updated function bodies; existing calls keep their revision (revision 2)", applied)
            stack = prompt("bt")
            self.assertIn(f"#0 ward.left::twice at {left}:5:5 (frame 4, revision 1)\n"
                          f"#1 main at {app}:7:5 (frame 1, revision 1)\n", stack)
            self.assertIn("  n: i32 = 1\n  k: i32 = 2\n", prompt("locals"))
            prompt("d 1:5")
            self.assertIn(f"breakpoint at {left}:6", prompt("b 1:6"))
            self.assertIn(f"[breakpoint] ward.left::twice at {left}:6:5", prompt("c"))
            self.assertIn("  n: i32 = 2\n  k: i32 = 20\n", prompt("locals"))
            out, err = child.communicate(b"c\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"2\n100\n20\n200\n302\n201\n"), err)
        # 새 판에서 해제한 값의 소멸 적중은 값을 만든 파일·위치다. 두 Item은 서로 다른 모듈의 소멸자를 실행했다.
        drops = [json.loads(line[4:]) for line in err.decode().splitlines()
                 if line.startswith("hit {") and '"mir.drop.' in line]
        self.assertEqual([(d["point"], d["file"], d["line"]) for d in drops],
                         [("mir.drop.normal", 2, 8), ("mir.drop.normal", 1, 8)])

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_linked_reload_panic_unwinds_old_values_with_their_own_module_destructors(self):
        root = self.twins(ok="false")
        right = root / "src/ward/right.sal"
        with self.live_debugger(program=root / "src/app.sal") as (child, prompt):
            prompt("b 10")
            self.assertIn("[breakpoint] main", prompt("c"))
            right.write_text(right.read_text().replace("assert(ok); item", "let flag = ok;\n    assert(flag); item")
                             .replace("100 + self.n", "300 + self.n"))
            self.assertIn("(revision 2)", prompt("reload"))
            prompt("panic on")
            stopped = prompt("c")
            self.assertIn(f"[panic] [E_RUNTIME] assert ward.right::check at {right}:10:5", stopped)
            self.assertIn(f"#0 ward.right::check at {right}:10:5 (frame", prompt("bt"))
            out, err = child.communicate(b"c\n", timeout=10)
        self.assertEqual((child.returncode, out), (1, b"2\n2\n4\n4\n302\n101\n"), err)
        self.assertTrue(err.decode().endswith(f"{right}:10:5: [E_RUNTIME] assertion failed\n"), err)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_linked_reload_failures_roll_back_every_file_and_a_fixed_save_applies(self):
        root = self.twins()
        left, right, app = (root / "src" / name for name in ("ward/left.sal", "ward/right.sal", "app.sal"))
        texts = {path: path.read_text() for path in (left, right, app)}
        with self.live_debugger(program=app) as (child, prompt):
            prompt("b 1:5")
            prompt("c")
            left.write_text(texts[left].replace("n + n", "n * 10"))  # 함께 고친 정상 파일도 적용하지 않는다.
            for edit, expected in (
                    (texts[right].replace("n + n", "n +"), f"failed checking [E_SYNTAX] at {right}:4:21"),
                    (texts[right].replace("n + n", "n + true"), f"failed checking [E_TYPE] at {right}:4:20"),
                    (texts[right].replace("export fn twice", "fn twice"), "restart required"),
                    (texts[right].replace("-> Item {", "-> Item pre(n > 0) {", 1), "restart required"),
                    (texts[right].replace("export n: i32;", "n: i32;"), "restart required"),
                    (texts[right].replace("module ward.right;", "module ward.right;\nimport std.math;"), "restart required"),
                    (texts[right].replace("module ward.right;", "module ward.right;\nimport ward.spare;"),
                     "the linked source files, their module names, imports or load order changed; restart required"),
                    (texts[right].replace("module ward.right;", "module ward.other;"),
                     f"failed checking [E_MODULE_NAME] at {right}:1:8")):
                with self.subTest(expected=expected):
                    right.write_text(edit)
                    self.assertIn(expected, prompt("reload"))
            right.unlink()
            self.assertIn(f"failed checking [E_MODULE_NOT_FOUND] at {app}:3:8", prompt("reload"))
            right.write_text(texts[right])
            app.write_text(texts[app].replace("import ward.left;\nimport ward.right;", "import ward.right;\nimport ward.left;"))
            self.assertIn("load order changed; restart required", prompt("reload"))
            app.write_text(texts[app].replace("module app;", "module app2;"))
            self.assertIn("module names, imports or load order changed; restart required", prompt("reload"))
            app.write_text(texts[app])
            app.rename(app.with_suffix(".moved"))
            self.assertIn("cannot read the edited source", prompt("reload"))
            app.with_suffix(".moved").rename(app)
            # 실패한 시도 뒤의 정지와 스택은 판 1 그대로다. 같은 파일 안에서 선언 순서를 바꾼 본문 편집은 막지 않는다.
            self.assertIn(f"#0 ward.left::twice at {left}:5:5 (frame 4)\n", prompt("bt"))
            moved = texts[right].replace("n + n", "n - 1").split("\n")
            right.write_text("\n".join(moved[:1] + moved[6:9] + moved[1:6] + moved[9:]))
            self.assertIn("(revision 2)", prompt("reload"))
            self.assertIn("source is unchanged", prompt("reload"))
            prompt("d 1:5")
            out, err = child.communicate(b"c\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"2\n0\n20\n1\n102\n101\n"), err)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_linked_reload_blocks_a_live_future_only_in_the_module_that_defines_it(self):
        root = self.source.parent / "lanes"
        (root / "lane").mkdir(parents=True)
        lane = ("module lane.{0};\nexport async fn work(ch: Channel<i32>) {{\n    let v = ch.recv().await;\n"
                "    io::println(v);\n}}\n")
        for side in ("left", "right"):
            (root / f"lane/{side}.sal").write_text(lane.format(side))
        app = root / "app.sal"
        app.write_text("module app;\nimport lane.left;\nimport lane.right;\nasync fn main() {\n"
                       "    let ch = channel::bounded(1);\n    task::scope(async |s| {\n        s.spawn(left::work(ch));\n"
                       "        ch.send(4).await;\n    }).await;\n    let other = channel::bounded(1);\n"
                       "    task::scope(async |s| {\n        s.spawn(right::work(other));\n        other.send(5).await;\n"
                       "    }).await;\n    io::println(9);\n}\n")
        left, right = root / "lane/left.sal", root / "lane/right.sal"
        for order in ("receiver-first", "sender-first"):
            left.write_text(lane.format("left"))
            right.write_text(lane.format("right"))
            with self.subTest(order=order), self.live_debugger("--schedule", order, program=app) as (child, prompt):
                prompt("b 8")
                prompt("b 2:3")
                self.assertIn("[breakpoint] main", prompt("c"))
                left.write_text(lane.format("left").replace("println(v)", "println(v + 1)"))
                self.assertIn("live or queued future", prompt("reload"))
                # 다른 모듈의 같은 이름 비동기 함수는 독립이다. 왼쪽 저장은 되돌리고 오른쪽만 고치면 적용한다.
                left.write_text(lane.format("left"))
                right.write_text(lane.format("right").replace("println(v)", "println(v + 10)"))
                self.assertIn("(revision 2)", prompt("reload"))
                # 새 판으로 시작한 오른쪽 퓨처에서 멈춘다. 왼쪽 퓨처는 합류해 끝났으므로 이제 왼쪽 편집을 적용한다.
                self.assertIn(f"[breakpoint] lane.right::work at {right}:3:5", prompt("c"))
                left.write_text(lane.format("left").replace("println(v)", "println(v + 1)"))
                self.assertIn("(revision 3)", prompt("reload"))
                out, err = child.communicate(b"c\n", timeout=10)
                self.assertEqual((child.returncode, out), (0, b"4\n15\n9\n"), err)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_linked_reload_keeps_a_submitted_cpu_job_and_a_module_data_breakpoint(self):
        root = self.source.parent / "jobs"
        (root / "lib").mkdir(parents=True)
        calc = root / "lib/calc.sal"
        original = ("module lib.calc;\nfn leaf(x: i32) -> i32 { x + 1 }\nexport fn kernel(x: i32) -> i32 { leaf(x) }\n"
                    "export fn bump(cell: AtomicI32) {\n    cell.store(cell.load() + 1);\n}\n")
        calc.write_text(original)
        app = root / "app.sal"
        app.write_text("module app;\nimport lib.calc;\nasync fn main() {\n    let cell = AtomicI32::new(0);\n"
                       "    task::scope(async |s| {\n        s.spawn_parallel(calc::kernel(1));\n"
                       '        io::println("pause");\n        let first = s.join_next().await;\n'
                       "        io::println(first);\n    }).await;\n    calc::bump(cell);\n"
                       "    io::println(calc::kernel(1));\n    calc::bump(cell);\n    io::println(cell.load());\n}\n")
        with self.live_debugger(program=app) as (child, prompt):
            prompt("b 5")
            prompt("b 7")
            prompt("c")
            watched = prompt("watch cell")
            self.assertRegex(watched, r"watching cell \(#\d+\)")
            cell = re.search(r"#(\d+)", watched).group(1)
            self.assertIn("[breakpoint]", prompt("c"))
            calc.write_text(original.replace("x + 1", "x + 9").replace("cell.load() + 1", "cell.load() + 10"))
            self.assertIn("(revision 2)", prompt("reload"))
            self.assertIn(f"[data breakpoint] cell (#{cell}) 0 -> 10 lib.calc::bump at {calc}:5:", prompt("c"))
            self.assertIn(f"[data breakpoint] cell (#{cell}) 10 -> 20 lib.calc::bump", prompt("c"))
            out, err = child.communicate(b"c\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"pause\n2\n10\n20\n"), err)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_linked_reload_stays_refused_for_replayed_and_pinned_sessions(self):
        # 기록하는 세션의 리로드는 적용하고 판마다 교체 지점을 남긴다(test_linked_debug_record_applies_reloads_...).
        # 저장한 기록의 디버거 재생과 스케줄 경로를 고정한 세션은 계속 고정한 파일 묶음으로 실행한다.
        root = self.twins()
        app, left = root / "src/app.sal", root / "src/ward/left.sal"
        state = self.key_state()
        record = self.source.with_name("twins.salrec")
        recorded = self.recorded("debug", "--record", record, app, stdin=b"c\n", state=state)
        self.assertEqual((recorded.returncode, recorded.stdout), (0, b"2\n2\n4\n4\n102\n101\n"), recorded.stderr)
        self.assertNotIn("replayable", json.loads(self.recorded("replay", record, "--info", state=state).stdout))
        left.write_text(self.TWIN.format("left").replace("n + n", "n * 10"))
        stale = self.recorded("replay", record, "--debug", stdin=b"c\n", state=state)
        self.assertEqual((stale.returncode, stale.stdout, stale.stderr), (2, b"", b"salus: replay source has changed\n"))
        left.write_text(self.TWIN.format("left"))
        replayed = self.recorded("replay", record, "--debug", stdin=b"reload\nc\n", state=state)
        self.assertEqual((replayed.returncode, replayed.stdout), (0, b"2\n2\n4\n4\n102\n101\n"), replayed.stderr)
        self.assertIn(b"cannot reload; debug edited modules with salus debug", replayed.stderr)
        left.write_text(self.TWIN.format("left").replace("n + n", "n * 10"))
        with self.live_debugger("--schedule-path", "v1", program=app) as (child, prompt):
            self.assertIn("replay uses a fixed source; start a live debug session to reload", prompt("reload"))
            out, err = child.communicate(b"c\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"10\n2\n20\n4\n102\n101\n"), err)

    @unittest.skipUnless(os.name == "posix", "editor bridge")
    def test_linked_reload_keeps_the_parent_wire_status_for_fixed_sessions_of_source_table_clients(self):
        # 소스 목록 판 1만 승인하는 클라이언트(직전 판 어댑터)는 기록·경로 고정·재생 세션의 reload에 직전 판과 같은
        # 상태를 받는다. 이 세션들은 linkedReload를 알리지 않는다. 경로 고정·재생 세션은 revisions 1을 보내도 새 사유로
        # 바뀌지 않는다. 기록하는 세션은 recordReload를 알리고, revisions 1을 보낸 클라이언트와는 판을 협상한다
        # (test_linked_editor_record_negotiates_revisions_...).
        root = self.twins()
        app, left = root / "src/app.sal", root / "src/ward/left.sal"
        state = self.key_state()
        complete = self.source.with_name("complete.salrec")
        self.assertEqual(self.recorded("run", "--record", complete, app, state=state).returncode, 0)
        for negotiate in (False, True):
            cases = (("recording", ["debug", "--editor", "--record", self.source.with_name(f"fixed {negotiate}.salrec"), app],
                      "linked"),
                     ("pinned", ["debug", "--editor", "--schedule-path", "v1", app], "linked"),
                     ("playback", ["replay", complete, "--debug", "--editor"], "replay-linked"))
            for name, args, status in cases:
                if name == "recording" and negotiate: continue
                with self.subTest(case=name, negotiate=negotiate):
                    channel = self.editor(*args, state=state)
                    ready = channel.next()
                    self.assertEqual((ready["hotReload"], ready["linkedSources"], "linkedReload" in ready,
                                      ready.get("recordReload")), (False, 3, False, 1 if name == "recording" else None))
                    channel.send("sources 1", *(["revisions 1"] if negotiate else []))
                    self.assertEqual([channel.next()["event"] for _ in range(3)], ["source"] * 3)
                    channel.send("reload " + ready["hash"])
                    reply = channel.next()
                    self.assertEqual(reply, {"event": "reloaded", "status": status, "revision": 1, "hash": ready["hash"],
                                             "lines": ready["lines"]})
                    channel.send("go")
                    channel.drive()
                    code, out, err = channel.wait()
                    self.assertEqual((code, out), (0, b"2\n2\n4\n4\n102\n101\n"), err)
        left.write_text(self.TWIN.format("left"))

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_linked_reload_follows_a_retargeted_module_link_and_keeps_a_misnamed_target_out(self):
        # 로더의 같은 논리 경로 ward/pump.sal이 다른 실제 파일을 가리키게 바뀌면, 같은 모듈을 선언한 새 대상의 본문을
        # 적용한다. 다른 모듈을 선언한 대상은 [E_MODULE_NAME]으로 거부하고 원래 실행을 이어 간다.
        root = self.source.parent / "links"
        (root / "ward").mkdir(parents=True)
        body = ("module ward.pump;\nexport fn pick(n: i32) -> i32 {{\n    let answer = n + {0};\n    answer\n}}\n").format
        (root / "first.sal").write_text(body(1))
        (root / "second.sal").write_text(body(20))
        (root / "other.sal").write_text(body(5).replace("ward.pump", "ward.other"))
        link = root / "ward/pump.sal"
        link.symlink_to(root / "first.sal")
        app = root / "app.sal"
        app.write_text("module app;\nimport ward.pump;\nfn main() {\n    io::println(pump::pick(1));\n"
                       "    io::println(pump::pick(2));\n}\n")
        with self.live_debugger(program=app) as (child, prompt):
            prompt("b 1:3")
            self.assertIn(f"[breakpoint] ward.pump::pick at {link}:3:5", prompt("c"))
            for target, expected in ((root / "other.sal", f"failed checking [E_MODULE_NAME] at {link}:1:8"),
                                     (root / "second.sal", "(revision 2)")):
                link.unlink()
                link.symlink_to(target)
                self.assertIn(expected, prompt("reload"))
            self.assertIn("source is unchanged", prompt("reload"))
            out, err = child.communicate(b"d 1:3\nc\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"2\n22\n"), err)

    @unittest.skipUnless(os.name == "posix", "editor bridge")
    def test_linked_reload_editor_wire_is_opt_in_and_reports_each_revision_table(self):
        root = self.twins()
        app, left, right = (root / "src" / name for name in ("app.sal", "ward/left.sal", "ward/right.sal"))
        paths = [app, left, right]
        state = self.source.parent / "wire state"

        def opened(*commands):
            channel = self.editor("debug", "--editor", app, state=state)
            ready = channel.next()
            self.assertEqual((ready["hotReload"], ready["linkedSources"], ready["linkedReload"]), (False, 3, 1))
            channel.send(*commands)
            table = [channel.next() for _ in range(3)]
            self.assertEqual([s["event"] for s in table], ["source"] * 3)
            channel.send("go")
            return channel, ready, table

        def digest(missing=()):
            framed = b"salus-linked-sources-v1\n"
            for path in paths:
                framed += b"!" if path in missing else str(path.stat().st_size).encode() + b":" + path.read_bytes()
            return hashlib.sha256(framed).hexdigest()

        # 판을 협상하지 않은 직전 판 클라이언트에는 거부만 알리고 새 판 필드를 보내지 않는다.
        old, _, _ = opened("sources 1")
        self.assertEqual(old.drive(lambda e: e["event"] == "site" and e.get("source") == 1)["line"], 8)
        left.write_text(self.TWIN.format("left").replace("n + n", "n * 10"))
        old.send(f"reload {digest()}")
        refused = old.next()
        self.assertEqual((refused["status"], refused["revision"], "sources" in refused), ("linked", 1, False))
        old.close()
        self.assertEqual(old.wait()[0], 0)
        self.assertTrue(all("revision" not in e for e in old.seen if e["event"] != "ready" and e["event"] != "reloaded"))
        left.write_text(self.TWIN.format("left"))
        channel, ready, table = opened("sources 1", "revisions 1")
        site = channel.drive(lambda e: e["event"] == "site" and e.get("source") == 1 and e["line"] == 5)
        self.assertNotIn("revision", site)
        # 오류 위치는 그 파일의 새 바이트로 센 UTF-16 열이다. 메시지 텍스트는 보내지 않는다.
        right.write_text(self.TWIN.format("right").replace("let k: i32 = n + n;", "/* 😀 */ let k: i32 = n +;"))
        channel.send(f"reload {digest()}")
        failed = channel.next()
        self.assertEqual({k: failed[k] for k in ("status", "source", "line", "column", "code", "revision")},
                         {"status": "compile", "source": 2, "line": 4, "column": 30, "code": "E_SYNTAX", "revision": 1})
        self.assertEqual(failed["hash"], ready["hash"])
        channel.send("reload " + "0" * 64)
        self.assertEqual(channel.next()["status"], "stale")
        right.write_text(self.TWIN.format("right"))
        confirmed = digest()
        saved = app.read_bytes()
        app.unlink()
        channel.send(f"reload {confirmed}")
        self.assertEqual((channel.next()["status"]), "stale")
        channel.send(f"reload {digest(missing=[app])}")
        self.assertEqual((channel.next()["status"]), "unreadable")
        app.write_bytes(saved)
        left.write_text(self.TWIN.format("left").replace("n + n", "n * 10"))
        right.write_text(self.TWIN.format("right").replace("n + n", "n * 100"))
        channel.send(f"reload {digest()}")
        applied = channel.next()
        texts = [path.read_bytes() for path in paths]
        self.assertEqual((applied["status"], applied["revision"], applied["hash"]), ("applied", 2, linked_digest(texts).decode()))
        self.assertEqual([(s["id"], s["hash"], s["size"]) for s in applied["sources"]],
                         [(i, hashlib.sha256(t).hexdigest(), len(t)) for i, t in enumerate(texts)])
        self.assertEqual([s["lines"] for s in applied["sources"]], [s["lines"] for s in table])
        channel.send("stack")
        frames = channel.next()["frames"]
        self.assertEqual([(f["name"], f["source"], f["line"], f["revision"]) for f in frames],
                         [("ward.left::twice", 1, 5, 1), ("main", 0, 7, 1)])
        channel.send(f"reload {digest()}")
        self.assertEqual((channel.next()["status"]), "unchanged")
        channel.send("go")
        later = channel.drive(lambda e: e["event"] == "site" and e.get("source") == 1 and e["line"] == 5)
        self.assertEqual(later["revision"], 2)
        channel.send("stack")
        self.assertEqual([f["revision"] for f in channel.next()["frames"]], [2, 1])
        channel.send("go")
        channel.drive()
        code, out, err = channel.wait()
        self.assertEqual((code, out), (0, b"2\n100\n20\n200\n102\n101\n"), err)

    def test_unknown_runtime_options_are_usage_errors(self):
        self.write(program(""))
        for args in (("run", "--schedule", "unknown"), ("run", "--schedule"),
                     ("run", "--trace-tasks", "--trace-tasks"), ("run", "--trace-result", "--trace-result"),
                     ("check", "--trace-tasks"), ("check", "--trace-result")):
            self.assertEqual(invoke(*args, self.source).returncode, 2)

    @contextmanager
    def live_debugger(self, *args, program=None, state=None, binary=None, replay=None):
        import select
        import time
        env = dict(os.environ, XDG_STATE_HOME=str(state or self.source.parent / "private state"))
        command = ["replay", replay, "--debug", *args] if replay else ["debug", *args, program or self.source]
        with subprocess.Popen([binary or BINARY, *map(str, command)], env=env, stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
            def prompt(command=None):
                if command is not None:
                    child.stdin.write(command.encode() + b"\n")
                    child.stdin.flush()
                data = b""
                end = time.monotonic() + 10
                while not data.endswith(b"(salus) "):
                    self.assertTrue(select.select([child.stderr], [], [], max(0, end - time.monotonic()))[0], data)
                    chunk = os.read(child.stderr.fileno(), 4096)
                    self.assertTrue(chunk, data)
                    data += chunk
                return data.decode()
            try:
                prompt()
                yield child, prompt
            finally:
                if child.poll() is None: child.kill()

    def site_order(self, program, *args, steps=600):
        """단일 태스크 프로그램을 처음부터 s로 한 사이트씩 따라가며 모은 정지 (경로, 행, 열) 목록이다. 패닉과 AtomicI32 값 변경이
        없는 프로그램에서 i번째(0부터) 정지가 실행 순번 i + 1이다. 기록을 쓰지 않고 공개 디버거만으로 순번을 세는 독립 기준이다."""
        env = dict(os.environ, XDG_STATE_HOME=str(self.source.parent / "private state"))
        run = subprocess.run([str(BINARY), "debug", *map(str, args), program], input=b"s\n" * steps,
                             capture_output=True, env=env, timeout=30)
        self.assertIn(b"[program finished]", run.stderr)
        return [(path.decode(), int(line), int(column))
                for path, line, column in re.findall(rb"\[step\] \S+ at (.+?):(\d+):(\d+) \(task 1,", run.stderr)]

    @staticmethod
    def sequence_of(order, path, line, column, visit=1):
        """site_order 목록에서 (path, line, column)을 visit번째로 지나는 정지의 실행 순번이다."""
        seen = [i + 1 for i, stop in enumerate(order) if stop == (str(path), line, column)]
        return seen[visit - 1]

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_hot_reload_pins_active_calls_and_marks_the_actual_recording(self):
        original = ("module reload;\nfn answer() -> i32 {\n    let value: i32 = 1;\n    value\n}\n"
                    'fn main() {\n    io::println("once");\n    io::println(answer());\n    io::println(answer());\n}\n')
        edited = ("module reload;\n" + original[original.index("fn main"):]+
                  'fn answer() -> i32 {\n    let value: i32 = 17;\n    value\n}\n')
        self.write(original)
        record = self.source.with_suffix(".salrec")
        with self.live_debugger("--record", record) as (child, prompt):
            prompt("b 4")
            self.assertIn("[breakpoint] answer", prompt("continue"))
            self.assertIn("value: i32 = 1", prompt("locals"))
            self.write(edited)
            self.assertIn("revision 2", prompt("reload"))
            self.assertIn("revision 1", prompt("bt"))
            self.assertIn("unchanged", prompt("reload"))
            out, err = child.communicate(b"continue\n", timeout=10)
            self.assertEqual((child.returncode, out), (0, b"once\n1\n17\n"), err)
        report = json.loads(self.recorded("replay", record, "--info").stdout)
        self.assertFalse(report["replayable"])
        self.assertFalse(report["interrupted"])
        # 이 판의 단일 소스 여러 판 기록은 그 정지의 실행 순번을 담고 판별 원문 저장소로 재생한다(아래 단일 소스 재생 시험).
        self.assertEqual(report["reloads"], [{"task": "1", "revision": 1, "line": 4, "column": 5, "sequence": "4"}])
        self.assertTrue(report["sourcesFrom"])
        self.source.unlink()
        refused = self.recorded("replay", record)
        self.assertEqual((refused.returncode, refused.stdout), (2, b""))
        self.assertIn(b"replay it with --sources-from DIR", refused.stderr)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_queued_cpu_job_keeps_its_checked_kernel_and_helpers_across_reload(self):
        original = ("module jobs;\nfn leaf(x: i32) -> i32 { x + 1 }\n"
                    "fn kernel(x: i32) -> i32 { leaf(x) }\nasync fn main() {\n"
                    "    task::scope(async |s| {\n        s.spawn_parallel(kernel(1));\n"
                    '        io::println("pause");\n        let first = s.join_next().await;\n'
                    "        io::println(first);\n    }).await;\n    io::println(kernel(1));\n}\n")
        self.write(original)
        with self.live_debugger() as (child, prompt):
            prompt("b 7")
            self.assertIn("[breakpoint]", prompt("continue"))
            self.write(original.replace("x + 1", "x + 9"))
            self.assertIn("revision 2", prompt("reload"))
            out, err = child.communicate(b"continue\n", timeout=10)
            self.assertEqual((child.returncode, out), (0, b"pause\n2\n10\n"), err)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_hot_reload_rejects_incompatible_edits_atomically_and_can_retry(self):
        base = ("module edits;\nexport struct Data { x: i32; y: bool; }\n"
                "fn read(x: f64[mg]) -> i32 pre(x > 0[mg]) { 5 }\n"
                "fn main() {\n    io::println(read(1[mg]));\n}\n")
        self.write(base)
        with self.live_debugger() as (child, prompt):
            prompt("step")
            for edit in (base.replace("edits;", "edits2;"), base.replace("export struct", "struct"),
                         base.replace("x: i32; y: bool;", "y: bool; x: i32;"),
                         base.replace("f64[mg]", "f64[g]"), base.replace("> 0", ">= 0"),
                         base.replace("fn read", "async fn read"), base.replace("fn read", '#[req("R")] fn read'),
                         base + "fn added() {}\n"):
                self.write(edit)
                self.assertIn("restart required", prompt("reload"))
            self.write(base.replace("{ 5 }", "{ unknown() }"))
            self.assertIn("failed checking", prompt("reload"))
            self.write(base.replace("{ 5 }", "{ 12 }"))
            self.assertIn("revision 2", prompt("reload"))
            out, err = child.communicate(b"continue\n", timeout=10)
            self.assertEqual((child.returncode, out), (0, b"12\n"), err)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_hot_reload_blocks_queued_and_suspended_futures_until_join(self):
        src = ("module tasks;\nasync fn consume(ch: Channel<i32>) {\n    let v = ch.recv().await;\n"
               "    io::println(v);\n}\nasync fn main() {\n    let ch = channel::bounded(1);\n"
               "    task::scope(async |s| {\n        s.spawn(consume(ch));\n        ch.send(4).await;\n"
               "    }).await;\n    io::println(9);\n}\n")
        for order in ("receiver-first", "sender-first"):
            self.write(src)
            with self.subTest(order=order), self.live_debugger("--schedule", order) as (child, prompt):
                prompt("b 10")
                prompt("b 12")
                self.assertIn("[breakpoint]", prompt("c"))
                self.write(src.replace("println(v)", "println(v + 1)"))
                self.assertIn("live or queued future", prompt("reload"))
                self.assertIn("[breakpoint]", prompt("c"))
                self.assertIn("revision 2", prompt("reload"))
                out, err = child.communicate(b"continue\n", timeout=10)
                self.assertEqual((child.returncode, out), (0, b"4\n9\n"), err)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_hot_reload_preserves_owned_layout_and_dispatches_current_destructor(self):
        src = ('module heap;\nstruct Item { n: i32; ~Item() { io::println(1); } }\n'
               'struct Other { b: bool; }\nfn make() -> Item { Item { n: 6 } }\n'
               'fn read(item: Item) { io::println(item.n); }\nfn main() {\n'
               '    let a = make();\n    read(a);\n}\n')
        self.write(src)
        with self.live_debugger() as (child, prompt):
            prompt("b 8")
            self.assertIn("[breakpoint]", prompt("c"))
            edit = src.replace("println(1)", "println(11)").replace("io::println(item.n);",
                "let x = [Other { b: true }]; io::println(item.n + 3);")
            self.write(edit)
            self.assertIn("revision 2", prompt("reload"))
            out, err = child.communicate(b"continue\n", timeout=10)
            self.assertEqual((child.returncode, out), (0, b"9\n11\n"), err)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_hot_reload_preserves_input_cursor_and_virtual_time(self):
        src = ("module cursor;\nfn read() -> i32 { let s = io::read_line(); text::byte_len(s) }\n"
               "async fn main() {\n    time::sleep_until(7).await;\n    io::println(read());\n"
               "    io::println(read());\n}\n")
        self.write(src)
        fixture = self.source.with_suffix(".txt")
        fixture.write_bytes(b"a\nabcd\n")
        with self.live_debugger("--input", fixture) as (child, prompt):
            prompt("b 6")
            self.assertIn("[breakpoint]", prompt("c"))
            self.write(src.replace("text::byte_len(s)", "text::byte_len(s) + time::now()"))
            self.assertIn("revision 2", prompt("reload"))
            out, err = child.communicate(b"c\n", timeout=10)
            self.assertEqual((child.returncode, out), (0, b"2\n12\n"), err)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_hot_reload_dispatches_destructor_even_after_last_construction_is_removed(self):
        src = ('module cleanup;\nstruct Guard { ~Guard() { io::println(1); } }\n'
               'fn main() {\n    let guard = Guard {};\n    io::println(4);\n}\n')
        self.write(src)
        with self.live_debugger() as (child, prompt):
            prompt("b 5")
            self.assertIn("[breakpoint]", prompt("c"))
            self.write(src.replace("println(1)", "println(11)").replace("let guard = Guard {};", ""))
            self.assertIn("revision 2", prompt("reload"))
            out, err = child.communicate(b"c\n", timeout=10)
            self.assertEqual((child.returncode, out), (0, b"4\n11\n"), err)


    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_hot_reload_fixed_replay_and_interrupted_recording(self):
        self.write(program('io::println(123);'))
        record = self.source.with_suffix(".salrec")
        with self.live_debugger("--record", record) as (child, prompt):
            prompt("step")
            _, err = child.communicate(b"quit\n", timeout=10)
            self.assertEqual(child.returncode, 0, err)
        info = json.loads(self.recorded("replay", record, "--info").stdout)
        self.assertEqual((info["replayable"], info["interrupted"], info["reloads"]), (False, True, []))
        complete = self.source.with_name("complete.salrec")
        self.assertEqual(self.recorded("run", "--record", complete, self.source).returncode, 0)
        fixed = self.recorded("replay", complete, "--debug", stdin=b"reload\ncontinue\n")
        self.assertEqual((fixed.returncode, fixed.stdout), (0, b"123\n"), fixed.stderr)
        self.assertIn(b"fixed source", fixed.stderr)
        with self.live_debugger("--schedule-path", "v1") as (child, prompt):
            self.assertIn("fixed source", prompt("reload"))
            child.communicate(b"quit\n", timeout=10)


    def recorded(self, *args, stdin=b"", state=None):
        env = dict(os.environ, XDG_STATE_HOME=str(state or self.source.parent / "private state"))
        return subprocess.run([str(BINARY), *map(str, args)], input=stdin, capture_output=True, env=env, timeout=12)

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_logic_recording_skips_input_and_replays_without_a_fixture(self):
        self.write(program('io::println(true || io::read_line() == "");'))
        for engine, other in (("ast", "mir"), ("mir", "ast")):
            record = self.source.with_suffix("." + engine + ".salrec")
            first = self.recorded("run", "--engine", engine, "--record", record, self.source, stdin=b"unused\n")
            self.assertEqual((first.returncode, first.stdout, first.stderr), (0, b"true\n", b""))
            self.assertEqual(json.loads(self.recorded("replay", record, "--info").stdout)["input"], "empty")
            again = self.recorded("replay", record, "--engine", other)
            self.assertEqual((again.returncode, again.stdout, again.stderr), (0, b"true\n", b""))

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_recording_observes_normal_dispatch_clock_and_outcome_across_engines(self):
        for example in ("atomic", "lost_update", "channel", "timeout", "cpu_jobs"):
            source = ROOT / "examples" / (example + ".sal")
            for policy in ("receiver-first", "sender-first", "load-first"):
                for original, other in (("ast", "mir"), ("mir", "ast")):
                    with self.subTest(example=example, policy=policy, engine=original):
                        record = self.source.with_name(f"{example}-{policy}-{original}.salrec")
                        args = ["--engine", original, "--schedule", policy, "--trace-tasks", "--trace-result"]
                        baseline = self.recorded("run", *args, source)
                        first = self.recorded("run", "--record", record, *args, source)
                        self.assertEqual(first.returncode, 0, first.stderr)
                        self.assertEqual((first.stdout, first.stderr), (baseline.stdout, baseline.stderr))
                        again = self.recorded("replay", record, "--engine", other, "--trace-tasks", "--trace-result")
                        self.assertEqual((again.returncode, again.stdout, again.stderr),
                                         (0, baseline.stdout, baseline.stderr))
                        meta = json.loads(self.recorded("replay", record, "--info").stdout)
                        self.assertEqual((meta["version"], meta["engine"], meta["input"]), (1, original, "empty"))
                        if example == "timeout":
                            self.assertGreaterEqual(meta["events"], 2)

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_recording_binds_only_consumed_input_and_checks_source_before_running(self):
        self.write(program('io::println("started"); let s = io::read_line(); io::println(text::byte_len(s));'))
        source = self.source.read_bytes()
        record = self.source.with_suffix(".salrec")
        secret = "연습으로 만든 값😀\r\n".encode()
        fixture = self.source.with_suffix(".txt")
        first = self.recorded("run", "--record", record, self.source, stdin=secret + b"unused tail")
        self.assertEqual(first.returncode, 0, first.stderr)
        self.assertEqual(json.loads(self.recorded("replay", record, "--info").stdout)["input"], "external")
        self.assertNotIn(secret, record.read_bytes())
        self.assertEqual(record.stat().st_mode & 0o777, 0o600)
        self.assertEqual((self.source.parent / "private state/salus/record.key").stat().st_mode & 0o777, 0o600)
        for data in (None, secret[:-1], b"x" + secret):
            if data is not None: fixture.write_bytes(data)
            args = [] if data is None else ["--input", fixture]
            bad = self.recorded("replay", record, *args, stdin=secret)
            self.assertEqual((bad.returncode, bad.stdout), (2, b""))
            self.assertNotIn(secret.rstrip(), bad.stderr)
        fixture.write_bytes(secret + b"different unused tail")
        self.source.unlink()
        moved = self.source.with_name("옮긴 파일.sal")
        moved.write_bytes(source)
        ok = self.recorded("replay", record, "--input", fixture, "--source", moved)
        self.assertEqual((ok.returncode, ok.stdout), (0, first.stdout))
        moved.write_bytes(b"invalid source")
        stale = self.recorded("replay", record, "--input", fixture, "--source", moved)
        self.assertEqual((stale.returncode, stale.stdout), (2, b""))
        self.assertIn(b"source has changed", stale.stderr)

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_recording_embeds_fixture_once_and_replays_panics_in_debugger(self):
        self.write(program('let s = io::read_line(); io::println(text::byte_len(s)); assert(false);'))
        for i, fixture_bytes in enumerate((b"", b"test fixture", b"test\x00fixture\n", b"\xff\n")):
            with self.subTest(input=i):
                record = self.source.with_name(f"embed-{i}.salrec")
                external = self.source.with_name(f"external-{i}.salrec")
                fixture = self.source.with_suffix(".in")
                fixture.write_bytes(fixture_bytes)
                first = self.recorded("run", "--record", record, "--embed-input", "--input", fixture, self.source)
                self.assertEqual(first.returncode, 1, first.stderr)
                self.assertIn(b"E_RUNTIME", first.stderr)
                self.recorded("run", "--record", external, "--input", fixture, self.source)
                fixture.unlink()
                self.assertEqual(record.stat().st_size - external.stat().st_size, len(fixture_bytes))
                self.assertEqual(json.loads(self.recorded("replay", record, "--info").stdout)["input"], "embedded")
                for engine in ("ast", "mir"):
                    again = self.recorded("replay", record, "--engine", engine, stdin=b"unrelated input")
                    self.assertEqual((again.returncode, again.stdout, again.stderr), (1, first.stdout, first.stderr))
                debug = self.recorded("replay", record, "--debug", stdin=b"continue\n")
                self.assertEqual((debug.returncode, debug.stdout), (1, first.stdout), debug.stderr)
                cancelled = self.recorded("replay", record, "--debug", stdin=b"quit\n")
                self.assertEqual(cancelled.returncode, 0, cancelled.stderr)

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_recording_rejects_tampering_unsafe_key_and_overwrite_before_execution(self):
        self.write(program('io::println("executed");'))
        record = self.source.with_suffix(".salrec")
        self.assertEqual(self.recorded("run", "--record", record, self.source).returncode, 0)
        original = record.read_bytes()
        dup = self.recorded("run", "--record", record, self.source)
        self.assertEqual((dup.returncode, dup.stdout, record.read_bytes()), (2, b"", original))
        link = self.source.with_name("alias.salrec")
        link.symlink_to(record)
        self.assertEqual(self.recorded("run", "--record", link, self.source).returncode, 2)
        for data in (original[:8], original[:-1], original + b"x",
                     original[:-1] + bytes([original[-1] ^ 1]), b"XX" + original[2:]):
            record.write_bytes(data)
            bad = self.recorded("replay", record)
            self.assertEqual((bad.returncode, bad.stdout), (2, b""))
        record.write_bytes(original)
        other_state = self.source.parent / "second state"
        self.assertEqual(self.recorded("run", "--record", self.source.with_name("other"), self.source,
                                       state=other_state).returncode, 0)
        wrong = self.recorded("replay", record, state=other_state)
        self.assertEqual((wrong.returncode, wrong.stdout), (2, b""))
        self.assertIn(b"authentication failed", wrong.stderr)
        key = self.source.parent / "private state/salus/record.key"
        key.chmod(0o644)
        self.assertEqual(self.recorded("replay", record).returncode, 2)
        key.chmod(0o600)
        self.write("module broken; fn main() { unknown(); }")
        invalid = self.source.with_name("invalid.salrec")
        self.assertEqual(self.recorded("run", "--record", invalid, self.source).returncode, 1)
        self.assertFalse(invalid.exists())
        for flags in (["--embed-input"], ["--record", invalid, "--explore-schedules"],
                      ["--record", invalid, "--schedule-path", "v1"]):
            self.assertEqual(self.recorded("run", *flags, self.source).returncode, 2)

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_recording_accepts_interactive_input_without_waiting_for_terminal_eof(self):
        import select
        self.write(program('io::println("ready"); let s = io::read_line(); io::println(text::byte_len(s));'))
        record = self.source.with_suffix(".salrec")
        env = dict(os.environ, XDG_STATE_HOME=str(self.source.parent / "private state"))
        with subprocess.Popen([BINARY, "run", "--record", record, self.source], env=env,
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
            try:
                self.assertTrue(select.select([child.stdout], [], [], 5)[0], "program did not prompt")
                self.assertEqual(child.stdout.readline(), b"ready\n")
                child.stdin.write(b"abc\n")
                child.stdin.flush()
                self.assertEqual(child.wait(timeout=5), 0)
                self.assertEqual(child.stdout.read(), b"4\n")
            finally:
                if child.poll() is None: child.kill()
        self.assertEqual(json.loads(self.recorded("replay", record, "--info").stdout)["input"], "external")

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_recording_enforces_authenticated_schedule_and_outcome(self):
        # v1 픽스처를 컴파일러의 작성기와 독립적으로 만든다. 키는 테스트가 소유한다.
        import ctypes
        import struct
        source = ROOT / "examples/atomic.sal"
        record = self.source.with_suffix(".salrec")
        self.assertEqual(self.recorded("run", "--record", record, source).returncode, 0)
        key = (self.source.parent / "private state/salus/record.key").read_bytes()
        shared = self.source.with_suffix(".so")
        c = ROOT / "compiler/prototype/third_party/monocypher/monocypher.c"
        subprocess.run(["cc", "-std=c99", "-shared", "-fPIC", c, "-o", shared], check=True, capture_output=True)
        lock = ctypes.CDLL(str(shared)).crypto_aead_lock
        ptr, size = ctypes.c_void_p, ctypes.c_size_t
        lock.argtypes = [ptr, ptr, ptr, ptr, ptr, size, ptr, size]
        lock.restype = None
        def field(data): return struct.pack("<I", len(data)) + data
        def seal(source, events, result, external=0):
            sha = hashlib.sha256(source.read_bytes()).hexdigest().encode()
            inp = hashlib.sha256(b"salus-replay-input-v1\n" + sha).hexdigest().encode()
            plain = field(os.fsencode(source)) + field(b"v1." + sha + b"." + inp) + struct.pack("<BI", 0, 0)
            plain += struct.pack("<BiI", 1, result, len(events))
            plain += b"".join(struct.pack("<BQQ", *e) for e in events) + struct.pack("<I", external)
            nonce = os.urandom(24)
            ciphertext = ctypes.create_string_buffer(len(plain))
            mac = ctypes.create_string_buffer(16)
            lock(ciphertext, mac, key, nonce, b"SALREC01", 8, plain, len(plain))
            record.write_bytes(b"SALREC01" + nonce + mac.raw + ciphertext.raw)

        # 두 태스크 모두 실행 가능하다. 기본 정책에서도 두 번째를 선택하면 반환값이 바뀐다.
        for task, result in ((1, 1), (2, 0)):
            seal(source, [(0, task, 2)], result)
            for engine in ("ast", "mir"):
                again = self.recorded("replay", record, "--engine", engine, "--trace-result")
                self.assertEqual((again.returncode, again.stderr), (0, f"result i32:{result}\n".encode()))
        for events, result, external in (([], 1, 0), ([(0, 1, 3)], 1, 0), ([(0, 77, 2)], 1, 0),
                                        ([(0, 1, 2), (0, 2, 2)], 1, 0), ([(1, 3, 0)], 1, 0),
                                        ([(0, 1, 2)], 0, 0), ([(0, 1, 2)], 1, 1)):
            seal(source, events, result, external)
            self.assertEqual(self.recorded("replay", record).returncode, 2)
        self.write("module test; async fn main() -> i32 { time::sleep_until(3).await; 7 }")
        for tick, code in ((3, 0), (4, 2)):
            seal(self.source, [(1, tick, 0)], 7)
            self.assertEqual(self.recorded("replay", record).returncode, code)

    # ----- 연결한 프로그램의 v2 실행 기록 ------------------------------------------------------------

    def key_state(self, key=FIXTURE_KEY):
        """테스트가 소유한 키를 컴파일러가 요구하는 권한으로 둔 상태 디렉터리다."""
        state = self.source.parent / "fixture state"
        (state / "salus").mkdir(parents=True, mode=0o700, exist_ok=True)
        (state / "salus").chmod(0o700)
        (state / "salus/record.key").write_bytes(key)
        (state / "salus/record.key").chmod(0o600)
        return state

    def aead(self):
        """Monocypher의 AEAD로 기록을 봉인·개봉한다. 머리 8바이트가 연관 데이터다."""
        import ctypes
        shared = self.source.with_name("monocypher.so")
        if not shared.exists():
            c = ROOT / "compiler/prototype/third_party/monocypher/monocypher.c"
            subprocess.run(["cc", "-std=c99", "-shared", "-fPIC", c, "-o", shared], check=True, capture_output=True)
        lib = ctypes.CDLL(str(shared))
        ptr, size = ctypes.c_void_p, ctypes.c_size_t
        for name, result in (("crypto_aead_lock", None), ("crypto_aead_unlock", ctypes.c_int)):
            getattr(lib, name).argtypes = [ptr, ptr, ptr, ptr, ptr, size, ptr, size]
            getattr(lib, name).restype = result

        def seal(path, header, plain, key=FIXTURE_KEY):
            nonce = os.urandom(24)
            cipher, mac = ctypes.create_string_buffer(max(len(plain), 1)), ctypes.create_string_buffer(16)
            lib.crypto_aead_lock(cipher, mac, key, nonce, header, len(header), plain, len(plain))
            path.write_bytes(header + nonce + mac.raw + cipher.raw[:len(plain)])
            path.chmod(0o600)

        def unseal(path, key=FIXTURE_KEY):
            data = path.read_bytes()
            header, nonce, mac, cipher = data[:8], data[8:32], data[32:48], data[48:]
            plain = ctypes.create_string_buffer(max(len(cipher), 1))
            self.assertEqual(lib.crypto_aead_unlock(plain, mac, key, nonce, header, 8, cipher, len(cipher)), 0)
            return header, plain.raw[:len(cipher)]
        return seal, unseal

    def linked_tree(self, where):
        """회귀 자료 linked/(시작 소스 app.sal과 다이아몬드 import)를 where에 복사한다."""
        shutil.copytree(RECORDING_CASES / "linked", where)
        return where / "app.sal"

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_actual_v1_and_v2_recordings_keep_their_format_after_moving_the_sources(self):
        state = self.key_state()
        seal, unseal = self.aead()
        records = self.source.parent / "records"
        shutil.copytree(RECORDING_CASES, records, ignore=shutil.ignore_patterns("linked"))
        # 변경 전 컴파일러가 만든 v1 기록이다. 평문은 이전 판의 필드 그대로다.
        single = records / "single.sal"
        header, plain = unseal(records / "single-v1.salrec")
        path = plain[4:4 + struct.unpack_from("<I", plain)[0]]
        self.assertEqual(header, b"SALREC01")
        self.assertEqual(plain, record_payload(os.fsdecode(path), [single.read_bytes()], b"abc\n", embed=True,
                                               outcome=struct.pack("<BII", 2, 7, 5), events=[(1, 2, 0)]))
        info = self.recorded("replay", records / "single-v1.salrec", "--info", state=state)
        self.assertEqual(json.loads(info.stdout), {"version": 1, "engine": "ast", "input": "embedded", "events": 1})
        for engine in ("ast", "mir"):
            again = self.recorded("replay", records / "single-v1.salrec", "--engine", engine, "--source", single,
                                  state=state)
            self.assertEqual((again.returncode, again.stdout, again.stderr),
                             (1, b"read 3\n", os.fsencode(f"{single}:7:5: [E_RUNTIME] assertion failed\n")))
        # v1 기록은 계속 디버거에서 재생한다.
        debug = self.recorded("replay", records / "single-v1.salrec", "--debug", "--source", single,
                              stdin=b"continue\n", state=state)
        self.assertEqual((debug.returncode, debug.stdout), (1, b"read 3\n"), debug.stderr)

        # v2 기록은 기록한 위치가 아닌 곳으로 옮긴 같은 트리에서 재생한다. 진단은 실제로 읽은 경로를 쓴다.
        moved = self.source.parent / "옮긴 병동 트리"
        app = self.linked_tree(moved)
        texts, sources = linked_sources(moved)
        header, plain = unseal(records / "linked-v2.salrec")
        path = plain[4:4 + struct.unpack_from("<I", plain)[0]]
        self.assertEqual(header, b"SALREC02")
        self.assertTrue(path.endswith(b"/linked/app.sal"), path)
        self.assertEqual(plain, record_payload(os.fsdecode(path), texts, b"four\n", sources=sources, flags=4, embed=True,
                                               outcome=struct.pack("<BIII", 2, 1, 4, 21), events=[(1, 3, 0)]))
        for name in (b"ward.left", b"ward.base", b"ward/", b"module", b"four", b"/linked/"):
            self.assertNotIn(name, (records / "linked-v2.salrec").read_bytes())
        info = self.recorded("replay", records / "linked-v2.salrec", "--info", state=state)
        self.assertEqual((info.returncode, json.loads(info.stdout)),
                         (0, {"version": 2, "engine": "mir", "input": "embedded", "events": 1, "sources": 4,
                              "debugger": False}))
        left = moved / "ward/left.sal"
        for engine in ("ast", "mir", None):
            args = ["--engine", engine] if engine else []
            again = self.recorded("replay", records / "linked-v2.salrec", *args, "--source", app, state=state)
            self.assertEqual((again.returncode, again.stdout, again.stderr),
                             (1, b"read 4\n", os.fsencode(f"audit:read 4\n{left}:4:21: [E_RUNTIME] i32 division by zero\n")))
        # ward.left와 ward.right는 같은 행·열에서 실패한다. 파일 번호만 바꾼 기록은 다른 결과로 거부한다.
        other = records / "right.salrec"
        seal(other, b"SALREC02", plain.replace(struct.pack("<BIII", 2, 1, 4, 21), struct.pack("<BIII", 2, 3, 4, 21)))
        swapped = self.recorded("replay", other, "--source", app, state=state)
        self.assertEqual(swapped.returncode, 2)
        self.assertIn(b"outcome differs from the recording", swapped.stderr)

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_linked_recordings_replay_success_and_panics_across_engines(self):
        app = self.linked_tree(self.source.parent / "linked")
        fixture = self.source.with_name("consumed.txt")
        for data, panic in ((b"synthetic-long\n", None), (b"synthetic\n", "right"), (b"four\n", "left")):
            for original, other in (("ast", "mir"), ("mir", "ast")):
                with self.subTest(data=data, engine=original):
                    record = self.source.with_name(f"{panic}-{original}.salrec")
                    args = ["--engine", original, "--trace-result", "--trace-tasks"]
                    baseline = self.recorded("run", *args, app, stdin=data + b"unused tail")
                    first = self.recorded("run", "--record", record, *args, app, stdin=data + b"unused tail")
                    self.assertEqual((first.returncode, first.stdout, first.stderr),
                                     (baseline.returncode, baseline.stdout, baseline.stderr))
                    self.assertEqual(first.returncode, 1 if panic else 0)
                    if panic:
                        where = os.fsencode(f"{app.parent / 'ward' / panic}.sal:4:21: [E_RUNTIME] ")
                        self.assertIn(where, first.stderr)
                    self.assertEqual(record.read_bytes()[:8], b"SALREC02")
                    self.assertEqual(record.stat().st_mode & 0o777, 0o600)
                    meta = json.loads(self.recorded("replay", record, "--info").stdout)
                    self.assertEqual(meta, {"version": 2, "engine": original, "input": "external", "events": 1,
                                            "sources": 4, "debugger": False})
                    missing = self.recorded("replay", record, "--engine", other)
                    self.assertEqual((missing.returncode, missing.stdout), (2, b""))
                    self.assertIn(b"--input FILE", missing.stderr)
                    fixture.write_bytes(data + b"a different unused tail")
                    for engine in (["--engine", other], []):
                        again = self.recorded("replay", record, *engine, "--input", fixture, "--trace-result",
                                              "--trace-tasks")
                        self.assertEqual((again.returncode, again.stdout, again.stderr),
                                         (baseline.returncode, baseline.stdout, baseline.stderr))
                    fixture.write_bytes(b"x" + data)
                    changed = self.recorded("replay", record, "--input", fixture)
                    self.assertEqual((changed.returncode, changed.stdout, changed.stderr),
                                     (2, b"", b"salus: replay input has changed\n"))

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_linked_replay_refuses_edited_or_missing_modules_before_any_effect(self):
        app = self.linked_tree(self.source.parent / "linked")
        ward = app.parent / "ward"
        record = self.source.with_name("diamond.salrec")
        first = self.recorded("run", "--record", record, "--embed-input", app, stdin=b"synthetic-long\n")
        self.assertEqual((first.returncode, first.stdout), (0, b"read 14\n20\n40\n"), first.stderr)
        base, left, right = (ward / n for n in ("base.sal", "left.sal", "right.sal"))
        originals = {path: path.read_bytes() for path in (app, base, left, right)}

        def restore():
            if (app.parent / "moved ward").exists():
                (app.parent / "moved ward").rename(ward)
            for path, data in originals.items():
                path.write_bytes(data)
        mutations = {
            "transitive edit": lambda: base.write_bytes(originals[base].replace(b"n * 2", b"n * 3")),
            "comment only": lambda: left.write_bytes(originals[left] + b"// edited\n"),
            "root edit": lambda: app.write_bytes(originals[app] + b"\n"),
            "removed transitive": base.unlink,
            "newly invalid": lambda: base.write_bytes(b"module ward.base;\nexport fn scale(\n"),
            "module renamed": lambda: (left.write_bytes(originals[right]), right.write_bytes(originals[left])),
            "directory moved": lambda: ward.rename(app.parent / "moved ward"),
        }
        for label, mutate in mutations.items():
            mutate()
            for engine in ("ast", "mir"):
                with self.subTest(label=label, engine=engine):
                    refused = self.recorded("replay", record, "--engine", engine, "--trace-tasks")
                    self.assertEqual((refused.returncode, refused.stdout, refused.stderr),
                                     (2, b"", b"salus: replay source has changed\n"))
            restore()
        # 가져오지 않은 파일은 로더가 읽지 않으므로 기록의 프로그램을 바꾸지 않는다.
        (ward / "unused.sal").write_text("module ward.unused;\nthis is not Salus\n", encoding="utf-8")
        again = self.recorded("replay", record)
        self.assertEqual((again.returncode, again.stdout, again.stderr), (0, first.stdout, first.stderr))

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_linked_recording_from_a_nested_project_replays_a_moved_and_renamed_entry(self):
        project = self.source.parent / "project"
        app = self.linked_tree(project / "src")
        manifest = project / "병동.salproj"
        manifest.write_text('entry "src/app.sal";\nchecks "src";\n', encoding="utf-8")
        record = self.source.with_name("project.salrec")
        first = self.recorded("run", "--record", record, "--embed-input", manifest, stdin=b"synthetic\n")
        left_dir = project / "src/ward"
        self.assertEqual((first.returncode, first.stdout), (1, b"read 9\n40\n"))
        self.assertEqual(first.stderr, os.fsencode(f"audit:read 9\n{left_dir}/right.sal:4:21: [E_RUNTIME] "
                                                   "i32 division by zero\n"))
        for args in ([], ["--source", manifest], ["--source", app]):
            again = self.recorded("replay", record, *args)
            self.assertEqual((again.returncode, again.stdout, again.stderr), (1, first.stdout, first.stderr))
        moved = self.source.parent / "다른 위치/project copy"
        moved.parent.mkdir()
        project.rename(moved)
        renamed = moved / "src/renamed entry.sal"
        (moved / "src/app.sal").rename(renamed)
        (moved / "병동.salproj").write_text('entry "src/renamed entry.sal";\n', encoding="utf-8")
        lost = self.recorded("replay", record)
        self.assertEqual((lost.returncode, lost.stdout), (2, b""))
        self.assertIn(b"use --source FILE", lost.stderr)
        expected = os.fsencode(f"audit:read 9\n{moved}/src/ward/right.sal:4:21: [E_RUNTIME] i32 division by zero\n")
        for source in (renamed, moved / "병동.salproj"):
            again = self.recorded("replay", record, "--engine", "mir", "--source", source)
            self.assertEqual((again.returncode, again.stdout, again.stderr), (1, first.stdout, expected))

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_linked_recording_keeps_schedules_clock_and_input_modes(self):
        root = self.source.parent
        self.modules({"care/counter.sal": "module care.counter;\nfn increment(cell: AtomicI32) {\n"
                      "    let previous = cell.load();\n    cell.store(previous + 1);\n}\n"
                      "export async fn update(cell: AtomicI32) {\n    increment(cell);\n}\n"})
        self.write("module race;\nimport care.counter;\nexport async fn main() -> i32 {\n"
                   "    let cell = AtomicI32::new(0);\n    task::scope(async |s| {\n"
                   "        s.spawn(counter::update(cell));\n        s.spawn(counter::update(cell));\n    }).await;\n"
                   "    time::sleep_until(2).await;\n    cell.load()\n}\n")
        for policy in ("receiver-first", "sender-first", "deadline-first", "store-first", "load-first"):
            for original, other in (("ast", "mir"), ("mir", "ast")):
                with self.subTest(policy=policy, engine=original):
                    record = root / f"{policy}-{original}.salrec"
                    args = ["--engine", original, "--schedule", policy, "--trace-tasks", "--trace-result"]
                    baseline = self.recorded("run", *args, self.source)
                    first = self.recorded("run", "--record", record, *args, self.source, stdin=b"never read")
                    self.assertEqual((first.returncode, first.stdout, first.stderr),
                                     (0, baseline.stdout, baseline.stderr))
                    meta = json.loads(self.recorded("replay", record, "--info").stdout)
                    self.assertEqual((meta["version"], meta["input"], meta["sources"]), (2, "empty", 2))
                    self.assertGreaterEqual(meta["events"], 2)  # 태스크 배정과 가상 시계다.
                    again = self.recorded("replay", record, "--engine", other, "--trace-tasks", "--trace-result")
                    self.assertEqual((again.returncode, again.stdout, again.stderr), (0, b"", baseline.stderr))
        # 포함한 입력은 기록에 원문 한 번, 외부 입력은 해시만 남는다. 어느 쪽도 원문이 평문으로 보이지 않는다.
        app = self.linked_tree(root / "linked")
        secret = "합성 입력 값😀".encode() + b"\n"
        fixture = root / "fixture.in"
        fixture.write_bytes(secret)
        embedded, external = root / "embedded.salrec", root / "external.salrec"
        for record, extra in ((embedded, ["--embed-input"]), (external, [])):
            made = self.recorded("run", "--record", record, *extra, "--input", fixture, app)
            self.assertEqual(made.returncode, 0, made.stderr)  # 21바이트 입력이므로 두 모듈 모두 0으로 나누지 않는다.
            self.assertNotIn(secret.rstrip(), record.read_bytes())
        self.assertEqual(embedded.stat().st_size - external.stat().st_size, len(secret))
        self.assertEqual(json.loads(self.recorded("replay", embedded, "--info").stdout)["input"], "embedded")
        self.assertEqual(json.loads(self.recorded("replay", external, "--info").stdout)["input"], "external")
        fixture.unlink()
        plain = self.recorded("run", app, stdin=secret)
        for record, args in ((embedded, []), (external, ["--input", root / "again.in"])):
            (root / "again.in").write_bytes(secret)
            again = self.recorded("replay", record, *args, stdin=b"unrelated terminal input")
            self.assertEqual((again.returncode, again.stdout, again.stderr), (plain.returncode, plain.stdout, plain.stderr))

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_linked_recording_traces_mir_hits_and_rejects_ambiguous_options(self):
        root = self.source.parent
        app = self.linked_tree(root / "linked")
        fixture = root / "input.txt"
        fixture.write_bytes(b"synthetic-long\n")
        baseline = self.recorded("run", "--engine", "mir", "--trace-mir", "--input", fixture, app)
        hits, other = self.linked_hits(baseline.stderr.decode())
        self.assertEqual(other, ["audit:read 14"])
        self.assertEqual({path for _, _, path, _, _ in hits}, {str(app.parent / f) for _, f in LINKED_ORDER})
        mir_record, ast_record = root / "mir.salrec", root / "ast.salrec"
        first = self.recorded("run", "--record", mir_record, "--engine", "mir", "--trace-mir", "--input", fixture, app)
        self.assertEqual((first.returncode, first.stdout, first.stderr), (0, baseline.stdout, baseline.stderr))
        self.assertEqual(self.recorded("run", "--record", ast_record, "--input", fixture, app).returncode, 0)
        for record, engine in ((mir_record, []), (ast_record, ["--engine", "mir"])):
            again = self.recorded("replay", record, *engine, "--trace-mir", "--input", fixture)
            self.assertEqual((again.returncode, again.stdout, again.stderr), (0, baseline.stdout, baseline.stderr))
        # 옮긴 트리에서는 적중 줄의 경로도 실제로 읽은 파일이다.
        moved = root / "moved"
        app.parent.rename(moved)
        again = self.recorded("replay", mir_record, "--trace-mir", "--input", fixture, "--source", moved / "app.sal")
        hits, _ = self.linked_hits(again.stderr.decode())
        self.assertEqual({path for _, _, path, _, _ in hits}, {str(moved / f) for _, f in LINKED_ORDER})
        moved.rename(app.parent)
        # AST 재생의 --trace-mir와 섞어 쓸 수 없는 옵션은 기록을 열기 전이나 실행 전에 사용법 오류다.
        for args in ((ast_record, "--trace-mir"), (mir_record, "--engine", "ast", "--trace-mir"),
                     (mir_record, "--trace-mir", "--trace-mir"), (mir_record, "--info", "--trace-mir"),
                     (mir_record, "--editor")):
            with self.subTest(args=args):
                bad = self.recorded("replay", *args, "--input", fixture)
                self.assertEqual((bad.returncode, bad.stdout), (2, b""))
                self.assertIn(b"usage:", bad.stderr)
        # 단일 소스 v1 기록도 MIR 재생에서 적중을 쓴다.
        self.write(program("io::println(1 + 2);"))
        single = root / "single.salrec"
        self.assertEqual(self.recorded("run", "--record", single, "--engine", "mir", self.source).returncode, 0)
        self.assertEqual(single.read_bytes()[:8], b"SALREC01")
        expected = self.recorded("run", "--engine", "mir", "--trace-mir", self.source)
        replayed = self.recorded("replay", single, "--trace-mir")
        self.assertEqual((replayed.returncode, replayed.stdout, replayed.stderr), (0, b"3\n", expected.stderr))
        # 기록하는 여러 파일 디버그 세션의 --trace-mir도 디버거 없는 실행과 같은 적중 줄을 쓰고, 그 기록은 같은 적중으로 재생한다.
        # 탐색·경로 재현과 함께 쓰거나 --embed-input만 주면 기록 파일·키·프롬프트를 만들기 전에 사용법 오류다.
        fresh = root / "fresh state"
        target = root / "debug.salrec"
        for args in (("--record", target, "--schedule-path", "v1"), ("--embed-input",), ("--explore-schedules", "--record", target),
                     ("--record", target, "--schedule-path", "v1", "--expect-replay", "v1." + "0" * 64 + "." + "1" * 64)):
            with self.subTest(args=args):
                refused = self.recorded("debug", *args, "--input", fixture, app, stdin=b"continue\n", state=fresh)
                self.assertEqual((refused.returncode, refused.stdout), (2, b""))
                self.assertIn(b"usage:", refused.stderr)
                self.assertNotIn(b"(salus)", refused.stderr)
        self.assertFalse(target.exists())
        self.assertFalse(fresh.exists())
        session = root / "session.salrec"
        debugged = self.recorded("debug", "--record", session, "--trace-mir", "--input", fixture, app, stdin=b"c\n")
        self.assertEqual((debugged.returncode, debugged.stdout), (0, baseline.stdout), debugged.stderr)
        self.assertEqual(self.linked_hits(debugged.stderr.decode().replace("(salus) ", ""))[0],
                         self.linked_hits(baseline.stderr.decode())[0])
        again = self.recorded("replay", session, "--trace-mir", "--input", fixture)
        self.assertEqual((again.returncode, again.stdout, again.stderr), (0, baseline.stdout, baseline.stderr))
        # 저장한 v2 기록은 읽기 전용 디버거로 재생한다. 디버거의 --trace-mir도 디버거 없는 재생과 같은 적중 줄이다.
        for record in (mir_record, ast_record):
            with self.subTest(debug=record.name):
                debugged = self.recorded("replay", record, "--debug", "--trace-mir", "--input", fixture, stdin=b"c\n")
                self.assertEqual((debugged.returncode, debugged.stdout), (0, baseline.stdout), debugged.stderr)
                hits, other = self.linked_hits(debugged.stderr.decode().replace("(salus) ", ""))
                self.assertEqual(hits, self.linked_hits(baseline.stderr.decode())[0])
                self.assertEqual(other[1:], ["audit:read 14", "[program finished]"])
        # 탐색과 경로 재현은 기록과 함께 쓰지 않는다(이전과 같다).
        for flags in (["--explore-schedules"], ["--schedule-path", "v1"]):
            self.assertEqual(self.recorded("run", "--record", target, *flags, app).returncode, 2)
        self.assertFalse(target.exists())

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_linked_recording_rejects_malformed_manifests_and_foreign_envelopes(self):
        state = self.key_state()
        seal, _ = self.aead()
        app = self.linked_tree(self.source.parent / "linked")
        texts, sources = linked_sources(app.parent)
        record = self.source.with_name("crafted.salrec")
        ok = dict(flags=4, embed=True, events=[(1, 3, 0)], outcome=struct.pack("<Bi", 1, 14))

        def replay(header, plain):
            seal(record, header, plain)
            return self.recorded("replay", record, state=state)
        good = replay(b"SALREC02", record_payload(app, texts, b"synthetic-long\n", sources=sources, **ok))
        self.assertEqual((good.returncode, good.stdout, good.stderr), (0, b"read 14\n20\n40\n", b"audit:read 14\n"))
        digest = sources[1][1]
        bad_sources = {
            "no entry": sources[1:2], "entry only": sources[:1], "named entry": [(b"app", sources[0][1])] + sources[1:],
            "duplicate": sources + [sources[1]], "uppercase digest": sources[:1] + [(b"ward.left", digest.upper())] + sources[2:],
        }
        for name in (b"", b"std.io", b"med.dose", b"ward..left", b"ward/left", b"../ward", b"ward.left\x00",
                     b"1ward", b"ward.", b".ward", b"ward-left", b"a" * 4097, "병동".encode()):
            bad_sources[repr(name[:12])] = sources[:1] + [(name, digest)] + sources[2:]
        for label, rows in bad_sources.items():
            with self.subTest(label=label):
                bad = replay(b"SALREC02", record_payload(app, texts, b"synthetic-long\n", sources=rows, **ok))
                self.assertEqual((bad.returncode, bad.stdout, bad.stderr),
                                 (2, b"", b"salus: invalid or unsupported recording\n"))
        valid = record_payload(app, texts, b"synthetic-long\n", sources=sources, **ok)
        head = valid.index(struct.pack("<I", 4) + record_field(b""))
        for label, plain in {
                "count beyond the bytes": valid[:head] + struct.pack("<I", 1024) + valid[head + 4:],
                "count beyond the limit": valid[:head] + struct.pack("<I", 1025) + valid[head + 4:],
                "huge count": valid[:head] + struct.pack("<I", 0xFFFFFFFF) + valid[head + 4:],
                "huge name": valid[:head + 4] + struct.pack("<I", 0xFFFFFFF0) + valid[head + 8:],
                "failure file out of range": record_payload(app, texts, b"four\n", sources=sources, flags=4,
                                                           embed=True, outcome=struct.pack("<BIII", 2, 4, 4, 21)),
                "zero failure line": record_payload(app, texts, b"four\n", sources=sources, flags=4, embed=True,
                                                   outcome=struct.pack("<BIII", 2, 1, 0, 21)),
                "huge failure line": record_payload(app, texts, b"four\n", sources=sources, flags=4, embed=True,
                                                   outcome=struct.pack("<BIII", 2, 1, 2 ** 31, 21)),
                "reload flag": record_payload(app, texts, b"synthetic-long\n", sources=sources, **{**ok, "flags": 4 | 16}),
                "interrupted flag": record_payload(app, texts, b"synthetic-long\n", sources=sources,
                                                  **{**ok, "flags": 4 | 32}),
                "trailing byte": valid + b"\0", "truncated": valid[:-1],
                "reserved count": valid[:-4] + struct.pack("<I", 1)}.items():
            with self.subTest(label=label):
                bad = replay(b"SALREC02", plain)
                self.assertEqual((bad.returncode, bad.stdout, bad.stderr),
                                 (2, b"", b"salus: invalid or unsupported recording\n"))
        # 각 판의 머리는 그 판의 페이로드만 받는다. 정상 형식의 v1 평문을 v2 머리로 봉인해도 거부한다.
        single = self.source
        self.write(program("io::println(5);"))
        v1 = record_payload(single, [single.read_bytes()], outcome=struct.pack("<B", 0))
        self.assertEqual(replay(b"SALREC01", v1).stdout, b"5\n")
        for header, plain in ((b"SALREC01", valid), (b"SALREC02", v1), (b"SALREC03", valid)):
            bad = replay(header, plain)
            self.assertEqual((bad.returncode, bad.stdout, bad.stderr), (2, b"", b"salus: invalid or unsupported recording\n"))
        # 형식은 맞지만 로더가 읽은 목록과 다른 기록(순서를 바꾼 목록)은 바뀐 소스로 거부한다.
        reordered = record_payload(app, texts, b"synthetic-long\n", sources=[sources[0], sources[3], sources[2], sources[1]], **ok)
        bad = replay(b"SALREC02", reordered)
        self.assertEqual((bad.returncode, bad.stdout, bad.stderr), (2, b"", b"salus: replay source has changed\n"))
        # 실제 봉투의 머리만 바꾸거나 다른 키로 열면 인증 단계에서 거부한다.
        actual = self.source.with_name("actual.salrec")
        self.assertEqual(self.recorded("run", "--record", actual, "--embed-input", app, stdin=b"synthetic-long\n",
                                       state=state).returncode, 0)
        data = actual.read_bytes()
        for forged, message in ((b"SALREC01" + data[8:], b"authentication failed"),
                                (data[:-1] + bytes([data[-1] ^ 1]), b"authentication failed"),
                                (data[:60], b"authentication failed"), (data[:40], b"cannot read a valid recording")):
            record.write_bytes(forged)
            bad = self.recorded("replay", record, state=state)
            self.assertEqual((bad.returncode, bad.stdout), (2, b""))
            self.assertIn(message, bad.stderr)
        wrong = self.recorded("replay", actual, state=self.source.parent / "other state")
        self.assertEqual((wrong.returncode, wrong.stdout), (2, b""))
        # --info는 소스·입력 없이도 같은 메타데이터만 보여 준다. 경로와 모듈 이름은 없다.
        shutil.rmtree(app.parent)
        info = self.recorded("replay", actual, "--info", state=state)
        self.assertEqual(json.loads(info.stdout), {"version": 2, "engine": "ast", "input": "embedded", "events": 1,
                                                   "sources": 4, "debugger": False})

    # ----- 저장한 v2 기록의 읽기 전용 디버거 재생(replay --debug) -----------------------------------------

    @staticmethod
    def linked_banner(app, lines=11, files=4):
        return (f"Salus debugger: {app}, {lines} executable lines in {files} linked source files (type 'sources'). "
                "Type 'help' for commands; 'c' starts the program.\n")

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_checked_in_v2_recording_replays_read_only_in_the_debugger_from_a_moved_tree(self):
        state = self.key_state()
        seal, unseal = self.aead()
        records = self.source.parent / "records"
        shutil.copytree(RECORDING_CASES, records, ignore=shutil.ignore_patterns("linked"))
        fixture = records / "linked-v2.salrec"
        original, stamp = fixture.read_bytes(), fixture.stat().st_mtime_ns
        _, plain = unseal(fixture)
        recorded_path = plain[4:4 + struct.unpack_from("<I", plain)[0]]
        # 두 메타데이터 질의는 소스 트리·입력 파일 없이 기록만 인증해 읽는다. 협상하지 않은 --info는 이전 판의 바이트다.
        legacy = self.recorded("replay", fixture, "--info", state=state)
        self.assertEqual((legacy.returncode, legacy.stdout, legacy.stderr),
                         (0, b'{"version":2,"engine":"mir","input":"embedded","events":1,"sources":4,"debugger":false}\n', b""))
        for args in (("--info", "--debug-sources", "1"), ("--debug-sources", "1", "--info")):
            negotiated = self.recorded("replay", fixture, *args, state=state)
            self.assertEqual((negotiated.returncode, negotiated.stdout, negotiated.stderr),
                             (0, legacy.stdout.replace(b'"debugger":false', b'"debugger":true'), b""))
        single = records / "single-v1.salrec"
        v1 = self.recorded("replay", single, "--info", state=state)
        self.assertEqual(self.recorded("replay", single, "--info", "--debug-sources", "1", state=state).stdout, v1.stdout)
        self.assertEqual(v1.stdout, b'{"version":1,"engine":"ast","input":"embedded","events":1}\n')
        # 재생할 수 있는 기록의 요약(--summary)은 협상 질의와 바이트가 같다.
        for args in (("--info", "--debug-sources", "1", "--summary"), ("--summary", "--debug-sources", "1", "--info")):
            for record, expected in ((fixture, negotiated.stdout), (single, v1.stdout)):
                brief = self.recorded("replay", record, *args, state=state)
                self.assertEqual((brief.returncode, brief.stdout, brief.stderr), (0, expected, b""))

        moved = self.source.parent / "옮긴 병동 트리"
        app = self.linked_tree(moved)
        left, right = moved / "ward/left.sal", moved / "ward/right.sal"
        # ward.left와 ward.right는 같은 4행 열에서 0으로 나눈다. 왼쪽 규칙만 멈추고 패닉은 왼쪽 파일에서 난다.
        debug = self.recorded("replay", fixture, "--debug", "--source", app, state=state,
                              stdin=b"sources\nb 1:4\nb 3:4\npanic on\nc\nbt\nlocals\nreload\nc\nc\n")
        self.assertEqual((debug.returncode, debug.stdout), (1, b"read 4\n"), debug.stderr)
        text = debug.stderr.decode().replace("(salus) ", "")
        self.assertTrue(text.startswith(self.linked_banner(app)), text)
        for expected in [f"0 {app} (entry)\n1 {left} (module ward.left)\n2 {moved / 'ward/base.sal'} (module ward.base)\n"
                         f"3 {right} (module ward.right)\n",
                         f"breakpoint at {left}:4\nbreakpoint at {right}:4\n",
                         f"[breakpoint] ward.left::dose at {left}:4:5 (task 1, frame 2)\n"
                         f"#0 ward.left::dose at {left}:4:5 (frame 2)\n#1 main at {app}:10:5 (frame 1)\n  n: i32 = 0\n",
                         "this replay debugs the recorded linked files as a fixed, read-only snapshot and cannot reload; "
                         "debug edited modules with salus debug, then save a new run with salus run --record\n",
                         f"[panic] [E_RUNTIME] division ward.left::dose at {left}:4:21 (task 1, frame 2)\n"]:
            self.assertIn(expected, text)
        self.assertTrue(text.endswith(f"{left}:4:21: [E_RUNTIME] i32 division by zero\n"), text)
        self.assertEqual(text.count("[breakpoint]"), 1)
        self.assertNotIn("[program finished]", text)
        self.assertNotIn(recorded_path, debug.stderr)
        self.assertNotIn(b"four", debug.stdout + debug.stderr)  # 포함한 입력 원문은 문자열로 가린다.
        # 파일 번호만 3(ward.right)으로 바꾼 기록은 행·열이 같아도 다른 결과다. 실행한 뒤 거부하므로 완료를 알리지 않는다.
        swapped = records / "right.salrec"
        seal(swapped, b"SALREC02", plain.replace(struct.pack("<BIII", 2, 1, 4, 21), struct.pack("<BIII", 2, 3, 4, 21)))
        diverged = self.recorded("replay", swapped, "--debug", "--source", app, stdin=b"panic on\nc\nc\n", state=state)
        self.assertEqual((diverged.returncode, diverged.stdout), (2, b"read 4\n"), diverged.stderr)
        self.assertTrue(diverged.stderr.endswith(b"salus: replay input consumption or outcome differs from the recording\n"))
        self.assertIn(os.fsencode(f"[panic] [E_RUNTIME] division ward.left::dose at {left}:4:21"), diverged.stderr)
        self.assertNotIn(os.fsencode(f"{left}:4:21: [E_RUNTIME]"), diverged.stderr)
        self.assertNotIn(b"[program finished]", diverged.stderr)
        # 첫 프롬프트의 q·EOF와 실행 중의 q는 남은 기록을 확인했다고 하지 않고 0으로 끝난다. 기록은 바뀌지 않는다.
        for commands, out, ending in ((b"q\n", b"", "[session ended]\n"), (b"", b"", "[session ended]\n"),
                                      (b"b 1:4\nc\nq\n", b"read 4\n", "[session ended; program stopped]\n"),
                                      (b"b 1:4\nc\n", b"read 4\n", "[session ended; program stopped]\n")):
            with self.subTest(commands=commands):
                stopped = self.recorded("replay", fixture, "--debug", "--source", app, stdin=commands, state=state)
                self.assertEqual((stopped.returncode, stopped.stdout), (0, out), stopped.stderr)
                self.assertTrue(stopped.stderr.decode().endswith(ending), stopped.stderr)
                self.assertNotIn(b"E_RUNTIME", stopped.stderr)
        again = self.recorded("replay", fixture, "--debug", "--source", app, stdin=b"c\n", state=state)
        self.assertEqual((again.returncode, again.stdout), (1, b"read 4\n"))
        self.assertTrue(again.stderr.endswith(os.fsencode(f"{left}:4:21: [E_RUNTIME] i32 division by zero\n")))
        self.assertEqual((fixture.read_bytes(), fixture.stat().st_mtime_ns), (original, stamp))
        self.assertEqual(sorted(p.name for p in records.glob("*.salrec")), ["linked-v2.salrec", "right.salrec", "single-v1.salrec"])

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_fresh_linked_recordings_of_both_engines_replay_in_the_debugger_with_their_inputs(self):
        app = self.linked_tree(self.source.parent / "linked")
        ward = app.parent / "ward"
        fixture = self.source.with_name("consumed.txt")
        banner = self.linked_banner(app)
        for data, panic in ((b"synthetic-long\n", None), (b"synthetic\n", "right")):
            for engine in ("ast", "mir"):
                for embed in (True, False):
                    with self.subTest(data=data, engine=engine, embed=embed):
                        record = self.source.with_name(f"{panic}-{engine}-{embed}.salrec")
                        fixture.write_bytes(data + b"unused tail")
                        first = self.recorded("run", "--record", record, *(["--embed-input"] if embed else []),
                                              "--input", fixture, "--engine", engine, "--trace-result", app)
                        self.assertEqual(first.returncode, 1 if panic else 0, first.stderr)
                        meta = json.loads(self.recorded("replay", record, "--info", "--debug-sources", "1").stdout)
                        self.assertEqual(meta, {"version": 2, "engine": engine, "input": "embedded" if embed else "external",
                                                "events": 1, "sources": 4, "debugger": True})
                        if embed:
                            fixture.unlink()  # 포함한 입력은 입력 파일 없이 재생한다.
                            inputs = []
                        else:
                            missing = self.recorded("replay", record, "--debug", stdin=b"c\n")
                            self.assertEqual((missing.returncode, missing.stdout), (2, b""))
                            self.assertIn(b"--input FILE", missing.stderr)
                            self.assertNotIn(b"Salus debugger", missing.stderr)
                            fixture.write_bytes(b"x" + data)
                            changed = self.recorded("replay", record, "--debug", "--input", fixture, stdin=b"c\n")
                            self.assertEqual((changed.returncode, changed.stdout, changed.stderr),
                                             (2, b"", b"salus: replay input has changed\n"))
                            # 외부 입력은 기록이 소비한 앞부분만 대조한다.
                            fixture.write_bytes(data + b"a different unused tail")
                            inputs = ["--input", fixture]
                        # 디버거 명령은 표준 입력에서, 프로그램 입력은 기록(또는 --input)에서 온다. 남은 명령 줄은 읽지 않는다.
                        debug = self.recorded("replay", record, "--debug", *inputs, "--trace-result",
                                              stdin=b"c\nnot program input\n")
                        self.assertEqual((debug.returncode, debug.stdout), (first.returncode, first.stdout), debug.stderr)
                        self.assertEqual(debug.stderr.decode().replace("(salus) ", ""),
                                         banner + first.stderr.decode() + ("" if panic else "[program finished]\n"))
                        if panic: continue
                        # 조건·적중 횟수 규칙과 단계 실행이 파일마다 동작한다. 오른쪽 모듈의 n은 14 - 9 = 5다.
                        stepped = self.recorded("replay", record, "--debug", *inputs, stdin=b"b 1:4 if n == 5\nb 3:4 hit 1\n"
                                                b"c\nbt\nlocals\ns\nbt\nlocals\nc\n")
                        self.assertEqual((stepped.returncode, stepped.stdout), (0, first.stdout), stepped.stderr)
                        text = stepped.stderr.decode().replace("(salus) ", "")
                        self.assertEqual(re.findall(r"\[(breakpoint|step)\] (\S+) at (\S+):(\d+):(\d+) ", text),
                                         [("breakpoint", "ward.right::dose", str(ward / "right.sal"), "4", "5"),
                                          ("step", "ward.base::scale", str(ward / "base.sal"), "3", "5")])
                        self.assertIn("  n: i32 = 5\n", text)
                        self.assertIn("  n: i32 = 20\n", text)
                        self.assertTrue(text.endswith("[program finished]\n"), text)

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_linked_debug_replay_refuses_stale_sources_and_keys_before_the_debugger_and_ignores_later_edits(self):
        app = self.linked_tree(self.source.parent / "linked")
        ward = app.parent / "ward"
        record = self.source.with_name("diamond.salrec")
        first = self.recorded("run", "--record", record, "--embed-input", app, stdin=b"synthetic-long\n")
        self.assertEqual((first.returncode, first.stdout), (0, b"read 14\n20\n40\n"), first.stderr)
        base, left, right = (ward / n for n in ("base.sal", "left.sal", "right.sal"))
        originals = {path: path.read_bytes() for path in (app, base, left, right)}

        def restore():
            for path, data in originals.items():
                path.write_bytes(data)
        mutations = {
            "transitive edit": lambda: base.write_bytes(originals[base].replace(b"n * 2", b"n * 3")),
            "comment only": lambda: left.write_bytes(originals[left] + b"// edited\n"),
            "root edit": lambda: app.write_bytes(originals[app] + b"\n"),
            "removed transitive": base.unlink,
            "newly invalid": lambda: base.write_bytes(b"module ward.base;\nexport fn scale(\n"),
            "wrong origin": lambda: (left.write_bytes(originals[right]), right.write_bytes(originals[left])),
        }
        for label, mutate in mutations.items():
            mutate()
            with self.subTest(label=label):
                refused = self.recorded("replay", record, "--debug", "--trace-tasks", stdin=b"c\n")
                self.assertEqual((refused.returncode, refused.stdout, refused.stderr),
                                 (2, b"", b"salus: replay source has changed\n"))
            restore()
        data = record.read_bytes()
        for label, state, bytes_ in (("wrong key", self.source.parent / "other state", data),
                                     ("tampered", None, data[:-1] + bytes([data[-1] ^ 1]))):
            with self.subTest(label=label):
                if state: self.assertEqual(self.recorded("run", "--record", self.source.with_name("o.salrec"), app,
                                                         stdin=b"x\n", state=state).returncode, 0)
                copy = self.source.with_name(label + ".salrec")
                copy.write_bytes(bytes_)
                for args in (("--debug",), ("--info", "--debug-sources", "1")):
                    refused = self.recorded("replay", copy, *args, stdin=b"c\n", state=state)
                    self.assertEqual((refused.returncode, refused.stdout), (2, b""))
                    self.assertIn(b"authentication failed", refused.stderr)
                    self.assertNotIn(b"Salus debugger", refused.stderr)
        # 확인을 마친 뒤의 편집·삭제는 디버거가 보관한 스냅숏과 실행을 바꾸지 않는다.
        import select
        env = dict(os.environ, XDG_STATE_HOME=str(self.source.parent / "private state"))
        with subprocess.Popen([BINARY, "replay", record, "--debug"], env=env, stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
            try:
                seen = b""
                while not seen.endswith(b"(salus) "):
                    self.assertTrue(select.select([child.stderr], [], [], 5)[0], seen)
                    chunk = os.read(child.stderr.fileno(), 4096)
                    self.assertTrue(chunk, seen)
                    seen += chunk
                base.write_bytes(originals[base].replace(b"n * 2", b"n * 3"))
                left.unlink()
                out, err = child.communicate(b"b 2:3\nc\nbt\nlocals\nc\nc\n", timeout=10)
            finally:
                if child.poll() is None: child.kill()
        self.assertEqual((child.returncode, out), (0, b"read 14\n20\n40\n"), err)
        text = (seen + err).decode().replace("(salus) ", "")
        self.assertEqual(re.findall(r"\[breakpoint\] (\S+) at (\S+):(\d+):", text),
                         [("ward.base::scale", str(base), "3"), ("ward.base::scale", str(base), "3")])
        self.assertIn(f"#1 ward.left::dose at {left}:4:5", text)
        self.assertTrue(text.endswith("[program finished]\n"), text)

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_linked_debug_replay_checks_the_tape_and_outcome_only_after_a_natural_end(self):
        state = self.key_state()
        seal, _ = self.aead()
        app = self.linked_tree(self.source.parent / "linked")
        texts, sources = linked_sources(app.parent)
        record = self.source.with_name("crafted.salrec")
        banner = self.linked_banner(app)

        def debug(events, outcome, commands=b"c\n"):
            seal(record, b"SALREC02", record_payload(app, texts, b"synthetic-long\n", sources=sources, flags=4, embed=True,
                                                     events=events, outcome=outcome))
            return self.recorded("replay", record, "--debug", stdin=commands, state=state)
        good = debug([(1, 3, 0)], struct.pack("<Bi", 1, 14))
        self.assertEqual((good.returncode, good.stdout), (0, b"read 14\n20\n40\n"))
        self.assertEqual(good.stderr.decode().replace("(salus) ", ""), banner + "audit:read 14\n[program finished]\n")
        # 프로그램 효과는 실제로 일어나지만 끝난 뒤의 대조가 실패하면 완료를 알리지 않고 2로 끝난다.
        for label, events, outcome, out, message in (
                ("residual tape", [(1, 3, 0), (1, 9, 0)], struct.pack("<Bi", 1, 14), b"read 14\n20\n40\n",
                 b"salus: Schedule replay unfinished: recorded events remain unconsumed.\n"),
                ("other result", [(1, 3, 0)], struct.pack("<Bi", 1, 15), b"read 14\n20\n40\n",
                 b"salus: replay input consumption or outcome differs from the recording\n"),
                ("recorded panic", [(1, 3, 0)], struct.pack("<BIII", 2, 3, 4, 21), b"read 14\n20\n40\n",
                 b"salus: replay input consumption or outcome differs from the recording\n"),
                ("other clock", [(1, 4, 0)], struct.pack("<Bi", 1, 14), b"read 14\n",
                 b"salus: Schedule replay mismatch: the virtual clock jump differs from the recording.\n"),
                ("exhausted", [], struct.pack("<Bi", 1, 14), b"read 14\n",
                 b"salus: Schedule replay exhausted: the program performed more scheduling events than were recorded.\n")):
            with self.subTest(label=label):
                bad = debug(events, outcome)
                self.assertEqual((bad.returncode, bad.stdout), (2, out), bad.stderr)
                self.assertTrue(bad.stderr.endswith(message), bad.stderr)
                self.assertNotIn(b"[program finished]", bad.stderr)
                self.assertTrue(bad.stderr.startswith(banner.encode()))
        # 중간에 끝내면 남은 사건·결과를 대조하지 않으므로, 결과만 다른 기록도 0으로 멈춘다.
        early = debug([(1, 3, 0)], struct.pack("<Bi", 1, 15), b"b 10\nc\nq\n")
        self.assertEqual((early.returncode, early.stdout), (0, b"read 14\n"), early.stderr)
        self.assertTrue(early.stderr.endswith(b"[session ended; program stopped]\n"))

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_linked_debug_replay_follows_recorded_task_choices_clock_and_atomic_writes(self):
        self.modules({"care/counter.sal": "module care.counter;\nfn increment(cell: AtomicI32) {\n"
                      "    let previous = cell.load();\n    cell.store(previous + 1);\n}\n"
                      "export async fn update(cell: AtomicI32) {\n    increment(cell);\n}\n"})
        self.write("module race;\nimport care.counter;\nexport async fn main() -> i32 {\n"
                   "    let cell = AtomicI32::new(0);\n    task::scope(async |s| {\n"
                   "        s.spawn(counter::update(cell));\n        s.spawn(counter::update(cell));\n    }).await;\n"
                   "    time::sleep_until(2).await;\n    cell.load()\n}\n")
        counter = str(self.source.parent / "care/counter.sal")
        trace = re.compile(r"^(?:task=\d+ |clock tick=|result )")
        for policy in ("receiver-first", "load-first", "store-first"):
            for engine in ("ast", "mir"):
                with self.subTest(policy=policy, engine=engine):
                    record = self.source.with_name(f"{policy}-{engine}.salrec")
                    args = ["--trace-tasks", "--trace-result"]
                    first = self.recorded("run", "--record", record, "--engine", engine, "--schedule", policy, *args,
                                          self.source)
                    self.assertEqual(first.returncode, 0, first.stderr)
                    meta = json.loads(self.recorded("replay", record, "--info", "--debug-sources", "1").stdout)
                    self.assertEqual((meta["input"], meta["sources"], meta["debugger"]), ("empty", 2, True))
                    debug = self.recorded("replay", record, "--debug", *args,
                                          stdin=b"b 1:4\nc\nwatch previous\nwatch cell\nbt\nc\nbt\nc\nc\nc\nc\nc\n")
                    self.assertEqual((debug.returncode, debug.stdout), (0, b""), debug.stderr)
                    text = debug.stderr.decode().replace("(salus) ", "")
                    self.assertEqual([line for line in text.split("\n") if trace.match(line)],
                                     [line for line in first.stderr.decode().split("\n") if trace.match(line)])
                    self.assertIn("watch needs a visible AtomicI32 in the stopped frame\n", text)
                    self.assertRegex(text, r"\[data breakpoint\] cell \(#\d+\) \d -> \d care\.counter::increment at "
                                     + re.escape(counter) + r":4:\d+ \(task \d+, frame \d+\)")
                    self.assertIn(f"[breakpoint] care.counter::increment at {counter}:4:5", text)
                    self.assertTrue(text.endswith("[program finished]\n"), text)
                    self.assertGreaterEqual(meta["events"], 2)  # 태스크 배정과 가상 시계다.

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_nested_project_v2_recording_debugs_a_moved_and_renamed_entry_with_new_paths(self):
        project = self.source.parent / "project"
        self.linked_tree(project / "src")
        manifest = project / "병동.salproj"
        manifest.write_text('entry "src/app.sal";\nchecks "src";\n', encoding="utf-8")
        record = self.source.with_name("project.salrec")
        first = self.recorded("run", "--record", record, "--embed-input", manifest, stdin=b"synthetic\n")
        self.assertEqual((first.returncode, first.stdout), (1, b"read 9\n40\n"))
        moved = self.source.parent / "다른 위치/project copy"
        moved.parent.mkdir()
        project.rename(moved)
        renamed = moved / "src/renamed entry.sal"
        (moved / "src/app.sal").rename(renamed)
        (moved / "병동.salproj").write_text('entry "src/renamed entry.sal";\n', encoding="utf-8")
        lost = self.recorded("replay", record, "--debug", stdin=b"c\n")
        self.assertEqual((lost.returncode, lost.stdout), (2, b""))
        self.assertIn(b"use --source FILE", lost.stderr)
        self.assertNotIn(b"Salus debugger", lost.stderr)
        right = moved / "src/ward/right.sal"
        for source in (renamed, moved / "병동.salproj"):
            with self.subTest(source=source.name):
                debug = self.recorded("replay", record, "--debug", "--source", source, stdin=b"panic on\nc\nbt\nc\n")
                self.assertEqual((debug.returncode, debug.stdout), (1, first.stdout), debug.stderr)
                text = debug.stderr.decode().replace("(salus) ", "")
                self.assertTrue(text.startswith(self.linked_banner(renamed)), text)
                self.assertIn(f"[panic] [E_RUNTIME] division ward.right::dose at {right}:4:21", text)
                self.assertIn(f"#1 main at {renamed}:11:", text)
                self.assertTrue(text.endswith(f"audit:read 9\n{right}:4:21: [E_RUNTIME] i32 division by zero\n")
                                or text.endswith(f"{right}:4:21: [E_RUNTIME] i32 division by zero\n"), text)
                self.assertNotIn(str(project), text.replace(str(moved), ""))

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_debug_sources_query_is_negotiated_metadata_and_rejects_other_shapes_without_effects(self):
        state = self.key_state()
        records = self.source.parent / "records"
        shutil.copytree(RECORDING_CASES, records, ignore=shutil.ignore_patterns("linked"))
        fixture = records / "linked-v2.salrec"
        original = fixture.read_bytes()
        fresh = self.source.parent / "fresh state"
        for args, problem in (
                (["--info", "--debug-sources", "2"], b"unsupported --debug-sources protocol (this salus supports 1)"),
                (["--info", "--debug-sources", "01"], b"unsupported --debug-sources protocol (this salus supports 1)"),
                (["--info", "--debug-sources", ""], b"unsupported --debug-sources protocol (this salus supports 1)"),
                (["--info", "--debug-sources"], b"invalid or repeated replay option"),
                (["--debug-sources", "1"], b"--debug-sources requires --info"),
                (["--debug-sources", "1", "--debug"], b"--debug-sources requires --info"),
                (["--info", "--debug-sources", "1", "--trace-mir"], b"invalid or repeated replay option"),
                (["--info", "--debug-sources", "1", "--debug-sources", "1"], b"invalid or repeated replay option"),
                (["--info", "--info"], b"invalid or repeated replay option"),
                (["--info", "--debug"], b"invalid or repeated replay option"),
                (["--debug", "--engine", "mir"], b"--debug selects the MIR debugger"),
                (["--debug", "--engine", "ast"], b"--debug selects the MIR debugger"),
                (["--editor"], b"--editor requires --debug and editor descriptors 3 and 4"),
                # 요약은 협상 질의에만 붙는다.
                (["--summary"], b"--summary requires --info --debug-sources 1"),
                (["--info", "--summary"], b"--summary requires --info --debug-sources 1"),
                (["--summary", "--debug"], b"--summary requires --info --debug-sources 1"),
                (["--debug-sources", "1", "--summary"], b"--debug-sources requires --info"),
                (["--info", "--debug-sources", "1", "--summary", "--summary"], b"invalid or repeated replay option"),
                (["--info", "--debug-sources", "1", "--summary", "--engine", "mir"], b"invalid or repeated replay option"),
                (["--info", "--debug-sources", "2", "--summary"],
                 b"unsupported --debug-sources protocol (this salus supports 1)")):
            with self.subTest(args=args):
                bad = self.recorded("replay", fixture, *args, stdin=b"c\n", state=fresh)
                self.assertEqual((bad.returncode, bad.stdout), (2, b""))
                self.assertTrue(bad.stderr.startswith(b"salus: " + problem + b"\nusage: "), bad.stderr[:200])
        self.assertFalse(fresh.exists())
        self.assertEqual(fixture.read_bytes(), original)
        # 다른 키와 바꾼 봉투는 협상 질의에서도 인증 실패다. 없는 파일은 읽기 실패다.
        other = self.source.parent / "other"
        self.write(program("io::println(1);"))
        self.assertEqual(self.recorded("run", "--record", self.source.with_suffix(".salrec"), self.source, state=other).returncode, 0)
        for extra in ([], ["--summary"]):
            wrong = self.recorded("replay", fixture, "--info", "--debug-sources", "1", *extra, state=other)
            self.assertEqual((wrong.returncode, wrong.stdout), (2, b""))
            self.assertIn(b"authentication failed", wrong.stderr)
            missing = self.recorded("replay", records / "absent.salrec", "--info", "--debug-sources", "1", *extra, state=state)
            self.assertEqual((missing.returncode, missing.stdout, missing.stderr), (2, b"", b"salus: cannot read a valid recording\n"))
        # 요약을 모르는 직전 판 CLI는 그 질의를 기록을 열기 전에 옵션 문법으로 거부하고(확장이 협상 질의로 다시 묻는 모양),
        # 협상 질의는 이 판과 같은 바이트로 답한다.
        if parent := self.record_reload_baseline():
            for record in (fixture, records / "single-v1.salrec", records / "absent.salrec"):
                refused = self.old(parent, "replay", record, "--info", "--debug-sources", "1", "--summary", state=state)
                self.assertEqual((refused.returncode, refused.stdout), (2, b""))
                self.assertTrue(refused.stderr.startswith(b"salus: invalid or repeated replay option\nusage: "))
            for record in (fixture, records / "single-v1.salrec"):
                self.assertEqual(self.old(parent, "replay", record, "--info", "--debug-sources", "1", state=state).stdout,
                                 self.recorded("replay", record, "--info", "--debug-sources", "1", state=state).stdout)
        # 실제 이전 CLI(이 단위 직전 판)가 있으면 새 문법의 거부 모양과 협상하지 않은 --info의 바이트를 대조한다.
        baseline = os.environ.get("SALUS_BASELINE_REPLAY_COMPILER")
        if not baseline:
            return
        env = dict(os.environ, XDG_STATE_HOME=str(state))
        def old(*args, stdin=b""):
            return subprocess.run([baseline, *map(str, args)], input=stdin, capture_output=True, env=env, timeout=12)
        refused = old("replay", fixture, "--info", "--debug-sources", "1")
        self.assertEqual((refused.returncode, refused.stdout), (2, b""))
        self.assertTrue(refused.stderr.startswith(b"salus: invalid or repeated replay option\nusage: "))
        for record in (fixture, records / "single-v1.salrec"):
            self.assertEqual(old("replay", record, "--info").stdout,
                             self.recorded("replay", record, "--info", state=state).stdout)
        # 단일 소스 v1 기록의 디버거 재생 대화는 이전 판과 바이트가 같다.
        v1, single = records / "single-v1.salrec", records / "single.sal"
        for commands in (b"c\n", b"b 6\nc\nlocals\nreload\nc\n", b"q\n", b"panic on\nc\nbt\nc\n"):
            with self.subTest(v1=commands):
                before = old("replay", v1, "--debug", "--source", single, stdin=commands)
                after = self.recorded("replay", v1, "--debug", "--source", single, stdin=commands, state=state)
                self.assertEqual((after.returncode, after.stdout, after.stderr),
                                 (before.returncode, before.stdout, before.stderr))

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_recordings_keep_existing_destinations_and_v1_for_single_sources(self):
        state = self.key_state()
        _, unseal = self.aead()
        app = self.linked_tree(self.source.parent / "linked")
        kept = self.source.with_name("kept.salrec")
        kept.write_bytes(b"previous contents")
        kept.chmod(0o640)
        link = self.source.with_name("link.salrec")
        link.symlink_to(self.source.with_name("nowhere"))
        for target in (kept, link):
            refused = self.recorded("run", "--record", target, app, stdin=b"synthetic-long\n", state=state)
            self.assertEqual((refused.returncode, refused.stdout, refused.stderr),
                             (2, b"", b"salus: recording already exists; choose a new filename\n"))
        self.assertEqual((kept.read_bytes(), kept.stat().st_mode & 0o777), (b"previous contents", 0o640))
        self.assertFalse(self.source.with_name("nowhere").exists())
        # 소스 하나이거나 내장 라이브러리만 가져오는 프로그램은 이전 판과 같은 v1 평문을 만든다.
        for header in ("", "import std.io;\n"):
            with self.subTest(header=header):
                self.write("module solo;\n" + header + "fn main() -> i32 {\n    io::println(1);\n    7\n}\n")
                record = self.source.with_name(f"solo{len(header)}.salrec")
                self.assertEqual(self.recorded("run", "--record", record, "--engine", "mir", self.source,
                                               state=state).returncode, 0)
                magic, plain = unseal(record)
                self.assertEqual(magic, b"SALREC01")
                self.assertEqual(plain, record_payload(self.source.absolute(), [self.source.read_bytes()], flags=4,
                                                       outcome=struct.pack("<Bi", 1, 7)))
                info = json.loads(self.recorded("replay", record, "--info", state=state).stdout)
                self.assertEqual(info, {"version": 1, "engine": "mir", "input": "empty", "events": 0})

    # ----- 기록하는 여러 파일 디버그 세션(debug --record) -----------------------------------------------------
    # 회귀 자료 linked/(LINKED_ORDER)는 입력 길이가 결과를 정한다. synthetic-long(14)은 14를 반환하고, synthetic(9)은
    # ward.right(3번), four(4)는 ward.left(1번)의 같은 4행 21열에서 패닉한다. 시계 사건 (1, 3, 0)은 sleep_until(3)이다.

    LINKED_OUTCOMES = {b"synthetic-long\n": struct.pack("<Bi", 1, 14), b"synthetic\n": struct.pack("<BIII", 2, 3, 4, 21),
                       b"four\n": struct.pack("<BIII", 2, 1, 4, 21)}
    NO_OUTCOME = struct.pack("<B", 0)
    INTERRUPTED = b"salus: session was reloaded or interrupted; deterministic replay unavailable (use --info)\n"
    UNSUPPORTED = b"salus: invalid or unsupported recording\n"
    # 순번을 담은 완주한 여러 판 기록을 --sources-from 없이 재생할 때다.
    NEEDS_SOURCES = (b"salus: this session reloaded function bodies; replay it with --sources-from DIR holding the "
                     b"sources of every revision (salus debug --keep-sources DIR saves them)\n")
    SEQUENCED = 128
    # 이전 판(8efb95b와 그 이전)이 쓴, 끝난 자리를 담지 않은 v2 중단 기록을 재생할 때다.
    OLD_INTERRUPTED = (b"salus: this interrupted recording was saved by an earlier salus and does not record where its "
                       b"session ended; record the session again with this salus to replay it up to that point\n")
    # 중단 기록의 끝난 자리 종류(syntax.hpp의 SessionEnd::Kind)다.
    END_KINDS = {"start": 0, "site": 1, "panic": 2, "data": 3, "input": 4}

    @classmethod
    def end_outcome(cls, kind="start", sequence=0, task=0, revision=0, file=0, line=0, column=0, events=0):
        """이 판의 v2 중단 기록이 결과 바이트 자리에 담는 끝난 자리다(결과 3 뒤에 종류·순번·태스크·프레임 리비전·파일·행·열·
        끝난 때까지 관찰한 사건 수). 첫 go 전(start)은 모두 0이다."""
        return struct.pack("<BBQQIIIII", 3, cls.END_KINDS[kind], sequence, task, revision, file, line, column, events)

    @staticmethod
    def end_info(kind="start", sequence=0, task=0, revision=0, file=0, line=0, column=0):
        """--info 세 질의의 끝에 붙는 끝난 자리다. 태스크와 순번은 u64이므로 10진 문자열이다."""
        return {"kind": kind, "task": str(task), "revision": revision, "source": file, "line": line, "column": column,
                "sequence": str(sequence)}

    @staticmethod
    def reached(kind, where=None, task=1):
        """재생이 끝난 자리에 이르러 디버거 없이(또는 편집기의 go로) 끝날 때 표준 오류의 마지막 줄이다."""
        head = b"salus: reached the end of the interrupted recording: "
        if kind == "start":
            return head + b"the session ended before the program started\n"
        text = {"site": "the session stopped at ", "panic": "the session stopped at the panic at ",
                "data": "the session stopped at a data change at ", "input": "the program was waiting for input at "}[kind]
        return head + os.fsencode(f"{text}{where} (task {task})") + b"\n"

    def without_end(self, plain, end):
        """이 판의 중단 기록 평문에서 끝난 자리(end_outcome 바이트)를 결과 0으로 바꾼, 이전 판이 쓴 모양의 평문이다."""
        self.assertEqual(plain.count(end), 1)
        at = plain.index(end)
        return plain[:at] + self.NO_OUTCOME + plain[at + len(end):]

    PAST_END = (b"the interrupted recording ends here; c, s, n and o would run the program past it (resume runs it on for "
                b"real; q ends the replay)\n")

    @staticmethod
    def interrupted_replay_baseline():
        """중단 기록 재생 직전 판 CLI다(SALUS_BASELINE_INTERRUPTED_REPLAY_COMPILER, 없으면 None). 기존 변수의 뜻은 그대로다."""
        return os.environ.get("SALUS_BASELINE_INTERRUPTED_REPLAY_COMPILER") or None

    @staticmethod
    def baselines():
        """설정한 이전 CLI의 (변수, 경로, v2 기록을 디버거로 재생하는지) 목록이다. 직전 판은
        SALUS_BASELINE_DEBUG_RECORD_COMPILER, 그 앞 판들은 기존 변수 그대로다."""
        return [(name, os.environ[name], debugger) for name, debugger in (
            ("SALUS_BASELINE_DEBUG_RECORD_COMPILER", True), ("SALUS_BASELINE_REPLAY_COMPILER", False),
            ("SALUS_BASELINE_COMPILER", False)) if os.environ.get(name)]

    @staticmethod
    def record_reload_baseline():
        """기록하는 연결 세션의 여러 판 기록 직전 판 CLI다(SALUS_BASELINE_RECORD_RELOAD_COMPILER, 없으면 None).
        그 판은 중단한 v2를 읽으므로 위의 baselines()와 따로 둔다."""
        return os.environ.get("SALUS_BASELINE_RECORD_RELOAD_COMPILER") or None

    def old(self, tool, *args, stdin=b"", state):
        return subprocess.run([tool, *map(str, args)], input=stdin, capture_output=True, timeout=12,
                              env=dict(os.environ, XDG_STATE_HOME=str(state)))

    def editor(self, *args, state, stdin=b"", control="pipe", binary=None):
        channel = EditorChannel(args, dict(os.environ, XDG_STATE_HOME=str(state)), stdin, control, binary)
        self.addCleanup(channel.dispose)
        return channel

    @staticmethod
    def summary_of(info):
        """--info --debug-sources 1 응답의 요약(--summary)이다. 교체 지점 목록 대신 그 수를 담는다."""
        if "reloads" not in info:
            return info
        return {**{key: value for key, value in info.items() if key != "reloads"}, "reloadCount": len(info["reloads"])}

    @staticmethod
    def interrupted_info(input_mode, events):
        return {"version": 2, "engine": "mir", "input": input_mode, "events": events, "sources": 4, "debugger": False,
                "replayable": False, "interrupted": True, "reloads": []}

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_linked_debug_record_of_a_natural_end_is_the_run_recording_for_old_and_new_readers(self):
        state = self.key_state()
        _, unseal = self.aead()
        app = self.linked_tree(self.source.parent / "linked")
        texts, sources = linked_sources(app.parent)
        fixture = self.source.with_name("consumed.txt")
        # 디버거 명령(중단점·스택·지역·단계·감시)은 표준 입력에서, 프로그램 입력은 --input에서 온다. 남은 명령 줄은 읽지 않는다.
        commands = b"sources\nb 1:4\nb 3:4\nc\nbt\nlocals\nwatch n\nn\nc\nc\nc\nc\n"
        for data, outcome in self.LINKED_OUTCOMES.items():
            for embed in (True, False):
                with self.subTest(data=data, embed=embed):
                    extra = ["--embed-input"] if embed else []
                    inputs = [] if embed else ["--input", fixture]
                    fixture.write_bytes(data + b"unused tail")
                    ran, debugged = (self.source.with_name(f"{kind}-{len(data)}-{embed}.salrec") for kind in ("run", "debug"))
                    run = self.recorded("run", "--record", ran, "--engine", "mir", *extra, "--input", fixture, app, state=state)
                    debug = self.recorded("debug", "--record", debugged, *extra, "--input", fixture, app, stdin=commands,
                                          state=state)
                    self.assertEqual((debug.returncode, debug.stdout), (run.returncode, run.stdout), debug.stderr)
                    ending = run.stderr.splitlines(keepends=True)[-1] if run.returncode else b"[program finished]\n"
                    self.assertTrue(debug.stderr.endswith(ending), debug.stderr)
                    # 디버거 아래의 자연 종료는 같은 입력의 MIR run --record와 평문까지 같은 완주 기록이다.
                    header, plain = unseal(debugged)
                    self.assertEqual((header, debugged.stat().st_mode & 0o777), (b"SALREC02", 0o600))
                    self.assertEqual(plain, unseal(ran)[1])
                    self.assertEqual(plain, record_payload(app, texts, data, sources=sources, flags=4, embed=embed,
                                                           outcome=outcome, events=[(1, 3, 0)]))
                    info = self.recorded("replay", debugged, "--info", state=state)
                    self.assertEqual(info.stdout, self.recorded("replay", ran, "--info", state=state).stdout)
                    self.assertTrue(json.loads(self.recorded("replay", debugged, "--info", "--debug-sources", "1",
                                                             state=state).stdout)["debugger"])
                    for engine in ("ast", "mir"):
                        again = self.recorded("replay", debugged, "--engine", engine, *inputs, state=state)
                        self.assertEqual((again.returncode, again.stdout, again.stderr), (run.returncode, run.stdout, run.stderr))
                    replayed = self.recorded("replay", debugged, "--debug", *inputs, stdin=b"c\n", state=state)
                    self.assertEqual((replayed.returncode, replayed.stdout), (run.returncode, run.stdout), replayed.stderr)
                    # 이전 CLI는 이 기록을 이전 판이 만든 v2와 구별하지 못한다. 직전 판은 디버거로도 같은 대화를 낸다.
                    for name, tool, debugger in self.baselines():
                        for engine in ("ast", "mir"):
                            old = self.old(tool, "replay", debugged, "--engine", engine, *inputs, state=state)
                            self.assertEqual((old.returncode, old.stdout, old.stderr), (run.returncode, run.stdout, run.stderr), name)
                        self.assertEqual(self.old(tool, "replay", debugged, "--info", state=state).stdout, info.stdout, name)
                        if debugger:
                            old = self.old(tool, "replay", debugged, "--debug", *inputs, stdin=b"c\n", state=state)
                            self.assertEqual((old.returncode, old.stdout, old.stderr),
                                             (replayed.returncode, replayed.stdout, replayed.stderr), name)
        # 표준 입력을 프로그램과 디버거가 함께 읽으면 디버거 명령 줄은 기록되지 않는다. CRLF 줄도 소비한 바이트 그대로이고
        # 읽지 않은 뒤 줄은 포함하지 않는다.
        typed, ran = self.source.with_name("typed.salrec"), self.source.with_name("typed-run.salrec")
        debug = self.recorded("debug", "--record", typed, "--embed-input", app,
                              stdin=b"b 1:4\nc\nsynthetic-long\r\nbt\nlocals\nc\nunused\r\n", state=state)
        run = self.recorded("run", "--record", ran, "--engine", "mir", "--embed-input", app,
                            stdin=b"synthetic-long\r\nunused\r\n", state=state)
        self.assertEqual((debug.returncode, debug.stdout), (0, run.stdout), debug.stderr)
        self.assertEqual(run.stdout, b"read 15\n18\n32\n")
        self.assertEqual(unseal(typed)[1], unseal(ran)[1])
        self.assertEqual(unseal(typed)[1], record_payload(app, texts, b"synthetic-long\r\n", sources=sources, flags=4,
                                                          embed=True, outcome=struct.pack("<Bi", 1, 15), events=[(1, 3, 0)]))

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_linked_debug_record_keeps_imported_tasks_schedules_atomics_unwinding_and_unit_results(self):
        state = self.key_state()
        _, unseal = self.aead()
        root = self.source.parent
        self.modules({"care/counter.sal": "module care.counter;\nfn increment(cell: AtomicI32) {\n"
                      "    let previous = cell.load();\n    cell.store(previous + 1);\n}\n"
                      "export async fn update(cell: AtomicI32) {\n    increment(cell);\n}\n"})
        self.write("module race;\nimport care.counter;\nexport async fn main() -> i32 {\n"
                   "    let cell = AtomicI32::new(0);\n    task::scope(async |s| {\n"
                   "        s.spawn(counter::update(cell));\n        s.spawn(counter::update(cell));\n    }).await;\n"
                   "    time::sleep_until(2).await;\n    cell.load()\n}\n")
        counter = str(root / "care/counter.sal")
        trace = re.compile(r"^(?:task=\d+ |clock tick=|result )")
        # 이름 있는 스케줄의 실제 배정·가상 시계와 결과는 디버거의 정지·감시와 무관하게 디버거 없는 기록과 같다.
        for policy in ("receiver-first", "sender-first", "deadline-first", "store-first", "load-first"):
            with self.subTest(policy=policy):
                ran, debugged = root / f"run-{policy}.salrec", root / f"debug-{policy}.salrec"
                args = ["--schedule", policy, "--trace-tasks", "--trace-result"]
                run = self.recorded("run", "--record", ran, "--engine", "mir", *args, self.source, state=state)
                debug = self.recorded("debug", "--record", debugged, *args, self.source, state=state,
                                      stdin=b"b 1:4\nc\nwatch previous\nwatch cell\nbt\nc\nbt\nc\nc\nc\nc\nc\n")
                self.assertEqual((debug.returncode, debug.stdout), (0, run.stdout), debug.stderr)
                text = debug.stderr.decode().replace("(salus) ", "")
                self.assertEqual([line for line in text.split("\n") if trace.match(line)],
                                 [line for line in run.stderr.decode().split("\n") if trace.match(line)])
                self.assertRegex(text, r"\[data breakpoint\] cell \(#\d+\) \d -> \d care\.counter::increment at "
                                 + re.escape(counter) + r":4:\d+ \(task \d+, frame \d+\)")
                self.assertTrue(text.endswith("[program finished]\n"), text)
                self.assertEqual(unseal(debugged)[1], unseal(ran)[1])
                # 재생은 기록한 스케줄을 따르므로 --schedule을 받지 않는다.
                again = self.recorded("replay", debugged, "--engine", "ast", "--trace-tasks", "--trace-result", state=state)
                self.assertEqual((again.returncode, again.stdout, again.stderr), (0, run.stdout, run.stderr))
        # 패닉에서 멈춘 뒤 계속하면 정리 작업(감사)을 거쳐 원래 진단으로 끝나고, 그 패닉의 파일·행·열을 완주 결과로 기록한다.
        g2 = root / "g2"
        shutil.copytree(ROOT / "review/g2-coverage/linked", g2, ignore=shutil.ignore_patterns("*.py", "__pycache__"))
        ran, debugged = root / "unwind-run.salrec", root / "unwind-debug.salrec"
        run = self.recorded("run", "--record", ran, "--engine", "mir", g2 / "unwind.sal", state=state)
        debug = self.recorded("debug", "--record", debugged, g2 / "unwind.sal", stdin=b"panic on\nc\nbt\nlocals\nc\n",
                              state=state)
        self.assertEqual((debug.returncode, debug.stdout), (1, run.stdout), debug.stderr)
        self.assertIn(os.fsencode(f"[panic] [E_RUNTIME] assert ward.right::check at {g2 / 'ward/right.sal'}:9:58"),
                      debug.stderr)
        self.assertTrue(debug.stderr.endswith(run.stderr), debug.stderr)
        self.assertTrue(run.stderr.endswith(os.fsencode(f"audit:unwound\n{g2 / 'ward/right.sal'}:9:58: [E_RUNTIME] "
                                                        "assertion failed\n")))
        self.assertEqual(unseal(debugged)[1], unseal(ran)[1])
        again = self.recorded("replay", debugged, state=state)
        self.assertEqual((again.returncode, again.stdout, again.stderr), (1, run.stdout, run.stderr))
        # 음수 i32와 unit을 반환하는 main도 완주 결과다(unit에는 결과 값이 없다).
        self.modules({"lib/sign.sal": "module lib.sign;\nexport fn negative() -> i32 {\n    -7\n}\n"
                      "export fn note() {\n    io::println(\"unit\");\n}\n"})
        for label, header, body, outcome in (("negative", " -> i32", "sign::negative()", struct.pack("<Bi", 1, -7)),
                                             ("unit", "", "sign::note();", self.NO_OUTCOME)):
            with self.subTest(result=label):
                self.write(f"module signs;\nimport lib.sign;\nfn main(){header} {{\n    {body}\n}}\n")
                record = root / f"{label}.salrec"
                debug = self.recorded("debug", "--record", record, "--trace-result", self.source, stdin=b"b 1:3\nb 1:6\nc\nc\n",
                                      state=state)
                plain = self.recorded("run", "--engine", "mir", "--trace-result", self.source)
                self.assertEqual((debug.returncode, debug.stdout), (0, plain.stdout), debug.stderr)
                texts = [self.source.read_bytes(), (root / "lib/sign.sal").read_bytes()]
                self.assertEqual(unseal(record)[1], record_payload(self.source, texts, sources=[
                    (b"", sha_hex(texts[0])), (b"lib.sign", sha_hex(texts[1]))], flags=4, outcome=outcome))
                again = self.recorded("replay", record, "--engine", "ast", "--trace-result", state=state)
                self.assertEqual((again.returncode, again.stdout, again.stderr), (0, plain.stdout, plain.stderr))

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_linked_debug_record_interruptions_keep_the_observed_prefix_and_replay_up_to_where_they_ended(self):
        state = self.key_state()
        _, unseal = self.aead()
        app = self.linked_tree(self.source.parent / "linked")
        right = app.parent / "ward/right.sal"
        texts, sources = linked_sources(app.parent)
        fixture = self.source.with_name("input.txt")
        fixture.write_bytes(b"synthetic-long\n")
        # 실행 순번의 독립 기준: 공개 디버거로 모든 사이트를 따라간 정지 순서다. synthetic(9)은 right::dose 4행 사이트 다음
        # 콜백(그 줄의 0 나누기 패닉)이고, 그 앞의 정지는 synthetic-long과 같다.
        order = self.site_order(app, "--input", fixture)
        at_main = self.sequence_of(order, app, 10, 5)
        at_panic = self.sequence_of(order, right, 4, 5) + 1
        stopped = "[session ended; program stopped]\n"
        # (이름, 디버거 명령, --input 내용(None이면 표준 입력), 포함, 소비한 입력, 관찰한 사건, 표준 출력, 마지막 줄,
        #  끝난 자리(종류, 순번, 파일, 행, 열), 재생의 감사 줄)
        cases = [("q at the first prompt", b"q\n", b"synthetic-long\n", False, b"", [], b"", "[session ended]\n",
                  ("start", 0, 0, 0, 0), b""),
                 ("end of commands at the first prompt", b"", None, True, b"", [], b"", "[session ended]\n",
                  ("start", 0, 0, 0, 0), b""),
                 ("q after effects", b"b 0:10\nc\nq\n", b"synthetic-long\nunused tail", True, b"synthetic-long\n",
                  [(1, 3, 0)], b"read 14\n", stopped, ("site", at_main, 0, 10, 5), b"audit:read 14\n"),
                 ("commands and input share the terminal", b"b 0:10\nc\nsynthetic-long\r\nbt\nlocals\n", None, True,
                  b"synthetic-long\r\n", [(1, 3, 0)], b"read 15\n", stopped, ("site", at_main, 0, 10, 5), b"audit:read 15\n"),
                 ("q at the panic", b"panic on\nc\nbt\nq\n", b"synthetic\n", False, b"synthetic\n", [(1, 3, 0)],
                  b"read 9\n40\n", stopped, ("panic", at_panic, 3, 4, 21), b"audit:read 9\n")]
        records = []
        for label, commands, data, embed, consumed, events, out, ending, at, audit in cases:
            with self.subTest(label):
                record = self.source.with_name(label.replace(" ", "-") + ".salrec")
                kind, sequence, file, line, column = at
                where = None if kind == "start" else dict(sequence=sequence, task=1, revision=1, file=file, line=line,
                                                           column=column)
                records.append((record, consumed if not embed else None, out, audit, kind, where))
                args = ["--embed-input"] if embed else []
                if data is not None:
                    fixture.write_bytes(data)
                    args += ["--input", fixture]
                result = self.recorded("debug", "--record", record, *args, app, stdin=commands, state=state)
                self.assertEqual((result.returncode, result.stdout), (0, out), result.stderr)
                text = result.stderr.decode()
                self.assertTrue(text.endswith(ending), text)
                self.assertNotIn(": [E_RUNTIME]", text)  # 패닉에서 멈춘 세션은 패닉을 확정하지 않았다.
                if "panic" in label:
                    self.assertIn(f"[panic] [E_RUNTIME] division ward.right::dose at {right}:4:21 (task 1", text)
                if "terminal" in label:
                    self.assertIn("  line: str = <masked>\n  size: i32 = 15\n", text.replace("(salus) ", ""))
                header, plain = unseal(record)
                self.assertEqual((header, record.stat().st_mode & 0o777), (b"SALREC02", 0o600))
                # 관찰한 사건과 소비한 입력의 앞부분, 그리고 결과 대신 끝난 자리다(끝난 때까지 관찰한 사건 수 포함).
                self.assertEqual(plain, record_payload(app, texts, consumed, sources=sources, flags=4 | 32, embed=embed,
                                                       outcome=self.end_outcome(kind, **(where or {}), events=len(events)),
                                                       events=events))
                expected = dict(self.interrupted_info("embedded" if embed else "external" if consumed else "empty",
                                                      len(events)), end=self.end_info(kind, **(where or {})))
                for query in (["--info"], ["--info", "--debug-sources", "1"]):
                    info = self.recorded("replay", record, *query, state=state)
                    self.assertEqual((info.returncode, json.loads(info.stdout), info.stderr), (0, expected, b""))
                self.assertEqual(json.loads(self.recorded("replay", record, "--info", "--debug-sources", "1", "--summary",
                                                          state=state).stdout), self.summary_of(expected))
        # 끝난 자리까지 재생한다. 옮긴 트리는 --source로 연다. AST·원문 저장소 조합과 기본 위치의 빈 소스는 효과 전에 거부한다.
        hidden = app.parent.with_name("hidden")
        app.parent.rename(hidden)
        for record, consumed, out, audit, kind, where in records:
            original = record.read_bytes()
            inputs = []
            if consumed:
                given = record.with_suffix(".input")
                given.write_bytes(consumed + b"tail is never read")
                inputs = ["--input", given]
            place = None if kind == "start" else f"{hidden / ('ward/right.sal' if kind == 'panic' else 'app.sal')}:" \
                f"{where['line']}:{where['column']}"
            for args, expected in (
                    (["--engine", "ast"], (2, b"", b"salus: an interrupted recording replays only with the MIR engine\n")),
                    (["--sources-from", hidden], (2, b"", b"salus: --sources-from requires a recording of a linked debug "
                                                         b"session that reloaded function bodies\n")),
                    ([], (2, b"", b"salus: cannot read recorded source; use --source FILE\n")),
                    (["--source", hidden / "app.sal", *inputs], (0, out, audit + self.reached(kind, place))),
                    (["--engine", "mir", "--source", hidden / "app.sal", *inputs], (0, out, audit + self.reached(kind, place)))):
                with self.subTest(record=record.name, args=args):
                    again = self.recorded("replay", record, *args, stdin=b"c\n", state=state)
                    self.assertEqual((again.returncode, again.stdout, again.stderr), expected)
            # 디버거 재생은 중단점 설정과 상관없이 끝난 자리에서 멈추고 진행 명령을 거부한다(세션은 남는다). 끝난 자리와
            # 같은 줄의 중단점은 [breakpoint]가 아니라 끝난 자리로 알리고, 패닉 구독을 끄더라도 끝난 패닉에서 멈춘다.
            with self.subTest(record=record.name, debugger=True):
                setup = b"panic off\n" if kind == "panic" else b"b 0:10\n"
                debugged = self.recorded("replay", record, "--debug", "--source", hidden / "app.sal", *inputs,
                                         stdin=setup + b"c\nbt\ns\nn\no\nc\n", state=state)
                text = debugged.stderr.replace(b"(salus) ", b"")
                self.assertEqual((debugged.returncode, debugged.stdout), (0, out), debugged.stderr)
                self.assertNotIn(b"[breakpoint]", text)
                self.assertNotIn(b"salus: reached", text)  # 터미널 디버거는 정지에서 알렸다.
                if kind == "start":
                    self.assertIn(b"[end of recording] the session ended before the program started\n", text)
                    self.assertEqual(text.count(self.PAST_END), 5)  # c, s, n, o, c
                    self.assertTrue(text.endswith(b"[session ended]\n"), text)
                else:
                    reason = b"[panic] [E_RUNTIME] division ward.right::dose" if kind == "panic" else b"main"
                    self.assertIn(b"[end of recording] " + reason + os.fsencode(f" at {place} (task 1, frame "), text)
                    self.assertEqual(text.count(self.PAST_END), 4)  # s, n, o, c (첫 c는 끝난 자리까지 진행했다)
                    self.assertTrue(text.endswith(b"[session ended; program stopped]\n"), text)
            self.assertEqual(record.read_bytes(), original)
            # 이전 판독기는 v2의 중단 표지나 끝난 자리(결과 3)를 모르므로 메타데이터부터 안전하게 거부한다.
            for name, tool, _ in self.baselines():
                for query in (["--info"], []):
                    old = self.old(tool, "replay", record, *query, state=state)
                    self.assertEqual((old.returncode, old.stdout, old.stderr), (2, b"", self.UNSUPPORTED), name)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_linked_debug_record_failed_reloads_keep_the_run_recording_of_the_files_read_at_session_start(self):
        state = self.key_state()
        _, unseal = self.aead()
        app = self.linked_tree(self.source.parent / "linked")
        texts, sources = linked_sources(app.parent)
        base, right = app.parent / "ward/base.sal", app.parent / "ward/right.sal"
        original = {path: path.read_bytes() for path in (base, right)}
        fixture = self.source.with_name("input.txt")
        fixture.write_bytes(b"synthetic-long\n")
        # (저장한 편집, reload의 답) 같은 바이트와 실패한 리로드(선언 추가, 함께 고친 다른 파일의 구문 오류, 새 import)는
        # 판을 만들지 않으므로 기록·사건·교체 지점을 바꾸지 않는다. 시작할 때 읽은 파일 그대로 실행한다.
        attempts = (({}, "source is unchanged"),
                    ({base: original[base] + b"fn extra() -> i32 {\n    1\n}\n"},
                     "declarations, contracts or type layout changed; restart required"),
                    ({base: original[base].replace(b"n * 2", b"n * 3"), right: original[right].replace(b"100 / n", b"100 /")},
                     f"edited source failed checking [E_SYNTAX] at {right}:4:"),
                    ({right: original[right].replace(b"import ward.base;", b"import ward.base;\nimport ward.extra;")},
                     "the linked source files, their module names, imports or load order changed; restart required"))

        def session(record, binary=None):
            with self.live_debugger("--record", record, "--input", fixture, program=app, state=state,
                                    binary=binary) as (child, prompt):
                prompt("b 2:3")
                self.assertIn("[breakpoint] ward.base::scale", prompt("c"))
                replies = []
                for edits, _ in attempts:
                    for path, data in edits.items(): path.write_bytes(data)
                    replies.append(prompt("reload"))
                    for path in edits: path.write_bytes(original[path])
                prompt("d 2:3")
                out, err = child.communicate(b"c\n", timeout=10)
            self.assertEqual((child.returncode, out), (0, b"read 14\n20\n40\n"), err)
            return replies
        record = self.source.with_name("edited.salrec")
        for (_, expected), reply in zip(attempts, session(record)):
            self.assertIn(expected, reply)
        self.assertEqual(unseal(record)[1], record_payload(app, texts, b"synthetic-long\n", sources=sources, flags=4,
                                                           outcome=struct.pack("<Bi", 1, 14), events=[(1, 3, 0)]))
        self.assertNotIn("replayable", json.loads(self.recorded("replay", record, "--info", state=state).stdout))
        # 직전 판 CLI는 같은 세션의 reload를 모두 거부한다. 리로드가 한 번도 적용되지 않은 기록은 평문까지 같다.
        if baseline := self.record_reload_baseline():
            old = self.source.with_name("edited-old.salrec")
            self.assertTrue(all("cannot reload" in reply for reply in session(old, baseline)))
            self.assertEqual(unseal(old), unseal(record))
        # 기록은 시작할 때의 해시를 담으므로 모듈을 고치면 재생하지 않고, 되돌리면 재생한다.
        base.write_bytes(original[base].replace(b"n * 2", b"n * 3"))
        stale = self.recorded("replay", record, "--input", fixture, state=state)
        self.assertEqual((stale.returncode, stale.stdout, stale.stderr), (2, b"", b"salus: replay source has changed\n"))
        base.write_bytes(original[base])
        for args in ([], ["--debug"]):
            again = self.recorded("replay", record, *args, "--input", fixture, stdin=b"c\n", state=state)
            self.assertEqual((again.returncode, again.stdout), (0, b"read 14\n20\n40\n"), again.stderr)

    # 기록하는 연결 세션의 리로드(twins 트리: 0 app, 1 ward.left, 2 ward.right)다. 적용한 판마다 정지 지점과 그 판의
    # 결합 식별값·파일별 해시를 담은 여러 판 v2 기록이 되며, v1의 교체 지점 기록처럼 결정적으로 재생하지 않는다.
    REVISED_INFO = {"version": 2, "engine": "mir", "input": "empty", "sources": 3, "debugger": False, "replayable": False}

    def twin_texts(self, root):
        return [(root / "src" / name).read_bytes() for name in ("app.sal", "ward/left.sal", "ward/right.sal")]

    def twin_sources(self, texts):
        return [(name, sha_hex(text)) for name, text in zip((b"", b"ward.left", b"ward.right"), texts)]

    def refuses_revised_replay(self, record, root, state, message=None):
        """여러 판 기록은 --sources-from 없이는 소스·입력을 읽기 전에 거부한다. 소스 트리를 치워도 같은 안내이고 기록은 바뀌지
        않는다. 순번을 담은 완주 기록과 끝난 자리를 담은 중단 기록은 원문 저장소가 필요하다는 안내(NEEDS_SOURCES), 순번 없는
        기록은 이전 문구다.
        직전 판 판독기는 v2의 리로드 표지를 모르므로 메타데이터부터 안전하게 거부한다."""
        message = message or self.INTERRUPTED
        hidden = root.with_name(root.name + " hidden")
        root.rename(hidden)
        original = record.read_bytes()
        try:
            for args in ([], ["--engine", "ast"], ["--engine", "mir"], ["--debug"], ["--debug", "--trace-mir"],
                         ["--source", hidden / "src/app.sal"], ["--trace-tasks"]):
                with self.subTest(record=record.name, args=args):
                    refused = self.recorded("replay", record, *args, stdin=b"c\n", state=state)
                    self.assertEqual((refused.returncode, refused.stdout, refused.stderr), (2, b"", message))
            channel = self.editor("replay", record, "--debug", "--editor", state=state)
            self.assertEqual(channel.wait(), (2, b"", message))
            self.assertIsNone(channel.next())
            if baseline := self.record_reload_baseline():
                for query in (["--info"], ["--info", "--debug-sources", "1"], [], ["--debug"]):
                    old = self.old(baseline, "replay", record, *query, stdin=b"c\n", state=state)
                    self.assertEqual((old.returncode, old.stdout, old.stderr), (2, b"", self.UNSUPPORTED), query)
            for name, tool, _ in self.baselines():
                old = self.old(tool, "replay", record, "--info", state=state)
                self.assertEqual((old.returncode, old.stdout, old.stderr), (2, b"", self.UNSUPPORTED), name)
        finally:
            hidden.rename(root)
        self.assertEqual(record.read_bytes(), original)

    def revised_info(self, record, state, **fields):
        info = dict(self.REVISED_INFO, **fields)
        for query in (["--info"], ["--info", "--debug-sources", "1"]):
            shown = self.recorded("replay", record, *query, state=state)
            self.assertEqual((shown.returncode, json.loads(shown.stdout), shown.stderr), (0, info, b""), query)
        brief = self.recorded("replay", record, "--info", "--debug-sources", "1", "--summary", state=state)
        self.assertEqual((brief.returncode, json.loads(brief.stdout), brief.stderr), (0, self.summary_of(info), b""))

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_linked_debug_record_applies_reloads_and_saves_every_revision_of_the_files(self):
        state = self.key_state()
        _, unseal = self.aead()
        root = self.twins()
        app, left, right = (root / "src" / name for name in ("app.sal", "ward/left.sal", "ward/right.sal"))
        first = self.twin_texts(root)
        edited_left, edited_right = first[1].replace(b"n + n", b"n * 10"), first[2].replace(b"n + n", b"n * 100")
        record = self.source.with_name("revisions.salrec")
        order = self.site_order(root / "twins.salproj")
        with self.live_debugger("--record", record, program=root / "twins.salproj", state=state) as (child, prompt):
            prompt("b 1:5")
            self.assertIn(f"[breakpoint] ward.left::twice at {left}:5:5 (task 1, frame", prompt("c"))
            self.assertIn("source is unchanged", prompt("reload"))
            # 함께 고친 다른 파일의 오류는 어느 파일도 적용하지 않고 교체 지점을 남기지 않는다.
            left.write_bytes(edited_left)
            right.write_bytes(first[2].replace(b"let k: i32 = n + n;", b"let k: i32 = n +;"))
            self.assertIn(f"edited source failed checking [E_SYNTAX] at {right}:4:", prompt("reload"))
            right.write_bytes(first[2])
            self.assertIn("(revision 2)", prompt("reload"))
            self.assertRegex(prompt("bt"), re.escape(f"#0 ward.left::twice at {left}:5:5 (frame ") + r"\d+, revision 1\)")
            # 진행 중이던 호출은 옛 본문으로 끝나고, 다음 호출은 판 2의 본문에서 멈춘다.
            self.assertIn(f"[breakpoint] ward.left::twice at {left}:5:5", prompt("c"))
            self.assertIn("  n: i32 = 2\n  k: i32 = 20\n", prompt("locals"))
            right.write_bytes(edited_right)
            self.assertIn("(revision 3)", prompt("reload"))
            # 판 1의 바이트로 되돌린 편집도 새 판이다.
            left.write_bytes(first[1])
            self.assertIn("(revision 4)", prompt("reload"))
            prompt("d 1:5")
            out, err = child.communicate(b"c\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"2\n2\n20\n200\n102\n101\n"), err)
        self.assertTrue(err.endswith(b"[program finished]\n"), err)
        header, plain = unseal(record)
        self.assertEqual((header, record.stat().st_mode & 0o777), (b"SALREC02", 0o600))
        # 교체 지점: (태스크, 편집 시점의 프레임 리비전, 파일, 행, 열, 게시한 판의 파일 바이트)
        revisions = [(1, 1, 1, 5, 5, [first[0], edited_left, first[2]]),
                     (1, 2, 1, 5, 5, [first[0], edited_left, edited_right]),
                     (1, 2, 1, 5, 5, [first[0], first[1], edited_right])]
        # 실행 순번: 첫 정지는 left.sal:5:5의 첫 통과, 두 번째·세 번째 리로드는 같은 정지(두 번째 통과)다.
        sequences = [self.sequence_of(order, left, 5, 5, 1)] + [self.sequence_of(order, left, 5, 5, 2)] * 2
        self.assertEqual(plain, record_payload(app, first, sources=self.twin_sources(first), flags=4 | 16 | self.SEQUENCED,
                                               outcome=self.NO_OUTCOME, tail=revision_tail(revisions, sequences)))
        self.revised_info(record, state, events=0, interrupted=False, sourcesFrom=True, reloads=[
            {"task": "1", "revision": 1, "source": 1, "line": 5, "column": 5, "changed": [1], "sequence": str(sequences[0])},
            {"task": "1", "revision": 2, "source": 1, "line": 5, "column": 5, "changed": [2], "sequence": str(sequences[1])},
            {"task": "1", "revision": 2, "source": 1, "line": 5, "column": 5, "changed": [1], "sequence": str(sequences[2])}])
        self.refuses_revised_replay(record, root, state, self.NEEDS_SOURCES)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_linked_debug_record_keeps_a_reload_before_the_program_starts_and_a_reloaded_interruption(self):
        state = self.key_state()
        _, unseal = self.aead()
        root = self.twins()
        left, right = root / "src/ward/left.sal", root / "src/ward/right.sal"
        first = self.twin_texts(root)
        edited_left, edited_right = first[1].replace(b"n + n", b"n * 10"), first[2].replace(b"n + n", b"n * 100")
        app = root / "src/app.sal"
        order = self.site_order(app)
        at_right = self.sequence_of(order, right, 5, 5)
        # 첫 프롬프트에서 적용한 리로드는 정지 지점이 없으므로 태스크·파일·행·열·순번이 0이고, 프로그램은 처음부터 판 2다.
        early = self.source.with_name("early.salrec")
        with self.live_debugger("--record", early, program=app, state=state) as (child, prompt):
            left.write_bytes(edited_left)
            self.assertIn("(revision 2)", prompt("reload"))
            out, err = child.communicate(b"c\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"10\n2\n20\n4\n102\n101\n"), err)
        self.assertEqual(unseal(early)[1], record_payload(
            app, first, sources=self.twin_sources(first), flags=4 | 16 | self.SEQUENCED, outcome=self.NO_OUTCOME,
            tail=revision_tail([(0, 1, 0, 0, 0, [first[0], edited_left, first[2]])], [0])))
        self.revised_info(early, state, events=0, interrupted=False, sourcesFrom=True, reloads=[
            {"task": "0", "revision": 1, "source": 0, "line": 0, "column": 0, "changed": [1], "sequence": "0"}])
        left.write_bytes(first[1])
        # 첫 프롬프트에서 적용한 뒤 정지에서 다시 적용하면 그 정지의 프레임은 실행을 시작한 판 2의 것이다. 판독기·인코더가
        # 조인 순서 규칙(태스크 0은 앞부분에만, 그 뒤 정지의 프레임 리비전은 시작한 판 이상)을 작성기의 실제 이력이 지킨다.
        both = self.source.with_name("early-then-stop.salrec")
        with self.live_debugger("--record", both, program=app, state=state) as (child, prompt):
            left.write_bytes(edited_left)
            self.assertIn("(revision 2)", prompt("reload"))
            prompt("b 2:5")
            self.assertIn(f"[breakpoint] ward.right::twice at {right}:5:5", prompt("c"))
            right.write_bytes(edited_right)
            self.assertIn("(revision 3)", prompt("reload"))
            prompt("d 2:5")
            out, err = child.communicate(b"c\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"10\n2\n20\n200\n102\n101\n"), err)
        self.assertEqual(unseal(both)[1], record_payload(
            app, first, sources=self.twin_sources(first), flags=4 | 16 | self.SEQUENCED, outcome=self.NO_OUTCOME,
            tail=revision_tail([(0, 1, 0, 0, 0, [first[0], edited_left, first[2]]),
                                (1, 2, 2, 5, 5, [first[0], edited_left, edited_right])], [0, at_right])))
        self.revised_info(both, state, events=0, interrupted=False, sourcesFrom=True, reloads=[
            {"task": "0", "revision": 1, "source": 0, "line": 0, "column": 0, "changed": [1], "sequence": "0"},
            {"task": "1", "revision": 2, "source": 2, "line": 5, "column": 5, "changed": [2], "sequence": str(at_right)}])
        left.write_bytes(first[1])
        # 리로드한 뒤 q나 명령 입력의 EOF로 멈추면 관찰한 앞부분과 교체 지점, 끝난 자리를 담은 중단 기록이다(결과 없음).
        # 그 정지에서 적용한 리로드의 교체 지점과 끝난 자리는 같은 정지(태스크·프레임 리비전·파일·행·열·순번)다.
        kept = self.source.with_name("stopped-kept")
        kept.mkdir()
        (kept / sha_hex(edited_right).decode()).write_bytes(edited_right)
        for label, ending in (("q", b"q\n"), ("eof", b"")):
            with self.subTest(label):
                right.write_bytes(first[2])
                stopped = self.source.with_name(f"stopped-{label}.salrec")
                with self.live_debugger("--record", stopped, program=app, state=state) as (child, prompt):
                    prompt("b 2:5")
                    self.assertIn(f"[breakpoint] ward.right::twice at {right}:5:5", prompt("c"))
                    right.write_bytes(edited_right)
                    self.assertIn("(revision 2)", prompt("reload"))
                    out, err = child.communicate(ending, timeout=10)
                self.assertEqual((child.returncode, out), (0, b"2\n"), err)
                self.assertTrue(err.endswith(b"[session ended; program stopped]\n"), err)
                self.assertEqual(unseal(stopped)[1], record_payload(
                    app, first, sources=self.twin_sources(first), flags=4 | 16 | 32 | self.SEQUENCED,
                    outcome=self.end_outcome("site", at_right, 1, 1, 2, 5, 5),
                    tail=revision_tail([(1, 1, 2, 5, 5, [first[0], first[1], edited_right])], [at_right])))
                self.revised_info(stopped, state, events=0, interrupted=True, sourcesFrom=True, reloads=[
                    {"task": "1", "revision": 1, "source": 2, "line": 5, "column": 5, "changed": [2],
                     "sequence": str(at_right)}], end=self.end_info("site", at_right, 1, 1, 2, 5, 5))
                # 원문 저장소로 끝난 자리까지 재생한다. 디스크는 판 1이므로 판 2의 right.sal만 저장소에서 읽는다.
                right.write_bytes(first[2])
                again = self.recorded("replay", stopped, "--sources-from", kept, state=state)
                self.assertEqual((again.returncode, again.stdout, again.stderr),
                                 (0, b"2\n", self.reached("site", f"{right}:5:5")))
        right.write_bytes(first[2])
        self.refuses_revised_replay(early, root, state, self.NEEDS_SOURCES)
        self.refuses_revised_replay(self.source.with_name("stopped-q.salrec"), root, state, self.NEEDS_SOURCES)

    @unittest.skipUnless(os.name == "posix", "editor bridge")
    def test_linked_editor_record_negotiates_revisions_with_record_reload_and_saves_them(self):
        state = self.key_state()
        _, unseal = self.aead()
        root = self.twins()
        app, left, right = (root / "src" / name for name in ("app.sal", "ward/left.sal", "ward/right.sal"))
        first = self.twin_texts(root)
        edited_left = first[1].replace(b"n + n", b"n * 10")
        at_left = self.sequence_of(self.site_order(app), left, 5, 5)

        def digest():
            return linked_digest([path.read_bytes() for path in (app, left, right)]).decode()

        def opened(target, *commands, binary=None):
            args = ["debug", "--editor", "--record", target, app]
            channel = self.editor(*args, state=state, binary=binary)
            ready = channel.next()
            channel.send("sources 1", *commands)
            self.assertEqual([channel.next()["event"] for _ in range(3)], ["source"] * 3)
            channel.send("go")
            return channel, ready
        first_call = lambda e: e["event"] == "site" and e.get("source") == 1 and e["line"] == 5  # noqa: E731
        # 판을 협상하지 않은 직전 판 클라이언트에는 이전과 같은 거부만 보내고 교체 지점을 남기지 않는다.
        plain = self.source.with_name("unnegotiated.salrec")
        old, ready = opened(plain)
        self.assertEqual((ready["hotReload"], ready["linkedSources"], ready["recordReload"], "linkedReload" in ready),
                         (False, 3, 1, False))
        self.assertNotIn("revision", old.drive(first_call))
        left.write_bytes(edited_left)
        old.send(f"reload {digest()}")
        refused = old.next()
        self.assertEqual(refused, {"event": "reloaded", "status": "linked", "revision": 1, "hash": ready["hash"],
                                   "lines": ready["lines"]})
        left.write_bytes(first[1])
        old.send("go")
        self.assertIsNone(old.drive())
        code, out, err = old.wait()
        self.assertEqual((code, out), (0, b"2\n2\n4\n4\n102\n101\n"), err)
        self.assertTrue(all("revision" not in e or e["event"] in ("ready", "reloaded") for e in old.seen))
        self.assertEqual(unseal(plain)[1], record_payload(app, first, sources=self.twin_sources(first), flags=4,
                                                          outcome=self.NO_OUTCOME))
        # 직전 판 CLI는 같은 세션에서 recordReload를 알리지 않는 것 말고는 같은 바이트를 보내고 같은 평문을 남긴다.
        if baseline := self.record_reload_baseline():
            parent = self.source.with_name("unnegotiated-old.salrec")
            channel, old_ready = opened(parent, binary=baseline)
            self.assertEqual(old_ready, {k: v for k, v in ready.items() if k != "recordReload"})
            channel.drive(first_call)
            left.write_bytes(edited_left)
            channel.send(f"reload {digest()}")
            self.assertEqual(channel.next(), refused)
            left.write_bytes(first[1])
            channel.send("go")
            self.assertIsNone(channel.drive())
            self.assertEqual(channel.wait()[:2], (0, b"2\n2\n4\n4\n102\n101\n"))
            self.assertEqual(unseal(parent), unseal(plain))
        # revisions 1로 협상한 클라이언트는 일반 세션과 같은 판 이벤트를 받고, 적용한 판만 교체 지점이 된다.
        record = self.source.with_name("negotiated.salrec")
        channel, ready = opened(record, "revisions 1")
        channel.drive(first_call)
        left.write_bytes(edited_left)
        right.write_bytes(first[2].replace(b"let k: i32 = n + n;", b"let k: i32 = n +;"))
        channel.send(f"reload {digest()}")
        failed = channel.next()
        self.assertEqual({k: failed[k] for k in ("status", "source", "line", "code", "revision")},
                         {"status": "compile", "source": 2, "line": 4, "code": "E_SYNTAX", "revision": 1})
        right.write_bytes(first[2])
        channel.send("reload " + "0" * 64)
        self.assertEqual(channel.next()["status"], "stale")
        channel.send(f"reload {digest()}")
        applied = channel.next()
        self.assertEqual((applied["status"], applied["revision"], applied["hash"]),
                         ("applied", 2, linked_digest([first[0], edited_left, first[2]]).decode()))
        self.assertEqual([(s["id"], s["hash"], s["size"]) for s in applied["sources"]],
                         [(i, sha_hex(text).decode(), len(text)) for i, text in enumerate([first[0], edited_left, first[2]])])
        # 다음 호출은 판 2의 본문이다. 그 정지에서 편집기를 닫으면 교체 지점을 담은 중단 기록이다.
        channel.send("go")
        second = channel.drive(lambda e: first_call(e) and e.get("revision") == 2)
        self.assertEqual(second["source"], 1)
        channel.close()
        code, out, err = channel.wait()
        self.assertEqual((code, out), (0, b"2\n2\n"), err)
        # 끝난 자리는 left.sal 5행의 두 번째 통과이고 그 프레임은 판 2에서 시작했다.
        at_second = self.sequence_of(self.site_order(app), left, 5, 5, 2)
        self.assertEqual(unseal(record)[1], record_payload(
            app, first, sources=self.twin_sources(first), flags=4 | 16 | 32 | self.SEQUENCED,
            outcome=self.end_outcome("site", at_second, 1, 2, 1, 5, 5),
            tail=revision_tail([(1, 1, 1, 5, 5, [first[0], edited_left, first[2]])], [at_left])))
        left.write_bytes(first[1])
        self.revised_info(record, state, events=0, interrupted=True, sourcesFrom=True, reloads=[
            {"task": "1", "revision": 1, "source": 1, "line": 5, "column": 5, "changed": [1], "sequence": str(at_left)}],
            end=self.end_info("site", at_second, 1, 2, 1, 5, 5))
        self.refuses_revised_replay(record, root, state, self.NEEDS_SOURCES)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_linked_debug_record_checks_destinations_before_effects_and_never_overwrites_at_publication(self):
        root = self.source.parent
        app = self.linked_tree(root / "linked")
        fresh = root / "fresh state"
        fixture = root / "input.txt"
        fixture.write_bytes(b"synthetic-long\n")
        kept = root / "kept.salrec"
        kept.write_bytes(b"previous contents")
        kept.chmod(0o640)
        dangling, aimed, folder = root / "dangling.salrec", root / "aimed.salrec", root / "folder.salrec"
        dangling.symlink_to(root / "nowhere")
        aimed.symlink_to(kept)
        folder.mkdir()
        exists = b"salus: recording already exists; choose a new filename\n"
        # 목적지·입력이 잘못되면 배너·프로그램 출력·키 없이 끝난다.
        for target, args, message in ((kept, [], exists), (dangling, [], exists), (aimed, [], exists), (folder, [], exists),
                                      (root / "missing/new.salrec", [], b"salus: cannot write in the recording directory\n"),
                                      (root / "new.salrec", ["--input", root / "absent.txt"],
                                       b"salus: cannot read program input file\n")):
            with self.subTest(target=target.name, args=args):
                refused = self.recorded("debug", "--record", target, *(args or ["--input", fixture]), app, stdin=b"c\n",
                                        state=fresh)
                self.assertEqual((refused.returncode, refused.stdout, refused.stderr), (2, b"", message))
        broken = root / "broken"
        shutil.copytree(app.parent, broken)
        (broken / "ward/base.sal").write_text("module ward.base;\nexport fn scale(\n", encoding="utf-8")
        invalid = self.recorded("debug", "--record", root / "new.salrec", broken / "app.sal", stdin=b"c\n", state=fresh)
        self.assertEqual((invalid.returncode, invalid.stdout), (1, b""))
        self.assertIn(b"[E_SYNTAX]", invalid.stderr)
        self.assertFalse((root / "new.salrec").exists())
        self.assertFalse(fresh.exists())
        self.assertEqual((kept.read_bytes(), kept.stat().st_mode & 0o777), (b"previous contents", 0o640))
        self.assertEqual((os.readlink(dangling), (root / "nowhere").exists()), (str(root / "nowhere"), False))
        self.assertEqual(list(folder.iterdir()), [])

        # 두 세션이 같은 빈 목적지로 시작하면 먼저 게시한 세션만 이긴다. 진 세션은 0이 아닌 종료와 안내로 끝나고 이긴 파일은 그대로다.
        state = root / "race state"
        target = root / "race.salrec"
        with self.live_debugger("--record", target, "--input", fixture, program=app, state=state) as (first, _):
            with self.live_debugger("--record", target, "--input", fixture, program=app, state=state) as (second, _):
                out, err = first.communicate(b"c\n", timeout=10)
                self.assertEqual((first.returncode, out), (0, b"read 14\n20\n40\n"), err)
                won = target.read_bytes()
                out, err = second.communicate(b"c\n", timeout=10)
                self.assertEqual((second.returncode, out), (2, b"read 14\n20\n40\n"), err)
                # 프로그램은 끝났지만(그 알림 뒤) 기록은 게시하지 못했다고 마지막 줄에서 알린다.
                self.assertTrue(err.endswith(b"[program finished]\n" + exists), err)
        self.assertEqual((target.read_bytes(), target.stat().st_mode & 0o777), (won, 0o600))
        self.assertEqual(json.loads(self.recorded("replay", target, "--info", state=state).stdout)["events"], 1)
        # 세션 도중 목적지에 생긴 심볼릭 링크·디렉터리·파일은 완주·중단·패닉 어느 쪽에서도 덮어쓰지 않는다.
        panicking = root / "panic.txt"
        panicking.write_bytes(b"synthetic\n")
        for label, commands, data in (("symlink", b"c\n", fixture), ("directory", b"b 0:10\nc\nq\n", fixture),
                                      ("file", b"c\n", panicking)):
            with self.subTest(appearing=label):
                target = root / f"appearing-{label}.salrec"
                with self.live_debugger("--record", target, "--input", data, program=app, state=state) as (child, _):
                    if label == "symlink": target.symlink_to(root / "elsewhere")
                    elif label == "directory": target.mkdir()
                    else:
                        target.write_bytes(b"winner")
                        target.chmod(0o640)
                    out, err = child.communicate(commands, timeout=10)
                self.assertEqual(child.returncode, 2, err)
                self.assertTrue(err.endswith(exists), err)
                if label == "symlink":
                    self.assertEqual((os.readlink(target), (root / "elsewhere").exists()), (str(root / "elsewhere"), False))
                elif label == "directory":
                    self.assertEqual(list(target.iterdir()), [])
                else:
                    self.assertEqual((target.read_bytes(), target.stat().st_mode & 0o777), (b"winner", 0o640))
        self.assertEqual([p.name for p in root.glob(".salus-rec-*")], [])

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_linked_editor_record_is_established_by_the_source_table_and_saves_the_observed_prefix(self):
        _, unseal = self.aead()
        root = self.source.parent
        app = self.linked_tree(root / "linked")
        texts, sources = linked_sources(app.parent)
        fresh = root / "fresh state"
        # 소스 목록 판 1을 승인하지 않은 클라이언트와는 세션이 성립하지 않는다. 프로그램을 시작하지 않고 기록·키도 만들지 않는다.
        for label, commands in (("legacy go", ("panic on", "go")), ("closed before the table", ()),
                                ("malformed rule", ("bp x",))):
            with self.subTest(label):
                never = root / "never.salrec"
                channel = self.editor("debug", "--editor", "--record", never, app, state=fresh, stdin=b"synthetic-long\n")
                ready = channel.next()
                self.assertEqual((ready["event"], ready["linkedSources"], ready["hotReload"]), ("ready", 4, False))
                channel.send(*commands)
                channel.close()
                code, out, err = channel.wait()
                if label == "legacy go":
                    self.assertEqual(code, 1)
                    self.assertTrue(err.startswith(os.fsencode(f"{app}:2:8: [E_MODULE_UNSUPPORTED] this editor debugger "
                                                               "cannot show the files")), err)
                else:
                    self.assertEqual((code, err), (0, b"salus: no recording was saved: the editor closed the debug session "
                                                      b"before accepting linked source table 1\n"))
                self.assertEqual(out, b"")
                self.assertIsNone(channel.next())
                self.assertFalse(never.exists())
        self.assertFalse(fresh.exists())

        def established(target, state, *extra, stdin=b"synthetic-long\nunused tail"):
            channel = self.editor("debug", "--editor", "--record", target, *extra, app, state=state, stdin=stdin)
            self.assertEqual(channel.next()["linkedSources"], 4)
            channel.send("sources 1")
            table = [channel.next() for _ in range(4)]
            self.assertEqual([(s["event"], s["id"], s["module"], s["hash"]) for s in table],
                             [("source", i, name.decode(), digest.decode()) for i, (name, digest) in enumerate(sources)])
            return channel
        # 목록을 받은 뒤 go 전에 닫으면 세션은 성립했으므로 사건·입력 없는 중단 기록이고 끝난 자리는 첫 go 전이다. 키는 이때
        # 처음 만든다.
        target = root / "table.salrec"
        channel = established(target, fresh)
        channel.close()
        self.assertEqual(channel.wait(), (0, b"", b""))
        key = fresh / "salus/record.key"
        self.assertEqual(key.stat().st_mode & 0o777, 0o600)
        self.assertEqual(unseal(target, key.read_bytes())[1], record_payload(
            app, texts, sources=sources, flags=4 | 32, outcome=self.end_outcome("start")))
        right = app.parent / "ward/right.sal"
        fixture = root / "established.txt"
        fixture.write_bytes(b"synthetic-long\n")
        at_module = self.sequence_of(self.site_order(app, "--input", fixture), right, 4, 5)

        state = self.key_state()
        at_right = lambda e: e["event"] == "site" and e.get("source") == 3 and e["line"] == 4  # noqa: E731
        for label, setup, stop, stdin, expected, end in (
                ("closed at a module statement", (), at_right, b"synthetic-long\nunused tail", (0, b"read 14\n20\n"),
                 ("site", at_module, 1, 1, 3, 4, 5)),
                ("closed at the panic", ("panic on",), lambda e: e["event"] == "panic", b"synthetic\n", (0, b"read 9\n40\n"),
                 ("panic", at_module + 1, 1, 1, 3, 4, 21))):
            with self.subTest(label):
                target = root / (label.replace(" ", "-") + ".salrec")
                channel = established(target, state, stdin=stdin)
                channel.send(*setup, "go")
                event = channel.drive(stop)
                self.assertEqual((event["source"], event["line"]), (3, 4))
                channel.close()
                code, out, err = channel.wait()
                self.assertEqual((code, out), expected, err)
                self.assertNotIn(b"E_RUNTIME", err)
                self.assertEqual(unseal(target)[1], record_payload(app, texts, stdin.split(b"\n")[0] + b"\n", sources=sources,
                                                                   flags=4 | 32, outcome=self.end_outcome(*end, events=1),
                                                                   events=[(1, 3, 0)]))
        # 끝까지 진행한 편집기 세션은 완주 기록이다. 패닉에서 계속하면 원래 진단으로 끝난다. 프로그램 입력은 표준 입력뿐이다.
        for data, setup, extra in ((b"synthetic-long\n", (), ("--embed-input",)), (b"synthetic\n", ("panic on",), ())):
            with self.subTest(data=data):
                target, ran = root / f"editor-{len(data)}.salrec", root / f"editor-run-{len(data)}.salrec"
                channel = established(target, state, *extra, stdin=data + b"unused tail")
                channel.send(*setup, "go")
                self.assertIsNone(channel.drive())
                code, out, err = channel.wait()
                run = self.recorded("run", "--record", ran, "--engine", "mir", *extra, app, stdin=data + b"unused tail",
                                    state=state)
                self.assertEqual((code, out), (run.returncode, run.stdout), err)
                self.assertTrue(err.endswith(run.stderr), err)
                self.assertEqual(unseal(target)[1], unseal(ran)[1])
                self.assertEqual(unseal(target)[1], record_payload(app, texts, data, sources=sources, flags=4, embed=bool(extra),
                                                                   outcome=self.LINKED_OUTCOMES[data], events=[(1, 3, 0)]))
        # 편집기 재생: 완주 기록은 협상한 읽기 전용 디버거로 열고, 중단 기록은 끝난 패닉 정지까지 같은 디버거로 연다.
        complete, stopped = root / "editor-15.salrec", root / "closed-at-the-panic.salrec"
        channel = self.editor("replay", complete, "--debug", "--editor", state=state)
        self.assertEqual(channel.next()["linkedSources"], 4)
        channel.send("sources 1")
        self.assertEqual([channel.next()["event"] for _ in range(4)], ["source"] * 4)
        channel.send("go")
        self.assertIsNone(channel.drive())
        self.assertEqual(channel.wait()[:2], (0, b"read 14\n20\n40\n"))
        fixture.write_bytes(b"synthetic\n")
        channel = self.editor("replay", stopped, "--input", fixture, "--debug", "--editor", state=state)
        self.assertEqual(channel.next()["replayEnd"], 1)
        channel.send("sources 1", "ends 1")
        self.assertEqual([channel.next()["event"] for _ in range(4)], ["source"] * 4)
        channel.send("go")
        last = channel.drive(lambda e: "recordingEnd" in e)
        self.assertEqual({k: last[k] for k in ("event", "source", "line", "column", "kind", "recordingEnd")},
                         {"event": "panic", "source": 3, "line": 4, "column": 21, "kind": "division", "recordingEnd": "stop"})
        channel.send("go")
        self.assertIsNone(channel.next())
        self.assertEqual(channel.wait(), (0, b"read 9\n40\n", b"audit:read 9\n" + self.reached("panic", f"{right}:4:21")))

    # 기록하는 편집기 세션이 프로그램 입력(5행의 io::read_line)을 기다리는 동안의 중지와 실제 입력 EOF다. 입력 길이 n에
    # 대해 결과는 100 / (n - 5) - 25이므로 다섯 바이트 줄("fives" 또는 "half\n")은 가져온 모듈(단일 소스면 시작 소스)에서
    # 0으로 나눈다. 단일 소스 트리는 같은 줄 번호의 v1 기록이다.

    def waiting_tree(self, linked):
        root = self.source.parent / ("waiting-linked" if linked else "waiting-single")
        (root / "care").mkdir(parents=True)
        body = "fn code(n: i32) -> i32 {\n    100 / (n - 5) - 25\n}\n"
        (root / "care/reply.sal").write_text("module care.reply;\nexport " + body, encoding="utf-8")
        entry = root / "app.sal"
        entry.write_text("module waiting;\n" + ("import care.reply;\n" if linked else "// 연결한 트리와 같은 줄 번호다.\n") +
                         "fn main() -> i32 {\n    io::println(\"waiting\");\n    let line = io::read_line();\n"
                         "    io::println(line);\n    trace::audit(\"finished\");\n    io::println(\"after\");\n"
                         f"    {'reply::' if linked else ''}code(text::byte_len(line))\n}}\n" + ("" if linked else body),
                         encoding="utf-8")
        if not linked: return entry, [entry.read_bytes()], None
        return (entry, *linked_sources(root, [("", "app.sal"), ("care.reply", "care/reply.sal")]))

    def waiting_end(self, entry):
        """waiting_tree의 연결 트리가 5행의 io::read_line()에서 입력을 기다리다 끝난 자리다. 순번은 그때까지의 정지 수(5행 사이트의
        순번), 위치는 읽기 명령의 열이다. (끝난 자리 결과 바이트, --info의 end, 표준 오류의 끝난 자리 한 줄)이다."""
        empty = entry.with_name("empty.txt")
        empty.write_bytes(b"")
        sequence = self.sequence_of(self.site_order(entry, "--input", empty), entry, 5, 5)
        column = entry.read_text(encoding="utf-8").splitlines()[4].index("io::read_line") + 1
        return (self.end_outcome("input", sequence, 1, 1, 0, 5, column), self.end_info("input", sequence, 1, 1, 0, 5, column),
                self.reached("input", f"{entry}:5:{column}"))

    def waiting_session(self, entry, target, state, control="pipe", early=b""):
        """기록하는 편집기 세션을 열어 io::read_line()의 문장(5행)에서 go를 보낸다. 프로그램 입력은 열어 둔다."""
        channel = self.editor("debug", "--editor", "--record", target, "--embed-input", entry, state=state, stdin=None,
                              control=control)
        if early: channel.feed(early)
        ready = channel.next()
        if ready.get("linkedSources"):
            channel.send("sources 1")
            self.assertEqual([channel.next()["event"] for _ in range(ready["linkedSources"])], ["source"] * 2)
        channel.send("go")
        self.assertIsNotNone(channel.drive(lambda e: e["event"] == "site" and e["line"] == 5))
        channel.send("go")
        return channel

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_recorded_editor_session_waiting_for_input_ends_on_control_eof_before_any_later_input(self):
        import time
        state = self.key_state()
        _, unseal = self.aead()
        for linked in (True, False):
            entry, texts, sources = self.waiting_tree(linked)
            # (경우, 명령 채널 전송, 읽어 간 앞부분, 닫기 전에 쌓은 명령, 닫은 뒤에 보낸 입력)
            for label, control, prefix, queued, late in (
                    ("closed while empty", "pipe", b"", (), b""),
                    ("closed after a partial line", "pipe", b"half", (), b""),
                    ("queued command then closed", "pipe", b"half", ("panic on", "watch 1"), b""),
                    ("input written after the close", "pipe", b"half", (), b"LATE\n"),
                    ("half-closed socket", "socket", b"", (), b"LATE\n")):
                with self.subTest(linked=linked, case=label):
                    target = entry.parent / (label.replace(" ", "-") + ".salrec")
                    channel = self.waiting_session(entry, target, state, control)
                    if prefix:
                        channel.feed(prefix)
                        channel.drained()  # 처리계가 이 바이트를 읽어 갔고 다음 바이트를 기다린다.
                    channel.send(*queued)
                    channel.close()
                    channel.feed(late)  # 이미 닫힌 명령 채널이 그 뒤에 온 입력보다 앞선다.
                    started = time.monotonic()
                    # 편집기의 강제 종료(2초 뒤 SIGKILL)를 기다리지 않고 스스로 끝난다. 뒤의 출력·감사·결과는 없다.
                    self.assertEqual(channel.wait(), (0, b"waiting\n", b""))
                    self.assertLess(time.monotonic() - started, 1.5)
                    # 입력을 기다리던 읽기를 끝난 자리로 담아 그 자리까지 재생한다. 연결한 프로그램(v2)과 같이 이 판부터
                    # 단일 소스(v1)의 중단 기록도 끝난 자리를 담는다.
                    outcome, _, line = self.waiting_end(entry)
                    self.assertEqual(unseal(target), (b"SALREC02" if linked else b"SALREC01", record_payload(
                        entry, texts, prefix, sources=sources, flags=4 | 32, embed=True, outcome=outcome)))
                    again = self.recorded("replay", target, state=state)
                    self.assertEqual((again.returncode, again.stdout, again.stderr), (0, b"waiting\n", line))

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_recorded_editor_session_at_the_pending_command_limit_still_sees_eof_and_ends_on_more_commands(self):
        import threading
        state = self.key_state()
        _, unseal = self.aead()
        entry, texts, sources = self.waiting_tree(True)
        limit = 1 << 20  # mir_debug.cpp의 pending_limit다. 무시되는 1024바이트 줄로 정확히 채운다.
        line = b"#" * 1023 + b"\n"
        overflow = (b"salus: the debug session ended: the editor sent more than 1 MiB of commands while the program "
                    b"waited for input\n")
        # (경우, 보낼 명령 바이트, 다 보낸 뒤 명령 채널을 닫는지, 표준 오류)
        for label, size, close, err in (("exactly at the limit, then closed", limit, True, b""),
                                        ("one more line beyond the limit", limit + len(line), False, overflow)):
            with self.subTest(label):
                target = entry.parent / (label.split(",")[0].replace(" ", "-") + ".salrec")
                channel = self.waiting_session(entry, target, state)
                channel.feed(b"half")
                channel.drained()
                writer = threading.Thread(target=channel.send, args=(*[line.decode()[:-1]] * (size // len(line)),))
                writer.start()
                writer.join(10)
                self.assertFalse(writer.is_alive())
                if close: channel.close()
                # 상한에서도 명령 채널을 지켜보므로 EOF는 일반 중지이고, 더 온 명령은 순서대로 보관할 수 없어 같은 중단으로 끝난다.
                self.assertEqual(channel.wait(), (0, b"waiting\n", err))
                outcome, _, line = self.waiting_end(entry)
                self.assertEqual(unseal(target)[1], record_payload(entry, texts, b"half", sources=sources, flags=4 | 32,
                                                                   embed=True, outcome=outcome))
                again = self.recorded("replay", target, state=state)
                self.assertEqual((again.returncode, again.stdout, again.stderr), (0, b"waiting\n", line))

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_recorded_editor_session_keeps_program_eof_pending_input_and_queued_commands_while_control_stays_open(self):
        state = self.key_state()
        _, unseal = self.aead()
        for linked in (True, False):
            entry, texts, sources = self.waiting_tree(linked)
            # (경우, 시작할 때 이미 보낸 입력, 기다리는 동안 보낸 입력(뒤에 EOF), 기다리는 동안 보낸 명령)
            for label, early, waiting, queued in (
                    ("empty input at EOF", b"", b"", ()),
                    ("unterminated line at EOF", b"", b"half", ()),
                    ("input pending before the read", b"half\nunused tail\n", None, ()),
                    ("queued panic on and a line at EOF", b"", b"fives", ("panic on",))):
                with self.subTest(linked=linked, case=label):
                    stem = label.replace(" ", "-")
                    target, ran = entry.parent / f"{stem}.salrec", entry.parent / f"{stem}-run.salrec"
                    channel = self.waiting_session(entry, target, state, early=early)
                    if waiting is not None:
                        if waiting:
                            channel.feed(waiting)
                            channel.drained()
                        channel.send(*queued)
                        channel.end_input()
                    self.assertIsNone(channel.drive())
                    code, out, err = channel.wait()
                    # 같은 입력의 MIR run --record와 같은 완주 기록이다. 소비하지 않은 뒷부분은 기록에 없다.
                    run = self.recorded("run", "--record", ran, "--engine", "mir", "--embed-input", entry,
                                        stdin=early or waiting, state=state)
                    self.assertEqual((code, out), (run.returncode, run.stdout), err)
                    self.assertTrue(err.endswith(run.stderr), err)
                    self.assertIn(b"audit:finished\n", err)
                    self.assertEqual(unseal(target), unseal(ran))
                    # 기다리는 동안 받은 panic on은 버리지 않고 다음 정지에서 처리하므로 가져온 모듈의 패닉에서 한 번 멈춘다.
                    panics = [e for e in channel.seen if e["event"] == "panic"]
                    self.assertEqual(len(panics), 1 if queued else 0)
                    if queued: self.assertEqual((panics[0].get("source", 0), panics[0]["line"]), (1 if linked else 0, 3 if linked else 12))
        self.assertEqual(self.recorded("replay", entry.parent / "unterminated-line-at-EOF.salrec", state=state).stdout,
                         b"waiting\nhalf\nafter\n")

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_v2_interrupted_flag_accepts_only_an_outcome_free_mir_session_and_v1_debug_records_are_unchanged(self):
        state = self.key_state()
        seal, unseal = self.aead()
        app = self.linked_tree(self.source.parent / "linked")
        texts, sources = linked_sources(app.parent)
        record = self.source.with_name("crafted.salrec")

        def craft(header=b"SALREC02", **fields):
            seal(record, header, record_payload(app, texts, b"synthetic-long\n", sources=sources, embed=True,
                                                events=[(1, 3, 0)], **fields))
        craft(flags=4 | 32, outcome=self.NO_OUTCOME)
        shutil.rmtree(app.parent)  # 메타데이터와 거부는 소스 없이 판단한다.
        expected = (b'{"version":2,"engine":"mir","input":"embedded","events":1,"sources":4,"debugger":false,'
                    b'"replayable":false,"interrupted":true,"reloads":[]}\n')
        for query in (["--info"], ["--info", "--debug-sources", "1"]):
            info = self.recorded("replay", record, *query, state=state)
            self.assertEqual((info.returncode, info.stdout, info.stderr), (0, expected, b""))
        brief = self.recorded("replay", record, "--info", "--debug-sources", "1", "--summary", state=state)
        self.assertEqual((brief.returncode, brief.stdout, brief.stderr),
                         (0, expected.replace(b'"reloads":[]', b'"reloadCount":0'), b""))
        # 끝난 자리가 없는(이 판 이전의 CLI가 쓴) 중단 기록은 메타데이터가 이전과 같고, 재생은 소스·입력을 읽기 전에 이 판으로
        # 다시 기록하라는 문구로 거부한다(원문 저장소·엔진과 무관하다).
        for args in ([], ["--debug"], ["--engine", "ast"], ["--sources-from", self.source.parent]):
            refused = self.recorded("replay", record, *args, stdin=b"c\n", state=state)
            self.assertEqual((refused.returncode, refused.stdout, refused.stderr), (2, b"", self.OLD_INTERRUPTED))
        reload_tail = struct.pack("<I", 1) + struct.pack("<QIII", 0, 1, 0, 0) + struct.pack("<I", 0)
        for label, header, fields in (
                ("AST session", b"SALREC02", dict(flags=32, outcome=self.NO_OUTCOME)),
                ("with a result", b"SALREC02", dict(flags=4 | 32, outcome=struct.pack("<Bi", 1, 14))),
                ("with a panic", b"SALREC02", dict(flags=4 | 32, outcome=struct.pack("<BIII", 2, 3, 4, 21))),
                # v2의 교체 지점은 v1의 20바이트 배치가 아니다(파일 번호와 판의 해시가 붙는다).
                ("v1 reload marker layout", b"SALREC02", dict(flags=4 | 16 | 32, outcome=self.NO_OUTCOME, tail=reload_tail)),
                ("unknown flag", b"SALREC02", dict(flags=4 | 32 | 64, outcome=self.NO_OUTCOME)),
                ("v1 envelope", b"SALREC01", dict(flags=4 | 32, outcome=self.NO_OUTCOME)),
                # 끝난 자리(결과 3)는 결과 없는 연결 MIR 중단 기록에만 온다.
                ("an end without the interrupted flag", b"SALREC02",
                 dict(flags=4, outcome=self.end_outcome("site", 6, 1, 1, 0, 10, 5, events=1))),
                ("an end of an AST session", b"SALREC02",
                 dict(flags=32, outcome=self.end_outcome("site", 6, 1, 1, 0, 10, 5, events=1))),
                ("an end in a v1 envelope", b"SALREC01",
                 dict(flags=4 | 32, outcome=self.end_outcome("site", 6, 1, 1, 0, 10, 5, events=1)))):
            with self.subTest(label):
                craft(header, **fields)
                for query in (["--info"], ["--info", "--debug-sources", "1"], ["--info", "--debug-sources", "1", "--summary"], []):
                    bad = self.recorded("replay", record, *query, state=state)
                    self.assertEqual((bad.returncode, bad.stdout, bad.stderr), (2, b"", self.UNSUPPORTED))
        # 단일 소스 디버그 세션의 v1 기록(중단·완주·핫 리로드 없는 단계 실행)은 이전 CLI와 평문이 같다.
        self.write(program('let s = io::read_line(); io::println(text::byte_len(s));'))
        for i, commands in enumerate((b"q\n", b"s\nq\n", b"c\nabc\n", b"")):
            for name, tool, _ in self.baselines():
                with self.subTest(v1=commands, baseline=name):
                    new, old = self.source.with_name(f"new-{i}-{name}.salrec"), self.source.with_name(f"old-{i}-{name}.salrec")
                    after = self.recorded("debug", "--record", new, self.source, stdin=commands, state=state)
                    before = self.old(tool, "debug", "--record", old, self.source, stdin=commands, state=state)
                    self.assertEqual((after.returncode, after.stdout, after.stderr),
                                     (before.returncode, before.stdout, before.stderr))
                    self.assertEqual(unseal(new), unseal(old))
                    self.assertEqual(unseal(new)[0], b"SALREC01")

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_v2_reload_markers_carry_each_revision_and_malformed_revisions_are_refused(self):
        state = self.key_state()
        seal, _ = self.aead()
        app = self.linked_tree(self.source.parent / "linked")
        texts, sources = linked_sources(app.parent)
        record = self.source.with_name("revised.salrec")
        # 판 2는 ward.base(2번), 판 3은 ward.right(3번)를 바꾸고, 판 4는 두 파일을 판 1의 바이트로 되돌린다.
        second = [texts[0], texts[1], texts[2] + b"// 2\n", texts[3]]
        third = [texts[0], texts[1], second[2], texts[3] + b"// 3\n"]
        valid = [(1, 1, 2, 3, 5, second), (1, 2, 3, 4, 17, third), (1, 3, 0, 10, 23, texts)]

        def craft(tail, flags=4 | 16, header=b"SALREC02", outcome=struct.pack("<Bi", 1, 14)):
            seal(record, header, record_payload(app, texts, b"synthetic-long\n", sources=sources, embed=True, flags=flags,
                                                outcome=outcome, events=[(1, 3, 0)], tail=tail))
        craft(revision_tail(valid))
        shutil.rmtree(app.parent)  # 메타데이터와 거부는 소스 없이 판단한다.
        expected = (b'{"version":2,"engine":"mir","input":"embedded","events":1,"sources":4,"debugger":false,'
                    b'"replayable":false,"interrupted":false,"reloads":['
                    b'{"task":"1","revision":1,"source":2,"line":3,"column":5,"changed":[2]},'
                    b'{"task":"1","revision":2,"source":3,"line":4,"column":17,"changed":[3]},'
                    b'{"task":"1","revision":3,"source":0,"line":10,"column":23,"changed":[2,3]}]}\n')
        for query in (["--info"], ["--info", "--debug-sources", "1"]):
            info = self.recorded("replay", record, *query, state=state)
            self.assertEqual((info.returncode, info.stdout, info.stderr), (0, expected, b""))
        brief = self.recorded("replay", record, "--info", "--debug-sources", "1", "--summary", state=state)
        self.assertEqual((brief.returncode, brief.stdout, brief.stderr),
                         (0, b'{"version":2,"engine":"mir","input":"embedded","events":1,"sources":4,"debugger":false,'
                             b'"replayable":false,"interrupted":false,"reloadCount":3}\n', b""))
        for args in ([], ["--debug"], ["--engine", "ast"]):
            refused = self.recorded("replay", record, *args, stdin=b"c\n", state=state)
            self.assertEqual((refused.returncode, refused.stdout, refused.stderr), (2, b"", self.INTERRUPTED))
        # 중단 표지와 함께여도 같다(결과 없음).
        craft(revision_tail(valid[:1]), flags=4 | 16 | 32, outcome=self.NO_OUTCOME)
        info = json.loads(self.recorded("replay", record, "--info", state=state).stdout)
        self.assertEqual((info["interrupted"], info["reloads"]),
                         (True, [{"task": "1", "revision": 1, "source": 2, "line": 3, "column": 5, "changed": [2]}]))
        # 첫 `go` 전의 리로드(태스크 0)는 앞부분에만 오고 프레임 리비전이 교체 직전의 판이다. 그 뒤 정지의 프레임은 실행을
        # 시작한 판(여기서는 3) 이후에 만들어진 것이다.
        craft(revision_tail([(0, 1, 0, 0, 0, second), (0, 2, 0, 0, 0, third), (1, 3, 1, 4, 5, texts)]))
        info = json.loads(self.recorded("replay", record, "--info", state=state).stdout)
        self.assertEqual([(m["task"], m["revision"], m["source"]) for m in info["reloads"]], [("0", 1, 0), ("0", 2, 0), ("1", 3, 1)])

        def marker(task=1, revision=1, file=2, line=3, column=5, identity=None, digests=None, revised=second):
            identity = linked_digest(revised) if identity is None else identity
            digests = [sha_hex(text) for text in revised] if digests is None else digests
            return struct.pack("<QIIII", task, revision, file, line, column) + identity + b"".join(digests)
        one = lambda *body: struct.pack("<I", len(body)) + b"".join(body) + struct.pack("<I", 0)  # noqa: E731
        good = marker()
        early = marker(task=0, file=0, line=0, column=0)
        for label, tail, fields in (
                ("file out of range", one(marker(file=4)), {}),
                ("uppercase identity", one(marker(identity=linked_digest(second).upper())), {}),
                ("short digest", one(marker(digests=[sha_hex(t) for t in second[:3]] + [b"0" * 63])), {}),
                ("missing digest", one(marker(digests=[sha_hex(t) for t in second[:3]])), {}),
                ("unchanged files", one(marker(revised=texts, identity=linked_digest(second))), {}),
                ("identity of the previous revision", one(marker(identity=linked_digest(texts))), {}),
                ("frame revision 0", one(marker(revision=0)), {}),
                ("frame revision after the reload", one(marker(revision=2)), {}),
                ("stop of a later revision", one(good, marker(revision=3, revised=third)), {}),
                ("same bytes twice", one(good, marker(revision=2)), {}),
                ("task 0 with a position", one(marker(task=0)), {}),
                ("task 0 with a file", one(marker(task=0, line=0, column=0)), {}),
                # 작성기는 정지 지점 없는 리로드를 첫 `go` 전에만, 그때의 현재 판을 프레임 리비전으로 남긴다.
                ("task 0 after a stop", one(good, marker(task=0, revision=2, file=0, line=0, column=0, revised=third)), {}),
                ("task 0 before the current revision", one(early, marker(task=0, revision=1, file=0, line=0, column=0,
                                                                         revised=third)), {}),
                ("stop in a frame older than the start", one(early, marker(revision=1, revised=third)), {}),
                ("task without a line", one(marker(line=0)), {}),
                ("line beyond int", one(marker(line=2**31)), {}),
                ("v1 marker layout", one(struct.pack("<QIII", 1, 1, 3, 5)), {}),
                ("no markers", one(), {}),
                ("trailing byte", one(good) + b"\0", {}),
                ("AST session", one(good), dict(flags=16)),
                ("native recording", one(good), dict(flags=16 | 64)),
                ("interrupted with a result", one(good), dict(flags=4 | 16 | 32)),
                ("v1 envelope", one(good), dict(header=b"SALREC01"))):
            with self.subTest(label):
                craft(tail, **fields)
                for query in (["--info"], ["--info", "--debug-sources", "1"], ["--info", "--debug-sources", "1", "--summary"], []):
                    bad = self.recorded("replay", record, *query, state=state)
                    self.assertEqual((bad.returncode, bad.stdout, bad.stderr), (2, b"", self.UNSUPPORTED))

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_summary_of_a_recording_with_many_reload_points_stays_small(self):
        # 상세 --info는 교체 지점마다 한 항목이므로 기록 크기에 비례하지만, 요약은 그 수만 쓰므로 161바이트 이하다.
        state = self.key_state()
        seal, _ = self.aead()
        self.write(program("io::println(1);"))
        text = self.source.read_bytes()
        record = self.source.with_name("many.salrec")
        prefix = b'{"version":1,"engine":"mir","input":"empty","events":0,"replayable":false,"interrupted":false,'
        # v1: 40 MiB 기록에 가까운 교체 지점 2,000,000개(평문 40 MB)와, 자릿수가 가장 긴 값의 교체 지점 50,000개
        for count, (task, line) in ((2_000_000, (1, 4)), (50_000, (2**64 - 1, 2**31 - 1))):
            with self.subTest(count=count):
                marker = lambda i: struct.pack("<QIII", task, i + 1, line, line)  # noqa: E731
                tail = struct.pack("<I", count) + b"".join(map(marker, range(count))) + struct.pack("<I", 0)
                seal(record, b"SALREC01", record_payload(self.source.absolute(), [text], flags=4 | 16,
                                                         outcome=self.NO_OUTCOME, tail=tail))
                brief = self.recorded("replay", record, "--info", "--debug-sources", "1", "--summary", state=state)
                self.assertEqual((brief.returncode, brief.stdout, brief.stderr),
                                 (0, prefix + b'"reloadCount":%d}\n' % count, b""))
                self.assertLessEqual(len(brief.stdout), 161)
                if count == 50_000:
                    detailed = self.recorded("replay", record, "--info", "--debug-sources", "1", state=state)
                    self.assertEqual(detailed.stdout.count(b'"task":"18446744073709551615"'), count)
                    self.assertGreater(len(detailed.stdout), count * 85)
        # v2: 파일 4개의 여러 판 기록에 교체 지점 20,000개(판 1과 판 2를 번갈아 게시한다)
        app = self.linked_tree(self.source.parent / "linked")
        texts, sources = linked_sources(app.parent)
        second = [texts[0], texts[1], texts[2] + b"// 2\n", texts[3]]
        revised = [(1, 1, 2, 3, 5, second if i % 2 == 0 else texts) for i in range(20_000)]
        seal(record, b"SALREC02", record_payload(app, texts, sources=sources, flags=4 | 16, outcome=self.NO_OUTCOME,
                                                 tail=revision_tail(revised)))
        brief = self.recorded("replay", record, "--info", "--debug-sources", "1", "--summary", state=state)
        self.assertEqual((brief.returncode, brief.stdout, brief.stderr),
                         (0, b'{"version":2,"engine":"mir","input":"empty","events":0,"sources":4,"debugger":false,'
                             b'"replayable":false,"interrupted":false,"reloadCount":20000}\n', b""))
        detailed = json.loads(self.recorded("replay", record, "--info", "--debug-sources", "1", state=state).stdout)
        self.assertEqual([m["changed"] for m in detailed["reloads"][:2]], [[2], [2]])
        self.assertEqual(len(detailed["reloads"]), 20_000)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_single_source_reload_recording_numbers_its_stops_in_the_v1_marker_layout(self):
        # 단일 소스의 교체 지점은 이전 판의 20바이트(태스크, 프레임 리비전, 행, 열) 뒤에 실행 순번 8바이트와 게시한 판의
        # SHA-256(64자리)을 더한 92바이트이고, 표지 128(순번)이 붙는다. 직전 판까지의 v1 판독기는 v1의 128을 거부한다.
        state = self.key_state()
        _, unseal = self.aead()
        original = "module solo;\nfn pick() -> i32 {\n    let n: i32 = 1;\n    n\n}\nfn main() {\n    io::println(pick());\n}\n"
        self.write(original)
        first = self.source.read_bytes()
        record = self.source.with_name("solo.salrec")
        with self.live_debugger("--record", record, state=state) as (child, prompt):
            prompt("b 4")
            prompt("c")
            self.write(original.replace("= 1", "= 2"))
            self.assertIn("(revision 2)", prompt("reload"))
            out, err = child.communicate(b"c\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"1\n"), err)
        at = self.sequence_of(self.site_order(self.source), self.source, 4, 5)
        tail = (struct.pack("<I", 1) + struct.pack("<QIIIQ", 1, 1, 4, 5, at) + sha_hex(self.source.read_bytes()) +
                struct.pack("<I", 0))
        self.assertEqual(unseal(record), (b"SALREC01", record_payload(self.source.absolute(), [first], flags=4 | 16 | 128,
                                                                      outcome=self.NO_OUTCOME, tail=tail)))
        info = self.recorded("replay", record, "--info", state=state)
        self.assertEqual(info.stdout, b'{"version":1,"engine":"mir","input":"empty","events":0,"replayable":false,'
                                      b'"interrupted":false,"reloads":[{"task":"1","revision":1,"line":4,"column":5,'
                                      b'"sequence":"' + str(at).encode() + b'"}],"sourcesFrom":true}\n')
        brief = self.recorded("replay", record, "--info", "--debug-sources", "1", "--summary", state=state)
        self.assertEqual((brief.returncode, brief.stdout, brief.stderr),
                         (0, b'{"version":1,"engine":"mir","input":"empty","events":0,"replayable":false,'
                             b'"interrupted":false,"reloadCount":1,"sourcesFrom":true}\n', b""))
        # 직전 판들의 CLI는 순번 표지를 단 v1 기록을 다른 종류로 오인하지 않고 거부한다.
        for baseline in (self.record_reload_baseline(), self.single_source_replay_baseline()):
            if not baseline: continue
            for query in (["--info"], ["--info", "--debug-sources", "1"], []):
                old = self.old(baseline, "replay", record, *query, state=state)
                self.assertEqual((old.returncode, old.stdout, old.stderr), (2, b"", b"salus: invalid or unsupported recording\n"))

    def test_exploration_finds_a_lost_update_and_replays_it_on_all_three_engines(self):
        source = ROOT / "examples/lost_update.sal"
        for order in ("receiver-first", "sender-first", "deadline-first", "store-first", "load-first"):
            clean = invoke("run", "--schedule", order, "--trace-result", source)
            self.assertEqual((clean.returncode, clean.stdout, clean.stderr), (0, "", "result i32:2\n"))
        reports = []
        for engine in ("ast", "mir"):
            run = invoke("run", "--engine", engine, "--explore-schedules", source)
            self.assertEqual(run.returncode, 1, run)
            report = json.loads(run.stdout)
            reports.append(report)
            self.assertEqual(report["status"], "panic")
            self.assertGreater(report["runs"], 1)
            self.assertEqual(report["failure"]["code"], "E_RUNTIME")
            self.assertEqual(source.read_text().splitlines()[report["failure"]["line"] - 1].strip(), "assert(count == 2);")
            witness = report["failure"]["schedulePath"]
            replay = invoke("run", "--engine", engine, "--schedule-path", witness, source)
            self.assertEqual((replay.returncode, replay.stdout, replay.stderr), (1, "", run.stderr))
        self.assertEqual(reports[0], reports[1])
        binary = self.source.parent / "race native"
        self.assertEqual(invoke("build", "-o", binary, "--schedule-path", witness, source).returncode, 0)
        for args, expected in [((), 1), (("--schedule-path", witness), 1), (("--schedule", "store-first"), 0)]:
            native = subprocess.run([binary, *args], capture_output=True, text=True, timeout=10)
            self.assertEqual((native.returncode, native.stdout, native.stderr), (expected, "", run.stderr if expected else ""))
        session = subprocess.run([BINARY, "debug", "--schedule-path", witness, source],
                                 input="panic on\nc\nlocals\nc\n", text=True, capture_output=True, timeout=10)
        self.assertEqual(session.returncode, 1)
        self.assertIn("count: i32 = 1", session.stderr)

    def test_exploration_reports_exact_tree_depth_and_run_limits(self):
        # spawn 후 자식을 선택하면 자식이 끝난다. 부모를 선택하면
        # join 전에 선택이 한 번 더 주어지며 가능한 완료 결과는 두 가지다.
        self.write("module small; async fn child() {} async fn main() { task::scope(async |s| { s.spawn(child()); }).await; }")
        for depth, limit, runs, cut_depth, cut_runs in [(0, 1, 1, True, False), (1, 3, 2, True, False),
                (2, 1, 1, False, True), (2, 2, 2, False, True), (2, 3, 3, False, False), (9, 20, 3, False, False)]:
            with self.subTest(depth=depth, limit=limit):
                r = invoke("run", "--explore-schedules", "--schedule-depth", depth, "--max-schedules", limit, self.source)
                b = json.loads(r.stdout)
                self.assertEqual((r.returncode, r.stderr), (3 if cut_depth or cut_runs else 0, ""))
                self.assertEqual((b["runs"], b["depthLimit"], b["runLimit"]), (runs, cut_depth, cut_runs))
                self.assertEqual(b["outcomes"], [{"result": None, "runs": runs, "schedulePath": "v1"}])
        for token in ("v1.2/2", "v1.1/3", "v1.1/2.0/2"):
            r = invoke("run", "--schedule-path", token, self.source)
            self.assertEqual(r.returncode, 2, r)
            self.assertIn("schedule", r.stderr)
        for token in ("", "v2", "v1.", "v1.0/1", "v1.00/2", "v1.0/02", "v1.-1/2", "v1.0/2 ",
                      "v1.18446744073709551616/2"):
            self.assertEqual(invoke("run", "--schedule-path", token, self.source).returncode, 2, token)
        for args in [("--max-schedules", "2"), ("--explore-schedules", "--max-schedules", "0"),
                     ("--explore-schedules", "--schedule-depth", "-1"), ("--explore-schedules", "--schedule-path", "v1"),
                     ("--schedule-path", "v1", "--schedule", "receiver-first")]:
            self.assertEqual(invoke("run", *args, self.source).returncode, 2, args)

    def test_replay_fingerprint_binds_exact_source_and_input_across_backends(self):
        source = 'module identity; fn main() { let line = io::read_line(); io::println("ran"); }\r\n'
        self.source.write_bytes(source.encode())
        fixture = self.source.parent / "고정 입력 $x.bin"
        data = "한글\r\n".encode() + b"\xff\x00" * 20000
        fixture.write_bytes(data)
        source_hash = hashlib.sha256(source.encode()).hexdigest()
        combined = hashlib.sha256(b"salus-replay-input-v1\n" + source_hash.encode() + data).hexdigest()
        expected = "v1." + source_hash + "." + combined
        for engine in ("ast", "mir"):
            search = invoke("run", "--engine", engine, "--explore-schedules", "--fingerprint", "--input", fixture, self.source)
            self.assertEqual((search.returncode, search.stderr), (0, ""), search)
            report = json.loads(search.stdout)
            self.assertEqual((report["fingerprint"], report["outcomes"][0]["schedulePath"]), (expected, "v1"))
        self.assertNotIn("fingerprint", json.loads(invoke("run", "--explore-schedules", self.source).stdout))
        guard = ["--schedule-path", "v1", "--expect-replay", expected]
        binary = self.source.parent / "pinned binary"
        self.assertEqual(invoke("build", "-o", binary, *guard, self.source).returncode, 0)
        ir = invoke("emit-llvm", *guard, self.source)
        self.assertEqual(ir.returncode, 0)
        # 고정한 경로와 지문은 진입 래퍼의 두 상수 인수다. 그런 실행 파일은 기록하지 않는다(탐색 보고서가 재현한다).
        constants = dict(re.findall(r'(@\.str\.\d+) = private unnamed_addr constant \[\d+ x i8\] c"([^"]*)\\00"', ir.stdout))
        pinned = re.search(r"call i32 @salus_tasks_main_native\(.*, ptr (@\.str\.\d+), ptr (@\.str\.\d+), "
                           r"ptr @\.str\.\d+, i64 \d+\)", ir.stdout)
        self.assertEqual([constants[name] for name in pinned.groups()], ["v1", expected])
        refused = subprocess.run([binary, "--record", self.source.parent / "pinned.salrec"], capture_output=True,
                                 text=True, timeout=10)
        self.assertEqual((refused.returncode, refused.stdout, refused.stderr),
                         (2, "", "salus: --record requires an ordinary run with an optional named schedule\n"))
        self.assertFalse((self.source.parent / "pinned.salrec").exists())

        def compare(args, status, stdout, stderr):
            for engine in ("ast", "mir"):
                run = invoke("run", "--engine", engine, *guard, *args, self.source)
                self.assertEqual((run.returncode, run.stdout, run.stderr), (status, stdout, stderr), run)
            native = subprocess.run([binary, *args], capture_output=True, text=True, timeout=10)
            self.assertEqual((native.returncode, native.stdout, native.stderr), (status, stdout, stderr), native)

        compare(["--input", fixture], 0, "ran\n", "")
        fixture.write_bytes(data[:-1])
        compare(["--input", fixture], 2, "", "salus: replay input has changed\n")
        compare([], 2, "", "salus: replay input has changed\n")
        fixture.write_bytes(data)
        compare(["--input", fixture], 0, "ran\n", "")
        self.source.write_bytes(source.encode().replace(b"\r\n", b"\n"))
        original_binary = binary.read_bytes()
        for action in (["run"], ["run", "--engine", "mir"], ["debug"], ["emit-llvm"], ["build", "-o", binary]):
            run = invoke(*action, *guard, self.source)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (2, "", "salus: replay source has changed\n"))
        self.assertEqual(binary.read_bytes(), original_binary)

    def test_replay_fingerprint_handles_empty_bytes_and_rejects_invalid_usage(self):
        self.write(program('io::println("ok");'))
        report = json.loads(invoke("run", "--explore-schedules", "--fingerprint", self.source).stdout)
        fingerprint = report["fingerprint"]
        guard = ["--schedule-path", "v1", "--expect-replay", fingerprint]
        self.assertEqual(invoke("run", *guard, self.source).stdout, "ok\n")
        empty = self.source.parent / "empty"
        empty.touch()
        self.assertEqual(invoke("run", "--input", empty, *guard, self.source).stdout, "ok\n")
        for args in (["--fingerprint"], ["--expect-replay", fingerprint], [*guard, "--expect-replay", fingerprint],
                     ["--explore-schedules", "--fingerprint", "--fingerprint"], ["--schedule-path", "v1", "--expect-replay", fingerprint.upper()],
                     ["--schedule-path", "v1", "--expect-replay", fingerprint[:-1]]):
            result = invoke("run", *args, self.source)
            self.assertEqual((result.returncode, result.stdout), (2, ""))

    # 스케줄마다 같은 입력 파일로 다시 시작한다. 탐색 모드에서는 프로그램 출력·audit 없이 보고서만 낸다.
    def test_each_schedule_starts_with_the_same_input_and_only_the_report_is_printed(self):
        self.write("""module input;
async fn writer(cell: AtomicI32, n: i32) { cell.store(n); }
async fn main() -> i32 {
    let cell = AtomicI32::new(0);
    task::scope(async |s| { s.spawn(writer(cell, 4)); s.spawn(writer(cell, 9)); }).await;
    let line = io::read_line();
    io::println(line); trace::audit("PRIVATE-AUDIT");
    assert(text::field(line, "|", 0) == "PRIVATE-INPUT");
    cell.load()
}""")
        fixture = self.source.parent / "고정 입력 $x.txt"
        fixture.write_text("PRIVATE-INPUT|\n", encoding="utf-8")
        runs = []
        for engine in ("ast", "mir"):
            r = invoke("run", "--engine", engine, "--explore-schedules", "--max-schedules", "2000",
                       "--schedule-depth", "64", "--input", fixture, self.source)
            self.assertEqual((r.returncode, r.stderr), (0, ""), r)
            self.assertNotIn("PRIVATE", r.stdout)
            report = json.loads(r.stdout)
            self.assertEqual(report["status"], "complete")
            self.assertEqual([o["result"] for o in report["outcomes"]], [4, 9])
            self.assertEqual(sum(o["runs"] for o in report["outcomes"]), report["runs"])
            runs.append(report)
            for outcome in report["outcomes"]:
                check = invoke("run", "--engine", engine, "--input", fixture, "--trace-result", "--schedule-path",
                               outcome["schedulePath"], self.source)
                self.assertEqual((check.returncode, check.stdout, check.stderr),
                    (0, "PRIVATE-INPUT|\n\n", f"audit:PRIVATE-AUDIT\nresult i32:{outcome['result']}\n"))
        self.assertEqual(runs[0], runs[1])
        empty = invoke("run", "--explore-schedules", self.source)
        self.assertEqual((empty.returncode, json.loads(empty.stdout)["status"]), (1, "panic"))
        self.assertEqual(invoke("run", "--explore-schedules", "--input", str(fixture) + ".missing", self.source).returncode, 2)

    def test_double_panic_in_a_parked_task_stops_other_cleanup(self):
        self.write(GUARDS + '''
struct Bomb { ~Bomb() { trace::audit("secondary"); assert(false); } }
async fn explode(ch: Channel<i32>) { let b = Bomb {}; ch.recv().await; }
async fn wait(ch: Channel<i32>) { let g = make("after-halt"); ch.recv().await; }
async fn fail_child() { assert(false); }
async fn main() {
    let ch = channel::bounded(1);
    task::scope(async |s| {
        s.spawn(explode(ch)); s.spawn(wait(ch)); s.spawn(fail_child());
    }).await;
}''')
        for schedule in ("sender-first", "receiver-first"):
            run = invoke("run", "--schedule", schedule, self.source)
            self.assertEqual((run.returncode, run.stdout), (1, ""), run.stderr)
            self.assertRegex(run.stderr, r"^audit:secondary\n.+:5:\d+: \[E_RUNTIME\] double panic while unwinding: assertion failed\n$")

    def test_schedule_exploration_keeps_destructors_synchronous(self):
        self.write("""module guard_schedule;
struct Guard {
    cell: AtomicI32;
    ~Guard() { let prior = self.cell.load(); self.cell.store(prior + 1); }
}
async fn make(cell: AtomicI32) { let guard = Guard { cell: cell }; }
async fn main() -> i32 {
    let cell = AtomicI32::new(0);
    task::scope(async |s| { s.spawn(make(cell)); s.spawn(make(cell)); }).await;
    cell.load()
}""")
        for engine in ("ast", "mir"):
            run = invoke("run", "--engine", engine, "--explore-schedules", self.source)
            self.assertEqual((run.returncode, run.stderr), (0, ""), run)
            report = json.loads(run.stdout)
            self.assertEqual((report["status"], report["runs"]), ("complete", 15))
            self.assertEqual(report["outcomes"], [{"result": 2, "runs": 15, "schedulePath": "v1"}])

    def test_schedule_replay_detects_unconsumed_choices_even_after_double_panic(self):
        self.write("""module double_panic;
struct Bomb { ~Bomb() { assert(false); } }
fn main() { let bomb = Bomb {}; assert(false); }
""")
        binary = self.source.parent / "double panic"
        self.assertEqual(invoke("build", "-o", binary, "--schedule-path", "v1", self.source).returncode, 0)
        for token, expected, message in (("v1", 1, "double panic"), ("v1.0/2", 2, "whole prefix")):
            runs = [invoke("run", "--engine", engine, "--schedule-path", token, self.source) for engine in ("ast", "mir")]
            runs.append(subprocess.run([binary, "--schedule-path", token], capture_output=True, text=True, timeout=10))
            for run in runs:
                self.assertEqual((run.returncode, run.stdout), (expected, ""), run)
                self.assertIn(message, run.stderr)

    def test_struct_move_between_blocks_calls_and_returns(self):
        self.effects((ROOT / "examples/guards.sal").read_text(encoding="utf-8"),
                     ["stdout:first", "audit:first", "audit:second", "stdout:done"])
        self.effects(GUARDS + '''
fn give(g: Guard) -> Guard post(r: r.label == "result") {
    { let local = make("local"); return g; }
}
fn main() {
    let result = give(make("result"));
    io::println(result.label);
    make("temporary");
    io::println("end");
}''', ["audit:local", "stdout:result", "audit:temporary", "stdout:end", "audit:result"])

    def test_fields_and_partial_initialization_drop_in_order(self):
        decl = GUARDS + '''
struct Pack {
    a: Guard; b: Guard; c: Guard;
    ~Pack() { trace::audit("pack"); }
}
fn stop() -> Guard { assert(false); make("late") }
'''
        self.effects(decl + 'fn main(){ let p = Pack { b: make("b"), a: make("a"), c: make("c") }; }',
                     ["audit:pack", "audit:c", "audit:b", "audit:a"])
        self.effects(decl + 'fn main(){ let p = Pack { b: make("b"), a: make("a"), c: stop() }; }',
                     ["audit:a", "audit:b"], ("assert(false)", "assertion failed"))
        self.effects(GUARDS + 'struct Pair { first: Guard; second: Guard; }\n'
                     'fn main(){ let p = Pair { second: make("b"), first: make("a") }; '
                     'let a = p.first; io::println(p.second.label); }',
                     ["stdout:b", "audit:a", "audit:b"])

    def test_owned_arrays_temporaries_and_call_argument_failures(self):
        self.effects(GUARDS + '''fn main() {
    let none = [make("zero"); 0];
    io::println(none.len());
    let pair = [make("left"), make("right")];
    io::println(pair[1].label);
    let one = [make("one"); 1];
    io::println(one[0].label);
}''', ["audit:zero", "stdout:0", "stdout:right", "stdout:one", "audit:one", "audit:right", "audit:left"])
        self.effects(GUARDS + 'fn consume(a: Guard, n: i32) {}\n'
                     'fn main(){ let outer = make("outer"); consume(make("argument"), 1 / 0); }',
                     ["audit:argument", "audit:outer"], ("/ 0", "i32 division by zero"))

    # pre 실패는 받은 인자를, post 실패는 로컬과 결과를 해제한다. 정리 중 또 패닉하면 double panic이다.
    def test_guard_cleanup_on_contract_and_destructor_failures(self):
        self.effects(GUARDS + 'fn entered(g: Guard) pre(false) { io::println("late"); }\n'
                     'fn main(){ entered(make("parameter")); }', ["audit:parameter"],
                     ("pre(false)", "precondition failed in `entered`"))
        self.effects(GUARDS + 'fn result() -> Guard post(r: false) { '
                     'let local = make("local"); make("result") }\nfn main(){ result(); }',
                     ["audit:local", "audit:result"], ("post(r: false)", "postcondition failed in `result`"))
        bomb = 'struct Bomb { ~Bomb() { trace::audit("bomb"); assert(false); } }\n'
        self.effects(GUARDS + bomb + 'fn main(){ let outer = make("outer"); let bad = Bomb {}; }',
                     ["audit:bomb", "audit:outer"], ("assert(false)", "assertion failed"))
        self.write(GUARDS + bomb + 'fn main(){ let outer = make("outer"); let bad = Bomb {}; assert(1 == 0); }')
        run = invoke("run", self.source)
        self.assertEqual((run.returncode, run.stdout), (1, ""))
        self.assertEqual(run.stderr.splitlines()[:-1], ["audit:bomb"])
        self.assertRegex(run.stderr.splitlines()[-1], r"\[E_RUNTIME\] .*double panic")

    def test_move_errors_and_conditional_paths(self):
        for statement in (
            'let second = g; io::println(g.label);',
            'if true { let inner = g; } io::println(g.label);',
            'let v = if false { g } else { make("x") }; g;',
            'let twice = [g, g];', 'let repeated = [g; 2];',
            'let cloned = g.clone();', 'g; io::println(g.label);',
            'io::println(({ g }).label); io::println(g.label);',
            'let a = [g]; let part = a[0];',
        ):
            with self.subTest(statement=statement):
                self.reject(GUARDS + 'fn main(){ let g = make("PRIVATE-SENTINEL"); ' + statement + '}', "E_MOVE")
        self.effects(GUARDS + 'fn take(b: bool, g: Guard) { if b { let moved = g; return; } '
                     'io::println(g.label); }\nfn main(){ take(true, make("t")); take(false, make("f")); }',
                     ["audit:t", "stdout:f", "audit:f"])
        self.reject(GUARDS + 'struct Held { g: Guard; ~Held() { let moved = self.g; } } fn main() {}', "E_MOVE")
        self.reject(GUARDS + 'fn take(g: Guard) -> Guard post(g.label == "p") { return g; } fn main() {}',
                    "E_MOVE")
        self.reject('module m; struct Token; fn consume(t: Token) -> bool { true } '
                    'fn main(){ let t = Token {}; assert(consume(t)); }', "E_MOVE")

    def test_struct_types_purity_and_trace_protection(self):
        self.effects('''module layout;
export struct Proxy { flag: Flag; }
struct Flag { enabled: bool; }
fn ok(x: Proxy) -> bool { x.flag.enabled }
fn main() {
    if ok(Proxy { flag: Flag { enabled: true } }) { io::println("ok"); }
    if (Flag { enabled: true }).enabled { io::println("ok"); }
}''', ["stdout:ok", "stdout:ok"])
        for definition, body, code in (
            ('struct A { key: i32; }', 'let a = A {};', "E_TYPE"),
            ('struct A { key: i32; }', 'let a = A { key: 1, key: 2 };', "E_NAME"),
            ('struct A { key: i32; }', 'let a = A { other: 1 };', "E_NAME"),
            ('struct A { a: A; }', '', "E_TYPE"),
            ('struct A { b: [B; 2]; } struct B { a: A; }', '', "E_TYPE"),
            ('struct A { ~B() {} }', '', "E_SYNTAX"),
            ('struct A { ~A() {} ~A() {} }', '', "E_SYNTAX"),
            ('struct A; struct B;', 'let x = A {} as B;', "E_TYPE"),
            ('struct A { patient: Phi<str>; }', 'trace::audit(A {patient: Phi::new("PRIVATE-SENTINEL")});', "E_PHI"),
            ('struct A { patient: Phi<str>; ~A() { trace::audit(self.patient); } }', '', "E_PHI"),
            ('', 'trace::audit(1);', "E_TYPE"),
            ('struct A { ~A() { trace::audit("effect"); } } '
             'fn probe() -> bool { let a = A {}; true } fn guarded() pre(probe()) {}', '', "E_TYPE"),
        ):
            with self.subTest(definition=definition, body=body):
                self.reject('module checks; ' + definition + ' fn main(){' + body + '}', code)

    def test_audit_labels_stay_on_one_line_and_keep_unicode_text(self):
        self.effects(program(r'trace::audit("한😀\n\r\t\\\u{7f}\u{85}\u{2028}\u{2029}end");'),
                     [r"audit:한😀\u000a\u000d\u0009\\\u007f\u0085\u2028\u2029end"])

    def test_recursion_limit_still_runs_each_initialized_guard(self):
        source = '''module rec;
struct Guard { ~Guard() { record(); } }
fn record() { trace::audit("drop"); }
fn deep() {
    let current = Guard {};
    deep(); // recurse
}
fn main(){deep();}
'''
        self.effects(source, ["audit:drop"] * 255,
                     ("deep(); // recurse", "recursion limit of 256 nested calls exceeded in `deep`"))

    def test_public_example(self):
        self.valid((ROOT / "examples/prototype.sal").read_text(encoding="utf-8"), "1 g\n0 mm\naccepted\n")

    def test_fixed_arrays_at_bindings_calls_returns_and_branches(self):
        self.valid((ROOT / "examples/arrays.sal").read_text(encoding="utf-8"), "5 mg\n9 mg\n")
        self.valid('''module arrays;
fn row(b: bool) -> [i32; 2] {
    if b { return [7 / 2, -2,]; }
    if b { [99; 2] } else { [8, 9] }
}
fn cell(grid: [[i32; 2]; 2], i: i32) -> i32 { grid[i][1] }
fn empty(grid: [[bool; 0]; 2]) -> i32 { grid[1].len() }
fn main() {
    let grid: [[i32; 2]; 2] = [row(true), row(false)];
    io::println(grid[0][0]);
    io::println(cell(grid.clone(), 1));
    io::println(empty([[], []]));
    let a = [7 / 2, 5];
    io::println(a[0]);
    io::println(["one", "two"][1]);
    let n: i32 = 3;
    io::println([7 / 2, n][0]);
    io::println([n, 7 / 2][1]);
}''', "3\n9\n0\n3.5\ntwo\n3\n3\n")

    # 배열 원소가 인덱스보다 먼저 평가된다. 반복 초기화식은 길이 0이든 최대 길이든 한 번만 평가한다.
    def test_array_evaluation_order_and_compact_repeats(self):
        self.valid('''module order;
fn item(n: i32) -> i32 { io::println(n); n }
fn array() -> [i32; 2] { io::println("array"); [item(4), item(8)] }
fn index() -> i32 { io::println("index"); 1 }
fn main() {
    io::println(array()[index()]);
    let empty = [item(0); 0];
    io::println(empty.len());
    let many = [item(7); 2147483647];
    io::println(many.len());
    io::println(many.clone()[2147483646]);
}''', "array\n4\n8\nindex\n8\n0\n0\n7\n2147483647\n7\n")
        self.valid('''module flow;
fn skip() -> i32 {
    let xs: [i32; 2] = [if true { return 3; } else { return 4; }, 1 / 0];
}
fn main() { io::println(skip()); }''', "3\n")

    def test_array_index_reports_the_opening_bracket_after_prior_output(self):
        for values, index in (("[3, 7]", "-1"), ("[3, 7]", "2"), ("[3, 7]", "2147483647"),
                              ("[3; 0]", "0"), ("[3; 2]", "-2147483648")):
            with self.subTest(values=values, index=index):
                body = f'let xs = {values}; io::println("before");\nlet x = xs[{index}];\nio::println("after");'
                self.runtime_error(program(body), "before\n", 4, 11, "array index out of bounds")
        self.valid(program('let xs: [i32; 2] = [4, 5];\n'
                           'io::println(if false { xs[2] } else { xs[1] });'), "5\n")

    def test_array_shape_element_and_index_types(self):
        for body, code in (
            ("let a = [];", "E_TYPE"), ("let a: [i32; 1] = [];", "E_TYPE"),
            ("let a: [i32; 2] = [1; 3];", "E_TYPE"),
            ("let a: [bool; 2] = [false, 1];", "E_TYPE"),
            ("let a = [1, true];", "E_TYPE"), ("let a = [io::println(1)];", "E_TYPE"),
            ("let a: [void; 0] = [];", "E_TYPE"),
            ("let a = [1; 2147483648];", "E_TYPE"), ("let a: [i32; 999999999999999999999] = [];", "E_TYPE"),
            ("let a = [1, 2]; let x = a[1.0];", "E_TYPE"),
            ("let a = [1, 2]; let x = a[true];", "E_TYPE"),
            ("let a = [1]; let float_index = 0; let x = a[float_index];", "E_TYPE"),
            ("let nums: [i32; 2] = [1, 2]; let x = nums as [i32; 3];", "E_TYPE"),
            ("let nums: [i32; 1] = [1]; let x = nums as [bool; 1];", "E_TYPE"),
            ("let a = [1, 2]; io::println(a);", "E_TYPE"),
            ('let a = [true]; log::info(f"{a}");', "E_TYPE"),
            ("let a = [1, 2]; let x = a.len(1);", "E_TYPE"),
            ("let text = \"abc\"; let x = text[1];", "E_TYPE"),
            ("let a: [i32] = [1];", "E_SYNTAX"), ("let a = [1; -2];", "E_SYNTAX"),
            ("let a = [1; 2.0];", "E_SYNTAX"), ("let a = [1,]; let x = a[];", "E_SYNTAX"),
        ):
            with self.subTest(body=body):
                self.reject(program(body), code)

    def test_array_elements_keep_units_frames_and_phi_protection(self):
        self.valid(program('let p = [Phi::new("PRIVATE-SENTINEL")];\n'
                           'io::println(p.len()); let q: Phi<str> = p.clone()[0];'), "1\n")
        self.valid('''module ratio;
fn ratio(a: [f64[1]; 1]) -> [f64[1]; 1] { a }
fn main() {
    let a: [f64; 1] = [0.25[1]];
    io::println(ratio(a)[0] as f64[%]);
}''', "25 %\n")
        for source in (
            'fn read(a: [f64; 1]) { io::println(a[0] as f64[kg]); } fn main() { read([1[1]]); }',
            'fn read() -> [[f64; 1]; 1] { [[1[1]]] } fn main() { let a = read(); }',
        ):
            self.reject("module ratio; " + source, "E_UNIT")
        for sink in ('io::println(a);', 'log::info(a[0][0]);', 'log::info(f"{a[0]}");',
                     'let b = a as [[str; 1]; 1];', 'let b: [[str; 1]; 1] = a;'):
            with self.subTest(sink=sink):
                self.reject(program('let a = [[Phi::new("PRIVATE-SENTINEL")]]; ' + sink), "E_PHI")
        for body, code in (
            ("let a = [1[mg], 1[g]];", "E_UNIT"),
            ("let a: [f64[s]; 1] = [1[mg]];", "E_UNIT"),
            ("let a = [1[mg]]; let b: [f64[s]; 1] = a;", "E_UNIT"),
            ("let a = if true { [[1]] } else { [[1[1]]] }; let x = a[0][0] as f64[kg];", "E_UNIT"),
            ("let a: [f64; 1] = [1[1]]; let x = a[0] as f64[kg];", "E_UNIT"),
            ("let p = Point3::<Ras>::new(0[mm], 0[mm], 0[mm]); let a: [Point3<Lps>; 1] = [p];", "E_SPACE"),
        ):
            with self.subTest(body=body):
                self.reject(program(body), code)

    def test_inferred_array_nesting_uses_a_bounded_representation(self):
        declarations = ["let a0 = 1;"] + [f"let a{i} = [a{i - 1}];" for i in range(1, 300)]
        self.assertIn("nested too deeply", self.reject(program("\n".join(declarations)), "E_TYPE"))

    def test_contracts_run_on_entry_and_every_normal_return(self):
        self.valid((ROOT / "examples/contracts.sal").read_text(encoding="utf-8"), "4\n")
        self.valid('''module contract;
fn pre(n: i32) -> bool { n >= 0 }
fn post(n: i32) -> i32
    post(r: r == n + 1) pre(pre(n)) post(pre(n))
{
    if n == 0 { return 1; }
    n + 1
}
fn main() post(true) {
    io::println(post(0)); io::println(post(2));
}''', "1\n3\n")
        for body in ("return 0;", "0", "if n > 0 { return 0; } 1"):
            with self.subTest(body=body):
                src = 'module m;\nfn f(n: i32) -> i32\n    post(r: r > 0)\n' + (
                    '{ io::println("body"); ' + body + ' }\nfn main() { io::println(f(1)); }')
                self.runtime_error(src, "body\n", 3, 5, "postcondition failed in `f`")
        self.runtime_error('module m;\nfn f() post(false) { let x: i32 = 1 / 0; }\nfn main(){f();}',
                           "", 2, 37, "i32 division by zero")

    def test_contract_scope_order_and_pure_helpers(self):
        self.valid('''module clauses;
fn f(n: i32) -> i32 post(n: n == 3) post(n == 7) pre(even(4)) { 3 }
fn even(n: i32) -> bool { if n == 0 { true } else { odd(n - 1) } }
fn odd(n: i32) -> bool { if n == 0 { false } else { even(n - 1) } }
fn main() { io::println(f(7)); }''', "3\n")
        self.runtime_error('module m;\nfn f() pre(false) pre(1 / 0 > 2) {}\nfn main(){f();}',
                           "", 2, 8, "precondition failed in `f`")
        self.runtime_error('module m;\nfn f() post(false) post(1 / 0 > 2) {}\nfn main(){f();}',
                           "", 2, 8, "postcondition failed in `f`")
        self.runtime_error('module m;\nfn main() post(false) { return; }', "", 2, 11,
                           "postcondition failed in `main`")

    def test_assert_checks_a_pure_boolean_at_its_call_site(self):
        self.valid(program('assert(2[mg] > 1[mg]); io::println("after");'), "after\n")
        self.runtime_error(program('io::println("before");\nassert(false);\nio::println("after");'),
                           "before\n", 4, 1, "assertion failed")
        self.reject(program("assert(1);"), "E_TYPE")
        self.reject(program("assert();"), "E_TYPE")
        self.reject(program("assert(if true { return; } else { false });"), "E_TYPE")
        self.reject('module m; fn helper()->bool { io::println("PRIVATE-SENTINEL"); true } '
                    'fn main(){assert(helper());}', "E_TYPE")
        self.reject("module m; fn assert(b:bool) {} fn main(){assert(false);}", "E_NAME")

    def test_contracts_reject_bad_types_escapes_and_transitive_effects_before_execution(self):
        for declaration, code in [
            ("fn f() pre(1) {}", "E_TYPE"),
            ("fn f() post(local) { let local = true; }", "E_NAME"),
            ("fn f(n: i32) -> i32 post(r: true) post(r > 0) { n }", "E_NAME"),
            ('fn f() pre(Phi::new("PRIVATE-SENTINEL")) {}', "E_PHI"),
            ('fn f() pre(if false { io::println("PRIVATE-SENTINEL"); true } else { true }) {}', "E_TYPE"),
            ("fn f() pre(if true { return; } else { true }) {}", "E_TYPE"),
            ("fn f() post(a(0)) {} fn a(n:i32)->bool { b(n) } "
             'fn b(n:i32)->bool { if n > 0 { a(n - 1) } else { log::info("secret"); true } }', "E_TYPE"),
            ("fn f() post(if: true) {}", "E_SYNTAX"),
            ("fn f() pre(r: true) {}", "E_SYNTAX"),
        ]:
            with self.subTest(declaration=declaration):
                self.reject('module m; fn main() { io::println("before"); }\n' + declaration, code)

    def test_logic_checks_both_operands_and_conditional_moves(self):
        for expression, code in [
            ("true || 7", "E_TYPE"), ("1 && false", "E_TYPE"), ("false && missing", "E_NAME"),
            ('true || Phi::new("PRIVATE-SENTINEL")', "E_PHI"), ("false && 1[mg] < 2[s]", "E_UNIT"),
            ("false && 1 < 2 < 3", "E_SYNTAX"), ("true | | false", "E_SYNTAX"),
            ("false & & true", "E_SYNTAX"), ("true &&", "E_SYNTAX"),
        ]:
            with self.subTest(expression=expression):
                self.reject(program('io::println("early");\n' + expression + ";"), code, 4)
        helper = 'fn effect() -> bool { io::println("PRIVATE-SENTINEL"); true }\n'
        for predicate in ("fn test() pre(true || effect()) {}", "fn test() post(false && effect()) {}",
                          "fn test() { assert(true || effect()); }"):
            self.reject("module logic;\n" + helper + predicate + "\nfn main() {}", "E_TYPE")
        for op in ("&&", "||"):
            self.reject(GUARDS + 'fn take(g: Guard) -> bool { true }\nfn f(b: bool, g: Guard) { '
                        + 'let tested = b ' + op + ' take(g); io::println(g.label); }\nfn main() {}', "E_MOVE")

    def test_logic_repl_and_formatter(self):
        repl = self.repl(":type false || true && false\nlet z: i32 = 0\nz != 0 && 8 / z > 1\n"
                         "true || io::read_line() == \"\"\n:quit\n")
        self.assertEqual((repl.returncode, repl.stdout.splitlines(), repl.stderr),
                         (0, ["bool", "z : i32", "false", "true"], ""))
        formatted = self.fmt(b"module m;fn f(a:bool,b:bool)->bool{!a||b&&a}")
        self.assertEqual((formatted.returncode, formatted.stderr), (0, b""))
        self.assertIn(b"    !a || b && a\n", formatted.stdout)
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)

    def test_match_reports_missing_witnesses_and_unreachable_arms(self):
        cases = [
            ("true", "true => 1", "missing false"),
            ("false", "_ if true => 1", "missing false"),
            ("7", "", "missing -2147483648"),
            ("7", "-2147483648..-1 | 0..=2147483647 => 1", "missing -1"),
            ("7", "-2147483648..2147483647 => 1", "missing 2147483647"),
            ("7", "-3..0 => 1, 0..=8 => 2, -3..9 => 3, _ => 4", "unreachable"),
            ("true", "false | true => 1, false if true => 2", "unreachable"),
            ("7", "0..0 => 1, _ => 0", "contains no i32"),
            ("7", "3..=2 => 1, _ => 0", "contains no i32"),
        ]
        for subject, arms, reason in cases:
            with self.subTest(subject=subject, arms=arms):
                diagnostic = self.reject(program(f"match {subject} {{ {arms} }};"), "E_MATCH", 3)
                self.assertIn(reason, diagnostic)

    def test_match_checks_patterns_guards_types_and_moves(self):
        for expr, code in [
            ("match 0 { true => 0, _ => 1 }", "E_TYPE"),
            ("match false { 0 => 0, _ => 1 }", "E_TYPE"),
            ("match 1.0 { _ => 1 }", "E_TYPE"),
            ("match 1[mg] { _ => 1 }", "E_TYPE"),
            ("match 0 { 2147483648 => 0, _ => 1 }", "E_TYPE"),
            ("match 0 { -2147483649 => 0, _ => 1 }", "E_TYPE"),
            ("match 0 { 0 if 2 => 1, _ => 2 }", "E_TYPE"),
            ("match 0 { 0 => true, _ => 2 }", "E_TYPE"),
            ("match 0 { 0 => 1[mg], _ => 1[s] }", "E_UNIT"),
            ('match Phi::new("PRIVATE-SENTINEL") { _ => 1 }', "E_PHI"),
            ('match 0 { 0 => "plain", _ => Phi::new("PRIVATE-SENTINEL") }', "E_PHI"),
            ("match 0 { 0 => 1, _ => unknown }", "E_NAME"),
            ("match 0 { 0 => 1 _ => 2 }", "E_SYNTAX"),
        ]:
            with self.subTest(expr=expr):
                self.reject(program('io::println("early");\n' + expr + ";"), code, 4)
        self.reject(GUARDS + "fn take(g: Guard) -> bool { true } fn f(n: i32, g: Guard) { "
                    "match n { 1 if take(g) => {}, _ => { io::println(g.label); } } } fn main() {}", "E_MOVE")
        self.reject('module m; fn side() -> bool { io::println("early"); true } '
                    'fn f() pre(match 1 { 0 if side() => true, _ => true }) {} fn main() {}', "E_TYPE")

    def test_match_result_context_repl_and_formatter(self):
        self.valid(program("let n: i32 = 8; let r = match 0 { 0 => 7/2, 1 => 5/2, _ => n }; "
                           "io::println(r); io::println(match 0 { _ => 7/2 }); "
                           "let a: [i32; 2] = match true { true => [1, 2], false => [n; 2] }; "
                           "io::println(a[1]);"), "3\n3.5\n2\n")
        run = self.repl("let n: i32 = -2\nmatch n { -3..0 | 8 => true, _ => false }\n:quit\n")
        self.assertEqual((run.returncode, run.stdout.splitlines(), run.stderr), (0, ["n : i32", "true"], ""))
        formatted = self.fmt(b"module m;fn main(){match -1{-2..0|9 if true=>{},_=>{}}}")
        self.assertEqual((formatted.returncode, formatted.stderr), (0, b""))
        self.assertIn(b"        -2..0 | 9 if true => {},\n        _ => {}", formatted.stdout)
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)

    def test_match_published_example_agrees_in_the_unit_runner(self):
        report = self.suite("--engines", "both", target=ROOT / "examples/match.sal")
        self.assertEqual([(c["name"], c["status"]) for c in report["cases"]],
                         [("boundaries", "passed"), ("guard_fallthrough", "passed")])

    def test_string_patterns_check_coverage_types_and_literal_privacy(self):
        for expr, code, detail in [
            ('match "" {}', "E_MATCH", "missing other strings"),
            ('match "a" { "" | "a" => 1, _ if true => 2 }', "E_MATCH", "unguarded"),
            (r'match "a" { "\u{61}" => 1, "a" if false => 2, _ => 3 }', "E_MATCH", "unreachable"),
            ('match "" { _ => 1, "PRIVATE-SENTINEL" => 2 }', "E_MATCH", "unreachable"),
            ('let "PRIVATE-SENTINEL" = "";', "E_MATCH", "missing other strings"),
            ('if let "PRIVATE-SENTINEL" = false {}', "E_TYPE", "bool"),
            ('match "" { false => 1, _ => 2 }', "E_TYPE", "string literal"),
            ('if let "x" = Phi::new("PRIVATE-SENTINEL") {}', "E_PHI", "protected"),
            ('match Phi::new("PRIVATE-SENTINEL") { "x" => 0, _ => 1 }', "E_PHI", "protected"),
            ('match "" { "PRIVATE-SENTINEL".."z" => 0, _ => 1 }', "E_SYNTAX", "range"),
            ('match "" { f"PRIVATE-SENTINEL" => 0, _ => 1 }', "E_SYNTAX", "string"),
        ]:
            with self.subTest(expr=expr):
                diagnostic = self.reject(program(expr + ";"), code)
                self.assertIn(detail, diagnostic)
                self.assertNotIn("PRIVATE-SENTINEL", diagnostic)
        self.valid(program('let "x" | _ = ""; io::println(match "" {'
                           ' "" if false => 0, "" => 1, "" | "z" => 2, _ => 3 });'), "1\n")
        self.reject('module m; fn private(id: PatientId) { let "PRIVATE-SENTINEL" = id else { return; }; } '
                    'fn main() {}', "E_PHI")

    def test_string_patterns_repl_formatting_and_published_suite(self):
        example = ROOT / "examples/string_patterns.sal"
        cases = self.suite("--engines=both", target=example)["cases"]
        self.assertEqual([(c["name"], c["status"]) for c in cases],
                         [("reads_exact_codes", "passed"), ("handles_empty_codes_and_other_records", "passed")])
        self.assertEqual(self.fmt(example.read_bytes()).stdout, example.read_bytes())
        run = self.repl('let code = "ACK"\nmatch code { "busy" => 0, "ACK" => 1, _ => 2 }\n'
                        'if let "ack" = code { true } else { false }\n:quit\n')
        self.assertEqual((run.returncode, run.stdout.splitlines(), run.stderr), (0, ["code : str", "1", "false"], ""))
        source = rb'module m;fn main(){match "a"{"\u{61}"|"b" if true=>{},_=>{}}}'
        formatted = self.fmt(source)
        self.assertEqual((formatted.returncode, formatted.stderr), (0, b""))
        self.assertIn(rb'"\u{61}" | "b" if true => {}', formatted.stdout)
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)

    def test_string_patterns_impact_uses_decoded_literal(self):
        self.git("init", "-q")
        source = 'module m; #[req("R")] fn flag(s: str) -> bool { match s { "A" => true, _ => false } }'
        self.write(source)
        raw = self.revision()
        self.write(source.replace('"A"', r'"\u{41}"'))
        escaped = self.revision()
        self.assertEqual(self.impact(raw + ".." + escaped)["changes"], [])
        self.write(source.replace('"A"', r'"A\0"'))
        changed = self.revision()
        self.assertEqual([c["after"]["name"] for c in self.impact(escaped + ".." + changed)["changes"]], ["flag"])

    def test_mutable_bindings_enforce_target_type_and_pure_predicates(self):
        for body, code in [
            ("let n = 0; n = 1;", "E_TYPE"),
            ("missing = 1;", "E_NAME"),
            ("var n = true; n = 1;", "E_TYPE"),
            ("var n: i32 = 0; n = n = 1;", "E_TYPE"),
            ("var n = 0[ms]; n += 1[kg];", "E_UNIT"),
            ("var n = 0[ms]; n *= 2[ms];", "E_UNIT"),
            ("var n = 0.0; n = 0.5[1];", "E_UNIT"),
            ("var n = [0.0]; n = [0.5[1]];", "E_UNIT"),
            ('var p = "open"; p = Phi::new("private");', "E_PHI"),
            ("var a = [1]; a[0] = 2;", "E_TYPE"),
            ("var n = 0; (n + 1) = 2;", "E_TYPE"),
            ("var x = true; assert({ x = false; true });", "E_TYPE"),
            ("var a = 0; var a = 1;", "E_NAME"),
            ("var n = 1; n + = 2;", "E_SYNTAX"),
        ]:
            with self.subTest(body=body):
                self.reject(program(body), code)
        self.reject("module m; fn f(x:i32) { x = 1; } fn main(){}", "E_TYPE")
        self.valid(program("assert({ var n:i32 = 1; n += 1; n == 2 });"), "")
        self.valid(program("var t = 20[Cel]; t += 2[K]; io::println(t);"), "22 Cel\n")

    def test_mutable_flow_reinitialization_and_pending_index_borrows(self):
        pre = GUARDS + "fn take(g: Guard) {}\n"
        for body in [
            'var g=make("a"); while flag { take(g); if flag { continue; } g=make("b"); }',
            'var g=make("a"); while flag { g=make("b"); take(g); } io::println(g.label);',
            'var g=make("a"); take(g); if flag { g=make("b"); } take(g);',
            'var a=[make("a")]; io::println(a[{ a=[make("b")]; 0 }].label);',
            'var a=[make("a")]; io::println(a[{ let moved=a; 0 }].label);',
        ]:
            with self.subTest(body=body):
                self.reject(pre + "fn f(flag:bool) {" + body + "} fn main(){}", "E_MOVE")
        self.reject(pre + '''async fn main() {
    var g=make("a"); task::timeout_at(2, async |s| {
        take(g); time::sleep_until(7).await; g=make("b");
    }).await; take(g);
}''', "E_MOVE")
        self.effects(pre + '''fn f(flag:bool) {
    var g=make("a"); take(g);
    if flag { g=make("left"); } else { g=make("right"); }
    io::println(g.label);
} fn main(){f(true); f(false);}''', ["audit:a", "stdout:left", "audit:left",
                                      "audit:a", "stdout:right", "audit:right"])

    def test_mutable_repl_and_example_tooling(self):
        src = ROOT / "examples/batch_latency.sal"
        self.assertEqual(self.fmt(src.read_bytes()).stdout, src.read_bytes())
        self.assertEqual(len(self.suite("--engines=both", target=src)["cases"]), 2)
        index = self.inspect(src.read_text())
        ident = next(i for i,s in enumerate(index["symbols"]) if s["detail"] == "var slow: i32")
        self.assertGreaterEqual(sum(o.get("symbol") == ident for o in index["occurrences"]), 3)
        run = self.repl('var n:i32=2\nn += 3\n:type n = 99\nn\nn = false\nn\n:quit\n')
        self.assertEqual((run.returncode, run.stdout.splitlines()), (0, ["n : i32", "void", "5", "5"]))
        self.assertIn("E_TYPE", run.stderr)
        self.write("module debug;\nfn main(){\n    var ratio: f64[1] = 0.25;\n"
                   "    ratio += 0.25[1];\n    io::println(ratio as f64[%]);\n}\n")
        debug = subprocess.run([str(BINARY), "debug", str(self.source)], input="b 4\nc\nlocals\nc\n",
                               text=True, capture_output=True, timeout=10)
        self.assertEqual(debug.returncode, 0, debug)
        self.assertIn("ratio: f64[1] = 0.25", debug.stderr)
        self.assertEqual(debug.stdout, "50 %\n")

    # for의 바인딩은 모든 원소를 받을 수 있어야 한다. 반복 본문이 바깥 소유 값을 매회 소비하는 경우는 이동 진단으로 구별한다.
    def test_array_for_checks_patterns_types_and_ownership(self):
        for body, code in (
            ("for x in 3 {}", "E_TYPE"),
            ('for x in Phi::new("redacted") {}', "E_PHI"),
            ('for x in [Phi::new("redacted")] { io::println(x); }', "E_PHI"),
            ("for true in [true, false] {}", "E_MATCH"),
            ("for x in [true] { x = false; }", "E_TYPE"),
            ("for x in [true] { 3 }", "E_TYPE"),
            ("for x in [true] {} io::println(x);", "E_NAME"),
            ('for x in ["a"] { task::scope(async |s| { break; }).await; }', "E_TYPE"),
            ("for _ in { break; [true] } {}", "E_TYPE"),
            ("for await x in [true] {}", "E_SYNTAX"),
            ("for x if true in [true] {}", "E_SYNTAX"),
        ):
            with self.subTest(body=body):
                self.reject(program(body), code)
        prefix = 'module moved; struct G; fn take(g: G) {} fn main() { '
        self.reject(prefix + 'let xs = [G {}]; for g in xs { take(g); } io::println(xs.len()); }', "E_MOVE")
        self.reject(prefix + 'let g = G {}; for _ in [true; 2] { take(g); } }', "E_MOVE")
        self.valid(prefix + 'let g = G {}; for _ in [true; 0] { take(g); } '
                   'for _ in [true; 1] { take(g); } }', "")
        self.reject(prefix + 'let g = G {}; for _ in [true; 1] { take(g); } take(g); }', "E_MOVE")

    def test_range_bounds_types_precedence_and_formatted_spelling(self):
        for stmt, code, detail in (
            ("let n = 2; let r = 0..n;", "E_TYPE", "range end"),
            ("let r = 0.5..3;", "E_TYPE", "range start"),
            ("let r = 0..1[ms];", "E_TYPE", "range end"),
            ('let r = Phi::new("PRIVATE-SENTINEL")..0;', "E_PHI", "range start"),
            ("let r = true || false..2;", "E_TYPE", "range start"),
            ("let r = 0..2 < 3;", "E_TYPE", "range end"),
            ("let r: Range<f64> = 0..2;", "E_TYPE", "Range<i32>"),
            ("let r = ..2;", "E_SYNTAX", "lower bound"),
            ("let r = 0..=;", "E_SYNTAX", "upper bound"),
            ("let r = 0..2..3;", "E_SYNTAX", "chained"),
            ("for 1 in 0..2 {}", "E_MATCH", "refutable"),
        ):
            with self.subTest(stmt=stmt):
                self.assertIn(detail, self.reject(program(stmt), code))
        source = """module named; struct Range { id: i32; }
fn show(r: Range, span: Range<i32>) { io::println(r.id); io::println(span); }
fn main() { var r= 1 .. 2; r= -2 ..= 1+2; show(Range {id: 5}, r as Range<i32,>); }"""
        self.valid(source, "5\n-2..=3\n")
        formatted = invoke("fmt", self.source)
        self.assertEqual(formatted.returncode, 0)
        self.assertIn("r = -2..=1 + 2;", formatted.stdout)
        self.write(formatted.stdout)
        self.assertEqual(invoke("fmt", self.source).stdout, formatted.stdout)

    def test_range_moves_account_for_empty_singleton_and_repeated_bodies(self):
        prefix = 'module moves; struct G; fn take(g: G) {} fn main() { '
        self.valid(prefix + 'let g = G {}; for _ in 5..=3 { take(g); } '
                   'for _ in 2147483647..=2147483647 { take(g); } }', "")
        for code in ('let g = G {}; for _ in -1..1 { take(g); }',
                     'let g = G {}; let r = 1..2; for _ in r { take(g); }',
                     'let g = G {}; for _ in 0..1 { take(g); } take(g);',
                     'var g = G {}; take(g); let r = 1..1; for _ in r { g = G {}; } take(g);'):
            with self.subTest(code=code):
                self.reject(prefix + code + '}', "E_MOVE")
        self.valid(prefix + 'var g = G {}; take(g); for _ in 0..1 { g = G {}; } take(g); }', "")

    def test_range_repl_navigation_and_breakpoints(self):
        source = "module debug;\nfn main() {\n    let rows = -1..=0;\n    for n in rows {\n        io::println(n);\n    }\n}\n"
        index = self.inspect(source)
        details = {s["detail"] for s in index["symbols"]}
        self.assertTrue({"let rows: Range<i32>", "n: i32"} <= details, details)
        run = self.repl('let r = 3..=3\n:type r\nr\nfor n in r { io::println(n); }\n:quit\n')
        self.assertEqual(run.stdout.splitlines(), ["r : Range<i32>", "Range<i32>", "3..=3", "3"])
        self.write(source)
        debug = subprocess.run([str(BINARY), "debug", str(self.source)], input="b 5\nc\nlocals\nc\nlocals\nc\n",
                               text=True, capture_output=True, timeout=10)
        self.assertEqual((debug.returncode, debug.stdout), (0, "-1\n0\n"))
        self.assertIn("rows: Range<i32> = -1..=0", debug.stderr)
        self.assertIn("n: i32 = -1", debug.stderr)
        self.assertIn("n: i32 = 0", debug.stderr)

    def test_windowed_job_counters_preserve_integer_checks(self):
        source = (ROOT / "examples/windowed_jobs.sal").read_text()
        for previous, fractional in (("= 8;", "= 8.5;"), ("outstanding += 1;", "outstanding += 0.5;")):
            with self.subTest(previous=previous):
                self.assertIn(previous, source)
                self.reject(source.replace(previous, fractional), "E_TYPE")

    def test_array_for_repl_navigation_and_debug_visible_values(self):
        source = (ROOT / "examples/batch_latency.sal").read_text()
        index = self.inspect(source)
        decl = next(i for i,s in enumerate(index["symbols"]) if s["detail"] == "elapsed: f64[ms]")
        self.assertEqual(sum(o.get("symbol") == decl for o in index["occurrences"]), 3)
        run = self.repl('for n in [1, 2] { io::println(n); }\n:quit\n')
        self.assertEqual((run.returncode, run.stdout.splitlines()), (0, ["1", "2"]))
        self.write("module debug;\nfn main() {\n    for n in [2, 4] {\n        io::println(n);\n    }\n}\n")
        debug = subprocess.run([str(BINARY), "debug", str(self.source)], input="b 3\nb 4\n" + "c\nlocals\n" * 6,
                               text=True, capture_output=True, timeout=10)
        self.assertEqual(debug.returncode, 0, debug)
        self.assertEqual(debug.stderr.count("[breakpoint]"), 5, debug.stderr)
        self.assertIn("n: f64 = 2", debug.stderr)
        self.assertIn("n: f64 = 4", debug.stderr)

    def test_while_loops_check_heads_bodies_and_jump_boundaries(self):
        for stmt, code, detail in [
            ("break;", "E_TYPE", "enclosing loop"), ("continue;", "E_TYPE", "enclosing loop"),
            ("while 1 {}", "E_TYPE", "condition"), ("while false { 3 }", "E_TYPE", "loop body"),
            ("while false { unknown; }", "E_NAME", "unknown"),
            ("while false { break 1; }", "E_SYNTAX", "break"),
            ("while let 1 if true = 1 {}", "E_SYNTAX", "guard"),
            ("while let 1 = false {}", "E_TYPE", "bool pattern"),
            ('while let "secret" = Phi::new("PRIVATE-SENTINEL") {}', "E_PHI", "protected"),
            ("while true { assert({ break; true }); }", "E_TYPE", "enclosing loop"),
            ("while let value = 1 { break; } io::println(value);", "E_NAME", "value"),
        ]:
            with self.subTest(stmt=stmt):
                self.assertIn(detail, self.reject(program(stmt), code))
        self.reject('module m; async fn main() { while true { task::scope(async |s| { continue; }).await; } }', "E_TYPE")
        self.reject('module m; fn missing(b: bool) -> i32 { while b { return 7; } } fn main() {}', "E_TYPE")
        self.valid('module m; fn choose() -> i32 { let seven: i32 = 7; while let n = seven { return n; } } '
                   'fn main() { while true { assert({ while true { break; } true }); break; } io::println(choose()); }',
                   "7\n")

    # back edge와 탈출 경로에서 필드 단위 이동을 추적한다. while false나 이동 뒤 break·return은 허용한다.
    def test_while_loops_check_outer_moves_on_back_edges_and_exits(self):
        prefix = GUARDS.replace('trace::audit(self.label);', '') + 'struct Pair { a: Guard; b: Guard; } fn take(g: Guard) {} '
        for body, detail in [
            ('while flag { take(p.a); }', "p.a"),
            ('while flag { if flag { take(p.b); continue; } break; }', "p.b"),
            ('while let g = p.a { take(g); }', "p.a"),
            ('while { take(p.a); flag } {}', "p.a"),
            ('while true { take(p.a); break; } io::println(p.a.label);', "p.a"),
            ('while flag { take(p.a); break; } take(p.a);', "p.a"),
            ('while flag { while true { take(p.a); break; } }', "p.a"),
        ]:
            with self.subTest(body=body):
                self.assertIn(detail, self.reject(prefix + 'fn visit(p: Pair, flag: bool) {' + body + '} fn main() {}', "E_MOVE"))
        self.valid(prefix + '''fn visit(p: Pair, flag: bool) {
    while false { take(p.a); }
    while flag { if flag { take(p.a); break; } return; }
    io::println(p.b.label);
}
fn main() { visit(Pair { a: make("a"), b: make("b") }, true); }''', "b\n")

    def test_while_loops_repl_navigation_and_debug_header(self):
        example = ROOT / "examples/loops.sal"
        self.assertEqual(self.fmt(example.read_bytes()).stdout, example.read_bytes())
        cases = self.suite("--engines=both", target=example)["cases"]
        self.assertTrue(all(c["status"] == "passed" for c in cases))
        self.assertEqual(len(cases), 2)
        source = example.read_text()
        index = self.inspect(source)
        decl = next(i for i,s in enumerate(index["symbols"]) if s["name"] == "code" and
                    s["range"]["start"]["line"] == source.splitlines().index("    while let Record::Line(code) = read_record() {"))
        uses = [o for o in index["occurrences"] if o.get("symbol") == decl]
        self.assertGreaterEqual(len(uses), 4)
        run = self.repl('let n = AtomicI32::new(0)\nwhile n.load() < 3 { n.store(n.load() + 1); }\nn.load()\n'
                        'break\n:quit\n')
        self.assertEqual((run.returncode,run.stdout.splitlines()), (0, ["n : AtomicI32", "3"]))
        self.assertIn("cell:1:1: [E_TYPE]", run.stderr)
        self.write('module debug;\nfn main() {\n    let n = AtomicI32::new(0);\n'
                   '    while n.load() < 3 {\n        let count = n.load();\n        n.store(count + 1);\n    }\n}\n')
        dbg = subprocess.run([str(BINARY), "debug", str(self.source)], input="b 4\n" + "c\n" * 5,
                             text=True, capture_output=True, timeout=10)
        self.assertEqual(dbg.returncode, 0, dbg)
        self.assertEqual(dbg.stderr.count("[breakpoint]"), 4, dbg.stderr)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_while_loops_hot_reload_pins_active_iterations(self):
        source = '''module edit;
fn show() {
    let counter = AtomicI32::new(0);
    while counter.load() < 2 {
        let i = counter.load();
        io::println(i);
        counter.store(i + 1);
    }
}
fn main() { show(); show(); }
'''
        self.write(source)
        with self.live_debugger() as (child, prompt):
            prompt("b 6")
            self.assertIn("[breakpoint]", prompt("continue"))
            self.write(source.replace("< 2", "< 1").replace("io::println(i)", "io::println(i + 8)"))
            self.assertIn("revision 2", prompt("reload"))
            prompt("d 6")
            out, err = child.communicate(b"continue\n", timeout=10)
            self.assertEqual((child.returncode, out), (0, b"0\n1\n8\n"), err)

    def test_pattern_bindings_totality_names_and_types(self):
        decl = 'module m; enum E { A(i32), B { n:i32 }, C } '
        for statement, code, text in [
            ('let E::A(x) | E::B { n:x } = e;', 'E_MATCH', 'missing E::C'),
            ('let E::A(x) = e else { io::println("fallthrough"); };', 'E_MATCH', 'must exit'),
            ('let E::A(x) = e else { if flag { return 1; } };', 'E_MATCH', 'must exit'),
            ('let E::A(x) = e else { assert(flag); };', 'E_MATCH', 'must exit'),
            ('let E::A(x) = e else { return x; };', 'E_NAME', 'unknown name'),
            ('if let E::A(x) = e {} else { io::println(x); }', 'E_NAME', 'unknown name'),
            ('if let E::A(x) = e {} io::println(x);', 'E_NAME', 'unknown name'),
            ('let E::A(x) | E::C = e else { return 0; };', 'E_MATCH', 'same names'),
            ('let flag = true else { return 0; };', 'E_NAME', 'already declared'),
            ('let E::A(flag) = e else { return 0; };', 'E_NAME', 'already declared'),
            ('let E::C : i32 = e else { return 0; };', 'E_TYPE', 'i32'),
            ('let 1 = Phi::new("hidden") else { return 0; };', 'E_PHI', 'protected'),
            ('if let x = Phi::new("hidden") { log::info(x); }', 'E_PHI', 'protected'),
            ('if let 2 = io::println("once") {}', 'E_TYPE', 'value'),
            ('if let E::A(x) = e { x }', 'E_TYPE', 'without `else`'),
        ]:
            with self.subTest(statement=statement):
                self.assertIn(text, self.reject(decl + 'fn f(e:E,flag:bool)->i32 { ' + statement + ' 0 } fn main() {}', code))
        self.valid(decl + 'fn f(e:E)->i32 { let n:i32=5; { let E::A(n) = e else { return n; }; n } } '
                   'fn main() { io::println(f(E::C)); io::println(f(E::A(7))); }', '5\n7\n')

    def test_pattern_bindings_moves_and_divergent_else(self):
        decl = GUARDS + 'enum Item { Hold(Guard), Two(Guard, Guard) } fn consume(g:Guard) {} '
        for body in [
            'if let Item::Hold(x) = item { consume(x); consume(x); }',
            'let Item::Hold(x) = item else { consume(other); return; }; match item { _ => {} }',
            'let Item::Hold(x) = item else { consume(other); consume(other); return; };',
        ]:
            with self.subTest(body=body):
                self.reject(decl + 'fn f(item:Item,other:Guard) { '+body+' } fn main() {}', 'E_MOVE')
        self.write(decl + '''fn f(item:Item, other:Guard, flag:bool) {
            let Item::Hold(x) = item else { if flag { consume(other); return; } else { return; } };
            if let keep = x { consume(keep); } else { consume(other); }
            io::println(other.label);
        }
        fn main() { f(Item::Hold(make("data")),make("outer"),true); }''')
        run = invoke("run", self.source)
        self.assertEqual((run.returncode, run.stdout, run.stderr), (0, 'outer\n', 'audit:data\naudit:outer\n'))

    def test_pattern_bindings_grammar_format_and_source_ranges(self):
        prefix = 'module m; enum Item { Some { n:i32 } } fn main() { '
        for init in ('Item::Some { n:1 }', 'if true { 1 } else { 2 }', 'match true { _ => 1 }', '{ 1 }'):
            self.assertIn('parentheses', self.reject(prefix + 'let _ = '+init+' /* end */ else { return; }; }', 'E_SYNTAX'))
        self.reject('module m; struct X { n:i32; } fn main(){ let 1=X{n:1}.n else{return;}; }', 'E_SYNTAX')
        self.valid(prefix + 'let Item::Some { n } = (Item::Some { n: 8 }) else { return; }; '
                   'let _ = 1; let _ = 2; let text = f"{n}" /* } */ else { return; }; io::println(text); }', '8\n')
        self.reject(prefix + 'if let 0 if true = 3 {} }', 'E_SYNTAX')
        self.reject(prefix + 'let 0 = 3 else return; }', 'E_SYNTAX')
        path = ROOT / 'examples/pattern_bindings.sal'
        buf = path.read_bytes()
        self.assertEqual(self.fmt(buf).stdout, buf)
        compact = b'module m;fn f(n:i32)->i32{let 1..=8|12=n else{return 0;};if let 2=n{1}else{3}}'
        pretty = self.fmt(compact)
        self.assertIn(b'let 1..=8 | 12 = n else {', pretty.stdout)
        self.assertEqual(self.fmt(pretty.stdout).stdout, pretty.stdout)
        source = path.read_text()
        indexed = self.inspect(source)
        binder = next(i for i, sym in enumerate(indexed['symbols'])
                      if sym['name']=='count' and sym['kind']==13)
        uses = {o['range']['start']['line'] + 1 for o in indexed['occurrences'] if o.get('symbol')==binder}
        self.assertEqual(uses, {10, 13, 14, 15})

    def test_pattern_bindings_repl_debugger_and_engine_suite(self):
        path = ROOT / 'examples/pattern_bindings.sal'
        cases = self.suite('--engines', 'both', target=path)['cases']
        self.assertEqual([(c['name'],c['status']) for c in cases],
                         [('both_variants_supply_a_count','passed'),('handles_the_other_paths','passed')])
        repl = self.repl('let e = Entry::Queued(8)\nlet Entry::Queued(n) = e else { assert(false); }\n'
                         'n\n:own e\n:own n\nif let 1..=9 = n { true } else { false }\n:quit\n', path)
        self.assertEqual(repl.stdout.splitlines(), ['e : Entry', 'n : i32', '8', 'e : Entry (moved)', 'n : i32 (copy)', 'true'])
        failed = self.repl('let e = Entry::Idle\nlet Entry::Queued(n) = e else { assert(false); }\n:own n\n:quit\n', path)
        self.assertIn('[E_RUNTIME]', failed.stderr)
        self.assertIn('[E_NAME]', failed.stderr)
        line = next(i for i,s in enumerate(path.read_text().splitlines(),1) if 'if let 1..=3' in s)
        rule = 'if let value = count { value == 2 } else { false }'
        impure = 'if let value = count { io::println(value); true } else { false }'
        run = subprocess.run([str(BINARY), 'debug', str(path)], input=f'b {line} if {impure}\nb {line} if {rule}\nc\nlocals\nc\n',
                             text=True, capture_output=True, timeout=10)
        self.assertEqual((run.returncode, run.stdout), (0, 'idle\nready 2\nempty\nreview\n'))
        self.assertIn('count: i32 = 2', run.stderr)
        self.assertIn('pure scalar match or if let', run.stderr)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_pattern_bindings_reload_changes_only_future_calls(self):
        source = '''module reload;
enum E { A(i32), B(i32) }
fn read(e:E) -> i32 { let E::A(n) = e else { return -1; }; n }
fn main() {
    let previous = read(E::A(4));
    io::println(previous);
    io::println(read(E::B(6)));
}'''
        self.write(source)
        with self.live_debugger() as (child, prompt):
            prompt("b 6")
            self.assertIn("[breakpoint]", prompt("c"))
            self.write(source.replace("let E::A(n)", "let E::B(n)"))
            self.assertIn("revision 2", prompt("reload"))
            out, err = child.communicate(b"continue\n", timeout=10)
            self.assertEqual((child.returncode, out), (0, b"4\n6\n"), err)

    def test_pattern_bindings_impact_checks_pattern_only_edits(self):
        self.git('init','-q')
        source = 'module m; enum E { A(i32), B(i32) } #[req("R")] fn f(e:E)->i32 { let E::A(x)=e else{return 0;}; x } '
        source += '#[test] #[verifies("R")] fn checks(){assert(f(E::A(2))==2);}'
        self.write(source)
        base = self.revision()
        self.write(source.replace('let E::A(x)', 'let E::B(x)'))
        new = self.revision()
        report = self.impact(base+'..'+new)
        self.assertEqual(([c['after']['name'] for c in report['changes']], [t['name'] for t in report['retest']]),
                         (['f'], ['checks']))

    def test_enum_missing_variants_payload_types_and_arm_scope(self):
        decl = "module m; enum Status { Idle, Count(i32), Meta { count:i32, ok:bool } } enum Other { Idle } "
        for arm, code, text in [
            ("Status::Idle => 1, Status::Count(_) => 2", "E_MATCH", "missing Status::Meta"),
            ("Status::Idle if true => 1, Status::Count(_) | Status::Meta { .. } => 2", "E_MATCH", "missing Status::Idle"),
            ("_ => 1, Status::Count(_) => 2", "E_MATCH", "unreachable"),
            ("Other::Idle => 1, _ => 0", "E_TYPE", "Status"),
            ("Status::Absent => 1, _ => 0", "E_NAME", "Absent"),
            ("Status::Count => 1, _ => 0", "E_TYPE", "form"),
            ("Status::Count(a,b) => 1, _ => 0", "E_TYPE", "slots"),
            ("Status::Meta { count } => count, _ => 0", "E_TYPE", "missing payload"),
            ("Status::Meta { extra, .. } => 0, _ => 0", "E_NAME", "extra"),
            ("Status::Meta { count, count: n, .. } => 0, _ => 0", "E_NAME", "repeated"),
            ("Status::Meta { count: x, ok: x } => 0, _ => 0", "E_NAME", "duplicate"),
            ("Status::Count(n) | Status::Idle => n, _ => 0", "E_MATCH", "same names"),
            ("Status::Count(n) | Status::Meta { ok: n, .. } => n, _ => 0", "E_MATCH", "same names"),
            ("Status::Count(n) => n, _ => n", "E_NAME", "unknown name"),
        ]:
            with self.subTest(arm=arm):
                self.assertIn(text, self.reject(decl + f"fn f(s:Status)->i32 {{ match s {{ {arm} }} }} fn main() {{}}", code))
        for source, code in [
            ("enum S { X, X(i32) }", "E_NAME"), ("enum S { X { n:i32, n:bool } }", "E_NAME"),
            ("enum S { X(S) }", "E_TYPE"), ("enum S { X(T) } struct T { s:S; }", "E_TYPE"),
            ("enum S { X(void) }", "E_TYPE"), ("enum S { X } struct S;", "E_NAME"),
            ("enum S { X(i32) } fn f() -> S { S::X(true) }", "E_TYPE"),
            ("enum S { X(i32) } fn f() -> S { S::X() }", "E_TYPE"),
            ("enum S { X } fn f() -> S { S::X() }", "E_TYPE"),
            ("enum S { X } fn f() -> S { S {} }", "E_TYPE"),
            ("enum S { X { n:i32 } } fn f() -> S { S::X {} }", "E_TYPE"),
            ("enum S { X { n:i32 } } fn f() -> S { S::X { n:1, n:2 } }", "E_NAME"),
            ("enum S { X } enum T { X } fn f() -> S { T::X }", "E_TYPE"),
            ("enum S { X(f64[mg]) } fn f() -> S { S::X(1[s]) }", "E_UNIT"),
        ]:
            with self.subTest(source=source):
                self.reject("module m; " + source + " fn main() {}", code)

    def test_nested_enum_patterns_preserve_ownership_and_choose_the_matching_alternative(self):
        source = GUARDS + """
enum Leaf { Empty, Pick(i32, Guard), Spare { payload: Guard, n: i32 } }
enum Middle { Slot(Leaf), Blank }
enum Outer { Wrap { left: Middle, right: Middle, extra: i32 }, None }
fn consume(g: Guard) { io::println(g.label); }
fn use_it(o: Outer) {
    match o {
        Outer::Wrap { right: Middle::Slot(Leaf::Pick(x, g)), left: Middle::Slot(Leaf::Empty), .. }
            if x == 0 => consume(g),
        Outer::Wrap { right: Middle::Slot(Leaf::Pick(x, g)), left: Middle::Slot(Leaf::Empty), .. }
        | Outer::Wrap { left: Middle::Slot(Leaf::Spare { payload: g, n: x }), right: Middle::Blank, .. } => {
            io::println(x);
            consume(g);
        },
        _ => {},
    }
}
fn main() {
    use_it(Outer::Wrap { left: Middle::Slot(Leaf::Empty), right: Middle::Slot(Leaf::Pick(1, make("right"))), extra: 0 });
    use_it(Outer::Wrap { left: Middle::Slot(Leaf::Spare { payload: make("left"), n: 2 }), right: Middle::Blank, extra: 0 });
    use_it(Outer::Wrap { left: Middle::Blank, right: Middle::Slot(Leaf::Pick(3, make("discarded"))), extra: 0 });
}
"""
        formatted = self.fmt(source.encode())
        self.assertEqual(formatted.returncode, 0, formatted.stderr)
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
        self.write(formatted.stdout.decode())
        expected = (0, "1\nright\n2\nleft\n", "audit:right\naudit:left\naudit:discarded\n")
        for run in (invoke("run", "--engine", "ast", self.source), invoke("run", "--engine", "mir", self.source),
                    self.native(self.source)):
            self.assertEqual((run.returncode, run.stdout, run.stderr), expected)
        steals = source.replace("fn use_it", "fn steal(g: Guard) -> bool { true }\nfn use_it")
        self.reject(steals.replace("if x == 0", "if steal(g)"), "E_MOVE")

    def test_nested_enum_pattern_totality_in_match_and_bindings(self):
        decl = "module m; enum Flag { A, B } enum Pair { Both(Flag, Flag) } "
        bad = "Pair::Both(Flag::A, Flag::A) => 1, Pair::Both(Flag::B, Flag::B) => 2"
        self.assertIn("missing a payload of Pair::Both",
                      self.reject(decl + f"fn f(v: Pair) -> i32 {{ match v {{ {bad} }} }} fn main() {{}}", "E_MATCH"))
        self.assertIn("missing a payload of Pair::Both", self.reject(
            decl + "fn f(v: Pair) { let Pair::Both(Flag::A, Flag::A) | Pair::Both(Flag::B, Flag::B) = v; } fn main() {}",
            "E_MATCH"))
        self.assertIn("refutable for pattern", self.reject(
            decl + "fn f(v: [Pair; 1]) { for Pair::Both(Flag::A, Flag::A) in v {} } fn main() {}", "E_MATCH"))
        self.assertIn("unreachable match arm", self.reject(
            decl + "fn f(v: Pair) -> i32 { match v { Pair::Both(Flag::A, _) => 1, Pair::Both(Flag::B, _) => 2, "
                   "_ => 3 } } fn main() {}", "E_MATCH"))
        self.assertIn("unreachable match arm", self.reject(
            decl + "fn f(v: Pair) -> i32 { match v { Pair::Both(Flag::A, _) => 1, Pair::Both(Flag::A, Flag::B) => 2, "
                   "_ => 3 } } fn main() {}", "E_MATCH"))
        self.assertIn("missing a payload of Pair::Both", self.reject(
            decl + "fn f(v: Pair) -> i32 { match v { Pair::Both(Flag::A, _) if true => 1, Pair::Both(Flag::B, _) => 2 } } "
                   "fn main() {}", "E_MATCH"))
        self.assertIn("duplicate pattern binding `x`", self.reject(
            "module m; enum Leaf { Item(i32) } enum Pair { Both(Leaf, i32) } "
            "fn f(v: Pair) { match v { Pair::Both(Leaf::Item(x), x) => {}, _ => {} } } fn main() {}", "E_NAME"))
        text = """
module m;
enum Inner { A(i32), B { n: i32 } }
enum Outer { Wrap(Inner) }
fn print_a(item: Outer) {
    let Outer::Wrap(Inner::A(n)) = item else { io::println("else"); return; };
    io::println(n);
}
fn main() {
    let Outer::Wrap(Inner::A(x)) | Outer::Wrap(Inner::B { n: x }) = Outer::Wrap(Inner::A(1));
    io::println(x);
    if let Outer::Wrap(Inner::A(n)) = Outer::Wrap((Inner::B { n: 2 })) {
        io::println(n);
    } else { io::println("miss"); }
    print_a(Outer::Wrap((Inner::B { n: 2 })));
    while let Outer::Wrap(Inner::A(n)) = Outer::Wrap(Inner::A(3)) { io::println(n); break; }
    for Outer::Wrap(Inner::A(n)) | Outer::Wrap(Inner::B { n }) in
        [Outer::Wrap(Inner::A(4)), Outer::Wrap(Inner::B { n: 5 })] { io::println(n); }
}
"""
        self.valid(text, "1\nmiss\nelse\n3\n4\n5\n")
        native = self.native(self.source)
        self.assertEqual((native.returncode, native.stdout, native.stderr), (0, "1\nmiss\nelse\n3\n4\n5\n", ""))

    def test_nested_enum_coverage_work_limit_allows_an_unguarded_fallback(self):
        width = 270
        types = ", ".join(["Flag"] * width)
        slots = ", ".join(["Flag::Only"] * width)
        header = f"module m; enum Flag {{ Only }} enum Wide {{ Payload({types}) }} "
        arm = f"Wide::Payload({slots}) => 1"
        self.assertIn("cannot prove match covers all payloads of Wide::Payload; add an unguarded `_` arm", self.reject(
            header + f"fn f(w: Wide) -> i32 {{ match w {{ {arm} }} }} fn main() {{}}", "E_MATCH"))
        self.write(header + f"fn f(w: Wide) -> i32 {{ match w {{ {arm}, _ => 2 }} }} fn main() {{}}")
        checked = invoke("check", self.source)
        self.assertEqual((checked.returncode, checked.stderr), (0, ""))

    def test_nested_enum_pattern_recursion_limit(self):
        deep = "Flag::A(" * 201 + "_" + ")" * 201
        self.assertIn("pattern nesting is too deep", self.reject(
            "module m; enum Flag { A(i32) } " + f"fn f(v: Flag) {{ match v {{ {deep} => {{}}, _ => {{}} }} }} fn main() {{}}",
            "E_SYNTAX"))

    def test_nested_scalar_payloads_select_correct_alternatives_and_preserve_owned_fields(self):
        source = GUARDS + r"""
enum Mark { Value(i32), Other }
enum Parcel { Send { mark: Mark, ready: bool, word: str, level: task::Priority, left: Guard, right: Guard } }
fn take(g: Guard) { io::println(g.label); }
fn use_it(item: Parcel, gate: bool) {
    match item {
        Parcel::Send { mark: Mark::Value(-2 ..=0), ready: true, word: "A\0", level: task::Priority::Low, left: g, .. }
            if gate => take(g),
        Parcel::Send { mark: Mark::Value(-2..=0), ready: true, word: "\u{41}\0", level: task::Priority::Low, left: g, .. }
        | Parcel::Send { word: "한", level: task::Priority::High, mark: Mark::Value(1..4), ready: false, right: g, .. }
            => take(g),
        _ => io::println("miss"),
    }
}
fn main() {
    use_it(Parcel::Send { mark: Mark::Value(0), ready: true, word: "A\0", level: task::Priority::Low,
                          left: make("left"), right: make("right_unused") }, false);
    use_it(Parcel::Send { mark: Mark::Value(3), ready: false, word: "한", level: task::Priority::High,
                          left: make("left_unused"), right: make("right") }, true);
    use_it(Parcel::Send { mark: Mark::Value(4), ready: false, word: "한", level: task::Priority::High,
                          left: make("miss_left"), right: make("miss_right") }, true);
}
"""
        formatted = self.fmt(source.encode())
        self.assertEqual(formatted.returncode, 0, formatted.stderr)
        self.assertIn(b"Mark::Value(-2..=0)", formatted.stdout)
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
        self.write(formatted.stdout.decode())
        runs = (invoke("run", "--engine", "ast", self.source), invoke("run", "--engine", "mir", self.source),
                self.native(self.source))
        for run in runs:
            self.assertEqual((run.returncode, run.stdout), (0, "left\nright\nmiss\n"), run.stderr)
            self.assertEqual(run.stderr, runs[0].stderr)
            self.assertCountEqual(run.stderr.splitlines(),
                                  ["audit:" + label for label in ("left", "right_unused", "left_unused", "right",
                                                                  "miss_left", "miss_right")])

    def test_nested_scalar_coverage_preserves_products_and_open_string_domains(self):
        types = "module m; enum Item { Pair(bool, i32), Text(bool, str) } "
        def match(arms):
            return types + f"fn f(v: Item) -> i32 {{ match v {{ {arms} }} }} fn main() {{}}"

        self.assertIn("missing a payload of Item::Pair", self.reject(match(
            "Item::Pair(true, -2147483648..0) => 1, Item::Pair(false, 0..=2147483647) => 2, Item::Text(_, _) => 3"),
            "E_MATCH"))
        self.assertIn("missing a payload of Item::Pair", self.reject(match(
            "Item::Pair(true, _) if true => 1, Item::Pair(false, _) => 2, Item::Text(_, _) => 3"), "E_MATCH"))
        self.assertIn("missing a payload of Item::Text", self.reject(match(
            "Item::Pair(_, _) => 1, Item::Text(true, _) => 2, Item::Text(false, \"a\") => 3"), "E_MATCH"))
        self.assertIn("unreachable match arm", self.reject(match(
            "Item::Pair(true, -2..0) => 1, Item::Pair(true, 0..2) => 2, Item::Pair(true, -2..=1) => 3, _ => 4"),
            "E_MATCH"))
        self.assertIn("unreachable match arm", self.reject(match(
            r'Item::Text(false, "A\0") => 1, Item::Text(false, "\u{41}\0") => 2, _ => 3'), "E_MATCH"))
        self.assertIn("expected a bool pattern", self.reject(match("Item::Pair(0, _) => 1, _ => 2"), "E_TYPE"))
        self.assertIn("match range contains no i32 value", self.reject(match(
            "Item::Pair(false, 1..1) => 1, _ => 2"), "E_MATCH"))
        self.assertIn("a pattern cannot inspect a protected value", self.reject(
            'module m; enum E { A(Phi<str>) } fn f(v: E) { match v { E::A("x") => {}, _ => {} } } fn main() {}', "E_PHI"))

        program = types + """
enum Job { At(task::Priority, i32, i32) }
fn score(item: Item) -> i32 {
    match item {
        Item::Pair(true, -2147483648..0) => 1,
        Item::Pair(true, 0..=2147483647) => 2,
        Item::Pair(false, _) => 3,
        Item::Text(false, "x") => 4,
        Item::Text(false, _) => 5,
        Item::Text(true, _) => 6,
    }
}
fn job(item: Job) -> i32 {
    match item {
        Job::At(task::Priority::Low, _, x) | Job::At(task::Priority::Normal, x, _) => x,
        Job::At(task::Priority::High, _, _) => 0,
    }
}
fn main() {
    io::println(score(Item::Pair(true, -2147483648)));
    io::println(score(Item::Pair(true, 2147483647)));
    io::println(job(Job::At(task::Priority::Normal, 5, 9)));
    io::println(score(Item::Text(false, "open")));
    io::println(score(Item::Text(true, "x")));
    let Item::Pair(false, n) = Item::Pair(true, 6) else { return; };
    io::println(n);
}
"""
        self.valid(program, "1\n2\n5\n5\n6\n")
        native = self.native(self.source)
        self.assertEqual((native.returncode, native.stdout, native.stderr), (0, "1\n2\n5\n5\n6\n", ""))

    def test_nested_enum_patterns_respect_module_visibility(self):
        self.modules({"lib/item.sal": """module lib.item;
export enum Visible { A(i32), B }
enum Hidden { H(i32) }
export enum Outer { Public(Visible), Private(Hidden) }
export fn make() -> Outer { Outer::Public(Visible::A(7)) }
"""})
        prefix = "module m; import lib.item as data; "
        self.valid(prefix + "fn main() { let o = data::make(); match o { "
                   "data::Outer::Public(data::Visible::A(n)) => io::println(n), _ => {} } }", "7\n")
        self.assertIn("`lib.item::Hidden`", self.reject(prefix + "fn main() { let o = data::make(); match o { "
            "data::Outer::Private(data::Hidden::H(n)) => io::println(n), _ => {} } }", "E_MODULE_PRIVATE"))

    def test_enum_moves_protected_payload_and_forward_declarations(self):
        decl = GUARDS + "enum Msg { Empty, Owned(Guard) } fn consume(g: Guard) -> bool { true } "
        self.reject(decl + "fn f(m:Msg) { match m { Msg::Owned(g) if consume(g) => {}, _ => {} } } fn main() {}", "E_MOVE")
        self.reject(decl + "fn f(m:Msg) { match m { _ => {} } match m { _ => {} } } fn main() {}", "E_MOVE")
        self.reject('module m; enum Key { Patient(Phi<str>) } fn f(k:Key) { match k { Key::Patient(p) => log::info(p) } } fn main() {}', "E_PHI")
        self.valid('module m; fn main() { io::println(value(E::Item(8))); } '
                   'fn value(e:E) -> i32 { match e { E::Item(n) => n } } enum E { Item(i32) }', "8\n")
        self.valid('module m; enum io { read_line(i32) } fn main() { '
                   'match io::read_line(7) { io::read_line(n) => io::println(n) } }', "7\n")

    def test_enum_examples_repl_and_conditional_breakpoints(self):
        path = ROOT / "examples/enum.sal"
        report = self.suite("--engines", "both", target=path)
        self.assertEqual([(c["name"], c["status"]) for c in report["cases"]],
                         [("rejects_negative_counts", "passed"), ("guards_fall_through", "passed")])
        run = self.repl('let job = Job::Queued(9)\n:own job\ndescribe(job) == "queued 9"\n:own job\n:quit\n', path)
        self.assertEqual(run.returncode, 0, run)
        self.assertEqual(run.stdout.splitlines(), ["job : Job", "job : Job (owned)", "true", "job : Job (moved)"])
        line = next(i for i, s in enumerate(path.read_text().splitlines(), 1) if '=> f"queued' in s)
        dbg = subprocess.run([str(BINARY), "debug", str(path)], input=f"b {line} if count == 3\nc\nlocals\nc\n",
                             text=True, capture_output=True, timeout=10)
        self.assertEqual((dbg.returncode, dbg.stdout), (0, "idle\nqueued 3\nretry\nheld 7\n"))
        self.assertIn("count: i32 = 3", dbg.stderr)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_enum_reload_preserves_tag_and_rejects_shape_changes(self):
        source = '''module recheck;
enum Task { Done, Count(i32) }
fn show(t: Task) -> i32 { match t { Task::Done => 0, Task::Count(n) => n } }
fn main() {
    let t = Task::Count(7);
    io::println(show(t));
}'''
        self.write(source)
        with self.live_debugger() as (child, prompt):
            prompt("b 6")
            self.assertIn("[breakpoint]", prompt("c"))
            self.write(source.replace("Done, Count(i32)", "Count(i32), Done"))
            self.assertIn("restart required", prompt("reload"))
            self.write(source.replace("Count(n) => n", "Count(n) => n + 1"))
            self.assertIn("revision 2", prompt("reload"))
            out, err = child.communicate(b"continue\n", timeout=10)
            self.assertEqual((child.returncode, out), (0, b"8\n"), err)

    def test_enum_formatter_and_recovery_preserve_surrounding_items(self):
        path = ROOT / "examples/enum.sal"
        source = path.read_bytes()
        formatted = self.fmt(source)
        self.assertEqual((formatted.returncode, formatted.stdout, formatted.stderr), (0, source, b""))
        compact = b"module m;enum E{R{n:i32,m:i32},}fn f(e:E)->i32{match e{E::R{n,..}=>match n{2..=4=>1,_=>0}}}"
        formatted = self.fmt(compact)
        self.assertIn(b"E::R { n, .. } => match n", formatted.stdout)
        self.assertIn(b"2..=4 => 1", formatted.stdout)
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
        broken = self.inspect('module m; enum Bad { X( } enum Good { A, B { ok: bool } } fn tail() {}')
        self.assertTrue({"Good", "A", "B", "ok", "tail"} <= {s["name"] for s in broken["symbols"]}, broken)

    def test_enum_impact_tracks_variant_selection_and_layout(self):
        self.git("init", "-q")
        source = '''module events;
enum Key { A(i32), B(i32), C }
#[req("REQ-TAG")] fn read(k:Key) -> i32 { match k { Key::A(n) => n, _ => 0 } }
#[test] #[verifies("REQ-TAG")] fn smoke() { assert(read(Key::A(4)) == 4); }'''
        self.write(source)
        base = self.revision()
        self.write(source.replace("Key::A(n)", "Key::B(n)"))
        new = self.revision()
        report = self.impact(base + ".." + new)
        self.assertEqual(([c["after"]["name"] for c in report["changes"]], [t["name"] for t in report["retest"]]),
                         (["read"], ["smoke"]))
        self.write(source.replace("Key::A(n)", "Key::B(n)").replace("A(i32), B(i32)", "B(i32), A(i32)"))
        layout = self.revision()
        self.assertIn("read", {c["after"]["name"] for c in self.impact(new + ".." + layout)["changes"]})

    def test_match_pattern_only_edit_changes_impact(self):
        self.git("init", "-q")
        source = 'module m; #[req("R")] fn flag(n: i32) -> bool { match n { 2..5 => true, _ => false } }'
        self.write(source)
        before = self.revision()
        self.write(source.replace("2..5", "2..=4"))
        equiv = self.revision()
        self.assertEqual(self.impact(before + ".." + equiv)["changes"], [])
        self.write(source.replace("2..5", "2..=5"))
        after = self.revision()
        self.assertEqual([c["after"]["name"] for c in self.impact(equiv + ".." + after)["changes"]], ["flag"])

    def test_if_checks_both_branches_and_only_evaluates_the_selected_path(self):
        self.valid('''module branches;
fn cond(b: bool) -> bool { io::println("test"); b }
fn value(b: bool) -> i32 {
    let n = if cond(b) { io::println("then"); 4 } else { io::println("else"); 6 };
    if b { return 1; }
    let x: i32 = if b { 1 / 0 } else { 7 / 2 };
    return x;
}
fn main() { io::println(value(true)); io::println(value(false)); }''',
                   "test\nthen\n1\ntest\nelse\n3\n")
        for expression, code in [
            ("if 1 { }", "E_TYPE"),
            ("let v = if true { 1 } else { false };", "E_TYPE"),
            ("if true { 1 }", "E_TYPE"),
            ("if false { io::println(unknown); }", "E_NAME"),
            ("if false { io::println(2[mg] < 1[s]); }", "E_UNIT"),
            ('if false { log::info(Phi::new("PRIVATE-SENTINEL")); }', "E_PHI"),
            ('if Phi::new("PRIVATE-SENTINEL") {}', "E_PHI"),
        ]:
            with self.subTest(expression=expression):
                self.reject(program('io::println("before");\n' + expression), code, 4)

    def test_branch_scope_else_if_and_returns_in_nested_expressions(self):
        self.valid('''module scope;
fn select(n: i32) -> i32 {
    if n < 0 { return -1; }
    let k = if n == 0 { 0 } else if n == 1 { let n = n + 10; n } else { n };
    io::println(n);
    k
}
fn early(b: bool) -> i32 {
    io::println(if b { return 7; } else { return 8; });
}
fn main() {
    io::println(select(-4)); io::println(select(0)); io::println(select(1)); io::println(select(9));
    io::println(early(true)); io::println(early(false));
}''', "-1\n0\n0\n1\n11\n9\n9\n7\n8\n")
        self.reject(program("if true { let local = 3; } io::println(local);"), "E_NAME")
        self.reject(program("if true { let v = 1; let v = 2; }"), "E_NAME")
        self.reject("module m; fn f(b: bool) -> i32 { if b { return 3; } } fn main() {}", "E_TYPE")
        self.reject("module m; fn f() -> i32 { if false { return false; } 3 } fn main() {}", "E_TYPE")

    def test_boolean_operators_and_numeric_comparison_rules(self):
        operators = [("<", operator.lt), ("<=", operator.le), (">", operator.gt),
                     (">=", operator.ge), ("==", operator.eq), ("!=", operator.ne)]
        for left, right in [(-2147483648, 2147483647), (0, 0), (7, -1)]:
            body = f"let a: i32 = {left}; let b: i32 = {right};\n"
            expected = []
            for token, compare in operators:
                body += f"io::println(a {token} b);\n"
                expected.append(str(compare(left, right)).lower())
            self.valid(program(body), "\n".join(expected) + "\n")
        self.valid(program('io::println(1 + 2 * 3 >= 7); io::println(!false == true);'
                           'io::println("b" != "a"); io::println(500[mg] < (1[g] as f64[mg]));'
                           'let p: Phi<str>=Phi::new("x"); io::println(f"{if 2 > 1 { 7 } else { 0 }}");'),
                   "true\ntrue\ntrue\ntrue\n7\n")
        for expr, code in [("1 < 2 < 3", "E_SYNTAX"), ("true < false", "E_TYPE"),
                           ("2[mg] == 2[g]", "E_UNIT"), ("!2", "E_TYPE"),
                           ('Phi::new("PRIVATE-SENTINEL") == Phi::new("x")', "E_PHI")]:
            with self.subTest(expr=expr):
                self.reject(program("io::println(" + expr + ");"), code)
        self.reject(program("if true {} " + "else if false {} " * 512 + "else {}"), "E_SYNTAX")

    def test_if_joins_integer_context_units_and_protected_types(self):
        self.valid(program('let n: i32 = 10;\n'
                           'let left = if true { let k = if false { 7 / 2 } else { n }; '
                           'io::println(k); 7 / 2 } else { n }; io::println(left);\n'
                           'io::println(if false { n } else { 7 / 2 });\n'
                           'io::println((if true { 7 / 2 } else { 9 }) + n);\n'
                           'io::println(if true { 7 / 2 } else { 9 });'),
                   "10\n3\n3\n13\n3.5\n")
        for then, other in [("1.0", "1.0[1]"), ("1.0[1]", "1.0")]:
            self.reject(program(f"let x = if true {{ {then} }} else {{ {other} }}; "
                                "let mass = x as f64[mg];"), "E_UNIT")
        for then, other in [('Phi::new("PRIVATE-SENTINEL")', '"ok"'),
                            ('"ok"', 'Phi::new("PRIVATE-SENTINEL")')]:
            self.reject(program(f"let x = if true {{ {then} }} else {{ {other} }};"), "E_PHI")

    def test_check_stdin_validates_the_buffer_without_running_it_or_reading_the_label(self):
        label = str(self.source)
        self.write("not a program")

        def check(text):
            return subprocess.run([str(BINARY), "check", "--stdin", label], input=text,
                                  capture_output=True, text=True, timeout=12)

        checked = check(program('io::println("must not run");'))
        self.assertEqual((checked.returncode, checked.stdout, checked.stderr), (0, "", ""))
        source = (ROOT / "tests/prototype/cases/unit.sal").read_text(encoding="utf-8")
        rejected = check(source)
        self.assertEqual((rejected.returncode, rejected.stdout), (1, ""))
        self.assertIn(f"{label}:5:22: [E_UNIT]", rejected.stderr)
        self.assertEqual(self.source.read_text(encoding="utf-8"), "not a program")
        self.write(source)
        self.assertEqual(rejected.stderr, invoke("check", self.source).stderr)
        self.assertEqual(check("").returncode, 1)
        self.assertEqual(invoke("run", "--stdin", label).returncode, 2)
        (self.source.parent / "--stdin").write_text(program(""), encoding="utf-8")
        literal = subprocess.run([str(BINARY), "check", "--stdin"], cwd=self.source.parent,
                                 input="invalid", capture_output=True, text=True, timeout=12)
        self.assertEqual((literal.returncode, literal.stdout, literal.stderr), (0, "", ""))

    def test_check_recovers_across_statements_and_functions_and_respects_the_limit(self):
        lines = ["module edits;", "fn first() {", '    io::println("😀 PRIVATE-SAMPLE; }"); let a = ;',
                 "    if true { let b = ; }", "    let good = 1;", "}",
                 "#[test]", "fn second() { let c = ; }"]
        data = ("\ufeff" + "\r\n".join(lines)).encode()
        self.source.write_bytes(data)

        def findings(*flags):
            result = subprocess.run([str(BINARY), "check", *flags, "--stdin", str(self.source)],
                                    input=data, capture_output=True, timeout=10)
            self.assertEqual((result.returncode, result.stdout), (1, b""), result)
            self.assertNotIn(b"PRIVATE-SAMPLE", result.stderr)
            return result.stderr.decode().splitlines()

        many = findings("--max-errors", "8")
        places = [(line, lines[line-1].index("= ;") + 3) for line in (3, 4, 8)]
        self.assertEqual([m.split(": [")[0] for m in many], [f"{self.source}:{r}:{c}" for r, c in places])
        self.assertTrue(all("[E_SYNTAX]" in line for line in many))
        self.assertEqual(findings(), many[:1])
        self.assertEqual(findings("--max-errors", "1"), many[:1])
        self.assertEqual(findings("--max-errors", "2"), many[:2])
        self.assertEqual(invoke("check", "--max-errors", "8", self.source).stderr.splitlines(), many)
        self.assertEqual(invoke("run", self.source).stderr.splitlines(), many[:1])
        target = self.source.parent / "program"
        self.assertEqual(invoke("build", "-o", target, self.source).stderr.splitlines(), many[:1])
        self.assertFalse(target.exists())

    def test_check_resumes_at_a_declaration_after_a_missing_brace_or_broken_signature(self):
        for header in ("fn broken() { let a = 1;", "fn broken( {"):
            for prefix in ("", "async ", "export ", "export async "):
                with self.subTest(header=header, prefix=prefix):
                    self.write(f"module edits;\n{header}\n{prefix}fn next() {{ let b = ; }}\n"
                               "fn last() { let c = ; }\n")
                    result = invoke("check", "--max-errors", "10", self.source)
                    diagnostics = result.stderr.splitlines()
                    self.assertEqual(result.returncode, 1)
                    self.assertEqual(diagnostics[:1], invoke("check", self.source).stderr.splitlines())
                    self.assertEqual(len(diagnostics), 3, diagnostics)
                    self.assertIn(f":3:{len(prefix) + 21}: [E_SYNTAX]", diagnostics[1])
                    self.assertIn(":4:21: [E_SYNTAX]", diagnostics[2])

    def test_check_keeps_prior_errors_when_lexing_cannot_continue(self):
        for tail, message in (('/* fn fake() { let z = ; }', "unterminated block comment"),
                              ('"fn fake() { let z = ; }', "unterminated string literal"),
                              ('f"broken {} fn fake() {{ let z = ; }}"', "empty interpolation")):
            with self.subTest(tail=tail):
                self.write('module edits;\nfn main() {\n let a = ;\n'
                           ' io::println(f"fn fake() {{ ; }} {2}"); /* let b = ; */\n'
                           f' let tail = {tail}\n')
                result = invoke("check", "--max-errors", "50", self.source)
                self.assertEqual((result.returncode, result.stdout), (1, ""))
                errors = result.stderr.splitlines()
                self.assertEqual(len(errors), 2, errors)
                self.assertIn(":3:10: [E_SYNTAX]", errors[0])
                self.assertIn(":5:", errors[1])
                self.assertIn(message, errors[1])

    def test_collects_independent_static_diagnostics_after_syntax_is_valid(self):
        self.write("module edits;\nstruct Packet { n: i32; }\n"
                   "fn first(n: i32) -> i32 pre(missing) { n }\n"
                   'fn second() { io::println("PRIVATE-SAMPLE"); let flag: bool = 1; }\n'
                   "fn third() { let packet = Packet { n: 1 }; let moved = packet; io::println(packet.n); }\n")
        args = ("check", "--library", "--max-errors", "50", self.source)
        result = invoke(*args)
        self.assertEqual((result.returncode, result.stdout), (1, ""), result)
        errors = result.stderr.splitlines()
        self.assertEqual([re.search(r"\[(E_\w+)\]", line).group(1) for line in errors],
                         ["E_NAME", "E_TYPE", "E_MOVE"])
        self.assertNotIn("PRIVATE-SAMPLE", result.stderr)
        self.assertEqual(invoke("check", "--max-errors", "2", "--library", self.source).stderr.splitlines(), errors[:2])
        self.write("module clean; fn helper() -> i32 { 1 }")
        self.assertEqual(invoke(*args).returncode, 0)
        self.assertIn("main", invoke("check", "--max-errors", "50", self.source).stderr)
        self.write('module testonly; #[test] fn test_math() { assert(2 + 2 == 4); }')
        self.assertEqual(invoke("check", "--max-errors", "50", self.source).returncode, 0)
        self.write('module effects; fn writes() -> bool { io::println("PRIVATE-SAMPLE"); true }\n'
                   'fn main() pre(writes()) {}')
        self.assertEqual(invoke("check", "--max-errors", "50", self.source).stderr, invoke("check", self.source).stderr)
        self.assertIn("which can write output", invoke("check", self.source).stderr)

    def test_invalid_diagnostic_limits_are_usage_errors(self):
        self.write("module clean; fn main() {}")
        for args in (("0",), ("-1",), ("1.5",), ("4294967296",), ("1", "--max-errors", "2"), ()):
            with self.subTest(args=args):
                self.assertEqual(invoke("check", "--max-errors", *args, self.source).returncode, 2)

    def test_fibonacci_acceptance_example_and_contract_boundary(self):
        path = ROOT / "examples/fibonacci.sal"
        report = self.suite("--engines=both", target=path)
        self.assertEqual([(case["name"], case["status"]) for case in report["cases"]],
                         [("base_cases", "passed"), ("consecutive_terms", "passed"), ("largest_i32_term", "passed")])
        data = path.read_text(encoding="utf-8")
        for n in (-1, 47):
            with self.subTest(n=n):
                self.write(data.replace("let small = fib(10);", f"let small = fib({n});"))
                result = invoke("run", self.source)
                self.assertEqual((result.returncode, result.stdout), (1, ""))
                self.assertIn("precondition failed in `fib`", result.stderr)

    def test_published_invalid_examples(self):
        for case, code, line in [("unit", "E_UNIT", 5), ("frame", "E_SPACE", 5), ("phi", "E_PHI", 4)]:
            with self.subTest(case=case):
                fixture = Path(__file__).parent / "cases" / (case + ".sal")
                result = self.reject(fixture.read_text(encoding="utf-8"), code, line)
                self.assertNotIn("SYNTHETIC-ID", result)

    def test_first_program_in_syntax_guide(self):
        self.valid('module hello;\nimport std.io;\nexport fn main() {\n'
                   'let name = "Salus"; io::println(f"안녕, {name}!");\n}', "안녕, Salus!\n")

    def test_forward_calls_precedence_and_return(self):
        self.valid('module app.math;\nfn main() { let x = twice(1 + 2 * 3); io::println(-x + 2); }\n'
                   'fn twice(x: f64) -> f64 { return x * 2; }\n', "-12\n")

    def test_i32_literal_context_in_bindings_calls_returns_and_both_operands(self):
        self.valid(
            program('let n: i32 = 10;\nlet half = 7 / 2;\nio::println(half);\n'
                    'io::println(n + (7 / 2));\nio::println((7 / 2) + n);\n'
                    'let neg: i32 = -(7 / 2) * 2;\nio::println(neg);\n'
                    'io::println(next(7 / 2));\nio::println(quotient());\n'
                    'io::println((9 / 2) * next(1));\nio::println((7 / 2) as i32);\n'
                    'io::println(-2147483648 + n);\nio::println(n + -2147483648);')
            + 'fn next(x: i32) -> i32 { x + 1 }\nfn quotient() -> i32 { return -7 / 2; }\n',
            "3.5\n13\n13\n-6\n4\n-3\n8\n3\n-2147483638\n-2147483638\n",
        )

    def test_i32_extremes_format_and_exact_widening(self):
        self.valid(program('let low: i32 = -2147483648;\nlet high: i32 = 2147483647;\n'
                           'log::info(f"{low} to {high}");\nio::println(low as f64);\n'
                           'io::println(high as f64[mg]);\nio::println(high as i32);\n'
                           'let thousand:i32=1000;\nio::println((thousand as f64[mg]) as f64[g]);\n'
                           'let zero: i32 = -0;\nio::println(zero);\n'
                           'let padded: i32 = -' + "0" * 120 + '2147483648;\nio::println(padded);'),
                   "-2147483648 to 2147483647\n-2147483648\n2147483647 mg\n2147483647\n1 g\n0\n-2147483648\n")

    # 호스트 Python의 정수로 기대값을 구하되 나눗셈은 Salus의 0 방향 절삭 규칙으로 계산한다. i32 범위를 넘은 정답은 오버플로로 기대한다.
    def test_i32_binary_operations_against_unbounded_integer_oracle(self):
        values = (-2147483648, -46341, -1, 0, 1, 46341, 2147483647)

        def truncate(a, b):
            magnitude = abs(a) // abs(b)
            return -magnitude if (a < 0) != (b < 0) else magnitude

        for op, calculate in (("+", operator.add), ("-", operator.sub),
                              ("*", operator.mul), ("/", truncate)):
            prefix = f"module oracle;\nfn apply(a: i32, b: i32) -> i32 {{\n    return a {op} b;\n}}\n"
            calls, output = [], []
            for a, b in itertools.product(values, repeat=2):
                call = f"io::println(apply({a}, {b}));"
                if op == "/" and b == 0:
                    reason = "i32 division by zero"
                else:
                    exact = calculate(a, b)
                    if -(2**31) <= exact < 2**31:
                        calls.append(call)
                        output.append(str(exact))
                        continue
                    reason = f"i32 overflow in `{op}`"
                with self.subTest(a=a, op=op, b=b):
                    self.runtime_error(prefix + 'fn main() { io::println("before"); ' + call
                                       + ' io::println("after"); }\n', "before\n", 3, 14, reason)
            with self.subTest(op=op):
                self.valid(prefix + "fn main() {\n" + "\n".join(calls) + "\n}\n", "\n".join(output) + "\n")

    def test_i32_rejects_out_of_range_literals_and_implicit_conversion(self):
        for expr in ("2147483648", "-2147483649", "9" * 90, "1.0", "1e0", "1[mg]", "1[1]"):
            with self.subTest(expr=expr):
                self.reject(program(f"let n: i32 = {expr};"), "E_TYPE")
        for body in ("let f=3; let n:i32=f;", "let f=3; let n=f as i32;",
                     "let n=1.0 as i32;", "let n=1[1] as i32;",
                     "let n:i32=1; let f:f64=n;", "let n:i32=1; let f=2; let sum=f+n;",
                     "let n:i32=1; let sum=n+2.0;", "let n:i32=1; let sum=2[mg]*n;"):
            with self.subTest(body=body):
                self.reject(program(body), "E_TYPE")
        self.reject(program('io::println("early");') + 'fn unused() -> i32 { 1.0 }\n', "E_TYPE")
        self.reject(program('let n:i32=1; let mass=(n as f64[1]) as f64[kg];'), "E_UNIT")
        message = self.reject(program("let mass: i32[mg] = 1;"), "E_SYNTAX")
        self.assertIn("f64[unit]", message)
        self.reject(program('let n:i32=1; let secret=Phi::new("PRIVATE-SENTINEL"); let sum=n+secret;'),
                    "E_PHI")

    def test_i32_negation_and_intermediate_overflow_only_when_reached(self):
        for expr, symbol in (("--2147483648", "-"), ("-low", "-"), ("(2147483647 + 1) - 1", "+")):
            with self.subTest(expr=expr):
                line = "let result: i32 = " + expr + ";"
                self.runtime_error(program('let low:i32=-2147483648;\nio::println("before");\n'
                                           + line + '\nio::println("after");'),
                                   "before\n", 5, line.index(symbol) + 1, f"i32 overflow in `{symbol}`")
        self.valid(program('io::println("ok");') + 'fn unused() -> i32 { 1 / 0 }\n', "ok\n")

    def test_i32_preserves_operand_effects_before_overflow(self):
        line = "    let value = left() + right();"
        source = ('module effects;\nfn left() -> i32 { io::println("left"); 2147483647 }\n'
                  'fn right() -> i32 { io::println("right"); 1 }\nfn main() {\n'
                  + line + '\n    io::println("after");\n}\n')
        self.runtime_error(source, "left\nright\n", 5, line.index("+") + 1, "i32 overflow in `+`")

    def test_unit_conversions_against_known_scales(self):
        # 독립 표는 mg, 초, mm, mL을 기본 단위로 사용한다.
        groups = [{"ug": .001, "mg": 1, "g": 1000, "kg": 1000000},
                  {"ms": .001, "s": 1, "min": 60, "h": 3600},
                  {"mm": 1, "cm": 10, "m": 1000}, {"mL": 1, "L": 1000}]
        pairs = [(a, b, scales[a] / scales[b]) for scales in groups
                 for a, b in itertools.product(scales, repeat=2)]
        self.write(program("\n".join("io::println(1.0[%s] as f64[%s]);" % (a,b) for a,b,_ in pairs)))
        result = invoke("run", self.source)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(len(result.stdout.splitlines()), len(pairs))
        for (a, b, expected), row in zip(pairs, result.stdout.splitlines()):
            with self.subTest(source=a, target=b):
                value, unit = row.split()
                self.assertEqual(unit, b)
                self.assertAlmostEqual(float(value), expected, delta=abs(expected)*1e-12)

    def test_compound_units_and_explicit_scale(self):
        self.valid(program("let rate: f64[mg/h] = 2.0[mg/kg/h] * 3.0[kg];\n"
                           "let conc = 3000.0[ug/mL];\n"
                           "io::println((rate / conc) as f64[mL/h]);\n"
                           "io::println((250.0[mL] / 1.0[L]) as f64[1]);\n"
                           "io::println((250.0[mL] / 1.0[L]) as f64[%]);"), "2 mL/h\n0.25\n25 %\n")

    def test_compound_scale_against_rational_oracle(self):
        cases = [("mL", "mm.mm.mm", Fraction(1000)),
                 ("g/h", "mg/s", Fraction(1000, 3600)),
                 ("mm/min", "cm/h", Fraction(60, 10)),
                 ("mL/L", "%", Fraction(100, 1000))]
        self.write(program("\n".join(f"io::println(13[{a}] as f64[{b}]);" for a,b,_ in cases)))
        result = invoke("run", self.source)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(len(result.stdout.splitlines()), len(cases))
        for (_, unit, ratio), row in zip(cases, result.stdout.splitlines()):
            value, label = row.split()
            self.assertEqual(label, unit)
            self.assertAlmostEqual(float(value), float(13*ratio), places=12)
        message = self.reject(program("io::println(1[mg.mg.mg.mg.mg.mg.mg] as f64[g.g.g.g.g.g.g]);"), "E_UNIT")
        self.assertRegex(message.lower(), r"exact|precision|correctly rounded")

    def test_units_at_arithmetic_binding_call_return_and_cast(self):
        cases = [program("io::println(3[kg] + 2[s]);"),
                 program("let elapsed: f64[min] = 5[mm];"),
                 program("let mixed = 1[mg] + 2[g];"),
                 program("let value = (1[s] as f64) as f64[mg];"),
                 program("io::println(1[kg] as f64[s]);"),
                 program("io::println(1[notAUnit]);"),
                 "module x; fn wrong() -> f64[kg] { 2[ms] } fn main() {}",
                 "module x; fn take(x: f64[h]) {} fn main() { take(3[m]); }"]
        for source in cases:
            with self.subTest(source=source):
                self.reject(source, "E_UNIT")
        self.valid(program("let scalar = 2.5; io::println(scalar as f64[kg]);"), "2.5 kg\n")

    def test_dimensionless_quantities_and_raw_attachment(self):
        self.valid("module ratio; fn ratio(x: f64[1]) -> f64[1] { x }\n"
                   "fn main() { let part = 0.25[1]; io::println(ratio(part) as f64[%]);\n"
                   "io::println((2[mg] / 2[mg]) as f64[%]);\n"
                   "let scalar: f64 = 0.25; io::println(scalar as f64[%]);\n"
                   "io::println((50[%] as f64[1]) as f64[%]); }", "25 %\n100 %\n0.25 %\n50 %\n")
        self.reject(program("let quantity = 0.25[1] as f64[kg];"), "E_UNIT")

    def test_unit_token_boundaries(self):
        for body in ["io::println(1[m L]);", "let x: f64[m g] = 1[mg];",
                     "io::println(1[g] as f64[k g]);", "let x = 1[mg*s];"]:
            with self.subTest(body=body):
                self.reject(program(body), "E_UNIT")
        self.valid(program("let x: f64[mg / h] = 10[mg / h]; io::println(x);"), "10 mg/h\n")

    def test_coordinate_transform_both_directions(self):
        for before, after in (("Lps", "Ras"), ("Ras", "Lps")):
            with self.subTest(before=before):
                self.valid(program(f"let a = Point3::<{before}>::new(2[mm], -4[mm], 7[mm]);\n"
                                   f"let b = Point3::<{after}>::new(-2[mm], 4[mm], 10[mm]);\n"
                                   f"let mapped = Affine::<{before}, {after}>::flip_xy() * a;\n"
                                   "io::println(mapped.distance(b));"), "3 mm\n")

    def test_frame_errors_at_boundaries_and_wrong_transform_direction(self):
        point = "Point3::<Ras>::new(1[mm], 2[mm], 3[mm])"
        cases = [program(f"let a: Point3<Lps> = {point};"),
                 program(f"let a = {point} as Point3<Lps>;"),
                 program(f"let a = Affine::<Lps,Ras>::flip_xy() * {point};"),
                 f"module x; fn f(p: Point3<Lps>) {{}} fn main() {{ f({point}); }}"]
        for source in cases:
            with self.subTest(source=source):
                self.reject(source, "E_SPACE")

    def test_protection_survives_alias_clone_and_function_return(self):
        header = 'module x; fn identity(p: Phi<str>) -> Phi<str> { p.clone() }\n'
        inner = 'let a = Phi::new("PRIVATE-SENTINEL"); let b = identity(a);\n'
        for sink in ("log::info(b);", "io::println(b);", 'log::info(f"event {b}");',
                     "let raw: str = b;", "let raw = b as str;"):
            with self.subTest(sink=sink):
                self.reject(header + "fn main() {\n" + inner + sink + "\n}", "E_PHI", 4)
        self.valid(header + "fn main() {" + inner + 'log::info("handled");}', "handled\n")

    def test_checks_all_functions_before_any_side_effect(self):
        self.reject('module x;\nfn main() { io::println("too early"); }\n'
                    'fn unused(p: PatientId) { log::info(p); }', "E_PHI", 3)
        self.reject('module x;\nfn main() { return; log::info(Phi::new("PRIVATE-SENTINEL")); }',
                    "E_PHI", 2)

    def test_format_strings_comments_and_escapes(self):
        self.valid(program('/* one /* two */ */ let x = 2e1; // comment\n'
                           'io::println(f"{{tag}} {x + 2}"); io::println("a\\tb");'), "{tag} 22\na\tb\n")

    def test_invalid_syntax_and_full_input(self):
        for source in ("module x; fn main() { let a = ; }", "module x; fn main() {} trailing",
                       'module x; fn main() { io::println(f"bad {1"); }', "module x; /* open",
                       "module x; fn main() { let x = 1[mg; }"):
            with self.subTest(source=source):
                self.reject(source, "E_SYNTAX")
        self.reject(program("let x = (3 + 1); \nio::println(;)"), "E_SYNTAX", 4)

    def test_name_resolution_and_static_types(self):
        for source in (program("let x = missing;"), program("let x=1; let x=2;"),
                       "module x; fn main() {} fn main() {}", "module x; fn f(x: f64, x: f64) {} fn main() {}"):
            with self.subTest(source=source):
                self.reject(source, "E_NAME")
        self.reject('module x; fn main() {} fn wrong()->f64 { "text" }', "E_TYPE")

    def test_grammar_list_terminators_and_bounded_expression(self):
        self.valid("module x; fn keep(x: f64,) -> f64 { ; x } fn main() { ;; io::println(keep(3,),); }",
                   "3\n")
        self.valid(program("let p: Point3<Ras,> = Point3::<Ras,>::new(1[mm],2[mm],3[mm],);\n"
                           "let q = Affine::<Ras,Lps,>::flip_xy() * p;\n"
                           "io::println(q.distance(q,));"), "0 mm\n")
        self.valid(program("io::println(" + "+".join(["1"]*36) + ");"), "36\n")
        self.reject(program("io::println(" + "+".join(["1"]*1024) + ");"), "E_SYNTAX")

    def test_terminal_debugger_stops_before_execution_and_masks_local_text(self):
        self.write(program('let label = "TEXT-DEBUG-CANARY";\n'
                           'let protected = Phi::new("PHI-DEBUG-CANARY");\n'
                           'let amount: i32 = 4;\n'
                           'io::println(amount);'))
        def debug(commands):
            return subprocess.run([str(BINARY), "debug", str(self.source)], input=commands,
                                  capture_output=True, text=True, timeout=8)
        # 6번 줄은 print이며, 그 지점에서 종료하면 실제 프로그램 효과가 억제되어야 한다.
        stopped = debug("b 6\nc\nlocals\nbt\nq\n")
        self.assertEqual(stopped.returncode, 0, stopped)
        transcript = stopped.stdout + stopped.stderr
        for name in ("label", "protected", "amount", "main", "<masked>"):
            self.assertIn(name, transcript)
        self.assertNotIn("TEXT-DEBUG-CANARY", transcript)
        self.assertNotIn("PHI-DEBUG-CANARY", transcript)
        self.assertNotRegex(stopped.stdout, r"(?m)^4$")
        at_literal = debug("s\nUNLISTED-TEXT-CANARY\nq\n")
        self.assertEqual(at_literal.returncode, 0, at_literal)
        self.assertNotRegex(at_literal.stdout + at_literal.stderr, "TEXT-DEBUG-CANARY|UNLISTED-TEXT-CANARY")
        completed = debug("c\n")
        self.assertEqual(completed.returncode, 0, completed)
        self.assertEqual(completed.stdout, "4\n")

    def test_data_breakpoint_tracks_child_writes_without_changing_a_replayed_schedule(self):
        source = ROOT / "examples/lost_update.sal"
        failed = invoke("run", "--engine", "mir", "--explore-schedules", source)
        self.assertEqual(failed.returncode, 1, failed)
        path = json.loads(failed.stdout)["failure"]["schedulePath"]
        for flags, expected, status in [((), [("0", "1"), ("1", "2")], 0),
                                        (("--schedule-path", path), [("0", "1")], 1)]:
            with self.subTest(flags=flags):
                normal = invoke("run", "--engine", "mir", *flags, "--trace-tasks", "--trace-result", source)
                debug = subprocess.run([BINARY, "debug", *flags, "--trace-tasks", "--trace-result", source],
                    input="b 12\nc\nwatch cell\nd 12\nc\nbt\nc\nc\n", text=True, capture_output=True, timeout=10)
                self.assertEqual((debug.returncode, debug.stdout), (status, normal.stdout), debug)
                self.assertEqual(normal.returncode, status)
                self.assertEqual(re.findall(r"\[data breakpoint\] cell \(#\d+\) (\d+) -> (\d+) increment at .*:5:10", debug.stderr), expected)
                self.assertIn("#0 increment", debug.stderr)
                self.assertIn("#1 update", debug.stderr)
                # 이 트레이스에는 감시 대상 저장뿐 아니라 모든 디스패치가 들어 있다.
                events = lambda text: re.findall(r"(?:task=\d+ [^\n]+|result i32:-?\d+)", text)
                self.assertTrue(events(normal.stderr))
                self.assertEqual(events(debug.stderr), events(normal.stderr))

    def test_data_breakpoint_distinguishes_shadowed_cells_and_destructor_writes(self):
        self.write("""module watches;
struct Guard { cell: AtomicI32; ~Guard() { self.cell.store(-9); } }
fn main() {
    let cell = AtomicI32::new(4);
    let alias = cell.clone();
    let n: i32 = 2;
    let guard = Guard { cell: alias };
    { let cell = AtomicI32::new(4); cell.store(88); };
    io::println(cell.load());
    alias.store(4);
    alias.store(11);
}
""")
        recording = self.source.with_suffix(".salrec")
        env = dict(os.environ, XDG_STATE_HOME=str(self.source.parent / "keys"))
        commands = "watch cell\nb 7\nc\nwatch n\nwatch cell\nwatch alias\nwatch\nd 7\nc\nlocals\nc\nbt\nunwatch 1\nwatch\nc\n"
        debug = subprocess.run([BINARY, "debug", "--record", recording, self.source], input=commands,
                               env=env, text=True, capture_output=True, timeout=10)
        self.assertEqual((debug.returncode, debug.stdout), (0, "4\n"), debug)
        self.assertEqual(debug.stderr.count("[data breakpoint]"), 2, debug.stderr)
        self.assertIn("4 -> 11 main", debug.stderr)
        self.assertIn("11 -> -9", debug.stderr)
        self.assertIn("deleted data breakpoint", debug.stderr)
        self.assertIn("no data breakpoints", debug.stderr)
        self.assertEqual(debug.stderr.count("watch needs a visible AtomicI32"), 2)
        replay = subprocess.run([BINARY, "replay", recording, "--source", self.source], env=env,
                                text=True, capture_output=True, timeout=10)
        self.assertEqual((replay.returncode, replay.stdout, replay.stderr), (0, debug.stdout, ""), replay)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_data_breakpoint_survives_hot_reload_and_releases_by_id(self):
        source = ("module edit;\nfn write(alias: AtomicI32) { alias.store(5); }\nfn main() {\n"
                  "    let cell = AtomicI32::new(-1);\n    write(cell);\n    cell.store(30);\n}\n")
        self.write(source)
        with self.live_debugger() as (child, prompt):
            prompt("b 5")
            self.assertIn("[breakpoint]", prompt("c"))
            cell = re.search(r"#(\d+)", prompt("watch cell")).group(1)
            prompt("d 5")
            self.write(source.replace("alias.store(5)", "alias.store(23)"))
            self.assertIn("revision 2", prompt("reload"))
            self.assertIn("-1 -> 23 write", prompt("c"))
            self.assertIn("deleted data breakpoint", prompt("unwatch " + cell))
            out, err = child.communicate(b"c\n", timeout=10)
            self.assertEqual((child.returncode, out), (0, b""), err)
            self.assertNotIn(b"[data breakpoint]", err)

    # 조건이 참일 때만 해당 중단점의 적중 수를 올린다. 인접한 실수 값을 사용해 조건 평가에서 정밀도를 잃는 경우도 구별한다.
    def test_debug_conditions_count_matching_calls_and_preserve_unrounded_values(self):
        self.write("""module monitor;
fn read_mass(n: i32, mass: f64[mg]) {
    io::println(n); io::println(n);
}
fn main() {
    read_mass(0, 750[mg]);
    read_mass(1, 1000[mg]);
    read_mass(2, 1000.0000000000002[mg]);
    read_mass(3, 1001[mg]);
}
""")
        for rule, expected in (("hit 2 if (mass as f64[g]) >= 1[g]", ["2"]),
                               ("if match n { 1..=2 if mass >= 1000[mg] => true, _ => false }", ["1", "2"]),
                               ("if mass > 1000[mg]", ["2", "3"]),
                               ("hit %2", ["1", "3"]), ("hit >= 3", ["2", "3"])):
            with self.subTest(rule=rule):
                debug = subprocess.run([str(BINARY), "debug", str(self.source)],
                                       input="b 3 " + rule + "\nc\n" + "locals\nc\n" * 4,
                                       capture_output=True, text=True, timeout=10)
                self.assertEqual(debug.returncode, 0, debug)
                self.assertEqual(re.findall(r"n: i32 = (\d+)", debug.stderr), expected)
                self.assertEqual(debug.stdout, "0\n0\n1\n1\n2\n2\n3\n3\n")

    def test_debug_rejects_effects_private_values_and_incompatible_units_before_running(self):
        self.write("""module private_values;
fn main() {
    let tag = Phi::new("RULE-PHI-CANARY");
    let note = "RULE-STRING-CANARY";
    let mass = 1[mg];
    io::println(mass);
}
""")
        commands = ["b 6 if mass == 1[mg]", "b 6 if tag == tag", "b 6 if note == note",
                    'b 6 if note == "RULE-LITERAL-CANARY"', "b 6 if io::read_line()",
                    'b 6 if match note { "RULE-PATTERN-CANARY" => true, _ => false }',
                    'b 6 if if let "RULE-PATTERN-CANARY" = tag { true } else { false }',
                    "b 6 if match true { false => io::read_line(), _ => true }",
                    "b 6 if mass < 1[s]", "b 6 hit 0", "b", "c", "locals", "d 6", "c"]
        debug = subprocess.run([str(BINARY), "debug", str(self.source)], input="\n".join(commands) + "\n",
                               capture_output=True, text=True, timeout=10)
        self.assertEqual(debug.returncode, 0, debug)
        self.assertEqual(debug.stdout, "1 mg\n")
        self.assertEqual(debug.stderr.count("[breakpoint]"), 1)
        self.assertIn("incompatible units", debug.stderr)
        self.assertIn("positive 32-bit integer", debug.stderr)
        self.assertIn("only bool, i32 and f64", debug.stderr)
        self.assertIn("deleted the breakpoint", debug.stderr)
        self.assertNotIn("CANARY", debug.stdout + debug.stderr)

    def test_debug_checks_the_whole_file_and_has_no_effect_when_input_closes(self):
        self.write(program('io::println("EARLY-OUTPUT");\nlet broken = missing;'))
        result = invoke("debug", self.source)
        self.assertEqual(result.returncode, 1, result)
        self.assertIn("E_NAME", result.stderr)
        self.assertNotIn("EARLY-OUTPUT", result.stdout + result.stderr)
        self.write(program('io::println("SHOULD-NOT-EXECUTE");'))
        eof = subprocess.run([str(BINARY), "debug", str(self.source)], input="", capture_output=True,
                             text=True, timeout=5)
        self.assertNotIn("SHOULD-NOT-EXECUTE", eof.stdout + eof.stderr)

    def test_terminal_panic_reports_fault_categories_and_preserves_diagnostics(self):
        fixtures = ROOT / "review/g2-coverage/sources"
        cases = [(name, (fixtures / (source + ".sal")).read_text()) for name, source in (
            ("pre", "precondition"), ("post", "postcondition"), ("division", "div-zero"),
            ("overflow", "overflow-add"), ("bounds", "out-of-bounds"), ("assert", "unwind-assert"))]
        cases += [
            ("recursion", "module rec; fn more() -> i32 { more() } fn main() { let x = more(); }"),
            ("division", program("io::println(1.0 / 0.0);")),
            ("channel", "module ch; async fn main() { let ch = channel::bounded(0); }"),
            ("clock", "module time; async fn main() { time::sleep_until(-1).await; }"),
            ("clock", "module time; async fn main() { task::timeout_at(-1, async |s| {}).await; }"),
        ]
        for kind, source in cases:
            with self.subTest(kind=kind, source=source):
                self.write(source)
                run = invoke("run", "--engine", "mir", self.source)
                self.assertEqual(run.returncode, 1, run)
                debug = subprocess.run([str(BINARY), "debug", str(self.source)], text=True, timeout=10,
                                       input="panic\npanic on\nc\nbt\nlocals\nc\n", capture_output=True)
                self.assertEqual((debug.returncode, debug.stdout), (run.returncode, run.stdout), debug)
                self.assertIn("panic breakpoints off", debug.stderr)
                self.assertEqual(debug.stderr.count("[panic]"), 1)
                self.assertIn("[panic] [E_RUNTIME] " + kind + " ", debug.stderr)
                self.assertIn("#0 ", debug.stderr)
                self.assertTrue(debug.stderr.endswith(run.stderr.splitlines()[-1] + "\n"), debug)

    def test_terminal_can_quit_at_deadlock_or_disable_panic_before_cleanup(self):
        self.write(GUARDS + """
async fn parked(ch: Channel<i32>) { let g = make("cleanup"); ch.recv().await; }
async fn main() {
    let ch = channel::bounded(1);
    task::scope(async |s| { s.spawn(parked(ch)); }).await;
}""")
        for schedule in ("sender-first", "receiver-first"):
            debug = subprocess.run([str(BINARY), "debug", "--schedule", schedule, str(self.source)],
                                   input="panic on\nc\nbt\nq\n", capture_output=True, text=True, timeout=10)
            self.assertEqual(debug.returncode, 0, debug)
            self.assertIn("[panic] [E_RUNTIME] deadlock parked", debug.stderr)
            self.assertNotIn("audit:cleanup", debug.stderr)
        self.write("module double; struct Bomb { ~Bomb() { assert(false); } } " +
                   "fn main() { let b = Bomb {}; assert(false); }")
        debug = subprocess.run([str(BINARY), "debug", str(self.source)], input="panic on\nc\npanic off\nc\n",
                               capture_output=True, text=True, timeout=10)
        self.assertEqual(debug.returncode, 1, debug)
        self.assertEqual(debug.stderr.count("[panic]"), 1)
        self.assertNotIn("[panic during unwind]", debug.stderr)
        self.assertIn("double panic while unwinding: assertion failed", debug.stderr)

    def test_unicode_column_and_explanation(self):
        body = 'io::println("한글"); io::println(1[mg] + 1[s]);'
        diagnostic = self.reject(program(body), "E_UNIT", 3)
        self.assertIn(f":3:{body.index('+')+1}: [E_UNIT]", diagnostic)
        self.assertIn("mg", diagnostic)
        self.assertIn("s", diagnostic)

    def test_runtime_failure_is_separate_from_check(self):
        for source in [program("io::println(1.0 / 0.0);"),
                       "module x; fn looped() -> f64 { looped() } fn main() { io::println(looped()); }"]:
            with self.subTest(source=source):
                self.write(source)
                self.assertEqual(invoke("check", self.source).returncode, 0)
                run = invoke("run", self.source)
                self.assertEqual((run.returncode, run.stdout), (1, ""))
                self.assertIn("[E_RUNTIME]", run.stderr)

    def test_command_contract(self):
        self.assertEqual(invoke("--help").returncode, 0)
        for args in [(), ("unknown", "file"), ("run", self.source), ("check",), ("run", "a", "b")]:
            with self.subTest(args=args):
                self.assertEqual(invoke(*args).returncode, 2)


    # ----- 빌드한 실행 파일의 실행 기록(engine native) ---------------------------------------------------
    #
    # salus build(또는 emit-llvm과 libsalus_rt.a의 직접 링크)로 만든 실행 파일은 --record로 스스로 실행을 기록한다.
    # 인터프리터를 부르지 않으며, 실행할 때 컴파일러와 소스가 없어도 된다. 기록 평문은 문서의 형식대로 record_payload가
    # 독립적으로 만든 바이트와 비교한다(네이티브 생산자 표지 64).

    def run_native(self, binary, *args, stdin=b"", state=None):
        env = dict(os.environ, XDG_STATE_HOME=str(state or self.source.parent / "private state"))
        return subprocess.run([str(binary), *map(str, args)], input=stdin, capture_output=True, env=env, timeout=20)

    def build_native(self, target, output, *flags):
        built = invoke("build", "-o", output, *flags, target)
        self.assertEqual((built.returncode, built.stdout, built.stderr), (0, "", ""), built)
        return output

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_built_executable_records_scalar_outcomes_and_consumed_input_without_its_source(self):
        state = self.key_state()
        _, unseal = self.aead()
        built, moved = self.source.parent / "built", self.source.parent / "moved"
        built.mkdir()
        moved.mkdir()
        pump = ("module pump;\nfn main() -> i32 {\n    let a = io::read_line();\n    io::println(a);\n"
                "    let b = io::read_line();\n    io::println(text::byte_len(b));\n    -7\n}\n")
        fixture = moved / "fixture.txt"
        fixture.write_bytes(b"first\r\nsecond")  # CRLF와 개행 없이 끝나는 마지막 줄이다.
        stdin_fixture = moved / "stdin.txt"
        stdin_fixture.write_bytes(b"x\ny\nz\n")
        i32 = lambda value: struct.pack("<Bi", 1, value)
        cases = [  # 이름, 소스, 입력 방식, 표준 입력, 소비한 바이트, 결과 바이트
            ("external", pump, "external", b"", b"first\r\nsecond", i32(-7)),
            ("embedded", pump, "embedded", b"", b"first\r\nsecond", i32(-7)),
            ("stdin", pump, "stdin", b"x\ny\nz\n", b"x\ny\n", i32(-7)),  # 읽지 않은 z는 기록하지 않는다.
            ("quiet", "module quiet;\nfn main() -> i32 { -2147483648 }\n", "stdin", b"unused\n", b"", i32(-2147483648)),
            ("zero", "module zero;\nfn main() -> i32 { 0 }\n", "stdin", b"", b"", i32(0)),
            ("empty", "module empty;\nfn main() {}\n", "stdin", b"unused\n", b"", b"\x00"),
        ]
        for name, text, mode, stdin, consumed, outcome in cases:
            with self.subTest(name=name):
                source = built / (name + ".sal")
                source.write_text(text, encoding="utf-8")
                binary = self.build_native(source, built / name)
                plain = self.run_native(binary, stdin=consumed + b"z\n" if mode == "stdin" else consumed)
                self.assertEqual((plain.returncode, plain.stderr), (0, b""))
                shutil.move(binary, moved / name)
                source.unlink()
                record = moved / (name + ".salrec")
                args = ["--record", record]
                if mode != "stdin":
                    args += ["--input", fixture] + (["--embed-input"] if mode == "embedded" else [])
                ran = self.run_native(moved / name, *args, stdin=stdin, state=state)
                self.assertEqual((ran.returncode, ran.stdout, ran.stderr), (0, plain.stdout, b""))
                header, payload = unseal(record)
                self.assertEqual(header, b"SALREC01")
                self.assertEqual(payload, record_payload(str(source), [text.encode()], consumed, flags=64,
                                                         embed=mode == "embedded", outcome=outcome))
                shown = "embedded" if mode == "embedded" else "external" if consumed else "empty"
                info = self.recorded("replay", record, "--info", state=state)
                self.assertEqual(json.loads(info.stdout), {"version": 1, "engine": "native", "input": shown, "events": 0})
                for extra in ([], ["--summary"]):
                    self.assertEqual(self.recorded("replay", record, "--info", "--debug-sources", "1", *extra,
                                                   state=state).stdout, info.stdout)
                # 기록한 절대 경로에는 소스가 없다. 옮긴 사본으로 기본(MIR)·AST·MIR·디버거 재생을 한다.
                missing = self.recorded("replay", record, state=state)
                self.assertEqual((missing.returncode, missing.stderr),
                                 (2, b"salus: cannot read recorded source; use --source FILE\n"))
                copy = moved / (name + " copy.sal")
                copy.write_text(text, encoding="utf-8")
                given = {"external": ["--input", fixture], "embedded": []}.get(
                    mode, ["--input", stdin_fixture] if consumed else [])
                for engine in ([], ["--engine", "ast"], ["--engine", "mir"]):
                    again = self.recorded("replay", record, "--source", copy, *given, *engine, state=state)
                    self.assertEqual((again.returncode, again.stdout, again.stderr), (0, plain.stdout, b""), engine)
                debug = self.recorded("replay", record, "--source", copy, *given, "--debug", stdin=b"continue\n",
                                      state=state)
                self.assertEqual((debug.returncode, debug.stdout), (0, plain.stdout), debug.stderr)
                if consumed and mode != "embedded":
                    other = moved / "other.txt"
                    other.write_bytes(consumed[:-1] + b"!")
                    changed = self.recorded("replay", record, "--source", copy, "--input", other, state=state)
                    self.assertEqual((changed.returncode, changed.stdout, changed.stderr),
                                     (2, b"", b"salus: replay input has changed\n"))

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_built_executable_records_the_panic_position_in_scalar_columns_and_the_double_panic(self):
        state = self.key_state()
        _, unseal = self.aead()
        # 열은 유니코드 스칼라 값으로 센다. `/`는 4칸 들여쓰기 뒤 13번째 문자이므로 17열이다(UTF-8 바이트로는 22,
        # 편집기의 UTF-16 코드 단위로는 18). 기록과 진단은 같은 Salus 열을 쓴다.
        unicode = ("module unicode;\nfn ratio(n: i32) -> i32 {\n    /* 한😀 */ 60 / n\n}\n"
                   "fn main() -> i32 { io::println(1); ratio(0) }\n")
        bomb_line = 'struct Bomb { label: str; ~Bomb() { trace::audit(self.label); assert(false); } }'
        bomb = ("module bomb;\n" + bomb_line + "\nfn main() {\n    let b = Bomb { label: \"outer\" };\n"
                "    io::println(\"before\");\n    assert(1 == 2);\n}\n")
        for name, text, line, column, stdout, message in [
                ("unicode", unicode, 3, 17, b"1\n", "i32 division by zero"),
                ("bomb", bomb, 2, bomb_line.index("assert(false)") + 1, b"before\n",
                 "double panic while unwinding: assertion failed")]:
            with self.subTest(name=name):
                source = self.source.parent / (name + ".sal")
                source.write_text(text, encoding="utf-8")
                binary = self.build_native(source, self.source.parent / name)
                plain = self.run_native(binary)
                diagnostic = f"{source}:{line}:{column}: [E_RUNTIME] {message}\n".encode()
                self.assertEqual((plain.returncode, plain.stdout), (1, stdout))
                self.assertTrue(plain.stderr.endswith(diagnostic), plain.stderr)
                record = self.source.parent / (name + ".salrec")
                ran = self.run_native(binary, "--record", record, state=state)
                # 정리가 낸 효과(감사 한 줄)와 원래 진단은 기록하지 않는 실행과 바이트가 같다.
                self.assertEqual((ran.returncode, ran.stdout, ran.stderr), (1, stdout, plain.stderr))
                self.assertEqual(unseal(record)[1], record_payload(str(source), [text.encode()], flags=64,
                                                                   outcome=struct.pack("<BII", 2, line, column)))
                copy = self.source.parent / (name + " moved.sal")
                shutil.move(source, copy)
                expected = plain.stderr.replace(str(source).encode(), str(copy).encode())
                for engine in (["--engine", "ast"], ["--engine", "mir"], []):
                    again = self.recorded("replay", record, "--source", copy, *engine, state=state)
                    self.assertEqual((again.returncode, again.stdout, again.stderr), (1, stdout, expected), engine)
                debug = self.recorded("replay", record, "--source", copy, "--debug", stdin=b"continue\n", state=state)
                self.assertEqual((debug.returncode, debug.stdout), (1, stdout), debug.stderr)

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_built_nested_project_records_v2_and_tells_same_named_module_files_apart(self):
        state = self.key_state()
        _, unseal = self.aead()
        tree = self.source.parent / "tree"
        common = lambda side: (f"module {side}.common;\nexport fn ratio(n: i32) -> i32 {{\n"
                               "    /* 한😀 */ 60 / n\n}\n")
        files = {"app/main.sal": "module clinic.main;\nimport west.door;\nimport east.room;\nfn main() -> i32 {\n"
                                 "    let n = text::byte_len(io::read_line());\n    io::println(door::read(n));\n"
                                 "    io::println(room::read(n - 6));\n    n\n}\n"}
        for side, via in (("west", "door"), ("east", "room")):
            files[f"app/{side}/{via}.sal"] = (f"module {side}.{via};\nimport {side}.common;\n"
                                              "export fn read(n: i32) -> i32 { common::ratio(n) }\n")
            files[f"app/{side}/common.sal"] = common(side)
        for name, text in files.items():
            (tree / name).parent.mkdir(parents=True, exist_ok=True)
            (tree / name).write_text(text, encoding="utf-8")
        project = tree / "clinic.salproj"  # entry가 하위 디렉터리에 있는 프로젝트다(모듈 뿌리는 app/).
        project.write_text('entry "app/main.sal";\n', encoding="utf-8")
        entry = json.loads(invoke("project", project).stdout)["entry"]
        binary = self.build_native(project, self.source.parent / "clinic")
        order = ["app/main.sal", "app/west/door.sal", "app/west/common.sal", "app/east/room.sal", "app/east/common.sal"]
        texts = [(tree / name).read_bytes() for name in order]
        names = [b"", b"west.door", b"west.common", b"east.room", b"east.common"]
        moved = self.source.parent / "elsewhere"
        shutil.move(tree, moved)  # 실행 파일은 빌드한 트리 없이 기록한다.
        record = self.source.parent / "clinic.salrec"
        ran = self.run_native(binary, "--record", record, stdin=b"abcd\r\n", state=state)
        east = f"{Path(entry).parent}/east/common.sal:3:17: [E_RUNTIME] i32 division by zero\n".encode()
        self.assertEqual((ran.returncode, ran.stdout, ran.stderr), (1, b"10\n", east))
        header, payload = unseal(record)
        self.assertEqual(header, b"SALREC02")
        self.assertEqual(payload, record_payload(entry, texts, b"abcd\r\n", flags=64,
                                                 sources=[(n, sha_hex(t)) for n, t in zip(names, texts)],
                                                 outcome=struct.pack("<BIII", 2, 4, 3, 17)))
        info = json.loads(self.recorded("replay", record, "--info", state=state).stdout)
        self.assertEqual(info, {"version": 2, "engine": "native", "input": "external", "events": 0, "sources": 5,
                                "debugger": False})
        negotiated = json.loads(self.recorded("replay", record, "--info", "--debug-sources", "1", state=state).stdout)
        self.assertEqual(negotiated, {**info, "debugger": True})
        self.assertEqual(json.loads(self.recorded("replay", record, "--info", "--debug-sources", "1", "--summary", state=state).stdout), negotiated)
        fixture = self.source.parent / "line.txt"
        fixture.write_bytes(b"abcd\r\n")
        expected = east.replace(str(Path(entry).parent).encode(), str(moved / "app").encode())
        for engine in (["--engine", "ast"], ["--engine", "mir"], []):
            again = self.recorded("replay", record, "--source", moved / "clinic.salproj", "--input", fixture, *engine,
                                  state=state)
            self.assertEqual((again.returncode, again.stdout, again.stderr), (1, b"10\n", expected), engine)
        debug = self.recorded("replay", record, "--source", moved / "clinic.salproj", "--input", fixture, "--debug",
                              stdin=b"continue\n", state=state)
        self.assertEqual((debug.returncode, debug.stdout), (1, b"10\n"), debug.stderr)
        # 같은 이름의 다른 모듈 파일이 바뀌면 소스 묶음 대조가 프로그램 효과 전에 거부한다.
        (moved / "app/west/common.sal").write_text(common("west") + "\n", encoding="utf-8")
        changed = self.recorded("replay", record, "--source", moved / "clinic.salproj", "--input", fixture, state=state)
        self.assertEqual((changed.returncode, changed.stdout, changed.stderr),
                         (2, b"", b"salus: replay source has changed\n"))

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_built_task_executable_records_the_logical_schedule_for_every_cpu_pool_size(self):
        state = self.key_state()
        _, unseal = self.aead()
        self.write('''module ward;
struct Guard { ~Guard() { trace::audit("cancelled"); } }
fn tile(n: i32) -> i32 { var t: i32 = 0; var i: i32 = 0; while i < n { t += i; i += 1; } t }
async fn write(cell: AtomicI32) { cell.store(7); }
async fn read(cell: AtomicI32, out: Channel<i32>) { out.send(cell.load()).await; }
async fn late() { let g = Guard {}; time::sleep_until(9).await; io::println("late"); }
async fn main() -> i32 {
    let n = text::byte_len(io::read_line());
    let cell = AtomicI32::new(0);
    let out = channel::bounded(1);
    let done = task::timeout_at(4, async |s| { s.spawn(late()); }).await;
    io::println(done);
    task::scope(async |s| {
        s.spawn(write(cell));
        s.spawn(read(cell, out));
        s.spawn_parallel(tile(n * 100), task::Priority::Low);
        s.spawn_parallel(tile(n), task::Priority::High);
        let first = s.join_next().await;
        let second = s.join_next().await;
        io::println(f"jobs {first} {second}");
    }).await;
    io::println(out.recv().await);
    io::println(time::now());
    n - 10
}
''')
        binary = self.build_native(self.source, self.source.parent / "ward")
        fixture = self.source.parent / "line.txt"
        fixture.write_bytes(b"abcd\n")
        for schedule in ([], ["--schedule", "sender-first"], ["--schedule", "load-first"]):
            payloads = set()
            reference = self.recorded("run", *schedule, "--input", fixture, self.source)
            self.assertEqual(reference.returncode, 0, reference)
            for workers in ("0", "2", "auto"):
                with self.subTest(schedule=schedule, workers=workers):
                    record = self.source.parent / f"ward {len(payloads)} {'-'.join(schedule)} {workers}.salrec"
                    ran = self.run_native(binary, "--job-workers", workers, *schedule, "--record", record,
                                          "--input", fixture, state=state)
                    self.assertEqual((ran.returncode, ran.stdout, ran.stderr),
                                     (0, reference.stdout, reference.stderr))
                    info = json.loads(self.recorded("replay", record, "--info", state=state).stdout)
                    self.assertEqual((info["engine"], info["input"]), ("native", "external"))
                    self.assertGreater(info["events"], 0)
                    for engine in (["--engine", "ast"], ["--engine", "mir"], []):
                        again = self.recorded("replay", record, "--input", fixture, *engine, state=state)
                        self.assertEqual((again.returncode, again.stdout, again.stderr),
                                         (0, reference.stdout, reference.stderr), engine)
                    payloads.add(unseal(record)[1])
            # 실제 워커 수와 상관없이 같은 논리 배정·시계·결과를 기록한다(봉투의 nonce만 다르다).
            self.assertEqual(len(payloads), 1, schedule)
            interpreted = self.source.parent / f"interpreted {'-'.join(schedule)}.salrec"
            self.assertEqual(self.recorded("run", "--engine", "mir", *schedule, "--record", interpreted, "--input",
                                           fixture, self.source, state=state).returncode, 0)
            # 같은 입력의 MIR 인터프리터 기록과는 엔진 표지만 다르다(MIR 4, native 64). 표지 바이트는 경로와 지문 뒤다.
            mir, native = bytearray(unseal(interpreted)[1]), bytearray(payloads.pop())
            flag = 4 + len(os.fsencode(str(self.source))) + 4 + 132
            self.assertEqual(mir[flag] ^ native[flag], 4 | 64)
            mir[flag] = native[flag]
            self.assertEqual(mir, native)

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_native_recording_options_and_destinations_fail_before_program_effects(self):
        state = self.key_state()
        self.write('module effects;\nfn main() { io::println("effect"); trace::audit("audit"); }\n')
        scalar = self.build_native(self.source, self.source.parent / "scalar")
        tasks = self.source.parent / "tasks.sal"
        tasks.write_text('module tasks;\nasync fn main() { io::println("effect"); time::sleep_until(1).await; }\n',
                         encoding="utf-8")
        task = self.build_native(tasks, self.source.parent / "task")
        pinned = self.build_native(tasks, self.source.parent / "pinned", "--schedule-path", "v1")
        existing = self.source.parent / "existing.salrec"
        existing.write_bytes(b"keep")
        link = self.source.parent / "link.salrec"
        link.symlink_to(self.source.parent / "missing target")
        record = self.source.parent / "new.salrec"
        scalar_usage = (f"usage: {scalar} [--record SESSION.salrec [--embed-input] [--input FILE] "
                        "[--schedule ORDER]]\n").encode()
        for binary in (scalar, task):
            for args, stderr in [
                    (["--record", existing], b"salus: recording already exists; choose a new filename\n"),
                    (["--record", link], b"salus: recording already exists; choose a new filename\n"),
                    (["--record", self.source.parent / "no dir" / "x.salrec"],
                     b"salus: cannot write in the recording directory\n"),
                    (["--record", record, "--input", self.source.parent / "missing.txt"],
                     b"salus: cannot read program input file\n"),
                    (["--record", record, "--input", self.source.parent], b"salus: cannot read program input file\n"),
                    (["--embed-input"], b"salus: --embed-input requires --record\n"),
                    (["--embed-input", "--input", self.source], b"salus: --embed-input requires --record\n"),
                    (["--record"], None), (["--record", record, "--record", record], None),
                    (["--record", record, "--embed-input", "--embed-input"], None),
                    (["--record", record, "--schedule", "unknown"], None), (["--record", record, "extra"], None)]:
                with self.subTest(binary=binary.name, args=args):
                    ran = self.run_native(binary, *args, state=state)
                    self.assertEqual((ran.returncode, ran.stdout), (2, b""), ran.stderr)
                    if stderr is not None:
                        self.assertEqual(ran.stderr, stderr)
                    elif binary == scalar:
                        self.assertEqual(ran.stderr, scalar_usage)
                    else:
                        self.assertTrue(ran.stderr.startswith(f"usage: {task} ".encode()), ran.stderr)
                        self.assertIn(b"[--record SESSION.salrec [--embed-input]]", ran.stderr)
                    self.assertFalse(record.exists())
                    self.assertEqual(existing.read_bytes(), b"keep")
                    self.assertTrue(link.is_symlink() and not link.exists())
        # 스칼라 실행 파일은 기록 옵션이 없으면 이전 판과 같이 인수를 읽지 않는다.
        ignored = self.run_native(scalar, "--input", "missing", "anything", state=state)
        self.assertEqual((ignored.returncode, ignored.stdout, ignored.stderr), (0, b"effect\n", b"audit:audit\n"))
        # 기록 옵션이 다른 옵션의 값으로만 오면 사용법 오류다. 주지 않은 --embed-input을 이유로 들지 않는다.
        for value in ("--record", "--embed-input"):
            ran = self.run_native(scalar, "--input", value, state=state)
            self.assertEqual((ran.returncode, ran.stdout, ran.stderr), (2, b"", scalar_usage), value)
        refused = b"salus: --record requires an ordinary run with an optional named schedule\n"
        for binary, args in ((task, ["--schedule-path", "v1"]), (pinned, []), (pinned, ["--schedule", "sender-first"])):
            ran = self.run_native(binary, *args, "--record", record, state=state)
            self.assertEqual((ran.returncode, ran.stdout, ran.stderr), (2, b"", refused), args)
            self.assertFalse(record.exists())
        # 키 디렉터리가 안전하지 않으면 효과 전에 2로 끝난다. 원래 패닉은 1, 성공은 0이다.
        (state / "salus").chmod(0o755)
        for binary in (scalar, task):
            unsafe = self.run_native(binary, "--record", record, state=state)
            self.assertEqual((unsafe.returncode, unsafe.stdout, unsafe.stderr),
                             (2, b"", b"salus: a private recording key directory owned by this user is required\n"))
        (state / "salus").chmod(0o700)
        unwritable = self.source.parent / "locked"
        unwritable.mkdir()
        unwritable.chmod(0o500)
        self.addCleanup(unwritable.chmod, 0o700)
        locked = self.run_native(scalar, "--record", unwritable / "x.salrec", state=state)
        self.assertEqual((locked.returncode, locked.stdout, locked.stderr),
                         (2, b"", b"salus: cannot write in the recording directory\n"))
        # 기록하지 않는 실행과 빌드는 키나 파일을 만들지 않는다.
        fresh = self.source.parent / "fresh state"
        for binary in (scalar, task):
            self.assertEqual(self.run_native(binary, state=fresh).returncode, 0)
            self.assertEqual(self.run_native(binary, "--embed-input", state=fresh).returncode, 2)
        self.assertFalse(fresh.exists())
        for binary in (scalar, task):
            ok = self.run_native(binary, "--record", record, state=fresh)
            self.assertEqual((ok.returncode, ok.stdout), (0, b"effect\n"), ok.stderr)
            self.assertTrue((fresh / "salus/record.key").is_file())
            record.unlink()

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_native_producer_flag_rejects_impossible_combinations_and_previous_readers(self):
        state = self.key_state()
        seal, unseal = self.aead()
        self.write("module flag;\nfn main() -> i32 { 3 }\n")
        text = self.source.read_bytes()
        record = self.source.with_suffix(".salrec")
        ok = self.run_native(self.build_native(self.source, self.source.parent / "flag"), "--record", record,
                             state=state)
        self.assertEqual(ok.returncode, 0, ok.stderr)
        self.assertEqual(unseal(record)[1], record_payload(str(self.source), [text], flags=64,
                                                           outcome=struct.pack("<Bi", 1, 3)))
        crafted = self.source.parent / "crafted.salrec"
        for flags, valid in ((64, True), (64 | 1, True), (64 | 2, True), (64 | 4, False), (64 | 16, False),
                             (64 | 32, False), (128, False), (64 | 128, False), (64 | 3, False)):
            with self.subTest(flags=flags):
                crafted.unlink(missing_ok=True)
                seal(crafted, b"SALREC01", record_payload(str(self.source), [text], flags=flags,
                                                          outcome=struct.pack("<Bi", 1, 3)))
                info = self.recorded("replay", crafted, "--info", state=state)
                if valid:
                    self.assertEqual(json.loads(info.stdout)["engine"], "native")
                    self.assertEqual(self.recorded("replay", crafted, state=state).returncode, 0)
                else:
                    self.assertEqual((info.returncode, info.stdout, info.stderr),
                                     (2, b"", b"salus: invalid or unsupported recording\n"))
        root = self.source.parent / "linked"
        app = self.linked_tree(root)
        texts, sources = linked_sources(root)
        for flags in (64 | 4 | 32, 64 | 32, 64 | 16):
            crafted.unlink()
            seal(crafted, b"SALREC02", record_payload(str(app), texts, sources=sources, flags=flags,
                                                      outcome=b"\x00"))
            refused = self.recorded("replay", crafted, "--info", state=state)
            self.assertEqual((refused.returncode, refused.stderr), (2, b"salus: invalid or unsupported recording\n"))
        # 이 단위 직전 판의 CLI(SALUS_BASELINE_NATIVE_RECORD_COMPILER)는 네이티브 기록을 다른 종류로 오인하지 않고
        # 거부하며, 이 판의 인터프리터 기록은 이전과 같이 읽는다.
        previous = os.environ.get("SALUS_BASELINE_NATIVE_RECORD_COMPILER")
        if previous:
            env = dict(os.environ, XDG_STATE_HOME=str(state))
            old = subprocess.run([previous, "replay", record, "--info"], capture_output=True, env=env, timeout=10)
            self.assertEqual((old.returncode, old.stdout, old.stderr), (2, b"", b"salus: invalid or unsupported recording\n"))
            interpreted = self.source.parent / "interpreted.salrec"
            self.assertEqual(self.recorded("run", "--record", interpreted, self.source, state=state).returncode, 0)
            same = subprocess.run([previous, "replay", interpreted, "--info"], capture_output=True, env=env, timeout=10)
            self.assertEqual((same.returncode, same.stdout), (0, self.recorded("replay", interpreted, "--info",
                                                                                state=state).stdout))

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_emit_llvm_links_with_the_archive_like_build_and_no_salus_runtime_is_an_explicit_boundary(self):
        state = self.key_state()
        _, unseal = self.aead()
        clang = os.environ.get("SALUS_CLANGXX") or "clang++"
        archive = BINARY.with_name("libsalus_rt.a")
        for name, text, outcome in (("empty", "module empty;\nfn main() {}\n", b"\x00"),
                                    ("negative", "module negative;\nfn main() -> i32 { -12 }\n",
                                     struct.pack("<Bi", 1, -12))):
            with self.subTest(name=name):
                source = self.source.parent / (name + ".sal")
                source.write_text(text, encoding="utf-8")
                ir = invoke("emit-llvm", source)
                self.assertEqual((ir.returncode, ir.stderr), (0, ""))
                self.assertIn("define i32 @main(i32 %argc, ptr %argv)", ir.stdout)
                self.assertIn("call i32 @salus_native_main(", ir.stdout)
                ll = self.source.parent / (name + ".ll")
                ll.write_text(ir.stdout, encoding="utf-8")
                direct = self.source.parent / (name + " direct")
                linked = subprocess.run([clang, "-Wno-override-module", ll, archive, "-o", direct], capture_output=True,
                                        text=True, timeout=120)
                self.assertEqual(linked.returncode, 0, linked.stderr)
                built = self.build_native(source, self.source.parent / (name + " built"))
                source.unlink()
                payloads = []
                for binary in (direct, built):
                    plain = self.run_native(binary, "anything", state=state)
                    self.assertEqual((plain.returncode, plain.stdout, plain.stderr), (0, b"", b""))
                    record = self.source.parent / f"{binary.name}.salrec"
                    ran = self.run_native(binary, "--record", record, stdin=b"unused\n", state=state)
                    self.assertEqual((ran.returncode, ran.stdout, ran.stderr), (0, b"", b""))
                    payloads.append(unseal(record)[1])
                self.assertEqual(payloads, [record_payload(str(source), [text.encode()], flags=64, outcome=outcome)] * 2)
                # 명시적 --no-salus-runtime은 런타임 아카이브 없이 링크되고 기록 옵션을 2로 거부한다.
                source.write_text(text, encoding="utf-8")
                free = invoke("emit-llvm", "--no-salus-runtime", source)
                self.assertEqual((free.returncode, free.stderr), (0, ""))
                self.assertNotIn("@salus_", free.stdout)
                ll.write_text(free.stdout, encoding="utf-8")
                alone = self.source.parent / (name + " alone")
                linked = subprocess.run([clang, "-Wno-override-module", ll, "-o", alone], capture_output=True, text=True,
                                        timeout=120)
                self.assertEqual(linked.returncode, 0, linked.stderr)
                self.assertEqual(self.run_native(alone, "anything", "--input", "x", state=state).returncode, 0)
                for args in (["--record", "x.salrec"], ["--embed-input"], ["first", "--record"]):
                    refused = self.run_native(alone, *args, state=state)
                    self.assertEqual((refused.returncode, refused.stdout), (2, b""), args)
                    self.assertEqual(refused.stderr, b"salus: this executable was emitted with --no-salus-runtime and "
                                     b"cannot record; build it with salus build, or link emit-llvm output without that "
                                     b"option to libsalus_rt.a\n")
                self.assertFalse((self.source.parent / "x.salrec").exists())
        # 런타임이 필요한 프로그램(출력, 패닉, 태스크, 추적)은 일부 IR도 내지 않고 거부한다.
        for text, flags in (('module out;\nfn main() { io::println(1); }\n', []),
                            ('module fail;\nfn main() { assert(false); }\n', []),
                            ('module wait;\nasync fn main() { time::sleep_until(1).await; }\n', []),
                            ('module traced;\nfn main() -> i32 { 1 }\n', ["--trace-result"]),
                            ('module hits;\nfn main() -> i32 { 1 }\n', ["--trace-mir"])):
            with self.subTest(text=text):
                self.write(text)
                refused = invoke("emit-llvm", "--no-salus-runtime", *flags, self.source)
                self.assertEqual((refused.returncode, refused.stdout, refused.stderr),
                                 (2, "", "salus: --no-salus-runtime: this program calls the Salus runtime; link the "
                                         "ordinary emit-llvm output with libsalus_rt.a or use salus build\n"))
        for args in (["build", "--no-salus-runtime", "-o", self.source.parent / "x"], ["run", "--no-salus-runtime"],
                     ["emit-llvm", "--no-salus-runtime", "--no-salus-runtime"]):
            self.assertEqual(invoke(*args, self.source).returncode, 2, args)

    # docs/usage.md "빌드한 실행 파일의 실행 기록"의 상황별 예제 파일이 문서에 적은 출력·종료 코드와 기록 결과(반환값,
    # 패닉의 파일 번호·행·열, 소비한 입력)를 그대로 내는지 본다. 기록 형식과 옵션 규칙은 위 시험들이 인라인 소스로 확인하므로,
    # 여기서는 예제 파일을 고치다 문서의 행·열이나 반환값이 어긋나는 회귀를 잡는다.
    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_native_recording_examples_produce_the_documented_outcomes(self):
        state = self.key_state()
        _, unseal = self.aead()
        work = self.source.parent
        # 반환값(양수·0·음수)과 계약 위반: --trace-result로 빌드해 성공한 main의 i32를 표준 오류로 본다. 문서처럼 저장소
        # 루트에서 상대 경로로 빌드하므로 실행 파일의 진단은 그 상대 경로이고, 재생기는 기록한 시작 소스의 절대 경로를 다시
        # 읽어 진단한다.
        balance_source = ROOT / "examples/reply_balance.sal"
        balance = work / "balance"
        built = subprocess.run([str(BINARY), "build", "--trace-result", "-o", str(balance), "examples/reply_balance.sal"],
                               cwd=ROOT, capture_output=True, timeout=120)
        self.assertEqual((built.returncode, built.stdout, built.stderr), (0, b"", b""), built)
        failure = ":29:5: [E_RUNTIME] precondition failed in `balance`\n"
        relative, absolute = f"examples/reply_balance.sal{failure}".encode(), f"{balance_source}{failure}".encode()
        for name, given, consumed, stdout, result, status, outcome in [
                ("positive", b"ACK\n", b"ACK\n", b"replies 1, total 1\n", b"result i32:100\n", 0,
                 struct.pack("<Bi", 1, 100)),
                ("negative", b"ACK\r\nNAK\nNAK\nEND\nACK\n", b"ACK\r\nNAK\nNAK\nEND\n", b"replies 3, total -1\n",
                 b"result i32:-33\n", 0, struct.pack("<Bi", 1, -33)),  # END 뒤의 ACK는 읽지 않는다.
                ("zero", b"ACK\nNAK\nEND\n", b"ACK\nNAK\nEND\n", b"replies 2, total 0\n", b"result i32:0\n", 0,
                 struct.pack("<Bi", 1, 0)),
                ("none", b"END\n", b"END\n", b"replies 0, total 0\n", relative, 1, struct.pack("<BII", 2, 29, 5))]:
            with self.subTest(example="reply_balance", input=name):
                fixture = work / f"{name}.txt"
                fixture.write_bytes(given)
                record = work / f"{name}.salrec"
                ran = self.run_native(balance, "--record", record, "--input", fixture, "--embed-input", state=state)
                self.assertEqual((ran.returncode, ran.stdout, ran.stderr), (status, stdout, result))
                self.assertEqual(unseal(record)[1], record_payload(str(balance_source), [balance_source.read_bytes()],
                                                                   consumed, flags=64, embed=True, outcome=outcome))
                info = self.recorded("replay", record, "--info", state=state)
                self.assertEqual(json.loads(info.stdout), {"version": 1, "engine": "native", "input": "embedded",
                                                           "events": 0})
                replayed = absolute if status else result
                traced = self.recorded("replay", record, "--trace-result", state=state)
                self.assertEqual((traced.returncode, traced.stdout, traced.stderr), (status, stdout, replayed))
                ast = self.recorded("replay", record, "--engine", "ast", state=state)
                self.assertEqual((ast.returncode, ast.stdout, ast.stderr), (status, stdout, absolute if status else b""))
        # 정리 중 이중 패닉: 첫 패닉(단언)은 남지 않고 소멸자의 두 번째 위치만 한 번 기록한다. day는 해제하지 않는다.
        shift_source = ROOT / "examples/cleanup_panic.sal"
        shift = self.build_native(shift_source, work / "shift")
        staffed = self.run_native(shift, stdin=b"bed 1\nbed 2\n")
        self.assertEqual((staffed.returncode, staffed.stdout, staffed.stderr),
                         (0, b"night patients 2\n", b"audit:close night\naudit:night checks per patient 6\n"
                                                    b"audit:close day\naudit:day checks per patient 4\n"))
        double = (b"audit:close night\n" + f"{shift_source}:25:30: [E_RUNTIME] double panic while unwinding: "
                  "i32 division by zero\n".encode())
        record = work / "shift.salrec"
        ran = self.run_native(shift, "--record", record, state=state)
        self.assertEqual((ran.returncode, ran.stdout, ran.stderr), (1, b"night patients 0\n", double))
        self.assertEqual(unseal(record)[1], record_payload(str(shift_source), [shift_source.read_bytes()], flags=64,
                                                           outcome=struct.pack("<BII", 2, 25, 30)))
        for engine in ([], ["--engine", "ast"]):
            again = self.recorded("replay", record, *engine, state=state)
            self.assertEqual((again.returncode, again.stdout, again.stderr), (1, b"night patients 0\n", double), engine)
        # 가져온 모듈의 패닉: 로더 순서로 2번인 pump/bag.sal의 8행 23열을 v2 기록에 담고, 디버거 재생이 그 파일에서 멈춘다.
        tree = ROOT / "examples/bag_timer"
        bag = self.build_native(tree / "bag_timer.salproj", work / "bag")
        states = work / "states.txt"
        states.write_bytes(b"RUN\r\nPAUSE\nFAST\n")
        division = f"{tree / 'pump/bag.sal'}:8:23: [E_RUNTIME] i32 division by zero\n".encode()
        record = work / "bag.salrec"
        ran = self.run_native(bag, "--record", record, "--input", states, state=state)
        self.assertEqual((ran.returncode, ran.stdout, ran.stderr), (1, b"RUN 240 min\n", division))
        texts, sources = linked_sources(tree, [("", "main.sal"), ("pump.settings", "pump/settings.sal"),
                                               ("pump.bag", "pump/bag.sal")])
        self.assertEqual(unseal(record)[1], record_payload(str(tree / "main.sal"), texts, b"RUN\r\nPAUSE\n", flags=64,
                                                           sources=sources, outcome=struct.pack("<BIII", 2, 2, 8, 23)))
        negotiated = self.recorded("replay", record, "--info", "--debug-sources", "1", state=state)
        self.assertEqual(json.loads(negotiated.stdout), {"version": 2, "engine": "native", "input": "external",
                                                         "events": 0, "sources": 3, "debugger": True})
        self.assertEqual(self.recorded("replay", record, "--info", "--debug-sources", "1", "--summary", state=state).stdout, negotiated.stdout)
        ast = self.recorded("replay", record, "--input", states, "--engine", "ast", state=state)
        self.assertEqual((ast.returncode, ast.stdout, ast.stderr), (1, b"RUN 240 min\n", division))
        debug = self.recorded("replay", record, "--input", states, "--debug",
                              stdin=b"sources\npanic on\nc\nbt\nlocals\nc\n", state=state)
        self.assertEqual((debug.returncode, debug.stdout), (1, b"RUN 240 min\n"), debug.stderr)
        for line in (f"2 {tree / 'pump/bag.sal'} (module pump.bag)",
                     f"[panic] [E_RUNTIME] division pump.bag::minutes_left at {tree / 'pump/bag.sal'}:8:23",
                     f"#1 main at {tree / 'main.sal'}:25:23", "  remaining_ml: i32 = 400",
                     "  rate_ml_per_hour: i32 = 0"):
            self.assertIn(line.encode(), debug.stderr)
        self.assertTrue(debug.stderr.endswith(division), debug.stderr)

    # ----- 여러 판 기록의 결정적 재생(replay --sources-from)과 판별 원문 저장소(debug --keep-sources) --------------------
    # usage.md 예제의 twins 트리(0 app, 1 ward.left, 2 ward.right)와 같은 바이트다.
    USAGE_TWIN = "module ward.{0};\n\nexport fn twice(n: i32) -> i32 {{\n    let k: i32 = n + n;\n    k\n}}\n"
    USAGE_APP = ("module app;\nimport ward.left;\nimport ward.right;\nfn main() {\n    io::println(left::twice(1));\n"
                 "    io::println(right::twice(1));\n    io::println(left::twice(2));\n    io::println(right::twice(2));\n}\n")
    LOOP_STEP = "module ward.step;\nexport fn scale(n: i32) -> i32 {\n    let k: i32 = n * 2;\n    k\n}\n"
    LOOP_APP = "module app;\nimport ward.step;\nfn main() {\n    for i in 0..4 {\n        io::println(step::scale(i));\n    }\n}\n"

    @staticmethod
    def revision_replay_baseline():
        """여러 판 기록 재생 직전 판 CLI다(SALUS_BASELINE_REVISION_REPLAY_COMPILER, 없으면 None). 기존 변수의 뜻은 그대로다."""
        return os.environ.get("SALUS_BASELINE_REVISION_REPLAY_COMPILER") or None

    def usage_twins(self, name="usage"):
        root = self.source.parent / name
        (root / "src/ward").mkdir(parents=True)
        for side in ("left", "right"):
            (root / f"src/ward/{side}.sal").write_text(self.USAGE_TWIN.format(side))
        (root / "src/app.sal").write_text(self.USAGE_APP)
        (root / "twins.salproj").write_text('entry "src/app.sal";\n')
        return root

    @staticmethod
    def store_of(directory):
        """저장소의 {이름: 바이트}다."""
        return {path.name: path.read_bytes() for path in sorted(Path(directory).iterdir())}

    @staticmethod
    def expected_store(*texts):
        return {sha_hex(text).decode(): text for text in texts}

    def usage_session(self, root, record, state, kept=None, binary=None):
        """usage.md 예제 세션이다. left.sal:5에서 멈춰 left를 고쳐 판 2, 다음 정지에서 right를 고쳐 판 3을 게시한다."""
        left, right = root / "src/ward/left.sal", root / "src/ward/right.sal"
        extra = ["--keep-sources", kept] if kept else []
        with self.live_debugger("--record", record, *extra, program=root / "twins.salproj", state=state,
                                binary=binary) as (child, prompt):
            prompt("b 1:5")
            self.assertIn("[breakpoint] ward.left::twice", prompt("c"))
            left.write_bytes(left.read_bytes().replace(b"n + n", b"n * 10"))
            self.assertIn("(revision 2)", prompt("reload"))
            self.assertIn("[breakpoint] ward.left::twice", prompt("c"))
            right.write_bytes(right.read_bytes().replace(b"n + n", b"n * 100"))
            self.assertIn("(revision 3)", prompt("reload"))
            prompt("d 1:5")
            out, err = child.communicate(b"c\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"2\n2\n20\n200\n"), err)

    def replays(self, record, kept, *args, state, stdin=b""):
        return self.recorded("replay", record, "--sources-from", kept, *args, stdin=stdin, state=state)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_revised_recording_of_the_usage_example_replays_from_kept_sources(self):
        state = self.key_state()
        _, unseal = self.aead()
        root = self.usage_twins()
        paths = [root / "src" / name for name in ("app.sal", "ward/left.sal", "ward/right.sal")]
        first = [path.read_bytes() for path in paths]
        order = self.site_order(root / "twins.salproj")
        record, kept = self.source.with_name("revised.salrec"), self.source.parent / "kept"
        self.usage_session(root, record, state, kept)
        last = [path.read_bytes() for path in paths]
        second = [first[0], last[1], first[2]]
        # 저장소는 정확히 판 1의 모든 파일과 판마다 바뀐 파일이다. 이름은 내용의 SHA-256(확장자 없음), 권한은 0600이다.
        self.assertEqual(self.store_of(kept), self.expected_store(*first, last[1], last[2]))
        self.assertEqual({path.stat().st_mode & 0o777 for path in kept.iterdir()}, {0o600})
        self.assertEqual(kept.stat().st_mode & 0o777, 0o700)
        # 교체 지점의 순번은 left.sal:5:5의 첫째·둘째 통과이며, 단계 실행으로 센 정지 순서와 같다.
        sequences = [self.sequence_of(order, paths[1], 5, 5, 1), self.sequence_of(order, paths[1], 5, 5, 2)]
        self.assertEqual(unseal(record)[1], record_payload(
            paths[0], first, sources=self.twin_sources(first), flags=4 | 16 | self.SEQUENCED, outcome=self.NO_OUTCOME,
            tail=revision_tail([(1, 1, 1, 5, 5, second), (1, 2, 1, 5, 5, last)], sequences)))
        head = b'{"version":2,"engine":"mir","input":"empty","events":0,"sources":3,"debugger":false,"replayable":false,' \
               b'"interrupted":false,'
        detailed = head + (b'"reloads":[{"task":"1","revision":1,"source":1,"line":5,"column":5,"changed":[1],'
                           b'"sequence":"%d"},{"task":"1","revision":2,"source":1,"line":5,"column":5,"changed":[2],'
                           b'"sequence":"%d"}],"sourcesFrom":true}\n' % tuple(sequences))
        for query in (["--info"], ["--info", "--debug-sources", "1"]):
            info = self.recorded("replay", record, *query, state=state)
            self.assertEqual((info.returncode, info.stdout, info.stderr), (0, detailed, b""), query)
        brief = self.recorded("replay", record, "--info", "--debug-sources", "1", "--summary", state=state)
        self.assertEqual((brief.returncode, brief.stdout, brief.stderr),
                         (0, head + b'"reloadCount":2,"sourcesFrom":true}\n', b""))
        # 재생할 때 디스크는 마지막 판이다. 판 1과 판 2의 파일은 저장소에서 온다.
        for args in ([], ["--engine", "mir"], ["--source", root / "twins.salproj"]):
            replayed = self.replays(record, kept, *args, state=state)
            self.assertEqual((replayed.returncode, replayed.stdout, replayed.stderr), (0, b"2\n2\n20\n200\n", b""), args)
        traced = self.replays(record, kept, "--trace-result", state=state)
        self.assertEqual((traced.returncode, traced.stdout, traced.stderr), (0, b"2\n2\n20\n200\n", b"result unit\n"))
        # 소스 트리가 없어도 저장소에 모든 판이 있으면 같다.
        hidden = root.with_name("usage hidden")
        root.rename(hidden)
        try:
            replayed = self.replays(record, kept, state=state)
            self.assertEqual((replayed.returncode, replayed.stdout, replayed.stderr), (0, b"2\n2\n20\n200\n", b""))
        finally:
            hidden.rename(root)
        self.assertEqual([path.read_bytes() for path in paths], last)
        # 직전 판 CLI는 순번 표지(128)를 모르므로 이 기록을 열지 않는다. --sources-from은 옵션 문법으로 거부한다.
        if baseline := self.revision_replay_baseline():
            for query in (["--info"], ["--info", "--debug-sources", "1"], ["--info", "--debug-sources", "1", "--summary"],
                          [], ["--debug"]):
                old = self.old(baseline, "replay", record, *query, stdin=b"c\n", state=state)
                self.assertEqual((old.returncode, old.stdout, old.stderr), (2, b"", self.UNSUPPORTED), query)
            old = self.old(baseline, "replay", record, "--sources-from", kept, state=state)
            self.assertEqual((old.returncode, old.stdout), (2, b""))
            self.assertTrue(old.stderr.startswith(b"salus: invalid or repeated replay option\n"), old.stderr)

    def loop_session(self, app, record, state, commands, kept=None):
        """반복문 프로그램에서 commands의 마지막 명령으로 ward.step::scale에 멈춘 뒤 n * 2를 n * 10으로 고쳐 리로드한다."""
        step = app.parent / "ward/step.sal"
        step.write_text(self.LOOP_STEP)
        extra = ["--keep-sources", kept] if kept else []
        with self.live_debugger("--record", record, *extra, program=app, state=state) as (child, prompt):
            for command in commands[:-1]:
                prompt(command)
            self.assertIn(f"[breakpoint] ward.step::scale at {step}:4:5", prompt(commands[-1]))
            step.write_text(self.LOOP_STEP.replace("n * 2", "n * 10"))
            self.assertIn("(revision 2)", prompt("reload"))
            out, err = child.communicate(b"d 1:4\nd 0:5\nc\n", timeout=10)
        self.assertTrue(err.endswith(b"[program finished]\n"), err)
        return out

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_revised_replay_applies_a_reload_at_the_recorded_pass_of_a_loop_whatever_the_breakpoints(self):
        state = self.key_state()
        seal, unseal = self.aead()
        root = self.source.parent / "loop"
        (root / "ward").mkdir(parents=True)
        app = root / "app.sal"
        app.write_text(self.LOOP_APP)
        step = root / "ward/step.sal"
        step.write_text(self.LOOP_STEP)
        order = self.site_order(app)
        kept = self.source.parent / "kept"
        records = {name: self.source.with_name(f"loop-{name}.salrec") for name in ("second", "configured", "third")}
        # 둘째 통과(i = 1)에서 리로드한 두 세션은 중단점·조건·적중 횟수·panic on 설정이 달라도 같은 순번을 남긴다.
        outputs = {
            "second": self.loop_session(app, records["second"], state, ["b 1:4", "c", "c"], kept),
            "configured": self.loop_session(app, records["configured"], state,
                                            ["panic on", "b 0:5 hit 99", "b 1:4 if n == 1", "c"], kept),
            "third": self.loop_session(app, records["third"], state, ["b 1:4 hit 3", "c"], kept)}
        self.assertEqual(outputs, {"second": b"0\n2\n20\n30\n", "configured": b"0\n2\n20\n30\n", "third": b"0\n2\n4\n30\n"})
        plain = {name: unseal(record)[1] for name, record in records.items()}
        self.assertEqual(plain["configured"], plain["second"])
        texts = [app.read_bytes(), self.LOOP_STEP.encode()]
        edited = [texts[0], self.LOOP_STEP.replace("n * 2", "n * 10").encode()]
        sources = [(b"", sha_hex(texts[0])), (b"ward.step", sha_hex(texts[1]))]
        passes = {"second": 2, "third": 3}
        sequence = {name: self.sequence_of(order, step, 4, 5, visit) for name, visit in passes.items()}
        self.assertNotEqual(sequence["second"], sequence["third"])
        payload = lambda at: record_payload(app, texts, sources=sources, flags=4 | 16 | self.SEQUENCED,  # noqa: E731
                                            outcome=self.NO_OUTCOME, tail=revision_tail([(1, 1, 1, 4, 5, edited)], [at]))
        for name in passes:
            self.assertEqual(plain[name], payload(sequence[name]), name)
        self.assertEqual(self.store_of(kept), self.expected_store(*texts, edited[1]))
        # 재생은 기록한 통과에서 판 2를 적용한다. 디스크는 마지막 판(n * 10)이다.
        for name, record in records.items():
            replayed = self.replays(record, kept, state=state)
            self.assertEqual((replayed.returncode, replayed.stdout, replayed.stderr), (0, outputs[name], b""), name)
        # 순번만 바꾼 기록은 그 통과에서 적용한다. 위치(태스크·리비전·파일·행·열)가 같으므로 순번이 통과를 구별한다.
        forged = self.source.with_name("forged.salrec")
        seal(forged, b"SALREC02", payload(sequence["third"]))
        replayed = self.replays(forged, kept, state=state)
        self.assertEqual((replayed.returncode, replayed.stdout, replayed.stderr), (0, outputs["third"], b""))
        # 그 순번의 정지가 다른 자리이거나 실행이 그 순번에 이르지 못하면 불일치다(종료 코드 2).
        # 갈라진 정지까지의 출력은 정확히 그 앞의 출력이다(두 번째 통과 다음 정지면 둘, 순번에 이르지 못하면 넷 모두).
        for at, message, printed in ((sequence["second"] + 1, b"salus: replay reached the stop of recorded revision 2 at a "
                                                               b"different place than the recording\n", b"0\n2\n"),
                                     (10**9, b"salus: replay ended before reaching the stop of every recorded revision\n",
                                      b"0\n2\n4\n6\n")):
            with self.subTest(sequence=at):
                seal(forged, b"SALREC02", payload(at))
                replayed = self.replays(forged, kept, state=state)
                self.assertEqual((replayed.returncode, replayed.stderr), (2, message))
                self.assertEqual(replayed.stdout, printed)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_revised_replay_applies_reloads_before_the_start_and_twice_at_one_stop(self):
        state = self.key_state()
        _, unseal = self.aead()
        root = self.usage_twins()
        app, left, right = (root / "src" / name for name in ("app.sal", "ward/left.sal", "ward/right.sal"))
        first = [path.read_bytes() for path in (app, left, right)]
        edited_left, edited_right = first[1].replace(b"n + n", b"n * 10"), first[2].replace(b"n + n", b"n * 100")
        order = self.site_order(app)
        # 첫 go 전의 리로드는 순번 0이고, 재생은 디버거 배너 전에 그 판을 적용해 프로그램이 처음부터 판 2로 실행한다.
        early, early_kept = self.source.with_name("early.salrec"), self.source.parent / "early kept"
        with self.live_debugger("--record", early, "--keep-sources", early_kept, program=app, state=state) as (child, prompt):
            left.write_bytes(edited_left)
            self.assertIn("(revision 2)", prompt("reload"))
            out, err = child.communicate(b"c\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"10\n2\n20\n4\n"), err)
        info = json.loads(self.recorded("replay", early, "--info", state=state).stdout)
        self.assertEqual((info["reloads"], info["sourcesFrom"]), ([{"task": "0", "revision": 1, "source": 0, "line": 0,
                                                                    "column": 0, "changed": [1], "sequence": "0"}], True))
        replayed = self.replays(early, early_kept, state=state)
        self.assertEqual((replayed.returncode, replayed.stdout, replayed.stderr), (0, b"10\n2\n20\n4\n", b""))
        debugged = self.replays(early, early_kept, "--debug", stdin=b"c\n", state=state)
        self.assertEqual((debugged.returncode, debugged.stdout), (0, b"10\n2\n20\n4\n"), debugged.stderr)
        self.assertTrue(debugged.stderr.startswith(b"[recorded reload] revision 2 applied before the program started\n"
                                                   b"Salus debugger: "), debugged.stderr)
        self.assertTrue(debugged.stderr.endswith(b"[program finished]\n"), debugged.stderr)
        # 같은 정지에서 연속 적용한 두 리로드는 같은 순번이고, 재생은 그 정지에서 기록 순서대로 둘 다 적용한다.
        left.write_bytes(first[1])
        twice, twice_kept = self.source.with_name("twice.salrec"), self.source.parent / "twice kept"
        with self.live_debugger("--record", twice, "--keep-sources", twice_kept, program=app, state=state) as (child, prompt):
            prompt("b 1:5")
            self.assertIn("[breakpoint] ward.left::twice", prompt("c"))
            left.write_bytes(edited_left)
            self.assertIn("(revision 2)", prompt("reload"))
            right.write_bytes(edited_right)
            self.assertIn("(revision 3)", prompt("reload"))
            prompt("d 1:5")
            out, err = child.communicate(b"c\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"2\n100\n20\n200\n"), err)
        at = self.sequence_of(order, left, 5, 5)
        self.assertEqual(unseal(twice)[1], record_payload(
            app, first, sources=self.twin_sources(first), flags=4 | 16 | self.SEQUENCED, outcome=self.NO_OUTCOME,
            tail=revision_tail([(1, 1, 1, 5, 5, [first[0], edited_left, first[2]]),
                                (1, 1, 1, 5, 5, [first[0], edited_left, edited_right])], [at, at])))
        self.assertEqual(self.store_of(twice_kept), self.expected_store(*first, edited_left, edited_right))
        replayed = self.replays(twice, twice_kept, state=state)
        self.assertEqual((replayed.returncode, replayed.stdout, replayed.stderr), (0, b"2\n100\n20\n200\n", b""))
        debugged = self.replays(twice, twice_kept, "--debug", stdin=b"b 1:5\nc\nd 1:5\nc\n", state=state)
        self.assertEqual((debugged.returncode, debugged.stdout), (0, b"2\n100\n20\n200\n"), debugged.stderr)
        notices = re.findall(rb"\[recorded reload\] revision (\d) applied at (.+?) \(task 1\)\n", debugged.stderr)
        self.assertEqual(notices, [(b"2", f"{left}:5:5".encode()), (b"3", f"{left}:5:5".encode())])

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_revised_replay_applies_two_reloads_before_the_start_and_one_more_while_running(self):
        state = self.key_state()
        _, unseal = self.aead()
        root = self.usage_twins()
        app, left, right = (root / "src" / name for name in ("app.sal", "ward/left.sal", "ward/right.sal"))
        first = [path.read_bytes() for path in (app, left, right)]
        ten, twenty = first[1].replace(b"n + n", b"n * 10"), first[1].replace(b"n + n", b"n * 20")
        hundred = first[2].replace(b"n + n", b"n * 100")
        at = self.sequence_of(self.site_order(app), left, 5, 5)
        # 첫 go 전의 리로드 두 번은 둘 다 순번 0이고 프레임 리비전은 교체 직전 판(1, 2)이다. 그 뒤 실행 중 정지에서 한 번 더
        # 적용할 수 있다. 기록은 저장되고, 재생은 두 판을 배너 전에 기록 순서대로 적용한다.
        cases = {"early": (False, b"20\n2\n40\n4\n"), "mixed": (True, b"20\n100\n40\n200\n")}
        for name, (running, expected) in cases.items():
            with self.subTest(name):
                left.write_bytes(first[1])
                right.write_bytes(first[2])
                record, kept = self.source.with_name(f"{name}.salrec"), self.source.parent / f"{name} kept"
                with self.live_debugger("--record", record, "--keep-sources", kept, program=app,
                                        state=state) as (child, prompt):
                    left.write_bytes(ten)
                    self.assertIn("(revision 2)", prompt("reload"))
                    left.write_bytes(twenty)
                    self.assertIn("(revision 3)", prompt("reload"))
                    if running:
                        prompt("b 1:5")
                        self.assertIn(f"[breakpoint] ward.left::twice at {left}:5:5 (task 1,", prompt("c"))
                        right.write_bytes(hundred)
                        self.assertIn("(revision 4)", prompt("reload"))
                        prompt("d 1:5")
                    out, err = child.communicate(b"c\n", timeout=10)
                self.assertEqual((child.returncode, out), (0, expected), err)
                self.assertTrue(err.endswith(b"[program finished]\n"), err)
                markers = [(0, 1, 0, 0, 0, [first[0], ten, first[2]]), (0, 2, 0, 0, 0, [first[0], twenty, first[2]])]
                sequences = [0, 0]
                if running:
                    markers.append((1, 3, 1, 5, 5, [first[0], twenty, hundred]))
                    sequences.append(at)
                self.assertEqual(unseal(record)[1], record_payload(
                    app, first, sources=self.twin_sources(first), flags=4 | 16 | self.SEQUENCED, outcome=self.NO_OUTCOME,
                    tail=revision_tail(markers, sequences)))
                info = json.loads(self.recorded("replay", record, "--info", state=state).stdout)
                self.assertEqual([(m["task"], m["revision"], m["line"], m["changed"], m["sequence"]) for m in info["reloads"]],
                                 [("0", 1, 0, [1], "0"), ("0", 2, 0, [1], "0")] + ([("1", 3, 5, [2], str(at))] if running else []))
                self.assertTrue(info["sourcesFrom"])
                self.assertEqual(self.store_of(kept), self.expected_store(*first, ten, twenty, *([hundred] if running else [])))
                # 재생할 때 디스크는 마지막 판이다. 판 1과 판 2의 left.sal은 저장소에서 온다.
                replayed = self.replays(record, kept, state=state)
                self.assertEqual((replayed.returncode, replayed.stdout, replayed.stderr), (0, expected, b""))
                debugged = self.replays(record, kept, "--debug", stdin=b"c\n", state=state)
                self.assertEqual((debugged.returncode, debugged.stdout), (0, expected), debugged.stderr)
                self.assertTrue(debugged.stderr.startswith(
                    b"[recorded reload] revision 2 applied before the program started\n"
                    b"[recorded reload] revision 3 applied before the program started\nSalus debugger: "), debugged.stderr)
                applied = re.findall(rb"\[recorded reload\] revision (\d) applied at (.+?) \(task 1\)\n", debugged.stderr)
                self.assertEqual(applied, [(b"4", f"{left}:5:5".encode())] if running else [])
                self.assertTrue(debugged.stderr.endswith(b"[program finished]\n"), debugged.stderr)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_revised_replay_reproduces_a_reload_at_a_panic_stop_and_the_recorded_panic(self):
        state = self.key_state()
        app = self.linked_tree(self.source.parent / "linked")
        base, right = app.parent / "ward/base.sal", app.parent / "ward/right.sal"
        original = base.read_bytes()
        fixture = self.source.with_name("input.txt")
        fixture.write_bytes(b"synthetic\n")  # 길이 9: right::dose(0)이 right.sal:4:21에서 0으로 나눈다.
        expected = self.recorded("run", "--engine", "mir", "--input", fixture, app, state=state)
        self.assertEqual((expected.returncode, expected.stdout), (1, b"read 9\n40\n"))
        record, kept = self.source.with_name("panic.salrec"), self.source.parent / "kept"
        with self.live_debugger("--record", record, "--keep-sources", kept, "--input", fixture, program=app,
                                state=state) as (child, prompt):
            prompt("panic on")
            self.assertIn(f"[panic] [E_RUNTIME] division ward.right::dose at {right}:4:21", prompt("c"))
            base.write_bytes(original.replace(b"n * 2", b"n * 3"))
            self.assertIn("(revision 2)", prompt("reload"))
            out, err = child.communicate(b"c\n", timeout=10)
        self.assertEqual((child.returncode, out), (1, b"read 9\n40\n"), err)
        self.assertTrue(err.endswith(expected.stderr.splitlines(keepends=True)[-1]), err)
        info = json.loads(self.recorded("replay", record, "--info", state=state).stdout)
        self.assertEqual([(m["task"], m["source"], m["line"], m["column"], m["changed"]) for m in info["reloads"]],
                         [("1", 3, 4, 21, [2])])
        # 패닉 정지의 순번에서 판 2를 적용한 뒤 기록한 패닉으로 끝난다: 원래 진단과 종료 코드 1이다.
        for args in ([], ["--debug"]):
            replayed = self.replays(record, kept, "--input", fixture, *args, stdin=b"c\n", state=state)
            self.assertEqual((replayed.returncode, replayed.stdout), (1, b"read 9\n40\n"), (args, replayed.stderr))
            if not args:
                self.assertEqual(replayed.stderr, expected.stderr)
            else:
                self.assertIn(f"[recorded reload] revision 2 applied at {right}:4:21 (task 1)".encode(), replayed.stderr)
                self.assertTrue(replayed.stderr.endswith(expected.stderr.splitlines(keepends=True)[-1]))

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_revised_replay_follows_tasks_channels_cpu_jobs_and_input(self):
        state = self.key_state()
        root = self.source.parent
        tiles = root / "work/tiles.sal"
        tiles.parent.mkdir()
        tiles.write_text(
            "module work.tiles;\nexport fn tile_total(tile: [i32; 4]) -> i32 {\n    var total: i32 = 0;\n"
            "    for value in tile {\n        total += value;\n    }\n    total\n}\n"
            "export fn adjust(n: i32) -> i32 {\n    n + 1\n}\n"
            "export async fn deliver(replies: Channel<i32>) {\n    time::sleep_until(2).await;\n"
            "    replies.send(5).await;\n}\n")
        self.write("module app;\nimport work.tiles;\nexport async fn main() {\n    let replies = channel::bounded(1);\n"
                   "    task::scope(async |s| {\n        s.spawn(tiles::deliver(replies));\n"
                   "        s.spawn_parallel(tiles::tile_total([1, 2, 3, 4]), task::Priority::Low);\n"
                   "        s.spawn_parallel(tiles::tile_total([10, 20, 30, 40]), task::Priority::High);\n"
                   "        let offset = replies.recv().await;\n        let first = s.join_next().await;\n"
                   "        let second = s.join_next().await;\n"
                   '        io::println(f"tiles {first}, {second}, adjusted {tiles::adjust(first + second + offset)}");\n'
                   "    }).await;\n}\n")
        original = tiles.read_bytes()
        record, kept = self.source.with_name("jobs.salrec"), root / "kept"
        # CPU 잡(태스크 4)의 여섯째 반복에서 멈춰 adjust를 고친다. 순번은 모든 태스크의 정지를 합산해 센다.
        with self.live_debugger("--record", record, "--keep-sources", kept, state=state) as (child, prompt):
            prompt("b 1:5 hit 6")
            self.assertIn(f"[breakpoint] work.tiles::tile_total at {tiles}:5:9 (task 4,", prompt("c"))
            tiles.write_bytes(original.replace(b"n + 1\n", b"n + 1000\n"))
            self.assertIn("(revision 2)", prompt("reload"))
            out, err = child.communicate(b"d 1:5\nc\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"tiles 10, 100, adjusted 1115\n"), err)
        info = json.loads(self.recorded("replay", record, "--info", state=state).stdout)
        self.assertEqual((info["events"] > 0, info["reloads"][0]["task"], info["sourcesFrom"]), (True, "4", True))
        replayed = self.replays(record, kept, "--trace-tasks", state=state)
        self.assertEqual((replayed.returncode, replayed.stdout), (0, b"tiles 10, 100, adjusted 1115\n"), replayed.stderr)
        debugged = self.replays(record, kept, "--debug", stdin=b"c\n", state=state)
        self.assertEqual((debugged.returncode, debugged.stdout), (0, b"tiles 10, 100, adjusted 1115\n"), debugged.stderr)
        self.assertIn(f"[recorded reload] revision 2 applied at {tiles}:5:9 (task 4)\n".encode(), debugged.stderr)
        # 입력을 소비하는 프로그램: base::scale에서 멈춰 고친다. 외부 입력(--input)과 포함한 입력(--embed-input) 모두다.
        app = self.linked_tree(root / "linked")
        base = app.parent / "ward/base.sal"
        first = base.read_bytes()
        fixture = root / "consumed.txt"
        fixture.write_bytes(b"synthetic-long\nunused tail")
        for embed in (False, True):
            with self.subTest(embed=embed):
                base.write_bytes(first)
                record, kept = root / f"input-{embed}.salrec", root / f"input kept {embed}"
                extra = ["--embed-input"] if embed else []
                with self.live_debugger("--record", record, "--keep-sources", kept, *extra, "--input", fixture,
                                        program=app, state=state) as (child, prompt):
                    prompt("b 2:3")
                    self.assertIn(f"[breakpoint] ward.base::scale at {base}:3:5", prompt("c"))
                    base.write_bytes(first.replace(b"n * 2", b"n * 3"))
                    self.assertIn("(revision 2)", prompt("reload"))
                    out, err = child.communicate(b"d 2:3\nc\n", timeout=10)
                self.assertEqual((child.returncode, out), (0, b"read 14\n20\n60\n"), err)
                inputs = [] if embed else ["--input", fixture]
                replayed = self.replays(record, kept, *inputs, "--trace-result", state=state)
                self.assertEqual((replayed.returncode, replayed.stdout, replayed.stderr),
                                 (0, b"read 14\n20\n60\n", b"audit:read 14\nresult i32:14\n"))
                # 소비한 입력이 다르면 효과 전에 거부한다(포함한 입력은 기록이 정하므로 --input 없이 다시 묻지 않는다).
                if not embed:
                    other = root / "other.txt"
                    other.write_bytes(b"synthetic-lone\n")
                    refused = self.replays(record, kept, "--input", other, state=state)
                    self.assertEqual((refused.returncode, refused.stdout, refused.stderr),
                                     (2, b"", b"salus: replay input has changed\n"))

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_revised_replay_tells_two_modules_with_the_same_names_and_positions_apart(self):
        state = self.key_state()
        seal, unseal = self.aead()
        app = self.linked_tree(self.source.parent / "linked")
        texts, _ = linked_sources(app.parent)
        left, right = app.parent / "ward/left.sal", app.parent / "ward/right.sal"
        fixture = self.source.with_name("input.txt")
        fixture.write_bytes(b"synthetic-long\n")
        record, kept = self.source.with_name("twins.salrec"), self.source.parent / "kept"
        # 두 모듈의 dose는 이름·행·열이 같다. 오른쪽(3번 파일)에서 멈춰 오른쪽을 고친다.
        with self.live_debugger("--record", record, "--keep-sources", kept, "--embed-input", "--input", fixture,
                                program=app, state=state) as (child, prompt):
            prompt("b 3:4")
            self.assertIn(f"[breakpoint] ward.right::dose at {right}:4:5", prompt("c"))
            right.write_bytes(texts[3].replace(b"100 / n", b"300 / n"))
            self.assertIn("(revision 2)", prompt("reload"))
            out, err = child.communicate(b"d 3:4\nc\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"read 14\n20\n40\n"), err)
        plain = unseal(record)[1]
        info = json.loads(self.recorded("replay", record, "--info", state=state).stdout)
        (point,) = info["reloads"]
        self.assertEqual((point["source"], point["line"], point["column"], point["changed"]), (3, 4, 5, [3]))
        replayed = self.replays(record, kept, state=state)
        self.assertEqual((replayed.returncode, replayed.stdout), (0, b"read 14\n20\n40\n"), replayed.stderr)
        # 같은 순번·행·열에 파일 번호만 왼쪽(1번)으로 바꾼 기록은 그 정지와 맞지 않는다.
        marker = struct.pack("<QIIII", 1, 1, 3, 4, 5) + struct.pack("<Q", int(point["sequence"]))
        self.assertEqual(plain.count(marker), 1)
        seal(record, b"SALREC02", plain.replace(marker, struct.pack("<QIIII", 1, 1, 1, 4, 5) + marker[24:]))
        self.assertEqual(json.loads(self.recorded("replay", record, "--info", state=state).stdout)["reloads"][0]["source"], 1)
        diverged = self.replays(record, kept, state=state)
        self.assertEqual((diverged.returncode, diverged.stderr),
                         (2, b"audit:read 14\nsalus: replay reached the stop of recorded revision 2 at a different place "
                             b"than the recording\n"))
        self.assertEqual(diverged.stdout, b"read 14\n20\n")

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_revised_replay_refuses_before_effects(self):
        state = self.key_state()
        seal, unseal = self.aead()
        root = self.usage_twins()
        app, left, right = (root / "src" / name for name in ("app.sal", "ward/left.sal", "ward/right.sal"))
        first = [path.read_bytes() for path in (app, left, right)]
        record, kept = self.source.with_name("revised.salrec"), self.source.parent / "kept"
        self.usage_session(root, record, state, kept)
        last = [path.read_bytes() for path in (app, left, right)]
        sealed, store = record.read_bytes(), self.store_of(kept)

        def refused(target, message, *args, directory=kept, where=state):
            result = self.recorded("replay", target, "--sources-from", directory, *args, stdin=b"c\n", state=where)
            self.assertEqual((result.returncode, result.stdout, result.stderr), (2, b"", b"salus: " + message + b"\n"), args)
        # 저장소에 판 1의 left.sal이 없다(디스크는 마지막 판). 판 번호와 FILE_ID만 말한다.
        partial = self.source.parent / "partial"
        partial.mkdir()
        for name, data in store.items():
            if name != sha_hex(first[1]).decode():
                (partial / name).write_bytes(data)
        refused(record, b"replay source for revision 1, file 1 is neither at its path nor in the --sources-from directory",
                directory=partial)
        # 판 3의 right.sal은 디스크에 있으면 저장소에 없어도 된다. 디스크까지 바뀌면 그 판의 FILE_ID로 거부한다.
        (partial / sha_hex(first[1]).decode()).write_bytes(first[1])
        (partial / sha_hex(last[2]).decode()).unlink()
        self.assertEqual(self.replays(record, partial, state=state).returncode, 0)
        right.write_bytes(last[2] + b"// later\n")
        refused(record, b"replay source for revision 3, file 2 is neither at its path nor in the --sources-from directory",
                directory=partial)
        right.write_bytes(last[2])
        # 저장소 파일을 바꾸면(이름과 내용의 해시가 다르면) 거부한다.
        tampered = self.source.parent / "tampered"
        shutil.copytree(kept, tampered)
        (tampered / sha_hex(first[1]).decode()).write_bytes(first[1].replace(b"n + n", b"n - n"))
        refused(record, b"replay source for revision 1, file 1 in the --sources-from directory does not match the recording",
                directory=tampered)
        refused(record, b"--sources-from must name a directory", directory=self.source.parent / "missing")
        # 다른 키, AST 엔진. 편집기 재생(--debug --editor)은 같은 확인을 마친 뒤 ready를 쓴다(test_editor_replay_*).
        other = self.source.parent / "other state"
        (other / "salus").mkdir(parents=True, mode=0o700)
        (other / "salus/record.key").write_bytes(bytes(32))
        (other / "salus/record.key").chmod(0o600)
        refused(record, b"recording authentication failed", where=other)
        refused(record, b"a reloaded recording replays only with the MIR engine", "--engine", "ast")
        channel = self.editor("replay", record, "--sources-from", kept, "--debug", "--editor", state=state)
        self.assertEqual(channel.next()["replayReload"], 1)
        channel.close()
        self.assertEqual(channel.wait(), (0, b"", b""))
        # 중단 기록(리로드 뒤 q)은 이 판에서 끝난 자리까지 재생한다. 판 2의 left.sal은 디스크에, 판 1은 저장소에 있다.
        # 끝난 자리를 담지 않은 같은 모양(이전 판이 쓴 중단 기록)은 다시 기록하라는 문구로 거부한다. 순번 없는 여러 판
        # 기록(그보다 이전 판의 모양)과 여러 판이 아닌 기록은 이전 문구다.
        stopped = self.source.with_name("stopped.salrec")
        left.write_bytes(first[1])
        with self.live_debugger("--record", stopped, program=app, state=state) as (child, prompt):
            prompt("b 1:5")
            prompt("c")
            left.write_bytes(last[1])
            self.assertIn("(revision 2)", prompt("reload"))
            child.communicate(b"q\n", timeout=10)
        again = self.replays(stopped, kept, state=state)
        self.assertEqual((again.returncode, again.stdout, again.stderr), (0, b"", self.reached("site", f"{left}:5:5")))
        old_stopped = self.source.with_name("old-stopped.salrec")
        _, stopped_plain = unseal(stopped)
        at_left = self.sequence_of(self.site_order(app), left, 5, 5)
        seal(old_stopped, b"SALREC02", self.without_end(stopped_plain, self.end_outcome("site", at_left, 1, 1, 1, 5, 5)))
        refused(old_stopped, self.OLD_INTERRUPTED.removeprefix(b"salus: ").removesuffix(b"\n"))
        plain = unseal(record)[1]
        unsequenced = self.source.with_name("unsequenced.salrec")
        seal(unsequenced, b"SALREC02", record_payload(
            app, first, sources=self.twin_sources(first), flags=4 | 16, outcome=self.NO_OUTCOME,
            tail=revision_tail([(1, 1, 1, 5, 5, [first[0], last[1], first[2]]), (1, 2, 1, 5, 5, last)])))
        refused(unsequenced, b"this recording does not number the stops of its reloads; record the session again with "
                             b"this salus to replay it with --sources-from")
        for name, args in (("plain", ["debug", "--record"]), ("run", ["run", "--engine", "mir", "--record"])):
            target = self.source.with_name(f"{name}.salrec")
            done = self.recorded(*args, target, app, stdin=b"c\n", state=state)
            self.assertEqual(done.returncode, 0, done.stderr)
            refused(target, b"--sources-from requires a recording of a linked debug session that reloaded function bodies")
        self.write("module solo;\nfn main() {\n    io::println(1);\n}\n")
        solo = self.source.with_name("solo.salrec")
        with self.live_debugger("--record", solo, state=state) as (child, prompt):
            self.write("module solo;\nfn main() {\n    io::println(2);\n}\n")
            self.assertIn("(revision 2)", prompt("reload"))
            child.communicate(b"c\n", timeout=10)
        # 단일 소스의 여러 판 기록도 이 판부터 판별 원문 저장소로 재생한다. 판 1의 원문이 디스크에도 이 저장소에도 없으면
        # 연결한 프로그램과 같이 판 번호와 FILE_ID만 말하고 효과 전에 끝난다(test_single_source_*).
        refused(solo, b"replay source for revision 1, file 0 is neither at its path nor in the --sources-from directory")
        # --sources-from 없이 순번 없는 기록을 재생하면 이전 판과 같은 문구, 끝난 자리를 담은 여러 판 중단 기록은 원문 저장소가
        # 필요하다는 문구, 이전 판의 중단 기록은 다시 기록하라는 문구다. --info와 함께 쓰면 사용법 오류다.
        for target, message in ((stopped, self.NEEDS_SOURCES), (old_stopped, self.OLD_INTERRUPTED),
                                (unsequenced, self.INTERRUPTED), (solo, self.NEEDS_SOURCES)):
            again = self.recorded("replay", target, state=state)
            self.assertEqual((again.returncode, again.stdout, again.stderr), (2, b"", message))
        mixed = self.recorded("replay", record, "--info", "--sources-from", kept, state=state)
        self.assertEqual((mixed.returncode, mixed.stdout), (2, b""))
        self.assertTrue(mixed.stderr.startswith(b"salus: invalid or repeated replay option\n"), mixed.stderr)
        self.assertEqual((record.read_bytes(), self.store_of(kept)), (sealed, store))
        self.assertEqual(plain, unseal(record)[1])

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_revised_replay_rebuilds_every_revision_before_it_reads_the_program_input(self):
        state = self.key_state()
        seal, unseal = self.aead()
        root = self.source.parent
        app = self.linked_tree(root / "linked")
        texts, sources = linked_sources(app.parent)
        left, base = app.parent / "ward/left.sal", app.parent / "ward/base.sal"
        edited = [*texts[:2], texts[2].replace(b"n * 2", b"n * 3"), texts[3]]
        fixture = root / "consumed.txt"
        data = b"synthetic-long\nunused tail"
        fixture.write_bytes(data)
        record, kept = root / "input.salrec", root / "kept"
        with self.live_debugger("--record", record, "--keep-sources", kept, "--input", fixture, program=app,
                                state=state) as (child, prompt):
            prompt("b 2:3")
            self.assertIn(f"[breakpoint] ward.base::scale at {base}:3:5", prompt("c"))
            base.write_bytes(edited[2])
            self.assertIn("(revision 2)", prompt("reload"))
            out, err = child.communicate(b"d 2:3\nc\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"read 14\n20\n60\n"), err)
        plain = unseal(record)[1]
        (point,) = json.loads(self.recorded("replay", record, "--info", state=state).stdout)["reloads"]
        at = int(point["sequence"])
        tail = revision_tail([(1, 1, 2, 3, 5, edited)], [at])
        self.assertTrue(plain.endswith(tail))

        def piped(target, directory, *args):
            """--input /dev/stdin으로 파이프의 바이트를 공급한 재생과, 끝난 뒤 그 파이프에 남은 바이트다."""
            reader, writer = os.pipe()
            with os.fdopen(reader, "rb") as source:
                with os.fdopen(writer, "wb") as sink:
                    sink.write(data)
                run = subprocess.run([str(BINARY), "replay", target, "--sources-from", directory, "--input", "/dev/stdin",
                                      *args], stdin=source, capture_output=True, timeout=12,
                                     env=dict(os.environ, XDG_STATE_HOME=str(state)))
                return run, source.read()
        # 기준: 재구성할 수 있는 기록은 파이프에서 소비한 바이트(앞의 15바이트)를 읽는다.
        run, rest = piped(record, kept)
        self.assertEqual((run.returncode, run.stdout, run.stderr), (0, b"read 14\n20\n60\n", b"audit:read 14\n"))
        self.assertEqual(rest, b"unused tail")

        def forged(name, revision_one, revision_two, directory):
            """판 1과 판 2의 원문만 바꾼 여러 판 기록이다. 저장소에는 원래 저장소의 파일과 두 판의 파일을 둔다."""
            shutil.copytree(kept, directory)
            for text in (*revision_one, *revision_two):
                (directory / sha_hex(text).decode()).write_bytes(text)
            target = root / f"{name}.salrec"
            names = [name for name, _ in sources]
            seal(target, b"SALREC02", record_payload(
                app, revision_one, b"synthetic-long\n", sources=list(zip(names, map(sha_hex, revision_one))),
                flags=4 | 16 | self.SEQUENCED, outcome=struct.pack("<Bi", 1, 14),
                tail=revision_tail([(1, 1, 2, 3, 5, revision_two)], [at])))
            return target
        # 판 2를 다시 만들지 못하면(문법 오류, 검사 실패) 판 2 이후와 같은 문구로 종료 코드 2이고, 외부 입력을 읽기 전이다.
        # 판 1의 파싱·연결·검사·로워링 실패도 같은 형식·종료 코드 2다(이전에는 일반 컴파일 진단과 종료 코드 1이었다).
        typed = [texts[0], texts[1].replace(b"100 / n", b"100 / n + true"), *texts[2:]]
        unparsed = [texts[0], texts[1].replace(b"100 / n", b"100 /"), *texts[2:]]
        cases = {
            "syntax-2": (texts, [*texts[:2], texts[2].replace(b"n * 2", b"n *"), texts[3]], 2, b"E_SYNTAX"),
            "type-2": (texts, [*texts[:2], texts[2].replace(b"n * 2", b"n * 2 + true"), texts[3]], 2, b"E_TYPE"),
            "type-1": (typed, [*typed[:2], edited[2], typed[3]], 1, b"E_TYPE"),
            "syntax-1": (unparsed, [*unparsed[:2], edited[2], unparsed[3]], 1, b"E_SYNTAX")}
        for name, (one, two, revision, code) in cases.items():
            target = forged(name, one, two, root / f"{name} kept")
            message = b"salus: recorded revision %d cannot be rebuilt: its sources failed checking [%s]\n" % (revision, code)
            for args in ([], ["--debug"]):
                with self.subTest(name, args=args):
                    run, rest = piped(target, root / f"{name} kept", *args)
                    self.assertEqual((run.returncode, run.stdout, run.stderr, rest), (2, b"", message, data))
        # --sources-from 없는 재생은 이전과 같다: 리로드 없는 기록의 소스가 검사에 실패하면 일반 진단과 종료 코드 1이고
        # (같은 소스의 run --engine mir와 같다), 파싱에 실패하면 replay source has changed(종료 코드 2)다.
        baseline = self.revision_replay_baseline()
        base.write_bytes(texts[2])
        for name, one, expected in (("plain-type", typed, None), ("plain-syntax", unparsed, b"salus: replay source has changed\n")):
            with self.subTest(name):
                left.write_bytes(one[1])
                target = root / f"{name}.salrec"
                names = [name for name, _ in sources]
                seal(target, b"SALREC02", record_payload(app, one, sources=list(zip(names, map(sha_hex, one))), flags=4))
                again = self.recorded("replay", target, state=state)
                if expected is None:
                    direct = self.recorded("run", "--engine", "mir", app, state=state)
                    self.assertEqual(direct.returncode, 1, direct.stderr)
                    self.assertIn(b"[E_TYPE]", direct.stderr)
                    self.assertEqual((again.returncode, again.stdout, again.stderr), (1, b"", direct.stderr))
                else:
                    self.assertEqual((again.returncode, again.stdout, again.stderr), (2, b"", expected))
                if baseline:
                    old = self.old(baseline, "replay", target, state=state)
                    self.assertEqual((old.returncode, old.stdout, old.stderr), (again.returncode, b"", again.stderr))
        left.write_bytes(texts[1])

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_revised_replay_does_not_wait_on_special_files_at_the_usual_paths(self):
        state = self.key_state()
        root = self.usage_twins()
        app, left, right = (root / "src" / name for name in ("app.sal", "ward/left.sal", "ward/right.sal"))
        record, kept = self.source.with_name("revised.salrec"), self.source.parent / "kept"
        self.usage_session(root, record, state, kept)
        saved = {path: path.read_bytes() for path in (app, left, right)}
        # 일반 경로에 작성자 없는 FIFO(시작 소스와 가져온 모듈)나 디렉터리가 있으면 기다리지 않고 저장소에서 읽는다.
        for path in (app, left):
            path.unlink()
            os.mkfifo(path)
        right.unlink()
        right.mkdir()
        try:
            for args in ([], ["--debug"]):
                with self.subTest(args=args):
                    replayed = subprocess.run([str(BINARY), "replay", record, "--sources-from", kept, *args], input=b"c\n",
                                              capture_output=True, timeout=5, env=dict(os.environ, XDG_STATE_HOME=str(state)))
                    self.assertEqual((replayed.returncode, replayed.stdout), (0, b"2\n2\n20\n200\n"), replayed.stderr)
                    if not args:
                        self.assertEqual(replayed.stderr, b"")
        finally:
            right.rmdir()
            for path, data in saved.items():
                path.unlink(missing_ok=True)
                path.write_bytes(data)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_revised_replay_stops_before_reading_an_import_beyond_the_recorded_files(self):
        state = self.key_state()
        seal, _ = self.aead()
        root = self.source.parent
        app = self.linked_tree(root / "linked")
        texts, sources = linked_sources(app.parent)
        # 인증된 기록의 소스 표가 판 1 원문의 import보다 하나 적다(ward.right가 없다). 로더가 표 밖의 파일을 요구하는 순간
        # 불일치가 정해지므로, 그 경로(작성자 없는 FIFO)를 읽지 않고 제한 시간 안에 판 2 이후와 같은 형식으로 끝난다.
        short = texts[:3]
        edited = [*short[:2], short[2].replace(b"n * 2", b"n * 3")]
        record = root / "short.salrec"
        seal(record, b"SALREC02", record_payload(
            app, short, sources=sources[:3], flags=4 | 16 | self.SEQUENCED, outcome=struct.pack("<Bi", 1, 14),
            tail=revision_tail([(1, 1, 2, 3, 5, edited)], [1])))
        info = json.loads(self.recorded("replay", record, "--info", state=state).stdout)
        self.assertEqual((info["sources"], info["sourcesFrom"]), (3, True))
        right = app.parent / "ward/right.sal"
        right.unlink()
        os.mkfifo(right)
        kept = root / "kept"
        kept.mkdir()
        for args in ([], ["--debug"]):
            with self.subTest(args=args):
                run = subprocess.run([str(BINARY), "replay", record, "--sources-from", kept, *args], input=b"c\n",
                                     capture_output=True, timeout=5, env=dict(os.environ, XDG_STATE_HOME=str(state)))
                self.assertEqual((run.returncode, run.stdout, run.stderr),
                                 (2, b"", b"salus: recorded revision 1 cannot be rebuilt: the loader read a different set "
                                          b"of files\n"))

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_revised_replay_rebinds_breakpoints_for_each_revision_applied_at_one_stop(self):
        state = self.key_state()
        root = self.usage_twins()
        app, right = root / "src/app.sal", root / "src/ward/right.sal"
        original = right.read_bytes()
        # 같은 정지(left.sal:5의 첫 통과)에서 판 2가 right.sal 5행(중단점 자리)을 비우고 판 3이 판 1의 바이트로 되돌린다.
        emptied = original.replace(b"    let k: i32 = n + n;\n    k\n", b"    n + n\n\n")
        self.assertNotEqual(emptied, original)
        record, kept = self.source.with_name("rebind.salrec"), self.source.parent / "kept"
        with self.live_debugger("--record", record, "--keep-sources", kept, program=app, state=state) as (child, prompt):
            log = prompt("b 1:5") + prompt("b 2:5") + prompt("c")
            right.write_bytes(emptied)
            log += prompt("reload")
            right.write_bytes(original)
            log += prompt("reload")
            out, err = child.communicate(b"c\nc\nc\nc\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"2\n2\n4\n4\n"), err)
        warning = rb"breakpoint on (.+?): line has no executable statement\n"
        recorded = re.findall(warning + rb"|\(revision (\d)\)", log.encode() + err)
        self.assertEqual([revision for _, revision in recorded], [b"", b"2", b"3"], recorded)
        # 같은 중단점으로 재생하면 판마다 그 판 기준으로 다시 걸어, 기록 세션과 같은 경고가 같은 순서로 나온다.
        replayed = self.replays(record, kept, "--debug", stdin=b"b 1:5\nb 2:5\nc\nc\nc\nc\nc\n", state=state)
        self.assertEqual((replayed.returncode, replayed.stdout), (0, b"2\n2\n4\n4\n"), replayed.stderr)
        self.assertEqual(re.findall(warning + rb"|\[recorded reload\] revision (\d) applied", replayed.stderr), recorded)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_revised_replay_under_the_debugger_shows_each_revision_and_applies_the_recorded_reloads(self):
        state = self.key_state()
        root = self.usage_twins()
        app, left = root / "src/app.sal", root / "src/ward/left.sal"
        record, kept = self.source.with_name("revised.salrec"), self.source.parent / "kept"
        self.usage_session(root, record, state, kept)
        debugged = self.replays(record, kept, "--debug", stdin=b"b 1:5\nc\nbt\nlocals\nc\nlocals\nbt\nreload\nc\n",
                                state=state)
        self.assertEqual((debugged.returncode, debugged.stdout), (0, b"2\n2\n20\n200\n"), debugged.stderr)
        err = debugged.stderr.decode()
        notice = f"[recorded reload] revision {{}} applied at {left}:5:5 (task 1)\n"
        # 첫 정지는 판 1의 프레임이다. 계속하면 기록한 순번에서 판 2를 적용하고 알린다. 둘째 정지는 판 2로 시작한 호출이며
        # 호출자 main은 판 1의 프레임이다. 사용자의 reload는 읽기 전용 재생의 문구로 거부하고, 판 3은 그 정지의 순번에서 적용한다.
        expected = [f"[breakpoint] ward.left::twice at {left}:5:5 (task 1, frame 2)",
                    "  n: i32 = 1\n  k: i32 = 2\n", notice.format(2),
                    "  n: i32 = 2\n  k: i32 = 20\n", f"#1 main at {app}:7:5 (frame 1, revision 1)",
                    "this replay debugs the recorded linked files as a fixed, read-only snapshot and cannot reload",
                    notice.format(3), "[program finished]\n"]
        position = 0
        for piece in expected:
            found = err.find(piece, position)
            self.assertGreaterEqual(found, 0, (piece, err))
            position = found + len(piece)
        self.assertTrue(err.endswith("[program finished]\n"), err)
        # q는 대조 없이 종료 코드 0이다. 기록과 저장소는 그대로다.
        quit = self.replays(record, kept, "--debug", stdin=b"b 1:5\nc\nq\n", state=state)
        self.assertEqual((quit.returncode, quit.stdout), (0, b""), quit.stderr)
        self.assertTrue(quit.stderr.endswith(b"[session ended; program stopped]\n"), quit.stderr)
        self.assertNotIn(b"[recorded reload]", quit.stderr)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_debug_keep_sources_stores_each_revision_and_checks_the_directory_before_effects(self):
        state = self.key_state()
        _, unseal = self.aead()
        root = self.usage_twins()
        app, left, right = (root / "src" / name for name in ("app.sal", "ward/left.sal", "ward/right.sal"))
        first = [path.read_bytes() for path in (app, left, right)]
        # 같은 바이트와 실패한 reload는 판을 만들지 않으므로 저장소에는 판 1만 있고, 기록은 리로드 없는 완주 기록이다.
        record, kept = self.source.with_name("unchanged.salrec"), self.source.parent / "kept"
        with self.live_debugger("--record", record, "--keep-sources", kept, program=app, state=state) as (child, prompt):
            prompt("b 1:5")
            prompt("c")
            self.assertIn("source is unchanged", prompt("reload"))
            right.write_bytes(first[2].replace(b"n + n;", b"n +;"))
            self.assertIn("[E_SYNTAX]", prompt("reload"))
            right.write_bytes(first[2])
            out, err = child.communicate(b"d 1:5\nc\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"2\n2\n4\n4\n"), err)
        self.assertEqual(self.store_of(kept), self.expected_store(*first))
        self.assertEqual(unseal(record)[1], record_payload(app, first, sources=self.twin_sources(first), flags=4,
                                                           outcome=self.NO_OUTCOME))
        # 이미 있는 같은 내용의 파일은 통과하고, 저장소는 늘 판 1의 모든 파일을 다시 확인한다.
        again = self.source.with_name("again.salrec")
        done = self.recorded("debug", "--record", again, "--keep-sources", kept, app, stdin=b"c\n", state=state)
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(self.store_of(kept), self.expected_store(*first))
        # 디렉터리 검사는 효과·키 준비 전이다. 실패하면 배너·출력·기록·키가 없다.
        fresh = self.source.parent / "fresh state"
        target = self.source.parent / "target"
        target.mkdir()
        link = self.source.parent / "link"
        link.symlink_to(target)
        plain_file = self.source.parent / "plain"
        plain_file.write_bytes(b"x")
        for directory, message in ((link, b"--keep-sources must name a directory that is not a symbolic link"),
                                   (plain_file, b"--keep-sources must name a directory that is not a symbolic link"),
                                   (self.source.parent / "absent/kept", b"cannot create the --keep-sources directory")):
            with self.subTest(directory=directory.name):
                out = self.source.with_name("refused.salrec")
                result = self.recorded("debug", "--record", out, "--keep-sources", directory, app, stdin=b"c\n", state=fresh)
                self.assertEqual((result.returncode, result.stdout, result.stderr), (2, b"", b"salus: " + message + b"\n"))
                self.assertFalse(out.exists() or fresh.exists())
        self.assertEqual(list(target.iterdir()), [])
        # 기록 목적지가 이미 있으면 저장소 디렉터리도 만들지 않는다.
        unused = self.source.parent / "unused"
        result = self.recorded("debug", "--record", record, "--keep-sources", unused, app, stdin=b"c\n", state=state)
        self.assertEqual((result.returncode, result.stderr), (2, b"salus: recording already exists; choose a new filename\n"))
        self.assertFalse(unused.exists())
        # 실행 중 쓰지 못하면 리로드·실행은 그대로이고, 세션 끝에 기록을 게시한 뒤 종료 코드 2로 알린다.
        stuck, stuck_kept = self.source.with_name("stuck.salrec"), self.source.parent / "stuck"
        with self.live_debugger("--record", stuck, "--keep-sources", stuck_kept, program=app, state=state) as (child, prompt):
            prompt("b 1:5")
            prompt("c")
            stuck_kept.chmod(0o500)
            self.addCleanup(stuck_kept.chmod, 0o700)
            left.write_bytes(first[1].replace(b"n + n", b"n * 10"))
            self.assertIn("(revision 2)", prompt("reload"))
            out, err = child.communicate(b"d 1:5\nc\n", timeout=10)
        self.assertEqual((child.returncode, out), (2, b"2\n2\n20\n4\n"), err)
        self.assertTrue(err.endswith(b"[program finished]\nsalus: the recording was saved, but the sources of a reloaded "
                                     b"revision could not be kept in the --keep-sources directory\n"), err)
        self.assertEqual(self.store_of(stuck_kept), self.expected_store(*first))
        self.assertTrue(json.loads(self.recorded("replay", stuck, "--info", state=state).stdout)["sourcesFrom"])
        left.write_bytes(first[1])
        # 사용법 오류(효과 없음): --record 없이, 다른 명령, replay. 단일 소스 프로그램도 이 판부터 받는다(단일 소스 재생 시험).
        self.write("module solo;\nfn main() {\n    io::println(1);\n}\n")
        unused = self.source.parent / "never"
        for args in (["debug", "--keep-sources", unused, app], ["run", "--record", "r.salrec", "--keep-sources", unused, app],
                     ["replay", record, "--keep-sources", unused]):
            with self.subTest(args=args[:2]):
                result = self.recorded(*args, stdin=b"c\n", state=state)
                self.assertEqual((result.returncode, result.stdout), (2, b""), result.stderr)
                self.assertTrue(result.stderr.startswith(b"salus: "), result.stderr)
                self.assertIn(b"\nusage: ", result.stderr)
                self.assertFalse(unused.exists() or self.source.with_name("solo.salrec").exists())

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_debug_keep_sources_writes_into_the_directory_it_opened_and_does_not_count_links(self):
        state = self.key_state()
        root = self.usage_twins()
        app, left, right = (root / "src" / name for name in ("app.sal", "ward/left.sal", "ward/right.sal"))
        first = [path.read_bytes() for path in (app, left, right)]
        ten, hundred = first[1].replace(b"n + n", b"n * 10"), first[2].replace(b"n + n", b"n * 100")
        outside = self.source.parent / "outside"
        outside.mkdir()
        (outside / "left.sal").write_bytes(first[1])
        (outside / "ten.sal").write_bytes(ten)
        name = lambda text: sha_hex(text).decode()  # noqa: E731
        # 판 1 파일의 해시 이름이 저장소 밖 같은 내용 파일의 심볼릭 링크면 저장한 것이 아니다. 효과 전에 종료 코드 2다.
        linked = self.source.parent / "linked kept"
        linked.mkdir()
        (linked / name(first[1])).symlink_to(outside / "left.sal")
        record = self.source.with_name("linked.salrec")
        result = self.recorded("debug", "--record", record, "--keep-sources", linked, app, stdin=b"c\n", state=state)
        self.assertEqual((result.returncode, result.stdout, result.stderr),
                         (2, b"", b"salus: cannot keep a source in the --keep-sources directory\n"))
        self.assertFalse(record.exists())
        self.assertTrue((linked / name(first[1])).is_symlink())
        # 실행 중 판의 해시 이름이 링크(같은 내용)나 작성자 없는 FIFO이면 그 판은 저장하지 못한 것이다. FIFO에서 기다리지 않고,
        # 리로드·실행은 그대로이며 세션 끝에 기록을 게시한 뒤 종료 코드 2로 알린다. 링크와 그 대상은 그대로다.
        special = self.source.parent / "special kept"
        special.mkdir()
        (special / name(ten)).symlink_to(outside / "ten.sal")
        os.mkfifo(special / name(hundred))
        record = self.source.with_name("special.salrec")
        with self.live_debugger("--record", record, "--keep-sources", special, program=app, state=state) as (child, prompt):
            prompt("b 1:5")
            self.assertIn("[breakpoint] ward.left::twice", prompt("c"))
            left.write_bytes(ten)
            self.assertIn("(revision 2)", prompt("reload"))
            self.assertIn("[breakpoint] ward.left::twice", prompt("c"))
            right.write_bytes(hundred)
            self.assertIn("(revision 3)", prompt("reload"))
            out, err = child.communicate(b"d 1:5\nc\n", timeout=10)
        self.assertEqual((child.returncode, out), (2, b"2\n2\n20\n200\n"), err)
        self.assertTrue(err.endswith(b"[program finished]\nsalus: the recording was saved, but the sources of a reloaded "
                                     b"revision could not be kept in the --keep-sources directory\n"), err)
        kinds = {path.name: "link" if path.is_symlink() else "fifo" if path.is_fifo() else path.read_bytes()
                 for path in special.iterdir()}
        self.assertEqual(kinds, {**self.expected_store(*first), name(ten): "link", name(hundred): "fifo"})
        self.assertEqual([(outside / file).read_bytes() for file in ("left.sal", "ten.sal")], [first[1], ten])
        self.assertTrue(json.loads(self.recorded("replay", record, "--info", state=state).stdout)["sourcesFrom"])
        # 세션 중 DIR 경로를 다른 디렉터리의 심볼릭 링크로 바꿔치기해도 원문은 처음 연 디렉터리에 들어간다.
        left.write_bytes(first[1])
        right.write_bytes(first[2])
        opened, moved, elsewhere = (self.source.parent / f"{part} kept" for part in ("opened", "moved", "elsewhere"))
        elsewhere.mkdir()
        record = self.source.with_name("moved.salrec")
        with self.live_debugger("--record", record, "--keep-sources", opened, program=app, state=state) as (child, prompt):
            prompt("b 1:5")
            self.assertIn("[breakpoint] ward.left::twice", prompt("c"))
            opened.rename(moved)
            opened.symlink_to(elsewhere, target_is_directory=True)
            left.write_bytes(ten)
            self.assertIn("(revision 2)", prompt("reload"))
            out, err = child.communicate(b"d 1:5\nc\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"2\n2\n20\n4\n"), err)
        self.assertEqual(self.store_of(moved), self.expected_store(*first, ten))
        self.assertEqual(list(elsewhere.iterdir()), [])
        replayed = self.replays(record, moved, state=state)
        self.assertEqual((replayed.returncode, replayed.stdout, replayed.stderr), (0, b"2\n2\n20\n4\n", b""))
        # 끝에 '/'를 붙여도 디렉터리를 가리키는 심볼릭 링크는 거부한다(효과·기록·키 없음, 대상은 비어 있다). 실제 디렉터리는
        # 끝의 '/'와 상관없이 그대로 쓴다(있는 디렉터리, 새로 만드는 디렉터리).
        left.write_bytes(first[1])
        fresh = self.source.parent / "slash state"
        target, link = self.source.parent / "slash target", self.source.parent / "slash link"
        target.mkdir()
        link.symlink_to(target, target_is_directory=True)
        for spelled in (f"{link}/", f"{link}//"):
            with self.subTest(spelled=spelled[-2:]):
                refused = self.source.with_name("slash.salrec")
                result = self.recorded("debug", "--record", refused, "--keep-sources", spelled, app, stdin=b"c\n", state=fresh)
                self.assertEqual((result.returncode, result.stdout, result.stderr),
                                 (2, b"", b"salus: --keep-sources must name a directory that is not a symbolic link\n"))
                self.assertFalse(refused.exists() or fresh.exists())
        self.assertEqual(list(target.iterdir()), [])
        existing, created = self.source.parent / "slash existing", self.source.parent / "slash created"
        existing.mkdir()
        for directory, spelled in ((existing, f"{existing}/"), (created, f"{created}//")):
            with self.subTest(directory=directory.name):
                record = self.source.with_name(f"{directory.name}.salrec")
                done = self.recorded("debug", "--record", record, "--keep-sources", spelled, app, stdin=b"c\n", state=state)
                self.assertEqual((done.returncode, done.stdout), (0, b"2\n2\n4\n4\n"), done.stderr)
                self.assertEqual(self.store_of(directory), self.expected_store(*first))
        self.assertEqual(created.stat().st_mode & 0o777, 0o700)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_recordings_without_sequenced_reloads_keep_their_bytes_and_wording(self):
        state = self.key_state()
        _, unseal = self.aead()
        baseline = self.revision_replay_baseline()
        if not baseline:
            self.skipTest("SALUS_BASELINE_REVISION_REPLAY_COMPILER is not set")
        root = self.usage_twins()
        app, left = root / "src/app.sal", root / "src/ward/left.sal"
        first = left.read_bytes()

        def both(name, run):
            """같은 세션을 직전 판과 이 판 CLI로 기록해 평문을 비교한다."""
            plain = []
            for tool in (baseline, BINARY):
                target = self.source.with_name(f"{name}-{len(plain)}.salrec")
                run(target, tool)
                plain.append(unseal(target))
                for query in (["--info"], ["--info", "--debug-sources", "1"], ["--info", "--debug-sources", "1", "--summary"]):
                    new, old = (self.old(tool, "replay", target, *query, state=state) for tool in (BINARY, baseline))
                    self.assertEqual((new.returncode, new.stdout, new.stderr), (old.returncode, old.stdout, old.stderr),
                                     (name, query))
            self.assertEqual(plain[0], plain[1], name)

        def linked(target, tool):
            with self.live_debugger("--record", target, program=app, state=state, binary=tool) as (child, prompt):
                prompt("b 1:5")
                prompt("c")
                self.assertIn("source is unchanged", prompt("reload"))
                child.communicate(b"d 1:5\nc\n", timeout=10)

        def solo(target, tool):
            # 같은 바이트의 reload는 판을 만들지 않는다. 적용한 리로드가 없는 단일 소스 디버그 기록(v1)은 직전 판과 같다.
            # 단일 소스의 여러 판 기록은 이 판부터 순번과 판의 해시를 담는다(test_single_source_*).
            self.write("module solo;\nfn main() {\n    io::println(1);\n    io::println(2);\n}\n")
            with self.live_debugger("--record", target, state=state, binary=tool) as (child, prompt):
                prompt("b 4")
                prompt("c")
                self.assertIn("source is unchanged", prompt("reload"))
                child.communicate(b"c\n", timeout=10)

        def interpreted(engine):
            def run(target, tool):
                result = self.old(tool, "run", "--engine", engine, "--record", target, app, state=state)
                self.assertEqual(result.returncode, 0, result.stderr)
            return run

        def native(target, tool):
            executable = target.with_suffix(".exe")
            built = self.old(tool, "build", "-o", executable, app, state=state)
            self.assertEqual(built.returncode, 0, built.stderr)
            result = self.old(executable, "--record", target, state=state)
            self.assertEqual((result.returncode, result.stdout), (0, b"2\n2\n4\n4\n"), result.stderr)

        both("linked", linked)  # 적용한 리로드가 없는 연결 세션(v2)
        both("solo", solo)      # 적용한 리로드가 없는 단일 소스 디버그 세션(v1)
        both("ast", interpreted("ast"))
        both("mir", interpreted("mir"))
        both("native", native)  # 빌드한 실행 파일의 기록(실행 파일과 런타임 모두 각 판의 것)
        # 직전 판이 쓴 순번 없는 여러 판 기록은 이전과 같은 --info와 재생 거부 문구다.
        old_record = self.source.with_name("old-revised.salrec")
        left.write_bytes(first)
        (root / "src/ward/right.sal").write_text(self.USAGE_TWIN.format("right"))
        self.usage_session(root, old_record, state, binary=baseline)
        for query in (["--info"], ["--info", "--debug-sources", "1"], ["--info", "--debug-sources", "1", "--summary"]):
            new, old = (self.old(tool, "replay", old_record, *query, state=state) for tool in (BINARY, baseline))
            self.assertEqual((new.returncode, new.stdout, new.stderr), (old.returncode, old.stdout, old.stderr), query)
            self.assertNotIn(b"sequence", new.stdout)
        for args in ([], ["--debug"], ["--engine", "ast"]):
            new = self.recorded("replay", old_record, *args, stdin=b"c\n", state=state)
            self.assertEqual((new.returncode, new.stdout, new.stderr), (2, b"", self.INTERRUPTED))
        self.assertEqual(unseal(old_record)[1][-4:], struct.pack("<I", 0))

    @unittest.skipUnless(os.name == "posix", "editor bridge")
    def test_editor_record_keeps_sources_when_established_and_replays_from_them(self):
        state = self.key_state()
        root = self.usage_twins()
        app, left = root / "src/app.sal", root / "src/ward/left.sal"
        first = [(root / "src" / name).read_bytes() for name in ("app.sal", "ward/left.sal", "ward/right.sal")]
        edited = first[1].replace(b"n + n", b"n * 10")
        # 소스 목록을 승인하기 전에 닫은 편집기 세션은 성립하지 않았으므로 기록도 원문도 쓰지 않는다(디렉터리만 검사한다).
        early, early_kept = self.source.with_name("unestablished.salrec"), self.source.parent / "unestablished"
        channel = self.editor("debug", "--editor", "--record", early, "--keep-sources", early_kept, app, state=state)
        self.assertEqual(channel.next()["event"], "ready")
        channel.close()
        self.assertEqual(channel.wait()[0], 0)
        self.assertFalse(early.exists())
        self.assertEqual(list(early_kept.iterdir()), [])
        # 판을 협상한 편집기 세션은 승인한 때 판 1을, 적용한 판마다 바뀐 파일을 저장한다.
        record, kept = self.source.with_name("editor.salrec"), self.source.parent / "kept"
        channel = self.editor("debug", "--editor", "--record", record, "--keep-sources", kept, app, state=state)
        self.assertEqual(channel.next()["recordReload"], 1)
        channel.send("sources 1", "revisions 1")
        self.assertEqual([channel.next()["event"] for _ in range(3)], ["source"] * 3)
        # 목록을 모두 보낸 뒤가 성립이다. 다음 명령의 응답(bound)이 오면 판 1은 이미 저장소에 있다.
        channel.send("bp 1 1:5\th\tc")
        self.assertEqual(channel.next()["event"], "bound")
        self.assertEqual(self.store_of(kept), self.expected_store(*first))
        channel.send("go")
        channel.drive(lambda e: e["event"] == "site" and e.get("source") == 1 and e["line"] == 5)
        left.write_bytes(edited)
        channel.send("reload " + linked_digest([first[0], edited, first[2]]).decode())
        self.assertEqual(channel.next()["status"], "applied")
        channel.send("delbp 1", "go")
        self.assertIsNone(channel.drive())
        code, out, err = channel.wait()
        self.assertEqual((code, out), (0, b"2\n2\n20\n4\n"), err)
        self.assertEqual(self.store_of(kept), self.expected_store(*first, edited))
        replayed = self.replays(record, kept, state=state)
        self.assertEqual((replayed.returncode, replayed.stdout, replayed.stderr), (0, b"2\n2\n20\n4\n", b""))

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_revised_replay_applies_reloads_at_a_data_breakpoint_and_a_deadlock_panic(self):
        state = self.key_state()
        root = self.source.parent
        counter = root / "care/counter.sal"
        wait = root / "care/wait.sal"
        self.modules({"care/counter.sal": "module care.counter;\nfn increment(cell: AtomicI32) {\n"
                      "    let previous = cell.load();\n    cell.store(previous + 1);\n}\n"
                      "export async fn update(cell: AtomicI32) {\n    increment(cell);\n}\n"
                      "export fn bonus(n: i32) -> i32 {\n    n + 100\n}\n",
                      "care/wait.sal": "module care.wait;\nexport fn label(n: i32) -> i32 {\n    n + 1\n}\n"})
        race, stuck = root / "race.sal", root / "stuck.sal"
        race.write_text("module race;\nimport care.counter;\nexport async fn main() -> i32 {\n"
                        "    let cell = AtomicI32::new(0);\n    task::scope(async |s| {\n"
                        "        s.spawn(counter::update(cell));\n        s.spawn(counter::update(cell));\n    }).await;\n"
                        "    time::sleep_until(2).await;\n    counter::bonus(cell.load())\n}\n")
        stuck.write_text("module stuck;\nimport care.wait;\nexport async fn main() {\n"
                         "    let ch: Channel<i32> = channel::bounded(1);\n    io::println(wait::label(1));\n"
                         "    let v = ch.recv().await;\n    io::println(v);\n}\n")
        # 데이터 중단점(AtomicI32 값 변경)의 정지에서 리로드한다. 재생은 watch 없이도 그 저장을 같은 순번으로 센다.
        original = counter.read_bytes()
        record, kept = root / "data.salrec", root / "data kept"
        with self.live_debugger("--record", record, "--keep-sources", kept, "--trace-result", program=race,
                                state=state) as (child, prompt):
            prompt("b 1:4")
            prompt("c")
            prompt("watch cell")
            self.assertIn(f"[data breakpoint] cell (#1) 0 -> 1 care.counter::increment at {counter}:4:10 (task 2,",
                          prompt("c"))
            counter.write_bytes(original.replace(b"n + 100", b"n + 1000"))
            self.assertIn("(revision 2)", prompt("reload"))
            out, err = child.communicate(b"d 1:4\nc\nc\nc\nc\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b""), err)
        self.assertIn(b"result i32:1002\n", err)
        info = json.loads(self.recorded("replay", record, "--info", state=state).stdout)
        (point,) = info["reloads"]
        self.assertEqual((point["task"], point["source"], point["line"], point["column"]), ("2", 1, 4, 10))
        replayed = self.replays(record, kept, "--trace-result", state=state)
        self.assertEqual((replayed.returncode, replayed.stdout, replayed.stderr), (0, b"", b"result i32:1002\n"))
        # 편집기 재생도 watch 없이 그 저장(데이터 변경 이벤트를 보내지 않는 정지)의 순번에서 판 2를 알린다.
        channel, _, _ = self.editor_replay(record, kept, "--trace-result", state=state)
        channel.send("go")
        events = self.follow(channel)
        self.assertEqual(channel.wait(), (0, b"", b"result i32:1002\n"))
        self.assertFalse(any(event["event"] == "data" for _, event in events))
        (notice,) = [event for _, event in events if "recorded" in event]
        self.assertEqual(notice["recorded"], {"task": 2, "source": 1, "line": 4, "column": 10})
        # 교착은 패닉 정지다. 그 정지에서 리로드한 뒤 기록한 교착 진단으로 끝나고, 재생도 같은 진단과 종료 코드 1이다.
        expected = self.recorded("run", "--engine", "mir", stuck, state=state)
        self.assertEqual((expected.returncode, expected.stdout), (1, b"2\n"))
        record, kept = root / "deadlock.salrec", root / "deadlock kept"
        with self.live_debugger("--record", record, "--keep-sources", kept, program=stuck, state=state) as (child, prompt):
            prompt("panic on")
            self.assertIn(f"[panic] [E_RUNTIME] deadlock main at {stuck}:6:16", prompt("c"))
            wait.write_bytes(wait.read_bytes().replace(b"n + 1", b"n + 2"))
            self.assertIn("(revision 2)", prompt("reload"))
            out, err = child.communicate(b"c\n", timeout=10)
        self.assertEqual((child.returncode, out), (1, b"2\n"), err)
        self.assertTrue(err.endswith(expected.stderr), err)
        replayed = self.replays(record, kept, state=state)
        self.assertEqual((replayed.returncode, replayed.stdout, replayed.stderr), (1, b"2\n", expected.stderr))

    # ----- 여러 판 기록의 편집기 재생(replay --sources-from DIR --debug --editor) -----------------------------------------
    # 기준은 기록하는 편집기 세션의 applied 이벤트, 단계 실행으로 센 정지 순서(site_order), 시험이 직접 계산한 해시와
    # 터미널 재생(--debug)의 출력이다.

    @staticmethod
    def editor_replay_baseline():
        """편집기의 여러 판 재생 직전 판 CLI다(SALUS_BASELINE_EDITOR_REVISION_REPLAY_COMPILER, 없으면 None)."""
        return os.environ.get("SALUS_BASELINE_EDITOR_REVISION_REPLAY_COMPILER") or None

    def editor_replay(self, record, kept, *args, state, negotiate=True, binary=None):
        """여러 판 기록을 편집기 브리지로 연다. negotiate면 소스 목록 판 1과 리비전별 소스 표 판 1을 승인하고 소스 표를 받는다.
        (채널, ready, source 이벤트 목록)이다. 첫 go는 보내지 않는다."""
        channel = self.editor("replay", record, "--sources-from", kept, *args, "--debug", "--editor", state=state,
                              binary=binary)
        ready = channel.next()
        sources = []
        if negotiate:
            channel.send("sources 1", "revisions 1")
            sources = [channel.next() for _ in range(ready["linkedSources"])]
        return channel, ready, sources

    @staticmethod
    def follow(channel, hook=None):
        """편집기 재생을 끝까지 go로 진행한다. 이벤트마다 hook(이벤트, 그때까지 받은 site 수)을 부른 뒤, 정지 이벤트(site·
        panic·data)와 기록한 판의 reloaded 뒤에는 go를 보낸다. hook은 go 전에 명령을 보내고 응답을 직접 읽을 수 있다.
        받은 (site 수, 이벤트) 목록이다."""
        events, sites = [], 0
        while (event := channel.next()) is not None:
            if event["event"] == "site":
                sites += 1
            events.append((sites, event))
            if hook:
                hook(event, sites)
            if event["event"] in ("site", "panic", "data") or "recorded" in event:
                channel.send("go")
        return events

    @staticmethod
    def revision_table(texts, lines):
        """판별 소스 표의 기댓값이다. 해시·크기는 시험이 바이트에서 직접 센다. lines는 파일별 실행 가능한 줄이다."""
        return [{"id": i, "hash": sha_hex(text).decode(), "size": len(text), "lines": lines[i]} for i, text in enumerate(texts)]

    @staticmethod
    def backtraces(stderr):
        """터미널 디버거 bt 출력의 정지마다 (이름, 경로, 행, 열, 프레임, 다른 판이면 그 판) 목록이다."""
        stops, current = [], None
        for line in stderr.decode().splitlines():
            line = line.removeprefix("(salus) ")
            found = re.fullmatch(r"#(\d+) (\S+) at (.+?):(\d+):(\d+) \(frame (\d+)(?:, revision (\d+))?\)", line)
            if not found:
                continue
            if found[1] == "0":
                current = []
                stops.append(current)
            current.append((found[2], found[3], int(found[4]), int(found[5]), int(found[6]),
                            int(found[7]) if found[7] else None))
        return stops

    @staticmethod
    def editor_frames(frames, sources, revision):
        """편집기 stack 이벤트를 backtraces와 같은 모양으로 바꾼다. 터미널은 현재 판의 프레임에 판을 붙이지 않는다."""
        return [(frame["name"], sources[frame["source"]]["path"], frame["line"], frame["column"], frame["id"],
                 None if frame.get("revision", 1) == revision else frame.get("revision", 1)) for frame in frames]

    @unittest.skipUnless(os.name == "posix", "editor bridge")
    def test_editor_replay_of_the_usage_example_announces_each_recorded_revision_like_the_recording_session(self):
        state = self.key_state()
        root = self.usage_twins()
        app, left, right = (root / "src" / name for name in ("app.sal", "ward/left.sal", "ward/right.sal"))
        first = [path.read_bytes() for path in (app, left, right)]
        second = [first[0], first[1].replace(b"n + n", b"n * 10"), first[2]]
        third = [first[0], second[1], first[2].replace(b"n + n", b"n * 100")]
        order = self.site_order(root / "twins.salproj")
        record, kept = self.source.with_name("editor.salrec"), self.source.parent / "kept"
        # 기록하는 편집기 세션이다. usage.md 예제와 같이 left.sal:5의 첫 통과에서 판 2를, 둘째 통과에서 판 3을 게시한다.
        recording = self.editor("debug", "--editor", "--record", record, "--keep-sources", kept, root / "twins.salproj",
                                state=state)
        recording_ready = recording.next()
        recording.send("sources 1", "revisions 1")
        recording_sources = [recording.next() for _ in range(3)]
        applied = []
        recording.send("go")
        for texts in (second, third):
            self.assertIsNotNone(recording.drive(lambda e: e["event"] == "site" and e.get("source") == 1 and e["line"] == 5))
            left.write_bytes(texts[1])
            right.write_bytes(texts[2])
            recording.send("reload " + linked_digest(texts).decode())
            self.assertEqual(recording.next()["status"], "applied")
            applied.append(recording.raw[-1])
            recording.send("go")
        self.assertIsNone(recording.drive())
        code, out, err = recording.wait()
        self.assertEqual((code, out), (0, b"2\n2\n20\n200\n"), err)
        self.assertEqual(self.store_of(kept), self.expected_store(*first, second[1], third[2]))
        info = json.loads(self.recorded("replay", record, "--info", state=state).stdout)
        sequences = [int(point["sequence"]) for point in info["reloads"]]
        self.assertEqual(sequences, [self.sequence_of(order, left, 5, 5, visit) for visit in (1, 2)])
        # 터미널 재생의 두 정지(판 1의 첫 통과, 판 2로 시작한 둘째 통과)와 그 bt가 기준이다.
        terminal = self.replays(record, kept, "--debug", stdin=b"b 1:5\nc\nbt\nc\nbt\nc\n", state=state)
        self.assertEqual((terminal.returncode, terminal.stdout), (0, b"2\n2\n20\n200\n"), terminal.stderr)
        expected_stacks = self.backtraces(terminal.stderr)
        self.assertEqual(expected_stacks[1][1][5], 1, terminal.stderr)  # 호출자 main은 판 1의 프레임이다.
        # 편집기 재생: ready·소스 표는 기록 세션과 같고(판 제안 필드만 다르다), 디스크는 마지막 판이다.
        channel, ready, sources = self.editor_replay(record, kept, state=state)
        self.assertNotIn("recordReload", ready)
        self.assertEqual(ready, {**{k: v for k, v in recording_ready.items() if k != "recordReload"}, "replayReload": 1})
        self.assertEqual(sources, recording_sources)
        stacks, notices, revision = [], [], [1]

        def hook(event, sites):
            if event["event"] == "site" and sites in sequences:
                channel.send("stack")
                stacks.append(self.editor_frames(channel.next()["frames"], sources, revision[0]))
            if "recorded" in event:
                notices.append((sites, len(channel.raw) - 1))
                revision[0] = event["revision"]
                # 판을 알린 뒤 다음 go까지 명령을 받는다. 그동안의 stack은 빈 목록이다.
                channel.send("stack")
                self.assertEqual(channel.next(), {"event": "stack", "frames": []})
        channel.send("go")
        events = self.follow(channel, hook)
        self.assertEqual(channel.wait(), (0, b"2\n2\n20\n200\n", b""))
        # 판마다 기록한 순번째 정지를 처리한 뒤(go 뒤) 알린다. 그 정지는 단계 실행으로 센 순서의 같은 자리다.
        self.assertEqual([sites for sites, _ in notices], sequences)
        stops = [event for _, event in events if event["event"] == "site"]
        for (sites, index), recorded in zip(notices, applied):
            stop = stops[sites - 1]
            self.assertEqual((sources[stop["source"]]["path"], stop["line"], stop["column"]), order[sites - 1])
            event = channel.seen[index]
            self.assertEqual(event["recorded"], {"task": 1, "source": 1, "line": 5, "column": 5})
            # "recorded"만 빼면 기록하는 세션이 같은 판을 게시한 이벤트와 바이트가 같다.
            self.assertEqual(channel.raw[index].replace(b',"recorded":{"task":1,"source":1,"line":5,"column":5}', b""),
                             recorded)
        self.assertEqual([channel.seen[index]["sources"] for _, index in notices],
                         [self.revision_table(texts, [s["lines"] for s in sources]) for texts in (second, third)])
        # 정지마다 프레임과 그 프레임의 판이 터미널 재생의 bt와 같다(둘째 정지의 main은 판 1이다).
        self.assertEqual(stacks, expected_stacks)
        self.assertEqual([event["event"] for _, event in events if event["event"] not in ("site",)],
                         ["reloaded", "reloaded", "taskEnd"])

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_editor_replay_applies_revisions_before_the_first_go_and_twice_at_one_stop_rebinding_each(self):
        state = self.key_state()
        root = self.usage_twins()
        app, left, right = (root / "src" / name for name in ("app.sal", "ward/left.sal", "ward/right.sal"))
        first = [path.read_bytes() for path in (app, left, right)]
        ten, twenty = first[1].replace(b"n + n", b"n * 10"), first[1].replace(b"n + n", b"n * 20")
        # 같은 정지(left.sal:5의 첫 통과)에서 판 4가 right.sal 5행을 비우고 판 5가 판 1의 바이트로 되돌린다.
        emptied = first[2].replace(b"    let k: i32 = n + n;\n    k\n", b"    n + n\n\n")
        self.assertNotEqual(emptied, first[2])
        revisions = {2: [first[0], ten, first[2]], 3: [first[0], twenty, first[2]], 4: [first[0], twenty, emptied],
                     5: [first[0], twenty, first[2]]}
        at = self.sequence_of(self.site_order(app), left, 5, 5)
        record, kept = self.source.with_name("early.salrec"), self.source.parent / "kept"
        with self.live_debugger("--record", record, "--keep-sources", kept, program=app, state=state) as (child, prompt):
            for revision in (2, 3):
                left.write_bytes(revisions[revision][1])
                self.assertIn(f"(revision {revision})", prompt("reload"))
            prompt("b 1:5")
            self.assertIn(f"[breakpoint] ward.left::twice at {left}:5:5 (task 1,", prompt("c"))
            for revision in (4, 5):
                right.write_bytes(revisions[revision][2])
                self.assertIn(f"(revision {revision})", prompt("reload"))
            out, err = child.communicate(b"d 1:5\nc\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"20\n2\n40\n4\n"), err)
        info = json.loads(self.recorded("replay", record, "--info", state=state).stdout)
        self.assertEqual([point["sequence"] for point in info["reloads"]], ["0", "0", str(at), str(at)])
        # 터미널 재생은 판 4를 적용할 때(그 판을 알리는 줄 앞에) right.sal 5행의 중단점이 실행할 수 없는 줄이 되었다고 알린다.
        terminal = self.replays(record, kept, "--debug", stdin=b"b 1:5\nb 2:5\nc\nc\nc\nc\nc\n", state=state)
        self.assertEqual((terminal.returncode, terminal.stdout), (0, b"20\n2\n40\n4\n"), terminal.stderr)
        warning = f"breakpoint on {right}:5: line has no executable statement".encode()
        self.assertEqual(re.findall(re.escape(warning) + rb"|\[recorded reload\] revision (\d) applied", terminal.stderr),
                         [b"2", b"3", b"", b"4", b"5"])
        channel, ready, sources = self.editor_replay(record, kept, state=state)
        self.assertEqual((ready["revision"], ready["replayReload"]), (1, 1))
        lines = [source["lines"] for source in sources]
        # 조건 없는 규칙도 bp로 걸면 처리계가 그 판의 줄인지 bound로 알린다. 판을 알릴 때마다 다시 건다.
        channel.send("bp 7 2:5\th\tc")
        self.assertEqual(channel.next(), {"event": "bound", "id": 7, "problem": ""})
        notices, bound, matched = [], [], []

        def hook(event, sites):
            if "recorded" in event:
                notices.append((sites, event))
                channel.send("bp 7 2:5\th\tc")
                bound.append(channel.next())
            if event["event"] == "site" and event.get("source") == 2 and event["line"] == 5:
                channel.send("match")
                matched.append(channel.next()["ids"])
        channel.send("go")
        events = self.follow(channel, hook)
        self.assertEqual(channel.wait(), (0, b"20\n2\n40\n4\n", b""))
        # 첫 go 전의 두 판은 시작하는 go 뒤, 첫 site 전에 recorded {}로 알린다. 같은 정지의 두 판은 그 순번의 정지 뒤 차례로다.
        self.assertEqual([(sites, event["revision"], event["recorded"]) for sites, event in notices],
                         [(0, 2, {}), (0, 3, {}), (at, 4, {"task": 1, "source": 1, "line": 5, "column": 5}),
                          (at, 5, {"task": 1, "source": 1, "line": 5, "column": 5})])
        self.assertEqual(events[0][1]["event"], "reloaded")
        # 판별 소스 표는 시험이 센 그 판의 해시·크기다. 판 4는 right.sal 5행이 실행할 수 없는 줄이다.
        for _, event in notices:
            table = event["sources"]
            expected_lines = [*lines[:2], table[2]["lines"]]
            self.assertEqual(table, self.revision_table(revisions[event["revision"]], expected_lines))
            self.assertEqual(5 in table[2]["lines"], event["revision"] != 4)
        # 판마다 다시 건 규칙의 결과가 터미널의 경고와 같은 순서다(판 4에서만 실행할 수 없는 줄).
        self.assertEqual([b["problem"] for b in bound], ["", "", "line", ""])
        # 판 5의 right::twice 두 호출은 다시 건 규칙에 맞는다.
        self.assertEqual(matched, [[7], [7]])

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_editor_replay_applies_revisions_at_an_unsubscribed_panic_stop_and_in_another_task(self):
        state = self.key_state()
        app = self.linked_tree(self.source.parent / "linked")
        base, right = app.parent / "ward/base.sal", app.parent / "ward/right.sal"
        fixture = self.source.with_name("input.txt")
        fixture.write_bytes(b"synthetic\n")  # 길이 9: right::dose(0)이 right.sal:4:21에서 0으로 나눈다.
        record, kept = self.source.with_name("panic.salrec"), self.source.parent / "kept"
        with self.live_debugger("--record", record, "--keep-sources", kept, "--input", fixture, program=app,
                                state=state) as (child, prompt):
            prompt("panic on")
            self.assertIn(f"[panic] [E_RUNTIME] division ward.right::dose at {right}:4:21", prompt("c"))
            base.write_bytes(base.read_bytes().replace(b"n * 2", b"n * 3"))
            self.assertIn("(revision 2)", prompt("reload"))
            child.communicate(b"c\n", timeout=10)
        (point,) = json.loads(self.recorded("replay", record, "--info", state=state).stdout)["reloads"]
        terminal = self.replays(record, kept, "--input", fixture, state=state)
        self.assertEqual((terminal.returncode, terminal.stdout), (1, b"read 9\n40\n"), terminal.stderr)
        stop = {"task": 1, "source": 3, "line": 4, "column": 21}
        for subscribe in (False, True):
            with self.subTest(subscribe=subscribe):
                channel, _, _ = self.editor_replay(record, kept, "--input", fixture, state=state)
                channel.send(*(["panic on"] if subscribe else []), "go")
                events = self.follow(channel)
                # 패닉 정지도 순번에 든다. 패닉 이벤트를 받지 않아도 그 정지(site 수 + 1번째)에서 판 2를 적용한다.
                kinds = [(sites, event["event"]) for sites, event in events if event["event"] != "site"]
                notice = int(point["sequence"]) - 1
                self.assertEqual(kinds, ([(notice, "panic")] if subscribe else []) + [(notice, "reloaded"), (notice, "taskEnd")])
                if subscribe:
                    self.assertEqual({k: events[-3][1][k] for k in stop}, stop)
                self.assertEqual(events[-2][1]["recorded"], stop)
                self.assertEqual(channel.wait(), (1, terminal.stdout, terminal.stderr))
        # CPU 잡(태스크 4)의 정지에서 적용한 판도 모든 태스크를 합산한 순번의 정지에서 알린다.
        root = self.source.parent / "jobs"
        tiles = root / "work/tiles.sal"
        tiles.parent.mkdir(parents=True)
        tiles.write_text(
            "module work.tiles;\nexport fn tile_total(tile: [i32; 4]) -> i32 {\n    var total: i32 = 0;\n"
            "    for value in tile {\n        total += value;\n    }\n    total\n}\n"
            "export fn adjust(n: i32) -> i32 {\n    n + 1\n}\n")
        main = root / "main.sal"
        main.write_text("module app;\nimport work.tiles;\nexport async fn main() {\n    task::scope(async |s| {\n"
                        "        s.spawn_parallel(tiles::tile_total([1, 2, 3, 4]), task::Priority::Low);\n"
                        "        s.spawn_parallel(tiles::tile_total([10, 20, 30, 40]), task::Priority::High);\n"
                        "        let first = s.join_next().await;\n        let second = s.join_next().await;\n"
                        '        io::println(f"tiles {first}, {second}, adjusted {tiles::adjust(first + second)}");\n'
                        "    }).await;\n}\n")
        record, kept = self.source.with_name("jobs.salrec"), self.source.parent / "jobs kept"
        with self.live_debugger("--record", record, "--keep-sources", kept, program=main, state=state) as (child, prompt):
            prompt("b 1:5 hit 6")
            found = re.search(rf"\[breakpoint\] work.tiles::tile_total at {re.escape(str(tiles))}:5:9 \(task (\d+),", prompt("c"))
            self.assertIsNotNone(found)
            tiles.write_bytes(tiles.read_bytes().replace(b"n + 1\n", b"n + 1000\n"))
            self.assertIn("(revision 2)", prompt("reload"))
            out, err = child.communicate(b"d 1:5\nc\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"tiles 10, 100, adjusted 1110\n"), err)
        (point,) = json.loads(self.recorded("replay", record, "--info", state=state).stdout)["reloads"]
        self.assertGreater(int(found[1]), 1)
        self.assertEqual(point["task"], found[1])
        channel, _, _ = self.editor_replay(record, kept, state=state)
        channel.send("go")
        events = self.follow(channel)
        self.assertEqual(channel.wait(), (0, b"tiles 10, 100, adjusted 1110\n", b""))
        (sites, notice), = [(sites, event) for sites, event in events if "recorded" in event]
        self.assertEqual((sites, notice["recorded"]), (int(point["sequence"]),
                                                       {"task": int(found[1]), "source": 1, "line": 5, "column": 9}))
        before = [event for _, event in events if event["event"] == "site"][sites - 1]
        self.assertEqual((before["task"], before["source"], before["line"], before["column"]), (int(found[1]), 1, 5, 9))

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_editor_replay_refuses_before_the_ready_event_like_the_terminal_replay(self):
        state = self.key_state()
        seal, unseal = self.aead()
        root = self.usage_twins()
        app, left, right = (root / "src" / name for name in ("app.sal", "ward/left.sal", "ward/right.sal"))
        first = [path.read_bytes() for path in (app, left, right)]
        record, kept = self.source.with_name("revised.salrec"), self.source.parent / "kept"
        self.usage_session(root, record, state, kept)
        last = [path.read_bytes() for path in (app, left, right)]
        sealed, store = record.read_bytes(), self.store_of(kept)

        def refused(target, message, *args, directory=kept, where=state):
            # 터미널 재생과 같은 문구·종료 코드이고, 편집기 채널에는 아무 이벤트도 쓰지 않는다(ready 전에 끝난다).
            terminal = self.recorded("replay", target, "--sources-from", directory, *args, "--debug", stdin=b"c\n",
                                     state=where)
            channel = self.editor("replay", target, "--sources-from", directory, *args, "--debug", "--editor", state=where)
            self.assertEqual(channel.wait(), (2, b"", b"salus: " + message + b"\n"), (target.name, args))
            self.assertIsNone(channel.next())
            self.assertEqual((terminal.returncode, terminal.stdout, terminal.stderr), (2, b"", b"salus: " + message + b"\n"))
        partial = self.source.parent / "partial"
        partial.mkdir()
        for name, data in store.items():
            if name != sha_hex(first[1]).decode():
                (partial / name).write_bytes(data)
        refused(record, b"replay source for revision 1, file 1 is neither at its path nor in the --sources-from directory",
                directory=partial)
        tampered = self.source.parent / "tampered"
        shutil.copytree(kept, tampered)
        (tampered / sha_hex(last[2]).decode()).write_bytes(last[2].replace(b"n * 100", b"n * 101"))
        right.write_bytes(first[2])  # 판 3의 right.sal은 저장소에서만 온다.
        refused(record, b"replay source for revision 3, file 2 in the --sources-from directory does not match the recording",
                directory=tampered)
        right.write_bytes(last[2])
        refused(record, b"--sources-from must name a directory", directory=self.source.parent / "missing")
        other = self.source.parent / "other state"
        (other / "salus").mkdir(parents=True, mode=0o700)
        (other / "salus/record.key").write_bytes(bytes(32))
        (other / "salus/record.key").chmod(0o600)
        refused(record, b"recording authentication failed", where=other)
        # 다시 만들 수 없는 판: 판 2의 left.sal 원문을 구문 오류로 바꾸고 이름(해시)을 맞춘 기록이다.
        broken = first[1].replace(b"n + n", b"n +")
        (partial / sha_hex(broken).decode()).write_bytes(broken)
        second = last[1]
        forged = self.source.with_name("forged.salrec")
        sequences = [int(p["sequence"]) for p in json.loads(self.recorded("replay", record, "--info", state=state).stdout)["reloads"]]
        seal(forged, b"SALREC02", record_payload(
            app, first, sources=self.twin_sources(first), flags=4 | 16 | self.SEQUENCED, outcome=self.NO_OUTCOME,
            tail=revision_tail([(1, 1, 1, 5, 5, [first[0], broken, first[2]]), (1, 2, 1, 5, 5, [first[0], broken, last[2]])],
                               sequences)))
        (partial / sha_hex(first[1]).decode()).write_bytes(first[1])
        refused(forged, b"recorded revision 2 cannot be rebuilt: its sources failed checking [E_SYNTAX]", directory=partial)
        # 리로드 뒤 q로 끝난 중단 기록은 편집기에서도 끝난 자리까지 재생한다. 끝난 자리를 담지 않은 같은 모양(이전 판이 쓴
        # 중단 기록)은 ready 전에 다시 기록하라는 문구로 거부한다. 범위 밖: 순번 없는 여러 판 기록, 여러 판이 아닌 기록.
        # 단일 소스(v1)의 여러 판 기록은 이 판부터 같은 방식으로 재생한다(test_single_source_*)
        stopped = self.source.with_name("stopped.salrec")
        left.write_bytes(first[1])
        with self.live_debugger("--record", stopped, program=app, state=state) as (child, prompt):
            prompt("b 1:5")
            prompt("c")
            left.write_bytes(second)
            self.assertIn("(revision 2)", prompt("reload"))
            child.communicate(b"q\n", timeout=10)
        channel, ready, _ = self.editor_replay(stopped, kept, state=state)
        self.assertEqual((ready["replayReload"], ready["replayEnd"]), (1, 1))
        channel.send("ends 1", "go")
        events = [event for _, event in self.follow(channel)]
        self.assertEqual([(e["event"], "recorded" in e, e.get("recordingEnd")) for e in events[-2:]],
                         [("reloaded", True, None), ("site", False, "stop")])
        self.assertEqual((events[-1]["source"], events[-1]["line"], events[-1]["column"]), (1, 5, 5))
        self.assertEqual(channel.wait(), (0, b"", self.reached("site", f"{left}:5:5")))
        _, stopped_plain = unseal(stopped)
        old_stopped = self.source.with_name("old-stopped.salrec")
        at_left = self.sequence_of(self.site_order(app), left, 5, 5)
        seal(old_stopped, b"SALREC02", self.without_end(stopped_plain, self.end_outcome("site", at_left, 1, 1, 1, 5, 5)))
        refused(old_stopped, self.OLD_INTERRUPTED.removeprefix(b"salus: ").removesuffix(b"\n"))
        unsequenced = self.source.with_name("unsequenced.salrec")
        seal(unsequenced, b"SALREC02", record_payload(
            app, first, sources=self.twin_sources(first), flags=4 | 16, outcome=self.NO_OUTCOME,
            tail=revision_tail([(1, 1, 1, 5, 5, [first[0], second, first[2]]), (1, 2, 1, 5, 5, last)])))
        refused(unsequenced, b"this recording does not number the stops of its reloads; record the session again with "
                             b"this salus to replay it with --sources-from")
        plain_record = self.source.with_name("plain.salrec")
        self.assertEqual(self.recorded("run", "--engine", "mir", "--record", plain_record, app, state=state).returncode, 0)
        refused(plain_record, b"--sources-from requires a recording of a linked debug session that reloaded function bodies")
        self.write("module solo;\nfn main() {\n    io::println(1);\n}\n")
        solo = self.source.with_name("solo.salrec")
        with self.live_debugger("--record", solo, state=state) as (child, prompt):
            self.write("module solo;\nfn main() {\n    io::println(2);\n}\n")
            self.assertIn("(revision 2)", prompt("reload"))
            child.communicate(b"c\n", timeout=10)
        # 단일 소스의 여러 판 기록도 이 판부터 판별 원문 저장소로 재생한다. 판 1의 원문이 디스크에도 이 저장소에도 없으면
        # 연결한 프로그램과 같이 판 번호와 FILE_ID만 말하고 효과 전에 끝난다(test_single_source_*).
        refused(solo, b"replay source for revision 1, file 0 is neither at its path nor in the --sources-from directory")
        # AST 엔진은 --debug와 함께 쓸 수 없다(사용법 오류). 편집기 채널에는 쓰지 않는다.
        channel = self.editor("replay", record, "--sources-from", kept, "--engine", "ast", "--debug", "--editor", state=state)
        code, out, err = channel.wait()
        self.assertEqual((code, out), (2, b""))
        self.assertTrue(err.startswith(b"salus: --debug selects the MIR debugger\n"), err)
        self.assertIsNone(channel.next())
        self.assertEqual((record.read_bytes(), self.store_of(kept)), (sealed, store))

    @unittest.skipUnless(os.name == "posix", "editor bridge")
    def test_editor_replay_negotiates_recorded_revisions_and_keeps_the_replay_read_only(self):
        state = self.key_state()
        root = self.usage_twins()
        app = root / "src/app.sal"
        record, kept = self.source.with_name("revised.salrec"), self.source.parent / "kept"
        self.usage_session(root, record, state, kept)
        sealed, store = record.read_bytes(), self.store_of(kept)
        # 소스 목록만 승인하고 판을 협상하지 않은 클라이언트는 판 1의 원문으로 이후 판을 보일 것이므로 효과 전에 끝낸다.
        channel, ready, sources = self.editor_replay(record, kept, state=state, negotiate=False)
        channel.send("sources 1")
        self.assertEqual([channel.next()["event"] for _ in range(3)], ["source"] * 3)
        channel.send("go")
        self.assertEqual(channel.wait(), (2, b"", b"salus: this editor debugger cannot show the recorded revisions of this "
                                                  b"replay; update the Salus extension, or run salus replay --sources-from "
                                                  b"DIR --debug in a terminal\n"))
        self.assertIsNone(channel.next())
        # 소스 목록보다 먼저 보낸 revisions 1은 무시되므로 같은 거부다.
        channel, _, _ = self.editor_replay(record, kept, state=state, negotiate=False)
        channel.send("revisions 1", "sources 1")
        self.assertEqual([channel.next()["event"] for _ in range(3)], ["source"] * 3)
        channel.send("go")
        code, out, err = channel.wait()
        self.assertEqual((code, out), (2, b""))
        self.assertTrue(err.startswith(b"salus: this editor debugger cannot show the recorded revisions"), err)
        # 소스 목록도 승인하지 않은 이전 클라이언트는 3363f6b와 같은 진단 순서대로 E_MODULE_UNSUPPORTED다(종료 코드 1).
        # revisions 1만 보내도 소스 목록 전이므로 같다.
        for commands in ([], ["revisions 1"]):
            channel, _, _ = self.editor_replay(record, kept, state=state, negotiate=False)
            channel.send(*commands, "go")
            code, out, err = channel.wait()
            self.assertEqual((code, out), (1, b""), commands)
            self.assertIn(f"{app}:2:8: [E_MODULE_UNSUPPORTED]".encode(), err)
            self.assertIsNone(channel.next())
        # 협상한 클라이언트의 reload는 이전 읽기 전용 재생과 같은 replay-linked이고 판을 바꾸지 않는다(판을 알린 뒤에도).
        channel, ready, _ = self.editor_replay(record, kept, state=state)
        channel.send("reload " + ready["hash"])
        self.assertEqual(channel.next(), {"event": "reloaded", "status": "replay-linked", "revision": 1,
                                          "hash": ready["hash"], "lines": ready["lines"]})
        replies = []

        def hook(event, sites):
            if "recorded" in event:
                channel.send("reload " + event["hash"])
                replies.append(channel.next())
        channel.send("go")
        notices = [event for _, event in self.follow(channel, hook) if "recorded" in event]
        self.assertEqual(channel.wait(), (0, b"2\n2\n20\n200\n", b""))
        self.assertEqual(replies, [{"event": "reloaded", "status": "replay-linked", "revision": n["revision"],
                                    "hash": n["hash"], "lines": n["lines"]} for n in notices])
        self.assertEqual([n["revision"] for n in notices], [2, 3])
        # 채널을 닫으면 대조 없이 0으로 끝나고 기록·저장소는 그대로다.
        channel, _, _ = self.editor_replay(record, kept, state=state)
        channel.send("go")
        self.assertEqual(channel.next()["event"], "site")
        channel.close()
        self.assertEqual(channel.wait(), (0, b"", b""))
        self.assertEqual((record.read_bytes(), self.store_of(kept)), (sealed, store))

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_editor_replay_serves_commands_after_each_recorded_revision_and_ends_with_zero_when_closed_there(self):
        state = self.key_state()
        root = self.usage_twins()
        app, left, right = (root / "src" / name for name in ("app.sal", "ward/left.sal", "ward/right.sal"))
        first = [path.read_bytes() for path in (app, left, right)]
        nineteen, twenty_three = first[1].replace(b"n + n", b"n * 19"), first[2].replace(b"n + n", b"n * 23")
        record, kept = self.source.with_name("windows.salrec"), self.source.parent / "kept"
        # 첫 go 전에 판 2(left), left.sal:5의 첫 정지에서 판 3(right)을 적용한 기록이다.
        with self.live_debugger("--record", record, "--keep-sources", kept, program=app, state=state) as (child, prompt):
            left.write_bytes(nineteen)
            self.assertIn("(revision 2)", prompt("reload"))
            prompt("b 1:5")
            self.assertIn(f"[breakpoint] ward.left::twice at {left}:5:5", prompt("c"))
            right.write_bytes(twenty_three)
            self.assertIn("(revision 3)", prompt("reload"))
            out, err = child.communicate(b"d 1:5\nc\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"19\n23\n38\n46\n"), err)
        terminal = self.replays(record, kept, state=state)
        self.assertEqual((terminal.returncode, terminal.stdout, terminal.stderr), (0, b"19\n23\n38\n46\n", b""))
        stop = {"task": 1, "source": 1, "line": 5, "column": 5}

        def window(channel, notice):
            """판을 알린 뒤 다음 go까지의 구간이다. 모르는 명령은 무시하고 stack은 빈 목록, bp는 그 판의 규칙, reload는
            replay-linked(그 판의 revision·hash·lines)다."""
            channel.send("eval n", "stack", "bp 4 1:5\th\tcn == 2", "reload " + notice["hash"])
            self.assertEqual([channel.next() for _ in range(3)], [
                {"event": "stack", "frames": []}, {"event": "bound", "id": 4, "problem": ""},
                {"event": "reloaded", "status": "replay-linked", "revision": notice["revision"], "hash": notice["hash"],
                 "lines": notice["lines"]}])
        for closing in ("start", "stop", None):
            with self.subTest(closing=closing):
                channel, _, _ = self.editor_replay(record, kept, state=state)
                channel.send("go")
                notices = []
                while (event := channel.next()) is not None:
                    if "recorded" in event:
                        notices.append(event)
                        window(channel, event)
                        # 그 구간에서 명령 채널을 닫으면 대조 없이 종료 코드 0이다. 그때까지의 프로그램 출력만 남는다.
                        if closing == ("start" if event["recorded"] == {} else "stop"):
                            channel.close()
                            break
                    if event["event"] in ("site", "panic", "data") or "recorded" in event:
                        channel.send("go")
                self.assertIsNone(channel.next() if closing else None)
                code, out, err = channel.wait()
                self.assertEqual([n["recorded"] for n in notices],
                                 {"start": [{}], "stop": [{}, stop], None: [{}, stop]}[closing])
                self.assertEqual((code, out, err), (0, b"" if closing else terminal.stdout, b""))

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_reload_answers_at_once_when_a_source_became_a_fifo_like_when_it_was_deleted(self):
        # 리로드 후보는 정규 파일만 기다리지 않고 읽는다. 작성자 없는 FIFO는 읽을 수 없는 파일과 같으므로, 터미널과 편집기
        # 모두 같은 세션에서 그 파일을 지운 경우와 같은 답을 곧바로 낸다. 차단 읽기라면 작성자가 올 때까지 답하지 않는다.
        import time
        root = self.usage_twins()
        app, left, right = (root / "src" / name for name in ("app.sal", "ward/left.sal", "ward/right.sal"))
        self.write("module solo;\nfn main() {\n    io::println(1);\n}\n")
        state = self.source.parent / "private state"
        originals = {path: path.read_bytes() for path in (left, self.source)}

        def replace(path, kind):
            path.unlink()
            if kind == "fifo":
                os.mkfifo(path)

        def restore(path):
            path.unlink(missing_ok=True)
            path.write_bytes(originals[path])

        def terminal(program, target, commands, kind):
            with self.live_debugger(program=program) as (child, prompt):
                for command in commands:
                    prompt(command)
                replace(target, kind)
                asked = time.monotonic()
                answer = prompt("reload")
                waited = time.monotonic() - asked
                child.communicate(b"q\n", timeout=10)
            restore(target)
            return answer.splitlines()[0], waited

        def editor(program, target, kind):
            channel = self.editor("debug", "--editor", program, state=state)
            ready = channel.next()
            linked = "linkedSources" in ready
            if linked:
                channel.send("sources 1", "revisions 1")
                for _ in range(ready["linkedSources"]): channel.next()
            channel.send("go")
            channel.drive(lambda e: e["event"] == "site" and e.get("source", 1) == 1 and e["line"] == (5 if linked else 3))
            replace(target, kind)
            # 연결한 프로그램의 편집기는 읽지 못한 파일을 '!'로 센 식별값을 보낸다(어댑터의 linkedDigest). 단일 소스의 처리계는
            # 원문을 읽지 못하면 식별값을 대조하기 전에 unreadable이므로 원래 바이트의 해시를 보낸다.
            texts = [app.read_bytes(), None, right.read_bytes()]
            digest = (sha_hex(b"salus-linked-sources-v1\n" + b"".join(
                b"!" if text is None else str(len(text)).encode() + b":" + text for text in texts)) if linked
                else sha_hex(originals[self.source])).decode()
            channel.send("reload " + digest)
            asked = time.monotonic()
            channel.next(timeout=3)
            waited, reply = time.monotonic() - asked, channel.raw[-1]
            channel.close()
            self.assertEqual(channel.wait()[0], 0)
            restore(target)
            return reply, waited
        for label, program, target, commands, expected in (
                ("linked", app, left, ["b 1:5", "c"], f"edited source failed checking [E_MODULE_NOT_FOUND] at {app}:2:8"),
                ("single", self.source, self.source, [], "cannot read the edited source")):
            with self.subTest(label):
                deleted, fifo = (terminal(program, target, commands, kind) for kind in ("deleted", "fifo"))
                self.assertLess(fifo[1], 2, fifo)
                self.assertEqual((fifo[0], deleted[0]), (expected, expected))
                deleted, fifo = (editor(program, target, kind) for kind in ("deleted", "fifo"))
                self.assertLess(fifo[1], 2, fifo)
                self.assertEqual(fifo[0], deleted[0])
                self.assertIn(b'"status":"compile"' if label == "linked" else b'"status":"unreadable"', fifo[0])

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_editor_replay_applies_an_independently_written_revision_at_its_numbered_pass_of_a_loop(self):
        state = self.key_state()
        seal, _ = self.aead()
        root = self.source.parent / "loop"
        (root / "ward").mkdir(parents=True)
        app = root / "app.sal"
        app.write_text(self.LOOP_APP)
        step = root / "ward/step.sal"
        step.write_text(self.LOOP_STEP)
        order = self.site_order(app)
        texts = [app.read_bytes(), self.LOOP_STEP.encode()]
        edited = [texts[0], self.LOOP_STEP.replace("n * 2", "n * 10").encode()]
        kept = self.source.parent / "kept"
        kept.mkdir()
        for text in (*texts, edited[1]):
            (kept / sha_hex(text).decode()).write_bytes(text)
        sources = [(b"", sha_hex(texts[0])), (b"ward.step", sha_hex(texts[1]))]
        # 기록 없이 평문을 직접 쓴다: 셋째 통과(i = 2)의 step.sal:4:5에서 판 2를 게시한 기록이다.
        at = self.sequence_of(order, step, 4, 5, 3)
        record = self.source.with_name("forged.salrec")
        seal(record, b"SALREC02", record_payload(app, texts, sources=sources, flags=4 | 16 | self.SEQUENCED,
                                                 outcome=self.NO_OUTCOME,
                                                 tail=revision_tail([(1, 1, 1, 4, 5, edited)], [at])))
        terminal = self.replays(record, kept, state=state)
        self.assertEqual((terminal.returncode, terminal.stdout, terminal.stderr), (0, b"0\n2\n4\n30\n", b""))
        channel, _, _ = self.editor_replay(record, kept, state=state)
        channel.send("go")
        events = self.follow(channel)
        self.assertEqual(channel.wait(), (0, terminal.stdout, b""))
        (sites, notice), = [(sites, event) for sites, event in events if "recorded" in event]
        self.assertEqual((sites, notice["recorded"], notice["revision"]), (at, {"task": 1, "source": 1, "line": 4, "column": 5}, 2))
        self.assertEqual(order[at - 1], (str(step), 4, 5))
        # 순번이 그 자리와 맞지 않으면 그 정지 뒤에 끝나며(종료 코드 2), 판을 알리지 않는다.
        seal(record, b"SALREC02", record_payload(app, texts, sources=sources, flags=4 | 16 | self.SEQUENCED,
                                                 outcome=self.NO_OUTCOME,
                                                 tail=revision_tail([(1, 1, 1, 4, 5, edited)], [at + 1])))
        channel, _, _ = self.editor_replay(record, kept, state=state)
        channel.send("go")
        events = self.follow(channel)
        code, out, err = channel.wait()
        self.assertEqual((code, err), (2, b"salus: replay reached the stop of recorded revision 2 at a different place than "
                                          b"the recording\n"))
        self.assertEqual(out, b"0\n2\n4\n")  # 갈라진 정지 앞의 출력 전부다.
        self.assertFalse(any("recorded" in event for _, event in events))
        self.assertEqual(sum(event["event"] == "site" for _, event in events), at + 1)

    @unittest.skipUnless(os.name == "posix", "editor bridge")
    def test_editor_channel_bytes_match_the_parent_cli_outside_revised_replays(self):
        baseline = self.editor_replay_baseline()
        if not baseline:
            self.skipTest("SALUS_BASELINE_EDITOR_REVISION_REPLAY_COMPILER is not set")
        state = self.key_state()
        root = self.usage_twins()
        app, left = root / "src/app.sal", root / "src/ward/left.sal"
        first = left.read_bytes()
        complete = self.source.with_name("complete.salrec")
        self.assertEqual(self.recorded("run", "--engine", "mir", "--record", complete, app, state=state).returncode, 0)
        self.write("module solo;\nfn pick() -> i32 {\n    let n: i32 = 1;\n    n\n}\nfn main() {\n    io::println(pick());\n"
                   "    io::println(pick());\n}\n")
        solo = self.source.read_bytes()

        def session(tool, args, edit=None, negotiate=True):
            """같은 명령을 보내는 편집기 세션의 (이벤트 줄 바이트, 종료 코드, 표준 출력, 표준 오류)다. 정지마다 stack·match를
            묻고, edit가 있으면 left.sal:5(또는 단일 소스 4행)의 첫 정지에서 파일을 고쳐 reload한다."""
            left.write_bytes(first)
            self.source.write_bytes(solo)
            channel = self.editor(*args, state=state, binary=tool)
            ready = channel.next()
            linked = "linkedSources" in ready
            if negotiate and linked:
                channel.send("sources 1", "revisions 1")
                for _ in range(ready["linkedSources"]): channel.next()
            channel.send("bp 1 " + ("1:5" if linked else "4") + "\th\tc", "panic on")
            channel.next()
            channel.send("go")
            edited = False
            while (event := channel.next()) is not None:
                if event["event"] != "site": continue
                channel.send("stack", "match")
                channel.next()
                channel.next()
                if edit and not edited and event["line"] == (5 if linked else 4) and event.get("source", 1) == 1:
                    edited = True
                    target, text = edit
                    target.write_bytes(text)
                    texts = [app.read_bytes(), left.read_bytes(), (root / "src/ward/right.sal").read_bytes()]
                    channel.send("reload " + (linked_digest(texts) if linked else sha_hex(text)).decode())
                    channel.next()
                channel.send("go")
            code, out, err = channel.wait()
            return channel.raw, code, out, err
        serial = itertools.count()
        record = lambda: self.source.with_name(f"record-{next(serial)}.salrec")  # noqa: E731
        cases = {
            "replay": lambda tool: (["replay", complete, "--debug", "--editor"], None),
            "replay-old-client": lambda tool: (["replay", complete, "--debug", "--editor"], None),
            "debug": lambda tool: (["debug", "--editor", app], (left, first.replace(b"n + n", b"n * 10"))),
            "record": lambda tool: (["debug", "--editor", "--record", record(), "--keep-sources",
                                     self.source.parent / f"kept-{next(serial)}", app],
                                    (left, first.replace(b"n + n", b"n * 10"))),
            "solo": lambda tool: (["debug", "--editor", self.source],
                                  (self.source, solo.replace(b"= 1;", b"= 7;"))),
            "solo-record": lambda tool: (["debug", "--editor", "--record", record(), self.source],
                                         (self.source, solo.replace(b"= 1;", b"= 7;")))}
        for name, make in cases.items():
            with self.subTest(case=name):
                results = []
                for tool in (baseline, BINARY):
                    args, edit = make(tool)
                    results.append(session(tool, args, edit, negotiate=name != "replay-old-client"))
                self.assertEqual(results[1], results[0])
                self.assertGreaterEqual(len(results[1][0]), 1 if name == "replay-old-client" else 4)
        left.write_bytes(first)
        # 직전 판 CLI는 여러 판 기록의 편집기 재생을 ready 전에 거부한다(새 확장과 이전 CLI의 조합이 끝나는 자리).
        revised, kept = self.source.with_name("revised.salrec"), self.source.parent / "revised kept"
        self.usage_session(root, revised, state, kept)
        old = self.editor("replay", revised, "--sources-from", kept, "--debug", "--editor", state=state, binary=baseline)
        self.assertEqual(old.wait(), (2, b"", b"salus: replay --debug --editor cannot replay a reloaded recording yet; "
                                             b"use replay --debug in a terminal\n"))
        self.assertIsNone(old.next())
        # 터미널 재생(디버거 없음·디버거, 첫 go 전에 적용한 판 포함)의 출력·종료 코드는 직전 판 CLI와 바이트가 같다.
        early, early_kept = self.source.with_name("early.salrec"), self.source.parent / "early kept"
        left.write_bytes(first)
        (root / "src/ward/right.sal").write_text(self.USAGE_TWIN.format("right"))
        with self.live_debugger("--record", early, "--keep-sources", early_kept, program=app, state=state) as (child, prompt):
            left.write_bytes(first.replace(b"n + n", b"n * 10"))
            self.assertIn("(revision 2)", prompt("reload"))
            child.communicate(b"c\n", timeout=10)
        left.write_bytes(first)
        runs = [(revised, kept, [], b""), (revised, kept, ["--debug"], b"b 1:5\nc\nbt\nlocals\nreload\nc\nbt\nc\n"),
                (revised, kept, ["--debug"], b"b 1:5\nc\nq\n"), (revised, kept, ["--trace-result"], b""),
                (early, early_kept, ["--debug"], b"b 1:5\nc\nc\nc\n"), (early, early_kept, [], b""),
                (complete, None, ["--debug"], b"b 1:5\nc\nbt\nc\nc\n"), (complete, None, [], b"")]
        for target, directory, args, stdin in runs:
            with self.subTest(record=target.name, args=args, commands=stdin):
                extra = ["--sources-from", directory] if directory else []
                new, old = (self.old(tool, "replay", target, *extra, *args, stdin=stdin, state=state)
                            for tool in (BINARY, baseline))
                self.assertEqual((new.returncode, new.stdout, new.stderr), (old.returncode, old.stdout, old.stderr))
                self.assertEqual(new.returncode, 0, new.stderr)

    # ----- 중단 기록을 끝난 자리까지 재생하기 ------------------------------------------------------------------------
    # 이 판의 v2 중단 기록은 결과 대신 끝난 자리(결과 바이트 3)를 담고, replay는 그 자리까지만 실행한다. 기대한 순번은 공개
    # 디버거의 단계 실행(site_order)에서, 위치는 소스 텍스트에서 따로 센다.

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_interrupted_replay_reaches_the_recorded_stop_in_every_frontend_and_runs_no_further(self):
        state = self.key_state()
        app = self.linked_tree(self.source.parent / "linked")
        fixture = self.source.with_name("input.txt")
        fixture.write_bytes(b"synthetic-long\nunused tail")
        at_main = self.sequence_of(self.site_order(app, "--input", fixture), app, 10, 5)
        record = self.source.with_name("stopped.salrec")
        session = self.recorded("debug", "--record", record, "--embed-input", "--input", fixture, app,
                                stdin=b"b 0:10\nc\nq\n", state=state)
        self.assertEqual((session.returncode, session.stdout), (0, b"read 14\n"), session.stderr)
        self.assertEqual(json.loads(self.recorded("replay", record, "--info", state=state).stdout)["end"],
                         self.end_info("site", at_main, 1, 1, 0, 10, 5))
        line = self.reached("site", f"{app}:10:5")
        # 무음 재생은 기록 세션의 프로그램 표준 출력과 바이트가 같고, 그 자리에서 더 실행하지 않고 한 줄을 쓴 뒤 0이다.
        silent = self.recorded("replay", record, state=state)
        self.assertEqual((silent.returncode, silent.stdout, silent.stderr), (0, session.stdout, b"audit:read 14\n" + line))
        # 터미널 디버거는 끝난 자리에서 스택·지역·감시를 보이고 진행 명령(c·s·n·o)을 거부한다. reload는 기존 문구다.
        for ending in (b"q\n", b""):
            with self.subTest(terminal=ending):
                debugged = self.recorded("replay", record, "--debug", state=state,
                                         stdin=b"c\nbt\nlocals\nwatch size\nwatch\nc\ns\nn\no\nreload\n" + ending)
                text = debugged.stderr.replace(b"(salus) ", b"").decode()
                self.assertEqual((debugged.returncode, debugged.stdout), (0, b"read 14\n"), text)
                self.assertIn(f"[end of recording] main at {app}:10:5 (task 1, frame 1)\n#0 main at {app}:10:5 (frame 1)\n"
                              "  line: str = <masked>\n  size: i32 = 14\n", text)
                self.assertIn("watch needs a visible AtomicI32 in the stopped frame\nno data breakpoints\n", text)
                self.assertEqual(text.count(self.PAST_END.decode()), 4)
                self.assertIn("this replay debugs the recorded linked files as a fixed, read-only snapshot", text)
                self.assertTrue(text.endswith("[session ended; program stopped]\n"), text)
                self.assertNotIn("reached the end", text)

        def opened(*commands):
            channel = self.editor("replay", record, "--debug", "--editor", state=state)
            ready = channel.next()
            channel.send(*commands)
            if "sources 1" in commands:
                self.assertEqual([channel.next()["event"] for _ in range(4)], ["source"] * 4)
            channel.send("go")
            return channel, ready
        # 끝난 자리를 협상한 편집기(ends 1)는 그 정지를 같은 site 이벤트에 "recordingEnd":"stop"을 붙여 받고 그 자리에서
        # 스택을 본다. 그 정지의 go는 한 줄을 쓰고 0, 명령 채널의 EOF는 이전처럼 아무것도 쓰지 않고 0이다.
        channel, ready = opened("sources 1", "ends 1")
        self.assertEqual((ready["linkedSources"], ready["replayEnd"], "replayReload" in ready), (4, 1, False))
        last = channel.drive(lambda e: "recordingEnd" in e)
        self.assertEqual({k: last[k] for k in ("event", "task", "source", "line", "column", "lineEntry", "recordingEnd")},
                         {"event": "site", "task": 1, "source": 0, "line": 10, "column": 5, "lineEntry": True,
                          "recordingEnd": "stop"})
        self.assertEqual(sum("recordingEnd" in e for e in channel.seen), 1)
        channel.send("stack")
        frames = channel.next()["frames"]
        self.assertEqual([(f["name"], f["source"], f["line"]) for f in frames], [("main", 0, 10)])
        self.assertIn({"name": "size", "type": "i32", "value": "14"}, frames[0]["locals"])
        channel.send("go")
        self.assertIsNone(channel.next())
        self.assertEqual(channel.wait(), (0, b"read 14\n", b"audit:read 14\n" + line))
        negotiated = channel.raw
        channel, _ = opened("sources 1", "ends 1")
        channel.drive(lambda e: "recordingEnd" in e)
        channel.close()
        self.assertEqual(channel.wait(), (0, b"read 14\n", b"audit:read 14\n"))
        # 협상하지 않은 클라이언트(확장 0.34.0)는 끝난 자리 표시 없는 같은 이벤트를 받는다. 소스 목록보다 먼저 보낸 ends 1은
        # 무시한다. 그 정지에서 go를 보내도 프로그램을 더 실행하지 않고 같은 한 줄과 0으로 끝난다.
        for commands in (("sources 1",), ("ends 1", "sources 1")):
            with self.subTest(editor=commands):
                channel, _ = opened(*commands)
                self.assertIsNone(channel.drive())
                self.assertEqual(channel.wait(), (0, b"read 14\n", b"audit:read 14\n" + line))
                self.assertEqual(channel.raw, [raw.replace(b',"recordingEnd":"stop"', b"") for raw in negotiated[:-1]])
        # 소스 목록도 승인하지 않은 클라이언트는 이전과 같이 프로그램 효과 전에 E_MODULE_UNSUPPORTED다.
        channel, _ = opened()
        code, out, err = channel.wait()
        self.assertEqual((code, out), (1, b""))
        self.assertTrue(err.startswith(os.fsencode(f"{app}:2:8: [E_MODULE_UNSUPPORTED]")), err)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_interrupted_replay_of_a_session_ended_before_the_start_applies_its_revisions_and_never_starts(self):
        state = self.key_state()
        _, unseal = self.aead()
        app = self.linked_tree(self.source.parent / "linked")
        record = self.source.with_name("before.salrec")
        self.assertEqual(self.recorded("debug", "--record", record, app, stdin=b"q\n", state=state).returncode, 0)
        line = self.reached("start")
        for commands, events in ((("sources 1", "ends 1"), [{"event": "recordingEnd", "at": "start"}]),
                                 (("sources 1",), [])):
            with self.subTest(editor=commands):
                channel = self.editor("replay", record, "--debug", "--editor", state=state)
                self.assertEqual(channel.next()["replayEnd"], 1)
                channel.send(*commands)
                self.assertEqual([channel.next()["event"] for _ in range(4)], ["source"] * 4)
                channel.send("go")
                while channel.next() is not None:
                    pass
                self.assertEqual(channel.wait(), (0, b"", line))
                self.assertEqual(channel.seen[5:], events)
        # 첫 go 전에 리로드한 뒤 끝낸 여러 판 기록은 그 판을 적용한 뒤 프로그램을 시작하지 않는다.
        root = self.usage_twins()
        app, left = root / "src/app.sal", root / "src/ward/left.sal"
        first = self.twin_texts(root)
        edited = first[1].replace(b"n + n", b"n * 10")
        early, kept = self.source.with_name("early.salrec"), self.source.parent / "early-kept"
        with self.live_debugger("--record", early, "--keep-sources", kept, program=root / "twins.salproj",
                                state=state) as (child, prompt):
            left.write_bytes(edited)
            self.assertIn("(revision 2)", prompt("reload"))
            out, err = child.communicate(b"q\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b""), err)
        self.assertTrue(err.endswith(b"[session ended]\n"), err)
        self.assertEqual(unseal(early)[1], record_payload(
            app, first, sources=self.twin_sources(first), flags=4 | 16 | 32 | self.SEQUENCED, outcome=self.end_outcome("start"),
            tail=revision_tail([(0, 1, 0, 0, 0, [first[0], edited, first[2]])], [0])))
        self.revised_info(early, state, events=0, interrupted=True, sourcesFrom=True, reloads=[
            {"task": "0", "revision": 1, "source": 0, "line": 0, "column": 0, "changed": [1], "sequence": "0"}],
            end=self.end_info("start"))
        left.write_bytes(first[1])
        silent = self.replays(early, kept, state=state)
        self.assertEqual((silent.returncode, silent.stdout, silent.stderr), (0, b"", line))
        # 첫 go 전에 리로드한 여러 판 중단 기록의 --engine ast도 중단 기록의 문구다(효과 전, 종료 코드 2).
        ast = self.replays(early, kept, "--engine", "ast", state=state)
        self.assertEqual((ast.returncode, ast.stdout, ast.stderr),
                         (2, b"", b"salus: an interrupted recording replays only with the MIR engine\n"))
        debugged = self.replays(early, kept, "--debug", stdin=b"c\nbt\nq\n", state=state)
        text = debugged.stderr.replace(b"(salus) ", b"").decode()
        self.assertEqual((debugged.returncode, debugged.stdout), (0, b""), text)
        self.assertTrue(text.startswith("[recorded reload] revision 2 applied before the program started\nSalus debugger: "), text)
        self.assertIn("[end of recording] the session ended before the program started\n" + self.PAST_END.decode() +
                      "the program is not running\n[session ended]\n", text)
        channel, _, _ = self.editor_replay(early, kept, state=state)
        channel.send("ends 1", "go")
        events = [event for _, event in self.follow(channel)]
        self.assertEqual([(e["event"], e.get("recorded"), e.get("at")) for e in events],
                         [("reloaded", {}, None), ("recordingEnd", None, "start")])
        self.assertEqual(channel.wait(), (0, b"", line))

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_interrupted_replay_of_tasks_stops_at_a_data_change_and_checks_events_left_by_unwinding(self):
        state = self.key_state()
        seal, unseal = self.aead()
        root = self.modules({"care/counter.sal": "module care.counter;\nfn increment(cell: AtomicI32) {\n"
                             "    let previous = cell.load();\n    cell.store(previous + 1);\n}\n"
                             "export async fn update(cell: AtomicI32) {\n    increment(cell);\n}\n",
                             "care/nap.sal": "module care.nap;\nexport async fn nap(n: i32) {\n    time::sleep_until(5).await;\n"
                             "    io::println(n);\n}\n"})
        counter = root / "care/counter.sal"
        self.write("module race;\nimport care.counter;\nexport async fn main() -> i32 {\n    let cell = AtomicI32::new(0);\n"
                   "    task::scope(async |s| {\n        s.spawn(counter::update(cell));\n        s.spawn(counter::update(cell));\n"
                   "    }).await;\n    io::println(cell.load());\n    cell.load()\n}\n")
        # 다른 태스크(2)가 감시한 셀을 바꾼 정지에서 끝냈다. 재생은 감시·중단점 없이도 그 데이터 변경에서 끝난다.
        record = root / "data.salrec"
        session = self.recorded("debug", "--record", record, "--schedule", "sender-first", self.source, state=state,
                                stdin=b"b 1:3\nc\nwatch cell\nc\nq\n")
        self.assertEqual(session.returncode, 0, session.stderr)
        found = re.search(rb"\[data breakpoint\] cell \(#(\d+)\) 0 -> 1 care\.counter::increment at .+?:4:(\d+) \(task (\d+)",
                          session.stderr)
        cell, column, task = (int(found[i]) for i in (1, 2, 3))
        end = json.loads(self.recorded("replay", record, "--info", state=state).stdout)["end"]
        self.assertEqual({k: end[k] for k in ("kind", "task", "source", "line", "column")},
                         {"kind": "data", "task": str(task), "source": 1, "line": 4, "column": column})
        line = self.reached("data", f"{counter}:4:{column}", task)
        silent = self.recorded("replay", record, state=state)
        self.assertEqual((silent.returncode, silent.stdout, silent.stderr), (0, b"", line))
        debugged = self.recorded("replay", record, "--debug", stdin=b"c\nc\nq\n", state=state)
        self.assertIn(os.fsencode(f"[end of recording] [data change] (#{cell}) 0 -> 1 care.counter::increment at "
                                  f"{counter}:4:{column} (task {task}, frame "), debugged.stderr)
        self.assertEqual((debugged.returncode, debugged.stderr.count(self.PAST_END)), (0, 1))
        for commands, marked in ((("sources 1", "ends 1"), True), (("sources 1",), False)):
            with self.subTest(editor=commands):
                channel = self.editor("replay", record, "--debug", "--editor", state=state)
                channel.next()
                channel.send(*commands)
                [channel.next() for _ in range(2)]
                channel.send("go")
                # 감시하지 않은 셀이어도 협상한 클라이언트에는 그 데이터 변경을 끝난 자리로 보낸다.
                last = channel.drive(lambda e: e["event"] == "data")
                if marked:
                    self.assertEqual({k: last[k] for k in ("task", "source", "line", "column", "cell", "previous", "value",
                                                           "recordingEnd")},
                                     {"task": task, "source": 1, "line": 4, "column": column, "cell": cell, "previous": 0,
                                      "value": 1, "recordingEnd": "stop"})
                    channel.send("go")
                else:
                    self.assertIsNone(last)
                self.assertEqual(channel.wait(), (0, b"", line))
        # 시작한 태스크 셋이 잠든 채 남은 정지에서 끝내면 세션을 끝낸 뒤의 되감기가 디스패치 사건 둘을 더 남긴다. 끝난 자리의
        # 사건 수(3)는 그 앞까지이고, 재생은 끝난 자리에서 그 수를, 되감기 뒤에 남은 사건이 없는지를 따로 본다.
        self.write("module naps;\nimport care.nap;\nexport async fn main() {\n    task::scope(async |s| {\n"
                   "        s.spawn(nap::nap(1));\n        s.spawn(nap::nap(2));\n        s.spawn(nap::nap(3));\n"
                   "        time::sleep_until(1).await;\n        io::println(\"woke\");\n    }).await;\n}\n")
        naps = root / "naps.salrec"
        session = self.recorded("debug", "--record", naps, self.source, stdin=b"b 0:9\nc\nq\n", state=state)
        self.assertEqual((session.returncode, session.stdout), (0, b""), session.stderr)
        _, plain = unseal(naps)
        end = plain.index(b"\x03\x01")
        self.assertEqual(struct.unpack_from("<QQIIIII", plain, end + 2)[2:], (1, 0, 9, 9, 3))
        recorded = struct.unpack_from("<I", plain, end + 38)[0]
        self.assertEqual(recorded, 5)
        line = self.reached("site", f"{self.source}:9:9")
        silent = self.recorded("replay", naps, state=state)
        self.assertEqual((silent.returncode, silent.stdout, silent.stderr), (0, b"", line))
        debugged = self.recorded("replay", naps, "--debug", stdin=b"c\nbt\nq\n", state=state)
        self.assertEqual(debugged.returncode, 0, debugged.stderr)
        self.assertTrue(debugged.stderr.endswith(b"[session ended; program stopped]\n"), debugged.stderr)
        events = plain[end + 42:end + 42 + 17 * recorded]

        def forged(name, end_events, tape):
            target = root / f"{name}.salrec"
            fields = plain[end + 2:end + 34] + struct.pack("<I", end_events)
            seal(target, b"SALREC02", plain[:end + 2] + fields + struct.pack("<I", len(tape) // 17) + tape +
                 plain[end + 42 + 17 * recorded:])
            return target
        # 끝난 자리의 사건 수가 다르면 그 자리에서, 되감기 뒤에 사건이 남으면 끝에서 불일치다(한 줄을 쓰지 않는다).
        before = self.recorded("replay", forged("before", 2, events), state=state)
        self.assertEqual((before.returncode, before.stdout, before.stderr),
                         (2, b"", b"salus: Schedule replay mismatch: the scheduling events before the end of the "
                                  b"interrupted recording differ from the recording.\n"))
        after = self.recorded("replay", forged("after", 3, events + struct.pack("<BQQ", 1, 9, 0)), state=state)
        self.assertEqual((after.returncode, after.stdout, after.stderr),
                         (2, b"", b"salus: Schedule replay unfinished: recorded events remain unconsumed.\n"))

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_interrupted_replay_of_a_session_waiting_for_input_stops_in_that_read_in_every_frontend(self):
        state = self.key_state()
        entry, _, _ = self.waiting_tree(True)
        _, info, line = self.waiting_end(entry)
        column = info["column"]
        target = entry.parent / "waiting.salrec"
        channel = self.waiting_session(entry, target, state)
        channel.feed(b"ha")
        channel.drained()
        channel.close()
        self.assertEqual(channel.wait(), (0, b"waiting\n", b""))
        self.assertEqual(json.loads(self.recorded("replay", target, "--info", state=state).stdout)["end"], info)
        silent = self.recorded("replay", target, state=state)
        self.assertEqual((silent.returncode, silent.stdout, silent.stderr), (0, b"waiting\n", line))
        # 터미널은 그 읽기 명령의 위치에 멈춘다. 그 프레임의 스택이 보이고 진행 명령은 거부한다.
        debugged = self.recorded("replay", target, "--debug", stdin=b"c\nbt\nn\nq\n", state=state)
        text = debugged.stderr.replace(b"(salus) ", b"").decode()
        self.assertEqual((debugged.returncode, debugged.stdout), (0, b"waiting\n"), text)
        self.assertIn(f"[end of recording] [waiting for input] main at {entry}:5:{column} (task 1, frame 1)\n"
                      f"#0 main at {entry}:5:{column} (frame 1)\n" + self.PAST_END.decode(), text)
        # 협상한 편집기는 그 읽기 위치의 site 이벤트(lineEntry false)에 "recordingEnd":"input"을 받는다.
        for commands, marked in ((("sources 1", "ends 1"), True), (("sources 1",), False)):
            with self.subTest(editor=commands):
                channel = self.editor("replay", target, "--debug", "--editor", state=state)
                channel.next()
                channel.send(*commands)
                [channel.next() for _ in range(2)]
                channel.send("go")
                last = channel.drive(lambda e: "recordingEnd" in e)
                if marked:
                    self.assertEqual({k: last[k] for k in ("event", "source", "line", "column", "lineEntry", "recordingEnd")},
                                     {"event": "site", "source": 0, "line": 5, "column": column, "lineEntry": False,
                                      "recordingEnd": "input"})
                    channel.send("stack")
                    self.assertEqual([(f["name"], f["line"], f["column"]) for f in channel.next()["frames"]],
                                     [("main", 5, column)])
                    channel.send("go")
                    self.assertIsNone(channel.next())
                else:
                    self.assertIsNone(last)
                    self.assertEqual([e["line"] for e in channel.seen if e["event"] == "site"], [4, 5])
                self.assertEqual(channel.wait(), (0, b"waiting\n", line))

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_interrupted_revised_replay_applies_revisions_up_to_its_end_and_those_of_the_end_stop_first(self):
        state = self.key_state()
        _, unseal = self.aead()
        root = self.usage_twins()
        app, left = root / "src/app.sal", root / "src/ward/left.sal"
        first = self.twin_texts(root)
        edited = first[1].replace(b"n + n", b"n * 10")
        order = self.site_order(app)
        at_first, at_second = (self.sequence_of(order, left, 5, 5, visit) for visit in (1, 2))
        line = self.reached("site", f"{left}:5:5")
        # later: 첫 정지에서 판 2를 적용하고 둘째 정지에서 끝냈다. same: 둘째 정지에서 판 2를 적용하고 그 자리에서 끝냈다.
        sessions = {"later": (at_first, 2, 20), "same": (at_second, 1, 4)}
        for name, (reloaded_at, revision, k) in sessions.items():
            with self.subTest(name):
                left.write_bytes(first[1])
                record, kept = self.source.with_name(f"{name}.salrec"), self.source.parent / f"{name}-kept"
                with self.live_debugger("--record", record, "--keep-sources", kept, program=root / "twins.salproj",
                                        state=state) as (child, prompt):
                    prompt("b 1:5")
                    prompt("c")
                    if name == "later":
                        left.write_bytes(edited)
                        self.assertIn("(revision 2)", prompt("reload"))
                    prompt("c")
                    if name == "same":
                        left.write_bytes(edited)
                        self.assertIn("(revision 2)", prompt("reload"))
                    out, err = child.communicate(b"q\n", timeout=10)
                self.assertEqual((child.returncode, out), (0, b"2\n2\n"), err)
                frame = 1  # 리로드한 정지의 프레임(첫·둘째 left::twice 호출)은 어느 경우든 판 1에서 시작했다.
                self.assertEqual(unseal(record)[1], record_payload(
                    app, first, sources=self.twin_sources(first), flags=4 | 16 | 32 | self.SEQUENCED,
                    outcome=self.end_outcome("site", at_second, 1, revision, 1, 5, 5),
                    tail=revision_tail([(1, 1, 1, 5, 5, [first[0], edited, first[2]])], [reloaded_at])))
                self.revised_info(record, state, events=0, interrupted=True, sourcesFrom=True, reloads=[
                    {"task": "1", "revision": frame, "source": 1, "line": 5, "column": 5, "changed": [1],
                     "sequence": str(reloaded_at)}], end=self.end_info("site", at_second, 1, revision, 1, 5, 5))
                silent = self.replays(record, kept, state=state)
                self.assertEqual((silent.returncode, silent.stdout, silent.stderr), (0, b"2\n2\n", line))
                # 끝난 정지에서 적용한 판은 끝을 알리기 전에 적용하므로 그 자리의 상태는 기록 세션이 마지막에 본 것과 같다.
                debugged = self.replays(record, kept, "--debug", stdin=b"c\nbt\nlocals\nq\n", state=state)
                text = debugged.stderr.replace(b"(salus) ", b"").decode()
                self.assertEqual((debugged.returncode, debugged.stdout), (0, b"2\n2\n"), text)
                applied = f"[recorded reload] revision 2 applied at {left}:5:5 (task 1)\n"
                ended = f"[end of recording] ward.left::twice at {left}:5:5 (task 1, frame "
                self.assertLess(text.index(applied), text.index(ended))
                self.assertIn(f"  n: i32 = 2\n  k: i32 = {k}\n", text)
                self.assertEqual(self.backtraces(debugged.stderr)[0][0][5], None if name == "later" else 1)
                # 협상한 편집기는 기록한 판(reloaded의 recorded)을 끝난 자리 이벤트보다 먼저 받는다. 판을 협상하지 않으면 시작하는
                # go에서 이전과 같이 거부한다.
                channel, _, _ = self.editor_replay(record, kept, state=state)
                channel.send("ends 1", "go")
                events = [event for _, event in self.follow(channel)]
                kinds = [(e["event"], "recorded" in e, e.get("recordingEnd")) for e in events if e["event"] != "site" or "recordingEnd" in e]
                self.assertEqual(kinds, [("reloaded", True, None), ("site", False, "stop")])
                self.assertEqual(events[-1].get("revision"), 1 if name == "same" else 2)
                self.assertEqual(channel.wait(), (0, b"2\n2\n", line))
                channel, _, _ = self.editor_replay(record, kept, state=state, negotiate=False)
                channel.send("sources 1")
                [channel.next() for _ in range(3)]
                channel.send("go")
                code, out, err = channel.wait()
                self.assertEqual((code, out), (2, b""))
                self.assertIn(b"cannot show the recorded revisions of this replay", err)
                refused = self.recorded("replay", record, state=state)
                self.assertEqual((refused.returncode, refused.stdout, refused.stderr), (2, b"", self.NEEDS_SOURCES))

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_interrupted_replay_reports_divergence_and_never_runs_past_the_recorded_end(self):
        state = self.key_state()
        seal, unseal = self.aead()
        app = self.linked_tree(self.source.parent / "linked")
        texts, sources = linked_sources(app.parent)
        fixture = self.source.with_name("input.txt")
        fixture.write_bytes(b"synthetic-long\n")
        order = self.site_order(app, "--input", fixture)
        at_main = self.sequence_of(order, app, 10, 5)
        consumed = b"synthetic-long\n"

        def crafted(name, outcome, data=consumed, events=((1, 3, 0),), embed=True):
            target = self.source.with_name(name + ".salrec")
            seal(target, b"SALREC02", record_payload(app, texts, data, sources=sources, flags=4 | 32, embed=embed,
                                                     outcome=outcome, events=list(events)))
            return target
        # 기록 세션 없이 지어 쓴 기록도 독립적으로 센 순번·위치이면 그 자리까지 재생한다.
        made = crafted("made", self.end_outcome("site", at_main, 1, 1, 0, 10, 5, events=1))
        again = self.recorded("replay", made, state=state)
        self.assertEqual((again.returncode, again.stdout, again.stderr),
                         (0, b"read 14\n", b"audit:read 14\n" + self.reached("site", f"{app}:10:5")))
        mismatch = b"salus: replay reached the end of the interrupted recording at a different place than the recording\n"
        # (경우, 끝난 자리, 표준 출력, 감사 줄): 그 순번의 정지가 다른 자리이면 그 정지에서, 프로그램이 먼저 끝나면 끝에서다.
        for label, outcome, out, message in (
                ("an earlier sequence", self.end_outcome("site", at_main - 1, 1, 1, 0, 10, 5, events=1), b"read 14\n", mismatch),
                ("another column", self.end_outcome("site", at_main, 1, 1, 0, 10, 6, events=1), b"read 14\n", mismatch),
                ("another kind", self.end_outcome("panic", at_main, 1, 1, 0, 10, 5, events=1), b"read 14\n", mismatch),
                ("another task", self.end_outcome("site", at_main, 2, 1, 0, 10, 5, events=1), b"read 14\n", mismatch),
                ("fewer events", self.end_outcome("site", at_main, 1, 1, 0, 10, 5, events=0), b"read 14\n",
                 b"salus: Schedule replay mismatch: the scheduling events before the end of the interrupted recording "
                 b"differ from the recording.\n"),
                ("beyond the program", self.end_outcome("site", len(order) + 1, 1, 1, 0, 10, 5, events=1),
                 b"read 14\n20\n40\n", b"salus: replay ended before reaching the end of the interrupted recording\n")):
            with self.subTest(label):
                target = crafted(label.replace(" ", "-"), outcome)
                for args in ([], ["--debug"]):
                    result = self.recorded("replay", target, *args, stdin=b"c\nc\n", state=state)
                    self.assertEqual((result.returncode, result.stdout), (2, out), result.stderr)
                    self.assertTrue(result.stderr.endswith(message), result.stderr)
                    self.assertNotIn(b"salus: reached the end", result.stderr)
                    self.assertNotIn(b"[end of recording]", result.stderr)
        # 끝난 자리에서 소비한 입력은 기록한 앞부분 전체여야 한다(첫 사이트에서는 아직 아무것도 읽지 않았다).
        early = crafted("early", self.end_outcome("site", 1, 1, 1, 0, 5, 5), events=())
        result = self.recorded("replay", early, state=state)
        self.assertEqual((result.returncode, result.stdout, result.stderr),
                         (2, b"", b"salus: replay input consumption differs from the interrupted recording at its end\n"))
        # 입력을 기다리던 자리에서 끝난 기록의 순번을 지나는 정지는 갈라진 것이다.
        entry, waiting_texts, waiting_sources = self.waiting_tree(True)
        _, info, _ = self.waiting_end(entry)
        passed = entry.with_name("passed.salrec")
        seal(passed, b"SALREC02", record_payload(entry, waiting_texts, b"", sources=waiting_sources, flags=4 | 32, embed=True,
                                                 outcome=self.end_outcome("input", int(info["sequence"]) - 1, 1, 1, 0, 5,
                                                                          info["column"])))
        result = self.recorded("replay", passed, state=state)
        self.assertEqual((result.returncode, result.stdout, result.stderr),
                         (2, b"waiting\n", b"salus: replay ran past the end of the interrupted recording\n"))
        # 기록한 입력·소스가 다르면 이전과 같이 효과 전에 거부한다.
        stopped = self.source.with_name("panic.salrec")
        fixture.write_bytes(b"synthetic\n")
        self.assertEqual(self.recorded("debug", "--record", stopped, "--input", fixture, app, stdin=b"panic on\nc\nq\n",
                                       state=state).returncode, 0)
        fixture.write_bytes(b"synthetic-long\n")
        changed = self.recorded("replay", stopped, "--input", fixture, state=state)
        self.assertEqual((changed.returncode, changed.stdout, changed.stderr), (2, b"", b"salus: replay input has changed\n"))
        missing = self.recorded("replay", stopped, state=state)
        self.assertEqual((missing.returncode, missing.stdout), (2, b""))
        self.assertTrue(missing.stderr.startswith(b"salus: replay requires --input FILE"), missing.stderr)
        (app.parent / "ward/right.sal").write_bytes(texts[3] + b"\n")
        fixture.write_bytes(b"synthetic\n")
        for args in ([], ["--debug"]):
            edited = self.recorded("replay", stopped, "--input", fixture, *args, stdin=b"c\n", state=state)
            self.assertEqual((edited.returncode, edited.stdout, edited.stderr), (2, b"", b"salus: replay source has changed\n"))

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_interrupted_recording_reader_accepts_only_ends_a_recording_session_can_write(self):
        state = self.key_state()
        seal, unseal = self.aead()
        app = self.linked_tree(self.source.parent / "linked")
        texts, sources = linked_sources(app.parent)
        record = self.source.with_name("forged.salrec")

        def craft(outcome, *, data=b"synthetic-long\n", events=((1, 3, 0),), flags=4 | 32, root_app=app, root_texts=texts,
                  root_sources=sources, tail=None):
            seal(record, b"SALREC02", record_payload(root_app, root_texts, data, sources=root_sources, flags=flags, embed=True,
                                                     outcome=outcome, events=list(events), tail=tail))

        def accepted():
            info = self.recorded("replay", record, "--info", state=state)
            self.assertEqual(info.returncode, 0, info.stderr)
            return json.loads(info.stdout)

        def refused():
            for query in (["--info"], ["--info", "--debug-sources", "1", "--summary"], []):
                bad = self.recorded("replay", record, *query, state=state)
                self.assertEqual((bad.returncode, bad.stdout, bad.stderr), (2, b"", self.UNSUPPORTED), query)
        craft(self.end_outcome("site", 6, 1, 1, 0, 10, 5, events=1))
        self.assertEqual(accepted()["end"], self.end_info("site", 6, 1, 1, 0, 10, 5))
        craft(self.end_outcome("start"), data=b"", events=())
        self.assertEqual(accepted()["end"], self.end_info("start"))
        int_max = 2 ** 31 - 1
        for label, outcome, extra in (
                ("an unknown kind", struct.pack("<BBQQIIIII", 3, 5, 6, 1, 1, 0, 10, 5, 1), {}),
                ("a start with a sequence", struct.pack("<BBQQIIIII", 3, 0, 1, 0, 0, 0, 0, 0, 0), dict(data=b"", events=())),
                ("a start with a position", struct.pack("<BBQQIIIII", 3, 0, 0, 0, 0, 0, 1, 1, 0), dict(data=b"", events=())),
                ("a start after events", self.end_outcome("start"), dict(data=b"")),
                ("a start after input", self.end_outcome("start"), dict(events=())),
                ("a stop numbered 0", self.end_outcome("site", 0, 1, 1, 0, 10, 5, events=1), {}),
                ("a stop of task 0", self.end_outcome("site", 6, 0, 1, 0, 10, 5, events=1), {}),
                ("a frame of revision 0", self.end_outcome("site", 6, 1, 0, 0, 10, 5, events=1), {}),
                ("a frame of a later revision", self.end_outcome("site", 6, 1, 2, 0, 10, 5, events=1), {}),
                ("line 0", self.end_outcome("site", 6, 1, 1, 0, 0, 5, events=1), {}),
                ("column 0", self.end_outcome("site", 6, 1, 1, 0, 10, 0, events=1), {}),
                ("a line beyond int", self.end_outcome("site", 6, 1, 1, 0, int_max + 1, 5, events=1), {}),
                ("a file beyond the sources", self.end_outcome("site", 6, 1, 1, 4, 10, 5, events=1), {}),
                ("more events than recorded", self.end_outcome("site", 6, 1, 1, 0, 10, 5, events=2), {}),
                ("a truncated end", self.end_outcome("site", 6, 1, 1, 0, 10, 5, events=1)[:-1], {})):
            with self.subTest(label):
                craft(outcome, **extra)
                refused()
        # 교체 지점과의 관계: 끝난 정지에서 적용한 리로드는 그 정지와 같은 자리이고, 프레임 리비전은 그 정지 전의 판 이하다.
        root = self.usage_twins()
        twins_app, left = root / "src/app.sal", root / "src/ward/left.sal"
        first = self.twin_texts(root)
        edited = first[1].replace(b"n + n", b"n * 10")
        at = self.sequence_of(self.site_order(twins_app), left, 5, 5)
        stop = revision_tail([(1, 1, 1, 5, 5, [first[0], edited, first[2]])], [at])
        before = revision_tail([(0, 1, 0, 0, 0, [first[0], edited, first[2]])], [0])
        twin = dict(data=b"", events=(), root_app=twins_app, root_texts=first, root_sources=self.twin_sources(first))
        sequenced = 4 | 16 | 32 | self.SEQUENCED
        for label, outcome, flags, tail, valid in (
                ("the end at the reloaded stop", self.end_outcome("site", at, 1, 1, 1, 5, 5), sequenced, stop, True),
                ("a later end in revision 2", self.end_outcome("site", at + 1, 1, 2, 1, 4, 5), sequenced, stop, True),
                ("waiting after the reload", self.end_outcome("input", at, 1, 2, 0, 5, 17), sequenced, stop, True),
                ("a start after a reload before it", self.end_outcome("start"), sequenced, before, True),
                ("the reloaded stop elsewhere", self.end_outcome("site", at, 1, 1, 1, 5, 6), sequenced, stop, False),
                ("the reloaded stop in revision 2", self.end_outcome("site", at, 1, 2, 1, 5, 5), sequenced, stop, False),
                ("an end before the reload", self.end_outcome("site", at - 1, 1, 1, 1, 4, 5), sequenced, stop, False),
                ("a start after a stop reload", self.end_outcome("start"), sequenced, stop, False),
                ("a frame before the started revision", self.end_outcome("site", 1, 1, 1, 0, 5, 5), sequenced, before, False),
                ("reloads without stop numbers", self.end_outcome("site", at, 1, 1, 1, 5, 5), 4 | 16 | 32,
                 revision_tail([(1, 1, 1, 5, 5, [first[0], edited, first[2]])]), False)):
            with self.subTest(label):
                craft(outcome, flags=flags, tail=tail, **twin)
                if valid:
                    self.assertTrue(accepted()["sourcesFrom"])
                else:
                    refused()
        # 순번 표지 없이 리로드 없는 중단 기록, 완주 기록에는 끝난 자리가 붙지 않는다.
        craft(self.end_outcome("site", 6, 1, 1, 0, 10, 5, events=1), flags=4)
        refused()

    def stopped_linked(self, where, state):
        """linked 트리를 where에 복사해 터미널 debug --record --input으로 app.sal 10행 정지에서 q로 끝낸 기록이다(입력 15바이트를
        소비했다). (기록, 시작 소스, 입력 파일, 끝난 자리 한 줄)이다."""
        app = self.linked_tree(where)
        fixture = where.parent / (where.name + "-input.txt")
        fixture.write_bytes(b"synthetic-long\nunused tail")
        record = where.parent / (where.name + ".salrec")
        session = self.recorded("debug", "--record", record, "--input", fixture, app, stdin=b"b 0:10\nc\nq\n", state=state)
        self.assertEqual((session.returncode, session.stdout), (0, b"read 14\n"), session.stderr)
        return record, app, fixture, self.reached("site", f"{app}:10:5")

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_interrupted_replay_reads_only_the_consumed_prefix_from_a_fifo_or_standard_input(self):
        import array
        import fcntl
        import termios
        state = self.key_state()
        env = dict(os.environ, XDG_STATE_HOME=str(state))
        # 입력을 기다리던 자리에서 끝난 편집기 세션: 첫 읽기에 abc\r\n, 둘째 읽기에 UTF-8 앞부분 두 바이트를 주고 명령 채널을 닫았다.
        root = self.source.parent / "prefix"
        (root / "care").mkdir(parents=True)
        (root / "care/reply.sal").write_text("module care.reply;\nexport fn code(n: i32) -> i32 {\n    n - 3\n}\n",
                                             encoding="utf-8")
        entry = root / "app.sal"
        entry.write_text("module prefix;\nimport care.reply;\nfn main() -> i32 {\n    io::println(\"waiting\");\n"
                         "    let first = io::read_line();\n    io::println(first);\n    let second = io::read_line();\n"
                         "    io::println(second);\n    reply::code(text::byte_len(second))\n}\n", encoding="utf-8")
        waited = root / "waited.salrec"
        channel = self.editor("debug", "--editor", "--record", waited, entry, state=state, stdin=None)
        channel.feed(b"abc\r\n")
        ready = channel.next()
        channel.send("sources 1")
        self.assertEqual([channel.next()["event"] for _ in range(ready["linkedSources"])], ["source"] * 2)
        channel.send("go")
        self.assertIsNotNone(channel.drive(lambda e: e["event"] == "site" and e["line"] == 7))
        channel.send("go")
        channel.feed(b"\xe2\x82")
        channel.drained()
        channel.close()
        # CRLF로 끝난 줄은 io::read_line()이 줄 끝까지 돌려준다(run에서도 byte_len 5).
        self.assertEqual(channel.wait()[:2], (0, b"waiting\nabc\r\n\n"))
        info = json.loads(self.recorded("replay", waited, "--info", state=state).stdout)
        self.assertEqual((info["input"], info["end"]["kind"], info["end"]["line"]), ("external", "input", 7))
        waiting = (waited, b"waiting\nabc\r\n\n", self.reached("input", f"{entry}:7:18"), b"abc\r\n\xe2\x82")
        # 정지에서 끝난 터미널 세션(소비한 입력 15바이트)도 같다.
        record, _, _, line = self.stopped_linked(self.source.parent / "stopped", state)
        stopped = (record, b"read 14\n", b"audit:read 14\n" + line, b"synthetic-long\n")
        for target, out, err, consumed in (waiting, stopped):
            with self.subTest(target.name):
                data = consumed + b"TAIL"
                # FIFO: 쓰는 쪽을 열어 둔 채 재생한 뒤, 따로 연 읽기 FD로 남은 바이트 수를 잰다.
                fifo = target.with_suffix(".fifo")
                os.mkfifo(fifo)
                probe = os.open(fifo, os.O_RDONLY | os.O_NONBLOCK)
                writer = os.open(fifo, os.O_WRONLY)
                try:
                    os.write(writer, data)
                    run = self.recorded("replay", target, "--input", fifo, state=state)
                    pending = array.array("i", [0])
                    fcntl.ioctl(probe, termios.FIONREAD, pending, True)
                    self.assertEqual((run.returncode, run.stdout, run.stderr), (0, out, err))
                    self.assertEqual((pending[0], os.read(probe, 64)), (4, b"TAIL"))
                finally:
                    os.close(writer)
                    os.close(probe)
                # 표준 입력(--input /dev/stdin)의 파이프도 소비한 바이트 뒤가 남는다.
                reader, sink = os.pipe()
                os.write(sink, data)
                os.close(sink)
                with os.fdopen(reader, "rb") as source:
                    run = subprocess.run([str(BINARY), "replay", target, "--input", "/dev/stdin"], stdin=source,
                                         capture_output=True, env=env, timeout=12)
                    self.assertEqual((run.returncode, run.stdout, run.stderr, source.read()), (0, out, err, b"TAIL"))
                # 정규 파일은 뒤가 더 길어도 이전과 같은 결과다.
                regular = target.with_suffix(".txt")
                regular.write_bytes(data)
                run = self.recorded("replay", target, "--input", regular, state=state)
                self.assertEqual((run.returncode, run.stdout, run.stderr), (0, out, err))
        # 터미널 재생에서 표준 입력을 프로그램 입력과 디버거 명령이 함께 쓰면, 소비한 15바이트 뒤의 명령을 디버거가 읽는다.
        reader, sink = os.pipe()
        os.write(sink, b"synthetic-long\nc\nbt\nq\n")
        os.close(sink)
        with os.fdopen(reader, "rb") as source:
            run = subprocess.run([str(BINARY), "replay", record, "--input", "/dev/stdin", "--debug"], stdin=source,
                                 capture_output=True, env=env, timeout=12)
        text = run.stderr.replace(b"(salus) ", b"")
        self.assertEqual((run.returncode, run.stdout), (0, b"read 14\n"), text)
        self.assertIn(b"[end of recording]", text)
        self.assertIn(b"#0 main at ", text)
        self.assertTrue(text.endswith(b"[session ended; program stopped]\n"), text)

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_interrupted_replay_ignores_ends_negotiated_after_the_end_and_keeps_its_line_single(self):
        state = self.key_state()
        record, _, fixture, line = self.stopped_linked(self.source.parent / "late", state)
        # sources 1만 협상한 클라이언트가 끝난 정지의 이벤트를 받은 뒤 ends 1을 보내도 그 정지의 go 한 번으로 끝난다.
        channel = self.editor("replay", record, "--input", fixture, "--debug", "--editor", state=state)
        self.assertEqual(channel.next()["replayEnd"], 1)
        channel.send("sources 1")
        self.assertEqual([channel.next()["event"] for _ in range(4)], ["source"] * 4)
        channel.send("go")
        last = channel.drive(lambda e: e["event"] == "site" and (e["line"], e["column"]) == (10, 5))
        self.assertNotIn("recordingEnd", last)
        channel.send("ends 1", "go")
        self.assertIsNone(channel.next())
        self.assertEqual(channel.wait(), (0, b"read 14\n", b"audit:read 14\n" + line))
        self.assertEqual(channel.seen[-1], last)
        # 경로에 LF·CR이 있어도 끝난 자리의 진단은 한 줄이다. 그 문자는 공백이다.
        record, app, fixture, _ = self.stopped_linked(self.source.parent / "line\nbreak\rhere", state)
        flat = os.fsencode(str(app)).replace(b"\n", b" ").replace(b"\r", b" ")
        expected = b"audit:read 14\nsalus: reached the end of the interrupted recording: the session stopped at " + flat + \
            b":10:5 (task 1)\n"
        silent = self.recorded("replay", record, "--input", fixture, state=state)
        self.assertEqual((silent.returncode, silent.stdout, silent.stderr), (0, b"read 14\n", expected))
        channel = self.editor("replay", record, "--input", fixture, "--debug", "--editor", state=state)
        channel.next()
        channel.send("sources 1", "ends 1")
        [channel.next() for _ in range(4)]
        channel.send("go")
        self.assertEqual(channel.drive(lambda e: "recordingEnd" in e)["recordingEnd"], "stop")
        channel.send("go")
        self.assertEqual(channel.wait(), (0, b"read 14\n", expected))

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_interrupted_recording_after_the_event_channel_closes_ends_at_the_next_unsubscribed_stop(self):
        state = self.key_state()
        self.modules({"care/work.sal": "module care.work;\nexport async fn job(n: i32) {\n    io::println(n + 1);\n}\n"
                      "export async fn give(ch: Channel<i32>) {\n    ch.send(4).await;\n}\n"})
        work = self.source.parent / "care/work.sal"
        stuck = self.source.with_name("stuck.sal")
        stuck.write_text("module stuck;\nimport care.work;\nexport async fn main() {\n"
                         "    let ch: Channel<i32> = channel::bounded(1);\n    task::scope(async |s| {\n"
                         "        s.spawn(work::job(1));\n        let v = ch.recv().await;\n        io::println(v);\n"
                         "    }).await;\n}\n", encoding="utf-8")
        race = self.source.with_name("race.sal")
        # 부모는 받은 값을 같은 문장에서 저장하므로, 자식이 끝난 뒤 사이트 없이 그 데이터 변경에 이른다.
        race.write_text("module race;\nimport care.work;\nexport async fn main() -> i32 {\n    let cell = AtomicI32::new(0);\n"
                        "    let ch: Channel<i32> = channel::bounded(1);\n    task::scope(async |s| {\n"
                        "        s.spawn(work::give(ch));\n        cell.store(ch.recv().await + 1);\n    }).await;\n"
                        "    io::println(cell.load());\n    cell.load()\n}\n", encoding="utf-8")
        # (프로그램, 끝난 자리 종류, 자식 태스크 마지막 사이트의 행, 끝난 자리의 파일·행, 기록 세션의 표준 출력)
        for program, kind, child_line, at, printed in ((stuck, "panic", 3, (0, 7), b"2\n"), (race, "data", 6, (0, 8), b"")):
            with self.subTest(kind):
                record = program.with_suffix(".salrec")
                channel = self.editor("debug", "--editor", "--record", record, program, state=state)
                ready = channel.next()
                channel.send("sources 1")
                [channel.next() for _ in range(ready["linkedSources"])]
                channel.send("go")
                last = channel.drive(lambda e: e["event"] == "site" and e["task"] != 1)
                self.assertEqual((last["source"], last["line"]), (1, child_line))
                # 이벤트 채널(FD 4)만 닫고 명령 채널로 go를 보낸다. 다음 관찰 지점은 구독하지 않은 패닉·데이터 변경이다.
                os.close(channel.events)
                channel.events = os.open(os.devnull, os.O_RDONLY)
                channel.send("go")
                code, out, err = channel.wait()
                self.assertEqual((code, out), (0, printed), err)
                info = json.loads(self.recorded("replay", record, "--info", state=state).stdout)
                end = info["end"]
                self.assertEqual((end["kind"], end["source"], end["line"]), (kind, *at), err)
                where = (program if at[0] == 0 else work)
                line = self.reached(kind, f"{where}:{end['line']}:{end['column']}", int(end["task"]))
                silent = self.recorded("replay", record, state=state)
                self.assertEqual((silent.returncode, silent.stdout, silent.stderr), (code, out, line))

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_interrupted_replay_keeps_the_parent_cli_bytes_outside_the_end_of_an_interrupted_recording(self):
        baseline = self.interrupted_replay_baseline()
        if not baseline:
            self.skipTest("SALUS_BASELINE_INTERRUPTED_REPLAY_COMPILER is not set")
        state = self.key_state()
        _, unseal = self.aead()
        app = self.linked_tree(self.source.parent / "linked")
        fixture = self.source.with_name("input.txt")
        fixture.write_bytes(b"synthetic-long\nunused tail")
        tools = {"new": BINARY, "old": baseline}

        def both(*args, stdin=b""):
            new, old = (self.old(tools[name], *args, stdin=stdin, state=state) for name in ("new", "old"))
            self.assertEqual((new.returncode, new.stdout, new.stderr), (old.returncode, old.stdout, old.stderr), args)
            return new

        def editor_both(args, commands, stop=None):
            """두 CLI로 같은 편집기 세션을 열어 commands 뒤 go로 진행한다(stop 이벤트에서 채널을 닫는다). 채널 바이트가 같다."""
            results = []
            for name in ("new", "old"):
                channel = self.editor(*[str(a).replace("{}", name) for a in args], state=state, binary=tools[name],
                                      stdin=b"synthetic-long\nunused tail")
                ready = channel.next()
                channel.send(*commands)
                for _ in range(ready.get("linkedSources", 0) if "sources 1" in commands else 0):
                    channel.next()
                channel.send("go")
                if stop is None:
                    self.follow(channel)
                elif channel.drive(stop) is not None:
                    channel.close()
                results.append((channel.wait(), channel.raw))
            self.assertEqual(results[0], results[1], args)
            return results[0]
        # 완주 기록: 두 CLI가 쓴 기록의 평문·--info가 같고, 재생(무음·터미널·편집기)과 debug·debug --editor의 출력·채널
        # 바이트가 같다.
        complete = {name: self.source.with_name(f"complete-{name}.salrec") for name in tools}
        for name, tool in tools.items():
            ran = self.old(tool, "debug", "--record", complete[name], "--embed-input", "--input", fixture, app,
                           stdin=b"b 1:4\nc\nbt\nc\nc\nc\n", state=state)
            self.assertEqual(ran.returncode, 0, ran.stderr)
        self.assertEqual(unseal(complete["new"])[1], unseal(complete["old"])[1])
        for query in (["--info"], ["--info", "--debug-sources", "1"], ["--info", "--debug-sources", "1", "--summary"]):
            both("replay", complete["new"], *query)
        both("replay", complete["new"])
        both("replay", complete["new"], "--debug", stdin=b"b 3:4\nc\nbt\nlocals\nc\nq\n")
        editor_both(["replay", complete["new"], "--debug", "--editor"], ("sources 1",))
        both("debug", "--input", fixture, app, stdin=b"b 1:4\nc\nbt\nlocals\nc\nc\n")
        editor_both(["debug", "--editor", app], ("sources 1", "panic on"))
        # 여러 판 완주 기록과 그 원문 저장소 재생도 같다.
        revised = {}
        for name, tool in tools.items():
            root = self.usage_twins(f"usage-{name}")
            revised[name] = (self.source.with_name(f"revised-{name}.salrec"), self.source.parent / f"kept-{name}")
            self.usage_session(root, *revised[name][:1], state, revised[name][1], binary=tool)
        self.assertEqual(json.loads(self.old(baseline, "replay", revised["old"][0], "--info", state=state).stdout)["reloads"],
                         [{**point} for point in json.loads(self.recorded("replay", revised["new"][0], "--info",
                                                                           state=state).stdout)["reloads"]])
        record, kept = revised["new"]
        for query in (["--info"], ["--info", "--debug-sources", "1", "--summary"]):
            both("replay", record, *query)
        both("replay", record, "--sources-from", kept)
        both("replay", record, "--sources-from", kept, "--debug", stdin=b"b 1:5\nc\nbt\nc\nc\n")
        editor_both(["replay", record, "--sources-from", kept, "--debug", "--editor"], ("sources 1", "revisions 1"))
        # 중단 기록을 만드는 세션: 터미널과 편집기(정지에서 닫음, 입력을 기다리는 동안 닫음)의 출력·채널 바이트가 같고,
        # 평문은 결과 바이트 자리만 다르다(이전 판은 결과 0, 이 판은 끝난 자리).
        at_main = self.sequence_of(self.site_order(app, "--input", fixture), app, 10, 5)
        stopped = {name: self.source.with_name(f"stopped-{name}.salrec") for name in tools}
        for name, tool in tools.items():
            self.old(tool, "debug", "--record", stopped[name], "--embed-input", "--input", fixture, app, stdin=b"b 0:10\nc\nq\n",
                     state=state)
        self.assertEqual(self.old(baseline, "debug", "--record", self.source.with_name("x.salrec"), app, stdin=b"q\n",
                                  state=state).stderr,
                         self.recorded("debug", "--record", self.source.with_name("y.salrec"), app, stdin=b"q\n",
                                       state=state).stderr)
        new_plain = unseal(stopped["new"])[1]
        self.assertEqual(unseal(stopped["old"])[1],
                         self.without_end(new_plain, self.end_outcome("site", at_main, 1, 1, 0, 10, 5, events=1)))
        closed = self.source.parent / "closed-{}.salrec"
        (code, out, _), _ = editor_both(["debug", "--editor", "--record", closed, "--embed-input", app], ("sources 1",),
                                        lambda e: e["event"] == "site" and e["line"] == 10)
        self.assertEqual((code, out), (0, b"read 14\n"))
        self.assertEqual(unseal(Path(str(closed).replace("{}", "old")))[1],
                         self.without_end(unseal(Path(str(closed).replace("{}", "new")))[1],
                                          self.end_outcome("site", at_main, 1, 1, 0, 10, 5, events=1)))
        entry, _, _ = self.waiting_tree(True)
        outcome, _, _ = self.waiting_end(entry)
        waited = {}
        for name, tool in tools.items():
            waited[name] = entry.with_name(f"waited-{name}.salrec")
            channel = self.editor("debug", "--editor", "--record", waited[name], "--embed-input", entry, state=state,
                                  stdin=None, binary=tool)
            channel.next()
            channel.send("sources 1")
            [channel.next() for _ in range(2)]
            channel.send("go")
            channel.drive(lambda e: e["event"] == "site" and e["line"] == 5)
            channel.send("go")
            channel.feed(b"ha")
            channel.drained()
            channel.close()
            waited[name] = (waited[name], channel.wait(), channel.raw)
        self.assertEqual(waited["new"][1:], waited["old"][1:])
        self.assertEqual(unseal(waited["old"][0])[1], self.without_end(unseal(waited["new"][0])[1], outcome))
        # 이 판의 중단 기록은 직전 판 CLI가 메타데이터부터 거부하고, 직전 판의 중단 기록은 이 판이 같은 --info와 다시 기록하라는
        # 문구로 거부한다(직전 판의 재생 거부 문구는 그대로다).
        for record in (stopped["new"], waited["new"][0], Path(str(closed).replace("{}", "new"))):
            for query in (["--info"], ["--info", "--debug-sources", "1", "--summary"], []):
                old = self.old(baseline, "replay", record, *query, state=state)
                self.assertEqual((old.returncode, old.stdout, old.stderr), (2, b"", self.UNSUPPORTED), (record.name, query))
        for query in (["--info"], ["--info", "--debug-sources", "1"], ["--info", "--debug-sources", "1", "--summary"]):
            both("replay", stopped["old"], *query)
        refused = self.recorded("replay", stopped["old"], state=state)
        self.assertEqual((refused.returncode, refused.stdout, refused.stderr), (2, b"", self.OLD_INTERRUPTED))
        old = self.old(baseline, "replay", stopped["old"], state=state)
        self.assertEqual((old.returncode, old.stdout, old.stderr), (2, b"", self.INTERRUPTED))

    # ----- 단일 소스 프로그램의 여러 판·중단 기록 재생 ------------------------------------------------------------------------
    # 이 판의 v1(SALREC01) 디버그 기록은 연결한 프로그램(v2)과 같이 교체 지점마다 실행 순번과 게시한 판의 SHA-256을(표지 128,
    # 교체 지점 92바이트), 중단 기록이면 끝난 자리를(결과 바이트 3) 담는다. 기대한 순번은 공개 디버거의 단계 실행(site_order)에서,
    # 평문은 독립 작성기(record_payload, single_tail)에서 만든다.

    SOLO = ("module solo;\nfn step(n: i32) -> i32 {\n    let k: i32 = n + 1;\n    k\n}\nfn main() {\n    var i: i32 = 0;\n"
            "    var total: i32 = 0;\n    while i < 3 {\n        total = total + step(i);\n        i = i + 1;\n    }\n"
            "    io::println(total);\n}\n")
    UNNUMBERED = (b"salus: this recording does not number the stops of its reloads; record the session again with this "
                  b"salus to replay it with --sources-from\n")

    @staticmethod
    def single_source_replay_baseline():
        """단일 소스 재생 직전 판 CLI다(SALUS_BASELINE_SINGLE_SOURCE_REPLAY_COMPILER, 없으면 None). 기존 변수의 뜻은 그대로다."""
        return os.environ.get("SALUS_BASELINE_SINGLE_SOURCE_REPLAY_COMPILER") or None

    @staticmethod
    def single_tail(markers):
        """순번을 담은 v1 기록의 교체 지점 목록과 예약 개수다. markers는 (태스크, 프레임 리비전, 행, 열, 순번, 게시한 판의 바이트)이고
        교체 지점마다 (태스크 8, 리비전 4, 행 4, 열 4, 순번 8) 뒤에 그 판의 SHA-256 16진 64자리가 온다."""
        tail = struct.pack("<I", len(markers))
        for task, revision, line, column, sequence, text in markers:
            tail += struct.pack("<QIIIQ", task, revision, line, column, sequence) + sha_hex(text)
        return tail + struct.pack("<I", 0)

    def solo_session(self, record, kept, state, script, binary=None):
        """SOLO를 터미널 debug --record [--keep-sources]로 기록한다. script는 (명령, 그 명령 전에 쓸 원문 또는 None) 목록이고
        마지막 명령 뒤의 표준 입력은 닫는다. (종료 코드, 표준 출력, 디버거 기록 전체)다."""
        extra = ["--keep-sources", kept] if kept else []
        transcript = b""
        with self.live_debugger("--record", record, *extra, state=state, binary=binary) as (child, prompt):
            for command, text in script[:-1]:
                if text is not None: self.write(text)
                transcript += prompt(command).encode()
            command, text = script[-1]
            if text is not None: self.write(text)
            out, err = child.communicate(command.encode() + b"\n", timeout=10)
        return child.returncode, out, transcript + err

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_single_source_revised_recording_replays_from_kept_sources_in_every_frontend(self):
        state = self.key_state()
        _, unseal = self.aead()
        self.write(self.SOLO)
        first = self.source.read_bytes()
        edited = first.replace(b"n + 1", b"n * 10")
        order = self.site_order(self.source)
        at = self.sequence_of(order, self.source, 10, 9, visit=2)
        record, kept = self.source.with_name("solo.salrec"), self.source.parent / "kept"
        # 두 번째 반복의 10행 정지에서 step 본문을 바꾼다. step(1)부터 새 판이다(1 + 10 + 20).
        code, out, err = self.solo_session(record, kept, state, [("b 10", None), ("c", None), ("c", None),
                                                                 ("reload", edited.decode()), ("d 10\nc", None)])
        self.assertEqual((code, out), (0, b"31\n"), err)
        self.assertIn(b"(revision 2)", err)
        self.assertEqual(unseal(record), (b"SALREC01", record_payload(
            self.source.absolute(), [first], flags=4 | 16 | self.SEQUENCED, outcome=self.NO_OUTCOME,
            tail=self.single_tail([(1, 1, 10, 9, at, edited)]))))
        self.assertEqual(self.store_of(kept), self.expected_store(first, edited))
        # 중단점 구성이 다른 편집기 기록 세션이 같은 정지에서 같은 바이트를 리로드하면 평문까지 같은 기록이다.
        self.write(self.SOLO)
        twin = self.source.with_name("twin.salrec")
        channel = self.editor("debug", "--editor", "--record", twin, "--keep-sources", self.source.parent / "twin kept",
                              self.source, state=state)
        ready = channel.next()
        self.assertNotIn("replayReload", ready)
        channel.send("go")
        visits = 0
        while (event := channel.next()) is not None:
            if event["event"] != "site": continue
            visits += event["line"] == 10
            if event["line"] == 10 and visits == 2:
                self.source.write_bytes(edited)
                channel.send("reload " + sha_hex(edited).decode())
                applied = channel.next()
                self.assertEqual((applied["status"], applied["revision"], applied["hash"]), ("applied", 2, sha_hex(edited).decode()))
                recording_event = channel.raw[-1]
            channel.send("go")
        self.assertEqual(channel.wait(), (0, b"31\n", b""))
        self.assertEqual(unseal(twin)[1], unseal(record)[1])
        info = {"version": 1, "engine": "mir", "input": "empty", "events": 0, "replayable": False, "interrupted": False,
                "reloads": [{"task": "1", "revision": 1, "line": 10, "column": 9, "sequence": str(at)}], "sourcesFrom": True}
        for query in (["--info"], ["--info", "--debug-sources", "1"]):
            self.assertEqual(json.loads(self.recorded("replay", record, *query, state=state).stdout), info)
        brief = self.recorded("replay", record, "--info", "--debug-sources", "1", "--summary", state=state)
        self.assertEqual(json.loads(brief.stdout), self.summary_of(info))
        # 디스크가 마지막 판(판 2)이면 판 1은 저장소에서, 판 1로 되돌리면 판 2를 저장소에서 읽는다. 무음 재생은 기록 세션의
        # 출력과 같고 아무것도 더 쓰지 않는다. --sources-from 없이는 원문 저장소가 필요하다는 문구다.
        for disk in (edited, first):
            with self.subTest(disk=disk == first):
                self.source.write_bytes(disk)
                again = self.replays(record, kept, state=state)
                self.assertEqual((again.returncode, again.stdout, again.stderr), (0, b"31\n", b""))
        refused = self.recorded("replay", record, state=state)
        self.assertEqual((refused.returncode, refused.stdout, refused.stderr), (2, b"", self.NEEDS_SOURCES))
        ast = self.replays(record, kept, "--engine", "ast", state=state)
        self.assertEqual((ast.returncode, ast.stdout, ast.stderr),
                         (2, b"", b"salus: a reloaded recording replays only with the MIR engine\n"))
        # 터미널 디버거는 사용자가 그 정지를 본 뒤 기록한 판을 적용해 한 줄로 알리고, 이후 호출은 판 2로 멈춘다.
        debugged = self.replays(record, kept, "--debug", stdin=b"b 3\nc\nc\nbt\nlocals\nreload\nc\nc\n", state=state)
        text = debugged.stderr.replace(b"(salus) ", b"").decode()
        self.assertEqual((debugged.returncode, debugged.stdout), (0, b"31\n"), text)
        self.assertIn(f"[recorded reload] revision 2 applied at {self.source}:10:9 (task 1)\n", text)
        self.assertIn(f"#0 step at {self.source}:3:5 (frame 3)\n#1 main at {self.source}:10:9 (frame 1, revision 1)\n", text)
        self.assertIn("replay uses a fixed source", text)
        self.assertTrue(text.endswith("[program finished]\n"), text)
        # 편집기는 소스 목록 없이 revisions 1로 판을 협상한다. 판의 알림은 기록 세션의 applied reloaded에 "recorded"만 더한 것이다.
        channel = self.editor("replay", record, "--sources-from", kept, "--debug", "--editor", state=state)
        ready = channel.next()
        self.assertEqual((ready["replayReload"], ready["hotReload"], "linkedSources" in ready, "replayEnd" in ready),
                         (1, False, False, False))
        channel.send("revisions 1", "go")
        events = [event for _, event in self.follow(channel)]
        self.assertEqual(channel.wait(), (0, b"31\n", b""))
        replayed = [raw for raw in channel.raw if b'"recorded"' in raw]
        self.assertEqual(replayed, [recording_event.replace(b'"status":"applied",',
                                                            b'"status":"applied","recorded":{"task":1,"line":10,"column":9},')])
        steps = [(e["line"], e.get("revision", 1)) for e in events if e["event"] == "site" and e["line"] == 3]
        self.assertEqual(steps, [(3, 1), (3, 2), (3, 2)])
        # 판을 협상하지 않은 클라이언트(확장 0.35.0)의 시작하는 go는 프로그램 효과 전에 종료 코드 2로 끝난다.
        channel = self.editor("replay", record, "--sources-from", kept, "--debug", "--editor", state=state)
        channel.next()
        channel.send("ends 1", "go")
        self.assertIsNone(channel.next())
        self.assertEqual(channel.wait(), (2, b"", b"salus: this editor debugger cannot show the recorded revisions of this "
                                                  b"replay; update the Salus extension, or run salus replay --sources-from "
                                                  b"DIR --debug in a terminal\n"))

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_single_source_replay_applies_revisions_before_the_start_twice_at_one_stop_and_back_to_revision_one(self):
        state = self.key_state()
        _, unseal = self.aead()
        self.write(self.SOLO)
        first = self.source.read_bytes()
        tens, hundreds = first.replace(b"n + 1", b"n * 10"), first.replace(b"n + 1", b"n * 100")
        at = self.sequence_of(self.site_order(self.source), self.source, 10, 9, visit=2)
        record, kept = self.source.with_name("many.salrec"), self.source.parent / "kept"
        # 첫 go 전에 판 2(×10), 두 번째 반복의 정지에서 판 3(×100)과 판 4(판 1의 바이트로 되돌림)를 연달아 적용한다.
        code, out, err = self.solo_session(record, kept, state, [
            ("reload", tens.decode()), ("b 10", None), ("c", None), ("c", None), ("reload", hundreds.decode()),
            ("reload", first.decode()), ("d 10\nc", None)])
        # step(0) = 0(판 2), step(1)·step(2)는 판 4(+1) = 2 + 3이다.
        self.assertEqual((code, out), (0, b"5\n"), err)
        self.assertEqual(unseal(record)[1], record_payload(
            self.source.absolute(), [first], flags=4 | 16 | self.SEQUENCED, outcome=self.NO_OUTCOME,
            tail=self.single_tail([(0, 1, 0, 0, 0, tens), (1, 2, 10, 9, at, hundreds), (1, 2, 10, 9, at, first)])))
        self.assertEqual(self.store_of(kept), self.expected_store(first, tens, hundreds))
        for disk in (first, tens):
            with self.subTest(disk=disk == first):
                self.source.write_bytes(disk)
                again = self.replays(record, kept, state=state)
                self.assertEqual((again.returncode, again.stdout, again.stderr), (0, b"5\n", b""))
        # 터미널은 시작 전의 판을 배너 전에, 같은 정지의 두 판을 판마다 한 줄로 알리고 중단점을 판마다 다시 건다.
        debugged = self.replays(record, kept, "--debug", stdin=b"b 10\nc\nc\nc\nc\n", state=state)
        text = debugged.stderr.replace(b"(salus) ", b"").decode()
        self.assertEqual((debugged.returncode, debugged.stdout), (0, b"5\n"), text)
        self.assertTrue(text.startswith("[recorded reload] revision 2 applied before the program started\n"), text)
        self.assertIn(f"[recorded reload] revision 3 applied at {self.source}:10:9 (task 1)\n"
                      f"[recorded reload] revision 4 applied at {self.source}:10:9 (task 1)\n", text)
        # 편집기에는 시작하는 go 뒤에 {}의 판을, 같은 정지에서 판마다 reloaded를 보내고 판마다 다음 go까지 명령을 받는다.
        channel = self.editor("replay", record, "--sources-from", kept, "--debug", "--editor", state=state)
        channel.next()
        channel.send("revisions 1", "go")
        events = [event for _, event in self.follow(channel)]
        self.assertEqual(channel.wait(), (0, b"5\n", b""))
        recorded = [(e["recorded"], e["revision"], e["hash"]) for e in events if e["event"] == "reloaded"]
        self.assertEqual(recorded, [({}, 2, sha_hex(tens).decode()),
                                    ({"task": 1, "line": 10, "column": 9}, 3, sha_hex(hundreds).decode()),
                                    ({"task": 1, "line": 10, "column": 9}, 4, sha_hex(first).decode())])

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_single_source_interrupted_replay_reaches_each_kind_of_end_and_runs_no_further(self):
        state = self.key_state()
        _, unseal = self.aead()
        root = self.source.parent
        programs = {
            "solo": self.SOLO,
            "boom": "module boom;\nfn ratio(n: i32) -> i32 {\n    100 / n\n}\nfn main() {\n    io::println(ratio(4));\n"
                    "    io::println(ratio(0));\n}\n",
            "race": "module race;\nfn increment(cell: AtomicI32) {\n    let previous = cell.load();\n    cell.store(previous + 1);\n}\n"
                    "async fn update(cell: AtomicI32) {\n    increment(cell);\n}\nexport async fn main() -> i32 {\n"
                    "    let cell = AtomicI32::new(0);\n    task::scope(async |s| {\n        s.spawn(update(cell));\n"
                    "        s.spawn(update(cell));\n    }).await;\n    io::println(cell.load());\n    cell.load()\n}\n"}
        for name, text in programs.items():
            (root / f"{name}.sal").write_text(text, encoding="utf-8")
        solo, boom, race = (root / f"{name}.sal" for name in programs)
        at_solo = self.sequence_of(self.site_order(solo), solo, 10, 9, visit=2)
        # (기록, 시작 소스, debug의 추가 인수, 터미널 명령, 기록 세션의 출력, 끝난 자리 종류)
        cases = {"start": (solo, [], b"q\n", b"", "start"),
                 "site": (solo, [], b"b 10\nc\nc\nq\n", b"", "site"),
                 "panic": (boom, [], b"panic on\nc\nq\n", b"25\n", "panic"),
                 "data": (race, ["--schedule", "sender-first"], b"b 3\nc\nwatch cell\nc\nq\n", b"", "data")}
        for label, (program, extra, commands, output, kind) in cases.items():
            with self.subTest(label):
                record = root / f"{label}.salrec"
                session = self.recorded("debug", "--record", record, *extra, program, stdin=commands, state=state)
                self.assertEqual((session.returncode, session.stdout), (0, output), session.stderr)
                header, plain = unseal(record)
                self.assertEqual((header, plain[len(plain) - 8:]), (b"SALREC01", struct.pack("<II", 0, 0)))
                info = json.loads(self.recorded("replay", record, "--info", state=state).stdout)
                self.assertEqual((info["version"], info["interrupted"], info["reloads"], "sourcesFrom" in info),
                                 (1, True, [], False))
                end = info["end"]
                self.assertEqual(end["kind"], kind)
                if label == "start":
                    self.assertEqual(end, self.end_info())
                elif label == "site":
                    self.assertEqual(end, self.end_info("site", at_solo, 1, 1, 0, 10, 9))
                elif label == "panic":
                    self.assertEqual((end["task"], end["source"], end["line"]), ("1", 0, 3))
                else:
                    self.assertNotEqual(end["task"], "1")
                    self.assertEqual((end["source"], end["line"]), (0, 4))
                # 평문의 끝난 자리는 --info와 같은 값이다(사건 수는 끝난 때까지 관찰한 수).
                self.assertTrue(any(plain.count(self.end_outcome(
                    kind, int(end["sequence"]), int(end["task"]), end["revision"], 0, end["line"], end["column"], events=n)) == 1
                    for n in range(info["events"] + 1)), plain)
                where = None if kind == "start" else f"{program}:{end['line']}:{end['column']}"
                line = self.reached(kind, where, task=int(end["task"]) if kind != "start" else 1)
                silent = self.recorded("replay", record, state=state)
                self.assertEqual((silent.returncode, silent.stdout, silent.stderr), (0, output, line))
                debugged = self.recorded("replay", record, "--debug", stdin=b"c\nbt\ns\nn\no\nc\n", state=state)
                text = debugged.stderr.replace(b"(salus) ", b"").decode()
                self.assertEqual((debugged.returncode, debugged.stdout), (0, output), text)
                self.assertIn("[end of recording]", text)
                self.assertNotIn("reached the end", text)
                self.assertEqual(text.count(self.PAST_END.decode()), 5 if kind == "start" else 4, text)
                # 편집기는 소스 목록 없이 ends 1로 끝난 자리를 협상한다. 협상하지 않은 클라이언트(0.35.0)도 그 정지의 go에서 같은
                # 한 줄과 0으로 끝나므로 기록에 없는 실행을 하지 않는다.
                for negotiated in (True, False):
                    channel = self.editor("replay", record, "--debug", "--editor", state=state)
                    ready = channel.next()
                    self.assertEqual((ready["replayEnd"], "linkedSources" in ready, "replayReload" in ready), (1, False, False))
                    channel.send(*(["ends 1"] if negotiated else []), "panic on", "go")
                    last = channel.drive(lambda e: "recordingEnd" in e or e.get("event") == "recordingEnd")
                    if negotiated:
                        self.assertIsNotNone(last)
                        if kind == "start":
                            self.assertEqual(last, {"event": "recordingEnd", "at": "start"})
                        else:
                            self.assertEqual((last["event"], last["task"], last["line"], last["column"], last["recordingEnd"],
                                              "source" in last),
                                             ({"site": "site", "panic": "panic", "data": "data"}[kind], int(end["task"]),
                                              end["line"], end["column"], "stop", False))
                            channel.send("stack")
                            self.assertEqual(channel.next()["frames"][0]["line"], end["line"])
                            channel.send("go")
                        self.assertIsNone(channel.next())
                    else:
                        self.assertIsNone(last)
                    self.assertEqual(channel.wait(), (0, output, line))
                ast = self.recorded("replay", record, "--engine", "ast", state=state)
                self.assertEqual((ast.returncode, ast.stdout, ast.stderr),
                                 (2, b"", b"salus: an interrupted recording replays only with the MIR engine\n"))

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_single_source_interrupted_revised_replay_and_the_input_wait_end_in_every_frontend(self):
        state = self.key_state()
        _, unseal = self.aead()
        self.write(self.SOLO)
        first = self.source.read_bytes()
        edited = first.replace(b"n + 1", b"n * 10")
        at = self.sequence_of(self.site_order(self.source), self.source, 10, 9, visit=2)
        later = self.sequence_of(self.site_order(self.source), self.source, 3, 5, visit=2)
        record, kept = self.source.with_name("stopped.salrec"), self.source.parent / "kept"
        # 두 번째 반복의 정지에서 리로드한 뒤 판 2로 호출한 step(1)의 3행 정지에서 q로 끝냈다(중단점은 현재 판의 프레임에서만
        # 멈춘다). 끝난 자리 전의 판은 기록한 순번에서 적용한다.
        code, out, err = self.solo_session(record, kept, state, [("b 10", None), ("c", None), ("c", None),
                                                                 ("reload", edited.decode()), ("d 10", None), ("b 3", None),
                                                                 ("c", None), ("q", None)])
        self.assertEqual((code, out), (0, b""), err)
        self.assertEqual(unseal(record)[1], record_payload(
            self.source.absolute(), [first], flags=4 | 16 | 32 | self.SEQUENCED,
            outcome=self.end_outcome("site", later, 1, 2, 0, 3, 5),
            tail=self.single_tail([(1, 1, 10, 9, at, edited)])))
        info = json.loads(self.recorded("replay", record, "--info", state=state).stdout)
        self.assertEqual((info["sourcesFrom"], info["end"]), (True, self.end_info("site", later, 1, 2, 0, 3, 5)))
        line = self.reached("site", f"{self.source}:3:5")
        refused = self.recorded("replay", record, state=state)
        self.assertEqual((refused.returncode, refused.stdout, refused.stderr), (2, b"", self.NEEDS_SOURCES))
        again = self.replays(record, kept, state=state)
        self.assertEqual((again.returncode, again.stdout, again.stderr), (0, b"", line))
        debugged = self.replays(record, kept, "--debug", stdin=b"c\nbt\nc\n", state=state)
        text = debugged.stderr.replace(b"(salus) ", b"").decode()
        self.assertEqual(debugged.returncode, 0, text)
        self.assertIn(f"[recorded reload] revision 2 applied at {self.source}:10:9 (task 1)\n", text)
        self.assertIn(f"[end of recording] step at {self.source}:3:5 (task 1, frame 3)\n#0 step at {self.source}:3:5 "
                      f"(frame 3)\n#1 main at {self.source}:10:9 (frame 1, revision 1)\n", text)
        channel = self.editor("replay", record, "--sources-from", kept, "--debug", "--editor", state=state)
        ready = channel.next()
        self.assertEqual((ready["replayReload"], ready["replayEnd"]), (1, 1))
        channel.send("revisions 1", "ends 1", "go")
        events = [event for _, event in self.follow(channel)]
        self.assertEqual([(e["event"], e.get("recordingEnd")) for e in events[-2:]], [("reloaded", None), ("site", "stop")])
        self.assertEqual(channel.wait(), (0, b"", line))
        # 입력을 기다리던 자리에서 끝난 단일 소스 기록(편집기 명령 채널의 EOF)도 그 읽기에서 끝난다.
        entry, _, _ = self.waiting_tree(False)
        _, waited, waited_line = self.waiting_end(entry)
        target = entry.parent / "waiting.salrec"
        channel = self.waiting_session(entry, target, state)
        channel.feed(b"ha")
        channel.drained()
        channel.close()
        self.assertEqual(channel.wait(), (0, b"waiting\n", b""))
        self.assertEqual(json.loads(self.recorded("replay", target, "--info", state=state).stdout)["end"], waited)
        debugged = self.recorded("replay", target, "--debug", stdin=b"c\nbt\nn\nq\n", state=state)
        text = debugged.stderr.replace(b"(salus) ", b"").decode()
        self.assertEqual((debugged.returncode, debugged.stdout), (0, b"waiting\n"), text)
        self.assertIn(f"[end of recording] [waiting for input] main at {entry}:5:{waited['column']} (task 1, frame 1)\n", text)
        channel = self.editor("replay", target, "--debug", "--editor", state=state)
        channel.next()
        channel.send("ends 1", "go")
        last = channel.drive(lambda e: "recordingEnd" in e)
        self.assertEqual({k: last.get(k) for k in ("event", "source", "line", "column", "lineEntry", "recordingEnd")},
                         {"event": "site", "source": None, "line": 5, "column": waited["column"], "lineEntry": False,
                          "recordingEnd": "input"})
        channel.send("go")
        self.assertIsNone(channel.next())
        self.assertEqual(channel.wait(), (0, b"waiting\n", waited_line))

    ASK = ("module ask;\nfn step(n: i32) -> i32 {\n    let k: i32 = n + 1;\n    k\n}\nfn main() {\n"
           "    let line = io::read_line();\n    var i: i32 = 0;\n    var total: i32 = text::byte_len(line);\n"
           "    while i < 3 {\n        total = total + step(i);\n        i = i + 1;\n    }\n    io::println(total);\n}\n")

    def piped(self, state, *args, data):
        """--input /dev/stdin으로 파이프의 바이트를 공급한 실행과, 끝난 뒤 그 파이프에 남은 바이트다."""
        reader, writer = os.pipe()
        with os.fdopen(reader, "rb") as source:
            with os.fdopen(writer, "wb") as sink:
                sink.write(data)
            run = subprocess.run([str(BINARY), *map(str, args), "--input", "/dev/stdin"], stdin=source, capture_output=True,
                                 timeout=12, env=dict(os.environ, XDG_STATE_HOME=str(state)))
            return run, source.read()

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_single_source_replay_refuses_mismatches_before_effects_and_reads_no_more_input(self):
        state = self.key_state()
        seal, unseal = self.aead()
        root = self.source.parent
        self.write(self.ASK)
        first = self.source.read_bytes()
        edited = first.replace(b"n + 1", b"n * 10")
        fixture = root / "input.txt"
        data = b"synthetic-long\nunused tail"
        fixture.write_bytes(data)
        at = self.sequence_of(self.site_order(self.source, "--input", fixture), self.source, 11, 9, visit=2)
        record, kept = root / "ask.salrec", root / "kept"
        with self.live_debugger("--record", record, "--keep-sources", kept, "--input", fixture, state=state) as (child, prompt):
            prompt("b 11")
            prompt("c")
            prompt("c")
            self.write(edited.decode())
            self.assertIn("(revision 2)", prompt("reload"))
            out, err = child.communicate(b"d 11\nc\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"46\n"), err)
        plain = unseal(record)[1]
        consumed = b"synthetic-long\n"
        self.assertEqual(plain, record_payload(self.source.absolute(), [first], consumed, flags=4 | 16 | self.SEQUENCED,
                                               outcome=self.NO_OUTCOME, tail=self.single_tail([(1, 1, 11, 9, at, edited)])))
        run, rest = self.piped(state, "replay", record, "--sources-from", kept, data=data)
        self.assertEqual((run.returncode, run.stdout, run.stderr), (0, b"46\n", b""))
        # 완주한 여러 판 기록의 재생도 기록이 소비한 바이트만 읽는다(파이프에 정확히 그 뒤가 남는다).
        self.assertEqual(rest, b"unused tail")

        def forged(name, revision_two=edited, sequence=at, text=first):
            """판 2의 원문이나 순번만 바꾼 기록이다. 저장소에는 원래 파일과 판 2의 원문을 둔다."""
            directory = root / f"{name} kept"
            shutil.copytree(kept, directory)
            (directory / sha_hex(revision_two).decode()).write_bytes(revision_two)
            target = root / f"{name}.salrec"
            seal(target, b"SALREC01", record_payload(self.source.absolute(), [text], consumed,
                                                     flags=4 | 16 | self.SEQUENCED, outcome=self.NO_OUTCOME,
                                                     tail=self.single_tail([(1, 1, 11, 9, sequence, revision_two)])))
            return target, directory
        # 판을 다시 만들지 못하면(문법·검사 실패, 선언 변경) 판 번호와 함께 종료 코드 2이고 파이프의 입력을 읽지 않는다.
        for name, two, message in (
                ("syntax", first.replace(b"n + 1", b"n +"), b"its sources failed checking [E_SYNTAX]"),
                ("type", first.replace(b"n + 1", b"n + true"), b"its sources failed checking [E_TYPE]"),
                ("interface", first.replace(b"fn step(n: i32)", b"fn step(m: i32, n: i32)"),
                 b"declarations, contracts or type layout changed; restart required")):
            target, directory = forged(name, two)
            for args in ([], ["--debug"]):
                with self.subTest(name, args=args):
                    run, rest = self.piped(state, "replay", target, "--sources-from", directory, *args, data=data)
                    self.assertEqual((run.returncode, run.stdout, run.stderr, rest),
                                     (2, b"", b"salus: recorded revision 2 cannot be rebuilt: " + message + b"\n", data))
        # 순번 위조: 그 순번의 정지는 다른 자리(step의 3행)이므로 갈라지고, 순번에 이르지 못하면 끝에서 불일치다.
        target, directory = forged("later", sequence=at + 1)
        moved = self.replays(target, directory, "--input", fixture, state=state)
        self.assertEqual((moved.returncode, moved.stdout, moved.stderr),
                         (2, b"", b"salus: replay reached the stop of recorded revision 2 at a different place than the "
                                  b"recording\n"))
        target, directory = forged("never", sequence=10_000)
        never = self.replays(target, directory, "--input", fixture, state=state)
        self.assertEqual((never.returncode, never.stderr),
                         (2, b"salus: replay ended before reaching the stop of every recorded revision\n"))
        # 입력 변경, 저장소 변조, 디스크와 저장소 모두에 없는 판 1은 프로그램 출력 없이 종료 코드 2다.
        other = root / "other.txt"
        other.write_bytes(b"synthetic-lonG\n")
        changed = self.replays(record, kept, "--input", other, state=state)
        self.assertEqual((changed.returncode, changed.stdout, changed.stderr), (2, b"", b"salus: replay input has changed\n"))
        tampered = root / "tampered"
        shutil.copytree(kept, tampered)
        (tampered / sha_hex(edited).decode()).write_bytes(edited + b"// tampered\n")
        self.source.write_bytes(first)
        bad = self.replays(record, tampered, "--input", fixture, state=state)
        self.assertEqual((bad.returncode, bad.stdout, bad.stderr),
                         (2, b"", b"salus: replay source for revision 2, file 0 in the --sources-from directory does not "
                                  b"match the recording\n"))
        missing = root / "missing"
        missing.mkdir()
        (missing / sha_hex(edited).decode()).write_bytes(edited)
        self.source.write_bytes(first + b"// moved on\n")
        gone = self.replays(record, missing, "--input", fixture, state=state)
        self.assertEqual((gone.returncode, gone.stdout, gone.stderr),
                         (2, b"", b"salus: replay source for revision 1, file 0 is neither at its path nor in the "
                                  b"--sources-from directory\n"))
        # 원래 경로가 작성자 없는 FIFO이면 기다리지 않고 저장소의 원문을 쓴다.
        self.source.unlink()
        os.mkfifo(self.source)
        fifo = self.replays(record, kept, "--input", fixture, state=state)
        self.assertEqual((fifo.returncode, fifo.stdout, fifo.stderr), (0, b"46\n", b""))
        self.source.unlink()
        self.write(self.ASK)
        # 입력을 읽은 뒤 멈춘 중단 기록은 --input에서 소비한 앞부분만 읽는다(파이프에 남은 바이트로 잰다). 다른 입력은 거부한다.
        stopped = root / "stopped.salrec"
        session = self.recorded("debug", "--record", stopped, "--input", fixture, self.source, stdin=b"b 11\nc\nq\n", state=state)
        self.assertEqual(session.returncode, 0, session.stderr)
        line = self.reached("site", f"{self.source}:11:9")
        run, rest = self.piped(state, "replay", stopped, data=data)
        self.assertEqual((run.returncode, run.stdout, run.stderr, rest), (0, b"", line, b"unused tail"))
        refused = self.recorded("replay", stopped, "--input", other, state=state)
        self.assertEqual((refused.returncode, refused.stdout, refused.stderr), (2, b"", b"salus: replay input has changed\n"))
        self.write(self.ASK.replace("n + 1", "n + 2"))
        moved = self.recorded("replay", stopped, "--input", fixture, state=state)
        self.assertEqual((moved.returncode, moved.stdout, moved.stderr), (2, b"", b"salus: replay source has changed\n"))

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_single_source_records_of_an_earlier_salus_ask_to_record_again_and_earlier_readers_refuse_new_ones(self):
        state = self.key_state()
        seal, unseal = self.aead()
        self.write(self.SOLO)
        first = self.source.read_bytes()
        edited = first.replace(b"n + 1", b"n * 10")
        at = self.sequence_of(self.site_order(self.source), self.source, 10, 9, visit=2)
        path = self.source.absolute()
        # 이전 판이 쓴 모양: 끝난 자리 없는 중단 기록(결과 0), 20바이트 교체 지점의 여러 판 기록(완주·중단).
        old_tail = struct.pack("<I", 1) + struct.pack("<QIII", 1, 1, 10, 9) + struct.pack("<I", 0)
        olds = {"stopped": (4 | 32, None, self.OLD_INTERRUPTED),
                "reloaded": (4 | 16, old_tail, self.UNNUMBERED),
                "reloaded-stopped": (4 | 16 | 32, old_tail, self.OLD_INTERRUPTED)}
        kept = self.source.parent / "kept"
        kept.mkdir()
        for text in (first, edited):
            (kept / sha_hex(text).decode()).write_bytes(text)
        baseline = self.single_source_replay_baseline()
        for name, (flags, tail, message) in olds.items():
            with self.subTest(name):
                target = self.source.with_name(f"old-{name}.salrec")
                seal(target, b"SALREC01", record_payload(path, [first], flags=flags, outcome=self.NO_OUTCOME, tail=tail))
                for args in ([], ["--debug"], ["--sources-from", kept], ["--engine", "ast"]):
                    refused = self.recorded("replay", target, *args, stdin=b"c\n", state=state)
                    self.assertEqual((refused.returncode, refused.stdout, refused.stderr), (2, b"", message), args)
                channel = self.editor("replay", target, "--debug", "--editor", state=state)
                self.assertEqual(channel.wait(), (2, b"", message))
                self.assertIsNone(channel.next())
                # --info 세 질의는 직전 판과 바이트가 같다(새 필드 없음).
                for query in (["--info"], ["--info", "--debug-sources", "1"], ["--info", "--debug-sources", "1", "--summary"]):
                    new = self.recorded("replay", target, *query, state=state)
                    self.assertEqual(new.returncode, 0, new.stderr)
                    self.assertNotIn(b"sequence", new.stdout)
                    self.assertNotIn(b"end", new.stdout)
                    if baseline:
                        old = self.old(baseline, "replay", target, *query, state=state)
                        self.assertEqual((old.returncode, old.stdout, old.stderr), (0, new.stdout, b""), query)
        # 이 판이 쓴 단일 소스 여러 판·중단 기록은 직전 판 CLI가 메타데이터부터 invalid or unsupported recording으로 거부한다.
        news = {"revised": record_payload(path, [first], flags=4 | 16 | self.SEQUENCED, outcome=self.NO_OUTCOME,
                                          tail=self.single_tail([(1, 1, 10, 9, at, edited)])),
                "stopped": record_payload(path, [first], flags=4 | 32,
                                          outcome=self.end_outcome("site", at, 1, 1, 0, 10, 9)),
                "start": record_payload(path, [first], flags=4 | 32, outcome=self.end_outcome())}
        for name, plain in news.items():
            target = self.source.with_name(f"new-{name}.salrec")
            seal(target, b"SALREC01", plain)
            self.assertEqual(self.recorded("replay", target, "--info", state=state).returncode, 0)
            if not baseline: continue
            for query in (["--info"], ["--info", "--debug-sources", "1"], ["--info", "--debug-sources", "1", "--summary"], [],
                          ["--debug"], ["--sources-from", kept]):
                with self.subTest(name, query=query):
                    old = self.old(baseline, "replay", target, *query, state=state)
                    self.assertEqual((old.returncode, old.stdout, old.stderr), (2, b"", self.UNSUPPORTED))
        if not baseline:
            self.skipTest("SALUS_BASELINE_SINGLE_SOURCE_REPLAY_COMPILER is not set")

    def test_single_source_reader_accepts_only_what_a_recording_session_can_write(self):
        state = self.key_state()
        seal, _ = self.aead()
        self.write(self.SOLO)
        first = self.source.read_bytes()
        tens, hundreds = first.replace(b"n + 1", b"n * 10"), first.replace(b"n + 1", b"n * 100")
        path = self.source.absolute()
        target = self.source.with_name("crafted.salrec")
        revised = 4 | 16 | self.SEQUENCED

        def verdict(flags, outcome, markers=(), tail=None):
            seal(target, b"SALREC01", record_payload(path, [first], flags=flags, outcome=outcome,
                                                     tail=tail if tail is not None else self.single_tail(markers)
                                                     if markers else None))
            return self.recorded("replay", target, "--info", state=state)
        accepted = [
            (revised, self.NO_OUTCOME, [(1, 1, 10, 9, 8, tens)]),
            (revised, self.NO_OUTCOME, [(0, 1, 0, 0, 0, tens), (1, 2, 10, 9, 8, hundreds), (1, 2, 10, 9, 8, first)]),
            (revised | 32, self.end_outcome("site", 9, 1, 1, 0, 10, 9), [(1, 1, 10, 9, 8, tens)]),
            (revised | 32, self.end_outcome("site", 8, 1, 1, 0, 10, 9), [(1, 1, 10, 9, 8, tens)]),
            (revised | 32, self.end_outcome(), [(0, 1, 0, 0, 0, tens)]),
            (4 | 32, self.end_outcome("input", 4, 1, 1, 0, 7, 5), [])]
        for flags, outcome, markers in accepted:
            with self.subTest("accepted", flags=flags, markers=len(markers)):
                result = verdict(flags, outcome, markers)
                self.assertEqual(result.returncode, 0, result.stderr)
        rejected = {
            "sequence goes back": (revised, self.NO_OUTCOME, [(1, 1, 10, 9, 8, tens), (1, 2, 3, 5, 7, hundreds)]),
            "same sequence elsewhere": (revised, self.NO_OUTCOME, [(1, 1, 10, 9, 8, tens), (1, 1, 3, 5, 8, hundreds)]),
            "start with a sequence": (revised, self.NO_OUTCOME, [(0, 1, 0, 0, 3, tens)]),
            "stop without a sequence": (revised, self.NO_OUTCOME, [(1, 1, 10, 9, 0, tens)]),
            "unchanged revision": (revised, self.NO_OUTCOME, [(1, 1, 10, 9, 8, first)]),
            "frame of a later revision": (revised, self.NO_OUTCOME, [(1, 2, 10, 9, 8, tens)]),
            "reload after the end": (revised | 32, self.end_outcome("site", 7, 1, 1, 0, 10, 9), [(1, 1, 10, 9, 8, tens)]),
            "end elsewhere at its reload": (revised | 32, self.end_outcome("site", 8, 1, 1, 0, 3, 5), [(1, 1, 10, 9, 8, tens)]),
            "end in file 1": (4 | 32, self.end_outcome("site", 4, 1, 1, 1, 10, 9), []),
            "start with events": (4 | 32, self.end_outcome(events=1), []),
            "end of a finished run": (4, self.end_outcome("site", 4, 1, 1, 0, 10, 9), []),
            "end of the AST": (32, self.end_outcome("site", 4, 1, 1, 0, 10, 9), []),
            "sequence without reloads": (4 | self.SEQUENCED, self.NO_OUTCOME, []),
            # 순번 표지와 끝난 자리는 v1에서 같은 판에 도입했으므로 순번을 담은 v1 중단 기록에는 끝난 자리가 있다.
            "sequenced stop without an end": (revised | 32, self.NO_OUTCOME, [(1, 1, 10, 9, 8, tens)])}
        for name, (flags, outcome, markers) in rejected.items():
            with self.subTest(name):
                result = verdict(flags, outcome, markers)
                self.assertEqual((result.returncode, result.stdout, result.stderr), (2, b"", self.UNSUPPORTED))
        # 해시 표기(대문자), 잘린 교체 지점과, 순번 없는(20바이트) 교체 지점을 단 끝난 자리도 거부한다.
        upper = self.single_tail([(1, 1, 10, 9, 8, tens)]).replace(sha_hex(tens), sha_hex(tens).upper())
        unnumbered = struct.pack("<I", 1) + struct.pack("<QIII", 1, 1, 10, 9) + struct.pack("<I", 0)
        for name, flags, outcome, tail in (
                ("upper-case hash", revised, self.NO_OUTCOME, upper),
                ("truncated", revised, self.NO_OUTCOME, self.single_tail([(1, 1, 10, 9, 8, tens)])[:-10]),
                ("unnumbered reloads with an end", 4 | 16 | 32, self.end_outcome("site", 9, 1, 1, 0, 10, 9), unnumbered)):
            with self.subTest(name):
                result = verdict(flags, outcome, tail=tail)
                self.assertEqual((result.returncode, result.stdout, result.stderr), (2, b"", self.UNSUPPORTED))

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_single_source_replay_keeps_the_parent_cli_bytes_outside_reloaded_and_interrupted_single_source_records(self):
        baseline = self.single_source_replay_baseline()
        if not baseline:
            self.skipTest("SALUS_BASELINE_SINGLE_SOURCE_REPLAY_COMPILER is not set")
        state = self.key_state()
        _, unseal = self.aead()
        self.write(self.SOLO)
        first = self.source.read_bytes()
        edited = first.replace(b"n + 1", b"n * 10")
        serial = itertools.count()

        def editor_session(tool, args, reload_at=None, close_at=None):
            """편집기 세션의 (채널 바이트, 종료 코드, 출력, 오류)다. 10행의 reload_at번째 정지에서 리로드하고, close_at번째
            정지에서 명령 채널을 닫는다."""
            self.source.write_bytes(first)
            channel = self.editor(*args, state=state, binary=tool)
            channel.next()
            channel.send("bp 1 10\th\tc", "panic on", "go")
            visits = 0
            while (event := channel.next()) is not None:
                if event["event"] != "site": continue
                visits += event["line"] == 10
                if event["line"] == 10 and visits == close_at:
                    channel.close()
                    break
                if event["line"] == 10 and visits == reload_at:
                    self.source.write_bytes(edited)
                    channel.send("reload " + sha_hex(edited).decode())
                    channel.next()
                channel.send("stack", "go")
            code, out, err = channel.wait()
            return channel.raw, code, out, err
        # 기록하지 않는 편집기 세션과, 리로드·중단하는 기록 세션의 편집기 채널 바이트는 직전 판과 같다(기록 파일만 다르다).
        cases = {"debug": (lambda: ["debug", "--editor", self.source], 2, None),
                 "record-reload": (lambda: ["debug", "--editor", "--record", self.source.with_name(f"r{next(serial)}.salrec"),
                                            self.source], 2, None),
                 "record-close": (lambda: ["debug", "--editor", "--record", self.source.with_name(f"r{next(serial)}.salrec"),
                                           self.source], None, 2),
                 "record-plain": (lambda: ["debug", "--editor", "--record", self.source.with_name(f"r{next(serial)}.salrec"),
                                           self.source], None, None)}
        for name, (make, reload_at, close_at) in cases.items():
            with self.subTest(editor=name):
                results = [editor_session(tool, make(), reload_at, close_at) for tool in (baseline, BINARY)]
                self.assertEqual(results[1], results[0])
        # 적용한 리로드가 없는 단일 소스 디버그 기록(터미널·편집기)과 run --record는 평문까지 같다. 그 기록의 재생(무음·터미널·
        # 편집기)도 출력과 채널 바이트가 같다.
        plain = {}
        for tool in (baseline, BINARY):
            self.source.write_bytes(first)
            made = []
            for kind, args, stdin in (("debug", ["debug", "--record"], b"b 10\nc\nbt\nc\nd 10\nc\n"),
                                      ("mir", ["run", "--engine", "mir", "--record"], b""),
                                      ("ast", ["run", "--engine", "ast", "--record"], b"")):
                target = self.source.with_name(f"{kind}-{len(plain)}.salrec")
                result = self.old(tool, *args, target, self.source, stdin=stdin, state=state)
                self.assertEqual(result.returncode, 0, result.stderr)
                made.append((kind, target))
            plain[tool] = made
        for (kind, old), (_, new) in zip(plain[baseline], plain[BINARY]):
            with self.subTest(record=kind):
                self.assertEqual(unseal(new), unseal(old))
                for args, stdin in (([], b""), (["--debug"], b"b 3\nc\nbt\nlocals\nreload\nc\nc\nc\n"), (["--info"], b""),
                                    (["--info", "--debug-sources", "1", "--summary"], b"")):
                    a, b = (self.old(tool, "replay", new, *args, stdin=stdin, state=state) for tool in (baseline, BINARY))
                    self.assertEqual((b.returncode, b.stdout, b.stderr), (a.returncode, a.stdout, a.stderr), args)
                replayed = []
                for tool in (baseline, BINARY):
                    channel = self.editor("replay", new, "--debug", "--editor", state=state, binary=tool)
                    channel.next()
                    channel.send("bp 1 3\th\tc", "go")
                    channel.drive()
                    replayed.append((channel.raw, channel.wait()))
                self.assertEqual(replayed[1], replayed[0])
        # 연결한 프로그램(v2)의 완주·여러 판·중단 기록은 평문과 --info가 직전 판과 같다.
        app = self.linked_tree(self.source.parent / "linked")
        fixture = self.source.with_name("input.txt")
        fixture.write_bytes(b"synthetic-long\nunused tail")
        linked = {}
        for tool in (baseline, BINARY):
            done, stopped = (self.source.with_name(f"{kind}-{tool == BINARY}.salrec") for kind in ("done", "stopped"))
            for target, commands in ((done, b"b 0:10\nc\nc\n"), (stopped, b"b 0:10\nc\nq\n")):
                result = self.old(tool, "debug", "--record", target, "--input", fixture, app, stdin=commands, state=state)
                self.assertEqual(result.returncode, 0, result.stderr)
            linked[tool] = (done, stopped)
        root = self.usage_twins()
        for tool in (baseline, BINARY):
            for side in ("left", "right"):
                (root / f"src/ward/{side}.sal").write_text(self.USAGE_TWIN.format(side))
            target = self.source.with_name(f"revised-{tool == BINARY}.salrec")
            self.usage_session(root, target, state, self.source.parent / f"kept-{tool == BINARY}", binary=tool)
            linked[tool] += (target,)
        for old, new in zip(linked[baseline], linked[BINARY]):
            with self.subTest(linked=new.name):
                self.assertEqual(unseal(new), unseal(old))
                for query in (["--info"], ["--info", "--debug-sources", "1"], ["--info", "--debug-sources", "1", "--summary"]):
                    a, b = (self.old(tool, "replay", new, *query, state=state) for tool in (baseline, BINARY))
                    self.assertEqual((b.returncode, b.stdout, b.stderr), (a.returncode, a.stdout, a.stderr), query)

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_single_source_end_line_stays_single_for_a_path_with_line_breaks(self):
        state = self.key_state()
        folder = self.source.parent / "two\nlines\rhere"
        folder.mkdir()
        program = folder / "solo.sal"
        program.write_text(self.SOLO, encoding="utf-8")
        record = self.source.with_name("broken-path.salrec")
        session = self.recorded("debug", "--record", record, program, stdin=b"b 10\nc\nq\n", state=state)
        self.assertEqual(session.returncode, 0, session.stderr)
        shown = os.fsencode(str(program)).replace(b"\n", b" ").replace(b"\r", b" ")
        line = b"salus: reached the end of the interrupted recording: the session stopped at " + shown + b":10:9 (task 1)\n"
        silent = self.recorded("replay", record, state=state)
        self.assertEqual((silent.returncode, silent.stdout, silent.stderr), (0, b"", line))
        channel = self.editor("replay", record, "--debug", "--editor", state=state)
        channel.next()
        channel.send("ends 1", "go")
        self.assertEqual(channel.drive(lambda e: "recordingEnd" in e)["recordingEnd"], "stop")
        channel.send("go")
        self.assertIsNone(channel.next())
        self.assertEqual(channel.wait(), (0, b"", line))

    def fifo_run(self, state, *args, timeout=5):
        """작성자 없는 FIFO가 걸린 실행이다. 제한 시간 안에 끝나야 한다(기다리면 실패)."""
        try:
            return subprocess.run([str(BINARY), *map(str, args)], capture_output=True, timeout=timeout,
                                  env=dict(os.environ, XDG_STATE_HOME=str(state)))
        except subprocess.TimeoutExpired:
            self.fail(f"salus waited on a FIFO: {args}")

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_every_replay_reads_only_the_consumed_input_and_a_zero_byte_input_never_waits(self):
        state = self.key_state()
        root = self.source.parent
        self.write(self.ASK)
        data = b"synthetic-long\nunused tail"
        fixture = root / "input.txt"
        fixture.write_bytes(data)
        # 완주 기록(run --record AST·MIR, 리로드 없는 debug --record)도 소비한 15바이트만 읽고 파이프에 정확히 뒷부분을 남긴다.
        records = {}
        for name, args, stdin in (("ast", ["run", "--engine", "ast", "--record"], b""),
                                  ("mir", ["run", "--engine", "mir", "--record"], b""),
                                  ("debug", ["debug", "--record"], b"c\n")):
            target = root / f"{name}.salrec"
            made = self.recorded(*args, target, "--input", fixture, self.source, stdin=stdin, state=state)
            self.assertEqual((made.returncode, made.stdout), (0, b"21\n"), made.stderr)
            records[name] = target
            for extra in ([], ["--engine", "mir"]):
                with self.subTest(name, extra=extra):
                    run, rest = self.piped(state, "replay", target, *extra, data=data)
                    self.assertEqual((run.returncode, run.stdout, run.stderr, rest), (0, b"21\n", b"", b"unused tail"))
        # 정규 파일에서의 진단·종료 코드는 직전 판과 같다(없는 파일, 디렉터리, 짧은 파일, 다른 바이트, 권한 없음).
        short, other, locked = root / "short.txt", root / "other.txt", root / "locked.txt"
        short.write_bytes(b"synthetic")
        other.write_bytes(b"synthetic-lonG\n")
        locked.write_bytes(data)
        locked.chmod(0)
        cases = [(root / "missing.txt", b"salus: cannot read replay input file\n"), (root, b"salus: cannot read replay input file\n"),
                 (short, b"salus: replay input has changed\n"), (other, b"salus: replay input has changed\n")]
        try:
            with open(locked, "rb"): pass
        except PermissionError:
            cases.append((locked, b"salus: cannot read replay input file\n"))
        baseline = self.single_source_replay_baseline()
        for path, message in cases:
            for name in ("ast", "debug"):
                with self.subTest(path=path.name, record=name):
                    again = self.recorded("replay", records[name], "--input", path, state=state)
                    self.assertEqual((again.returncode, again.stdout, again.stderr), (2, b"", message))
                    if baseline:
                        old = self.old(baseline, "replay", records[name], "--input", path, state=state)
                        self.assertEqual((old.returncode, old.stdout, old.stderr), (2, b"", message))
        # 소비한 입력이 0바이트인 기록(중단·완주)은 --input에 작성자 없는 FIFO를 주어도 기다리지 않는다.
        self.write(self.SOLO)
        fifo = root / "input.fifo"
        os.mkfifo(fifo)
        for name, args, stdin in (("stopped", ["debug", "--record"], b"b 10\nc\nq\n"), ("done", ["run", "--record"], b"")):
            target = root / f"empty-{name}.salrec"
            self.assertEqual(self.recorded(*args, target, self.source, stdin=stdin, state=state).returncode, 0)
            result = self.fifo_run(state, "replay", target, "--input", fifo)
            self.assertEqual(result.returncode, 0, result.stderr)

    @staticmethod
    def feed_fifo(path, data):
        """path에 FIFO를 만들고 읽는 쪽이 열면 data를 쓰는 작성자를 띄운다. 돌려준 함수는 남은 작성자를 풀어 준다."""
        import threading
        os.mkfifo(path)

        def write():
            try:
                with open(path, "wb") as sink:
                    sink.write(data)
            except BrokenPipeError:
                pass  # 읽는 쪽이 열기만 하고 읽지 않았다(저장소 재생의 비차단 확인).
        writer = threading.Thread(target=write, daemon=True)
        writer.start()

        def release():
            if writer.is_alive():
                try: os.close(os.open(path, os.O_RDONLY | os.O_NONBLOCK))
                except OSError: pass
            writer.join(5)
        return release

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_replays_read_a_manifest_start_source_or_module_given_through_a_pipe_like_the_parent_cli(self):
        # 저장소 없는 재생의 소스·매니페스트·모듈 읽기는 run·debug와 같은 일반 읽기이므로 작성자가 쓰는 FIFO(파이프)로 준
        # 원문도 읽는다. 작성자 없는 FIFO에서는 그 작성자를 기다린다(남긴 경계). 저장소 재생은 원래 경로를 기다리지 않고
        # 저장소로 넘어간다. 그 재생에서도 --source의 .salproj 매니페스트는 일반 읽기다. v2 기록은 직전 판 CLI와 대조한다.
        state = self.key_state()
        root = self.source.parent
        baseline = self.single_source_replay_baseline()
        app = self.linked_tree(root / "linked")
        fixture = root / "linked-input.txt"
        fixture.write_bytes(b"synthetic-long\nunused tail")
        stopped = root / "stopped.salrec"
        made = self.recorded("debug", "--record", stopped, "--input", fixture, app, stdin=b"b 0:10\nc\nq\n", state=state)
        self.assertEqual(made.returncode, 0, made.stderr)
        twins = self.usage_twins()
        revised, kept = root / "revised.salrec", root / "kept"
        self.usage_session(twins, revised, state, kept)
        for side in ("left", "right"):
            (twins / f"src/ward/{side}.sal").write_text(self.USAGE_TWIN.format(side))
        serial = itertools.count()

        def run(tool, record, tree, rel, how, extra):
            """tree를 복사한 사본에서 rel을 파이프(FIFO와 작성자)로 바꿔 재생한다. how가 manifest이면 그 사본의 시작 소스를
            가리키는 .salproj를 파이프로 준다."""
            copy = root / f"copy-{next(serial)}"
            shutil.copytree(tree, copy)
            entry = copy / rel[0]
            if how == "manifest":
                source = copy / "pipe.salproj"
                release = self.feed_fifo(source, f'entry "{entry}";\n'.encode())
            else:
                target = copy / rel[1]
                data = target.read_bytes()
                target.unlink()
                release = self.feed_fifo(target, data)
                source = entry
            try:
                result = self.old(tool, "replay", record, *extra, "--source", source, state=state)
            finally:
                release()
            # 사본마다 다른 경로는 같은 자리표시로 바꿔 비교한다.
            return result.returncode, result.stdout, result.stderr.replace(os.fsencode(str(copy)), b"$COPY")
        cases = [("stopped", stopped, app.parent, ("app.sal", "app.sal"), ["--input", fixture], b"read 14\n"),
                 ("revised", revised, twins, ("src/app.sal", "src/app.sal"), ["--sources-from", kept], b"2\n2\n20\n200\n")]
        for name, record, tree, (entry, _), extra, out in cases:
            module = "ward/left.sal" if name == "stopped" else "src/ward/left.sal"
            for how, rel in (("manifest", (entry, entry)), ("source", (entry, entry)), ("module", (entry, module))):
                with self.subTest(record=name, pipe=how):
                    new = run(BINARY, record, tree, rel, how, extra)
                    self.assertEqual(new[:2], (0, out), new[2])
                    if baseline:
                        self.assertEqual(new, run(baseline, record, tree, rel, how, extra))
        # 이 판부터 재생하는 v1 기록(끝난 자리를 담은 중단 기록)도 파이프로 준 시작 소스와 매니페스트를 읽는다.
        solo = root / "solo"
        solo.mkdir()
        (solo / "solo.sal").write_text(self.SOLO, encoding="utf-8")
        v1 = root / "v1.salrec"
        self.assertEqual(self.recorded("debug", "--record", v1, solo / "solo.sal", stdin=b"b 10\nc\nq\n", state=state).returncode, 0)
        line = self.reached("site", f"{solo}-copy/solo.sal:10:9")
        for how in ("source", "manifest"):
            copy = root / "solo-copy"
            shutil.rmtree(copy, ignore_errors=True)
            shutil.copytree(solo, copy)
            if how == "source":
                data = (copy / "solo.sal").read_bytes()
                (copy / "solo.sal").unlink()
                release, source = self.feed_fifo(copy / "solo.sal", data), copy / "solo.sal"
            else:
                source = copy / "pipe.salproj"
                release = self.feed_fifo(source, f'entry "{copy / "solo.sal"}";\n'.encode())
            try:
                again = self.recorded("replay", v1, "--source", source, state=state)
            finally:
                release()
            self.assertEqual((again.returncode, again.stdout, again.stderr), (0, b"", line), how)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_the_recorded_reload_line_stays_single_for_a_path_with_line_breaks(self):
        state = self.key_state()
        folder = self.source.parent / "two\nlines"
        folder.mkdir()
        program = folder / "solo.sal"
        program.write_text(self.SOLO, encoding="utf-8")
        record, kept = self.source.with_name("broken.salrec"), self.source.parent / "kept"
        edited = program.read_bytes().replace(b"n + 1", b"n * 10")
        with self.live_debugger("--record", record, "--keep-sources", kept, program=program, state=state) as (child, prompt):
            prompt("b 10")
            prompt("c")
            prompt("c")
            program.write_bytes(edited)
            self.assertIn("(revision 2)", prompt("reload"))
            child.communicate(b"d 10\nc\n", timeout=10)
        shown = str(program).replace("\n", " ")
        debugged = self.replays(record, kept, "--debug", stdin=b"c\n", state=state)
        self.assertEqual(debugged.returncode, 0, debugged.stderr)
        self.assertIn(f"(salus) [recorded reload] revision 2 applied at {shown}:10:9 (task 1)\n[program finished]\n",
                      debugged.stderr.decode())

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_replays_new_in_this_unit_read_a_regular_project_manifest_and_survive_missing_directories(self):
        state = self.key_state()
        root = self.source.parent
        self.write(self.SOLO)
        first = self.source.read_bytes()
        stopped, revised, done = (root / f"{name}.salrec" for name in ("stopped", "revised", "done"))
        kept = root / "kept"
        self.assertEqual(self.recorded("debug", "--record", stopped, self.source, stdin=b"b 10\nc\nq\n", state=state).returncode, 0)
        code, _, err = self.solo_session(revised, kept, state, [("b 10", None), ("c", None), ("c", None),
                                                                ("reload", first.decode().replace("n + 1", "n * 10")),
                                                                ("d 10\nc", None)])
        self.assertEqual(code, 0, err)
        self.write(self.SOLO)
        self.assertEqual(self.recorded("run", "--record", done, self.source, state=state).returncode, 0)
        # 없는 .salproj는 읽을 수 없는 매니페스트다(직전 판과 같은 일반 읽기. 파이프 매니페스트는 위 시험).
        missing = root / "missing.salproj"
        for target, extra in ((stopped, []), (revised, ["--sources-from", kept])):
            for manifest in (missing,):
                with self.subTest(record=target.name, manifest=manifest.name):
                    result = self.fifo_run(state, "replay", target, *extra, "--source", manifest)
                    self.assertEqual((result.returncode, result.stdout), (2, b""))
                    self.assertEqual(result.stderr, os.fsencode(f"{manifest}:1:1: [E_PROJECT_IO] cannot read the project "
                                                                f"manifest\n"))
        # 정규 매니페스트는 이전과 같이 entry를 고른다(이전 판도 재생하던 완주 기록 포함).
        (root / "solo.salproj").write_text(f'entry "{self.source.name}";\n')
        for target, extra, out in ((done, [], b"6\n"), (revised, ["--sources-from", kept], b"31\n")):
            again = self.recorded("replay", target, *extra, "--source", root / "solo.salproj", state=state)
            self.assertEqual((again.returncode, again.stdout, again.stderr), (0, out, b""), target.name)
        # 원래 시작 소스의 디렉터리가 통째로 없어도 저장소 재생은 절대 경로로 같은 결과다(다른 작업 디렉터리에서 실행).
        moved = root / "gone" / "deeper"
        moved.mkdir(parents=True)
        (moved / "solo.sal").write_bytes(first)
        relocated, relocated_kept = root / "relocated.salrec", root / "relocated kept"
        with self.live_debugger("--record", relocated, "--keep-sources", relocated_kept, program=moved / "solo.sal",
                                state=state) as (child, prompt):
            prompt("b 10")
            prompt("c")
            prompt("c")
            (moved / "solo.sal").write_bytes(first.replace(b"n + 1", b"n * 10"))
            self.assertIn("(revision 2)", prompt("reload"))
            child.communicate(b"d 10\nc\n", timeout=10)
        shutil.rmtree(root / "gone")
        elsewhere = subprocess.run([str(BINARY), "replay", relocated, "--sources-from", relocated_kept], capture_output=True,
                                   timeout=10, cwd="/", env=dict(os.environ, XDG_STATE_HOME=str(state)))
        self.assertEqual((elsewhere.returncode, elsewhere.stdout, elsewhere.stderr), (0, b"31\n", b""))
        # 연결한 프로그램도 시작 소스와 모듈의 디렉터리(src와 그 안의 ward)가 통째로 없어도 저장소로 재생한다.
        twins = self.usage_twins()
        linked, linked_kept = root / "linked.salrec", root / "linked kept"
        self.usage_session(twins, linked, state, linked_kept)
        shutil.rmtree(twins / "src")
        again = subprocess.run([str(BINARY), "replay", linked, "--sources-from", linked_kept], capture_output=True, timeout=10,
                               cwd="/", env=dict(os.environ, XDG_STATE_HOME=str(state)))
        self.assertEqual((again.returncode, again.stdout, again.stderr), (0, b"2\n2\n20\n200\n", b""))

    # ----- 끝난 자리에서 실제 실행으로 이어 가기(터미널 resume, 편집기 resumes 1·resume) ------------------------------------------
    # 중단 기록의 디버거 재생(replay --debug [--editor])은 사용자가 요청할 때만 끝난 자리에서 실제 실행으로 이어 간다. 이어 간 뒤의
    # 출력·종료 코드는 같은 프로그램을 중단 없이 debug로 실행한 것과 같고(I4), 경계는 터미널의 한 줄과 편집기의 resumed 이벤트로
    # 알린다(I3). 끝난 자리 전에는 기존 재생과 같은 대조를 거친다(I2). 기준은 기록을 쓰지 않는 공개 debug 세션이다.

    RESUMED = (b"[resumed] past the end of the recording the program runs for real: nothing from here on is replayed or "
               b"checked against the recording\n")
    OLD_PAST_END = b"the interrupted recording ends here; c, s, n and o would run the program past it (q ends the replay)\n"
    TWICE = ("module twice;\nfn step(n: i32) -> i32 {\n    let k: i32 = n + 1;\n    k\n}\nfn main() {\n"
             "    let first = io::read_line();\n    io::println(first);\n    var i: i32 = 0;\n    var total: i32 = 0;\n"
             "    while i < 3 {\n        total = total + step(i);\n        i = i + 1;\n    }\n"
             "    let second = io::read_line();\n    io::println(second);\n    io::println(total);\n}\n")

    @staticmethod
    def resume_baseline():
        """이어 가기 직전 판 CLI다(SALUS_BASELINE_RESUME_COMPILER, eca9b21. 없으면 None)."""
        return os.environ.get("SALUS_BASELINE_RESUME_COMPILER") or None

    def through(self, *args, state):
        """같은 프로그램을 중단 없이 터미널 debug로 끝까지 실행한 (종료 코드, 표준 출력, 디버거 기록의 마지막 줄)이다."""
        run = self.recorded("debug", *args, stdin=b"c\n", state=state)
        return run.returncode, run.stdout, run.stderr.replace(b"(salus) ", b"").splitlines()[-1]

    def resumed_terminal(self, record, *args, state, before=b"c\n"):
        """중단 기록을 터미널로 재생해 끝난 자리에서 resume과 c로 이어 간 ((종료 코드, 표준 출력, 디버거 기록의 마지막 줄), 디버거
        기록)이다. before는 끝난 자리까지 가는 명령이다(시작 전에 끝난 기록이면 빈 바이트)."""
        run = self.recorded("replay", record, *args, "--debug", stdin=before + b"resume\nc\n", state=state)
        text = run.stderr.replace(b"(salus) ", b"")
        return (run.returncode, run.stdout, text.splitlines()[-1]), text

    @staticmethod
    def accept_sources(channel, ready):
        """연결한 프로그램이면 소스 목록 판 1을 승인하고 source 이벤트를 받는다."""
        if ready.get("linkedSources"):
            channel.send("sources 1")
            for _ in range(ready["linkedSources"]): channel.next()

    def editor_through(self, *args, state, stdin=b""):
        """같은 프로그램을 중단 없이 편집기 debug로 끝까지 실행한 (종료 코드, 표준 출력, 표준 오류)다."""
        channel = self.editor("debug", "--editor", *args, state=state, stdin=stdin)
        self.accept_sources(channel, channel.next())
        channel.send("go")
        channel.drive()
        return channel.wait()

    def editor_resumed(self, record, *args, state, stdin=b""):
        """중단 기록을 편집기로 재생해 끝난 자리와 이어 가기를 협상하고(ends 1, resumes 1), 끝난 자리에서 resume과 go로 끝까지 간다.
        (끝난 자리 이벤트, resume의 응답, 그 뒤의 (site 수, 이벤트) 목록, (종료 코드, 표준 출력, 표준 오류))다."""
        channel = self.editor("replay", record, *args, "--debug", "--editor", state=state, stdin=stdin)
        ready = channel.next()
        self.accept_sources(channel, ready)
        if ready.get("replayReload"): channel.send("revisions 1")
        channel.send("ends 1", "resumes 1", "go")
        while (event := channel.next()) is not None:
            if "recordingEnd" in event or event["event"] == "recordingEnd": break
            if event["event"] in ("site", "panic", "data") or "recorded" in event: channel.send("go")
        channel.send("resume")
        answer = channel.next()
        channel.send("go")
        return event, answer, self.follow(channel), channel.wait()

    def assert_resumed_once(self, text):
        """디버거 기록에 끝난 자리의 머리와 이어 간 경계의 한 줄이 꼭 한 번씩, 그 순서로 있다."""
        self.assertEqual((text.count(b"[end of recording]"), text.count(self.RESUMED)), (1, 1), text)
        self.assertLess(text.index(b"[end of recording]"), text.index(self.RESUMED))

    def test_terminal_help_lists_resume_only_during_interrupted_replay_before_resuming(self):
        state = self.key_state()
        self.write(self.SOLO)
        complete = self.source.with_name("complete.salrec")
        stopped = self.source.with_name("stopped.salrec")
        live = self.recorded("debug", "--record", complete, self.source, stdin=b"help\nc\n", state=state)
        self.assertEqual((live.returncode, live.stdout), (0, b"6\n"), live.stderr)
        full = self.recorded("replay", complete, "--debug", stdin=b"help\nc\n", state=state)
        self.assertEqual((full.returncode, full.stdout), (0, b"6\n"), full.stderr)
        for run in (live, full):
            self.assertIn(b"commands:\n", run.stderr)
            self.assertNotIn(b"\n  resume ", run.stderr)

        saved = self.recorded("debug", "--record", stopped, self.source, stdin=b"b 10\nc\nc\nq\n", state=state)
        self.assertEqual(saved.returncode, 0, saved.stderr)
        replay = self.recorded("replay", stopped, "--debug", stdin=b"help\nc\nh\nresume\nhelp\nc\n", state=state)
        self.assertEqual((replay.returncode, replay.stdout), (0, b"6\n"), replay.stderr)
        self.assert_resumed_once(replay.stderr)
        before, at_end, resumed = replay.stderr.split(b"commands:\n")[1:]
        line = b"  resume        switch to live execution at the end of the interrupted recording\n"
        self.assertIn(line, before)
        self.assertIn(line, at_end)
        self.assertNotIn(b"\n  resume ", resumed)

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_resume_after_end_continues_each_kind_of_end_like_the_uninterrupted_debug_session(self):
        state = self.key_state()
        root = self.source.parent
        programs = {
            "solo": self.SOLO,
            "boom": "module boom;\nfn ratio(n: i32) -> i32 {\n    100 / n\n}\nfn main() {\n    io::println(ratio(4));\n"
                    "    io::println(ratio(0));\n}\n",
            "race": "module race;\nfn increment(cell: AtomicI32) {\n    let previous = cell.load();\n    cell.store(previous + 1);\n}\n"
                    "async fn update(cell: AtomicI32) {\n    increment(cell);\n}\nexport async fn main() -> i32 {\n"
                    "    let cell = AtomicI32::new(0);\n    task::scope(async |s| {\n        s.spawn(update(cell));\n"
                    "        s.spawn(update(cell));\n    }).await;\n    io::println(cell.load());\n    cell.load()\n}\n"}
        for name, text in programs.items():
            (root / f"{name}.sal").write_text(text, encoding="utf-8")
        solo, boom, race = (root / f"{name}.sal" for name in programs)
        # (시작 소스, 기록·기준 실행의 추가 인수, 기록 세션의 명령, 끝난 자리까지 가는 재생 명령, 기준 실행의 결과)
        cases = {"start": (solo, [], b"q\n", b"", (0, b"6\n", b"[program finished]")),
                 "site": (solo, [], b"b 10\nc\nc\nq\n", b"c\n", (0, b"6\n", b"[program finished]")),
                 "panic": (boom, [], b"panic on\nc\nq\n", b"c\n",
                           (1, b"25\n", os.fsencode(f"{boom}:3:9: [E_RUNTIME] i32 division by zero"))),
                 "data": (race, ["--schedule", "sender-first"], b"b 3\nc\nwatch cell\nc\nq\n", b"c\n",
                          (0, b"2\n", b"[program finished]"))}
        for label, (program, extra, commands, before, expected) in cases.items():
            with self.subTest(label):
                record = root / f"{label}.salrec"
                session = self.recorded("debug", "--record", record, *extra, program, stdin=commands, state=state)
                self.assertEqual(session.returncode, 0, session.stderr)
                self.assertEqual(json.loads(self.recorded("replay", record, "--info", state=state).stdout)["end"]["kind"],
                                 label)
                self.assertEqual(self.through(*extra, program, state=state), expected)
                result, text = self.resumed_terminal(record, state=state, before=before)
                self.assertEqual(result, expected, text)
                self.assert_resumed_once(text)
                end, answer, _, finished = self.editor_resumed(record, state=state)
                if label == "start":
                    self.assertEqual(end, {"event": "recordingEnd", "at": "start", "resumable": True})
                else:
                    self.assertEqual((end["event"], end["recordingEnd"], end["resumable"]),
                                     ({"site": "site", "panic": "panic", "data": "data"}[label], "stop", True))
                self.assertEqual(answer, {"event": "resumed"})
                self.assertEqual(finished, self.editor_through(*extra, program, state=state))
                self.assertEqual(finished[:2], expected[:2])

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_resume_after_end_reads_the_rest_of_the_input_file_and_eof_for_embedded_input(self):
        state = self.key_state()
        root = self.source.parent
        self.write(self.TWICE)
        fixture, consumed = root / "input.txt", root / "consumed.txt"
        fixture.write_bytes(b"alpha\nbeta\ngamma\n")
        consumed.write_bytes(b"alpha\n")
        # 두 번째 반복의 12행 정지에서 끝낸 세션은 첫 줄만 소비했다. 이어 간 뒤의 두 번째 읽기는 --input의 나머지 첫 줄이다.
        record, embedded = root / "twice.salrec", root / "embedded.salrec"
        for target, extra in ((record, []), (embedded, ["--embed-input"])):
            session = self.recorded("debug", "--record", target, *extra, "--input", fixture, self.source,
                                    stdin=b"b 12\nc\nc\nq\n", state=state)
            self.assertEqual((session.returncode, session.stdout), (0, b"alpha\n\n"), session.stderr)
        expected = (0, b"alpha\n\nbeta\n\n6\n", b"[program finished]")
        self.assertEqual(self.through("--input", fixture, self.source, state=state), expected)
        result, text = self.resumed_terminal(record, "--input", fixture, state=state)
        self.assertEqual(result, expected, text)
        self.assert_resumed_once(text)
        _, answer, _, finished = self.editor_resumed(record, "--input", fixture, state=state)
        self.assertEqual((answer, finished), ({"event": "resumed"}, self.editor_through("--input", fixture, self.source,
                                                                                         state=state)))
        # 소비한 바이트만 담은 파일, 내장 입력은 더 읽을 것이 없으므로 이어 간 읽기가 EOF다(소비한 바이트만 준 debug와 같다).
        short = self.through("--input", consumed, self.source, state=state)
        self.assertEqual(short, (0, b"alpha\n\n\n6\n", b"[program finished]"))
        for target, args in ((record, ["--input", consumed]), (embedded, [])):
            with self.subTest(target.name, args=args):
                result, text = self.resumed_terminal(target, *args, state=state)
                self.assertEqual(result, short, text)
                self.assertEqual(self.editor_resumed(target, *args, state=state)[3],
                                 self.editor_through("--input", consumed, self.source, state=state))
        # 입력을 기다리던 자리에서 끝난 기록(편집기 명령 채널의 EOF): 그 읽기가 --input의 소비한 뒤 바이트부터 받는다.
        entry, _, _ = self.waiting_tree(False)
        _, waited, _ = self.waiting_end(entry)
        target = entry.parent / "waiting.salrec"
        channel = self.editor("debug", "--editor", "--record", target, entry, state=state, stdin=None)
        channel.next()
        channel.send("go")
        self.assertIsNotNone(channel.drive(lambda e: e["event"] == "site" and e["line"] == 5))
        channel.send("go")
        channel.feed(b"ha")
        channel.drained()
        channel.close()
        self.assertEqual(channel.wait(), (0, b"waiting\n", b""))
        self.assertEqual(json.loads(self.recorded("replay", target, "--info", state=state).stdout)["end"], waited)
        rest = entry.with_name("rest.txt")
        rest.write_bytes(b"hapless\n")
        expected = self.through("--input", rest, entry, state=state)
        self.assertEqual(expected[1], b"waiting\nhapless\n\nafter\n")
        result, text = self.resumed_terminal(target, "--input", rest, state=state)
        self.assertEqual(result, expected, text)
        self.assertIn(b"[end of recording] [waiting for input] main at ", text)
        self.assert_resumed_once(text)
        end, answer, _, finished = self.editor_resumed(target, "--input", rest, state=state)
        self.assertEqual((end["recordingEnd"], end["resumable"], answer), ("input", True, {"event": "resumed"}))
        self.assertEqual(finished, self.editor_through("--input", rest, entry, state=state))

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_resume_after_end_of_linked_and_revised_recordings_keeps_the_end_state_and_its_revision(self):
        state = self.key_state()
        # 연결한 프로그램(v2): 가상 시각을 옮기기 전(0:8)에 끝낸 세션이다. 이어 간 뒤의 시각 사건은 대조하지 않는다.
        app = self.linked_tree(self.source.parent / "linked")
        fixture = self.source.with_name("input.txt")
        fixture.write_bytes(b"synthetic-long\nunused tail")
        record = self.source.with_name("linked.salrec")
        session = self.recorded("debug", "--record", record, "--input", fixture, app, stdin=b"b 0:8\nc\nq\n", state=state)
        self.assertEqual((session.returncode, session.stdout), (0, b""), session.stderr)
        expected = self.through("--input", fixture, app, state=state)
        self.assertEqual(expected, (0, b"read 14\n20\n40\n", b"[program finished]"))
        result, text = self.resumed_terminal(record, "--input", fixture, state=state)
        self.assertEqual(result, expected, text)
        self.assert_resumed_once(text)
        end, answer, _, finished = self.editor_resumed(record, "--input", fixture, state=state)
        self.assertEqual((end["source"], end["line"], end["resumable"], answer), (0, 8, True, {"event": "resumed"}))
        self.assertEqual(finished, self.editor_through("--input", fixture, app, state=state))
        # 여러 판 중단 기록(--sources-from): 첫 정지에서 판 2를 적용하고 둘째 정지에서 끝냈다. 이어 간 실행은 판 2 그대로이며,
        # 같은 세션을 끝내지 않고 계속한 기록 세션의 출력과 같다.
        root = self.usage_twins()
        left = root / "src/ward/left.sal"
        first = left.read_bytes()
        outputs = {}
        for name, last in (("stopped", b"q\n"), ("full", b"d 1:5\nc\n")):
            left.write_bytes(first)
            target, kept = self.source.with_name(f"{name}.salrec"), self.source.parent / f"{name}-kept"
            with self.live_debugger("--record", target, "--keep-sources", kept, program=root / "twins.salproj",
                                    state=state) as (child, prompt):
                prompt("b 1:5")
                prompt("c")
                left.write_bytes(first.replace(b"n + n", b"n * 10"))
                self.assertIn("(revision 2)", prompt("reload"))
                prompt("c")
                out, err = child.communicate(last, timeout=10)
            self.assertEqual(child.returncode, 0, err)
            outputs[name] = (target, kept, out)
        stopped, kept, out = outputs["stopped"]
        self.assertEqual((out, outputs["full"][2]), (b"2\n2\n", b"2\n2\n20\n4\n"))
        left.write_bytes(first)
        result, text = self.resumed_terminal(stopped, "--sources-from", kept, state=state, before=b"c\n")
        self.assertEqual(result, (0, b"2\n2\n20\n4\n", b"[program finished]"), text)
        self.assert_resumed_once(text)
        self.assertLess(text.index(b"[recorded reload] revision 2 applied"), text.index(b"[end of recording]"))
        end, answer, later, finished = self.editor_resumed(stopped, "--sources-from", kept, state=state)
        self.assertEqual((end["recordingEnd"], end["revision"], end["resumable"], answer), ("stop", 2, True, {"event": "resumed"}))
        self.assertEqual(finished, (0, b"2\n2\n20\n4\n", b""))
        # 이어 간 뒤에는 기록한 판을 더 알리지 않는다(판 2의 프레임으로 계속한다).
        self.assertEqual([e for _, e in later if e["event"] == "reloaded"], [])
        # 단일 소스(v1)의 여러 판 중단 기록: 두 번째 반복에서 판 2(n * 10)를 적용하고 판 2로 부른 step(1)의 3행에서 끝냈다.
        self.write(self.SOLO)
        solo = self.source.read_bytes()
        edited = solo.replace(b"n + 1", b"n * 10")
        script = [("b 10", None), ("c", None), ("c", None), ("reload", edited.decode()), ("d 10", None), ("b 3", None),
                  ("c", None)]
        single, single_kept = self.source.with_name("single.salrec"), self.source.parent / "single kept"
        code, out, err = self.solo_session(single, single_kept, state, script + [("q", None)])
        self.assertEqual((code, out), (0, b""), err)
        self.source.write_bytes(solo)
        code, out, err = self.solo_session(self.source.with_name("single-full.salrec"), self.source.parent / "full kept",
                                           state, script + [("d 3\nc", None)])
        self.assertEqual((code, out), (0, b"31\n"), err)
        self.source.write_bytes(solo)
        result, text = self.resumed_terminal(single, "--sources-from", single_kept, state=state)
        self.assertEqual(result, (0, b"31\n", b"[program finished]"), text)
        self.assert_resumed_once(text)
        end, answer, _, finished = self.editor_resumed(single, "--sources-from", single_kept, state=state)
        self.assertEqual((end["line"], end["revision"], end["resumable"], answer), (3, 2, True, {"event": "resumed"}))
        self.assertEqual(finished, (0, b"31\n", b""))

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_resume_requested_before_a_divergent_end_still_ends_with_the_replay_mismatch(self):
        state = self.key_state()
        seal, _ = self.aead()
        app = self.linked_tree(self.source.parent / "linked")
        texts, sources = linked_sources(app.parent)
        fixture = self.source.with_name("input.txt")
        fixture.write_bytes(b"synthetic-long\n")
        order = self.site_order(app, "--input", fixture)
        at_main = self.sequence_of(order, app, 10, 5)

        def crafted(name, outcome):
            target = self.source.with_name(name + ".salrec")
            seal(target, b"SALREC02", record_payload(app, texts, b"synthetic-long\n", sources=sources, flags=4 | 32, embed=True,
                                                     outcome=outcome, events=[(1, 3, 0)]))
            return target
        mismatch = b"salus: replay reached the end of the interrupted recording at a different place than the recording"
        # 끝난 자리에 이르기 전(그 자리를 대조할 때)의 불일치는 resume을 보내도 같은 진단과 종료 코드 2다. 이어 가지 않는다.
        for label, outcome, out, message in (
                ("an earlier sequence", self.end_outcome("site", at_main - 1, 1, 1, 0, 10, 5, events=1), b"read 14\n", mismatch),
                ("another column", self.end_outcome("site", at_main, 1, 1, 0, 10, 6, events=1), b"read 14\n", mismatch),
                ("fewer events", self.end_outcome("site", at_main, 1, 1, 0, 10, 5, events=0), b"read 14\n",
                 b"salus: Schedule replay mismatch: the scheduling events before the end of the interrupted recording "
                 b"differ from the recording."),
                ("beyond the program", self.end_outcome("site", len(order) + 1, 1, 1, 0, 10, 5, events=1),
                 b"read 14\n20\n40\n", b"salus: replay ended before reaching the end of the interrupted recording")):
            with self.subTest(label):
                target = crafted(label.replace(" ", "-"), outcome)
                plain = self.recorded("replay", target, "--debug", stdin=b"c\nc\n", state=state)
                asked = self.recorded("replay", target, "--debug", stdin=b"resume\nc\nresume\nc\nresume\nc\n", state=state)
                self.assertEqual((asked.returncode, asked.stdout, asked.stderr.splitlines()[-1]), (2, out, message), asked.stderr)
                self.assertEqual(asked.stderr.count(b"resume works only at the end of the interrupted recording\n"),
                                 asked.stderr.count(b"(salus) ") - plain.stderr.count(b"(salus) "))
                self.assertEqual(asked.stderr.count(self.RESUMED), 0)
                self.assertEqual(asked.stderr.replace(b"resume works only at the end of the interrupted recording\n", b"")
                                 .replace(b"(salus) ", b""), plain.stderr.replace(b"(salus) ", b""))
                # 편집기: 이어 가기를 협상하고 정지마다 resume을 보내도 끝난 자리가 아니므로 무시한다. 협상하지 않은 세션과 같다.
                runs = []
                for negotiation in (("ends 1", "resumes 1"), ("ends 1",)):
                    channel = self.editor("replay", target, "--debug", "--editor", state=state)
                    self.accept_sources(channel, channel.next())
                    channel.send(*negotiation, "go")
                    while (event := channel.next()) is not None:
                        if event["event"] in ("site", "panic", "data"):
                            channel.send(*(["resume"] if len(negotiation) == 2 else []), "go")
                    runs.append((channel.raw, channel.wait()))
                self.assertEqual(runs[0], runs[1])
                self.assertEqual(runs[0][1][:2], (2, out))
                self.assertEqual(runs[0][1][2].splitlines()[-1], message)

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_resume_is_explicit_and_enables_live_terminal_reload_only_after_it(self):
        state = self.key_state()
        self.write(self.SOLO)
        record = self.source.with_name("stopped.salrec")
        self.assertEqual(self.recorded("debug", "--record", record, self.source, stdin=b"b 10\nc\nc\nq\n",
                                       state=state).returncode, 0)
        # 끝난 자리 전의 resume, 끝난 자리의 진행 명령(새 거부 문구가 resume을 안내한다), resume, 두 번째 resume, 이어 간 뒤의
        # reload(실제 실행의 reload 문구), 단계 실행이 차례로 동작한다.
        fixed = self.recorded("replay", record, "--debug", stdin=b"reload\nq\n", state=state)
        refusal = fixed.stderr.replace(b"(salus) ", b"").splitlines()[1]
        self.assertTrue(refusal.startswith(b"replay uses a fixed source"), refusal)
        run = self.recorded("replay", record, "--debug", stdin=b"resume\nc\nc\ns\nn\no\nresume\nresume\nreload\ns\nbt\nc\n",
                            state=state)
        lines = run.stderr.replace(b"(salus) ", b"").splitlines(keepends=True)
        self.assertEqual((run.returncode, run.stdout), (0, b"6\n"), run.stderr)
        self.assertEqual(lines[1:], [
            b"resume works only at the end of the interrupted recording\n",
            os.fsencode(f"[end of recording] main at {self.source}:10:9 (task 1, frame 1)\n"),
            *[self.PAST_END] * 4, self.RESUMED, b"the replay already runs past the end of the recording\n", b"source is unchanged\n",
            os.fsencode(f"[step] step at {self.source}:3:5 (task 1, frame 3)\n"),
            os.fsencode(f"#0 step at {self.source}:3:5 (frame 3)\n"), os.fsencode(f"#1 main at {self.source}:10:9 (frame 1)\n"),
            b"[program finished]\n"])
        # q로 끝내면 이어 간 뒤에도 기록하지 않는 debug와 같은 마지막 줄(종료 코드 0)이고 끝난 자리의 한 줄은 없다.
        quit = self.recorded("replay", record, "--debug", stdin=b"c\nresume\nq\n", state=state)
        self.assertEqual((quit.returncode, quit.stdout, quit.stderr.replace(b"(salus) ", b"").splitlines()[-1]),
                         (0, b"", b"[session ended; program stopped]"))
        # 무음 재생에는 이어 가기가 없다(표준 입력을 명령으로 읽지 않는다).
        silent = self.recorded("replay", record, stdin=b"resume\nc\n", state=state)
        self.assertEqual((silent.returncode, silent.stdout, silent.stderr), (0, b"", self.reached("site", f"{self.source}:10:9")))
        # 기록하지 않는 일반 debug에서 resume은 이전과 같이 알 수 없는 명령이다.
        plain = self.recorded("debug", self.source, stdin=b"resume\nc\n", state=state)
        self.assertEqual(plain.stderr.replace(b"(salus) ", b"").splitlines()[1], b"unknown command; type 'help'")

        def opened(*negotiation):
            channel = self.editor("replay", record, "--debug", "--editor", state=state)
            channel.next()
            channel.send(*negotiation, "go")
            return channel
        line = self.reached("site", f"{self.source}:10:9")
        # 협상하지 않으면(ends 1만, 또는 ends 1 없이 resumes 1) resume은 무시되고 끝난 정지의 go가 이전과 같이 끝낸다.
        for negotiation in (("ends 1",), ("resumes 1", "ends 1"), ("resumes 1",)):
            with self.subTest(negotiation=negotiation):
                channel = opened(*negotiation)
                last = channel.drive(lambda e: "recordingEnd" in e)
                if "ends 1" in negotiation:
                    self.assertEqual((last["recordingEnd"], "resumable" in last), ("stop", False))
                    channel.send("resume", "stack")
                    self.assertEqual(channel.next()["event"], "stack")
                    channel.send("go")
                self.assertIsNone(channel.next())
                self.assertEqual(channel.wait(), (0, b"", line))
        # 끝난 자리 이벤트를 받은 뒤의 늦은 resumes 1도 무시한다.
        channel = opened("ends 1")
        channel.drive(lambda e: "recordingEnd" in e)
        channel.send("resumes 1", "resume", "stack")
        self.assertEqual(channel.next()["event"], "stack")
        channel.send("go")
        self.assertIsNone(channel.next())
        self.assertEqual(channel.wait(), (0, b"", line))
        # 협상한 클라이언트가 resume 없이 go를 보내면 이전과 같이 끝나고, 명령 채널의 EOF는 아무것도 쓰지 않는다.
        channel = opened("ends 1", "resumes 1")
        self.assertEqual(channel.drive(lambda e: "recordingEnd" in e)["resumable"], True)
        channel.send("go")
        self.assertIsNone(channel.next())
        self.assertEqual(channel.wait(), (0, b"", line))
        channel = opened("ends 1", "resumes 1")
        channel.drive(lambda e: "recordingEnd" in e)
        channel.close()
        self.assertEqual(channel.wait(), (0, b"", b""))
        # 이어 간 뒤의 reload는 이어 가기 전과 같은 재생 거부다. 두 번째 resume은 무시한다.
        channel = opened("ends 1", "resumes 1")
        first = channel.next()
        channel.send("reload unchecked")
        self.assertEqual(channel.next()["event"], "reloaded")
        before = channel.raw[-1]
        channel.send("go")
        channel.drive(lambda e: "recordingEnd" in e)
        channel.send("resume")
        self.assertEqual(channel.next(), {"event": "resumed"})
        channel.send("resume", "reload unchecked")
        self.assertEqual(channel.next()["event"], "reloaded")
        self.assertEqual((first["event"], channel.raw[-1]), ("site", before))
        channel.send("go")
        self.assertIsNone(channel.drive())
        self.assertEqual(channel.wait(), (0, b"6\n", b""))

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_resume_keeps_the_parent_cli_bytes_when_it_is_not_requested(self):
        baseline = self.resume_baseline()
        if not baseline:
            self.skipTest("SALUS_BASELINE_RESUME_COMPILER is not set")
        state = self.key_state()
        _, unseal = self.aead()
        root = self.source.parent
        programs = {
            "solo": self.SOLO,
            "boom": "module boom;\nfn ratio(n: i32) -> i32 {\n    100 / n\n}\nfn main() {\n    io::println(ratio(4));\n"
                    "    io::println(ratio(0));\n}\n",
            "race": "module race;\nfn increment(cell: AtomicI32) {\n    let previous = cell.load();\n    cell.store(previous + 1);\n}\n"
                    "async fn update(cell: AtomicI32) {\n    increment(cell);\n}\nexport async fn main() -> i32 {\n"
                    "    let cell = AtomicI32::new(0);\n    task::scope(async |s| {\n        s.spawn(update(cell));\n"
                    "        s.spawn(update(cell));\n    }).await;\n    io::println(cell.load());\n    cell.load()\n}\n"}
        for name, text in programs.items():
            (root / f"{name}.sal").write_text(text, encoding="utf-8")
        solo, boom, race = (root / f"{name}.sal" for name in programs)
        cases = {"start": (solo, [], b"q\n"), "site": (solo, [], b"b 10\nc\nc\nq\n"), "full": (solo, [], b"b 10\nc\nc\nc\nc\n"),
                 "panic": (boom, [], b"panic on\nc\nq\n"),
                 "data": (race, ["--schedule", "sender-first"], b"b 3\nc\nwatch cell\nc\nq\n")}
        records = {}
        # 새 명령을 쓰지 않은 기록 세션은 평문까지 직전 판과 같다. resume을 친 일반 debug도 직전 판과 같은 알 수 없는 명령이다.
        for label, (program, extra, commands) in cases.items():
            with self.subTest(record=label):
                made = []
                for tool in (baseline, BINARY):
                    target = root / f"{label}-{tool == BINARY}.salrec"
                    result = self.old(tool, "debug", "--record", target, *extra, program, stdin=commands, state=state)
                    made.append((target, (result.returncode, result.stdout, result.stderr)))
                self.assertEqual(made[1][1], made[0][1])
                self.assertEqual(unseal(made[1][0]), unseal(made[0][0]))
                records[label] = made[1][0]
                a, b = (self.old(tool, "debug", *extra, program, stdin=b"resume\nb 3\nc\nresume\nc\nc\nc\nc\nc\nc\n",
                                 state=state) for tool in (baseline, BINARY))
                self.assertEqual((b.returncode, b.stdout, b.stderr), (a.returncode, a.stdout, a.stderr))
        entry, _, _ = self.waiting_tree(False)
        records["input"] = entry.parent / "waiting.salrec"
        channel = self.waiting_session(entry, records["input"], state)
        channel.feed(b"ha")
        channel.drained()
        channel.close()
        self.assertEqual(channel.wait(), (0, b"waiting\n", b""))
        # 재생(무음·터미널·편집기)과 --info는 직전 판과 같다. 끝난 자리의 진행 거부만 resume을 안내하는 새 문구다.
        for label, record in records.items():
            with self.subTest(replay=label):
                for args, stdin in (([], b""), (["--debug"], b"c\nbt\nlocals\nq\n"), (["--debug"], b"panic on\nc\nc\n"),
                                    (["--info"], b""), (["--info", "--debug-sources", "1", "--summary"], b"")):
                    a, b = (self.old(tool, "replay", record, *args, stdin=stdin, state=state) for tool in (baseline, BINARY))
                    self.assertEqual((b.returncode, b.stdout, b.stderr),
                                     (a.returncode, a.stdout, a.stderr.replace(self.OLD_PAST_END, self.PAST_END)), args)
                    if label not in ("full",) and stdin == b"panic on\nc\nc\n":
                        self.assertEqual(a.stderr.count(self.OLD_PAST_END), 2 if label == "start" else 1, a.stderr)
                for negotiation in (["ends 1"], [], ["panic on", "ends 1"]):
                    replayed = []
                    for tool in (baseline, BINARY):
                        channel = self.editor("replay", record, "--debug", "--editor", state=state, binary=tool)
                        channel.next()
                        channel.send(*negotiation, "bp 1 3\th\tc", "go")
                        channel.drive()
                        replayed.append((channel.raw, channel.wait()))
                    self.assertEqual(replayed[1], replayed[0], negotiation)
        # 기록하지 않는 편집기 세션과 기록하는 편집기 세션의 채널 바이트도 같다(모르는 명령 resume·resumes 1은 무시한다).
        for args in (["debug", "--editor", solo], ["debug", "--editor", "--record", root / "editor-{}.salrec", solo]):
            sessions = []
            for tool in (baseline, BINARY):
                channel = self.editor(*[str(a).format(tool == BINARY) for a in args], state=state, binary=tool)
                channel.next()
                channel.send("resumes 1", "bp 1 10\th\tc", "go")
                visits = 0
                while (event := channel.next()) is not None:
                    if event["event"] != "site": continue
                    visits += event["line"] == 10
                    if visits == 2:
                        channel.close()
                        break
                    channel.send("resume", "stack", "go")
                sessions.append((channel.raw, channel.wait()))
            self.assertEqual(sessions[1], sessions[0], args)
        self.assertEqual(unseal(root / "editor-True.salrec"), unseal(root / "editor-False.salrec"))

    FIVE = ("module five;\nfn main() {\n    var i: i32 = 0;\n    var total: i32 = 0;\n    while i < 5 {\n"
            "        total = total + i;\n        i = i + 1;\n    }\n    io::println(total);\n}\n")

    def piped_input(self, *args, data, stdin, state):
        """--input /dev/fd/N으로 파이프의 바이트를 공급한 실행이다(터미널 명령은 표준 입력)."""
        reader, writer = os.pipe()
        try:
            os.write(writer, data)
            os.close(writer)
            return subprocess.run([str(BINARY), *map(str, args), "--input", f"/dev/fd/{reader}"], input=stdin,
                                  capture_output=True, timeout=12, pass_fds=(reader,),
                                  env=dict(os.environ, XDG_STATE_HOME=str(state)))
        finally:
            os.close(reader)

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_resume_after_end_reads_on_after_an_eof_seen_at_the_end_of_the_consumed_prefix(self):
        state = self.key_state()
        root = self.source.parent
        self.write(self.TWICE)
        # 줄 중간: 기록 세션의 첫 읽기가 줄 끝 없는 `alpha`에서 EOF를 보았다. 이어 간 두 번째 읽기는 나머지 `beta\n`이다.
        # 줄 끝: 첫 읽기가 `alpha\n`에서 끝났다. 두 경우 모두 정규 파일과 파이프가 같다.
        middle, whole = root / "middle.txt", root / "whole.txt"
        middle.write_bytes(b"alpha")
        whole.write_bytes(b"alphabeta\n")
        lines = root / "lines.txt"
        lines.write_bytes(b"alpha\nbeta\n")
        cases = {"middle": (middle, b"alphabeta\n", b"alpha\nbeta\n\n6\n"),
                 "line end": (lines, b"alpha\nbeta\n", b"alpha\n\nbeta\n\n6\n")}
        for label, (recorded_input, data, expected) in cases.items():
            with self.subTest(label):
                record = root / f"{label}.salrec"
                session = self.recorded("debug", "--record", record, "--input", recorded_input, self.source,
                                        stdin=b"b 12\nc\nc\nq\n", state=state)
                self.assertEqual(session.returncode, 0, session.stderr)
                given = root / f"{label}-given.txt"
                given.write_bytes(data)
                result, text = self.resumed_terminal(record, "--input", given, state=state)
                self.assertEqual(result, (0, expected, b"[program finished]"), text)
                piped = self.piped_input("replay", record, "--debug", data=data, stdin=b"c\nresume\nc\n", state=state)
                self.assertEqual((piped.returncode, piped.stdout), (0, expected), piped.stderr)
                self.assertEqual(self.editor_resumed(record, "--input", given, state=state)[3], (0, expected, b""))
                # 이어 가지 않는 재생은 그대로다(앞부분의 끝에서 끝난다).
                plain = self.recorded("replay", record, "--input", given, "--debug", stdin=b"c\nq\n", state=state)
                self.assertEqual((plain.returncode, plain.stdout), (0, expected[:len(b"alpha\n") + (label == "line end")]))
        # 줄 끝에서 끝난 기록은 같은 파일로 중단 없이 debug한 것과도 같다.
        self.assertEqual(self.through("--input", lines, self.source, state=state),
                         (0, b"alpha\n\nbeta\n\n6\n", b"[program finished]"))
        # 입력 대기의 끝(편집기 명령 채널의 EOF): 파이프로 준 나머지도 정규 파일과 같다.
        entry, _, _ = self.waiting_tree(False)
        target = entry.parent / "waiting.salrec"
        channel = self.editor("debug", "--editor", "--record", target, entry, state=state, stdin=None)
        channel.next()
        channel.send("go")
        self.assertIsNotNone(channel.drive(lambda e: e["event"] == "site" and e["line"] == 5))
        channel.send("go")
        channel.feed(b"ha")
        channel.drained()
        channel.close()
        self.assertEqual(channel.wait(), (0, b"waiting\n", b""))
        rest = entry.with_name("rest.txt")
        rest.write_bytes(b"hapless\n")
        expected = self.through("--input", rest, entry, state=state)
        self.assertEqual(expected[1], b"waiting\nhapless\n\nafter\n")
        piped = self.piped_input("replay", target, "--debug", data=b"hapless\n", stdin=b"c\nresume\nc\n", state=state)
        self.assertEqual((piped.returncode, piped.stdout, piped.stderr.replace(b"(salus) ", b"").splitlines()[-1]),
                         expected)

    def breakpoint_values(self, text):
        """디버거 기록의 locals에 나온 i 값 목록이다."""
        return [int(value) for value in re.findall(rb"  i: i32 = (-?\d+)\n", text)]

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_resume_after_end_counts_the_end_stop_as_a_breakpoint_visit_like_the_uninterrupted_session(self):
        state = self.key_state()
        baseline = self.resume_baseline()
        self.write(self.FIVE)
        record = self.source.with_name("five.salrec")
        # 6행의 두 번째 방문(i = 1)에서 끝낸 세션이다.
        self.assertEqual(self.recorded("debug", "--record", record, self.source, stdin=b"b 6\nc\nc\nq\n",
                                       state=state).returncode, 0)
        # (중단점 규칙, 편집기 bp의 적중·조건 필드, 끝난 자리 뒤의 정지에서 본 i)
        cases = {"hit %2": ("%2", "", [3]), "hit >=2": (">=2", "", [2, 3, 4]), "hit >=4": (">=4", "", [3, 4]),
                 "if i == 3": ("", "i == 3", [3]), "hit %2 if i >= 1": ("%2", "i >= 1", [2, 4])}
        for spec, (hit, condition, after) in cases.items():
            with self.subTest(spec):
                plain = self.recorded("debug", self.source, stdin=f"b 6 {spec}\n".encode() + b"c\nlocals\n" * 8, state=state)
                values = self.breakpoint_values(plain.stderr)
                self.assertEqual([v for v in values if v > 1], after, plain.stderr)
                run = self.recorded("replay", record, "--debug", stdin=f"b 6 {spec}\nc\nlocals\nresume\n".encode() +
                                    b"c\nlocals\n" * 8, state=state)
                self.assertEqual((run.returncode, run.stdout), (0, b"10\n"), run.stderr)
                self.assertEqual(self.breakpoint_values(run.stderr), [1] + after, run.stderr)
                # 편집기: 정지마다 match를 묻는 클라이언트(확장과 같다)의 정지 순서도 일반 debug와 같다.
                stops = []
                for args, resume in ((["debug", "--editor", self.source], False),
                                     (["replay", record, "--debug", "--editor"], True)):
                    channel = self.editor(*args, state=state)
                    channel.next()
                    channel.send(*(["ends 1", "resumes 1"] if resume else []), f"bp 1 6\th{hit}\tc{condition}", "go")
                    seen = []
                    while (event := channel.next()) is not None:
                        if event["event"] == "bound":
                            continue
                        if event["event"] == "site" and event["line"] == 6:
                            channel.send("match")
                            matched = channel.next()
                            channel.send("stack")
                            frame = channel.next()["frames"][0]
                            value = int(next(l["value"] for l in frame["locals"] if l["name"] == "i"))
                            if matched["ids"] or "recordingEnd" in event: seen.append(value)
                            if "recordingEnd" in event:
                                channel.send("resume")
                                self.assertEqual(channel.next(), {"event": "resumed"})
                        if event["event"] in ("site", "panic", "data"): channel.send("go")
                    self.assertEqual(channel.wait()[:2], (0, b"10\n"))
                    stops.append(seen)
                self.assertEqual([[v for v in stops[0] if v > 1], stops[1]], [after, [1] + after])
        # 끝난 정지 방문의 조건 오류는 이어 갈 때 한 번 알린다. 이어 가지 않으면 이전과 같이 알리지 않는다.
        broken = b"b 6 if total / (i - 1) > 100\n"
        error = b"condition error on line 6; skipped this visit\n"
        plain = self.recorded("debug", self.source, stdin=broken + b"c\n", state=state)
        self.assertEqual(plain.stderr.count(error), 1, plain.stderr)
        run = self.recorded("replay", record, "--debug", stdin=broken + b"c\nresume\nc\n", state=state)
        self.assertEqual(run.stderr.count(error), 1, run.stderr)
        self.assertLess(run.stderr.index(self.RESUMED), run.stderr.index(error))
        quiet = self.recorded("replay", record, "--debug", stdin=broken + b"c\nq\n", state=state)
        self.assertEqual(quiet.stderr.count(error), 0, quiet.stderr)
        if baseline:
            old = self.old(baseline, "replay", record, "--debug", stdin=broken + b"c\nlocals\nq\n", state=state)
            new = self.recorded("replay", record, "--debug", stdin=broken + b"c\nlocals\nq\n", state=state)
            self.assertEqual((new.returncode, new.stdout, new.stderr), (old.returncode, old.stdout, old.stderr))

    # ----- 이어 간 세션을 새 기록으로 남기기(replay R --debug [--editor] --record NEW) -----------------------------------------
    # 끝난 자리에서 이어 간 세션 전체(프로그램 시작부터 세션의 끝까지)를 새 기록으로 남긴다. 새 기록은 같은 세션을 중단 없이
    # debug --record로 기록한 것과 평문까지 같고(I3), 그 재생(무음·터미널·편집기)은 이어 간 세션과 같다(I4). 원 기록·키·원문
    # 저장소는 바뀌지 않으며(I2), 이어 가지 않으면 새 기록을 남기지 않고 한 줄로 알린다(I5). 옵션을 쓰지 않은 동작은 96f646e과
    # 같다(I1, SALUS_BASELINE_RECORD_RESUMED_COMPILER).

    NOT_SAVED = b"salus: no recording was saved: the replay did not resume past the end of the interrupted recording\n"
    RECORD_RESUMED_USAGE = (b"salus: replay --record requires --debug and an interrupted recording that records where it "
                            b"ended\n")
    RACE = ("module race;\nfn increment(cell: AtomicI32) {\n    let previous = cell.load();\n    cell.store(previous + 1);\n}\n"
            "async fn update(cell: AtomicI32) {\n    increment(cell);\n}\nexport async fn main() -> i32 {\n"
            "    let cell = AtomicI32::new(0);\n    task::scope(async |s| {\n        s.spawn(update(cell));\n"
            "        s.spawn(update(cell));\n    }).await;\n    io::println(cell.load());\n    cell.load()\n}\n")
    BOOM = ("module boom;\nfn ratio(n: i32) -> i32 {\n    100 / n\n}\nfn main() {\n    io::println(ratio(4));\n"
            "    io::println(ratio(0));\n}\n")

    @staticmethod
    def record_resumed_baseline():
        """이어 간 세션 기록 직전 판 CLI다(SALUS_BASELINE_RECORD_RESUMED_COMPILER, 96f646e. 없으면 None)."""
        return os.environ.get("SALUS_BASELINE_RECORD_RESUMED_COMPILER") or None

    @staticmethod
    def bytes_under(*paths):
        """파일, 또는 디렉터리 아래 모든 파일의 {경로: 바이트}다. 세션 전후를 대조한다(I2, I5의 키)."""
        seen = {}
        for path in map(Path, paths):
            for item in [path] if path.is_file() else sorted(path.rglob("*")):
                if item.is_file(): seen[str(item)] = item.read_bytes()
        return seen

    def resumed_record(self, record, target, *args, state, before=b"c\n", after=b"c\n"):
        """중단 기록을 터미널로 재생해 끝난 자리에서 resume으로 이어 가며 target에 새 기록을 남긴 실행이다."""
        return self.recorded("replay", record, *args, "--debug", "--record", target, stdin=before + b"resume\n" + after,
                             state=state)

    @staticmethod
    def last_line(text):
        lines = text.replace(b"(salus) ", b"").splitlines()
        return lines[-1] if lines else b""

    def replays_of(self, target, *args, state):
        """기록의 무음 재생, 터미널 --debug 재생(c), 편집기 재생(go)의 (종료 코드, 표준 출력, 표준 오류의 마지막 줄) 목록이다."""
        silent = self.recorded("replay", target, *args, state=state)
        debug = self.recorded("replay", target, *args, "--debug", stdin=b"c\n", state=state)
        channel = self.editor("replay", target, *args, "--debug", "--editor", state=state)
        ready = channel.next()
        self.accept_sources(channel, ready)
        if ready.get("replayReload"): channel.send("revisions 1")
        channel.send("go")
        self.follow(channel)
        code, out, err = channel.wait()
        return [(run.returncode, run.stdout, self.last_line(run.stderr)) for run in (silent, debug)] + \
            [(code, out, self.last_line(err))]

    def assert_same_recording(self, target, reference, *args, state, unseal):
        """새 기록이 기준 기록과 평문이 같고, --info와 세 프런트엔드의 재생이 같다. 재생 결과 목록을 돌려준다."""
        self.assertEqual(unseal(target), unseal(reference))
        info = [json.loads(self.recorded("replay", record, "--info", state=state).stdout) for record in (target, reference)]
        self.assertEqual(info[0], info[1])
        replays = self.replays_of(target, *args, state=state)
        self.assertEqual(replays, self.replays_of(reference, *args, state=state))
        return info[0], replays

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_record_resumed_saves_each_kind_of_end_as_the_recording_of_the_uninterrupted_session(self):
        state = self.key_state()
        _, unseal = self.aead()
        root = self.source.parent
        for name, text in (("solo", self.SOLO), ("boom", self.BOOM), ("race", self.RACE)):
            (root / f"{name}.sal").write_text(text, encoding="utf-8")
        solo, boom, race = (root / f"{name}.sal" for name in ("solo", "boom", "race"))
        entry, _, _ = self.waiting_tree(False)
        rest = entry.with_name("rest.txt")
        rest.write_bytes(b"hapless\n")
        # (시작 소스, 기록·기준 실행의 추가 인수, 끝난 자리까지 가는 재생 명령, 이어 간 세션의 결과, 재생 인수)
        cases = {"start": (solo, [], b"", (0, b"6\n", b"[program finished]"), []),
                 "site": (solo, [], b"c\n", (0, b"6\n", b"[program finished]"), []),
                 "panic": (boom, [], b"c\n", (1, b"25\n", os.fsencode(f"{boom}:3:9: [E_RUNTIME] i32 division by zero")), []),
                 "data": (race, ["--schedule", "sender-first"], b"c\n", (0, b"2\n", b"[program finished]"), []),
                 "input": (entry, ["--embed-input", "--input", rest], b"c\n",
                           (0, b"waiting\nhapless\n\nafter\n", b"[program finished]"), ["--input", rest])}
        commands = {"start": b"q\n", "site": b"b 10\nc\nc\nq\n", "panic": b"panic on\nc\nq\n",
                    "data": b"b 3\nc\nwatch cell\nc\nq\n"}
        for label, (program, extra, before, expected, given) in cases.items():
            with self.subTest(label):
                record = root / f"{label}.salrec"
                if label == "input":
                    # 입력을 기다리던 자리에서 끝난 편집기 기록 세션이다(소비한 `ha`를 담는다). 이음매가 한 읽기의 중간이다.
                    channel = self.waiting_session(entry, record, state)
                    channel.feed(b"ha")
                    channel.drained()
                    channel.close()
                    self.assertEqual(channel.wait(), (0, b"waiting\n", b""))
                else:
                    session = self.recorded("debug", "--record", record, *extra, program, stdin=commands[label], state=state)
                    self.assertEqual(session.returncode, 0, session.stderr)
                self.assertEqual(json.loads(self.recorded("replay", record, "--info", state=state).stdout)["end"]["kind"],
                                 label)
                # 기준: 같은 프로그램을 중단 없이 기록한 세션이다(입력 대기의 기준은 그 나머지까지 준 입력이다).
                reference = root / f"{label}-reference.salrec"
                whole = self.recorded("debug", "--record", reference, *extra, program, stdin=b"c\n", state=state)
                self.assertEqual((whole.returncode, whole.stdout, self.last_line(whole.stderr)), expected, whole.stderr)
                kept = self.bytes_under(record, state)
                target = root / f"{label}-resumed.salrec"
                run = self.resumed_record(record, target, *given, state=state, before=before)
                text = run.stderr.replace(b"(salus) ", b"")
                self.assertEqual((run.returncode, run.stdout, text.splitlines()[-1]), expected, text)
                self.assert_resumed_once(text)
                self.assertEqual(text.count(b"no recording was saved"), 0, text)
                self.assertEqual(self.bytes_under(record, state), kept)
                info, replays = self.assert_same_recording(target, reference, state=state, unseal=unseal)
                self.assertNotIn("interrupted", info)
                self.assertEqual([replay[:2] for replay in replays], [expected[:2]] * 3)
                self.assertEqual(replays[1][2], expected[2])
                # 편집기: 같은 협상(ends 1, resumes 1)과 resume으로 이어 간 세션도 같은 기록이다.
                editor_target = root / f"{label}-editor.salrec"
                _, answer, _, finished = self.editor_resumed(record, *given, "--record", editor_target, state=state)
                self.assertEqual(answer, {"event": "resumed"})
                self.assertEqual(finished[:2], expected[:2])
                self.assertEqual(unseal(editor_target), unseal(reference))
                # 이어 간 바로 그 자리에서 끝낸 세션은 원 기록과 평문이 같다(이음매에서 사건·입력이 빠지거나 겹치지 않는다).
                again = root / f"{label}-again.salrec"
                stopped = self.resumed_record(record, again, *given, state=state, before=before, after=b"q\n")
                self.assertEqual(stopped.returncode, 0, stopped.stderr)
                self.assertEqual(unseal(again), unseal(record))
                self.assertEqual(self.bytes_under(record, state), kept)
                if label == "input":
                    with self.live_debugger(*given, replay=record, state=state) as (child, prompt):
                        self.assertIn("[end of recording]", prompt("c"))
                        self.assertIn("[resumed]", prompt("resume"))
                        self.assertIn("continue to a debugger stop before reloading", prompt("reload"))
                        prompt("b 8")
                        self.assertIn("[breakpoint]", prompt("c"))
                        entry.write_bytes(entry.read_bytes().replace(b"100 / (n - 5) - 25", b"105 / (n - 5) - 25"))
                        self.assertIn("(revision 2)", prompt("reload"))
                        out, err = child.communicate(b"c\n", timeout=10)
                    self.assertEqual((child.returncode, out), expected[:2], err)

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_record_resumed_chains_interruptions_of_a_multi_task_session_until_the_run_to_the_end(self):
        state = self.key_state()
        _, unseal = self.aead()
        root = self.source.parent
        race = root / "race.sal"
        race.write_text(self.RACE, encoding="utf-8")
        order = ["--schedule", "sender-first"]
        # 기준: 같은 세션을 중단 없이 기록하며 3행의 첫 번째·두 번째 방문(두 태스크)에서 멈춘 기록과 끝까지 간 기록이다.
        references = {}
        for name, commands in (("first", b"b 3\nc\nq\n"), ("second", b"b 3\nc\nc\nq\n"), ("whole", b"c\n")):
            references[name] = root / f"{name}.salrec"
            made = self.recorded("debug", "--record", references[name], *order, race, stdin=commands, state=state)
            self.assertEqual(made.returncode, 0, made.stderr)
        expected = self.through(*order, race, state=state)
        self.assertEqual(expected, (0, b"2\n", b"[program finished]"))
        # 중단 → 이어 가며 기록 → 다시 중단: 첫 방문의 끝에서 이어 가 두 번째 방문(다른 태스크)에서 끝낸 새 중단 기록이다.
        again = root / "again.salrec"
        run = self.resumed_record(references["first"], again, state=state, before=b"b 3\nc\n", after=b"c\nq\n")
        self.assertEqual((run.returncode, run.stdout), (0, b""), run.stderr)
        self.assertIn(b"[session ended; program stopped]", run.stderr)
        info, replays = self.assert_same_recording(again, references["second"], state=state, unseal=unseal)
        self.assertEqual((info["interrupted"], info["end"]["kind"], info["end"]["line"]), (True, "site", 3))
        self.assertGreater(info["events"], json.loads(self.recorded("replay", references["first"], "--info",
                                                                    state=state).stdout)["events"])
        self.assertEqual([replay[:2] for replay in replays], [(0, b"")] * 3)
        # 그 새 기록을 재생해 이어 가며 기록 → 끝까지: 마지막 기록의 재생이 중단 없는 실행과 같다(터미널과 편집기).
        final = root / "final.salrec"
        run = self.resumed_record(again, final, state=state)
        self.assertEqual((run.returncode, run.stdout, self.last_line(run.stderr)), expected, run.stderr)
        _, replays = self.assert_same_recording(final, references["whole"], state=state, unseal=unseal)
        self.assertEqual([replay[:2] for replay in replays], [expected[:2]] * 3)
        editor_final = root / "editor-final.salrec"
        _, answer, _, finished = self.editor_resumed(again, "--record", editor_final, state=state)
        self.assertEqual((answer, finished), ({"event": "resumed"}, self.editor_through(*order, race, state=state)))
        self.assertEqual(unseal(editor_final), unseal(references["whole"]))
        # 편집기로 이어 간 세션을 다시 중단(명령 채널의 EOF)해도 같은 규칙의 중단 기록이다.
        stopped = root / "editor-stopped.salrec"
        channel = self.editor("replay", references["first"], "--debug", "--editor", "--record", stopped, state=state)
        channel.next()
        channel.send("ends 1", "resumes 1", "bp 1 3\th\tc", "go")
        end = channel.drive(lambda e: "recordingEnd" in e)
        self.assertEqual((end["line"], end["resumable"]), (3, True))
        channel.send("resume")
        self.assertEqual(channel.next(), {"event": "resumed"})
        channel.send("go")
        self.assertEqual(channel.drive(lambda e: e["event"] == "site" and e["line"] == 3)["line"], 3)
        channel.close()
        self.assertEqual(channel.wait()[:2], (0, b""))
        self.assertEqual(unseal(stopped), unseal(references["second"]))

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_record_resumed_keeps_every_consumed_byte_without_a_boundary(self):
        state = self.key_state()
        _, unseal = self.aead()
        root = self.source.parent
        self.write(self.TWICE)
        fixture, consumed = root / "input.txt", root / "consumed.txt"
        fixture.write_bytes(b"alpha\nbeta\ngamma\n")
        consumed.write_bytes(b"alpha\n")
        stop = b"b 12\nc\nc\nq\n"
        record, embedded = root / "twice.salrec", root / "embedded.salrec"
        for target, extra in ((record, []), (embedded, ["--embed-input"])):
            session = self.recorded("debug", "--record", target, *extra, "--input", fixture, self.source, stdin=stop,
                                    state=state)
            self.assertEqual((session.returncode, session.stdout), (0, b"alpha\n\n"), session.stderr)

        def reference(name, *args):
            target = root / f"{name}-reference.salrec"
            made = self.recorded("debug", "--record", target, *args, self.source, stdin=b"c\n", state=state)
            self.assertEqual(made.returncode, 0, made.stderr)
            return target
        # 외부 입력: 새 기록은 세션 전체에서 소비한 바이트(alpha·beta 두 줄)의 지문이다. 재생에는 같은 --input이 필요하다.
        target = root / "external.salrec"
        run = self.resumed_record(record, target, "--input", fixture, state=state)
        self.assertEqual((run.returncode, run.stdout), (0, b"alpha\n\nbeta\n\n6\n"), run.stderr)
        info, replays = self.assert_same_recording(target, reference("external", "--input", fixture), "--input", fixture,
                                                   state=state, unseal=unseal)
        self.assertEqual(info["input"], "external")
        self.assertEqual({replay[:2] for replay in replays}, {(0, b"alpha\n\nbeta\n\n6\n")})
        refused = self.recorded("replay", target, "--input", consumed, state=state)
        self.assertEqual((refused.returncode, refused.stderr), (2, b"salus: replay input has changed\n"))
        # 파이프로 준 입력도 같다(소비한 앞부분을 읽은 디스크립터를 이어 읽는다).
        piped = root / "piped.salrec"
        run = self.piped_input("replay", record, "--debug", "--record", piped, data=fixture.read_bytes(),
                               stdin=b"c\nresume\nc\n", state=state)
        self.assertEqual((run.returncode, run.stdout), (0, b"alpha\n\nbeta\n\n6\n"), run.stderr)
        self.assertEqual(unseal(piped), unseal(target))
        # 내장 입력: 새 기록도 소비한 바이트를 담는다. --input이 없으면 이어 간 읽기가 EOF이고, 주면 그 나머지를 읽어 담는다.
        for name, args, given in (("embedded", [], consumed), ("embedded-given", ["--input", fixture], fixture)):
            with self.subTest(name):
                target = root / f"{name}-resumed.salrec"
                run = self.resumed_record(embedded, target, *args, state=state)
                self.assertEqual(run.returncode, 0, run.stderr)
                info, replays = self.assert_same_recording(target, reference(name, "--embed-input", "--input", given),
                                                           state=state, unseal=unseal)
                self.assertEqual(info["input"], "embedded")
                self.assertEqual({replay[:2] for replay in replays}, {(0, run.stdout)})
        # EOF를 보았어도 그 뒤 소비한 바이트가 없으면 이전 평문과 같다.
        middle = root / "middle.txt"
        middle.write_bytes(b"alpha")
        cut, target = root / "cut.salrec", root / "cut-same.salrec"
        session = self.recorded("debug", "--record", cut, "--input", middle, self.source, stdin=stop, state=state)
        self.assertEqual((session.returncode, session.stdout), (0, b"alpha\n"), session.stderr)
        plain = self.recorded("replay", cut, "--input", middle, "--debug", stdin=b"c\nresume\nc\n", state=state)
        run = self.resumed_record(cut, target, "--input", middle, state=state)
        self.assertEqual((run.returncode, run.stdout, run.stderr), (0, b"alpha\n\n6\n", plain.stderr))
        self.assert_same_recording(target, reference("cut", "--input", middle), "--input", middle, state=state,
                                   unseal=unseal)

    def boundary_program(self, reads, *, linked=False):
        """읽기 하나를 한 줄에 놓고, 그 줄 번호로 중단할 수 있게 한다."""
        header = "module input_session;\n"
        if linked:
            self.source.with_name("emit.sal").write_text(
                "module emit;\nexport fn show(line: str) { io::println(line); }\n", encoding="utf-8")
            header += "import emit;\n"
        show = "emit::show" if linked else "io::println"
        self.write(header + "fn main() {\n" + f"    {show}(io::read_line());\n" * reads + "}\n")
        return header.count("\n") + 2

    @staticmethod
    def boundary_tail(*boundaries):
        return struct.pack("<I", len(boundaries)) + b"".join(struct.pack("<IQ", *pair) for pair in boundaries)

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_record_resumed_replays_input_boundaries_in_all_frontends(self):
        state = self.key_state()
        _, unseal = self.aead()
        root = self.source.parent
        for prefix, reads, expected in ((b"alpha", 1, b"alpha\nbeta\n\n"),
                                        (b"alpha\n", 3, b"alpha\n\n\n\nbeta\n\n"),
                                        (b"", 1, b"\nbeta\n\n")):
            for linked, embed in itertools.product((False, True), repeat=2):
                with self.subTest(prefix=prefix, linked=linked, embed=embed):
                    line = self.boundary_program(reads + 1, linked=linked) + reads
                    stem = f"boundary-{len(prefix)}-{linked}-{embed}"
                    early, full = root / f"{stem}.early", root / f"{stem}.full"
                    early.write_bytes(prefix)
                    full.write_bytes(prefix + b"beta\nunused\n")
                    cut, new, editor_new = (root / f"{stem}-{name}.salrec" for name in ("cut", "new", "editor"))
                    session = self.recorded("debug", "--record", cut, *(["--embed-input"] if embed else []),
                                            "--input", early, self.source, stdin=f"b {line}\nc\nq\n".encode(),
                                            state=state)
                    self.assertEqual(session.returncode, 0, session.stderr)
                    kept = self.bytes_under(cut, state)
                    plain = self.recorded("replay", cut, "--input", full, "--debug", stdin=b"c\nresume\nc\n", state=state)
                    run = self.resumed_record(cut, new, "--input", full, state=state)
                    self.assertEqual((run.returncode, run.stdout, run.stderr), (0, expected, plain.stderr))
                    end, answer, _, finished = self.editor_resumed(cut, "--input", full, "--record", editor_new,
                                                                   state=state)
                    self.assertEqual((end["recordingEnd"], end["line"], answer, finished),
                                     ("stop", line, {"event": "resumed"}, (0, expected, b"")))
                    self.assertEqual(unseal(editor_new), unseal(new))
                    given = [] if embed else ["--input", full]
                    self.assertEqual(self.replays_of(new, *given, state=state),
                                     [(0, expected, b""), (0, expected, b"[program finished]"), (0, expected, b"")])
                    info = self.recorded("replay", new, "--info", state=state)
                    want = {"version": 2 if linked else 1, "engine": "mir",
                            "input": "embedded" if embed else "external", "events": 0}
                    if linked:
                        want.update(sources=2, debugger=False)
                    want["inputBoundaries"] = 1
                    self.assertEqual((info.returncode, info.stdout, info.stderr),
                                     (0, (json.dumps(want, separators=(",", ":")) + "\n").encode(), b""))
                    self.assertEqual(unseal(new)[1][-16:], self.boundary_tail((len(prefix), reads)))
                    self.assertEqual(self.bytes_under(cut, state), kept)

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_record_resumed_chains_multiple_input_boundaries_and_keeps_sources(self):
        state = self.key_state()
        _, unseal = self.aead()
        root = self.source.parent
        first = self.boundary_program(3)
        input_file = root / "input.txt"
        input_file.write_bytes(b"alpha")
        cut, again, final = (root / f"{name}.salrec" for name in ("cut", "again", "final"))
        run = self.recorded("debug", "--record", cut, "--input", input_file, self.source,
                            stdin=f"b {first + 1}\nc\nq\n".encode(), state=state)
        self.assertEqual((run.returncode, run.stdout), (0, b"alpha\n"), run.stderr)
        input_file.write_bytes(b"alphabet")
        run = self.resumed_record(cut, again, "--input", input_file, state=state,
                                  after=f"b {first + 2}\nc\nq\n".encode())
        self.assertEqual((run.returncode, run.stdout), (0, b"alpha\nbet\n"), run.stderr)
        stopped = self.recorded("replay", again, "--input", input_file, state=state)
        where = f"{self.source}:{first + 2}:5"
        self.assertEqual((stopped.returncode, stopped.stdout, stopped.stderr),
                         (0, b"alpha\nbet\n", self.reached("site", where)))
        input_file.write_bytes(b"alphabetgamma\n")
        run = self.resumed_record(again, final, "--input", input_file, state=state)
        expected = b"alpha\nbet\ngamma\n\n"
        self.assertEqual((run.returncode, run.stdout), (0, expected), run.stderr)
        self.assertEqual(self.replays_of(final, "--input", input_file, state=state),
                         [(0, expected, b""), (0, expected, b"[program finished]"), (0, expected, b"")])
        self.assertEqual(unseal(final)[1][-28:], self.boundary_tail((5, 1), (8, 2)))
        store = root / "store"
        store.mkdir()
        (store / sha_hex(self.source.read_bytes()).decode()).write_bytes(self.source.read_bytes())
        report = self.recorded("sources", store, "--keep", again, "--keep", final, "--prune", state=state)
        self.assertEqual((report.returncode, report.stderr), (0, b""))
        self.assertEqual(list(store.iterdir()), [store / sha_hex(self.source.read_bytes()).decode()])

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_input_boundaries_are_rejected_by_the_parent_reader(self):
        baseline = os.environ.get("SALUS_BASELINE_INPUT_BOUNDARIES_COMPILER")
        if not baseline:
            self.skipTest("SALUS_BASELINE_INPUT_BOUNDARIES_COMPILER is not set")
        state = self.key_state()
        seal, _ = self.aead()
        for linked in (False, True):
            self.boundary_program(2, linked=linked)
            texts = [self.source.read_bytes()]
            if linked:
                texts.append(self.source.with_name("emit.sal").read_bytes())
            sources = [(name, sha_hex(text)) for name, text in zip((b"", b"emit"), texts)] if linked else None
            record = self.source.with_suffix(".salrec")
            seal(record, b"SALREC02" if linked else b"SALREC01",
                 record_payload(self.source, texts, b"alphabeta\n", sources=sources, flags=4, embed=True,
                                outcome=self.NO_OUTCOME, tail=self.boundary_tail((5, 1))))
            for args in ((), ("--info",), ("--debug",)):
                old = self.old(baseline, "replay", record, *args, state=state)
                self.assertEqual((old.returncode, old.stdout, old.stderr), (2, b"", self.UNSUPPORTED))
            run = self.recorded("replay", record, state=state)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, b"alpha\nbeta\n\n", b""))

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_input_boundaries_reject_invalid_positions_order_and_unread_boundaries(self):
        state = self.key_state()
        seal, _ = self.aead()
        self.boundary_program(1)
        record = self.source.with_suffix(".salrec")
        data = b"one\ntwo\n"

        def forge(tail, flags=4):
            seal(record, b"SALREC01", record_payload(self.source, [self.source.read_bytes()], data, flags=flags,
                                                       embed=True, outcome=self.NO_OUTCOME, tail=tail))

        for tail in (self.boundary_tail((len(data), 1)), self.boundary_tail((2**32 - 1, 1)),
                     self.boundary_tail((5, 1), (4, 2)), self.boundary_tail((4, 1), (4, 2)),
                     self.boundary_tail((4, 2), (5, 1)), self.boundary_tail((4, 1), (5, 1)),
                     self.boundary_tail((4, 0)), self.boundary_tail((4, 2**64 - 1)), self.boundary_tail((4, 1))[:-1],
                     struct.pack("<I", 65536) + struct.pack("<IQ", 0, 1) * 65536):
            forge(tail)
            run = self.recorded("replay", record, state=state)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (2, b"", self.UNSUPPORTED))
        forge(self.boundary_tail((4, 1)), flags=0)
        run = self.recorded("replay", record, state=state)
        self.assertEqual((run.returncode, run.stdout, run.stderr), (2, b"", self.UNSUPPORTED))
        # 줄 끝에서 멈춘 프로그램은 그 위치에서 EOF를 요구한 적이 없다.
        forge(self.boundary_tail((4, 1)))
        run = self.recorded("replay", record, state=state)
        self.assertEqual((run.returncode, run.stdout, run.stderr),
                         (2, b"one\n\n", b"salus: replay input consumption or outcome differs from the recording\n"))
        self.boundary_program(2)
        forge(self.boundary_tail((4, 1)))
        self.assertEqual(self.replays_of(record, state=state),
                         [(2, b"one\n\n", b"salus: replay input consumption or outcome differs from the recording")] * 3)

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_record_resumed_of_linked_and_revised_recordings_keeps_the_sources_and_reload_points(self):
        state = self.key_state()
        _, unseal = self.aead()
        # 연결한 프로그램(v2): 가상 시각을 옮기기 전(0:8)에 끝낸 세션이다. 새 기록은 v2이며 같은 파일 목록을 담는다.
        app = self.linked_tree(self.source.parent / "linked")
        fixture = self.source.with_name("input.txt")
        fixture.write_bytes(b"synthetic-long\nunused tail")
        record, reference = self.source.with_name("linked.salrec"), self.source.with_name("linked-reference.salrec")
        for target, commands in ((record, b"b 0:8\nc\nq\n"), (reference, b"c\n")):
            made = self.recorded("debug", "--record", target, "--input", fixture, app, stdin=commands, state=state)
            self.assertEqual(made.returncode, 0, made.stderr)
        target = self.source.with_name("linked-resumed.salrec")
        run = self.resumed_record(record, target, "--input", fixture, state=state)
        self.assertEqual((run.returncode, run.stdout), (0, b"read 14\n20\n40\n"), run.stderr)
        info, replays = self.assert_same_recording(target, reference, "--input", fixture, state=state, unseal=unseal)
        self.assertEqual((info["version"], info["sources"], info["events"] > 0), (2, 4, True))
        self.assertEqual({replay[:2] for replay in replays}, {(0, b"read 14\n20\n40\n")})
        # 여러 판 중단 기록(--sources-from): 첫 정지에서 판 2를 적용하고 둘째 정지에서 끝냈다. 새 기록은 같은 교체 지점(순번·판)을
        # 담은 여러 판 완주 기록이며, 같은 세션을 끝내지 않고 계속한 기록과 평문이 같다. 재생에는 같은 원문 저장소가 필요하다.
        root = self.usage_twins()
        left = root / "src/ward/left.sal"
        first = left.read_bytes()
        outputs = {}
        for name, last in (("stopped", b"q\n"), ("full", b"d 1:5\nc\n")):
            left.write_bytes(first)
            target, kept = self.source.with_name(f"{name}.salrec"), self.source.parent / f"{name}-kept"
            with self.live_debugger("--record", target, "--keep-sources", kept, program=root / "twins.salproj",
                                    state=state) as (child, prompt):
                prompt("b 1:5")
                prompt("c")
                left.write_bytes(first.replace(b"n + n", b"n * 10"))
                self.assertIn("(revision 2)", prompt("reload"))
                prompt("c")
                child.communicate(last, timeout=10)
            self.assertEqual(child.returncode, 0)
            outputs[name] = (target, kept)
        (stopped, kept), (full, _) = outputs["stopped"], outputs["full"]
        left.write_bytes(first)
        before = self.bytes_under(stopped, kept, state)
        for frontend in ("terminal", "editor"):
            with self.subTest(frontend):
                target = self.source.with_name(f"revised-{frontend}.salrec")
                if frontend == "terminal":
                    run = self.resumed_record(stopped, target, "--sources-from", kept, state=state)
                    self.assertEqual((run.returncode, run.stdout), (0, b"2\n2\n20\n4\n"), run.stderr)
                else:
                    _, answer, _, finished = self.editor_resumed(stopped, "--sources-from", kept, "--record", target,
                                                                 state=state)
                    self.assertEqual((answer, finished), ({"event": "resumed"}, (0, b"2\n2\n20\n4\n", b"")))
                self.assertEqual(self.bytes_under(stopped, kept, state), before)
                info, replays = self.assert_same_recording(target, full, "--sources-from", kept, state=state,
                                                           unseal=unseal)
                self.assertEqual((info["sourcesFrom"], len(info["reloads"]), info["interrupted"]), (True, 1, False))
                self.assertEqual({replay[:2] for replay in replays}, {(0, b"2\n2\n20\n4\n")})
                refused = self.recorded("replay", target, state=state)
                self.assertEqual(refused.returncode, 2)
                self.assertIn(b"--sources-from", refused.stderr)
        # 이어 간 뒤의 reload는 지금처럼 거부하므로 새 기록에 교체 지점이 더 생기지 않는다.
        target = self.source.with_name("revised-reload.salrec")
        run = self.resumed_record(stopped, target, "--sources-from", kept, state=state, after=b"reload\nc\n")
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertEqual(unseal(target), unseal(full))
        # 단일 소스(v1)의 여러 판 중단 기록: 판 2로 부른 step(1)의 3행에서 끝냈다. 새 기록은 v1 여러 판 완주 기록이다.
        self.write(self.SOLO)
        solo = self.source.read_bytes()
        edited = solo.replace(b"n + 1", b"n * 10")
        script = [("b 10", None), ("c", None), ("c", None), ("reload", edited.decode()), ("d 10", None), ("b 3", None),
                  ("c", None)]
        single, single_kept = self.source.with_name("single.salrec"), self.source.parent / "single kept"
        self.assertEqual(self.solo_session(single, single_kept, state, script + [("q", None)])[0], 0)
        self.source.write_bytes(solo)
        whole = self.source.with_name("single-full.salrec")
        self.assertEqual(self.solo_session(whole, self.source.parent / "full kept", state,
                                           script + [("d 3\nc", None)])[:2], (0, b"31\n"))
        self.source.write_bytes(solo)
        target = self.source.with_name("single-resumed.salrec")
        run = self.resumed_record(single, target, "--sources-from", single_kept, state=state)
        self.assertEqual((run.returncode, run.stdout), (0, b"31\n"), run.stderr)
        info, replays = self.assert_same_recording(target, whole, "--sources-from", single_kept, state=state,
                                                   unseal=unseal)
        self.assertEqual((info["version"], info["sourcesFrom"]), (1, True))
        self.assertEqual({replay[:2] for replay in replays}, {(0, b"31\n")})
        self.assertEqual(unseal(target)[0], b"SALREC01")

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_resumed_reload_records_old_and_new_revisions_at_the_same_stop(self):
        state = self.key_state()
        self.write(self.SOLO)
        first = self.source.read_bytes()
        second = first.replace(b"n + 1", b"n * 10")
        third = first.replace(b"n + 1", b"n * 100")
        parent = self.source.with_name("parent.salrec")
        parent_store = self.source.parent / "parent-sources"
        with self.live_debugger("--record", parent, "--keep-sources", parent_store, state=state) as (child, prompt):
            prompt("b 3")
            self.assertIn("[breakpoint] step", prompt("c"))
            self.source.write_bytes(second)
            self.assertIn("(revision 2)", prompt("reload"))
            child.communicate(b"q\n", timeout=10)
        self.assertEqual(child.returncode, 0)
        def info(record):
            return json.loads(self.recorded("replay", record, "--info", state=state).stdout)

        earlier = info(parent)["reloads"][0]
        before = self.bytes_under(parent, parent_store)
        invalid_store = self.source.with_name("not-a-directory")
        invalid_store.touch()
        failed = self.source.with_name("failed.salrec")
        bad = self.resumed_record(parent, failed, "--sources-from", parent_store, "--keep-sources", invalid_store, state=state)
        self.assertEqual((bad.returncode, bad.stdout, failed.exists()), (2, b"", False), bad.stderr)
        self.assertIn(b"--keep-sources must name a directory", bad.stderr)
        self.assertIn(b"no recording was saved", bad.stderr)
        self.assertNotIn(self.RESUMED, bad.stderr)
        chained = self.source.with_name("chained.salrec")
        kept = self.source.parent / "chained-sources"
        with self.live_debugger("--sources-from", parent_store, "--record", chained, "--keep-sources", kept,
                                replay=parent, state=state) as (child, prompt):
            self.assertIn("[end of recording] step", prompt("c"))
            self.assertIn("fixed source", prompt("reload"))
            self.assertFalse(kept.exists())
            self.source.write_bytes(third)
            self.assertIn("[resumed]", prompt("resume"))
            # Temporarily put invalid bytes at revision 3's content address.
            poisoned = kept / hashlib.sha256(third).hexdigest()
            poisoned.write_bytes(b"bad retained bytes")
            self.assertIn("cannot keep the edited source", prompt("reload"))
            poisoned.unlink()
            self.assertIn("(revision 3)", prompt("reload"))
            self.assertIn("revision 1", prompt("bt"))
            out, err = child.communicate(b"q\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b""), err)
        self.assertEqual(info(chained)["reloads"], [earlier, earlier])
        self.assertEqual(info(chained)["end"], info(parent)["end"])
        self.assertEqual(self.bytes_under(parent, parent_store), before)
        self.assertEqual({file.read_bytes() for file in kept.iterdir()}, {first, second, third})
        for file in parent_store.iterdir():
            file.unlink()
        parent_store.rmdir()
        self.source.unlink()
        self.assertEqual([run[:2] for run in self.replays_of(chained, "--sources-from", kept, state=state)], [(0, b"")] * 3)
        whole = self.source.with_name("whole.salrec")
        resumed = self.resumed_record(chained, whole, "--sources-from", kept, state=state)
        self.assertEqual((resumed.returncode, resumed.stdout), (0, b"301\n"), resumed.stderr)
        self.assertEqual(info(whole)["reloads"], [earlier, earlier])
        for run in self.replays_of(whole, "--sources-from", kept, state=state):
            self.assertEqual(run[:2], (0, b"301\n"), run)

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_record_resumed_saves_nothing_without_resuming_and_refuses_other_combinations_before_effects(self):
        state = self.key_state()
        seal, _ = self.aead()
        self.write(self.SOLO)
        root = self.source.parent
        record, whole = root / "stopped.salrec", root / "whole.salrec"
        for target, commands in ((record, b"b 10\nc\nc\nq\n"), (whole, b"c\n")):
            self.assertEqual(self.recorded("debug", "--record", target, self.source, stdin=commands,
                                           state=state).returncode, 0)
        kept = self.bytes_under(root, state)
        target = root / "new.salrec"
        # 이어 가지 않은 세션: 끝난 자리 전의 q, 끝난 자리의 q·명령 EOF, 끝난 자리 전에만 보낸 resume. 새 기록·키가 남지 않고,
        # 표준 오류는 옵션 없는 재생에 그 사실의 한 줄을 더한 것이며 종료 코드·표준 출력은 같다.
        for stdin in (b"q\n", b"c\nq\n", b"c\n", b"", b"resume\nb 10\nc\nresume\nq\n", b"c\nbt\nc\n"):
            with self.subTest(stdin=stdin):
                plain = self.recorded("replay", record, "--debug", stdin=stdin, state=state)
                run = self.recorded("replay", record, "--debug", "--record", target, stdin=stdin, state=state)
                self.assertEqual((run.returncode, run.stdout, run.stderr),
                                 (plain.returncode, plain.stdout, plain.stderr + self.NOT_SAVED))
                self.assertEqual(self.bytes_under(root, state), kept)
        # 편집기: resume 없이 끝난 자리의 go(끝난 자리의 한 줄 뒤), 끝난 자리의 명령 채널 EOF, 협상하지 않은 클라이언트.
        for negotiation, close in ((["ends 1", "resumes 1"], False), (["ends 1", "resumes 1"], True), (["ends 1"], False),
                                   ([], False)):
            with self.subTest(negotiation=negotiation, close=close):
                runs = []
                for extra in ([], ["--record", target]):
                    channel = self.editor("replay", record, "--debug", "--editor", *extra, state=state)
                    channel.next()
                    channel.send(*negotiation, "go")
                    end = channel.drive(lambda e: "recordingEnd" in e)
                    if close: channel.close()
                    elif end is not None:
                        channel.send("go")
                        channel.drive()
                    runs.append((channel.raw, channel.wait()))
                self.assertEqual(runs[1][0], runs[0][0])
                code, out, err = runs[0][1]
                self.assertEqual(runs[1][1], (code, out, err + self.NOT_SAVED))
                self.assertEqual(self.bytes_under(root, state), kept)
        # 끝난 자리 전의 불일치(다른 열에서 끝났다고 적은 기록): 같은 진단과 종료 코드 2이며, 그 진단 뒤에 한 줄로 알린다.
        app = self.linked_tree(root / "linked")
        texts, sources = linked_sources(app.parent)
        fixture = root / "input.txt"
        fixture.write_bytes(b"synthetic-long\n")
        at_main = self.sequence_of(self.site_order(app, "--input", fixture), app, 10, 5)
        crafted = root / "crafted.salrec"
        seal(crafted, b"SALREC02", record_payload(app, texts, b"synthetic-long\n", sources=sources, flags=4 | 32, embed=True,
                                                  outcome=self.end_outcome("site", at_main, 1, 1, 0, 10, 6, events=1),
                                                  events=[(1, 3, 0)]))
        kept = self.bytes_under(root, state)
        plain = self.recorded("replay", crafted, "--debug", stdin=b"c\nresume\nc\n", state=state)
        run = self.recorded("replay", crafted, "--debug", "--record", target, stdin=b"c\nresume\nc\n", state=state)
        self.assertEqual(plain.returncode, 2)
        self.assertEqual((run.returncode, run.stdout, run.stderr), (2, plain.stdout, plain.stderr + self.NOT_SAVED))
        self.assertEqual(self.bytes_under(root, state), kept)
        # 목적지가 이미 있으면(원 기록 자신 포함) 효과 전에 거부한다. 있는 파일은 그대로다.
        target.write_bytes(b"keep")
        for destination in (target, record):
            with self.subTest(destination=destination.name):
                kept = self.bytes_under(root, state)
                run = self.recorded("replay", record, "--debug", "--record", destination, stdin=b"c\nresume\nc\n",
                                    state=state)
                self.assertEqual((run.returncode, run.stdout, run.stderr),
                                 (2, b"", b"salus: recording already exists; choose a new filename\n"))
                self.assertEqual(self.bytes_under(root, state), kept)
        target.unlink()
        # 그 밖의 조합은 소스·입력을 읽기 전에 사용법 오류다: 디버거 없는 재생, 완주 기록, 편집기 없는 --editor 등.
        for args in (["replay", record, "--record", target], ["replay", record, "--engine", "mir", "--record", target],
                     ["replay", whole, "--debug", "--record", target], ["replay", whole, "--record", target]):
            with self.subTest(args=args[2:]):
                run = self.recorded(*args, stdin=b"c\nresume\nc\n", state=state)
                self.assertEqual((run.returncode, run.stdout), (2, b""))
                self.assertTrue(run.stderr.startswith(self.RECORD_RESUMED_USAGE), run.stderr)
                self.assertNotIn(self.NOT_SAVED, run.stderr)
                self.assertFalse(target.exists())
        for args in (["replay", record, "--info", "--record", target], ["replay", record, "--debug", "--record"],
                     ["replay", record, "--debug", "--record", target, "--record", target]):
            run = self.recorded(*args, state=state)
            self.assertEqual((run.returncode, run.stdout), (2, b""))
            self.assertTrue(run.stderr.startswith(b"salus: invalid or repeated replay option\n"), run.stderr)
            self.assertFalse(target.exists())

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_record_resumed_adds_the_unsaved_line_to_every_failure_after_the_options_are_accepted(self):
        state = self.key_state()
        root = self.source.parent
        self.write(self.TWICE)
        fixture = root / "input.txt"
        fixture.write_bytes(b"alpha\nbeta\n")
        record = root / "stopped.salrec"
        self.assertEqual(self.recorded("debug", "--record", record, "--input", fixture, self.source,
                                       stdin=b"b 12\nc\nc\nq\n", state=state).returncode, 0)
        app = self.linked_tree(root / "linked")
        linked = root / "linked.salrec"
        self.assertEqual(self.recorded("debug", "--record", linked, "--input", fixture, app, stdin=b"b 0:8\nc\nq\n",
                                       state=state).returncode, 0)
        other = root / "other.txt"
        other.write_bytes(b"omega\nbeta\n")
        garbage = root / "garbage.salrec"
        garbage.write_bytes(b"not a recording")
        target = root / "new.salrec"
        modules = sorted(p for p in app.parent.rglob("*.sal") if p != app)

        def edit(path):
            original = path.read_bytes()
            path.write_bytes(original + b"\n")
            self.addCleanup(path.write_bytes, original)
            return lambda: path.write_bytes(original)
        # (이름, 원 기록, 재생 인수, 준비(되돌리는 함수를 돌려준다), 한 줄이 붙는가)
        cases = [("source changed", record, ["--input", fixture], lambda: edit(self.source), True),
                 ("module changed", linked, ["--input", fixture], lambda: edit(modules[0]), True),
                 ("manifest", record, ["--input", fixture, "--source", root / "missing.salproj"], None, True),
                 ("sources-from", record, ["--input", fixture, "--sources-from", root / "missing"], None, True),
                 ("input changed", record, ["--input", other], None, True),
                 ("input unreadable", record, ["--input", root / "missing.txt"], None, True),
                 ("input missing", record, [], None, True),
                 ("unreadable recording", garbage, [], None, False),
                 ("directory", record, ["--input", fixture], None, False)]
        for label, original, args, prepare, noted in cases:
            with self.subTest(label):
                undo = prepare() if prepare else None
                destination = root / "missing-dir" / "new.salrec" if label == "directory" else target
                plain = self.recorded("replay", original, *args, "--debug", stdin=b"c\nresume\nc\n", state=state)
                run = self.recorded("replay", original, *args, "--debug", "--record", destination,
                                    stdin=b"c\nresume\nc\n", state=state)
                if undo: undo()
                if label == "directory":
                    self.assertEqual((run.returncode, run.stdout, run.stderr),
                                     (2, b"", b"salus: cannot write in the recording directory\n"))
                else:
                    self.assertEqual(plain.returncode, 2, plain.stderr)
                    self.assertEqual((run.returncode, run.stdout, run.stderr),
                                     (2, plain.stdout, plain.stderr + (self.NOT_SAVED if noted else b"")))
                self.assertFalse(destination.exists())

    @unittest.skipUnless(os.name == "posix", "editor descriptors are supported on macOS and Linux")
    def test_record_resumed_keeps_the_parent_cli_bytes_when_it_is_not_requested(self):
        baseline = self.record_resumed_baseline()
        if not baseline:
            self.skipTest("SALUS_BASELINE_RECORD_RESUMED_COMPILER is not set")
        self.assert_boundary_free_cli_bytes(baseline)

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_boundary_free_recordings_keep_c92232d_cli_bytes(self):
        baseline = os.environ.get("SALUS_BASELINE_INPUT_BOUNDARIES_COMPILER")
        if not baseline:
            self.skipTest("SALUS_BASELINE_INPUT_BOUNDARIES_COMPILER is not set")
        self.assert_boundary_free_cli_bytes(baseline)
        state = self.key_state()
        _, unseal = self.aead()
        root = self.source.parent
        for linked, eof in itertools.product((False, True), repeat=2):
            with self.subTest(linked=linked, eof=eof):
                line = self.boundary_program(2, linked=linked) + 1
                early, full = root / "early.txt", root / "full.txt"
                early.write_bytes(b"alpha" if eof else b"alpha\n")
                full.write_bytes(b"alpha" if eof else b"alpha\nbeta\n")
                cut = root / f"cut-{linked}-{eof}.salrec"
                run = self.recorded("debug", "--record", cut, "--input", early, self.source,
                                    stdin=f"b {line}\nc\nq\n".encode(), state=state)
                self.assertEqual((run.returncode, run.stdout), (0, b"alpha\n" if eof else b"alpha\n\n"), run.stderr)
                runs, records = [], []
                for tool in (baseline, BINARY):
                    target = root / f"next-{linked}-{eof}-{tool == BINARY}.salrec"
                    run = self.old(tool, "replay", cut, "--input", full, "--debug", "--record", target,
                                   stdin=b"c\nresume\nc\n", state=state)
                    self.assertEqual((run.returncode, run.stdout),
                                     (0, b"alpha\n\n" if eof else b"alpha\n\nbeta\n\n"), run.stderr)
                    runs.append(run.stderr)
                    records.append(unseal(target))
                # EOF 뒤 새 바이트가 없는 경우에도 c92232d는 예고했다. 그 한 줄만 정확히 떼고 나머지를 대조한다.
                caution = (b"[new recording] the program already read to the end of the recorded input; if it reads "
                           b"more input from here on, the new recording cannot be saved\n")
                self.assertEqual(runs[0].count(caution), int(eof))
                self.assertEqual(runs[1], runs[0].replace(caution, b""))
                self.assertEqual(records[1], records[0])

    def assert_boundary_free_cli_bytes(self, baseline):
        state = self.key_state()
        _, unseal = self.aead()
        root = self.source.parent
        for name, text in (("solo", self.SOLO), ("boom", self.BOOM), ("race", self.RACE), ("twice", self.TWICE)):
            (root / f"{name}.sal").write_text(text, encoding="utf-8")
        solo, boom, race, twice = (root / f"{name}.sal" for name in ("solo", "boom", "race", "twice"))
        fixture = root / "input.txt"
        fixture.write_bytes(b"alpha\nbeta\ngamma\n")
        cases = {"start": (solo, [], b"q\n"), "site": (solo, [], b"b 10\nc\nc\nq\n"), "full": (solo, [], b"b 10\nc\nc\nc\nc\n"),
                 "panic": (boom, [], b"panic on\nc\nq\n"),
                 "data": (race, ["--schedule", "sender-first"], b"b 3\nc\nwatch cell\nc\nq\n"),
                 "input": (twice, ["--input", fixture], b"b 12\nc\nc\nq\n")}
        records = {}
        # 기록 세션(터미널)은 평문까지 직전 판과 같다.
        for label, (program, extra, commands) in cases.items():
            with self.subTest(record=label):
                made = []
                for tool in (baseline, BINARY):
                    target = root / f"{label}-{tool == BINARY}.salrec"
                    result = self.old(tool, "debug", "--record", target, *extra, program, stdin=commands, state=state)
                    made.append((target, (result.returncode, result.stdout, result.stderr)))
                self.assertEqual(made[1][1], made[0][1])
                self.assertEqual(unseal(made[1][0]), unseal(made[0][0]))
                records[label] = (made[1][0], ["--input", fixture] if label == "input" else [])
        # 재생(무음·터미널의 resume 포함·편집기의 이어 가기 협상 포함)과 --info는 직전 판과 바이트가 같다.
        for label, (record, given) in records.items():
            with self.subTest(replay=label):
                for args, stdin in (([], b""), (["--debug"], b"c\nbt\nlocals\nq\n"), (["--debug"], b"c\nresume\nc\nc\nc\n"),
                                    (["--debug"], b"resume\nc\nresume\nbt\nq\n"), (["--info"], b""),
                                    (["--info", "--debug-sources", "1"], b""),
                                    (["--info", "--debug-sources", "1", "--summary"], b"")):
                    extra = given if "--info" not in args else []
                    a, b = (self.old(tool, "replay", record, *extra, *args, stdin=stdin, state=state)
                            for tool in (baseline, BINARY))
                    self.assertEqual((b.returncode, b.stdout, b.stderr), (a.returncode, a.stdout, a.stderr), args)
                for negotiation in (["ends 1"], ["ends 1", "resumes 1"], []):
                    replayed = []
                    for tool in (baseline, BINARY):
                        channel = self.editor("replay", record, *given, "--debug", "--editor", state=state, binary=tool)
                        channel.next()
                        channel.send(*negotiation, "go")
                        while (event := channel.next()) is not None:
                            if "recordingEnd" in event or event["event"] == "recordingEnd": channel.send("resume")
                            if event["event"] in ("site", "panic", "data", "recordingEnd"): channel.send("go")
                        replayed.append((channel.raw, channel.wait()))
                    self.assertEqual(replayed[1], replayed[0], negotiation)
        middle, longer = root / "middle.txt", root / "longer.txt"
        middle.write_bytes(b"alpha")
        longer.write_bytes(b"alphabeta\n")
        cut = root / "cut.salrec"
        self.assertEqual(self.recorded("debug", "--record", cut, "--input", middle, twice, stdin=b"b 12\nc\nc\nq\n",
                                       state=state).returncode, 0)
        a, b = (self.old(tool, "replay", cut, "--input", longer, "--debug", stdin=b"c\nresume\nc\n", state=state)
                for tool in (baseline, BINARY))
        self.assertEqual((b.returncode, b.stdout, b.stderr), (a.returncode, a.stdout, a.stderr))
        # 기록하지 않는 debug와 기록하는 편집기 세션도 같다.
        for args in (["debug", solo], ["debug", "--input", fixture, twice]):
            a, b = (self.old(tool, *args, stdin=b"b 10\nc\nresume\nc\nc\nc\n", state=state) for tool in (baseline, BINARY))
            self.assertEqual((b.returncode, b.stdout, b.stderr), (a.returncode, a.stdout, a.stderr))
        sessions = []
        for tool in (baseline, BINARY):
            channel = self.editor("debug", "--editor", "--record", root / f"editor-{tool == BINARY}.salrec", solo,
                                  state=state, binary=tool)
            channel.next()
            channel.send("bp 1 10\th\tc", "go")
            visits = 0
            while (event := channel.next()) is not None:
                if event["event"] != "site": continue
                visits += event["line"] == 10
                if visits == 2:
                    channel.close()
                    break
                channel.send("go")
            sessions.append((channel.raw, channel.wait()))
        self.assertEqual(sessions[1], sessions[0])
        self.assertEqual(unseal(root / "editor-True.salrec"), unseal(root / "editor-False.salrec"))


    # ----- 원문 저장소의 정리(salus sources DIR --keep R… [--prune]) ---------------------------------------------------
    # 남긴 기록들이 --sources-from으로 읽을 수 있는 원문(모든 판의 모든 파일)은 지우지 않고 바이트가 같다(I2). 읽을 수 없는
    # 기록이나 이 저장소가 만들지 않은 항목은 지우지 않는다(I3). --prune 없이는 저장소를 바꾸지 않고(I4), 보고한 후보와 지운
    # 항목·없는 항목이 정확히 같다(I5). 명령을 쓰지 않은 동작은 직전 판과 같다(I1, SALUS_BASELINE_STORE_PRUNE_COMPILER).

    @staticmethod
    def store_prune_baseline():
        """원문 저장소 정리 직전 판 CLI다(SALUS_BASELINE_STORE_PRUNE_COMPILER, 2ad45b1. 없으면 None)."""
        return os.environ.get("SALUS_BASELINE_STORE_PRUNE_COMPILER") or None

    def sources_run(self, store, *records, prune=False, state):
        args = ["sources", store]
        for record in records: args += ["--keep", record]
        return self.recorded(*args, *(["--prune"] if prune else []), state=state)

    def sources_report(self, store, *records, prune=False, state):
        """정리 명령이 0으로 끝나고 표준 오류가 비었음을 보고 그 JSON 보고를 돌려준다. 보고는 한 줄이다."""
        run = self.sources_run(store, *records, prune=prune, state=state)
        self.assertEqual((run.returncode, run.stderr, run.stdout.count(b"\n")), (0, b"", 1), run.stderr)
        return json.loads(run.stdout)

    @staticmethod
    def store_entries(directory):
        """저장소 항목의 {이름 바이트: 종류와 내용}이다. 링크·디렉터리·FIFO를 따르거나 열지 않는다."""
        import stat
        seen = {}
        for name in sorted(os.listdir(os.fsencode(directory))):
            path = os.path.join(os.fsencode(directory), name)
            mode = os.lstat(path).st_mode
            if stat.S_ISLNK(mode): seen[name] = ("link", os.readlink(path))
            elif stat.S_ISDIR(mode): seen[name] = ("directory",)
            elif stat.S_ISREG(mode):
                with open(path, "rb") as handle: seen[name] = ("file", handle.read())
            else: seen[name] = ("special",)
        return seen

    def replay_without(self, record, kept, moved, *, state):
        """moved(소스 트리나 시작 소스)를 치운 채 --sources-from 무음 재생과 --debug 재생의 결과다."""
        hidden = moved.with_name(moved.name + " hidden")
        moved.rename(hidden)
        try:
            runs = [self.replays(record, kept, state=state), self.replays(record, kept, "--debug", state=state, stdin=b"c\n")]
        finally:
            hidden.rename(moved)
        return [(run.returncode, run.stdout, run.stderr) for run in runs]

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_authenticated_source_store_binds_recording_without_reloads_and_supports_prune(self):
        state = self.key_state()
        original = program("io::println(7);").encode()
        self.source.write_bytes(original)
        store = self.source.with_name("authenticated store")
        store.mkdir()
        (store / ".salus-auth-init-0123456789abcdef").write_bytes(b"interrupted initialization")
        record = self.source.with_suffix(".salrec")
        made = self.recorded("debug", "--record", record, "--keep-sources", store, "--authenticate-sources",
                             self.source, stdin=b"c\n", state=state)
        self.assertEqual((made.returncode, made.stdout), (0, b"7\n"), made.stderr)
        marker_path = store / ".salus-source-auth"
        marker = marker_path.read_bytes()
        digest = hashlib.sha256(original).hexdigest()
        object_path = store / digest
        blob = object_path.read_bytes()
        key = hashlib.blake2b(b"salus-source-auth-key-v1", key=FIXTURE_KEY, digest_size=32).digest()
        self.assertEqual(len(marker), 72)
        self.assertEqual(marker[:8], b"SALSAU01")
        self.assertEqual(marker[40:], hashlib.blake2b(marker[:40], key=key, digest_size=32).digest())
        self.assertEqual(blob, b"SALSB001" + hashlib.blake2b(b"SALSB001" + marker[8:40] + digest.encode(),
                                                           key=key, digest_size=32).digest() + original)
        _, unseal = self.aead()
        self.assertEqual(unseal(record)[1][-40:], b"SALST001" + marker[8:40])
        info = self.recorded("replay", record, "--info", "--debug-sources", "1", "--summary", state=state)
        self.assertTrue(json.loads(info.stdout)["authenticatedSources"])
        required = self.recorded("replay", record, state=state)
        self.assertEqual(required.returncode, 2)
        self.assertIn(b"requires its authenticated source store", required.stderr)

        self.source.write_text(program("io::println(99);"))
        extra_record = self.source.with_name("extra.salrec")
        extra = self.recorded("debug", "--record", extra_record, "--keep-sources", store, self.source,
                              stdin=b"c\n", state=state)
        self.assertEqual((extra.returncode, extra.stdout), (0, b"99\n"), extra.stderr)
        self.assertEqual(unseal(extra_record)[1][-40:], b"SALST001" + marker[8:40])
        extra_digest = hashlib.sha256(self.source.read_bytes()).hexdigest()
        self.source.unlink()
        clone = self.source.with_name("clone")
        shutil.copytree(store, clone)
        for directory in (store, clone):
            again = self.recorded("replay", record, "--sources-from", directory, "--require-source-auth", state=state)
            self.assertEqual((again.returncode, again.stdout, again.stderr), (0, b"7\n", b""))
        report = self.sources_report(store, record, state=state)
        self.assertEqual((report["authenticated"], report["recordings"], report["unneeded"]),
                         (True, [{"needed": 1, "missing": []}], [extra_digest]))
        self.assertTrue((store / extra_digest).exists())
        pruned = self.sources_report(store, record, prune=True, state=state)
        self.assertEqual(pruned["removed"], [extra_digest])
        self.assertEqual((marker_path.read_bytes(), object_path.read_bytes()), (marker, blob))

        # A valid digest in the working tree cannot stand in for missing or unauthenticated retained bytes.
        self.source.write_bytes(original)
        for bad_blob in (original, blob[:8] + bytes([blob[8] ^ 1]) + blob[9:], blob[:-1] + b"?"):
            object_path.write_bytes(bad_blob)
            denied = self.recorded("replay", record, "--sources-from", store, state=state)
            self.assertEqual((denied.returncode, denied.stdout), (2, b""))
            self.assertIn(b"object authentication failed", denied.stderr)
            self.assertEqual(self.sources_report(store, record, state=state)["recordings"],
                             [{"needed": 1, "missing": [digest]}])
        object_path.write_bytes(blob)
        for bad_marker in (None, marker[:-1], marker[:-1] + bytes([marker[-1] ^ 1])):
            if bad_marker is None:
                marker_path.unlink()
            else:
                marker_path.write_bytes(bad_marker)
            denied = self.recorded("replay", record, "--sources-from", store, state=state)
            prune = self.sources_run(store, record, prune=True, state=state)
            for result in (denied, prune):
                self.assertEqual((result.returncode, result.stdout), (2, b""))
                self.assertRegex(result.stderr, rb"authenticat(?:ion|ed)")
            self.assertEqual(object_path.read_bytes(), blob)

        other = self.source.with_name("different store")
        other_record = self.source.with_name("different.salrec")
        made = self.recorded("debug", "--record", other_record, "--keep-sources", other, "--authenticate-sources",
                             self.source, stdin=b"c\n", state=state)
        self.assertEqual(made.returncode, 0, made.stderr)
        denied = self.recorded("replay", record, "--sources-from", other, state=state)
        self.assertIn(b"source store does not match the recording", denied.stderr)
        self.assertEqual(denied.returncode, 2)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_authenticated_source_store_resumed_record_pins_new_store_and_retains_old_and_new_revisions(self):
        state = self.key_state()
        self.write(self.SOLO)
        first = self.source.read_bytes()
        next_source = first.replace(b"n + 1", b"n * 10")
        parent, new = (self.source.with_name(name + ".salrec") for name in ("parent", "new"))
        old_store, new_store = (self.source.with_name(name + " store") for name in ("old", "new"))
        with self.live_debugger("--record", parent, "--keep-sources", old_store, "--authenticate-sources",
                                state=state) as (child, prompt):
            prompt("b 10")
            prompt("c")
            child.communicate(b"q\n", timeout=10)
        self.assertEqual(child.returncode, 0)
        with self.live_debugger("--sources-from", old_store, "--record", new, "--keep-sources", new_store,
                                replay=parent, state=state) as (child, prompt):
            self.assertIn("[end of recording]", prompt("c"))
            prompt("resume")
            self.source.write_bytes(next_source)
            self.assertIn("(revision 2)", prompt("reload"))
            out, err = child.communicate(b"c\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"30\n"), err)
        _, unseal = self.aead()
        self.assertNotEqual(unseal(parent)[1][-32:], unseal(new)[1][-32:])
        self.assertEqual(set(self.sources_report(new_store, new, state=state)["unneeded"]), set())
        self.source.unlink()
        replayed = self.recorded("replay", new, "--sources-from", new_store, state=state)
        self.assertEqual((replayed.returncode, replayed.stdout), (0, out), replayed.stderr)
        refused = self.recorded("replay", new, "--sources-from", old_store, state=state)
        self.assertEqual(refused.returncode, 2)
        self.assertIn(b"source store does not match the recording", refused.stderr)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_authenticated_source_store_never_publishes_a_recording_with_missing_objects(self):
        state = self.key_state()
        self.write(self.SOLO)
        record, store = self.source.with_suffix(".salrec"), self.source.with_name("kept")
        with self.live_debugger("--record", record, "--keep-sources", store, "--authenticate-sources",
                                state=state) as (child, _):
            (store / hashlib.sha256(self.source.read_bytes()).hexdigest()).unlink()
            out, err = child.communicate(b"c\n", timeout=10)
        self.assertEqual(child.returncode, 2, (out, err))
        self.assertIn(b"source store object is missing", err)
        self.assertFalse(record.exists())
        # A plaintext store is left untouched when authentication was requested.
        legacy = self.source.with_name("legacy")
        legacy.mkdir()
        (legacy / "anything").touch()
        refused = self.recorded("debug", "--record", record, "--keep-sources", legacy, "--authenticate-sources",
                                self.source, stdin=b"c\n", state=state)
        self.assertEqual((refused.returncode, refused.stdout), (2, b""))
        self.assertIn(b"empty directory", refused.stderr)
        self.assertEqual([entry.name for entry in legacy.iterdir()], ["anything"])
        self.assertEqual(self.recorded("debug", "--record", record, "--keep-sources", legacy, self.source,
                                       stdin=b"c\n", state=state).returncode, 0)
        preview = self.recorded("sources", legacy, "--keep", record, "--require-source-auth", state=state)
        self.assertEqual((preview.returncode, preview.stdout), (2, b""))
        self.assertIn(b"authenticated source store marker is missing", preview.stderr)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_authenticated_source_store_reports_panic_before_retention_failure(self):
        state = self.key_state()
        self.write(program("assert(false);"))
        record, store = self.source.with_suffix(".salrec"), self.source.with_name("kept")
        with self.live_debugger("--record", record, "--keep-sources", store, "--authenticate-sources",
                                state=state) as (child, _):
            (store / hashlib.sha256(self.source.read_bytes()).hexdigest()).unlink()
            out, err = child.communicate(b"c\n", timeout=10)
        self.assertEqual((child.returncode, out, record.exists()), (2, b"", False), err)
        self.assertIn(b"[E_RUNTIME]", err)
        self.assertLess(err.index(b"[E_RUNTIME]"), err.index(b"source store object is missing"))

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_sources_prune_refuses_overlapping_writers_even_through_store_aliases(self):
        state = self.key_state()
        self.write(self.SOLO)
        baseline = self.source.with_name("baseline.salrec")
        root = self.source.parent / "stores"
        root.mkdir()
        kept = root / "revisions"
        saved = self.recorded("debug", "--record", baseline, "--keep-sources", kept, self.source, stdin=b"c\n", state=state)
        self.assertEqual(saved.returncode, 0, saved.stderr)
        parent_alias = self.source.parent / "alias"
        parent_alias.symlink_to(root, target_is_directory=True)
        alias = parent_alias / kept.name
        source_a, source_b = (self.source.with_name(f"{name}.sal") for name in ("a", "b"))
        record_a, record_b = (self.source.with_name(f"{name}.salrec") for name in ("a", "b"))
        source_a.write_text(self.SOLO + "\n// Writer A\n", encoding="utf-8")
        source_b.write_text(self.SOLO + "\n// Writer B\n", encoding="utf-8")
        digests = [sha_hex(src.read_bytes()).decode() for src in (source_a, source_b)]
        busy = (2, b"", b"salus: source store is busy; retry after recording or pruning finishes\n")
        with self.live_debugger("--record", record_a, "--keep-sources", kept, program=source_a, state=state) as (a, _):
            with self.live_debugger("--record", record_b, "--keep-sources", alias, program=source_b, state=state) as (b, _):
                both = self.store_entries(kept)
                for spelling in (kept, str(alias) + "/"):
                    refused = self.sources_run(spelling, baseline, prune=True, state=state)
                    self.assertEqual((refused.returncode, refused.stdout, refused.stderr), busy)
                preview = self.sources_report(alias, baseline, state=state)
                self.assertEqual(preview["unneeded"], sorted(digests))
                self.assertEqual(self.store_entries(kept), both)
                a.kill()
                a.communicate(timeout=10)
                self.assertFalse(record_a.exists())
                refused = self.sources_run(kept, baseline, prune=True, state=state)
                self.assertEqual((refused.returncode, refused.stdout, refused.stderr), busy)
                self.assertEqual(self.store_entries(kept), both)
                out, err = b.communicate(b"c\n", timeout=10)
                self.assertEqual((b.returncode, out), (0, b"6\n"), err)
        self.assertEqual(self.sources_report(alias, baseline, record_b, prune=True, state=state)["removed"], digests[:1])
        self.assertEqual(set(os.listdir(kept)), {sha_hex(self.source.read_bytes()).decode(), digests[1]})

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_sources_prune_refuses_resumed_writers_after_retaining_the_prefix(self):
        state = self.key_state()
        self.write(self.SOLO)
        parent = self.source.with_name("parent.salrec")
        stopped = self.recorded("debug", "--record", parent, self.source, stdin=b"b 3\nc\nq\n", state=state)
        self.assertEqual(stopped.returncode, 0, stopped.stderr)
        kept = self.source.parent / "resumed kept"
        kept.mkdir()
        next_record = self.source.with_name("next.salrec")
        initial = self.source.read_bytes()
        edited = initial.replace(b"n + 1", b"n * 10")
        with self.live_debugger("--record", next_record, "--keep-sources", kept, replay=parent, state=state) as (child, prompt):
            self.assertIn("[end of recording]", prompt("c"))
            self.assertEqual(self.sources_report(kept, parent, prune=True, state=state)["removed"], [])
            self.assertIn("[resumed]", prompt("resume"))
            self.source.write_bytes(edited)
            self.assertIn("(revision 2)", prompt("reload"))
            self.assertEqual({file.read_bytes() for file in kept.iterdir()}, {initial, edited})
            refused = self.sources_run(kept, parent, prune=True, state=state)
            self.assertEqual((refused.returncode, refused.stdout), (2, b""), refused.stderr)
            self.assertIn(b"source store is busy", refused.stderr)
            self.assertEqual({file.read_bytes() for file in kept.iterdir()}, {initial, edited})
            self.assertEqual(self.sources_report(kept, parent, state=state)["unneeded"], [sha_hex(edited).decode()])
            out, err = child.communicate(b"c\n", timeout=10)
            self.assertEqual((child.returncode, out), (0, b"31\n"), err)
        self.assertEqual(self.sources_report(kept, next_record, prune=True, state=state)["removed"], [])
        self.source.unlink()
        replayed = self.recorded("replay", next_record, "--sources-from", kept, state=state)
        self.assertEqual((replayed.returncode, replayed.stdout), (0, b"31\n"), replayed.stderr)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_sources_prune_keeps_every_revision_of_the_kept_recordings_and_removes_only_the_rest(self):
        state = self.key_state()
        kept = self.source.parent / "shared kept"
        # 두 v2 여러 판 기록은 ward 파일의 모든 판을 함께 쓰고 시작 소스만 다르다. v1 여러 판 기록은 따로다.
        first, second = self.usage_twins("first"), self.usage_twins("second")
        (second / "src/app.sal").write_text(self.USAGE_APP + "\n")
        files = lambda root: [root / "src" / name for name in ("app.sal", "ward/left.sal", "ward/right.sal")]
        opening = {root: [path.read_bytes() for path in files(root)] for root in (first, second)}
        one, two = self.source.with_name("first.salrec"), self.source.with_name("second.salrec")
        self.usage_session(first, one, state, kept)
        self.usage_session(second, two, state, kept)
        edited = [path.read_bytes() for path in files(first)][1:]
        self.write(self.SOLO)
        solo = self.source.read_bytes()
        solo_edited = solo.replace(b"n + 1", b"n * 10")
        three = self.source.with_name("solo.salrec")
        code, out, err = self.solo_session(three, kept, state, [("b 10", None), ("c", None), ("c", None),
                                                                ("reload", solo_edited.decode()), ("d 10\nc", None)])
        self.assertEqual((code, out), (0, b"31\n"), err)
        digest = lambda text: sha_hex(text).decode()
        need_one = sorted({digest(text) for text in opening[first] + edited})
        need_two = sorted({digest(text) for text in opening[second] + edited})
        need_three = sorted({digest(solo), digest(solo_edited)})
        before = self.store_of(kept)
        self.assertEqual(sorted(before), sorted(set(need_one) | set(need_two) | set(need_three)))
        self.assertEqual((len(need_one), len(before)), (5, 8))
        # 원래 경로의 소스를 치워도 저장소로 재생한다. 정리 뒤 남긴 기록의 재생은 이 결과와 같아야 한다.
        expected = self.replay_without(one, kept, first, state=state)
        self.assertEqual(expected[0], (0, b"2\n2\n20\n200\n", b""))
        self.assertEqual(self.replay_without(three, kept, self.source, state=state)[0], (0, b"31\n", b""))
        # 셋을 모두 남기면 지울 것이 없다. 둘을 남기면 v1 기록만 쓰던 두 원문이 후보다. 보고는 저장소를 바꾸지 않는다(I4).
        everything = self.sources_report(kept, one, two, three, state=state)
        self.assertEqual(everything, {"recordings": [{"needed": 5, "missing": []}, {"needed": 5, "missing": []},
                                                     {"needed": 2, "missing": []}],
                                      "stored": 8, "unneeded": [], "ignored": []})
        both = self.sources_report(kept, two, one, state=state)
        self.assertEqual(both, {"recordings": [{"needed": 5, "missing": []}, {"needed": 5, "missing": []}], "stored": 8,
                                "unneeded": need_three, "ignored": []})
        candidates = sorted((set(need_two) - set(need_one)) | set(need_three))
        report = self.sources_report(kept, one, state=state)
        self.assertEqual(report, {"recordings": [{"needed": 5, "missing": []}], "stored": 8, "unneeded": candidates,
                                  "ignored": []})
        self.assertEqual(self.store_of(kept), before)
        # 정리는 보고한 후보를 정확히 지우고(I5), 남긴 기록의 모든 판은 바이트가 같으며(I2) 재생도 같다. 다시 하면 지울 것이 없다.
        pruned = self.sources_report(kept, one, prune=True, state=state)
        self.assertEqual(pruned, dict(report, removed=candidates))
        self.assertEqual(self.store_of(kept), {name: before[name] for name in need_one})
        self.assertEqual(self.sources_report(kept, one, prune=True, state=state),
                         {"recordings": [{"needed": 5, "missing": []}], "stored": 5, "unneeded": [], "ignored": [],
                          "removed": []})
        self.assertEqual(self.store_of(kept), {name: before[name] for name in need_one})
        self.assertEqual(self.replay_without(one, kept, first, state=state), expected)
        # 남기지 않은 기록이 쓰던 원문은 이제 없다고 보고한다(I5).
        self.assertEqual(self.sources_report(kept, two, three, state=state)["recordings"],
                         [{"needed": 5, "missing": sorted(set(need_two) - set(need_one))},
                          {"needed": 2, "missing": need_three}])
        self.assertEqual(self.replay_without(two, kept, second, state=state)[0],
                         (2, b"", b"salus: replay source for revision 1, file 0 is neither at its path nor in the "
                                  b"--sources-from directory\n"))

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_sources_counts_revision_one_of_every_kind_of_recording_and_prunes_around_them(self):
        state = self.key_state()
        kept = self.source.parent / "kinds kept"
        self.write(self.SOLO)
        solo = self.source.read_bytes()
        digest = lambda text: sha_hex(text).decode()
        root = self.source.parent
        # v1: run --record(저장소 없음), 끝난 자리를 담은 중단 기록(정지에서 q), 그 기록을 이어 간 새 기록(완주).
        plain, stop, resumed = (root / f"{name}.salrec" for name in ("plain", "stop", "resumed"))
        self.assertEqual(self.recorded("run", "--record", plain, self.source, state=state).returncode, 0)
        session = self.recorded("debug", "--record", stop, "--keep-sources", kept, self.source, stdin=b"b 10\nc\nq\n",
                                state=state)
        self.assertEqual(session.returncode, 0, session.stderr)
        run = self.resumed_record(stop, resumed, state=state)
        self.assertEqual((run.returncode, run.stdout), (0, b"6\n"), run.stderr)
        # v2: 판 2를 적용한 뒤 그 정지에서 q로 끝낸 여러 판 중단 기록이다.
        tree = self.usage_twins("stopped")
        left = tree / "src/ward/left.sal"
        opening = [(tree / "src" / name).read_bytes() for name in ("app.sal", "ward/left.sal", "ward/right.sal")]
        cut = root / "cut.salrec"
        with self.live_debugger("--record", cut, "--keep-sources", kept, program=tree / "twins.salproj",
                                state=state) as (child, prompt):
            prompt("b 1:5")
            self.assertIn("[breakpoint] ward.left::twice", prompt("c"))
            left.write_bytes(left.read_bytes().replace(b"n + n", b"n * 10"))
            self.assertIn("(revision 2)", prompt("reload"))
            child.communicate(b"q\n", timeout=10)
        self.assertEqual(child.returncode, 0)
        revised = left.read_bytes()
        kinds = [json.loads(self.recorded("replay", record, "--info", state=state).stdout)
                 for record in (plain, stop, resumed, cut)]
        self.assertEqual([(info["version"], "end" in info, info.get("sourcesFrom")) for info in kinds],
                         [(1, False, None), (1, True, None), (1, False, None), (2, True, True)])
        # 남기지 않을 기록의 원문 하나다.
        other = root / "other.sal"
        other.write_bytes(solo.replace(b"n + 1", b"n + 2"))
        spare = root / "spare.salrec"
        self.assertEqual(self.recorded("debug", "--record", spare, "--keep-sources", kept, other, stdin=b"c\n",
                                       state=state).returncode, 0)
        need_cut = sorted({digest(text) for text in opening + [revised]})
        before = self.store_of(kept)
        self.assertEqual(sorted(before), sorted({digest(solo), digest(other.read_bytes())} | set(need_cut)))
        # 여러 판이 아닌 기록도 판 1의 해시를 필요한 것으로 본다. 저장소가 없던 run --record 기록도 같은 원문을 쓴다.
        empty = root / "empty kept"
        empty.mkdir()
        self.assertEqual(self.sources_report(empty, plain, cut, state=state),
                         {"recordings": [{"needed": 1, "missing": [digest(solo)]}, {"needed": 4, "missing": need_cut}],
                          "stored": 0, "unneeded": [], "ignored": []})
        expected = {"recordings": [{"needed": 1, "missing": []}] * 3 + [{"needed": 4, "missing": []}], "stored": 6,
                    "unneeded": [digest(other.read_bytes())], "ignored": []}
        self.assertEqual(self.sources_report(kept, plain, stop, resumed, cut, state=state), expected)
        self.assertEqual(self.store_of(kept), before)
        replays = [self.replay_without(cut, kept, tree, state=state),
                   [(r.returncode, r.stdout, r.stderr) for r in (self.recorded("replay", stop, state=state),
                                                                 self.recorded("replay", resumed, state=state))]]
        self.assertEqual(replays[1][1], (0, b"6\n", b""))
        self.assertEqual(self.sources_report(kept, plain, stop, resumed, cut, prune=True, state=state),
                         dict(expected, removed=expected["unneeded"]))
        self.assertEqual(self.store_of(kept), {name: text for name, text in before.items() if name != digest(other.read_bytes())})
        self.assertEqual([self.replay_without(cut, kept, tree, state=state),
                          [(r.returncode, r.stdout, r.stderr) for r in (self.recorded("replay", stop, state=state),
                                                                        self.recorded("replay", resumed, state=state))]],
                         replays)
        # 중단 기록 하나만 남기면 v2 여러 판 기록의 원문이 모두 후보다.
        only = self.sources_report(kept, stop, state=state)
        self.assertEqual(only["unneeded"], need_cut)

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_sources_leaves_unknown_entries_and_removes_nothing_when_a_recording_cannot_be_read(self):
        state = self.key_state()
        kept = self.source.parent / "odd kept"
        self.write(self.SOLO)
        solo = self.source.read_bytes()
        record = self.source.with_name("solo-run.salrec")
        done = self.recorded("debug", "--record", record, "--keep-sources", kept, self.source, stdin=b"c\n", state=state)
        self.assertEqual(done.returncode, 0, done.stderr)
        other = self.source.with_name("other.sal")
        other.write_bytes(solo.replace(b"n + 1", b"n + 2"))
        spare_record = self.source.with_name("spare.salrec")
        self.assertEqual(self.recorded("debug", "--record", spare_record, "--keep-sources", kept, other, stdin=b"c\n",
                                       state=state).returncode, 0)
        digest = lambda text: sha_hex(text).decode()
        spare = digest(other.read_bytes())
        # 이 저장소가 만든 것이 아닌 항목들이다. 해시 이름의 디렉터리·링크(따르면 이름과 같은 내용이다)·FIFO, 내용과 이름이
        # 다른 파일, 해시가 아닌 이름(세션의 임시 이름, 출력할 수 없는 바이트 포함)이다.
        target = self.source.with_name("linked")
        target.write_bytes(b"linked")
        (kept / digest(b"dir")).mkdir()
        (kept / digest(b"dir") / "inside").write_bytes(b"inside")
        os.symlink(target, kept / digest(b"linked"))
        os.mkfifo(kept / digest(b"fifo"))
        (kept / digest(b"elsewhere")).write_bytes(b"not elsewhere")
        (kept / "notes.txt").write_bytes(b"notes")
        (kept / ".salus-src-0123456789abcdef").write_bytes(b"partial")
        odd = b"caf\xc3\xa9\x01"
        with open(os.path.join(os.fsencode(kept), odd), "wb") as handle: handle.write(b"odd")
        reasons = {os.fsencode(digest(b"dir")): "directory", os.fsencode(digest(b"linked")): "link",
                   os.fsencode(digest(b"fifo")): "special", os.fsencode(digest(b"elsewhere")): "content",
                   b"notes.txt": "name", b".salus-src-0123456789abcdef": "name", odd: "name"}
        ignored = [{"nameHex": name.hex(), "reason": reasons[name]} if name == odd else
                   {"name": name.decode(), "reason": reasons[name]} for name in sorted(reasons)]
        before = self.store_entries(kept)
        expected = {"recordings": [{"needed": 1, "missing": []}], "stored": 2, "unneeded": [spare], "ignored": ignored}
        self.assertEqual(self.sources_report(kept, record, state=state), expected)
        self.assertEqual(self.store_entries(kept), before)
        # 읽을 수 없는 기록(키 없음, 손상, 모르는 형식, 없는 파일)이 하나라도 있으면 저장소를 열지 않고 아무것도 지우지 않는다.
        corrupt, unknown = self.source.with_name("corrupt.salrec"), self.source.with_name("unknown.salrec")
        sealed = record.read_bytes()
        corrupt.write_bytes(sealed[:-1] + bytes([sealed[-1] ^ 1]))
        unknown.write_bytes(b"SALREC09" + bytes(100))
        keyless = self.source.parent / "keyless state"
        cases = [((record,), keyless, 1, b"a private recording key directory owned by this user is required"),
                 ((record, corrupt), state, 2, b"recording authentication failed"),
                 ((unknown, record), state, 1, b"invalid or unsupported recording"),
                 ((record, self.source.with_name("absent.salrec")), state, 2, b"cannot read a valid recording")]
        for records, owner, index, why in cases:
            for prune in (False, True):
                run = self.sources_run(kept, *records, prune=prune, state=owner)
                self.assertEqual((run.returncode, run.stdout, run.stderr),
                                 (2, b"", b"salus: cannot determine the sources --keep recording %d needs: %s; nothing was "
                                          b"removed\n" % (index, why)), (records, prune))
                self.assertEqual(self.store_entries(kept), before)
        self.assertFalse(keyless.exists())
        # 저장소 경로가 심볼릭 링크이면 표기와 상관없이 거부한다.
        link = self.source.parent / "store link"
        os.symlink(kept, link)
        for spelled in (link, str(link) + "/", str(link) + "//"):
            run = self.sources_run(spelled, record, prune=True, state=state)
            self.assertEqual((run.returncode, run.stdout, run.stderr),
                             (2, b"", b"salus: sources requires a directory that is not a symbolic link\n"), spelled)
        self.assertEqual(self.store_entries(kept), before)
        # 지우지 못하면 그때까지 지운 것(없다)과 멈춘 항목을 보고하고 2다. 그 뒤의 정리는 후보만 지우고 낯선 항목은 그대로다.
        if os.geteuid() != 0:
            kept.chmod(0o500)
            try:
                run = self.sources_run(kept, record, prune=True, state=state)
            finally:
                kept.chmod(0o700)
            self.assertEqual((run.returncode, json.loads(run.stdout), run.stderr),
                             (2, dict(expected, removed=[], failed=spare),
                              b'salus: cannot remove a source from the store; "removed" lists the sources removed before '
                              b'it\n'))
            self.assertEqual(self.store_entries(kept), before)
        self.assertEqual(self.sources_report(kept, record, prune=True, state=state), dict(expected, removed=[spare]))
        del before[os.fsencode(spare)]
        self.assertEqual(self.store_entries(kept), before)
        self.assertEqual(self.sources_report(kept, record, prune=True, state=state),
                         dict(expected, stored=1, unneeded=[], removed=[]))
        # 교체 지점의 해시를 담지 않은 이전 판의 단일 소스 여러 판 기록은 판 2 이후를 정할 수 없으므로 거부한다.
        if baseline := self.single_source_replay_baseline():
            old = self.source.with_name("old.salrec")
            code, out, err = self.solo_session(old, None, state, [("b 10", None), ("c", None), ("c", None),
                                                                  ("reload", solo.replace(b"n + 1", b"n * 10").decode()),
                                                                  ("d 10\nc", None)], binary=baseline)
            self.assertEqual((code, out), (0, b"31\n"), err)
            self.write(self.SOLO)
            run = self.sources_run(kept, record, old, prune=True, state=state)
            self.assertEqual((run.returncode, run.stdout, run.stderr),
                             (2, b"", b"salus: cannot determine the sources --keep recording 2 needs: it does not record "
                                      b"the hashes of its reloaded revisions; nothing was removed\n"))
            self.assertEqual(self.store_entries(kept), before)
        else:
            self.skipTest("SALUS_BASELINE_SINGLE_SOURCE_REPLAY_COMPILER is not set")

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_sources_protects_kept_recording_and_key_by_inode(self):
        state = self.key_state()
        kept = state / "salus"
        self.write(self.SOLO)
        record = self.source.with_suffix(".salrec")
        edited = self.SOLO.replace("n + 1", "n * 10")
        code, out, err = self.solo_session(record, kept, state, [("b 10", None), ("c", None), ("c", None),
                                                                 ("reload", edited), ("d 10\nc", None)])
        self.assertEqual((code, out), (0, b"31\n"), err)
        self.source.unlink()
        sealed = record.read_bytes()
        stored_record = kept / sha_hex(sealed).decode()
        record.rename(stored_record)
        os.link(stored_record, record)
        key = kept / "record.key"
        stored_key = kept / sha_hex(key.read_bytes()).decode()
        os.link(key, stored_key)
        spare = kept / sha_hex(b"spare").decode()
        spare.write_bytes(b"spare")
        reasons = {stored_record.name: "kept-recording", key.name: "recording-key", stored_key.name: "recording-key"}
        ignored = [{"name": name, "reason": reasons[name]} for name in sorted(reasons)]
        expected = {"recordings": [{"needed": 2, "missing": []}], "stored": 3, "unneeded": [spare.name], "ignored": ignored}
        before = self.store_entries(kept)
        self.assertEqual(self.sources_report(kept, stored_record, state=state), expected)
        # 저장소 밖의 하드 링크로 기록을 지정해도 저장소 안에 있는 같은 inode를 보호한다.
        self.assertEqual(self.sources_report(kept, record, state=state), expected)
        self.assertEqual(self.store_entries(kept), before)
        self.assertEqual(self.sources_report(kept, stored_record, prune=True, state=state),
                         dict(expected, removed=[spare.name]))
        del before[os.fsencode(spare.name)]
        self.assertEqual(self.store_entries(kept), before)
        replay = self.replays(stored_record, kept, state=state)
        self.assertEqual((replay.returncode, replay.stdout, replay.stderr), (0, b"31\n", b""))

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_sources_missing_matches_replay_for_links_fifo_and_wrong_content(self):
        state = self.key_state()
        kept = self.source.parent / "kept"
        self.write(self.SOLO)
        original = self.source.read_bytes()
        record = self.source.with_suffix(".salrec")
        edited = self.SOLO.replace("n + 1", "n * 10")
        code, out, err = self.solo_session(record, kept, state, [("b 10", None), ("c", None), ("c", None),
                                                                 ("reload", edited), ("d 10\nc", None)])
        self.assertEqual((code, out), (0, b"31\n"), err)
        self.source.unlink()
        good = self.source.with_name("good")
        good.write_bytes(original)
        bad = self.source.with_name("bad")
        bad.write_bytes(b"wrong")
        entry = kept / sha_hex(original).decode()
        entry.unlink()
        for case, reason, status in (("good link", "link", 0), ("bad link", "link", 2),
                                     ("FIFO", "special", 2), ("wrong bytes", "content", 2)):
            with self.subTest(case=case):
                if case.endswith("link"):
                    entry.symlink_to("../" + (good if status == 0 else bad).name)
                elif case == "FIFO":
                    os.mkfifo(entry)
                else:
                    entry.write_bytes(bad.read_bytes())
                try:
                    replay = self.replays(record, kept, state=state)
                    self.assertEqual(replay.returncode, status, replay.stderr)
                    if status == 0: self.assertEqual(replay.stdout, b"31\n")
                    report = self.sources_report(kept, record, state=state)
                    self.assertEqual(report["recordings"], [{"needed": 2, "missing": [entry.name] if status else []}])
                    self.assertEqual(report["ignored"], [{"name": entry.name, "reason": reason}])
                    self.assertEqual(report["unneeded"], [])
                finally:
                    entry.unlink()

    def prune_interposer(self, state, candidate_name):
        probe = self.source.with_name("replace.c")
        probe.write_text(r"""
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef __APPLE__
#define INTERPOSE(wrapper, original) \
    __attribute__((used, section("__DATA,__interpose"))) \
    static const void *const binding_##original[] = {wrapper, original}
#else
#define intercept_renameat renameat
#define intercept_rename_exclusive renameat2
#define intercept_unlinkat unlinkat
#endif

typedef int (*rename_at)(int, const char *, int, const char *);
typedef int (*rename_exclusive)(int, const char *, int, const char *, unsigned int);
typedef int (*unlink_at)(int, const char *, int);

static int candidate(const char *name) {
    const char *target = getenv("SALUS_TEST_PRUNE_TARGET");
    return target && strcmp(name, target) == 0;
}

int intercept_renameat(int from, const char *name, int to, const char *temp) {
#ifdef __APPLE__
    rename_at real = renameat;
#else
    rename_at real = (rename_at)dlsym(RTLD_NEXT, "renameat");
#endif
    if (!real) _exit(98);
    int inject = candidate(name);
    if (inject && getenv("SALUS_TEST_PRUNE_UNSUPPORTED")) return real(from, name, to, temp);
    if (inject && getenv("SALUS_TEST_PRUNE_COLLISION")) {
        // 수정 전 구현이 예약한 파일을 격리 직전에 다른 파일로 바꾼다.
        if (real(to, "../collision", to, temp) != 0) _exit(99);
        return real(from, name, to, temp);
    }
    if (inject && real(from, "replacement", from, name) != 0) _exit(99);
    int result = real(from, name, to, temp);
    if (inject && result == 0 && getenv("SALUS_TEST_PRUNE_OCCUPIED") &&
        real(from, "new-original", from, name) != 0) _exit(99);
    return result;
}

int intercept_rename_exclusive(int from, const char *name, int to, const char *temp, unsigned int flags) {
#ifdef __APPLE__
    rename_exclusive real = renameatx_np;
    rename_at move = renameat;
#else
    rename_exclusive real = (rename_exclusive)dlsym(RTLD_NEXT, "renameat2");
    rename_at move = (rename_at)dlsym(RTLD_NEXT, "renameat");
#endif
    if (!real || !move) _exit(98);
    if (!candidate(name)) return real(from, name, to, temp, flags);
    if (getenv("SALUS_TEST_PRUNE_PAUSE")) {
        static const char ready[] = "prune ready\n";
        char go;
        if (write(STDERR_FILENO, ready, sizeof(ready) - 1) != sizeof(ready) - 1 || read(STDIN_FILENO, &go, 1) != 1)
            _exit(99);
        return real(from, name, to, temp, flags);
    }
    if (getenv("SALUS_TEST_PRUNE_UNSUPPORTED")) {
        errno = ENOTSUP;
        return -1;
    }
    const char *collision = getenv("SALUS_TEST_PRUNE_COLLISION");
    if (collision) {
        static int injected;
        if ((!injected || strcmp(collision, "always") == 0) &&
            linkat(to, "../collision", to, temp, 0) != 0 && errno != EEXIST) _exit(99);
        injected = 1;
        return real(from, name, to, temp, flags);
    }
    if (move(from, "replacement", from, name) != 0) _exit(99);
    int result = real(from, name, to, temp, flags);
    if (result == 0 && getenv("SALUS_TEST_PRUNE_OCCUPIED") &&
        move(from, "new-original", from, name) != 0) _exit(99);
    return result;
}

int intercept_unlinkat(int dir, const char *name, int flags) {
#ifdef __APPLE__
    unlink_at real = unlinkat;
    rename_at move = renameat;
#else
    unlink_at real = (unlink_at)dlsym(RTLD_NEXT, "unlinkat");
    rename_at move = (rename_at)dlsym(RTLD_NEXT, "renameat");
#endif
    if (!real || !move) _exit(98);
    if (candidate(name) && move(dir, "replacement", dir, name) != 0) _exit(99);
    return real(dir, name, flags);
}

#ifdef __APPLE__
INTERPOSE(intercept_renameat, renameat);
INTERPOSE(intercept_rename_exclusive, renameatx_np);
INTERPOSE(intercept_unlinkat, unlinkat);
#endif
""", encoding="utf-8")
        mac = sys.platform == "darwin"
        library = probe.with_suffix(".dylib" if mac else ".so")
        compile_probe = subprocess.run(["cc", "-dynamiclib" if mac else "-shared", "-fPIC", str(probe),
                                        "-o", str(library), *([] if mac else ["-ldl"])], capture_output=True,
                                       timeout=12)
        self.assertEqual(compile_probe.returncode, 0, compile_probe.stderr)
        env = dict(os.environ, XDG_STATE_HOME=str(state), SALUS_TEST_PRUNE_TARGET=candidate_name)
        env["DYLD_INSERT_LIBRARIES" if mac else "LD_PRELOAD"] = str(library)
        return env

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "dynamic linker interposition")
    def test_sources_prune_holds_its_lock_through_removal_and_releases_it_on_crash(self):
        import select
        state = self.key_state()
        self.write(self.SOLO)
        baseline = self.source.with_suffix(".salrec")
        self.assertEqual(self.recorded("run", "--record", baseline, self.source, state=state).returncode, 0)
        kept = self.source.parent / "kept"
        kept.mkdir()
        candidate = kept / sha_hex(b"spare").decode()
        candidate.write_bytes(b"spare")
        env = dict(self.prune_interposer(state, candidate.name), SALUS_TEST_PRUNE_PAUSE="1")
        args = [str(BINARY), "sources", str(kept), "--keep", str(baseline), "--prune"]
        with subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env) as child:
            try:
                self.assertTrue(select.select([child.stderr], [], [], 10)[0], "prune did not reach isolation")
                self.assertEqual(child.stderr.readline(), b"prune ready\n")
                busy = (2, b"", b"salus: source store is busy; retry after recording or pruning finishes\n")
                prune = self.sources_run(kept, baseline, prune=True, state=state)
                self.assertEqual((prune.returncode, prune.stdout, prune.stderr), busy)
                target = self.source.with_name("blocked.salrec")
                writer = self.recorded("debug", "--record", target, "--keep-sources", kept, self.source, stdin=b"c\n", state=state)
                self.assertEqual((writer.returncode, writer.stdout, writer.stderr), busy)
                self.assertFalse(target.exists())
                self.assertEqual(self.sources_report(kept, baseline, state=state)["unneeded"], [candidate.name])
                self.assertEqual(self.store_entries(kept), {os.fsencode(candidate.name): ("file", b"spare")})
            finally:
                child.kill()
                child.communicate(timeout=10)
        self.assertEqual(self.sources_report(kept, baseline, prune=True, state=state)["removed"], [candidate.name])
        self.assertEqual(list(kept.iterdir()), [])

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "dynamic linker interposition")
    def test_sources_prune_restores_a_candidate_replaced_before_isolation(self):
        state = self.key_state()
        self.write(self.SOLO)
        record = self.source.with_suffix(".salrec")
        run = self.recorded("run", "--record", record, self.source, state=state)
        self.assertEqual(run.returncode, 0, run.stderr)
        kept = self.source.parent / "kept"
        kept.mkdir()
        candidate = kept / sha_hex(b"spare").decode()
        # 격리 직전 호출에서 후보를 교체한다.
        env = self.prune_interposer(state, candidate.name)
        for occupied in (False, True):
            with self.subTest(occupied=occupied):
                candidate.write_bytes(b"spare")
                (kept / "replacement").write_bytes(b"replacement bytes")
                if occupied:
                    (kept / "new-original").write_bytes(b"new original")
                    env["SALUS_TEST_PRUNE_OCCUPIED"] = "1"
                run = subprocess.run([str(BINARY), "sources", str(kept), "--keep", str(record), "--prune"],
                                     capture_output=True, env=env, timeout=12)
                self.assertEqual(run.returncode, 2, (run.stdout, run.stderr))
                report = json.loads(run.stdout)
                self.assertEqual((report["unneeded"], report["removed"], report["failed"]),
                                 ([candidate.name], [], candidate.name))
                if occupied:
                    isolated = report["isolated"]
                    self.assertRegex(isolated, r"^\.salus-prune-[0-9a-f]{32}$")
                    self.assertEqual(candidate.read_bytes(), b"new original")
                    self.assertEqual((kept / isolated).read_bytes(), b"replacement bytes")
                    again = self.sources_report(kept, record, prune=True, state=state)
                    self.assertIn({"name": isolated, "reason": "name"}, again["ignored"])
                    self.assertEqual((kept / isolated).read_bytes(), b"replacement bytes")
                else:
                    self.assertNotIn("isolated", report)
                    self.assertEqual(candidate.read_bytes(), b"replacement bytes")
                    self.assertEqual(list(kept.iterdir()), [candidate])

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "dynamic linker interposition")
    def test_sources_prune_preserves_occupied_isolation_names(self):
        state = self.key_state()
        self.write(self.SOLO)
        record = self.source.with_suffix(".salrec")
        run = self.recorded("run", "--record", record, self.source, state=state)
        self.assertEqual(run.returncode, 0, run.stderr)
        collision = self.source.with_name("collision")
        candidate_name = sha_hex(b"spare").decode()
        probe_env = self.prune_interposer(state, candidate_name)
        for mode in ("always", "once", "unsupported"):
            with self.subTest(mode=mode):
                kept = self.source.with_name(mode)
                kept.mkdir()
                candidate = kept / candidate_name
                candidate.write_bytes(b"spare")
                collision.write_bytes(b"other bytes")
                env = dict(probe_env)
                if mode == "unsupported":
                    env["SALUS_TEST_PRUNE_UNSUPPORTED"] = "1"
                else:
                    env["SALUS_TEST_PRUNE_COLLISION"] = mode
                run = subprocess.run([str(BINARY), "sources", str(kept), "--keep", str(record), "--prune"],
                                     capture_output=True, env=env, timeout=12)
                self.assertTrue(run.stdout, run.stderr)
                report = json.loads(run.stdout)
                self.assertEqual(report["unneeded"], [candidate.name])
                self.assertNotIn("isolated", report)
                occupied = list(kept.glob(".salus-prune-*"))
                if mode == "always":
                    self.assertGreater(len(occupied), 1, (run.stdout, run.stderr))
                else:
                    self.assertEqual(len(occupied), int(mode == "once"), (run.stdout, run.stderr))
                for name in occupied:
                    self.assertEqual(name.read_bytes(), b"other bytes")
                if mode == "once":
                    self.assertEqual((run.returncode, report["removed"], run.stderr), (0, [candidate.name], b""))
                    self.assertNotIn("failed", report)
                    self.assertFalse(candidate.exists())
                else:
                    self.assertEqual((run.returncode, report["removed"], report.get("failed")), (2, [], candidate.name))
                    self.assertEqual(candidate.read_bytes(), b"spare")
                    self.assertEqual(b"exclusive rename is not supported" in run.stderr, mode == "unsupported")

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_sources_leaves_recording_and_replay_as_in_the_previous_cli(self):
        baseline = self.store_prune_baseline()
        if not baseline: self.skipTest("SALUS_BASELINE_STORE_PRUNE_COMPILER is not set")
        state = self.key_state()
        _, unseal = self.aead()
        # 같은 여러 판 세션을 두 CLI로 기록하면 저장소가 같고, 서로의 기록을 같은 출력으로 읽고 재생한다.
        made = {}
        for tool in (baseline, BINARY):
            root = self.usage_twins(f"tree {tool == BINARY}")
            record, kept = root.with_suffix(".salrec"), root.with_name(root.name + " kept")
            self.usage_session(root, record, state, kept, binary=tool)
            made[tool] = (root, record, kept)
        self.assertEqual(self.store_of(made[baseline][2]), self.store_of(made[BINARY][2]))
        for root, record, kept in made.values():
            for args in (["--info"], ["--info", "--debug-sources", "1", "--summary"], ["--sources-from", kept],
                         ["--sources-from", kept, "--debug"]):
                a, b = (self.old(tool, "replay", record, *args, stdin=b"c\n", state=state) for tool in (baseline, BINARY))
                self.assertEqual((b.returncode, b.stdout, b.stderr), (a.returncode, a.stdout, a.stderr), args)
        # 단일 소스의 기록·디버그·중단 기록의 재생과 이어 가기도 같다.
        self.write(self.SOLO)
        records = []
        for tool in (baseline, BINARY):
            record, kept = self.source.with_name(f"solo {tool == BINARY}.salrec"), self.source.parent / f"solo {tool == BINARY}"
            run = self.old(tool, "debug", "--record", record, "--keep-sources", kept, self.source, stdin=b"b 10\nc\nq\n",
                           state=state)
            records.append((record, kept, (run.returncode, run.stdout, run.stderr)))
        self.assertEqual(records[0][2], records[1][2])
        self.assertEqual(unseal(records[0][0]), unseal(records[1][0]))
        self.assertEqual(self.store_of(records[0][1]), self.store_of(records[1][1]))
        for args, stdin in (([], b""), (["--debug"], b"c\nresume\nc\n"), (["--info"], b"")):
            a, b = (self.old(tool, "replay", records[0][0], *args, stdin=stdin, state=state) for tool in (baseline, BINARY))
            self.assertEqual((b.returncode, b.stdout, b.stderr), (a.returncode, a.stdout, a.stderr), args)


if __name__ == "__main__":
    if len(sys.argv) > 1 and Path(sys.argv[1]).is_file():
        BINARY = Path(sys.argv.pop(1)).resolve()
    run = unittest.main(verbosity=2, exit=not SANITIZE_NATIVE_REPL)
    if not run.result.testsRun or run.result.skipped:
        sys.exit("native REPL sanitizer verification requires a nonempty suite with no skipped tests")
    sys.exit(0 if run.result.wasSuccessful() else 1)
