"""Salus prototype CLI regression suite (test_cli_debug_reload)."""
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


class PrototypeCLIDebugReload(PrototypeCLIBase):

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
        self.assertEqual(self.recorded("run", "--engine", "ast", "--record", ast_record, "--input", fixture, app).returncode, 0)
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
        self.assertEqual(json.loads(info.stdout), {"version": 2, "engine": "mir", "input": "embedded", "events": 1,
                                                   "sources": 4, "debugger": False})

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

    def test_cl46_show_strings_audit_and_cl65_dap_loopback_gate(self):
        self.write('module dbg_audit;\nfn main() {\n    let s: str = "PLAIN46";\n    let p: Phi<str> = Phi::new("PHI46");\n    io::println(s);\n    let _ = &p;\n}\n')
        res = invoke("debug", "--show-strings", "--show-strings-reason", "TICKET-46", self.source, stdin="c\n")
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("audit:debug.show_strings reason=TICKET-46\n", res.stderr)
        self.assertNotIn("PHI46", res.stderr)
        self.assertEqual(invoke("debug", "--show-strings", "--show-strings-reason", "   ", self.source).returncode, 2)
        self.assertEqual(invoke("dap", "--listen", "0.0.0.0:0", "--session-token", "12345678").returncode, 2)
        self.assertEqual(invoke("dap", "--stdio", "--production-endpoints", "https://prod.pacs").returncode, 2)


if __name__ == "__main__":
    run_cli_unittest(globals())
