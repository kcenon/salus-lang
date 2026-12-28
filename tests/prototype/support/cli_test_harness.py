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


ROOT = Path(__file__).resolve().parents[3]
BINARY = ROOT / "compiler/prototype/build/salus"
SANITIZE_NATIVE_REPL = os.environ.get("SALUS_TEST_NATIVE_REPL_SANITIZE") == "1"
GUARDS = '''module resources;
struct Guard { label: str; ~Guard() { trace::audit(self.label); } }
fn make(label: str) -> Guard { Guard { label } }
'''


def invoke(*args, stdin=None):
    return subprocess.run([str(BINARY), *map(str, args)], input=stdin, capture_output=True, text=True, timeout=12)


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


def dynamic_asan_runtime(binary):
    """실행 파일이 공유 라이브러리로 링크한 ASan 런타임의 경로 목록이다. 정적 링크나 새니타이저 없는 빌드면 비어 있다.

    ldd를 찾지 못하면 빈 목록을 돌려준다. 그때 ASan 처리계는 시작을 거부하므로 시험은 조용히 통과하지 않고 실패한다.
    """
    try:
        listing = subprocess.run(["ldd", str(binary)], capture_output=True, text=True, timeout=12)
    except FileNotFoundError:
        return []
    runtimes = []
    for line in listing.stdout.splitlines():
        name, arrow, location = line.strip().partition(" => ")
        if arrow and re.fullmatch(r"lib(?:asan|clang_rt\.asan(?:-\w+)?)\.so(?:\.\d+)*", name):
            runtimes.append(location.rsplit(" (", 1)[0])
    return runtimes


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



class PrototypeCLIBase(unittest.TestCase):

    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.source = Path(scratch.name) / "case.sal"

    def write(self, source):
        self.source.write_text(source, encoding="utf-8")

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

    def assert_engines(self, expected, *native_modes, schedule=(), stdin=None):
        """AST, MIR와 네이티브(각 실행 인수 묶음)가 같은 종료 상태·출력·오류를 내는지 대조한다."""
        for engine in ("ast", "mir"):
            run = invoke("run", "--engine", engine, *schedule, self.source, stdin=stdin)
            self.assertEqual((run.returncode, run.stdout, run.stderr), expected, engine)
        binary = self.source.parent / "native-tasks"
        self.assertEqual(invoke("build", "-o", binary, self.source).returncode, 0)
        for args in native_modes or ((),):
            run = subprocess.run([binary, *schedule, *args], input=stdin, capture_output=True, text=True, timeout=10)
            self.assertEqual((run.returncode, run.stdout, run.stderr), expected, args)

    def linked_debug(self, entry, commands, *flags, tree=None):
        root = tree or self.source.parent / "linked"
        if not root.exists():
            shutil.copytree(ROOT / "review/g2-coverage/linked", root,
                            ignore=shutil.ignore_patterns("*.py", "__pycache__"))
        return root, subprocess.run([str(BINARY), "debug", *map(str, flags), str(root / entry)], input=commands,
                                    capture_output=True, text=True, timeout=10)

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

    def fmt(self, source, *args):
        return subprocess.run([str(BINARY), "fmt", *args, "--stdin"], input=source, capture_output=True, timeout=12)

    def inspect(self, source):
        result = subprocess.run([str(BINARY), "inspect", "--stdin"], input=source, text=True,
                                capture_output=True, timeout=12)
        self.assertEqual((result.returncode, result.stderr), (0, ""), result)
        self.assertNotIn("PRIVATE-SENTINEL", result.stdout)
        data = json.loads(result.stdout)
        self.assertEqual(data["version"], 1)
        return data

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

    def native_repl_diagnostic(self, child, commands, marker):
        import select

        child.stdin.write(commands.encode())
        child.stdin.flush()
        seen = bytearray()
        while True:
            found = seen.find(marker)
            # read() can return the marker and its line terminator separately.
            if found != -1 and (marker.endswith(b"\n") or seen.find(b"\n", found + len(marker)) != -1):
                return bytes(seen)
            self.assertTrue(select.select([child.stderr], [], [], 10)[0], commands)
            chunk = os.read(child.stderr.fileno(), 4096)
            self.assertTrue(chunk, seen)
            seen.extend(chunk)

    def native_pause(self, child, commands, target, depth):
        marker = f"Paused before native call: {target} (depth {depth}).\n".encode()
        return self.native_repl_diagnostic(child, commands, marker)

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

    def recorded(self, *args, stdin=b"", state=None):
        env = dict(os.environ, XDG_STATE_HOME=str(state or self.source.parent / "private state"))
        return subprocess.run([str(BINARY), *map(str, args)], input=stdin, capture_output=True, env=env, timeout=12)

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

    @staticmethod
    def linked_banner(app, lines=11, files=4):
        return (f"Salus debugger: {app}, {lines} executable lines in {files} linked source files (type 'sources'). "
                "Type 'help' for commands; 'c' starts the program.\n")

    LINKED_OUTCOMES = {b"synthetic-long\n": struct.pack("<Bi", 1, 14), b"synthetic\n": struct.pack("<BIII", 2, 3, 4, 21),
                       b"four\n": struct.pack("<BIII", 2, 1, 4, 21)}

    NO_OUTCOME = struct.pack("<B", 0)

    INTERRUPTED = b"salus: session was reloaded or interrupted; deterministic replay unavailable (use --info)\n"

    UNSUPPORTED = b"salus: invalid or unsupported recording\n"

    NEEDS_SOURCES = (b"salus: this session reloaded function bodies; replay it with --sources-from DIR holding the "
                     b"sources of every revision (salus debug --keep-sources DIR saves them)\n")

    SEQUENCED = 128

    OLD_INTERRUPTED = (b"salus: this interrupted recording was saved by an earlier salus and does not record where its "
                       b"session ended; record the session again with this salus to replay it up to that point\n")

    END_KINDS = {"start": 0, "site": 1, "panic": 2, "data": 3, "input": 4}

    @classmethod
    def end_outcome(cls, kind="start", sequence=0, task=0, revision=0, file=0, line=0, column=0, events=0):
        """이 판의 v1·v2 중단 기록이 결과 바이트 자리에 담는 끝난 자리다(결과 3 뒤에 종류·순번·태스크·프레임 리비전·파일·행·열·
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

    def run_native(self, binary, *args, stdin=b"", state=None):
        env = dict(os.environ, XDG_STATE_HOME=str(state or self.source.parent / "private state"))
        return subprocess.run([str(binary), *map(str, args)], input=stdin, capture_output=True, env=env, timeout=20)

    def build_native(self, target, output, *flags):
        built = invoke("build", "-o", output, *flags, target)
        self.assertEqual((built.returncode, built.stdout, built.stderr), (0, "", ""), built)
        return output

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

    def fifo_run(self, state, *args, timeout=5):
        """작성자 없는 FIFO가 걸린 실행이다. 제한 시간 안에 끝나야 한다(기다리면 실패)."""
        try:
            return subprocess.run([str(BINARY), *map(str, args)], capture_output=True, timeout=timeout,
                                  env=dict(os.environ, XDG_STATE_HOME=str(state)))
        except subprocess.TimeoutExpired:
            self.fail(f"salus waited on a FIFO: {args}")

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

    def breakpoint_values(self, text):
        """디버거 기록의 locals에 나온 i 값 목록이다."""
        return [int(value) for value in re.findall(rb"  i: i32 = (-?\d+)\n", text)]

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
        # gcc의 -fsanitize=address는 ASan 런타임을 공유 라이브러리로 링크하고, 그 런타임은 초기 라이브러리 목록의
        # 맨 앞에 있지 않으면 시작을 거부한다. 처리계가 실제로 읽는 런타임을 대역보다 먼저 preload 한다.
        # ASan은 renameat·renameat2·unlinkat을 가로채지 않으므로 런타임이 앞에 있어도 대역의 정의가 처리계의 호출에 잡힌다.
        preload = [str(library)] if mac else [*dynamic_asan_runtime(BINARY), str(library)]
        env["DYLD_INSERT_LIBRARIES" if mac else "LD_PRELOAD"] = ":".join(preload)
        return env


def run_cli_unittest(caller_globals=None):
    global BINARY
    if len(sys.argv) > 1 and Path(sys.argv[1]).is_file():
        BINARY = Path(sys.argv.pop(1)).resolve()
        if caller_globals is not None:
            caller_globals["BINARY"] = BINARY
    run = unittest.main(verbosity=2, exit=not SANITIZE_NATIVE_REPL)
    if not run.result.testsRun or run.result.skipped:
        sys.exit("native REPL sanitizer verification requires a nonempty suite with no skipped tests")
    sys.exit(0 if run.result.wasSuccessful() else 1)
