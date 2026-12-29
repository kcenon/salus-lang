"""Salus prototype CLI regression suite (test_cli_record_interrupted)."""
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


class PrototypeCLIRecordInterrupted(PrototypeCLIBase):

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
    def test_v2_interrupted_flag_accepts_only_an_outcome_free_mir_session(self):
        state = self.key_state()
        seal, _ = self.aead()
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

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_v1_debug_records_add_an_end_only_when_interrupted(self):
        state = self.key_state()
        _, unseal = self.aead()
        self.write(program('let s = io::read_line(); io::println(text::byte_len(s));'))
        texts = [self.source.read_bytes()]
        # 단일 소스 재생을 지원하기 전의 CLI는 중단 때 결과 0을 썼다. 이제는 결과 3과 끝난 자리를 쓴다.
        # 완주한 기록은 그대로다. 이전 CLI가 없어도 네 세션의 평문 전체를 독립 작성기와 대조한다.
        cases = ((b"q\n", self.end_outcome()),
                 (b"s\nq\n", self.end_outcome("site", 1, 1, 1, 0, 3, 1)),
                 (b"c\nabc\n", None),
                 (b"", self.end_outcome()))
        for i, (commands, end) in enumerate(cases):
            with self.subTest(v1=commands):
                new = self.source.with_name(f"new-{i}.salrec")
                after = self.recorded("debug", "--record", new, self.source, stdin=commands, state=state)
                self.assertEqual((after.returncode, after.stdout), (0, b"4\n" if end is None else b""), after.stderr)
                consumed, flags = (b"abc\n", 4) if end is None else (b"", 4 | 32)
                expected = record_payload(self.source.absolute(), texts, consumed, flags=flags,
                                          outcome=self.NO_OUTCOME if end is None else end)
                self.assertEqual(unseal(new), (b"SALREC01", expected))
                previous = expected if end is None else self.without_end(expected, end)
                for name, tool, _ in self.baselines():
                    with self.subTest(baseline=name):
                        old = self.source.with_name(f"old-{i}-{name}.salrec")
                        before = self.old(tool, "debug", "--record", old, self.source, stdin=commands, state=state)
                        self.assertEqual((before.returncode, before.stdout, before.stderr),
                                         (after.returncode, after.stdout, after.stderr))
                        self.assertEqual(unseal(old), (b"SALREC01", previous))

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

    def test_checked_main_runs_and_cleans_up_on_all_engines(self):
        guard = 'struct Guard { name: str; ~Guard() { trace::audit(self.name); } }\n'
        fail = 'Err(Error::OutOfRange(739, 0, 1))'
        checked_error = "salus: [E_MAIN_ERR] main returned Err\n"
        for declaration, status, audit, kind in (
            ('fn main() -> Result<void> { let g = Guard { name: "main" }; return Ok(()); }', 0, "audit:main\n", "ok"),
            ('async fn main() -> Result<(), Error> { time::sleep_until(2).await; }', 0, "", "ok"),
            ('fn main() -> Result<void> { let g = Guard { name: "main" }; ' + fail + ' }', 1, "audit:main\n", "err"),
            ('async fn step() -> Result<void> { let g = Guard { name: "step" }; time::sleep_until(2).await; ' + fail +
             ' }\nasync fn main() -> Result<void> { let g = Guard { name: "main" }; '
             'step().await?; io::println("unreachable"); }', 1, "audit:step\naudit:main\n", "err"),
            ('fn main() -> Result<void> { let g = Guard { name: "main" };\n    assert(false);\n}',
             1, "audit:main\n", None),
        ):
            with self.subTest(declaration=declaration):
                self.write("module main_test;\n" + guard + declaration + "\n")
                stderr = audit
                if kind is None:
                    stderr += f"{self.source}:4:5: [E_RUNTIME] assertion failed\n"
                else:
                    if status: stderr += checked_error
                    stderr += f"result Result<void>:{kind}\n"
                for engine in ("ast", "mir"):
                    ran = invoke("run", "--engine", engine, "--trace-result", self.source)
                    self.assertEqual((ran.returncode, ran.stdout, ran.stderr), (status, "", stderr))
                executable = self.source.with_name("checked-main")
                built = invoke("build", "--trace-result", "-o", executable, self.source)
                self.assertEqual((built.returncode, built.stdout, built.stderr), (0, "", ""))
                ran = self.run_native(executable)
                self.assertEqual((ran.returncode, ran.stdout, ran.stderr), (status, b"", stderr.encode()))

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_checked_main_recording_preserves_outcome_across_engines(self):
        state = self.key_state()
        executable = self.source.with_name("checked-main")
        for name, declared, body, status, trace in (
            ("ok", "Result<void>", "time::sleep_until(1).await;", 0, b"result Result<void>:ok\n"),
            ("err", "Result<void>", "time::sleep_until(1).await; Err(Error::OutOfRange(739, 0, 1))",
             1, b"salus: [E_MAIN_ERR] main returned Err\nresult Result<void>:err\n"),
            ("i32", "i32", "time::sleep_until(1).await; 1", 0, b"result i32:1\n"),
            ("panic", "Result<void>", "time::sleep_until(1).await; assert(false);", 1, None),
        ):
            source = f"module main_test;\nasync fn main() -> {declared} {{ {body} }}\n"
            self.write(source)
            if trace is None:
                column = source.splitlines()[1].index("assert") + 1
                trace = f"{self.source}:2:{column}: [E_RUNTIME] assertion failed\n".encode()
            built = invoke("build", "--trace-result", "-o", executable, self.source)
            self.assertEqual((built.returncode, built.stderr), (0, ""))
            for engine in ("ast", "mir", "native"):
                with self.subTest(name=name, engine=engine):
                    record = self.source.with_name(f"{name}-{engine}.salrec")
                    if engine == "native":
                        first = self.run_native(executable, "--record", record, state=state)
                    else:
                        first = self.recorded("run", "--engine", engine, "--record", record, "--trace-result",
                                              self.source, state=state)
                    self.assertEqual((first.returncode, first.stdout, first.stderr), (status, b"", trace))
                    info = self.recorded("replay", record, "--info", "--debug-sources", "1", "--summary", state=state)
                    self.assertEqual((info.returncode, info.stderr), (0, b""))
                    self.assertEqual(json.loads(info.stdout).get("mainResult"), name if name in ("ok", "err") else None)
                    for replay in ("ast", "mir"):
                        again = self.recorded("replay", record, "--engine", replay, "--trace-result", state=state)
                        self.assertEqual((again.returncode, again.stdout, again.stderr), (status, b"", trace))
                    if name == "err":
                        debug = self.recorded("replay", record, "--debug", "--trace-result",
                                              stdin=b"continue\n", state=state)
                        self.assertEqual((debug.returncode, debug.stdout), (1, b""))
                        self.assertIn(trace + b"[program finished]\n", debug.stderr)

    def test_checked_main_exploration_distinguishes_both_variants_and_panic(self):
        source = ("module main_test;\n"
                  "async fn set(cell: AtomicI32) { cell.store(1); }\n"
                  "async fn main() -> Result<void> {\n"
                  "    let cell = AtomicI32::new(0);\n"
                  "    var seen: i32 = 0;\n"
                  "    task::scope(async |s| { s.spawn(set(cell)); seen = cell.load(); }).await;\n"
                  "    if seen == 0 { Ok() } else { ACTION Err(Error::OutOfRange(739, 0, 1)) }\n"
                  "}\n")
        for suffix, status in (("", "complete"), ("assert(false);", "panic")):
            self.write(source.replace("ACTION", suffix))
            for engine in ("ast", "mir"):
                with self.subTest(engine=engine, status=status):
                    run = invoke("run", "--engine", engine, "--explore-schedules", self.source)
                    report = json.loads(run.stdout)
                    self.assertEqual((run.returncode, report["status"]), (int(status == "panic"), status))
                    if status == "panic":
                        self.assertIn("[E_RUNTIME] assertion failed", run.stderr)
                        self.assertEqual(report["failure"]["code"], "E_RUNTIME")
                    else:
                        self.assertEqual(run.stderr, "")
                        self.assertEqual({(item["resultKind"], item["result"]) for item in report["outcomes"]},
                                         {("Result<void>", 0), ("Result<void>", 1)})
                        for item in report["outcomes"]:
                            replay = invoke("run", "--engine", engine, "--schedule-path", item["schedulePath"], self.source)
                            self.assertEqual((replay.returncode, replay.stdout, replay.stderr),
                                             (item["result"], "", "salus: [E_MAIN_ERR] main returned Err\n" if item["result"] else ""))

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
}''', "3\n9\n0\n3\ntwo\n3\n3\n")

    def test_inferred_array_nesting_uses_a_bounded_representation(self):
        declarations = ["let a0 = 1;"] + [f"let a{i} = [a{i - 1}];" for i in range(1, 300)]
        self.assertIn("nested too deeply", self.reject(program("\n".join(declarations)), "E_TYPE"))

    def test_logic_repl_and_formatter(self):
        repl = self.repl(":type false || true && false\nlet z: i32 = 0\nz != 0 && 8 / z > 1\n"
                         "true || io::read_line() == \"\"\n:quit\n")
        self.assertEqual((repl.returncode, repl.stdout.splitlines(), repl.stderr),
                         (0, ["bool", "z : i32", "false", "true"], ""))
        formatted = self.fmt(b"module m;fn f(a:bool,b:bool)->bool{!a||b&&a}")
        self.assertEqual((formatted.returncode, formatted.stderr), (0, b""))
        self.assertIn(b"    !a || b && a\n", formatted.stdout)
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)

    def test_return_expression_in_branches_and_arguments_skips_effects_and_drops_owned_temps(self):
        source = '''module proof;
struct Held { label: str; ~Held() { trace::audit(self.label); } }
fn keep(label: str) -> Held { Held { label } }
fn finish(a: Held, b: i32, c: Held) -> Held { c }
fn early(flag: bool) -> Result<Held> {
    let local = keep("local");
    let k: i32 = match flag {
        true => return Ok(keep("early")),
        false => 12,
    };
    io::println(k);
    Ok(keep("tail"))
}
fn argument() -> Held post(result: result.label == "kept") {
    let outer = keep("outer");
    finish(keep("first"), return keep("kept"), keep("skipped"))
}
fn void_return() {
    match true { true => return, false => io::println("unselected") };
    io::println("skipped");
}
fn main() -> Result<void> {
    let first = early(true)?;
    let second = early(false)?;
    let third = argument();
    void_return();
    io::println("finished");
    Ok(())
}
'''
        self.write(source)
        self.assert_engines((0, "12\nfinished\n", "audit:local\naudit:local\naudit:first\naudit:outer\n"
                             "audit:kept\naudit:tail\naudit:early\n"))
        formatted = invoke("fmt", self.source)
        self.assertEqual((formatted.returncode, formatted.stderr), (0, ""))
        self.assertIn('true => return Ok(keep("early")),', formatted.stdout)
        self.write(formatted.stdout)
        self.assertEqual(invoke("fmt", "--check", self.source).returncode, 0)

    def test_return_expression_exits_only_local_function_or_owned_future(self):
        self.write('''module proof;
fn local_call() -> i32 {
    fn local(n: i32) -> i32 { match n { 0 if return 7 => 4, other => other } }
    local(0) + local(5)
}
fn final_return() -> i32 { return 9 }
async fn value() -> i32 { time::sleep_until(1).await; 3 }
async fn main() {
    let output = async move {
        match true { true => return value().await, false => (4 as i32) }
    };
    io::println(output.await);
    io::println(local_call());
    io::println(final_return());
}
''')
        self.assert_engines((0, "3\n12\n9\n", ""))
        self.write("module proof; fn read(n: i32) -> i32 { match n { 0 => return 8, other => other } }\n")
        modes = [()]
        if sys.platform in ("darwin", "linux"):
            modes.append(("--engine", "native"))
        for flags in modes:
            with self.subTest(flags=flags):
                repl = self.repl("read(0)\nread(3)\n(return 2)\n:quit\n", *flags, self.source)
                self.assertEqual((repl.returncode, repl.stdout), (0, "8\n3\n"), repl.stderr)
                self.assertIn("cell:1:2: [E_TYPE]", repl.stderr)

    def test_match_whole_binding_is_visible_in_debugger_conditions_and_repl(self):
        self.write('''module proof;
fn main() {
    let source: i32 = 7;
    io::println(source);
}
''')
        run = invoke("debug", self.source,
                     stdin="b 4 if match source { local if local < 1 => false, result => result == 7 }\nc\nlocals\nc\n")
        self.assertEqual((run.returncode, run.stdout), (0, "7\n"), run.stderr)
        self.assertIn("source: i32 = 7", run.stderr)
        self.assertNotIn("not in scope", run.stderr)
        self.write("module proof; fn source() -> i32 { 7 }")
        expression = "match source() { n if n < 1 => 0, rest => rest + 1 }\n"
        modes = [()]
        if sys.platform in ("darwin", "linux"):
            modes.append(("--engine", "native"))
        for options in modes:
            with self.subTest(options=options):
                repl = self.repl(expression + ":type " + expression + ":quit\n", *options, self.source)
                self.assertEqual((repl.returncode, repl.stdout, repl.stderr), (0, "8\ni32\n", ""))

    def test_match_result_context_repl_and_formatter(self):
        self.valid(program("let n: i32 = 8; let r = match 0 { 0 => 7/2, 1 => 5/2, _ => n }; "
                           "io::println(r); io::println(match 0 { _ => 7/2 }); "
                           "let a: [i32; 2] = match true { true => [1, 2], false => [n; 2] }; "
                           "io::println(a[1]);"), "3\n3\n2\n")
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

    def test_for_await_polls_sequentially_and_drops_like_while_let(self):
        source = '''module proof;
struct Item {
    n: i32;
    ~Item() { trace::audit(f"drop item {self.n}"); }
}
struct Feed {
    start: i32;
    limit: i32;
    async fn next(&self) -> Option<(Item, i32)> {
        let now = time::now();
        let n = now - self.start;
        time::sleep_until(now + 1).await;
        trace::audit(f"poll {n}");
        if n == self.limit { None } else { Some((Item { n }, n)) }
    }
    ~Feed() { trace::audit("drop feed"); }
}
fn source(limit: i32) -> Feed {
    trace::audit("source");
    Feed { start: time::now(), limit }
}
async fn main() {
    for await (item, n) in source(3) {
        io::println(item.n);
        if n == 1 { continue; }
    }
    io::println(time::now());
}
'''
        expected = (0, "0\n1\n2\n4\n", "audit:source\naudit:poll 0\naudit:drop item 0\n"
                    "audit:poll 1\naudit:drop item 1\naudit:poll 2\naudit:drop item 2\n"
                    "audit:poll 3\naudit:drop feed\n")
        self.write(source)
        self.assert_engines(expected)
        formatted = invoke("fmt", self.source)
        self.assertEqual((formatted.returncode, formatted.stderr), (0, ""), formatted)
        self.assertIn("for await (item, n) in source(3)", formatted.stdout)
        self.write(formatted.stdout)
        self.assertEqual(invoke("fmt", "--check", self.source).returncode, 0)
        report = self.inspect(source)
        item = next(i for i, symbol in enumerate(report["symbols"]) if symbol["detail"] == "item: Item")
        self.assertEqual(sum(hit.get("symbol") == item for hit in report["occurrences"]), 2)

        explicit = source.replace("    for await (item, n) in source(3) {",
                                  "    { let feed = source(3); while let Some((item, n)) = feed.next().await {")
        self.write(explicit.replace("    io::println(time::now());", "    } io::println(time::now());"))
        self.assert_engines(expected)

    def test_range_formatted_spelling(self):
        source = """module named; struct Range { id: i32; }
fn show(r: Range, span: Range<i32>) { io::println(r.id); io::println(span); }
fn main() { var r= 1 .. 2; r= -2 ..= 1+2; show(Range {id: 5}, r as Range<i32,>); }"""
        self.write(source)
        formatted = invoke("fmt", self.source)
        self.assertEqual(formatted.returncode, 0)
        self.assertIn("r = -2..=1 + 2;", formatted.stdout)
        self.write(formatted.stdout)
        self.assertEqual(invoke("fmt", self.source).stdout, formatted.stdout)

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
        self.assertIn("n: i32 = 2", debug.stderr)
        self.assertIn("n: i32 = 4", debug.stderr)

    def test_loop_remainder_and_vec_index_in_fmt_repl_and_debugger(self):
        source = '''module tools;
fn first_even(v: &Vec<i32>) -> i32 { var i: i32 = 0; loop { if v[i]%2==0 {break v[i];} i+=1; } }
fn main() {
    var n: i32 = 18;
    let r = loop {
        if n % 2 == 0 {
            break n * 3;
        }
        n += 1;
    };
    io::println(r);
}
'''
        formatted = self.fmt(source.encode()).stdout.decode()
        self.assertIn("    loop {\n        if v[i] % 2 == 0 {\n            break v[i];\n        }\n        i += 1;\n    }\n",
                      formatted)
        self.assertEqual(self.fmt(formatted.encode()).stdout.decode(), formatted)
        self.write(source)
        cells = "var v = Vec::<i32>::new()\nv.push(3)\nv.push(8)\nv[1] % 3\nfirst_even(&v)\nloop { break -9 % 4; }\n"
        result = self.repl(cells, self.source)
        self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "v : Vec<i32>\n2\n8\n-1\n", ""))
        self.write(source.replace("fn main() {", "fn probe() -> i32 { var v = Vec::<i32>::new(); v.push(5); v.push(6); "
                                  "first_even(&v) % 4 }\nfn main() {"))
        native = self.repl("probe()\n10 % 4\n", "--engine", "native", self.source)
        self.assertEqual((native.returncode, native.stdout, native.stderr), (0, "2\n2\n", ""))
        # 조건부 중단점의 `%`와 loop 머리로 돌아오는 역방향 간선. n은 18에서 짝수이므로 6행에서 한 번만 멈춘다.
        self.write(source)
        dbg = subprocess.run([str(BINARY), "debug", str(self.source)], input="b 6 if n % 2 == 0\nc\nlocals\nc\n",
                             text=True, capture_output=True, timeout=10)
        self.assertEqual((dbg.returncode, dbg.stdout), (0, "54\n"), dbg)
        self.assertEqual(dbg.stderr.count("[breakpoint]"), 1, dbg.stderr)
        self.assertIn("n: i32 = 18", dbg.stderr)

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

    def test_check_keeps_aligned_local_functions_in_a_closed_block(self):
        self.write('module edits;\nfn outer() -> i32 {\n'
                   'fn inner() -> i32 { 7 }\n'
                   'async fn unused() { io::println(f"literal {{ {if true { 1 } else { 2 }} }}"); }\n'
                   '/* } */ inner()\n}\n')
        self.assertEqual(invoke("check", "--library", self.source).returncode, 0)
        self.source.write_text(self.source.read_text().replace("fn inner()", "let bad = ;\nfn inner()")
                               .replace("/* } */ inner()\n}", "let bad2 = ;\n/* } */ inner()\n}"))
        errors = invoke("check", "--library", "--max-errors", "8", self.source).stderr.splitlines()
        self.assertEqual([line.split(": [")[0] for line in errors],
                         [f"{self.source}:3:11", f"{self.source}:6:12"])

    def test_check_keeps_errors_from_nested_local_bodies_when_following_statements_are_valid(self):
        self.write('''module edits;
fn main() {
    fn parent() -> i32 {
        fn child() -> i32 { false }
        child()
    }
    io::println(parent());
}
fn next() -> bool { 5 }
''')
        checked = invoke("check", "--max-errors", "3", self.source)
        self.assertEqual((checked.returncode, checked.stdout), (1, ""))
        self.assertEqual([line.split(": [")[0] for line in checked.stderr.splitlines()],
                         [f"{self.source}:4:29", f"{self.source}:9:21"])

    def test_check_does_not_recover_failed_local_function_signatures_and_defaults(self):
        for declaration in ("fn bad(a: Missing) {}", "fn bad(a: i32 = false) {}",
                            "fn bad() -> Result<_> { missing; }"):
            for local in (declaration, f"fn enclosing() -> i32 {{ {declaration} 0 }}"):
                with self.subTest(local=local):
                    self.write(f"module edits;\nfn main() {{\n    {local}\n    let flag: bool = 5;\n}}\n")
                    checked = invoke("check", "--max-errors", "9", self.source)
                    self.assertEqual((checked.returncode, checked.stdout), (1, ""))
                    self.assertEqual(len(checked.stderr.splitlines()), 1, checked.stderr)
                    self.assertIn(":3:", checked.stderr)

    def test_check_does_not_recover_a_local_call_to_failed_module_inference(self):
        self.write('''module edits;
fn main() {
    fn local() { let x = invalid(); }
    let flag: bool = 5;
}
fn invalid() -> Result<_> { missing; }
''')
        checked = invoke("check", "--max-errors", "9", self.source)
        self.assertEqual((checked.returncode, checked.stdout), (1, ""))
        self.assertEqual(checked.stderr, invoke("check", self.source).stderr)
        self.assertEqual(len(checked.stderr.splitlines()), 1)
        self.assertIn(":6:29: [E_NAME]", checked.stderr)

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

    def test_i32_unit_conversion_preserves_exact_integer_results_and_units(self):
        self.write('''module exact_units;
const BASE: i32[s] = -2[s];
const NORMALIZED: i32[ms] = BASE as i32[ms];
fn millis(x: i32[s]) -> i32[ms] { x as i32[ms] }
fn twice(x: i32[h.ms.[degR]]) -> i32[s.s.K] { x as i32[s.s.K] }
fn enormous(x: i32[kg.kg]) -> i32[ug.ug] { x as i32[ug.ug] }
fn identity(x: i32[ms]) -> i32[ms] { x as i32[ms] }
fn main() {
    const local: i32[s] = 7[s] + 3[s];
    const local_ms: i32[ms] = local as i32[ms];
    let window: [i32[ms]; 2] = [identity(-2147483648[ms]), identity(2147483647[ms])];
    var duration: i32[ms] = 1[ms];
    duration += 2[ms];
    assert(3[ms] == duration);
    io::println(f"{NORMALIZED} {local_ms} {duration}");
    io::println(f"{window[0]} {window[1]}");
    io::println(millis(2147483[s]));
    io::println(millis(-2147483[s]));
    io::println(twice(-1073741824[h.ms.[degR]]));
    io::println(twice(1073741823[h.ms.[degR]]));
    io::println(enormous(0[kg.kg]));
    io::println(0[kg.kg] as i32[ug.ug]);
    io::println((0xA as i32[ms]) as f64[ms]);
}
''')
        expected = (0, "-2000 ms 10000 ms 3 ms\n-2147483648 ms 2147483647 ms\n2147483000 ms\n"
                    "-2147483000 ms\n-2147483648 K.s.s\n2147483646 K.s.s\n0 ug.ug\n0 ug.ug\n10 ms\n", "")
        self.assert_engines(expected)
        formatted = invoke("fmt", self.source)
        self.assertEqual((formatted.returncode, formatted.stderr), (0, ""))
        self.write(formatted.stdout)
        self.assertEqual(invoke("fmt", self.source).stdout, formatted.stdout)
        self.assert_engines(expected)
        inspected = invoke("inspect", self.source)
        self.assertEqual((inspected.returncode, inspected.stderr), (0, ""))
        self.assertIn("i32[ms]", inspected.stdout)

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

    def test_binary32_preserves_decimal_rounding_and_values_across_engines(self):
        self.modules({"math.sal": "module math; export fn inc(x: f32) -> f32 { x + 1 }"})
        source = """module proof;
import math;
const MID: f32[%] = 100.000003814697265625[%];
const ABOVE: f32[%] = 100.00000381469726562500000000000001[%];
const NEXT: f32[%] = 100.000011444091796875[%];
const SUM: f32 = 16777216 + 1;
constexpr fn round_once(x: f32) -> f32 { x + 1 }
const COMPUTED: f32 = round_once(16777216);
fn identity(x: f32[%]) -> f32[%] { x }
fn main() {
    io::println(MID as f64[%]);
    io::println(ABOVE as f64[%]);
    io::println(NEXT as f64[%]);
    io::println(identity(ABOVE));
    io::println(100[%] < ABOVE && MID == 100[%]);
    io::println(math::inc(16777216) == SUM && SUM == COMPUTED);
    let ratio: f32[1] = 99.0[1];
    io::println(ratio == 99[1]);
    let arr: [f32; 3] = [0x1000001, 1.401298464324817e-45, -0.0];
    io::println(f"{arr[0]} {arr[1]} {arr[2]}");
    let option: Option<f32[%]> = Some(ABOVE);
    io::println(option != Some(MID));
}
"""
        self.write(source)
        expected = (0, "100 %\n100.00000762939453 %\n100.00001525878906 %\n100.00001 %\n"
                       "true\ntrue\ntrue\n16777216 1e-45 0\ntrue\n", "")
        self.assert_engines(expected)
        formatted = self.fmt(source.encode())
        self.assertEqual((formatted.returncode, formatted.stderr), (0, b""))
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
        self.write(formatted.stdout.decode())
        self.assert_engines(expected)
        ir = invoke("emit-llvm", self.source)
        self.assertEqual((ir.returncode, ir.stderr), (0, ""))
        self.assertIn("fadd float", ir.stdout)
        self.assertIn("fpext float", ir.stdout)
        for bits in (0x42c80000, 0x42c80001, 0x42c80002, 0x00000001):
            self.assertIn(f"bitcast (i32 {bits} to float)", ir.stdout)

    def test_f32_ranges_check_rounded_values_and_keep_units_and_error_locations(self):
        self.modules({"measure.sal": """module measure;
export type Saturation = f32[%] in 0.0..=100.0;
export fn checked(raw: f32[%]) -> Result<Saturation> {
    Saturation::new(raw)
}
"""})
        source = """module proof;
import measure;
import measure.Saturation as Reading;
type Window = f32[%] in 100.0..100.00000381469726562500000000000001;
const UPPER: Reading = Reading::of(100.000003814697265625[%]);
const NAN: f32[%] = f32::NAN as f32[%];
constexpr fn upper() -> Reading { Reading::of(100.0[%]) }
fn fetched(input: f32[%]) -> Result<Reading> { measure::checked(input) }
fn main() {
    if let Ok(x) = fetched(100.0[%]) {
        let copy = x;
        let a: Option<Reading> = Some(x);
        let b: Option<measure::Saturation> = Some(copy);
        io::println(x == UPPER && copy == upper() && a == b);
        io::println(f"{copy}");
    }
    if let Ok(x) = Window::new(100.0[%]) { io::println(x); }
    if let Err(Error::OutOfRange(_, _, _)) = Window::new(100.00000381469726562500000000000001[%]) {
        io::println("outside");
    }
    if let Err(Error::OutOfRange(file, line, column)) = fetched(NAN) { io::println(f"{file} {line} {column}"); }
    const LOCAL: Reading = Reading::of(-0.0[%]);
    io::println(LOCAL == Reading::of(0.0[%]));
}
"""
        self.write(source)
        expected = (0, "true\n100 %\n100 %\noutside\n1 4 5\ntrue\n", "")
        self.assert_engines(expected)
        formatted = self.fmt(source.encode())
        self.assertEqual((formatted.returncode, formatted.stderr), (0, b""))
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
        self.write(formatted.stdout.decode())
        self.assert_engines(expected)
        ir = invoke("emit-llvm", self.source)
        self.assertEqual((ir.returncode, ir.stderr), (0, ""))
        for predicate in ("oge", "ole", "olt"):
            self.assertIn(f"fcmp {predicate} float", ir.stdout)
        self.assertNotRegex(ir.stdout, r"fcmp (?:fast|nnan|ninf)")

    def test_integer_range_types_keep_nominal_identity_and_checked_copy_values(self):
        root = self.modules({
            "limits.sal": """module limits;
export type Rate = u16 in 0..=350;
type Private = u16 in 0..=350;
export fn allowed(raw: u16) -> Result<Rate> {
    Rate::new(raw)
}
export fn hidden() -> Private { Private::of(1) }
""",
            "api.sal": "module api; export import limits.{Rate as Monitor};",
            "other.sal": "module other; export type Rate = u16 in 0..=350;",
        })
        self.write("""module proof;
import limits;
import api.Monitor as Chosen;
import api as public_types;
const FIXED: Chosen = public_types::Monitor::of(30);
type Wide = i64 in -9223372036854775808..9223372036854775807;
type MaxUnsigned = u32 in 4294967294..=4294967295;
constexpr fn allowed() -> Chosen { Chosen::of(30) }
fn check(v: limits::Rate) -> limits::Rate { v }
fn main() {
    let v = check(Chosen::of(30));
    let copy = check(v);
    io::println(v == copy && copy == FIXED && allowed() == v);
    let pair: [Chosen; 2] = [v, FIXED];
    let some: Option<limits::Rate> = Some(pair[0]);
    io::println(some == Some(v));
    if let Ok(n) = limits::allowed(350) { io::println(n); }
    if let Err(Error::OutOfRange(file, line, column)) = limits::allowed(351) {
        io::println(f"{file} {line} {column}");
    }
    if let Ok(max) = MaxUnsigned::new(4294967295) { io::println(max == MaxUnsigned::of(4294967295)); }
    if let Ok(minimum) = Wide::new(-9223372036854775808) {
        io::println(minimum == Wide::of(-9223372036854775808));
    }
    if let Err(Error::OutOfRange(_, _, _)) = Wide::new(9223372036854775807) { io::println(true); }
    type Local = u16 in 20..=30;
    const BASE: u16 = 25;
    const FIXED_LOCAL: Local = Local::of(BASE + 2);
    io::println(FIXED_LOCAL == Local::of(27));
}
""")
        self.assert_engines((0, "true\ntrue\n350\n1 5 5\ntrue\ntrue\ntrue\ntrue\n", ""))
        formatted = self.fmt(self.source.read_bytes())
        self.assertEqual((formatted.returncode, formatted.stderr), (0, b""))
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
        self.write(formatted.stdout.decode())
        self.assert_engines((0, "true\ntrue\n350\n1 5 5\ntrue\ntrue\ntrue\ntrue\n", ""))
        self.assertIn("type MaxUnsigned = u32", invoke("inspect", self.source).stdout)

        for imports, body, code, fragment in (
            ("import limits;\nimport other;", "let r: limits::Rate = other::Rate::of(7);", "E_TYPE", "distinct types"),
            ("import limits;\nimport other;", "let r = limits::Rate::of(7) as other::Rate;", "E_TYPE", "distinct types"),
            ("import limits;", "let r = limits::Private::of(7);", "E_MODULE_PRIVATE", "export type"),
            ("import limits;", "let r = limits::hidden();", "E_MODULE_PRIVATE", "private to its module"),
        ):
            with self.subTest(body=body):
                self.write(f"module proof;\n{imports}\nfn main() {{ {body} }}")
                rejected = invoke("check", self.source)
                self.assertEqual((rejected.returncode, rejected.stdout), (1, ""))
                self.assertIn(f"[{code}]", rejected.stderr)
                self.assertIn(fragment, rejected.stderr)
                self.assertTrue((root / "limits.sal").is_file())

    def test_loinc_literals_preserve_nominal_values_across_modules_and_engines(self):
        self.modules({
            "coding.sal": """module coding;
export constexpr fn keep(code: Code<Loinc>) -> Code<Loinc> { code }
export const GLUCOSE: Code<Loinc> = keep(loinc!("2345-7"));
""",
            "custom.sal": """module custom;
export struct Loinc;
export struct Code<T> { export value: T; }
""",
        })
        source = """module proof;
import coding;
import coding.{GLUCOSE as glucose};
import custom;
fn loinc() -> i32 { 7 }
fn main() {
    let second = loinc ! ( "12345-5", );
    let indexed: [Code<Loinc>; 2] = [glucose, second];
    let optional: Code<Loinc>? = Some(indexed[0]);
    let value: Code<Loinc> = coding::keep(glucose);
    io::println(f"{indexed[0]} {indexed[1]}");
    io::println(value == glucose && value != second && optional == Some(value));
    io::println(loinc!("02345-7"));
    io::println(loinc());
}
"""
        self.write(source)
        expected = (0, "2345-7 12345-5\ntrue\n02345-7\n7\n", "")
        self.assert_engines(expected)
        formatted = self.fmt(self.source.read_bytes())
        self.assertEqual((formatted.returncode, formatted.stderr), (0, b""))
        self.assertIn(b'loinc!("12345-5",)', formatted.stdout)
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
        self.write(formatted.stdout.decode())
        self.assert_engines(expected)
        inspected = invoke("inspect", self.source)
        self.assertEqual(inspected.returncode, 0, inspected.stderr)
        self.assertIn("Code<Loinc>", inspected.stdout)

    def test_loinc_literals_reject_bad_checks_and_non_ascii_shapes_at_the_literal(self):
        for spelling, message in (
            ("2345-6", "invalid Mod 10"),
            ("11491-6", "invalid Mod 10"),
            ("2345--7", "ASCII digits"),
            ("-7", "ASCII digits"),
            ("2345-70", "ASCII digits"),
            ("23457", "ASCII digits"),
            (" 2345-7", "ASCII digits"),
            ("2345-7 ", "ASCII digits"),
            ("۲۳۴۵-7", "ASCII digits"),
            ("2345-７", "ASCII digits"),
            ("LA1234-5", "ASCII digits"),
        ):
            with self.subTest(spelling=spelling):
                self.write(f'module proof;\nfn main() {{ let _ = loinc!("{spelling}"); }}')
                for command in (("check",), ("run", "--engine", "ast"), ("run", "--engine", "mir"),
                                ("build", "-o", self.source.parent / "native")):
                    rejected = invoke(*command, self.source)
                    self.assertEqual((rejected.returncode, rejected.stdout), (1, ""))
                    self.assertIn(f"{self.source}:2:28: [E_TYPE]", rejected.stderr)
                    self.assertIn(message, rejected.stderr)
                    self.assertNotIn(spelling, rejected.stderr)

    def test_snomed_literals_preserve_short_and_long_concept_sctids(self):
        self.modules({
            "coding.sal": """module coding;
export constexpr fn keep(code: Code<Snomed>) -> Code<Snomed> { code }
export const CONCEPT: Code<Snomed> = keep(snomed!("999999990989121104"));
""",
        })
        self.write("""module proof;
import coding.{keep, CONCEPT};
fn snomed() -> i32 { 7 }
fn main() {
    let short: Code<Snomed> = snomed!("100005");
    let long = snomed ! ("10989121108", );
    let held: Code<Snomed>? = Some(CONCEPT);
    io::println(f"{short} {long} {keep(CONCEPT)}");
    io::println(held == Some(CONCEPT) && short != long && snomed!("22298006") != short);
    io::println(snomed!("999999990989101003") != snomed!("999999990989101100"));
    io::println(snomed());
}
""")
        expected = (0, "100005 10989121108 999999990989121104\ntrue\ntrue\n7\n", "")
        self.assert_engines(expected)
        formatted = self.fmt(self.source.read_bytes())
        self.assertEqual((formatted.returncode, formatted.stderr), (0, b""))
        self.assertIn(b'snomed!("10989121108",)', formatted.stdout)
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
        self.write(formatted.stdout.decode())
        self.assert_engines(expected)
        self.assertIn("Code<Snomed>", invoke("inspect", self.source).stdout)

    def test_snomed_literals_reject_wrong_lengths_checksum_and_component_partitions(self):
        # Official non-concept examples, separately generated valid checksums
        # (including 105016 ending in 6 like the example concept), and bad spellings.
        for spelling, message in (
            ("10003", "6 to 18 ASCII digits"),
            ("2229800000000000007", "6 to 18 ASCII digits"),
            ("２2298006", "6 to 18 ASCII digits"),
            ("22298006 ", "6 to 18 ASCII digits"),
            ("+22298006", "6 to 18 ASCII digits"),
            ("0100008", "cannot start with zero"),
            ("100000", "invalid Verhoeff"),
            ("22298005", "invalid Verhoeff"),
            ("22289006", "invalid Verhoeff"),
            ("100014", "partition 00 or 10"),
            ("100022", "partition 00 or 10"),
            ("105016", "partition 00 or 10"),
            ("1290000001117", "partition 00 or 10"),
            ("9940000001126", "partition 00 or 10"),
            ("10000001167", "partition 00 or 10"),
            ("100000014996", "partition 00 or 10"),
            ("1000101", "item and a seven-digit namespace"),
            ("1234567107", "item and a seven-digit namespace"),
        ):
            with self.subTest(spelling=spelling):
                self.write(f'module proof;\nfn main() {{ let _ = snomed!("{spelling}"); }}')
                for command in (("check",), ("run", "--engine", "ast"), ("run", "--engine", "mir"),
                                ("build", "-o", self.source.parent / "native")):
                    rejected = invoke(*command, self.source)
                    self.assertEqual((rejected.returncode, rejected.stdout), (1, ""))
                    self.assertIn(f"{self.source}:2:29: [E_TYPE]", rejected.stderr)
                    self.assertIn(message, rejected.stderr)
                    self.assertNotIn(spelling, rejected.stderr)

    def test_kcd_literals_keep_edition_and_original_dotted_codes(self):
        self.modules({
            "coding.sal": """module coding;
export const PREVIOUS: Code<Kcd<8>>=kcd!("H26.00", edition: 8);
export constexpr fn retain(value: Code<Kcd<9>>) -> Code<Kcd<9>> { value }
export fn current() -> Result<Code<Kcd<9>>> { Ok(kcd!("H26.000", edition: 9)) }
""",
        })
        self.write("""module proof;
import coding.{PREVIOUS, retain, current};
struct Box<T> { value: T; }
fn kcd() -> i32 { 9 }
fn main() {
    let value: Option<Box<Code<Kcd<9>>>>=Some(Box::<Code<Kcd<9>>> { value: retain(kcd ! ("I21.9", edition : 9,)) });
    if let Some(box) = value {
        io::println(box.value as Code<Kcd<9>>);
    }
    if let Ok(code) = current() {
        io::println(f"{PREVIOUS} {code}");
        io::println(code != kcd!("H26.00", edition: 9));
    }
    let category = kcd!("H26", edition: 9);
    let subcategory = kcd!("H26.0", edition: 9);
    io::println(f"{category} {subcategory}");
    io::println(kcd());
}
""")
        expected = (0, "I21.9\nH26.00 H26.000\ntrue\nH26 H26.0\n9\n", "")
        self.assert_engines(expected)
        formatted = self.fmt(self.source.read_bytes())
        self.assertEqual((formatted.returncode, formatted.stderr), (0, b""))
        self.assertIn(b'kcd!("I21.9", edition: 9,)', formatted.stdout)
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
        self.write(formatted.stdout.decode())
        self.assert_engines(expected)
        inspected = invoke("inspect", self.source)
        self.assertEqual(inspected.returncode, 0, inspected.stderr)
        self.assertIn("Code<Kcd<9>>", inspected.stdout)

    def test_kcd_rejects_wrong_code_shapes_and_editions_in_all_entry_points(self):
        for expression, code, hint in (
            ('kcd!("H26", edition: 7)', "E_TYPE", "edition 8 or 9"),
            ('kcd!("H26", edition: 10)', "E_TYPE", "edition 8 or 9"),
            ('kcd!("H26", edition: 09)', "E_TYPE", "edition 8 or 9"),
            ('kcd!("H26", edition: 9.0)', "E_SYNTAX", "decimal KCD edition"),
            ('kcd!("H26", edition: 0x9)', "E_SYNTAX", "decimal KCD edition"),
            ('kcd!("H26", edition: n)', "E_SYNTAX", "decimal KCD edition"),
            ('kcd!("H26", edition: 8 + 1)', "E_SYNTAX", "kcd! literal"),
            ('kcd!("H26")', "E_SYNTAX", "before the KCD edition"),
            ('kcd!("H26", 9)', "E_SYNTAX", "named argument"),
            ('kcd!(body, edition: 9)', "E_SYNTAX", "one string literal"),
            *((f'kcd!("{spelling}", edition: 9)', "E_TYPE", "an ASCII capital letter")
              for spelling in ("h26", "H2", "H260", "H26.", "H26.0000", "H26.00A",
                               "H26-27", "H26.1*", "H26.000 ", " H26", "Ｈ26", "H２6", "H26.０")),
        ):
            with self.subTest(expression=expression):
                self.write(f'module proof;\nfn main() {{ let n: i32 = 9; let body = "H26"; let _ = {expression}; }}')
                for command in (("check",), ("run", "--engine", "ast"), ("run", "--engine", "mir"),
                                ("build", "-o", self.source.parent / "native")):
                    rejected = invoke(*command, self.source)
                    self.assertEqual((rejected.returncode, rejected.stdout), (1, ""))
                    self.assertIn(f"[{code}]", rejected.stderr)
                    self.assertIn(hint, rejected.stderr)

    def test_i64_quantity_uses_full_width_at_compile_time_and_runtime(self):
        source = """module proof;
const EXACT: i64[ns] = 9007199254740993[ns];
const SECONDS: i64[s] = -9223372036[s];
const NANOS: i64[ns] = SECONDS as i64[ns];
const MILLIS: i64[ns] = convert(500[ms]);
constexpr fn convert(x: i64[ms]) -> i64[ns] { x as i64[ns] }
fn seconds(x: i64[s]) -> i64[ns] { x as i64[ns] }
fn edge(x: i64[ug31.mg.[degR]63.h63]) -> i64[g32.K63.s63] { x as i64[g32.K63.s63] }
fn huge(x: i64[kg64]) -> i64[mg64] { x as i64[mg64] }
fn main() {
    let a: [i64[ns]; 2] = [EXACT, 9223372036854775807[ns]];
    let wrapped: Option<i64[ns]> = Some(-9223372036854775808[ns]);
    let extra = 9007199254740993 as i64[ns];
    io::println(extra == a[0]);
    io::println(extra > 9007199254740992[ns]);
    io::println(f"{extra} {a[1]}");
    io::println(NANOS);
    io::println(MILLIS);
    io::println(seconds(9223372036[s]));
    io::println(edge(-1[ug31.mg.[degR]63.h63]));
    io::println(huge(0[kg64]) == 0[mg64]);
    if let Some(low) = wrapped { io::println(low); }
}
"""
        expected = (0, "true\ntrue\n9007199254740993 ns 9223372036854775807 ns\n"
                    "-9223372036000000000 ns\n500000000 ns\n9223372036000000000 ns\n"
                    "-9223372036854775808 g32.K63.s63\ntrue\n-9223372036854775808 ns\n", "")
        self.write(source)
        self.assert_engines(expected)
        formatted = self.fmt(source.encode())
        self.assertEqual((formatted.returncode, formatted.stderr), (0, b""))
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
        self.write(formatted.stdout.decode())
        self.assert_engines(expected)
        ir = invoke("emit-llvm", self.source)
        self.assertEqual((ir.returncode, ir.stderr), (0, ""))
        self.assertRegex(ir.stdout, r"mul nsw i128 .*?, 9223372036854775808")
        self.assertIn("trunc i128", ir.stdout)

    def test_unit_exponents_keep_canonical_output_and_exact_integer_area_conversion(self):
        self.write('''module powers;
fn in_square_mm(value: i32[cm2]) -> i32[mm2] { value as i32[mm2] }
fn main() {
    let density: f64[kg/m2] = 2[kg/m/m];
    let elapsed: f64[s.s] = 3[/s-2];
    let square: f64[m2] = 4[m +2];
    let also_square: f64[m2] = 4[m 2];
    assert(square == also_square);
    io::println(f"{density} {elapsed} {square}");
    io::println(5[mcg2]);
    io::println(6[mm[Hg]-2]);
    io::println(7[[degR]2]);
    io::println(8[m+0]);
    io::println(9[Cel+1] as f64[K]);
    io::println(10[1/m64]);
    io::println(11[m64.s64]);
    io::println(12[mm[Hg]64]);
    io::println(13[s-2.1.1]);
    io::println(in_square_mm(3[cm2]));
    io::println(in_square_mm(-3[cm2]));
}
''')
        expected = (0, "2 kg/m/m 3 s.s 4 m.m\n5 ug.ug\n6 1/mm[Hg]/mm[Hg]\n7 [degR].[degR]\n8\n"
                    "282.15 K\n10 1/m64\n11 m64.s64\n12 mm[Hg]64\n13 1/s/s\n300 mm.mm\n-300 mm.mm\n", "")
        self.assert_engines(expected)
        rendered = invoke("fmt", self.source)
        self.assertEqual((rendered.returncode, rendered.stderr), (0, ""))
        self.assertIn("4[m +2]", rendered.stdout)
        self.assertIn("6[mm[Hg]-2]", rendered.stdout)
        self.write(rendered.stdout)
        self.assertEqual(invoke("fmt", self.source).stdout, rendered.stdout)
        self.assert_engines(expected)

    def test_standard_coordinate_imports_preserve_known_names_in_partial_module_conflicts(self):
        self.modules({"tools/helper.sal": "module tools.helper; export struct Raw;\n"})
        cases = (
            ("import tools.helper as g;", "import med.geometry as g;", ("E_MODULE_QUALIFIER", "E_MODULE_QUALIFIER")),
            ("import tools.helper as Ras;", "import med.geometry.{Ras};", ("E_NAME", "E_MODULE_QUALIFIER")),
            ("import tools.helper.{Raw as Ras};", "import med.geometry.*;", ("E_NAME", "E_NAME")),
            ("export import tools.helper.{Raw as Lps};", "import med.geometry.{Lps};", ("E_NAME", "E_NAME")),
            ("import tools.helper.{Raw as Shared};", "export import med.geometry.{Ras as Shared};", ("E_NAME", "E_NAME")),
        )
        for left, right, codes in cases:
            for imports, code in zip(((left, right), (right, left)), codes):
                with self.subTest(imports=imports):
                    self.write("module geometry_example;\n" + "\n".join(imports) + "\nfn work() -> i32 { 7 }\n")
                    checked = invoke("check", "--library", self.source)
                    repl = self.repl("work()\n", self.source)
                    for result in (checked, repl):
                        self.assertEqual((result.returncode, result.stdout), (1, ""), result)
                        self.assertIn(f"[{code}]", result.stderr)

        self.write("module geometry_example; import tools.first as g; import tools.second as g; "
                   "import med.geometry.{Ras}; fn work() -> i32 { 7 }")
        repl = self.repl("work()\n", self.source)
        self.assertEqual((repl.returncode, repl.stdout, repl.stderr), (0, "7\n", ""), repl)

    def test_inspect_block_coordinate_markers_hide_enum_variant_definitions(self):
        def occurrences_on(source, row, path):
            self.write(source)
            result = invoke("inspect", self.source)
            self.assertEqual((result.returncode, result.stderr), (0, ""), result)
            start = source.splitlines()[row].index(path)
            return [item for item in json.loads(result.stdout)["occurrences"]
                    if item["range"]["start"]["line"] == row and
                    start <= item["range"]["start"]["character"] < start + len(path)]

        result = """module geometry;
enum Result { Ok(i32) }
fn own() -> Result { Result::Ok(1) }
fn inferred() -> Result<u8> { struct Result; Result::Ok(1) }
fn main() { let _ = inferred(); }
"""
        self.write(result)
        self.assertEqual(invoke("check", self.source).returncode, 0)
        self.assertEqual(sum("symbol" in item for item in occurrences_on(result, 2, "Result::Ok")), 2)
        self.assertFalse(any("symbol" in item or "definition" in item
                             for item in occurrences_on(result, 3, "Result::Ok")))

        pattern = """module geometry;
enum En { Ok }
fn choose(e: En) -> i32 { struct En; match e { En::Ok => 1 } }
fn main() {}
"""
        self.reject(pattern, "E_TYPE", 3)
        self.assertFalse(any("symbol" in item or "definition" in item
                             for item in occurrences_on(pattern, 2, "En::Ok")))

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


if __name__ == "__main__":
    run_cli_unittest(globals())
