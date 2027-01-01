"""Salus prototype CLI regression suite (test_cli_record_revision)."""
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


class PrototypeCLIRecordRevision(PrototypeCLIBase):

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
        seal, _ = self.aead()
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
                # --info 세 질의는 새 필드를 넣지 않는다.
                for query in (["--info"], ["--info", "--debug-sources", "1"], ["--info", "--debug-sources", "1", "--summary"]):
                    new = self.recorded("replay", target, *query, state=state)
                    self.assertEqual(new.returncode, 0, new.stderr)
                    self.assertNotIn(b"sequence", new.stdout)
                    self.assertNotIn(b"end", new.stdout)
        # 이 판이 쓴 단일 소스 여러 판·중단 기록은 --info 질의로 메타데이터를 읽을 수 있다.
        news = {"revised": record_payload(path, [first], flags=4 | 16 | self.SEQUENCED, outcome=self.NO_OUTCOME,
                                          tail=self.single_tail([(1, 1, 10, 9, at, edited)])),
                "stopped": record_payload(path, [first], flags=4 | 32,
                                          outcome=self.end_outcome("site", at, 1, 1, 0, 10, 9)),
                "start": record_payload(path, [first], flags=4 | 32, outcome=self.end_outcome())}
        for name, plain in news.items():
            target = self.source.with_name(f"new-{name}.salrec")
            seal(target, b"SALREC01", plain)
            self.assertEqual(self.recorded("replay", target, "--info", state=state).returncode, 0)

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
            # 판 3의 내용 주소에 잠시 잘못된 바이트를 둔다.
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

    def test_cl47_pseudonymize_phi_recording_replay_and_wrong_key_rejection(self):
        state = self.key_state()
        wrong_state = self.source.parent / "wrong_state"
        wrong_state.mkdir()
        self.write('module rec47;\nfn main() {\n    io::println(io::read_line());\n}\n')
        fixture = self.source.with_name("phi47.txt")
        fixture.write_bytes(b"79927398713 Lee^Mina\n")
        rec = self.source.with_name("pseudo47.salrec")
        r = self.recorded("run", "--record", rec, "--embed-input", "--pseudonymize-phi",
                          "--input", fixture, self.source, state=state)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertNotIn(b"79927398713", r.stdout)
        self.assertNotIn(b"Lee", r.stdout)
        self.assertNotIn(b"79927398713", rec.read_bytes())
        self.assertNotIn(r.stdout.strip(), rec.read_bytes())
        rep = self.recorded("replay", rec, state=state)
        self.assertEqual((rep.returncode, rep.stdout), (0, r.stdout), rep.stderr)
        bad = self.recorded("replay", rec, state=wrong_state)
        self.assertEqual(bad.returncode, 2)


if __name__ == "__main__":
    run_cli_unittest(globals())
