"""Salus prototype CLI regression suite (test_cli_lang_core)."""
import hashlib
import itertools
import json
import operator
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from contextlib import contextmanager
from fractions import Fraction
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent / "support"))
import cli_test_harness  # noqa: E402
from cli_test_harness import (  # noqa: E402
    BINARY,
    FIXTURE_KEY,
    GUARDS,
    LINKED_ORDER,
    RECORDING_CASES,
    ROOT,
    SANITIZE_NATIVE_REPL,
    EditorChannel,
    PrototypeCLIBase,
    dynamic_asan_runtime,
    invoke,
    linked_digest,
    linked_sources,
    program,
    record_field,
    record_payload,
    revision_tail,
    run_cli_unittest,
    sha_hex,
)


class PrototypeCLILangCore(PrototypeCLIBase):

    def test_nested_numeric_wrappers_survive_inference_cleanup(self):
        # The outer tuple references an ephemeral tuple and an Option. Their
        # lifetime must not depend on the order in which cache entries iterate.
        self.write("""module nested;
fn main() {
    let choice = (Some(41), false);
    let sample = (([0x25, 0b10], true), choice);
    io::println(sample.0.0[1]);
    io::println(sample.1.0 ?? 0);
}""")
        self.assert_engines((0, "2\n41\n", ""))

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
    def test_live_io_replay_rejects_before_reading_external_input(self):
        state = self.key_state()
        seal, _ = self.aead()
        source = program('io::println("started"); let data = bytes::new(1);')
        self.write(source)
        target = self.source.with_name("external.salrec")
        consumed = b"fixture\n"
        seal(target, b"SALREC01", record_payload(self.source, [source.encode()], consumed, flags=4))
        env = dict(os.environ, XDG_STATE_HOME=str(state))
        for args in ((), ("--engine", "ast"), ("--debug",)):
            with self.subTest(args=args):
                reader, writer = os.pipe()
                with os.fdopen(reader, "rb") as fixture:
                    with os.fdopen(writer, "wb") as source_stream:
                        source_stream.write(consumed + b"unused")
                    run = subprocess.run([str(BINARY), "replay", target, "--input", "/dev/stdin", *args],
                                         stdin=fixture, capture_output=True, timeout=12, env=env)
                    self.assertEqual((run.returncode, run.stdout, run.stderr),
                                     (2, b"", b"salus: binary I/O is unavailable in recording or replay\n"))
                    self.assertEqual(fixture.read(), consumed + b"unused")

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


if __name__ == "__main__":
    run_cli_unittest(globals())
