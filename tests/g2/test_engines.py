"""생성된 호스트 기계어와 MIR VM을 독립적인 기댓값에 대해 실행한다."""
from fractions import Fraction
import hashlib
from itertools import product
import json
import math
import os
from pathlib import Path
import re
import selectors
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "review/g2-coverage"))
import measure
import linked

SALUS = ROOT / "compiler/prototype/build/salus"
TRACE = ["--trace-mir", "--trace-result"]
SANITIZE_NATIVE = False
GUARDS = '''module ownership;
struct Guard { label: str; ~Guard() { trace::audit(self.label); } }
fn make(label: str) -> Guard { Guard { label: label } }
'''

# 극소 수와 최대 유한값 근처의 좌표로 거리의 반올림을 검사한다. 중간 제곱에서만 오버플로·언더플로가 일어나는 구현도 잡아낸다.
def distance_corpus():
    """Salus 프로그램과 그 입력 벡터를 출력 순서대로 반환한다."""
    tiny = math.ulp(0.0)
    edges = [(0.0, -0.0, 0.0), (tiny, tiny, 0.0), (-tiny, tiny, tiny),
             (sys.float_info.min, tiny, -tiny), (sys.float_info.max, 1.0, -tiny),
             (sys.float_info.max, math.ldexp(1.0, 997), 0.0)]
    for exponent in (-1074, -1022, -500, -1, 0, 500, 1018):
        edges.append(tuple(math.ldexp(v, exponent) for v in (-1, 1, 3)))
    # 두 성분은 정확히 표현 가능하다. 홀수 빗변 5*k는 두 double 사이의 정중앙에 놓이며,
    # 한 번은 아래 이웃이 짝수이고 한 번은 위 이웃이 짝수이다.
    for k in (2**51 - 3, 2**51 - 1):
        edges.append((3 * k, 4 * k, 0))
    source = '''module distances;
fn show(x: f64[mm], y: f64[mm], z: f64[mm]) {
    let origin = Point3::<Lps>::new(0[mm], 0[mm], 0[mm]);
    io::println(origin.distance(Point3::<Lps>::new(x, y, z)));
}
fn zs(x: i32, y: i32, z: i32) {
    show(x as f64[mm], y as f64[mm], z as f64[mm]);
    if z < 9 { zs(x, y, z + 1); }
}
fn ys(x: i32, y: i32) { zs(x, y, 1); if y < 9 { ys(x, y + 1); } }
fn xs(x: i32) { ys(x, 1); if x < 9 { xs(x + 1); } }
fn main() {
    xs(1);
'''
    for x, y, z in edges:
        source += f"    show({x!r}[mm], {y!r}[mm], {z!r}[mm]);\n"
    return source + "}\n", list(product(range(1, 10), repeat=3)) + edges


class DualEngines(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="salus engines ")
        self.addCleanup(tmp.cleanup)
        self.dir = Path(tmp.name)
        self.src = self.dir / 'source "검증".sal'
        self.bin = self.dir / "native executable"

    def run_command(self, *args, **kwargs):
        kwargs.setdefault("timeout", 60)
        return subprocess.run(args, cwd=self.dir, capture_output=True, text=True, **kwargs)

    def build(self, *flags):
        sanitize = ["--sanitize-native"] if SANITIZE_NATIVE else []
        built = self.run_command(SALUS, "build", *sanitize, *flags, "-o", self.bin, self.src)
        self.assertEqual((built.returncode, built.stdout, built.stderr), (0, "", ""))

    def compare(self, source, stdout, result, panic=None, native_env=None):
        self.src.write_text(source, encoding="utf-8")
        ast = self.run_command(SALUS, "run", "--trace-result", self.src)
        expected = (0, stdout, "result " + result + "\n") if panic is None else (1, stdout, panic + "\n")
        self.assertEqual((ast.returncode, ast.stdout, ast.stderr), expected)
        self.build(*TRACE)
        vm = self.run_command(SALUS, "run", "--engine", "mir", *TRACE, self.src)
        env = {**os.environ, **native_env} if native_env else None
        native = self.run_command(self.bin, env=env)
        self.assertEqual((vm.returncode, vm.stdout, vm.stderr), (native.returncode, native.stdout, native.stderr))
        other = "".join(s for s in vm.stderr.splitlines(keepends=True) if not s.startswith("hit "))
        self.assertEqual((vm.returncode, vm.stdout, other), expected)
        return vm.stderr

    def check_effects(self, source, effects, panic=None, schedule=None, native_env=None):
        self.src.write_text(source, encoding="utf-8")
        self.build(*TRACE)
        if panic:
            token, message = panic
            prefix = source[:source.index(token)]
            row = prefix.count("\n") + 1
            col = len(prefix.rsplit("\n", 1)[-1]) + 1
            terminal = f"{self.src}:{row}:{col}: [E_RUNTIME] {message}"
        else:
            terminal = "result unit"
        traces = []
        order = ["--schedule", schedule] if schedule else []
        env = {**os.environ, **native_env} if native_env else None
        for idx, command in enumerate(([SALUS, "run", "--trace-result", *order, self.src],
                                       [SALUS, "run", "--engine", "mir", *TRACE, *order, self.src], [self.bin, *order])):
            run = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                 text=True, cwd=self.dir, env=(env if idx == 2 else None), timeout=60)
            lines = run.stdout.splitlines()
            observed = [line for line in lines if not line.startswith("hit ")]
            self.assertEqual((run.returncode, observed), (int(bool(panic)), [*effects, terminal]))
            traces.append(lines)
        self.assertEqual(traces[1], traces[2])
        return traces[1]

    def test_match_order_subject_guards_ranges_and_early_return(self):
        source = '''module patterns;
fn subject(n: i32) -> i32 { io::println("subject"); n }
fn check(v: bool) -> bool { io::println("guard"); v }
fn pick(n: i32, allowed: bool) -> i32 {
    match subject(n) {
        -2147483648..0 | 7..=8 if check(allowed) => 11,
        -2147483648..0 => { return 12; }
        0..=6 => match allowed { false => 13, true => 14 },
        7..=2147483647 => 15,
    }
}
fn main() {
    io::println(pick(-2147483648, false)); io::println(pick(-1, true));
    io::println(pick(0, false)); io::println(pick(6, true));
    io::println(pick(7, false)); io::println(pick(8, true));
    io::println(pick(2147483647, true));
}'''
        self.compare(source, "subject\nguard\n12\nsubject\nguard\n11\nsubject\n13\nsubject\n14\n"
                     "subject\nguard\n15\nsubject\nguard\n11\nsubject\n15\n", "unit")

    def test_string_patterns_exact_bytes_guards_and_subject_evaluation(self):
        source = r'''module strings;
fn read_code(s: str) -> str { io::println("read"); s }
fn guard(flag: bool) -> bool { io::println("guard"); flag }
fn route(s: str, flag: bool) -> i32 {
    match read_code(s) {
        "" | "A\0B" if guard(flag) => 1,
        "A\u{0}B" => 2,
        "é" | "한😀" => 3,
        "e\u{301}" => 4,
        "a\"b\\c\n" => 5,
        _ => 6,
    }
}
fn conditional(s: str) -> i32 {
    let "" | "A\0B" = read_code(s) else { return 7; };
    if let "A\u{0}B" = read_code(s) { 8 } else { 9 }
}
fn main() {
    io::println(route("", true)); io::println(route("A\0B", false));
    io::println(route("A\0C", true)); io::println(route("A", true));
    io::println(route("\u{e9}", false)); io::println(route("e\u{301}", false));
    io::println(route("한\u{1f600}", false)); io::println(route("a\"b\\c\n", true));
    io::println(conditional("A\0B")); io::println(conditional("a\0b")); io::println(conditional(""));
}'''
        self.compare(source, "read\nguard\n1\nread\nguard\n2\nread\n6\nread\n6\n"
                     "read\n3\nread\n4\nread\n3\nread\n5\nread\nread\n8\nread\n7\nread\nread\n9\n", "unit")

    def test_match_moves_and_only_selected_effects_survive(self):
        source = GUARDS + '''fn choose(flag: bool, g: Guard) -> Guard {
    match flag { true => { return g; }, false => make("fallback") }
}
fn main() {
    let x = choose(true, make("first"));
    let y = choose(false, make("second"));
    io::println(x.label); io::println(y.label);
    match false { true if { io::println("skipped"); true } => { assert(false); }, _ => {} }
}'''
        self.check_effects(source, ["audit:second", "first", "fallback", "audit:fallback", "audit:first"])

    def test_mutable_values_are_captured_before_later_operands(self):
        src = '''module snapshots;
fn pair(x: i32, y: i32) -> i32 { x * 10 + y }
fn main() -> i32 {
    var n: i32 = 1;
    io::println(pair(n, { n = 7; n }));
    n += { n = 100; 2 };
    io::println(n);
    n -= 2; n *= 3; n /= 7;
    var names = ["a", "b"];
    io::println(names[{ names = ["c", "d"]; 0 }]);
    io::println(names[0]);
    var a = AtomicI32::new(4); let old = a;
    a.store({ a = AtomicI32::new(9); 6 });
    io::println(old.load()); io::println(a.load());
    { var n: i32 = 50; n += 1; io::println(n); }
    n
}'''
        self.compare(src, "17\n9\na\nc\n6\n9\n51\n", "i32:3")
        self.check_effects('module arithmetic; fn main(){ var x:i32=2147483647; x += 1; }',
                           [], panic=("+=", "i32 overflow in `+`"))
        self.check_effects('module arithmetic; fn main(){ var x=5.0; x /= 0.0; }',
                           [], panic=("/=", "division by zero"))

    def test_p0_panic_unwinds_the_worker_before_the_caller(self):
        source = (ROOT / "tests/run/p0-panic-cleanup.sal").read_text(encoding="utf-8")
        self.check_effects(source, ["begin", "audit:worker", "audit:caller"],
                           panic=("assert(false)", "assertion failed"))

    def test_mutable_owners_keep_lexical_drop_order_and_restore_partial_values(self):
        src = GUARDS + '''struct Pair { a:Guard; b:Guard; }
enum Entry { Row(Guard), End }
fn consume(g:Guard) {}
fn main() {
    var g = make("old");
    let middle = make("middle");
    g = g;
    g = { let temp = make("rhs"); make("new") };
    var p = Pair { a:make("a"), b:make("b") };
    consume(p.a);
    p = Pair { a:make("c"), b:make("d") };
    var Entry::Row(item) = Entry::Row(make("bound")) else { return; };
    item = make("rebound");
    consume(g);
    g = make("restored");
}'''
        self.check_effects(src, ["audit:rhs", "audit:old", "audit:a", "audit:b", "audit:bound",
                                 "audit:new", "audit:rebound", "audit:d", "audit:c", "audit:middle",
                                 "audit:restored"])

    def test_mutable_replacement_panics_leave_both_owners_accounted_for(self):
        src = GUARDS + '''struct Bomb { label:str; bad:bool;
    ~Bomb() { trace::audit(self.label); if self.bad { assert(false); } }
}
fn main() {
    let outer = make("outer");
    var b = Bomb { label:"old", bad:true };
    b = Bomb { label:"pending", bad:false };
    io::println("late");
}'''
        self.check_effects(src, ["audit:old", "audit:pending", "audit:outer"],
                           panic=("assert(false)", "assertion failed"))
        self.check_effects(GUARDS + '''fn main() {
    var g = make("original");
    g = { let nested = make("temp"); assert(false); make("unreached") };
}''', ["audit:temp", "audit:original"], panic=("assert(false)", "assertion failed"))

    def test_mutable_owners_in_loops_and_across_suspension(self):
        src = GUARDS + '''fn consume(g: Guard) {}
async fn main() {
    var n: i32 = 0;
    var g = make("entry");
    while n < 3 {
        n += 1;
        g = make(f"round{n}");
        consume(g);
        if n == 2 { continue; }
    }
    g = make("ready");
    let first = task::timeout_at(4, async |s| {
        g = { time::sleep_until(8).await; make("unreached") };
    }).await;
    io::println(first); io::println(g.label);
    let second = task::timeout_at(10, async |s| {
        consume(g); g = make("refilled");
        time::sleep_until(15).await;
    }).await;
    io::println(second); io::println(g.label);
}'''
        self.check_effects(src, ["audit:entry", "audit:round1", "audit:round2", "audit:round3",
                                 "false", "ready", "audit:ready", "false", "refilled", "audit:refilled"])

    # for는 시작 시 배열을 고정해 xs 재대입에 영향받지 않는다. 길이 0 반복식도 한 번 평가한다.
    def test_array_for_snapshot_order_nested_jumps_and_compact_repeats(self):
        source = '''module iteration;
fn mark(n: i32) -> i32 { io::println(n); n }
fn main() {
    var xs: [i32; 3] = [1, 2, 3];
    for n in xs {
        xs = [9; 3];
        if n == 2 { continue; }
        io::println(n);
    }
    io::println(xs[0]);
    for _ in [mark(77); 0] { assert(false); }
    for n in [mark(11); 2147483647] { io::println(n); break; }
    for row in [[4, 5], [6, 7]] {
        for n in row { if n == 5 { break; } io::println(n); }
    }
    for n in [8, 9] {
        for _ in { if n == 8 { continue; }; [true] } { io::println(n); }
    }
}'''
        self.compare(source, "1\n3\n9\n77\n11\n11\n4\n6\n7\n9\n", "unit")

    def test_i32_ranges_keep_their_bounds_and_stop_at_integer_extremes(self):
        source = '''module ranges;
struct Row { span: Range<i32>; }
fn interval(a: i32, b: i32) -> Range<i32> { a..=b }
fn main() {
    var end: i32 = 2;
    var r = end..={ end = 4; end };
    let original = r;
    for n in r {
        r = 7..3;
        if n == 3 { continue; }
        io::println(n);
    }
    io::println(f"{original} / {r}");
    let row = Row { span: interval(-2, 0) };
    for span in [row.span, 0..0, 0..=0, 1..=-1, 2147483646..=2147483647] {
        for n in span { io::println(n); continue; }
    }
    for n in -2147483648..=2147483647 { io::println(n); break; }
    for _ in -2147483648..-2147483648 { assert(false); }
    for n in 2147483646..2147483647 { io::println(n); }
    io::println(original as Range<i32>);
}'''
        self.compare(source, "2\n4\n2..=4 / 7..3\n-2\n-1\n0\n0\n2147483646\n2147483647\n"
                             "-2147483648\n2147483646\n2..=4\n", "unit")

    def test_range_bounds_evaluate_once_across_early_exits_and_suspension(self):
        source = GUARDS + '''
fn mark(n: i32) -> i32 { io::println(n); n }
fn early() -> i32 {
    let g = make("return");
    for _ in { return 7; }..mark(99) {}
    0
}
async fn limit() -> i32 { time::sleep_until(1).await; mark(3) }
async fn main() {
    io::println(early());
    for n in mark(1)..limit().await { io::println(n); }
    for outer in 0..3 {
        for _ in mark(outer)..{ if outer == 0 { continue; } if outer == 2 { break; } 2 } {
            let local = make("body");
        }
    }
}'''
        self.check_effects(source, ["audit:return", "7", "1", "3", "1", "2", "0", "1", "audit:body", "2"])

    def test_range_cpu_job_captures_and_join_order(self):
        source = '''module jobs;
fn total(span: Range<i32>) -> i32 { var n: i32 = 0; for i in span { n += i; } n }
async fn main() {
    let jobs = 0..3;
    task::scope(async |s| {
        var span = 6..4;
        for i in jobs {
            s.spawn_parallel(total(span), if i == 1 { task::Priority::High } else { task::Priority::Low });
            span = i..=i + 2;
        }
        for _ in jobs { io::println(s.join_next().await); }
    }).await;
}'''
        self.compare(source, "0\n3\n6\n", "unit")
        self.build()
        run = self.run_command(self.bin, "--job-workers", "2", "--job-worker-order", "High,Low",
                               "--job-worker-order", "Normal,Low")
        self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "0\n3\n6\n", ""))

    def test_array_for_moves_each_pattern_and_drops_unvisited_suffix(self):
        source = GUARDS + '''
enum Row { A(Guard, Guard), B { extra: Guard, value: Guard } }
fn items() -> [Row; 3] {
    trace::audit("source");
    [Row::A(make("a"), make("discard-a")),
     Row::B { extra: make("discard-b"), value: make("b") },
     Row::A(make("c"), make("discard-c"))]
}
fn pick() -> Guard {
    for item in [make("keep"), make("suffix")] { return item; }
    make("fallback")
}
fn main() {
    for Row::A(item, _) | Row::B { value: item, .. } in items() {
        io::println(item.label);
        if item.label == "a" { continue; }
        break;
    }
    for _ in [make("empty"); 0] { assert(false); }
    let chosen = pick();
    io::println(chosen.label);
}'''
        self.check_effects(source, ["audit:source", "audit:discard-a", "a", "audit:a",
                                    "audit:discard-b", "b", "audit:b", "audit:discard-c", "audit:c",
                                    "audit:empty", "audit:suffix", "keep", "audit:keep"])

    # 패닉 시 본문 로컬, 현재 item, 남은 원소 순으로 해제한다. 시간 초과 취소도 소유 원소를 해제한다.
    def test_array_for_panic_and_timed_cancellation_release_owners(self):
        source = GUARDS + '''
fn main() {
    for item in [make("first"), make("second"), make("third")] {
        let local = make("body");
        io::println(item.label);
        assert(false);
    }
}'''
        self.check_effects(source, ["first", "audit:body", "audit:first", "audit:third", "audit:second"],
                           ("assert(false)", "assertion failed"))
        timed = GUARDS + '''
async fn main() {
    let done = task::timeout_at(2, async |s| {
        for item in [make("first"), make("second")] {
            io::println(item.label);
            time::sleep_until(3).await;
            io::println("late");
        }
    }).await;
    io::println(done);
}'''
        self.check_effects(timed, ["first", "audit:first", "audit:second", "false"])

    def test_while_loops_release_subjects_and_locals_on_every_edge(self):
        source = GUARDS + '''enum Row { End(Guard), Data(Guard, Guard) }
fn next(c: AtomicI32, limit: i32) -> Row {
    let i = c.load(); c.store(i + 1);
    if i == limit { return Row::End(make("end")); }
    Row::Data(make(f"k{i}"), make(f"t{i}"))
}
fn visit(stop: bool) {
    let c = AtomicI32::new(0);
    while let Row::Data(kept, _) = next(c, 2) {
        let n = c.load(); let local = make(f"b{n}");
        if n == 1 { continue; }
        io::println(kept.label);
        if stop { break; }
    }
    io::println("out");
}
fn main() { visit(false); visit(true); }'''
        processed = ["audit:t0", "audit:b1", "audit:k0", "audit:t1", "k1", "audit:b2", "audit:k1"]
        self.check_effects(source, [*processed, "audit:end", "out", *processed, "out"])

    def test_while_loops_target_innermost_loop_and_clean_interrupted_arguments(self):
        source = GUARDS + '''fn use_args(a: Guard, n: i32, b: Guard) {}
fn next(c: AtomicI32) -> i32 { let n = c.load() + 1; c.store(n); n }
fn main() {
    let outer = AtomicI32::new(0);
    while { let n = next(outer); if n == 2 { continue; } if n == 4 { break; } true } {
        let inner = AtomicI32::new(0);
        while true {
            let n = next(inner); if n == 1 { continue; }
            use_args(make("arg"), { break; }, make("unreached"));
        }
        io::println(outer.load());
    }
    while false { io::println("unreached"); }
    while break { io::println("unreached"); }
    io::println("done");
}'''
        self.check_effects(source, ["audit:arg", "1", "audit:arg", "3", "done"])

    def test_while_loops_return_and_panic_cleanup(self):
        source = GUARDS + '''enum Item { Row(Guard), End }
fn take(g: Guard) -> Guard {
    while true {
        let local = make("return-local");
        while let Item::Row(found) = Item::Row(g) { return found; }
        return make("unreached");
    }
}
fn main() {
    let kept = take(make("returned"));
    while let Item::Row(owned) = Item::Row(make("bound")) {
        let inner = make("panic-local"); assert(false);
    }
}'''
        self.check_effects(source, ["audit:return-local", "audit:panic-local", "audit:bound", "audit:returned"],
                           panic=("assert(false)", "assertion failed"))

    def test_while_loops_can_suspend_in_the_head_and_run_beyond_call_depth(self):
        source = '''module loop_tasks;
async fn send(ch: Channel<i32>) {
    ch.send(2).await; ch.send(0).await; ch.send(-1).await;
}
async fn main() -> i32 {
    let ch = channel::bounded(1); let count = AtomicI32::new(0);
    task::scope(async |scope| {
        scope.spawn(send(ch));
        while let 0..=9 = ch.recv().await { count.store(count.load() + 1); }
    }).await;
    io::println(count.load());
    while count.load() < 800 { count.store(count.load() + 1); }
    count.load()
}'''
        self.compare(source, "2\n", "i32:800")
        cancelled = GUARDS + '''enum Event { Item(Guard) }
async fn main() {
    let finished = task::timeout_at(5, async |scope| {
        let parent = make("parent");
        while let Event::Item(row) = Event::Item(make("row")) {
            let inner = make("inner");
            time::sleep_until(10).await;
            io::println("late");
            break;
        }
    }).await;
    io::println(finished);
}'''
        self.check_effects(cancelled, ["audit:inner", "audit:row", "audit:parent", "false"])

    def test_while_loops_let_else_control_and_panicking_cleanup(self):
        source = GUARDS + '''enum Event { Empty(Guard), Data(i32) }
fn event(i: i32) -> Event { if i == 1 { Event::Empty(make("empty")) } else { Event::Data(i) } }
fn main() {
    let c = AtomicI32::new(0);
    while true {
        let n = c.load() + 1; c.store(n);
        let Event::Data(v) = event(n) else { continue; };
        let 2 = v else { break; };
        io::println(v);
    }
    io::println("done");
}'''
        self.check_effects(source, ["audit:empty", "2", "done"])
        self.check_effects(GUARDS + '''struct Bomb { ~Bomb() { trace::audit("boom"); assert(false); } }
fn main() { let outer = make("outer"); while true { let b = Bomb {}; continue; } }''',
                           ["audit:boom", "audit:outer"], panic=("assert(false)", "assertion failed"))

    def test_pattern_bindings_select_once_and_drop_before_else(self):
        src = GUARDS + '''enum Row { Missing(Guard), Pair { left:Guard, right:Guard }, Reverse { right:Guard, left:Guard } }
fn source(r:Row) -> Row { io::println("source"); r }
fn pick(r:Row) -> Guard {
    let Row::Pair { left:x, .. } | Row::Reverse { left:x, .. } = source(r) else {
        io::println("miss"); return make("fallback");
    };
    io::println(x.label); x
}
fn show(r:Row) {
    if let Row::Reverse { left:x, .. } = source(r) { io::println(x.label); }
    else { io::println("else"); }
    io::println("end");
}
fn main() {
    let a = pick(Row::Missing(make("unused")));
    let b = pick(Row::Reverse { right:make("unused-right"), left:make("kept") });
    show(Row::Pair { left:make("L"), right:make("R") });
    show(Row::Reverse { left:make("chosen"), right:make("rest") });
}'''
        self.check_effects(src, ["source", "audit:unused", "miss", "source", "audit:unused-right", "kept",
                                 "source", "audit:R", "audit:L", "else", "end",
                                 "source", "chosen", "audit:chosen", "audit:rest", "end",
                                 "audit:kept", "audit:fallback"])

    def test_pattern_bindings_keep_owners_on_return_and_unwind(self):
        decl = GUARDS + '''enum Boxed { Two(Guard, Guard), Empty }
fn take(b:Boxed) -> Guard {
    if let Boxed::Two(a, _) = b { return a; } else { return make("empty"); }
}
'''
        self.check_effects(decl + '''fn main() {
    let Boxed::Two(a,b) = Boxed::Two(make("a"),make("b")) else { assert(false); };
    let keep = take(Boxed::Two(make("K"),make("U")));
    io::println(keep.label); assert(false);
}''', ["audit:U", "K", "audit:K", "audit:b", "audit:a"], panic=('assert(false);\n}', "assertion failed"))
        self.check_effects(decl + '''fn main() {
    let early = make("early");
    let Boxed::Empty = Boxed::Two(make("L"),make("R")) else {
        io::println("failed"); assert(false);
    };
}''', ["audit:R", "audit:L", "failed", "audit:early"], panic=("assert(false)", "assertion failed"))

    def test_pattern_bindings_unwind_when_discarded_field_panics(self):
        decl = '''module cleanup;
struct Guard { name:str; fail:bool;
    ~Guard() { trace::audit(self.name); if self.fail { assert(false); } }
}
fn g(name:str, fail:bool) -> Guard { Guard { name, fail } }
enum Boxed { Pair(Guard,Guard), Empty }
fn main() {
    let outer=g("outer",false);
    let packet=Boxed::Pair(g("kept",false),g("bad",true));
'''
        for pattern in ('Boxed::Pair(kept,_)', 'Boxed::Empty'):
            with self.subTest(pattern=pattern):
                source = decl + 'let ' + pattern + ' = packet else { io::println("miss"); return; }; io::println("after"); }'
                self.check_effects(source, ['audit:bad', 'audit:kept', 'audit:outer'], panic=('assert(false)', 'assertion failed'))

    def test_pattern_bindings_ranges_root_and_nested_else(self):
        src = '''module conditional;
enum E { Some(i32), Other }
fn result(e:E,n:i32) -> i32 {
    let -2147483648..0 | 0..=2147483647 = n;
    if let E::Some(x) = e {
        if let -2..=1 | 7 = x { x } else { n }
    } else if let true = n < 0 { -9 } else { 9 }
}
fn main() {
    io::println(result(E::Some(7),1)); io::println(result(E::Some(8),3));
    io::println(result(E::Other,-1)); io::println(result(E::Other,0));
    let copy : [i32;2] = [3,4] else { assert(false); };
    io::println(if let x = copy { x[1] } else { 0 });
}'''
        self.compare(src, "7\n3\n-9\n9\n4\n", "unit")

    # 가드는 payload를 빌려서 평가하고, 선택된 arm에서만 이동한다. 거부되면 다음 arm으로 넘어간다.
    def test_enum_guards_borrow_then_move_the_selected_payload(self):
        source = GUARDS + '''enum Batch { Empty, One(Guard), Pair { first: Guard, next: Guard }, Swapped { next: Guard, first: Guard } }
fn probe(label: str) -> bool { io::println(label); label == "accept" }
fn choose(b: Batch) -> Guard {
    match b {
        Batch::Pair { first: x, .. } | Batch::Swapped { first: x, .. } if probe(x.label) => x,
        Batch::Pair { next: x, .. } | Batch::Swapped { next: x, .. } => { return x; }
        Batch::One(x) => x,
        Batch::Empty => make("empty"),
    }
}
fn main() {
    let a = choose(Batch::Pair { next: make("one"), first: make("reject") });
    io::println(a.label);
    let b = choose(Batch::Swapped { first: make("accept"), next: make("discard") });
    io::println(b.label);
    let c = choose(Batch::One(make("three")));
    io::println(c.label);
}'''
        self.check_effects(source, ["reject", "audit:reject", "one", "accept", "audit:discard", "accept",
                                    "three", "audit:three", "audit:accept", "audit:one"])

    def test_enum_partial_construction_and_selected_arm_unwind(self):
        decl = GUARDS + '''enum Packet { Empty, Data { first: Guard, other: Guard } }
fn broken() -> Guard { assert(false); make("late") }
'''
        self.check_effects(decl + '''fn main() {
    let item = Packet::Data { other: make("first-created"), first: broken() };
}''', ["audit:first-created"], panic=("assert(false)", "assertion failed"))
        source = decl + '''fn main() {
    let item = Packet::Data { other: make("two"), first: make("one") };
    match item { Packet::Data { first: x, .. } => { io::println(x.label); assert(false); }, _ => {} }
}'''
        # 언와인딩 중에도 다른 필드는 여전히 열거형에 속한다.
        self.check_effects(source.replace('fn broken() -> Guard { assert(false); make("late") }', ""),
                           ["one", "audit:one", "audit:two"], panic=("assert(false)", "assertion failed"))

    def test_enum_nested_values_empty_types_and_active_layouts(self):
        source = '''module nested;
enum Nothing {}
fn absurd(n: Nothing) -> i32 { match n {} }
enum Inner { Pair(i32, i32), None }
enum Outer { Box(Inner), Flag { flag: bool } }
fn read(o: Outer) -> i32 {
    match o {
        Outer::Box(inner) => match inner { Inner::Pair(_, n) => n, Inner::None => -1 },
        Outer::Flag { flag } => match flag { true => 1, false => 0 },
    }
}
fn main() {
    io::println(read(Outer::Box(Inner::Pair(3, 7))));
    io::println(read(Outer::Box(Inner::None)));
    io::println(read(Outer::Flag { flag: true }));
}'''
        self.compare(source, "7\n-1\n1\n", "unit")

    def test_logic_truth_table_precedence_contracts_and_branch_coverage(self):
        source = '''module logic;
fn pair(a: bool, b: bool) { io::println(f"{a && b} {a || b}"); }
fn accepts(n: i32) -> bool post(r: n != 0 || !r) { n != 0 && 12 / n >= 3 }
fn main() {
    pair(false, false); pair(false, true); pair(true, false); pair(true, true);
    assert(true || false && false);
    assert(!((true || false) && false));
    assert(2[mg] > 1[mg] && !false || false);
    io::println(accepts(0)); io::println(accepts(3)); io::println(accepts(6));
}'''
        trace = self.compare(source, "false false\nfalse true\nfalse true\ntrue true\nfalse\ntrue\nfalse\n", "unit")
        for op in ("&&", "||"):
            column = source.splitlines()[1].index(op) + 1
            visits = [line for line in trace.splitlines()
                      if line.startswith("hit mir.branch.") and line.endswith(f" 2:{column}")]
            self.assertEqual(visits, [f"hit mir.branch.{edge} 2:{column}" for edge in ("false", "false", "true", "true")])

    def test_logic_calls_and_temporaries_follow_statement_lifetime(self):
        source = '''module logic;
struct Flag { label: str; ok: bool; ~Flag() { trace::audit(self.label); } }
fn flag(label: str, ok: bool) -> Flag { Flag { label, ok } }
fn mark(label: str, v: bool) -> bool { io::println(label); v }
fn show(x: bool, y: bool) { io::println(x); io::println(y); }
fn main() {
    show(mark("left", true) && flag("right", true).ok, mark("next", false));
    show(mark("left", false) && flag("skipped", true).ok, mark("next", true));
    show(mark("left", false) || mark("right", false) || mark("last", true),
         mark("left", true) || mark("skipped", false));
}'''
        self.check_effects(source, ["left", "next", "true", "false", "audit:right",
                                    "left", "next", "false", "true",
                                    "left", "right", "last", "left", "true", "true"])

    def test_logic_early_return_preserves_only_owners_on_continuing_paths(self):
        source = GUARDS + '''fn take(g: Guard) { io::println("take"); }
fn choose(flag: bool, g: Guard) -> bool {
    let value = flag && { take(g); return true; };
    io::println(g.label);
    value
}
fn left() -> bool { { return false; } || { io::println("skipped"); true } }
fn main() {
    io::println(choose(false, make("kept"))); io::println(choose(true, make("moved")));
    io::println(left());
}'''
        self.check_effects(source, ["kept", "audit:kept", "false", "take", "audit:moved", "true", "false"])

    # 단락 평가로 선택되지 않은 경로가 입력이나 채널의 값을 소비하지 않아야 한다. 가상 시각도 실제로 실행한 대기만 반영한다.
    def test_logic_skipped_input_wait_and_panic_and_taken_suspension(self):
        source = '''module logic;
async fn main() {
    let ch = channel::bounded(1);
    let skipped = false && ch.recv().await > 0 || true || io::read_line() == "";
    io::println(skipped); io::println(time::now());
    io::println(false || { time::sleep_until(3).await; true }); io::println(time::now());
    io::println(io::read_line() == "first\\n");
    let zero: i32 = 0;
    assert(true || 1 / zero == 0);
    false || 1 / zero == 0;
}'''
        self.src.write_text(source, encoding="utf-8")
        self.build()
        line = source.splitlines()[-2]
        diagnostic = f"{self.src}:{len(source.splitlines()) - 1}:{line.index('/') + 1}: [E_RUNTIME] i32 division by zero\n"
        for command in ([SALUS, "run", self.src], [SALUS, "run", "--engine", "mir", self.src], [self.bin]):
            run = self.run_command(*command, input="first\nsecond\n")
            self.assertEqual((run.returncode, run.stdout, run.stderr), (1, "true\n0\ntrue\n3\ntrue\n", diagnostic))

    def test_temperature_arithmetic_through_calls_arrays_and_constructors(self):
        self.compare('''module temperatures;
fn reading() -> f64[K] { io::println("reading"); 273.15[K] }
fn main() {
    let p = Cel::from_absolute(reading());
    let values: [f64[[degF]]; 2] = [32[[degF]], 68[[degF]]];
    let step: f64[[degR]] = values[1] - values[0];
    let raised: f64[Cel] = p + (step as f64[K]);
    io::println(raised); io::println(2[K] + raised); io::println(raised - 3[K]);
    io::println(values[0] + step); io::println(step / 2[h]); io::println(step as f64[K]);
    io::println((raised - p) / 2[h]); io::println(raised > -40[Cel]);
    io::println((13[[degF]]) as f64[Cel]); io::println(DegF::from_absolute(491.67[[degR]]));
}''', "reading\n20 Cel\n22 Cel\n17 Cel\n68 [degF]\n18 [degR]/h\n20 K\n10 K/h\ntrue\n-10.555555555555557 Cel\n32 [degF]\n", "unit")

    def test_utf8_input_preserves_line_terminators_and_exact_field_boundaries(self):
        self.src.write_text(r'''module input;
fn middle(line: str) -> str { text::field(line, "||", 1) }
fn main() {
    let first = io::read_line();
    let fields = [middle(first), text::field(first, "||", 2)];
    io::println(text::byte_len(first)); io::println(fields[0]); io::println(fields[1]);
    let empty = io::read_line(); io::println(text::byte_len(empty));
    let tail = io::read_line(); io::println(tail);
    io::println(text::byte_len(io::read_line()));
    io::println(text::field_count("::::", "::")); io::println(text::field("a::b", "::", -1));
    io::println(text::field_count("", ",")); io::println(text::field("그대로", "", 0));
    io::println(text::field("끝", "", 1));
    io::println(text::contains_only("가🙂가", "🙂가")); io::println(text::contains_only("갂", "가각"));
    io::println(text::contains_only("\0", "x\0")); io::println(text::contains_only("", ""));
}''', encoding="utf-8")
        self.build()
        data = "한||🙂||끝\r\n".encode() + b"\nlast\x00field"
        expected = (str(len("한||🙂||끝\r\n".encode())) + "\n🙂\n끝\r\n\n1\nlast\x00field\n"
                    "0\n3\n\n1\n그대로\n\ntrue\nfalse\ntrue\ntrue\n").encode()
        for cmd in ([SALUS, "run", self.src], [SALUS, "run", "--engine", "mir", self.src], [self.bin]):
            run = subprocess.run(cmd, input=data, capture_output=True, timeout=20)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, expected, b""))

    def test_invalid_utf8_input_panics_at_read_and_unwinds_live_resources(self):
        self.src.write_text('''module input;
struct Guard { label: str; ~Guard(){ trace::audit(self.label); } }
fn main() {
    let first = io::read_line();
    let g = Guard { label: text::field(first, "|", 0) };
    let bad = io::read_line();
    io::println(bad);
}''')
        self.build()
        error = f"audit:cleanup\n{self.src}:6:15: [E_RUNTIME] cannot read a UTF-8 input line\n".encode()
        for bad in (b"\x80", b"\xc0\xaf", b"\xe0\x80\x80", b"\xed\xa0\x80", b"\xf4\x90\x80\x80", b"\xf0\x9f"):
            for cmd in ([SALUS, "run", self.src], [SALUS, "run", "--engine", "mir", self.src], [self.bin]):
                run = subprocess.run(cmd, input=b"cleanup|ok\n" + bad, capture_output=True, timeout=20)
                self.assertEqual((run.returncode, run.stdout, run.stderr), (1, b"", error))

    def test_native_input_stream_failure_is_distinct_from_eof(self):
        self.src.write_text('''module stream;
struct Guard { ~Guard() { trace::audit("cleanup"); } }
fn main() {
    let guard = Guard {};
    io::println("before");
    let first = io::read_line();
    io::println(f"first=[{first}]");
    let second = io::read_line();
    io::println(f"second=[{second}]");
}
''', encoding="utf-8")
        sanitize = ["--sanitize-native"] if SANITIZE_NATIVE else []
        ir = self.run_command(SALUS, "emit-llvm", *sanitize, self.src)
        self.assertEqual((ir.returncode, ir.stderr), (0, ""))
        signature = "define i32 @main(i32 %argc, ptr %argv)"
        self.assertEqual(ir.stdout.count(signature), 1)
        ll = self.dir / "input.ll"
        ll.write_text(ir.stdout.replace(signature, signature.replace("@main", "@salus_test_main")), encoding="utf-8")

        flags = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"] if SANITIZE_NATIVE else []
        library = "libsalus_rt_sanitized.a" if SANITIZE_NATIVE else "libsalus_rt.a"
        build = self.run_command(os.environ.get("SALUS_CLANGXX") or "clang++", "-std=c++20", "-O1", "-pthread",
                                 "-Wno-override-module", *flags, ll, ROOT / "tests/g2/read_line_stream.cpp",
                                 SALUS.parent / library, "-o", self.bin)
        self.assertEqual(build.returncode, 0, build.stderr)

        failure = (1, "before\n", f"audit:cleanup\n{self.src}:6:17: [E_RUNTIME] cannot read a UTF-8 input line\n")
        for mode, expected in (("bad", failure), ("fail", failure), ("bad-eof", failure),
                               ("empty-eof", (0, "before\nfirst=[]\nsecond=[]\n", "audit:cleanup\n")),
                               ("tail", (0, "before\nfirst=[tail]\nsecond=[]\n", "audit:cleanup\n"))):
            with self.subTest(mode=mode):
                run = self.run_command(self.bin, mode)
                self.assertEqual((run.returncode, run.stdout, run.stderr), expected)

    def test_input_and_split_text_are_released_without_a_format_operation(self):
        template = '''module lifetime;
struct Bag { fields: [str; 2]; }
fn main() {
    let line = io::read_line();
    let piece = text::field("a|long dynamically owned text", "|", 1);
    let bag = Bag { fields: [line, piece] };
    text::field(bag.fields[1], " ", 0);
    ASSERTION
}'''
        for condition in ("true", "false"):
            self.src.write_text(template.replace("ASSERTION", f"assert({condition});"))
            error = f"{self.src}:8:5: [E_RUNTIME] assertion failed" if condition == "false" else None
            self.check_native_lifetime(error, stdin="")

    # 두 엔진의 측정값을 등록한 사례와 관측 지점별로 대조한다. 컴파일러 지문도 남겨 어느 바이너리가 만든 결과인지 식별한다.
    def test_registered_measurement_executes_all_cases_and_meets_the_point_floors(self):
        sanitize = ["--sanitize-native"] if SANITIZE_NATIVE else []
        proc = self.run_command(sys.executable, "-IB", ROOT / "review/g2-coverage/measure.py",
                                "--salus", SALUS, *sanitize, timeout=240)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        report = json.loads(proc.stdout)
        self.assertEqual((report["status"], report["planned"], report["measured"], report["matched"]),
                         ("scalar-match", 16, 16, 16))
        self.assertEqual((report["unmeasured"], report["floor_failures"]), ([], []))
        self.assertEqual(report["native_sanitizers"], {"llvm": ["address"] if SANITIZE_NATIVE else [],
                         "runtime": ["address", "undefined"] if SANITIZE_NATIVE else []})
        self.assertEqual(report["compiler_sha256"], hashlib.sha256(SALUS.read_bytes()).hexdigest())
        if SANITIZE_NATIVE:
            runtime = SALUS.with_name("libsalus_rt_sanitized.a")
            self.assertEqual(report["native_runtime_sha256"], hashlib.sha256(runtime.read_bytes()).hexdigest())
        self.assertEqual(len(report["points"]), 24)
        for point in report["points"].values():
            self.assertGreaterEqual(point["matched"], point["minimum"])
            self.assertEqual(point["matched"], point["planned"])
        rows = {r["id"]: r for r in report["runs"]}
        self.assertEqual(set(rows), measure.CASES)
        plan_hash, points, cases = measure.audit.load_plan(measure.HERE / "plan.json")
        self.assertEqual(report["plan_sha256"], plan_hash)
        self.assertEqual(set(report["unmeasured"]), cases.keys() - rows.keys())
        for name, r in rows.items():
            self.assertEqual(r["failures"], [])
            self.assertEqual(r["source_sha256"], hashlib.sha256(measure.source_for(cases[name]).encode()).hexdigest())
            self.assertRegex(r["native_sha256"], "^[0-9a-f]{64}$")
            self.assertEqual(r["engines"]["mir"], r["engines"]["native"])
        partial = [row for row in rows.values() if row["id"] != "timeout-cancel"]
        incomplete = measure.coverage(points, cases, partial)
        self.assertEqual((incomplete["status"], incomplete["unmeasured"]), ("mismatch", ["timeout-cancel"]))
        self.assertEqual(incomplete["points"]["task.cancel"]["matched"], 0)
        failed = measure.coverage(points, cases, [dict(row, failures=["wrong value"]) if row["id"] == "atomic-after"
                                                  else row for row in rows.values()])
        self.assertEqual((failed["status"], failed["measured"], failed["matched"]), ("mismatch", 16, 15))
        self.assertEqual(failed["points"]["task.seqcst-load"]["matched"], 1)
        self.assertTrue(failed["floor_failures"])
        before, after = (rows[k] for k in ("atomic-before", "atomic-after"))
        self.assertEqual((before["source_sha256"], before["native_sha256"]),
                         (after["source_sha256"], after["native_sha256"]))
        for record, result, first in [(before, "i32:1", "task.seqcst-store"), (after, "i32:0", "task.seqcst-load")]:
            row = record["engines"]["mir"]
            self.assertEqual(row["outcome"], {"return": result})
            self.assertEqual(next(h[0] for h in row["trace"] if h[0].startswith("task.seqcst-")), first)
        timed = rows["timeout-cancel"]["engines"]["mir"]
        self.assertEqual(timed["effects"], ["audit:drop-child", "stdout:timeout"])
        self.assertEqual([e for e in timed["timeline"] if e.startswith("clock ")], ["clock tick=3", "clock tick=5"])
        ready, parked = (rows[k] for k in ("channel-ready", "channel-suspend"))
        self.assertEqual(ready["source_sha256"], parked["source_sha256"])
        self.assertEqual(ready["native_sha256"], parked["native_sha256"])
        for row, edge in ((ready, "task.await-ready"), (parked, "task.await-suspend")):
            observed = row["engines"]["mir"]
            self.assertEqual([h for h in observed["trace"] if h[0].startswith("task.await-")
                              and h[1:] == [11, 27]], [[edge, 11, 27]])
            self.assertEqual(observed["timeline"].count("task=0 wake op=receive"), int(row is parked))
        trace = rows["div-zero"]["engines"]["mir"]["timeline"]
        self.assertEqual(trace[:2], ["stdout:first", "stdout:second"])
        self.assertEqual(trace[-3:], ["hit mir.arithmetic 4:18", "hit panic.integer-div-zero 4:18",
                                     "div-zero.sal:4:18: [E_RUNTIME] i32 division by zero"])
        bounds = rows["out-of-bounds"]["engines"]["mir"]
        self.assertEqual(bounds["outcome"], {"panic": {"code": "bounds", "site": "read-index"}})
        self.assertEqual(bounds["timeline"][-3:], ["stdout:before", "hit panic.index 5:11",
                         "out-of-bounds.sal:5:11: [E_RUNTIME] array index out of bounds"])
        for name, mode in (("drop-normal", "normal"), ("unwind-assert", "unwind")):
            row = rows[name]["engines"]["mir"]
            self.assertEqual(row["effects"], ["stdout:body", "audit:drop-inner", "audit:drop-outer"])
            self.assertEqual([h for h in row["trace"] if h[0].startswith("mir.drop.")],
                             [[f"mir.drop.{mode}", 11, 21], [f"mir.drop.{mode}", 9, 17]])

    def test_native_channel_defaults_and_runtime_override_after_source_removal(self):
        self.src.write_bytes((ROOT / "examples/channel.sal").read_bytes())
        self.build("--schedule", "sender-first", "--trace-tasks")
        self.src.unlink()
        for args, edge, wakes in (([], "ready", 0), (["--schedule", "receiver-first"], "suspend", 1)):
            run = self.run_command(self.bin, *args)
            self.assertEqual((run.returncode, run.stdout), (0, "7\n"), run.stderr)
            self.assertIn("task=0 await-" + edge + " op=receive\n", run.stderr)
            self.assertEqual(run.stderr.count("task=0 wake op=receive\n"), wakes)
        bad = self.run_command(self.bin, "--schedule", "unknown")
        self.assertEqual((bad.returncode, bad.stdout), (2, ""))
        self.assertIn("usage:", bad.stderr)
        symbols = self.run_command("nm", self.bin)
        self.assertEqual(symbols.returncode, 0, symbols.stderr)
        self.assertNotRegex(symbols.stdout, r"\b_?salus_(?:hit|result_)")

    def test_native_cpu_pool_overlaps_reuses_and_cancels_workers(self):
        flags = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] if SANITIZE_NATIVE else []
        library = "libsalus_rt_sanitized.a" if SANITIZE_NATIVE else "libsalus_rt.a"
        inc_flags = [arg for d in (ROOT / "compiler/prototype", *(ROOT / "compiler/prototype" / l for l in ("frontend", "typeck", "mir", "codegen", "runtime", "cli"))) for arg in ("-I", d)]
        build = self.run_command(os.environ.get("SALUS_CLANGXX") or "clang++", "-std=c++20", "-pthread",
                                 *flags, *inc_flags, ROOT / "tests/g2/cpu_job_pool.cpp",
                                 SALUS.parent / library, "-o", self.bin)
        self.assertEqual(build.returncode, 0, build.stderr)
        run = self.run_command(self.bin)
        self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "", ""))

    # 이전에 방출된 모듈의 행·열 진입점과 다중 파일 모듈의 `_at` 진입점이 한 런타임에서 함께 동작한다.
    def test_native_task_abi_keeps_line_column_symbols_and_selects_the_source_table_entry(self):
        flags = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] if SANITIZE_NATIVE else []
        library = "libsalus_rt_sanitized.a" if SANITIZE_NATIVE else "libsalus_rt.a"
        inc_flags = [arg for d in (ROOT / "compiler/prototype", *(ROOT / "compiler/prototype" / l for l in ("frontend", "typeck", "mir", "codegen", "runtime", "cli"))) for arg in ("-I", d)]
        build = self.run_command(os.environ.get("SALUS_CLANGXX") or "clang++", "-std=c++20", "-pthread", *flags,
                                 *inc_flags, ROOT / "tests/g2/task_abi.cpp",
                                 SALUS.parent / library, "-o", self.bin)
        self.assertEqual(build.returncode, 0, build.stderr)
        run = self.run_command(self.bin)
        # 마지막 두 줄은 이전·위치 인식 태스크·잡·ahead 잡 여섯 진입점을 기준 실행기와 워커 풀에서 부른 결과다.
        self.assertEqual((run.returncode, run.stdout), (0, "result 51\nresult 63\nresult 63\nfailures 9\n"),
                         run.stderr)
        self.assertEqual(run.stderr.splitlines(), [
            "entry.sal:4:5: [E_RUNTIME] channel capacity must be positive",
            "entry.sal:6:7: [E_RUNTIME] timer tick must be nonnegative",
            "entry.sal:8:9: [E_RUNTIME] no CPU job to collect in this scope",
            "lib/b.sal:2:3: [E_RUNTIME] timer tick must be nonnegative",
            "app.sal:2:3: [E_RUNTIME] timer tick must be nonnegative",
            "app.sal:2:3: [E_RUNTIME] timer tick must be nonnegative",  # 표 밖의 번호
            "app.sal:2:3: [E_RUNTIME] timer tick must be nonnegative",  # 표에 시작 소스만 있을 때
            "app.sal:3:15: [E_RUNTIME] task deadlock: task 0 blocked on receive (2 task(s) blocked)",
            "lib/b.sal:3:15: [E_RUNTIME] task deadlock: task 1 blocked on receive (2 task(s) blocked)"])

    # 이전에 방출된 IR이 쓰는 적중 훅·진입 래퍼는 이전 줄을, 다중 파일 ABI는 파일과 경로가 있는 JSON 줄을 쓴다.
    def test_native_hit_abi_keeps_legacy_lines_and_writes_located_json(self):
        flags = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"] if SANITIZE_NATIVE else []
        library = "libsalus_rt_sanitized.a" if SANITIZE_NATIVE else "libsalus_rt.a"
        build = self.run_command(os.environ.get("SALUS_CLANGXX") or "clang++", "-std=c++20", "-pthread", *flags,
                                 ROOT / "tests/g2/hit_abi.cpp", SALUS.parent / library, "-o", self.bin)
        self.assertEqual(build.returncode, 0, build.stderr)
        run = subprocess.run([self.bin], cwd=self.dir, capture_output=True, timeout=60)
        self.assertEqual((run.returncode, run.stdout),
                         (0, b"result 0\n" * 4 + b"pooled 2\nresult 0\nuntraced 0\n"), run.stderr)
        lines = run.stderr.decode("utf-8", errors="strict").splitlines()
        self.assertEqual(lines[0], "hit mir.call 3:4")
        self.assertEqual(lines[4:8], ["hit task.await-suspend 6:7", "hit task.timer 6:7",
                                      "hit task.await-suspend 8:9", "hit task.timer 8:9"])
        self.assertEqual(lines[-1], "salus: MIR hit traces require the reference executor (--job-workers 0)")
        records = [json.loads(line[4:]) for line in lines[1:4] + lines[8:12]]
        for line in lines[1:4] + lines[8:12]:
            self.assertTrue(line.startswith("hit {") and line.isprintable(), line)
        self.assertEqual(records[0], {"point": "mir.call", "file": 1, "path": 'dir "q" a:b\\c\n\t\x7f ✓/x.sal',
                                      "line": 2, "column": 3})
        self.assertEqual(records[1], {"point": "mir.return", "file": 2, "path": b"bad\xff\xfe.sal".hex(),
                                      "pathEncoding": "hex", "line": 5, "column": 6})
        self.assertEqual(records[2], {"point": "mir.bind", "file": 0, "path": "", "line": 1, "column": 1})
        self.assertEqual([(r["point"], r["file"], r["path"], r["line"]) for r in records[3:]],
                         [("task.await-suspend", 1, "lib/b.sal", 8), ("task.timer", 1, "lib/b.sal", 8),
                          ("task.await-suspend", 0, "app.sal", 8), ("task.timer", 0, "app.sal", 8)])

    # 연결 사례 검사기는 단일 파일 16건과 따로 파일까지 대조한다. 같은 행·열에서 소유 파일만 바꾼 소스,
    # 연결 순서를 바꾼 소스, 파일을 뒤바꾼 기록은 모두 실패해야 한다.
    def test_linked_hit_verifier_matches_files_and_rejects_swapped_owners(self):
        report = linked.measure(SALUS, sanitize_native=SANITIZE_NATIVE)
        self.assertEqual((report["status"], report["matched"], report["sanitize_native"]),
                         ("linked-match", 3, SANITIZE_NATIVE), report)
        for row in report["runs"]:
            self.assertEqual(row["engines"]["mir"], row["engines"]["native"])
        app = next(r for r in report["runs"] if r["id"] == "app")["engines"]["mir"]["timeline"]
        sites = [e.rsplit(" ", 1)[1] for e in app if e.startswith("hit mir.arithmetic ")]
        self.assertEqual(sites.count("5:18"), 3)  # 세 파일의 같은 위치다.
        fixture = self.dir / "fixture"
        for label, old, new in (("owners", ("left::make", "right::keep"), ("right::make", "left::keep")),
                                ("link order", ("import ward.left;\nimport ward.right;",),
                                 ("import ward.right;\nimport ward.left;",))):
            with self.subTest(label=label):
                shutil.rmtree(fixture, ignore_errors=True)
                shutil.copytree(linked.FIXTURE, fixture)
                text = (fixture / "app.sal").read_text(encoding="utf-8")
                for a, b in zip(old, new):
                    self.assertIn(a, text)
                    text = text.replace(a, b)
                (fixture / "app.sal").write_text(text, encoding="utf-8")
                wrong = linked.measure(SALUS, fixture)
                self.assertEqual(wrong["status"], "mismatch")
                self.assertEqual([r["id"] for r in wrong["runs"] if r["failures"]], ["app"])
        swapped = [e.replace(linked.LEFT, "#").replace(linked.RIGHT, linked.LEFT).replace("#", linked.RIGHT)
                   for e in linked.APP]
        rows = {"mir": {"status": 0, "timeline": swapped}, "native": {"status": 0, "timeline": swapped}}
        self.assertTrue(linked.check_case("app", rows))
        sources = linked.CASES["app"]["sources"]
        good = '{"point":"mir.call","file":1,"path":"ward/left.sal","line":5,"column":5}'
        self.assertEqual(linked.parse_hit("hit " + good, sources), "hit mir.call ward/left.sal 5:5")
        for bad in ("hit mir.call 5:5", "hit " + good.replace('"file":1', '"file":3'),
                    "hit " + good.replace('"line":5', '"line":5,"line":5'), "hit " + good.replace("5}", "NaN}"),
                    "hit " + good.replace("}", ',"extra":1}'), "hit " + good.replace('"file":1', '"file":true')):
            with self.subTest(bad=bad), self.assertRaises(linked.Invalid):
                linked.parse_hit(bad, sources)

    # 디버거의 여러 파일 핫 리로드 뒤에도 적중은 각 프레임이 실행하는 판의 파일·행·열이다. 왼쪽 모듈의 멈춘 호출은
    # 판 1의 5:18에서 끝나고, 오른쪽 모듈의 새 호출은 줄을 민 새 바이트의 6:11이다(같은 5:18에 쓰면 판을 섞은 것이다).
    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_linked_reload_hits_follow_the_revision_and_file_of_each_frame(self):
        import select
        root = self.dir / "reload"
        shutil.copytree(linked.FIXTURE, root, ignore=shutil.ignore_patterns("*.py", "__pycache__"))
        child = subprocess.Popen([SALUS, "debug", "--trace-mir", root / "app.sal"], stdin=subprocess.PIPE,
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.addCleanup(lambda: child.poll() is None and child.kill())

        def prompt(command=None):
            if command is not None:
                child.stdin.write(command.encode() + b"\n")
                child.stdin.flush()
            data = b""
            while not data.endswith(b"(salus) "):
                self.assertTrue(select.select([child.stderr], [], [], 10)[0], data)
                chunk = os.read(child.stderr.fileno(), 4096)
                self.assertTrue(chunk, data)
                data += chunk
            return data.decode()
        prompt()
        prompt("b 1:5")
        self.assertIn("[breakpoint] ward.left::twice", prompt("c"))
        right = root / "ward/right.sal"
        right.write_text(right.read_text().replace("if n > 0 { n + n } else { 0 }",
                                                   "if n > 0 {\n        n * 10\n    } else { 0 }"))
        self.assertIn("(revision 2)", prompt("reload"))
        prompt("d 1:5")
        out, err = child.communicate(b"c\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"body\n"), err)
        hits = [json.loads(line[4:]) for line in err.decode().splitlines() if line.startswith("hit {")]
        self.assertEqual([(h["file"], Path(h["path"]).relative_to(root).as_posix(), h["line"], h["column"])
                          for h in hits if h["point"] == "mir.arithmetic"],
                         [(1, "ward/left.sal", 5, 18), (0, "app.sal", 11, 14), (3, "ward/right.sal", 6, 11),
                          (0, "app.sal", 11, 31)])

    # 빌드가 성공을 보고해도 실행 파일이 없거나 실행할 수 없으면 그 사례는 맞은 것이 아니다. 두 엔진의 실제
    # 실행이 모두 있어야 하며, 빠지거나 모양이 틀린 행도 KeyError 없이 실패로 설명한다.
    def test_linked_hit_verifier_requires_real_runs_from_both_engines(self):
        for label, fake, reason in (
                ("no output", "pass", "native: build reported success but wrote no executable"),
                ("bogus output", "out.write_bytes(b'not a program'); out.chmod(0o755)", "native: cannot execute")):
            with self.subTest(label=label):
                wrapper = self.dir / f"salus {label}"
                wrapper.write_text(f"""#!{sys.executable}
import os, sys
from pathlib import Path
if sys.argv[1:2] == ["build"]:
    out = Path(sys.argv[sys.argv.index("-o") + 1])
    {fake}
    sys.exit(0)
os.execv({str(SALUS)!r}, [{str(SALUS)!r}, *sys.argv[1:]])
""", encoding="utf-8")
                wrapper.chmod(0o755)
                report = linked.measure(wrapper)
                self.assertEqual((report["status"], report["matched"], report["exploration_failures"]),
                                 ("mismatch", 0, []), report)
                for row in report["runs"]:
                    self.assertEqual(list(row["engines"]), ["mir"], row)
                    self.assertTrue(any(f.startswith(reason) for f in row["failures"]), row["failures"])
                    self.assertIn("native: no completed run, so the case cannot match", row["failures"])
        good = {"status": 0, "timeline": linked.APP}
        self.assertEqual(linked.check_case("app", {"mir": good, "native": dict(good)}), [])
        for rows, reason in (({}, "mir: no completed run"), ({"mir": good}, "native: no completed run"),
                             ({"native": good}, "mir: no completed run"),
                             ({"mir": good, "native": None}, "native: no completed run"),
                             ({"mir": good, "native": {}}, "native: malformed"),
                             ({"mir": good, "native": "bogus"}, "native: malformed"),
                             ({"mir": good, "native": {"status": "0", "timeline": linked.APP}}, "native: malformed"),
                             ({"mir": good, "native": {"status": True, "timeline": linked.APP}}, "native: malformed"),
                             ({"mir": good, "native": {"status": 0}}, "native: malformed"),
                             ({"mir": good, "native": good, "ast": good}, "ast: unexpected engine")):
            with self.subTest(rows=rows):
                failures = linked.check_case("app", rows)
                self.assertTrue(any(f.startswith(reason) for f in failures), failures)

    # U+0085·U+2028·U+2029는 정당한 파일 이름이지만 str.splitlines()에는 줄 끝이다. 적중 JSON은 세 문자를
    # 이스케이프해 원래 경로로 디코드되고, 이 문자를 그대로 담는 진단 줄도 검사기의 LF 구분에서 한 줄이다.
    def test_linked_hits_escape_unicode_line_separators_and_round_trip_the_path(self):
        breaks = "\x85\u2028\u2029"
        name = f"paths {breaks} ✓"
        shutil.copytree(linked.FIXTURE, self.dir / name)
        case = linked.CASES["unwind"]
        sources = [f"{name}/{source}" for source in case["sources"]]
        command = [SALUS, "run", "--engine", "mir", "--trace-mir", "--trace-result", f"{name}/unwind.sal"]
        separate = linked.run(command, self.dir)
        hits = [line for line in linked.lf_lines(separate.stderr) if line.startswith("hit ")]
        self.assertEqual(len(hits), sum(e.startswith("hit ") for e in case["timeline"]))
        for line in hits:
            self.assertFalse(any(c in line for c in breaks), line)
            self.assertEqual(line.splitlines(), [line])
            record = json.loads(line[4:])
            self.assertEqual(record["path"], sources[record["file"]])
        self.assertIn("\\u0085\\u2028\\u2029", hits[0])
        # 진단은 사람이 읽는 줄이라 경로 문자를 그대로 쓴다. splitlines()라면 이 줄이 여러 조각으로 나뉜다.
        self.assertEqual(linked.lf_lines(separate.stderr)[-1],
                         f"{name}/ward/right.sal:9:58: [E_RUNTIME] assertion failed")
        self.assertGreater(len(separate.stderr.splitlines()), len(linked.lf_lines(separate.stderr)))
        expected = []
        for event in case["timeline"]:
            if event.startswith("hit "):
                point, path, site = event[4:].split(" ")
                event = linked.hit(point, f"{name}/{path}", site)
            elif event.startswith("ward/"):
                event = f"{name}/{event}"
            expected.append(event)
        self.assertEqual(linked.timeline(separate, linked.run(command, self.dir, merge=True), sources), expected)
        sanitize = ["--sanitize-native"] if SANITIZE_NATIVE else []
        built = self.run_command(SALUS, "build", *sanitize, "-o", self.bin, "--trace-mir", "--trace-result",
                                 f"{name}/unwind.sal")
        self.assertEqual((built.returncode, built.stdout, built.stderr), (0, "", ""))
        native = linked.run([self.bin], self.dir)
        self.assertEqual((native.returncode, native.stdout, native.stderr),
                         (separate.returncode, separate.stdout, separate.stderr))

    def test_native_cpu_pool_options_and_reference_replay(self):
        self.src.write_text((ROOT / "examples/cpu_jobs.sal").read_text())
        self.build("--trace-tasks")
        for workers in ("0", "1", "2", "4", "auto"):
            run = self.run_command(self.bin, "--job-workers", workers, "--job-stats")
            self.assertEqual((run.returncode, run.stdout), (0, "tiles 10, 100, adjusted 115\n"), run.stderr)
            self.assertEqual([e for e in run.stderr.splitlines() if " job-start " in e],
                             ["task=3 job-start priority=High", "task=2 job-start priority=Low"])
            count = "[1-4]" if workers == "auto" else workers
            self.assertRegex(run.stderr, rf"job-pool workers={count} dispatched=2 peak-active=[12] ")
            repeated = self.run_command(self.bin, "--job-workers", workers)
            trace = [line for line in run.stderr.splitlines() if not line.startswith(("job-sample ", "job-pool "))]
            self.assertEqual((repeated.returncode, repeated.stdout, repeated.stderr.splitlines()),
                             (0, run.stdout, trace))
        for args in (("--job-workers", "-1"), ("--job-workers", "65"), ("--job-workers", "1x"),
                     ("--job-workers",), ("--job-workers", "0", "--job-workers", "2")):
            run = self.run_command(self.bin, *args)
            self.assertEqual((run.returncode, run.stdout), (2, ""), args)
        replay = self.run_command(self.bin, "--schedule-path", "v1", "--job-stats")
        self.assertEqual((replay.returncode, replay.stdout), (0, "tiles 10, 100, adjusted 115\n"), replay.stderr)
        self.assertIn("job-pool workers=0 dispatched=2", replay.stderr)
        for path in ("v1", "v1.1/2", "v1.0/2"):
            reference = self.run_command(SALUS, "run", "--trace-tasks", "--schedule-path", path, self.src)
            self.assertEqual(reference.returncode, 0, reference.stderr)
            for workers in ("1", "4"):
                pooled = self.run_command(self.bin, "--schedule-path", path, "--job-workers", workers)
                self.assertEqual((pooled.returncode, pooled.stdout, pooled.stderr),
                                 (0, reference.stdout, reference.stderr))
        self.build("--trace-mir")
        self.assertIn("job-pool workers=0 dispatched=2", self.run_command(self.bin, "--job-stats").stderr)
        hits = self.run_command(self.bin, "--job-workers", "2")
        self.assertEqual((hits.returncode, hits.stdout), (2, ""))
        self.assertIn("MIR hit traces require the reference executor", hits.stderr)

    def test_native_cpu_pool_worker_preferences_choose_real_claims_and_keep_result_order(self):
        grades = ["Low", "Normal", "High", "Normal", "High", "Low"]
        body = "\n".join(f"s.spawn_parallel(identity({i}), task::Priority::{grade});"
                         for i, grade in enumerate(grades, 1))
        self.src.write_text("module worker_orders; fn identity(n: i32) -> i32 { n }\n"
                            "async fn main() { task::scope(async |s| {\n" + body +
                            "\nvar i: i32 = 1; while i <= 6 { let n = s.join_next().await; "
                            "assert(n == i); io::println(n); i += 1; } }).await; }")
        self.build("--trace-tasks")
        reference = self.run_command(SALUS, "run", "--trace-tasks", self.src)
        self.assertEqual((reference.returncode, reference.stdout), (0, "1\n2\n3\n4\n5\n6\n"), reference.stderr)
        for orders, expected in ((["Low,Normal,High"], [[1, 6, 2, 4, 3, 5]]),
                                 (["High", "Low,Normal"], [[3, 5], [1, 6, 2, 4]])):
            flags = [arg for order in orders for arg in ("--job-worker-order", order)]
            run = self.run_command(self.bin, "--job-workers", "auto", "--job-stats", *flags)
            self.assertEqual((run.returncode, run.stdout), (0, reference.stdout), run.stderr)
            trace = [line for line in run.stderr.splitlines() if not line.startswith(("job-sample ", "job-claim ", "job-pool "))]
            self.assertEqual(trace, reference.stderr.splitlines())
            claims = re.findall(r"^job-claim task=(\d+) worker=(\d+) priority=(\w+) order=(\d+)$", run.stderr, re.M)
            self.assertEqual(sorted(int(order) for _, _, _, order in claims), list(range(1, 7)))
            ordered = sorted(claims, key=lambda claim: int(claim[3]))
            for worker, tasks in enumerate(expected, 1):
                self.assertEqual([int(task) for task, slot, _, _ in ordered if int(slot) == worker], tasks)
            self.assertTrue(all(grade == grades[int(task) - 1] for task, _, grade, _ in claims))
            self.assertIn(f"job-pool workers={len(orders)} dispatched=6", run.stderr)
            for path in ("v1", "v1.1/2"):
                ast = self.run_command(SALUS, "run", "--trace-tasks", "--schedule-path", path, self.src)
                self.assertEqual(ast.returncode, 0, ast.stderr)
                replay = self.run_command(self.bin, "--schedule-path", path, *flags)
                self.assertEqual((replay.returncode, replay.stdout, replay.stderr), (0, ast.stdout, ast.stderr))

    def test_native_cpu_pool_long_preferred_jobs_are_both_claimed_before_fallback(self):
        self.src.write_text('''module long_jobs;
fn count_to(n: i32) -> i32 { var x: i32 = 0; while x < n { x += 1; } x }
async fn main() {
    task::scope(async |s| {
        s.spawn_parallel(count_to(80000), task::Priority::Low);
        s.spawn_parallel(count_to(80001), task::Priority::Low);
        s.spawn_parallel(count_to(0), task::Priority::High);
        let a = s.join_next().await;
        let b = s.join_next().await;
        let c = s.join_next().await;
        io::println(a); io::println(b); io::println(c);
    }).await;
}''')
        self.build("--trace-tasks")
        reference = self.run_command(SALUS, "run", "--trace-tasks", self.src)
        self.assertEqual((reference.returncode, reference.stdout), (0, "80000\n80001\n0\n"), reference.stderr)
        run = self.run_command(self.bin, "--job-worker-order", "Low,High", "--job-stats")
        self.assertEqual((run.returncode, run.stdout), (0, reference.stdout), run.stderr)
        claims = re.findall(r"^job-claim task=(\d+) worker=1 priority=(\w+) order=(\d+)$", run.stderr, re.M)
        self.assertCountEqual(claims, [("1", "Low", "1"), ("2", "Low", "2"), ("3", "High", "3")])
        self.assertIn("job-pool workers=1 dispatched=3 peak-active=1", run.stderr)
        trace = [line for line in run.stderr.splitlines() if not line.startswith(("job-sample ", "job-claim ", "job-pool "))]
        self.assertEqual(trace, reference.stderr.splitlines())

    def test_native_cpu_pool_worker_preferences_validate_profiles_and_reject_uncovered_jobs(self):
        self.src.write_text("module grades; fn one() -> i32 { 1 }\nasync fn main() { io::println(1);\n"
                            "    task::scope(async |s| { s.spawn_parallel(one()); }).await; }")
        self.build()
        for order in ("", ",Low", "High,", "normal", "High,High", "High, Low", "Critical"):
            run = self.run_command(self.bin, "--job-worker-order", order)
            self.assertEqual((run.returncode, run.stdout), (2, ""), order)
            self.assertIn("--job-worker-order", run.stderr)
        for flags in (["--job-workers", "0", "--job-worker-order", "Normal"],
                      ["--job-worker-order", "Normal", "--job-workers", "2"],
                      ["--job-worker-order", "Normal"] * 65):
            run = self.run_command(self.bin, *flags)
            self.assertEqual((run.returncode, run.stdout), (2, ""), run.stderr)
        partial = self.run_command(self.bin, "--job-worker-order", "High,Low")
        self.assertEqual((partial.returncode, partial.stdout), (1, "1\n"), partial.stderr)
        self.assertRegex(partial.stderr, r":3:\d+: \[E_RUNTIME\] no native worker accepts CPU job priority Normal\n$")
        ok = self.run_command(self.bin, "--job-worker-order", "Normal")
        self.assertEqual((ok.returncode, ok.stdout, ok.stderr), (0, "1\n", ""))
        last = self.run_command(self.bin, "--job-stats", *(["--job-worker-order", "High"] * 63),
                                "--job-worker-order", "Normal")
        self.assertEqual((last.returncode, last.stdout), (0, "1\n"), last.stderr)
        self.assertIn("job-claim task=1 worker=64 priority=Normal order=1", last.stderr)
        self.build("--trace-mir")
        hits = self.run_command(self.bin, "--job-worker-order", "Normal")
        self.assertEqual((hits.returncode, hits.stdout), (2, ""))
        self.assertIn("MIR hit traces require the reference executor", hits.stderr)

    def test_native_cpu_pool_windowed_stream_bounds_uncollected_results(self):
        self.src.write_bytes((ROOT / "examples/windowed_jobs.sal").read_bytes())
        self.build("--trace-tasks")
        samples = [("batch|가", 3), ("urgent|", 0), ("normal|abcde", 5), ("urgent|xy", 2)]
        for n in (0, 7, 8, 9, 519):
            with self.subTest(records=n):
                batch = [samples[i % len(samples)] for i in range(n)]
                data = "\r\n".join(record for record, _ in batch)
                expected = "".join(f"{size}\n" for _, size in batch)
                ast = self.run_command(SALUS, "run", "--trace-tasks", self.src, input=data)
                self.assertEqual((ast.returncode, ast.stdout), (0, expected), ast.stderr)
                events = re.findall(r"^task=0 (spawn-job|collect) child=(\d+)$", ast.stderr, re.M)
                submitted = collected = peak = 0
                for op, child in events:
                    if op == "spawn-job":
                        submitted += 1
                        self.assertEqual(int(child), submitted)
                        peak = max(peak, submitted - collected)
                    else:
                        collected += 1
                        self.assertLessEqual(collected, submitted)
                        self.assertEqual(int(child), collected)
                self.assertEqual((submitted, collected, peak), (n, n, min(n, 8)))
                commands = ([SALUS, "run", "--engine", "mir", "--trace-tasks", self.src],
                            [self.bin, "--job-workers", "0"], [self.bin, "--job-workers", "4"],
                            [self.bin, "--job-worker-order", "High,Normal", "--job-worker-order", "Low,Normal"])
                for cmd in commands:
                    run = self.run_command(*cmd, input=data)
                    self.assertEqual((run.returncode, run.stdout, run.stderr), (0, expected, ast.stderr))

    def test_native_cpu_pool_windowed_stream_emits_while_input_remains_open(self):
        self.src.write_bytes((ROOT / "examples/windowed_jobs.sal").read_bytes())
        self.build()
        commands = ([SALUS, "run", self.src], [SALUS, "run", "--engine", "mir", self.src],
                    [self.bin, "--job-worker-order", "High,Normal", "--job-worker-order", "Low,Normal"])
        for cmd in commands:
            with self.subTest(command=cmd), subprocess.Popen(cmd, cwd=self.dir, bufsize=0, stdin=subprocess.PIPE,
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
                try:
                    child.stdin.write(b"batch|hello\nurgent|ab\n" * 4)
                    child.stdin.flush()
                    with selectors.DefaultSelector() as selector:
                        selector.register(child.stdout, selectors.EVENT_READ)
                        self.assertTrue(selector.select(timeout=8), "first full window waited for EOF")
                    first = child.stdout.read(1)
                    self.assertEqual(first, b"5")
                    tail, errors = child.communicate(input=b"normal|z", timeout=8)
                    self.assertEqual((child.returncode, first + tail, errors), (0, b"5\n2\n" * 4 + b"1\n", b""))
                finally:
                    if child.poll() is None:
                        child.kill()

    def test_native_cpu_pool_windowed_stream_reuses_capture_budget(self):
        self.src.write_bytes((ROOT / "examples/windowed_jobs.sal").read_bytes())
        self.build()
        # 전체 스트림은 64 MiB 네이티브 캡처 한도를 넘는다. 레코드 여덟 개는
        # 충분히 들어가므로 이후 윈도는 해제된 캡처를 재사용해야 한다.
        payload = b"x" * (272 * 1024)
        count = 257
        data = self.dir / "stream.txt"
        with data.open("wb") as stream:
            for _ in range(count):
                stream.write(b"normal|" + payload + b"\n")
        expected = f"{len(payload)}\n" * count
        for flags in (["--job-workers", "2"], ["--job-worker-order", "High,Normal", "--job-worker-order", "Low,Normal"]):
            with data.open("rb") as stream:
                run = self.run_command(self.bin, *flags, "--job-stats", stdin=stream)
            self.assertEqual((run.returncode, run.stdout), (0, expected), run.stderr)
            summary = re.search(r"^job-pool workers=2 dispatched=257 .*peak-capture-bytes=(\d+)$", run.stderr, re.M)
            self.assertIsNotNone(summary, run.stderr)
            self.assertLess(int(summary[1]), 64 * 1024 * 1024)
            self.assertGreaterEqual(int(summary[1]), len(payload))

    def test_native_cpu_pool_capture_lifetimes_and_resource_limits(self):
        source = '''module capture;
fn score(rows: [[str; 2]; 2]) -> i32 {
    let row = rows[0];
    let text = row[0];
    text::byte_len(text)
}
async fn main() {
    let shared = io::read_line();
    let tiles = [[shared; 2]; 2];
    task::scope(async |outer| {
        var n: i32 = 0;
        while n < 256 { outer.spawn_parallel(score(tiles)); n += 1; }
        EXTRA
        var i: i32 = 0;
        while i < 256 {
            let count = outer.join_next().await;
            assert(count == text::byte_len(shared));
            i += 1;
        }
    }).await;
    io::println("done");
}'''
        self.src.write_text(source.replace("EXTRA", ""))
        self.build()
        text = "immutable" * 100
        for flags in (["--job-workers", "1"], ["--job-workers", "4"],
                      ["--job-worker-order", "Low,Normal"] * 4):
            run = self.run_command(self.bin, *flags, input=text + "\n")
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "done\n", ""))
        # 반복된 배열은 물리 셀을 하나만 가진다. 공유 텍스트는 캡처마다 한 번만 계산된다.
        profiles = (["--job-workers", "2"], ["--job-worker-order", "High,Normal", "--job-worker-order", "Low,Normal"])
        for flags in profiles:
            big = self.run_command(self.bin, *flags, input="x" * (320 * 1024) + "\n")
            self.assertEqual((big.returncode, big.stdout), (1, ""))
            self.assertRegex(big.stderr, r"\[E_RUNTIME\] native CPU pool capture limit of 64 MiB exceeded\n$")
        nested = "task::scope(async |inner| { inner.spawn_parallel(score(tiles)); }).await;"
        self.src.write_text(source.replace("EXTRA", nested))
        self.build()
        for flags in profiles:
            full = self.run_command(self.bin, *flags, input="a\n")
            self.assertEqual((full.returncode, full.stdout), (1, ""))
            self.assertRegex(full.stderr, r"\[E_RUNTIME\] native CPU pool limit of 256 pending or running jobs\n$")
        reference = self.run_command(self.bin, "--job-workers", "0", input="a\n")
        self.assertEqual((reference.returncode, reference.stdout, reference.stderr), (0, "done\n", ""))
        # 외부 결과 하나를 수집하면 중첩 제출을 위한 자리가 생긴다. 두 스코프 모두
        # 정확히 자기 결과만 소비하고 이후 정상적으로 닫혀야 한다.
        nested = """let first = outer.join_next().await; assert(first == text::byte_len(shared));
        task::scope(async |inner| {
            inner.spawn_parallel(score([["inner"; 2]; 2]));
            let result = inner.join_next().await; assert(result == 5);
        }).await;"""
        self.src.write_text(source.replace("EXTRA", nested).replace("while i < 256", "while i < 255"))
        self.build()
        for flags in profiles:
            run = self.run_command(self.bin, *flags, input="a\n")
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "done\n", ""))

    def test_native_cpu_pool_delivers_the_first_dispatched_panic_and_unwinds(self):
        source = GUARDS + '''
fn first(n: i32) -> i32 { 7 / n }
fn second(n: i32) -> i32 { assert(n != 0); 0 }
async fn main() {
    let parent = make("parent");
    task::scope(async |s| {
        s.spawn_parallel(second(0), task::Priority::Low);
        s.spawn_parallel(first(0), task::Priority::High);
        s.spawn_parallel(second(0), task::Priority::High);
    }).await;
}'''
        self.src.write_text(source)
        self.build()
        expected = self.run_command(SALUS, "run", self.src)
        self.assertEqual((expected.returncode, expected.stdout), (1, ""))
        self.assertRegex(expected.stderr, r"^audit:parent\n[^\n]+\[E_RUNTIME\] i32 division by zero\n$")
        for workers in ("0", "1", "2", "4"):
            run = self.run_command(self.bin, "--job-workers", workers)
            self.assertEqual((run.returncode, run.stdout, run.stderr),
                             (expected.returncode, expected.stdout, expected.stderr))

    def test_native_cpu_pool_panic_preserves_parent_and_sibling_effects(self):
        self.src.write_text(GUARDS + '''
fn bad(n: i32) -> i32 { 1 / n }
async fn report() { io::println("sibling"); }
async fn main() {
    let guard = make("parent");
    task::scope(async |s| {
        s.spawn(report());
        s.spawn_parallel(bad(0));
        io::println("after dispatch");
    }).await;
}''')
        self.build("--trace-tasks")
        for order, stdout in (("sender-first", "sibling\n"), ("receiver-first", "after dispatch\nsibling\n")):
            reference = self.run_command(SALUS, "run", "--trace-tasks", "--schedule", order, self.src)
            self.assertEqual((reference.returncode, reference.stdout), (1, stdout), reference.stderr)
            self.assertIn("i32 division by zero", reference.stderr)
            self.assertIn("audit:parent", reference.stderr)
            for workers in ("1", "2", "4"):
                pooled = self.run_command(self.bin, "--schedule", order, "--job-workers", workers)
                self.assertEqual((pooled.returncode, pooled.stdout, pooled.stderr), (1, stdout, reference.stderr))

    def test_native_cpu_pool_discards_later_infinite_and_double_panicking_jobs(self):
        functions = '''module discard;
struct Bomb { ~Bomb() { assert(false); } }
fn explode(ok: bool) -> i32 { let guard = Bomb {}; assert(ok); 0 }
fn delayed(n: i32) -> i32 { var i: i32 = 0; while i < 50000 { i += 1; } i / n }
fn loop_forever(n: i32) -> i32 { var i = n; while i == 0 { i = n; } i }
fn spin(n: i32) -> i32 { loop_forever(n) }
fn branch(n: i32) -> i32 { if n <= 0 { 0 } else { branch(n - 1) + branch(n - 1) } }
fn bomb(ok: bool) -> i32 { explode(ok) }
'''
        def program(body):
            return functions + "async fn main() { task::scope(async |s| { " + body + " }).await; }"
        later = 's.spawn_parallel(branch(48)); s.spawn_parallel(spin(0)); s.spawn_parallel(bomb(false));'
        self.src.write_text(program('s.spawn_parallel(delayed(0), task::Priority::High); ' + later))
        self.build()
        reference = self.run_command(SALUS, "run", self.src)
        self.assertEqual((reference.returncode, reference.stdout), (1, ""), reference.stderr)
        self.assertIn("i32 division by zero", reference.stderr)
        for workers in ("1", "2", "4"):
            pooled = self.run_command(self.bin, "--job-workers", workers, timeout=6)
            self.assertEqual((pooled.returncode, pooled.stdout, pooled.stderr), (1, "", reference.stderr))
        # 무한 재귀나 지수적 재귀를 하는 Normal이 대기 중인 High를 처리할 자격이 있는
        # 유일한 워커를 점유할 수 있다. 그래도 원래 패닉을 전달해야 한다.
        for flags in (["--job-worker-order", "Normal,High"],
                      ["--job-worker-order", "Normal,High", "--job-worker-order", "Normal"]):
            pooled = self.run_command(self.bin, *flags, timeout=6)
            self.assertEqual((pooled.returncode, pooled.stdout, pooled.stderr), (1, "", reference.stderr))
        # 순서가 지정된 작업을 고르면 이중 패닉을 실제 발생 지점에서 관찰할 수 있다.
        self.src.write_text(program('s.spawn_parallel(bomb(false));'))
        self.build()
        for path, status, message in (("v1.1/2", 1, "double panic while unwinding"),
                                      ("v1.1/2.0/2", 2, "before consuming the whole prefix")):
            reference = self.run_command(self.bin, "--job-workers", "0", "--schedule-path", path)
            self.assertEqual((reference.returncode, reference.stdout), (status, ""), reference.stderr)
            self.assertIn(message, reference.stderr)
            pooled = self.run_command(self.bin, "--job-workers", "4", "--schedule-path", path)
            self.assertEqual((pooled.returncode, pooled.stdout, pooled.stderr), (status, "", reference.stderr))
            routed = self.run_command(self.bin, "--job-worker-order", "Normal", "--schedule-path", path)
            self.assertEqual((routed.returncode, routed.stdout, routed.stderr), (status, "", reference.stderr))

    def test_cpu_job_priority_aging_fifo_and_ordered_results(self):
        source = '''module jobs;
fn identity(n: i32) -> i32 { n }
fn choose(urgent: bool) -> task::Priority {
    if urgent { task::Priority::High } else { task::Priority::Low }
}
fn rank(p: task::Priority) -> i32 {
    match p { task::Priority::Low => 0, task::Priority::Normal => 1, task::Priority::High => 2 }
}
async fn main() {
    task::scope(async |s| {
        s.spawn_parallel(identity(0), choose(false));
        s.spawn_parallel(identity(1));
        var n: i32 = 2;
        while n < 22 {
            s.spawn_parallel(identity(n), choose(true));
            n += 1;
        }
        var expected: i32 = 0;
        while expected < 22 {
            let actual = s.join_next().await;
            assert(actual == expected);
            expected += 1;
        }
        io::println(rank(choose(false)) + rank(choose(true)));
    }).await;
}'''
        self.src.write_text(source)
        self.build("--trace-tasks")
        # 앞선 Low 작업은 다른 작업이 16번 시작된 뒤 High가 된다. Normal 작업도
        # 마찬가지로 여덟 번 뒤 High로 경쟁한다. High 작업은 제출 순서를 따른다.
        starts = [(i, "High") for i in range(3, 11)] + [(2, "Normal")]
        starts += [(i, "High") for i in range(11, 18)] + [(1, "Low")]
        starts += [(i, "High") for i in range(18, 23)]
        expected = [f"task={n} job-start priority={level}" for n, level in starts]
        commands = ([SALUS, "run", "--trace-tasks", self.src],
                    [SALUS, "run", "--engine", "mir", "--trace-tasks", self.src], [self.bin],
                    [self.bin, "--job-worker-order", "Low,Normal,High"])
        for cmd in commands:
            run = self.run_command(*cmd)
            self.assertEqual((run.returncode, run.stdout), (0, "2\n"), run.stderr)
            self.assertEqual([line for line in run.stderr.splitlines() if " job-start " in line], expected)

    def test_cpu_jobs_share_the_scope_with_channels_and_keep_result_queues_local(self):
        sample = (ROOT / "examples/cpu_jobs.sal").read_text()
        for schedule in ("receiver-first", "sender-first", "load-first"):
            self.check_effects(sample, ["tiles 10, 100, adjusted 115"], schedule=schedule)
        nested = '''module jobs;
fn bytes(texts: [str; 2]) -> i32 { text::byte_len(texts[0]) }
fn argument(n: i32) -> str { trace::audit(f"{n}"); f"value {n}" }
async fn main() {
    task::scope(async |outer| {
        outer.spawn_parallel(bytes([argument(1), argument(2)]));
        task::scope(async |inner| {
            inner.spawn_parallel(bytes(["x"; 2]));
            let n = inner.join_next().await;
            io::println(n);
        }).await;
        io::println(outer.join_next().await);
    }).await;
}'''
        self.check_effects(nested, ["audit:1", "audit:2", "1", "7"])

    def test_cpu_jobs_report_empty_overflow_and_uncollected_panic(self):
        source = GUARDS + '''
fn identity(n: i32) -> i32 { n }
fn divide(n: i32) -> i32 { 10 / n }
async fn main() {
    let g = make("caller");
    task::scope(async |s| { BODY }).await;
}'''
        self.check_effects(source.replace("BODY", "let empty = s.join_next().await;"), ["audit:caller"],
                           ("join_next", "no CPU job to collect in this scope"))
        fill = """var n: i32 = 0; while n < 256 { s.spawn_parallel(identity(n)); n += 1; }"""
        self.check_effects(source.replace("BODY", fill + " s.spawn_parallel(identity(999));"), ["audit:caller"],
                           ("spawn_parallel(identity(999))", "CPU job limit of 256 uncollected results in this scope"))
        self.check_effects(source.replace("BODY", fill + " let first = s.join_next().await; s.spawn_parallel(identity(first));"),
                           ["audit:caller"])
        self.check_effects(source.replace("BODY", "s.spawn_parallel(divide(0));"), ["audit:caller"],
                           ("/ n", "i32 division by zero"))

    def test_job_timeout_releases_parent_and_preserves_outer_job(self):
        source = GUARDS + '''
fn id(n: i32) -> i32 { n }
async fn main() {
    task::scope(async |outer| {
        outer.spawn_parallel(id(8));
        let ok = task::timeout_at(2, async |inner| {
            let guard = make("inner");
            inner.spawn_parallel(id(5));
            time::sleep_until(4).await;
            io::println("too late");
        }).await;
        io::println(ok);
        io::println(outer.join_next().await);
    }).await;
}'''
        self.check_effects(source, ["audit:inner", "false", "8"])
        self.build()
        for flags in (["--job-workers", "1"], ["--job-workers", "4"],
                      ["--job-worker-order", "Low,High,Normal"]):
            run = self.run_command(self.bin, *flags)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "false\n8\n", "audit:inner\n"))

    def test_channel_backpressure_fifo_and_nested_await_preserve_owners(self):
        source = GUARDS + '''
fn argument(n: i32) -> i32 { trace::audit("arg"); n }
async fn put(ch: Channel<i32>, n: i32) { ch.send(n).await; }
async fn add(ch: Channel<i32>, g: Guard) -> i32 {
    let n: i32 = 10;
    n + ch.recv().await
}
async fn main() {
    let ch = channel::bounded(1);
    ch.send(0).await;
    task::scope(async |s| {
        s.spawn(put(ch, argument(9))); s.spawn(put(ch, argument(8)));
        task::scope(async |inner| {
            io::println(add(ch, make("call")).await);
            io::println(ch.recv().await); io::println(ch.recv().await);
        }).await;
    }).await;
}'''
        for order in ("sender-first", "receiver-first"):
            with self.subTest(order=order):
                trace = self.check_effects(source, ["audit:arg", "audit:arg", "audit:call", "10", "9", "8"],
                                           schedule=order)
                self.assertEqual(trace.count("hit task.send 6:45"), 2)
                if order == "sender-first":
                    self.assertEqual(trace.count("hit task.await-suspend 6:45"), 2)

    def test_channel_panics_unwind_started_tasks_and_discard_queued_work(self):
        for n in (0, -3):
            self.check_effects(f"module ch; fn main() {{ let c = channel::bounded({n}); }}", [],
                               ("channel::bounded", "channel capacity must be positive"))
        deadlock = GUARDS + '''
async fn main() {
    let g = make("main"); let ch = channel::bounded(2);
    ch.recv().await;
}'''
        self.check_effects(deadlock, ["audit:main"], ("recv()", "task deadlock: task 0 blocked on receive (1 task(s) blocked)"))
        source = GUARDS + '''
async fn wait(ch: Channel<i32>) { let g = make("waiting"); ch.recv().await; }
async fn fail() { assert(false); }
async fn late() { io::println("late"); }
async fn main() {
    let ch = channel::bounded(2); let g = make("parent");
    task::scope(async |s| {
        s.spawn(wait(ch)); s.spawn(fail()); s.spawn(late());
        ch.recv().await;
    }).await;
}'''
        for order in ("sender-first", "receiver-first"):
            self.check_effects(source, ["audit:parent", "audit:waiting"], ("assert(false)", "assertion failed"), order)
        bomb = GUARDS + '''
struct Bomb { ~Bomb() { trace::audit("secondary"); assert(false); } }
async fn first(ch: Channel<i32>) { let b = Bomb {}; ch.recv().await; }
async fn second(ch: Channel<i32>) { let g = make("after-halt"); ch.recv().await; }
async fn fail() { assert(false); }
async fn main() {
    let ch = channel::bounded(1);
    task::scope(async |s| { s.spawn(first(ch)); s.spawn(second(ch)); s.spawn(fail()); }).await;
}'''
        for order in ("sender-first", "receiver-first"):
            self.check_effects(bomb, ["audit:secondary"], ("assert(false); } }", "double panic while unwinding: assertion failed"), order)

    def test_task_capture_lifetime_on_join_and_abort(self):
        source = '''module captures;
async fn worker(gate: Channel<i32>, rows: [[str; 2]; 2], flag: bool, dose: f64[mg], n: i32) {
    let row = rows[1];
    let value = gate.recv().await;
    assert(row[0] == "child"); assert(flag); assert(dose == 3[mg]); assert(n == value);
}
async fn main() -> i32 {
    let ch = channel::bounded(2);
    task::scope(async |s| {
        { let row = ["child", "k"]; s.spawn(worker(ch, [row; 2], true, 3[mg], 7)); }
        BODY
    }).await;
    19
}'''
        for body in ("ch.send(7).await;", "assert(false);"):
            with self.subTest(body=body):
                program = source.replace("BODY", body)
                diagnostic = None if body.startswith("ch.") else f"{self.src}:11:9: [E_RUNTIME] assertion failed"
                self.compare(program, "", "i32:19", diagnostic)
                self.check_native_lifetime(diagnostic, tasks=True)
                if diagnostic:
                    # 같은 중단이 이제 캡처한 배열과 함께 대기 중인 시작된 자식을 언와인딩한다.
                    self.check_native_lifetime(diagnostic, tasks=True, schedule="sender-first")

    def test_measurement_rejects_same_output_from_wrong_channel_schedule_or_site(self):
        _, points, cases = measure.audit.load_plan(measure.HERE / "plan.json")
        case = cases["channel-ready"]
        for before, after in (("i32 %argc, ptr %argv, ptr @", "i32 1, ptr null, ptr @"),
                              ("i32 11, i32 27", "i32 11, i32 28")):
            with self.subTest(before=before), self.mutate_native_ir(before, after):
                row = measure.measure_case(case, measure.source_for(case), SALUS, self.dir, points)
                self.assertEqual(row["engines"]["native"]["effects"], ["stdout:7"])
                self.assertEqual(row["engines"]["native"]["outcome"], {"return": "unit"})
                self.assertIn("MIR and native execution records differ", row["failures"])
                self.assertTrue(any("channel poll, wake" in e for e in row["failures"]))

    def test_timeout_cleans_partial_construction_and_skips_cancelled_postconditions(self):
        source = GUARDS + '''
struct Pair { first: Guard; second: Guard; ~Pair() { trace::audit("pair"); } }
async fn delayed(g: Guard) -> Guard post(r: false) {
    let frame = make("frame");
    time::sleep_until(9).await;
    g
}
async fn main() {
    let outer = make("outer");
    let ok = task::timeout_at(2, async |s| {
        let body = make("body");
        let pair = Pair { first: make("first"), second: delayed(make("arg")).await };
        io::println("late");
    }).await;
    io::println(ok); io::println(outer.label);
}'''
        trace = self.check_effects(source, ["audit:frame", "audit:arg", "audit:first", "audit:body",
                                            "false", "outer", "audit:outer"])
        self.assertEqual(sum(line.startswith("hit mir.drop.normal ") for line in trace), 5)
        self.assertFalse(any(line.startswith(("hit mir.drop.unwind", "hit panic.")) for line in trace))

    def test_cancel_cleanup_can_raise_the_first_or_second_panic(self):
        source = GUARDS + '''
struct Bomb { label: str; ~Bomb() { trace::audit(self.label); assert(false); } }
async fn child() {
    let older = OLDER;
    let newer = Bomb { label: "newer" };
    time::sleep_until(7).await;
}
async fn main() {
    let ok = task::timeout_at(3, async |s| { s.spawn(child()); }).await;
    io::println(ok);
}'''
        for older, diagnostic in [('make("older")', "assertion failed"),
                                  ('Bomb { label: "older" }', "double panic while unwinding: assertion failed")]:
            with self.subTest(older=older):
                self.check_effects(source.replace("OLDER", older), ["audit:newer", "audit:older"],
                                   ("assert(false)", diagnostic))

    def test_equal_deadline_preempts_sleep_and_spares_outer_sibling(self):
        source = GUARDS + '''
async fn peer() { time::sleep_until(5).await; io::println("peer"); }
async fn main() {
    let outer = task::timeout_at(8, async |s| {
        let inner = task::timeout_at(3, async |t| {
            s.spawn(peer());
            let guard = make("inline");
            let nested = task::timeout_at(3, async |u| { time::sleep_until(3).await; }).await;
            io::println(nested);
        }).await;
        io::println(inner); io::println(time::now());
    }).await;
    io::println(outer); io::println(time::now());
}'''
        for order in ("sender-first", "deadline-first"):
            self.check_effects(source, ["audit:inline", "false", "3", "peer", "true", "5"], schedule=order)

    def test_clock_and_atomic_handles_survive_cancelled_cleanup(self):
        self.compare("module sync; fn now() -> i32 { time::now() } fn main() -> i32 { now() }", "", "i32:0")
        source = '''module handles;
fn observe(c: AtomicI32) { c.store(17); trace::audit("released"); }
struct Set { cell: AtomicI32; ~Set() { observe(self.cell); } }
async fn main() {
    let cell = AtomicI32::new(3);
    let both = [cell.clone(), AtomicI32::new(5)];
    let ok = task::timeout_at(2, async |s| {
        let g = Set { cell: both[0] };
        time::sleep_until(9).await;
    }).await;
    io::println(ok); io::println(cell.load()); io::println(both[1].load()); io::println(time::now());
}'''
        self.check_effects(source, ["audit:released", "false", "17", "5", "2"])

    def test_timed_call_releases_owned_and_shared_slots_in_repeated_native_runs(self):
        source = '''module lifetime;
struct Owner { names: [str; 2]; }
async fn blocked(a: [[str; 2]; 2], g: Owner) -> [str; 2] post(r: false) {
    let b = a[1];
    time::sleep_until(6).await;
    b
}
async fn main() {
    let names = ["held", "peer"];
    let cell = AtomicI32::new(0);
    let ok = task::timeout_at(2, async |s| {
        let got = blocked([names; 2], Owner { names: names }).await;
        cell.store(9);
    }).await;
    let observed = cell.load();
    assert(!ok); assert(observed == 0); assert(names[0] == "held");
}'''
        self.compare(source, "", "unit")
        self.check_native_lifetime(tasks=True)

    def test_measured_deadline_and_atomic_values_reject_independent_mutations(self):
        _, points, cases = measure.audit.load_plan(measure.HERE / "plan.json")
        earlier = '''
define internal void @early_sleep(ptr %cx, i32 %tick, i32 %file, i32 %row, i32 %col) {
  %early = sub i32 %tick, 1
  call void @salus_coro_req_sleep(ptr %cx, i32 %early, i32 %file, i32 %row, i32 %col)
  ret void
}
'''
        case = cases["timeout-cancel"]
        with self.mutate_native_ir("call void @salus_coro_req_sleep(", "call void @early_sleep(", earlier):
            row = measure.measure_case(case, measure.source_for(case), SALUS, self.dir, points)
            self.assertEqual(row["engines"]["native"]["effects"], case["effects"])
            self.assertEqual(row["engines"]["native"]["outcome"], case["outcome"])
            self.assertTrue(any("final wake" in e for e in row["failures"]))
        wrong_read = '''
define internal i32 @wrong_read(ptr %cx) {
  %actual = call i32 @salus_coro_take_reply(ptr %cx)
  ret i32 1
}
'''
        case = cases["atomic-after"]
        with self.mutate_native_ir("call i32 @salus_coro_take_reply(", "call i32 @wrong_read(", wrong_read):
            row = measure.measure_case(case, measure.source_for(case), SALUS, self.dir, points)
            self.assertEqual(row["engines"]["native"]["schedule"], "load-first")
            self.assertEqual(row["engines"]["native"]["outcome"], {"return": "i32:1"})
            self.assertTrue(any("native outcome" in e for e in row["failures"]))

    def test_guard_moves_borrows_and_reverse_declaration_order(self):
        self.check_effects((ROOT / "examples/guards.sal").read_text(),
                           ["first", "audit:first", "audit:second", "done"])
        self.check_effects(GUARDS + '''
struct Pair { first: Guard; second: Guard; }
struct Pack { a: Guard; b: Guard; labels: [str; 2]; ~Pack() { trace::audit(self.labels[1]); } }
fn pick(g: Guard, early: bool) -> Guard post(r: r.label == "keep") {
    { let local = make("local"); if early { return g; } }
    g
}
fn main() {
    let p = Pair { second: make("second"), first: pick(make("keep"), true) };
    let moved = p.first; io::println(p.second.label);
    { let q = Pack { b: make("B"), labels: ["x", "pack"], a: make("A") }; }
    let pair = [make("left"), make("right")]; io::println(pair[1].label);
    let empty = [make("zero"); 0]; io::println(empty.len());
}''', ["audit:local", "second", "audit:pack", "audit:B", "audit:A", "right", "audit:zero", "0",
       "audit:right", "audit:left", "audit:keep", "audit:second"])

    def test_partial_initialization_call_arguments_and_pending_returns_unwind(self):
        cases = [
            ('''struct Trio { a: Guard; b: Guard; c: Guard; ~Trio() { trace::audit("complete"); } }
fn stop() -> Guard { assert(false); make("late") }
fn main() { let outer = make("outer"); let t = Trio { b: make("b"), a: make("a"), c: stop() }; }''',
             ["audit:a", "audit:b", "audit:outer"], ("assert(false)", "assertion failed")),
            ('''fn consume(g: Guard, i: i32) {}
fn main() { let older = make("older"); consume(make("arg"), 1 / 0); }''',
             ["audit:arg", "audit:older"], ("/ 0", "i32 division by zero")),
            ('''fn check(g: Guard) pre(false) {}
fn main() { check(make("parameter")); }''', ["audit:parameter"], ("pre(false)", "precondition failed in `check`")),
            ('''fn give(g: Guard) -> Guard post(r: false) { let l = make("local"); return make("result"); }
fn main() { give(make("input")); }''', ["audit:local", "audit:input", "audit:result"],
             ("post(r:", "postcondition failed in `give`")),
        ]
        for body, effects, panic in cases:
            with self.subTest(panic=panic):
                self.check_effects(GUARDS + body, effects, panic)

    def test_panicking_destructor_finishes_children_and_a_second_panic_stops_cleanup(self):
        decl = GUARDS + '''struct Bomb { child: Guard; ~Bomb() { trace::audit("bomb"); assert(false); } }
fn main() { let outer = make("outer"); let bad = Bomb { child: make("child") }; '''
        trace = self.check_effects(decl + "}", ["audit:bomb", "audit:child", "audit:outer"],
                                   ("assert(false)", "assertion failed"))
        self.assertEqual([h.split()[1] for h in trace if h.startswith("hit mir.drop.")],
                         ["mir.drop.normal", "mir.drop.unwind", "mir.drop.unwind"])
        self.check_effects(decl + "assert(1 == 0); }", ["audit:bomb"],
                           ("assert(false)", "double panic while unwinding: assertion failed"))

    def test_nested_contracts_and_recursive_await_resume_at_the_parked_receive(self):
        source = '''module nested;
fn positive(n: i32) -> bool pre(n >= 0) { n > 0 }
fn checked(n: i32) -> i32 pre(positive(n)) post(r: positive(r)) { n }
async fn send(ch: Channel<i32>) { ch.send(checked(7)).await; }
async fn receive(ch: Channel<i32>, depth: i32) -> i32 {
    if depth == 0 { ch.recv().await } else { receive(ch, depth - 1).await }
}
async fn main() {
    let ch = channel::bounded(1);
    task::scope(async |s| {
        s.spawn(send(ch));
        io::println(checked(receive(ch, 32).await));
    }).await;
}'''
        trace = self.check_effects(source, ["7"], schedule="receiver-first")
        self.assertTrue(any(line.startswith("hit task.await-suspend 6:") for line in trace))

    def test_recursion_limit_retains_the_argument_and_allows_cleanup_calls(self):
        source = '''module depth;
fn note(s: str) { trace::audit(s); }
struct Guard { label: str; ~Guard() { note(self.label); } }
fn consume(g: Guard) -> i32 { 1 }
fn go(n: i32) -> i32 {
    if n == 0 { let last = Guard { label: "limit" }; consume(last) } else { go(n - 1) }
}
fn main() { io::println(go(254)); }'''
        self.check_effects(source, ["audit:limit"],
                           ("consume(last)", "recursion limit of 256 nested calls exceeded in `consume`"),
                           native_env={"SALUS_CALL_LIMIT": "256"})
        deep_source = source.replace("go(254)", "go(1000)")
        self.src.write_text(deep_source, encoding="utf-8")
        self.build()
        deep_run = self.run_command(self.bin)
        self.assertEqual((deep_run.returncode, deep_run.stdout, deep_run.stderr), (0, "1\n", "audit:limit\n"))

    def test_array_units_conversions_and_protected_elements(self):
        self.compare((ROOT / "examples/arrays.sal").read_text(), "5 mg\n9 mg\n", "unit")
        self.compare('''module quantities;
fn ratio(a: [f64[1]; 1]) -> [f64[1]; 1] { a }
fn main() {
    let n: i32 = 250;
    let doses = [n as f64[mg], 750[mg]];
    io::println(doses[0] as f64[g]);
    io::println((doses[0] + doses[1]) as f64[g]);
    io::println(ratio([0.25[1]])[0] as f64[%]);
    let protected = [[Phi::new("PRIVATE-SENTINEL")], [Phi::new("PRIVATE-SENTINEL")]];
    let value: Phi<str> = protected[1][0].clone();
    let empty: [PatientId; 0] = [];
    io::println(protected.len() + empty.len());
}''', "0.25 g\n1 g\n25 %\n2\n", "unit")
        line = '    io::println([1e308[kg]][0] as f64[mg]);'
        source = 'module overflow; fn main() {\n' + line + '\n}'
        self.compare(source, "", None, f"{self.src}:2:{line.index('as ') + 1}: [E_RUNTIME] "
                     "numeric overflow: the unit conversion result is not a finite f64")

    def test_interpolation_formats_checked_values_and_preserves_raw_bytes(self):
        self.compare((ROOT / "examples/hello.sal").read_text(encoding="utf-8"), "안녕, Salus!\n", "unit")
        source = '''module rendered;
fn describe(n: i32, v: f64[mg], text: str) -> str {
    let p = Point3::<Ras>::new(2[mm], -3[mm], 0[mm]);
    let flip = Affine::<Ras,Lps>::flip_xy();
    f"{{{n}}}|{v as f64[g]}|{true}|{false}|{p}|{flip}|{f"안녕 {text}"}"
}
fn main() {
    let message = describe(-2, 125[mg], "a\0b");
    io::println(message);
    io::println(f"");
    io::println(f"{message}" == message);
    io::println(f"{2.5} {25[%]} {1[cm] as f64[mm]}");
    trace::audit(f"event:{message}");
}'''
        message = "{-2}|0.125 g|true|false|Point3<Ras>(2 mm, -3 mm, 0 mm)|Affine<Ras,Lps>::flip_xy|안녕 a\0b"
        self.check_effects(source, [message, "", "true", "2.5 25 % 10 mm",
                                    "audit:event:" + message.replace("\0", r"\u0000")])

    def test_interpolation_effects_stop_at_return_or_panic(self):
        source = '''module order;
fn mark(tag: str, n: i32) -> i32 { trace::audit(tag); n }
fn early() -> str {
    let msg = f"{mark("first", 1)}{if true { return f"early{7}"; } else { 0 }}{mark("late", 9)}";
    msg
}
fn main() {
    io::println(early());
    io::println(f"{{{mark("left", 1)}}}{mark("right", 2)}");
    let zero: i32 = 0;
    io::println(f"{mark("before", 3)}{4 / zero}{mark("unreached", 5)}");
}'''
        self.check_effects(source, ["audit:first", "early7", "audit:left", "audit:right", "{1}2", "audit:before"],
                           ("/ zero", "i32 division by zero"))

    def test_interpolation_resumes_a_hole_and_skips_later_holes_on_timeout(self):
        source = '''module suspended;
fn mark(tag: str) -> str { trace::audit(tag); f"text:{tag}" }
async fn slow(tick: i32) -> str {
    let text = f"held-{tick}";
    time::sleep_until(tick).await;
    trace::audit("resumed");
    text
}
async fn main() {
    io::println(f"first {slow(1).await}");
    let ok = task::timeout_at(3, async |s| {
        io::println(f"{mark("prefix")}|{slow(9).await}|{mark("late")}");
    }).await;
    io::println(ok);
}'''
        self.check_effects(source, ["audit:resumed", "first held-1", "audit:prefix", "false"])

    # 소유 구조체가 없어도 동적 문자열에는 해제할 메모리가 있다. 단언 패닉 뒤의 네이티브 수명 검사가 이 경로를 확인한다.
    def test_text_only_panic_releases_every_dynamic_string(self):
        source = '''module plain;
fn message(n: i32) -> str { f"longer than a short string {n}" }
fn main() {
    let text = message(41);
    assert(text == "longer than a short string 41");
    assert(false);
}'''
        panic = f"{self.src}:6:5: [E_RUNTIME] assertion failed"
        self.compare(source, "", "unit", panic)
        self.check_native_lifetime(panic)

    def test_formatted_strings_survive_returns_arrays_fields_and_unwinding(self):
        template = '''module storage;
struct Box { label: str; tags: [str; 2]; secret: Phi<str>;
    ~Box() { assert(self.label == self.tags[1]); }
}
fn parts(seed: str, n: i32) -> [str; 2] { ["first", f"{seed}-{n}"] }
fn choose(items: [str; 2]) -> str post (r: r == "tag-7") {
    if items[0] == "first" { items[1].clone() } else { "late" }
}
fn take(box: Box) -> str { box.label }
fn main() {
    let seed = f"ta{"g"}";
    let items = parts(seed, 7);
    let label = choose(items);
    let protected = Phi::new(f"private-{label}");
    let box = Box { tags: [label; 2], secret: protected, label: label };
    let aliases = [[box.label, box.tags[0]]; 2];
    let extracted = take(box);
    assert(aliases[1][1] == "tag-7"); assert(extracted == aliases[0][0]);
    assert(OUTCOME);
}'''
        for outcome in ("true", "false"):
            with self.subTest(outcome=outcome):
                source = template.replace("OUTCOME", outcome)
                panic = None
                if outcome == "false":
                    row = next(i for i, line in enumerate(source.splitlines(), 1) if "assert(false)" in line)
                    panic = f"{self.src}:{row}:5: [E_RUNTIME] assertion failed"
                self.compare(source, "", "unit", panic)
                self.check_native_lifetime(panic)

    def test_task_captures_formatted_strings_across_join_and_cancellation(self):
        source = '''module messages;
async fn reader(text: str, tags: [str; 2], tick: i32) {
    time::sleep_until(tick).await;
    assert(text == tags[1]); assert(text == "read-7");
}
async fn main() {
    let n: i32 = 7;
    task::scope(async |s| {
        { let msg = f"read-{n}"; s.spawn(reader(msg, [msg; 2], 2)); }
    }).await;
    let ok = task::timeout_at(4, async |s| {
        { let msg = f"cancel-{n}"; s.spawn(reader(msg, [msg; 2], 9)); }
    }).await;
    assert(!ok);
}'''
        self.compare(source, "", "unit")
        self.check_native_lifetime(tasks=True)

    def test_many_interpolation_holes_keep_all_bytes(self):
        values = [f"{i}=" + "{" + str(i) + "}" for i in range(512)]
        source = 'module wide; fn main() { io::println(f"' + "·".join(values) + '"); }'
        self.compare(source, "·".join(f"{i}={i}" for i in range(512)) + "\n", "unit")

    def test_literal_and_single_text_interpolation_need_no_format_runtime(self):
        self.compare('''module literals;
fn echo(s: str) -> str { f"{s}" }
fn main() { io::println(echo(f"{{hello}}")); io::println(f""); }
''', "{hello}\n\n", "unit")
        emitted = self.run_command(SALUS, "emit-llvm", self.src)
        self.assertEqual((emitted.returncode, emitted.stderr), (0, ""))
        for symbol in ("@salus_format_", "@salus_text_retain", "@salus_text_release"):
            self.assertNotIn(symbol, emitted.stdout)

    def test_starter_program_and_both_coordinate_transforms(self):
        self.compare((ROOT / "examples/prototype.sal").read_text(encoding="utf-8"), "1 g\n0 mm\naccepted\n", "unit")
        source = '''module coordinates;
fn axis(tag: str, n: f64[mm]) -> f64[mm] { trace::audit(tag); n }
fn transform() -> Affine<Ras,Lps> { trace::audit("map"); Affine::<Ras,Lps>::flip_xy() }
fn main() {
    let q = transform() * Point3::<Ras>::new(axis("x", 2.5[mm]), axis("y", -4[mm]), axis("z", 7[mm]));
    let inverse = Affine::<Lps,Ras>::flip_xy();
    let b = Point3::<Lps>::new(0.5[mm], 8[mm], 19[mm]);
    io::println(q);
    io::println(inverse);
    io::println(inverse * q.clone());
    io::println(q.distance(b));
}'''
        trace = self.check_effects(source, ["audit:map", "audit:x", "audit:y", "audit:z",
            "Point3<Lps>(-2.5 mm, 4 mm, 7 mm)", "Affine<Lps,Ras>::flip_xy", "Point3<Ras>(2.5 mm, -4 mm, 7 mm)",
            "13 mm"])
        self.assertEqual(sum(line.startswith("hit mir.arithmetic ") for line in trace), 3)

    def test_points_and_affines_survive_aggregate_returns_and_task_capture(self):
        source = '''module cells;
struct Pair { first: Point3<Lps>; last: Point3<Lps>; marker: i32; }
fn collect(a: Point3<Ras>, b: Point3<Ras>) -> [Point3<Ras>; 2] { [a, b] }
fn pair(points: [Point3<Ras>; 2], transform: Affine<Ras,Lps>, tag: i32) -> Pair {
    Pair { marker: tag, last: transform * points[1], first: transform * points[0] }
}
async fn report(p: Point3<Ras>, transform: Affine<Ras,Lps>, points: [Point3<Ras>; 2], tag: i32) {
    time::sleep_until(2).await;
    let v = pair(points, transform, tag);
    io::println(p); io::println(v.first); io::println(v.last); io::println(v.marker);
}
async fn main() {
    let a = Point3::<Ras>::new(1[cm] as f64[mm], 0[mm], 31[mm]);
    let b = Point3::<Ras>::new(-17[mm], 19[mm], -41[mm]);
    let points = collect(a, b);
    let transforms = [Affine::<Ras,Lps>::flip_xy(); 2];
    task::scope(async |s| { s.spawn(report(points[1], transforms[1], points, 73)); }).await;
}'''
        self.check_effects(source, ["Point3<Ras>(-17 mm, 19 mm, -41 mm)", "Point3<Lps>(-10 mm, 0 mm, 31 mm)",
                                    "Point3<Lps>(17 mm, -19 mm, -41 mm)", "73"])

    def test_distance_preserves_extreme_magnitudes_and_reports_overflow_before_cleanup(self):
        self.compare('''module magnitude;
fn main() {
    let zero = Point3::<Lps>::new(0[mm], 0[mm], 0[mm]);
    let large = Point3::<Lps>::new(1e300[mm], 0[mm], 0[mm]);
    let tiny = Point3::<Lps>::new(0[mm], 1e-300[mm], 0[mm]);
    io::println(zero.distance(large) == 1e300[mm]);
    io::println(tiny.distance(zero) == 1e-300[mm]);
    let subnormal = Point3::<Lps>::new(5e-324[mm], -1e-323[mm], 1.5e-323[mm]);
    io::println(subnormal);
    io::println(zero.distance(Point3::<Lps>::new(5e-324[mm], 0[mm], 0[mm])));
}''', "true\ntrue\nPoint3<Lps>(5e-324 mm, -1e-323 mm, 1.5e-323 mm)\n5e-324 mm\n", "unit")
        for coordinates in (("1e308", "0", "-1e308"), ("1.3e308", "1.3e308", "0")):
            with self.subTest(coordinates=coordinates):
                x, y, other = coordinates
                source = GUARDS + f'''
fn main() {{
    let guard = make("released");
    let a = Point3::<Ras>::new({x}[mm], {y}[mm], 0[mm]);
    let b = Point3::<Ras>::new({other}[mm], 0[mm], 0[mm]);
    io::println("before");
    a.distance(b);
    io::println("late");
}}'''
                self.check_effects(source, ["before", "audit:released"],
                                   ("distance(b)", "numeric overflow: the distance is not a finite f64"))

    def test_point_return_and_timeout_at_a_suspended_point_call(self):
        source = GUARDS + '''
async fn position(tick: i32) -> Point3<Lps> {
    let guard = make("release");
    time::sleep_until(tick).await;
    trace::audit("ready");
    Point3::<Lps>::new(2[mm], 3[mm], 5[mm])
}
async fn main() {
    io::println(position(1).await);
    let ok = task::timeout_at(3, async |s| {
        let late = position(9).await;
        io::println(late);
    }).await;
    io::println(ok);
}'''
        self.check_effects(source, ["audit:ready", "audit:release", "Point3<Lps>(2 mm, 3 mm, 5 mm)",
                                    "audit:release", "false"])

    def test_spatial_distances_round_to_the_nearest_even_binary64(self):
        source, vectors = distance_corpus()
        self.src.write_text(source, encoding="utf-8")
        self.build()
        outputs = []
        for command in ([SALUS, "run", self.src], [SALUS, "run", "--engine", "mir", self.src], [self.bin]):
            run = self.run_command(*command)
            self.assertEqual((run.returncode, run.stderr), (0, ""))
            outputs.append(run.stdout)
        self.assertEqual(outputs[0], outputs[1])
        self.assertEqual(outputs[1], outputs[2])
        lines = outputs[0].splitlines()
        self.assertEqual(len(lines), len(vectors))
        for axes, line in zip(vectors, lines):
            with self.subTest(axes=axes):
                number, unit = line.split(" ")
                self.assertEqual(unit, "mm")
                value = float(number)
                self.assertTrue(math.isfinite(value) and math.copysign(1, value) > 0)
                squared = sum(Fraction(x) ** 2 for x in axes)
                if value == 0:
                    self.assertEqual(squared, 0)
                    continue
                # 보고된 값을 정확한 유리수 제곱을 사용해 이웃 값들과 비교한다.
                # 오라클은 부동소수점 sqrt를 절대 계산하지 않는다.
                previous = Fraction(math.nextafter(value, 0.0))
                following = math.nextafter(value, math.inf)
                successor = Fraction(following) if math.isfinite(following) else Fraction(2**1024)
                lower = ((previous + Fraction(value)) / 2) ** 2
                upper = ((Fraction(value) + successor) / 2) ** 2
                self.assertLessEqual(lower, squared)
                self.assertLessEqual(squared, upper)
                if squared in (lower, upper):
                    self.assertEqual(struct.pack(">d", value)[-1] & 1, 0)

    # 반복 초기화식은 한 번만 평가한다. 원소 안의 return은 뒤 원소 item(99) 평가를 건너뛴다.
    def test_arrays_preserve_order_and_evaluate_compact_repeat_initializers_once(self):
        self.compare(r'''module order;
fn item(n: i32) -> i32 { io::println(n); n }
fn values() -> [i32; 2] { [item(4), item(8)] }
fn skip() -> i32 {
    let a: [i32; 2] = [if true { return 3; } else { return 4; }, item(99)];
}
fn main() -> i32 {
    io::println(values()[item(1)]);
    io::println(values().len());
    io::println([item(0); 0].len());
    let many = [item(7); 2147483647];
    io::println(many.len());
    io::println(many.clone()[2147483646]);
    io::println([["가\0b", "hi"]][0][0]);
    io::println([false, true][1]);
    skip()
}''', "4\n8\n1\n8\n4\n8\n2\n0\n0\n7\n2147483647\n7\n가\0b\ntrue\n", "i32:3")

    def test_array_bounds_stop_at_the_bracket_for_signed_and_empty_indices(self):
        for values, index in (("[3, 7]", "-1"), ("[3; 2]", "-2147483648"),
                              ("[3; 0]", "0"), ("[3; 2147483647]", "2147483647")):
            with self.subTest(values=values, index=index):
                source = ('module bounds; fn main() {\n'
                          f'    let values = {values}; io::println("before");\n'
                          f'    values[{index}]; io::println("after");\n}}')
                trace = self.compare(source, "before\n", None,
                                     f"{self.src}:3:11: [E_RUNTIME] array index out of bounds")
                self.assertIn("hit panic.index 3:11\n", trace)

    def test_returned_nested_arrays_outlive_their_frame_and_release_every_allocation(self):
        source = '''module lifetime;
fn row(n: i32) -> [i32; 2] post(r: r.len() == 2) {
    if n == 0 { return [11, 12]; }
    let nested = [row(n - 1); 2147483647];
    if n > 1 { nested[2147483646] } else { [nested[0], [4, 5]][0] }
}
fn main() {
    let both = [row(24), row(1)];
    let copy = both.clone();
    assert(copy[0][1] == 12);
    assert(both[1][0] == 11);
}'''
        self.compare(source, "", "unit")
        self.check_native_lifetime()

    def test_native_nested_guard_and_shared_array_allocations_on_return_and_panic(self):
        unboxed_source = '''module release;
struct Leaf { values: [[i32; 2]; 2]; ~Leaf() { assert(self.values[1][0] == 8); } }
struct Pack { children: [Leaf; 2]; }
fn consume(p: Pack) { let moved = p.children; BODY }
fn main() {
    let a: [[i32; 2]; 2] = [[8, 9]; 2];
    consume(Pack { children: [Leaf { values: a }, Leaf { values: a }] });
}'''
        sanitize = ["--sanitize-native"] if SANITIZE_NATIVE else []
        for body in ("assert(moved.len() == 2);", "assert(false);"):
            with self.subTest(kind="unboxed", body=body):
                program = unboxed_source.replace("BODY", body)
                diagnostic = f"{self.src}:4:{program.splitlines()[3].index(body) + 1}: [E_RUNTIME] assertion failed"
                is_panic = body == "assert(false);"
                self.compare(program, "", "unit", diagnostic if is_panic else None)
                ir = self.run_command(SALUS, "emit-llvm", *sanitize, self.src)
                self.assertEqual((ir.returncode, ir.stderr), (0, ""))
                for sym in ("@salus_owned_new", "@salus_owned_cell", "@salus_owned_drop",
                            "@salus_array_new", "@salus_array_repeat"):
                    self.assertNotIn(sym, ir.stdout)

        shared_source = '''module release;
struct Leaf { values: [[i32; 2]; 1025]; ~Leaf() { assert(self.values[1024][0] == 8); } }
struct Pack { children: [Leaf; 2]; }
fn consume(p: Pack) { let moved = p.children; BODY }
fn main() {
    let a: [[i32; 2]; 1025] = [[8, 9]; 1025];
    consume(Pack { children: [Leaf { values: a }, Leaf { values: a }] });
}'''
        for body in ("assert(moved.len() == 2);", "assert(false);"):
            with self.subTest(kind="shared-cow", body=body):
                program = shared_source.replace("BODY", body)
                diagnostic = f"{self.src}:4:{program.splitlines()[3].index(body) + 1}: [E_RUNTIME] assertion failed"
                is_panic = body == "assert(false);"
                self.compare(program, "", "unit", diagnostic if is_panic else None)
                self.check_native_lifetime(diagnostic if is_panic else None)

    def check_native_lifetime(self, diagnostic=None, tasks=False, schedule=None, stdin=None):
        order = ["--schedule", schedule] if schedule else []
        sanitize = ["--sanitize-native"] if SANITIZE_NATIVE else []
        ir = self.run_command(SALUS, "emit-llvm", *sanitize, *order, self.src)
        self.assertEqual((ir.returncode, ir.stderr), (0, ""))
        # 스칼라와 태스크 모듈 모두 인수를 받는 기록 가능한 진입점이다. 인수 없는 실행(argc 1)을 한 프로세스에서
        # 되풀이해 이전 판의 @main()과 같은 정리·패닉 경로와 런타임 상태의 초기화를 확인한다.
        self.assertEqual(ir.stdout.count("define i32 @main(i32 %argc, ptr %argv)"), 1)
        self.assertNotIn("define i32 @main()", ir.stdout)
        wrapper = "@salus_tasks_main_native(" if tasks else "@salus_native_main("
        self.assertEqual(ir.stdout.count("call i32 " + wrapper), 1)
        module = ir.stdout.replace("define i32 @main(", "define i32 @program_main(")
        attribute = " sanitize_address" if SANITIZE_NATIVE else ""
        module += ("\ndefine i32 @salus_program()" + attribute + " {\n"
                   "  %status = call i32 @program_main(i32 1, ptr null)\n  ret i32 %status\n}\n")
        ll = self.dir / "lifetime.ll"
        runtime = SALUS.parent / "libsalus_rt.a"
        flags = []
        if SANITIZE_NATIVE:
            runtime = SALUS.parent / "libsalus_rt_sanitized.a"
            flags = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
        ll.write_text(module)
        build = self.run_command(os.environ.get("SALUS_CLANGXX") or "clang++", "-std=c++20", "-O1", "-pthread",
                                 "-Wno-override-module", *flags, ll, ROOT / "tests/g2/array_lifetime.cpp",
                                 runtime, "-o", self.bin)
        self.assertEqual(build.returncode, 0, build.stderr)
        options = ["--expect-panic"] if diagnostic else []
        result = self.run_command(self.bin, *options, input=stdin)
        self.assertEqual((result.returncode, result.stdout, result.stderr),
                         (0, "", (diagnostic + "\n") * 20 if diagnostic else ""))

    def test_return_inside_an_argument_skips_its_siblings_and_runs_postconditions(self):
        self.compare('''module flow;
fn later() -> i32 { io::println("unexpected"); 100 }
fn add(a: i32, b: i32) -> i32 { a + b }
fn choose(n: i32) -> i32 pre(n > 0) post(r: r == n) {
    let a = 22;
    let b = if n == 1 {
        add({ return n; }, later())
    } else { { let a = n; a } };
    b
}
fn main() -> i32 { io::println(choose(1)); choose(3) }
''', "1\n", "i32:3")
        src = "module exitcheck; fn f() -> i32 post(r: r > 1) { return 0; } fn main() -> i32 { f() }"
        col = src.index("post(") + 1
        trace = self.compare(src, "", None, f"{self.src}:1:{col}: [E_RUNTIME] postcondition failed in `f`")
        self.assertIn(f"hit panic.post 1:{col}\n", trace)

    def test_numeric_comparisons_checked_boundaries_and_recursion(self):
        source = '''module numbers;
fn count(n: i32) -> i32 { if n == 0 { 0 } else { 1 + count(n - 1) } }
fn main() -> i32 {
    let n: i32 = -2147483648;
    io::println((n as f64) / 2.0);
    io::println(-0.0);
    io::println(1.25 * 2.0);
    io::println(1.25 <= 2.0);
    io::println(!false == true);
    io::println(count(254));
    n / 2
}'''
        self.compare(source, "-1073741824\n0\n2.5\ntrue\ntrue\n254\n", "i32:-1073741824")
        src = source.replace("count(254)", "count(255)")
        line = src.splitlines()[1]
        self.compare(src, "-1073741824\n0\n2.5\ntrue\ntrue\n", None,
                     f"{self.src}:2:{line.rindex('count(')+1}: [E_RUNTIME] recursion limit of 256 nested calls exceeded in `count`",
                     native_env={"SALUS_CALL_LIMIT": "256"})
        deep_src = 'module deep;\nfn count(n: i32) -> i32 { if n == 0 { 0 } else { 1 + count(n - 1) } }\nfn main() { io::println(count(1000)); }\n'
        self.src.write_text(deep_src, encoding="utf-8")
        self.build()
        deep_run = self.run_command(self.bin)
        self.assertEqual((deep_run.returncode, deep_run.stdout, deep_run.stderr), (0, "1000\n", ""))
        for expr, operator, message in (
                ("n / -1", "/", "i32 overflow in `/`"), ("-n", "-", "i32 overflow in `-`"),
                ("n - 1", "-", "i32 overflow in `-`"), ("n * 2", "*", "i32 overflow in `*`"),
                ("1e308 * 2.0", "*", "numeric overflow: the result of `*` is not a finite f64"),
                ("1.0 / -0.0", "/", "division by zero"),
                ("1e999", "1e999", "numeric overflow: the numeric literal is not a finite f64")):
            with self.subTest(expr=expr):
                src = 'module edge; fn main() { let n: i32 = -2147483648;\nio::println(' + expr + '); }'
                col = src.splitlines()[1].index(operator) + 1
                self.compare(src, "", None, f"{self.src}:2:{col}: [E_RUNTIME] {message}")

    def test_byte_strings_and_audit_keep_embedded_nul_and_unicode(self):
        self.src.write_text(r'''module bytes;
fn copy(x: str) -> str { x.clone() }
fn main() {
    let a = copy("가\0b");
    io::println(a); io::println(a == "가\0b"); io::println(a != "가\0c");
    trace::audit("q\n\0\\");
    io::println("");
}''', encoding="utf-8")
        expected = "가\0b\ntrue\ntrue\naudit:q\\u000a\\u0000\\\\\n\n"
        self.build()
        for args in ([SALUS, "run", "--engine", "mir", self.src], [self.bin]):
            run = subprocess.run(args, cwd=self.dir, text=True, stdout=subprocess.PIPE,
                                 stderr=subprocess.STDOUT, timeout=20)
            self.assertEqual((run.returncode, run.stdout), (0, expected))

    def test_plain_native_executable_runs_after_removing_source_and_has_no_observation_symbols(self):
        shutil.copyfile(ROOT / "examples/contracts.sal", self.src)
        def emit(*flags):
            r = self.run_command(SALUS, "emit-llvm", *flags, self.src)
            self.assertEqual((r.returncode, r.stderr), (0, ""))
            return r.stdout
        plain, hits, result = emit(), emit("--trace-mir"), emit("--trace-result")
        self.assertRegex(plain, r"\b(sub nsw i64|icmp sge i32)\b")
        self.assertNotIn("salus_hit", plain + result)
        self.assertNotIn("salus_result_", plain + hits)
        self.assertIn("@salus_hit", hits)
        self.assertIn("@salus_result_unit", result)
        self.assertEqual(plain, emit())
        self.build()
        self.src.unlink()
        r = self.run_command(self.bin)
        self.assertEqual((r.returncode, r.stdout, r.stderr), (0, "4\n", ""))
        nm = self.run_command("nm", self.bin)
        self.assertEqual(nm.returncode, 0, nm.stderr)
        self.assertNotRegex(nm.stdout, r"\b_?salus_(?:hit|result_)")

    def test_untraced_guard_binary_runs_cleanup_after_source_removal(self):
        shutil.copyfile(ROOT / "examples/guards.sal", self.src)
        self.build()
        self.src.unlink()
        run = self.run_command(self.bin)
        self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "first\ndone\n", "audit:first\naudit:second\n"))
        nm = self.run_command("nm", self.bin)
        self.assertEqual(nm.returncode, 0, nm.stderr)
        self.assertNotRegex(nm.stdout, r"\b_?salus_(?:hit|result_)")
        self.assertNotIn(b"mir.drop.", self.bin.read_bytes())
        # 사용되지 않는 명목 레이아웃에는 런타임 훅이 필요 없다.
        self.compare("module unused; struct Image { p: Point3<Ras>; } fn main() {}", "", "unit")

    def test_failed_build_preserves_existing_output_and_frontend_errors_take_precedence(self):
        self.bin.write_bytes(b"old artifact")
        ras_point = "Point3::<Ras>::new(1[mm], 2[mm], 3[mm])"
        for body, code in [('fn main() { let p = Point3::<Ras>::new(0[mm],0[cm],0[mm]); }', "E_UNIT"),
                           (f'fn main() {{ {ras_point} as Point3<Lps>; }}', "E_SPACE"),
                           (f'fn main() {{ Affine::<Lps,Ras>::flip_xy() * {ras_point}; }}', "E_SPACE"),
                           (f'fn main() {{ let lps = Point3::<Lps>::new(0[mm],0[mm],0[mm]); lps.distance({ras_point}); }}', "E_SPACE"),
                           ('fn main() { Affine::<Lps,Lps>::flip_xy(); }', "E_SPACE"),
                           ('struct T; fn main() { let x = T {}; let y = x; x; }', "E_MOVE"),
                           ('async fn main() { time::sleep_until(true).await; }', "E_TYPE"),
                           ('async fn main() { task::timeout_at(2, async |s| { return; }).await; }', "E_TYPE"),
                           ('fn main() { let a = AtomicI32::new(3); a.store(true); }', "E_TYPE"),
                           ('fn main() { let secret = Phi::new("PRIVATE-SENTINEL"); log::info(f"v={secret}"); }', "E_PHI"),
                           ('fn main() { let xs = [1, 2]; io::println(f"xs={xs}"); }', "E_TYPE"),
                           ('fn main() { let a: [f64[s]; 1] = [1[mg]]; }', "E_UNIT"),
                           ('fn main() { let a = [[Phi::new("PRIVATE-SENTINEL")]]; log::info(a[0][0]); }', "E_PHI"),
                           ('fn main() { let a = [1, 2]; let x = a[true]; }', "E_TYPE"),
                           ('async fn main() {} fn bad() { let n: i32 = true; }', "E_TYPE")]:
            self.src.write_text("module backend; " + body, encoding="utf-8")
            commands = [["check"], ["run"], ["run", "--engine", "mir"], ["emit-llvm"], ["build", "-o", self.bin]]
            diagnostics = []
            for args in commands:
                with self.subTest(body=body, command=args):
                    run = self.run_command(SALUS, *args, self.src)
                    self.assertEqual((run.returncode, run.stdout), (1, ""), run.stderr)
                    self.assertIn(f"[{code}]", run.stderr)
                    self.assertNotIn("internal error", run.stderr)
                    self.assertNotIn("PRIVATE-SENTINEL", run.stderr)
                    diagnostics.append(run.stderr)
            self.assertEqual(len(set(diagnostics)), 1, diagnostics)
            self.assertEqual(self.bin.read_bytes(), b"old artifact")
        self.src.write_text("module ok; fn main() {}", encoding="utf-8")
        env = dict(os.environ, SALUS_CLANGXX=str(self.dir / "missing clang++"))
        bad = self.run_command(SALUS, "build", "-o", self.bin, self.src, env=env)
        self.assertEqual((bad.returncode, self.bin.read_bytes()), (2, b"old artifact"))
        collision = self.run_command(SALUS, "build", "-o", self.src, self.src)
        self.assertEqual((collision.returncode, self.src.read_text()), (2, "module ok; fn main() {}"))
        self.assertEqual(list(self.dir.glob(".salus-build-*")), [])
        for options in (["run", "--engine", "ast", "--trace-mir"], ["build", "--trace-tasks", "--trace-tasks", "-o", self.bin],
                        ["run", "--engine", "mir", "--schedule", "unknown"], ["emit-llvm", "-o", self.bin],
                        ["run", "--engine", "unknown"], ["run", "--sanitize-native"],
                        ["emit-llvm", "--sanitize-native", "--sanitize-native"], ["build", "-o"]):
            self.assertEqual(self.run_command(SALUS, *options, self.src).returncode, 2)
        default_trace = self.run_command(SALUS, "run", "--trace-mir", self.src)
        self.assertEqual(default_trace.returncode, 0, default_trace.stderr)
        self.assertIn("hit mir.", default_trace.stderr)

    def test_sanitized_ir_marks_every_definition_and_instruments_array_access(self):
        for source in ("examples/arrays.sal", "review/g2-coverage/sources/drop-normal.sal", "examples/timeout.sal"):
            with self.subTest(source=source):
                self.src.write_bytes((ROOT / source).read_bytes())
                plain = self.run_command(SALUS, "emit-llvm", *TRACE, self.src)
                marked = self.run_command(SALUS, "emit-llvm", "--sanitize-native", *TRACE, self.src)
                self.assertEqual((plain.returncode, plain.stderr, marked.returncode, marked.stderr), (0, "", 0, ""))
                self.assertEqual(marked.stdout.replace(" sanitize_address", ""), plain.stdout)
                definitions = [line for line in marked.stdout.splitlines() if line.startswith("define ")]
                self.assertTrue(definitions)
                for line in definitions:
                    self.assertRegex(line, r"\) sanitize_address(?: personality ptr @\w+)?(?: !dbg !\d+)? \{$")

                if source == "examples/arrays.sal":
                    ll, obj = self.dir / "array.ll", self.dir / "array.o"
                    ll.write_text(marked.stdout, encoding="utf-8")
                    compiled = self.run_command(os.environ.get("SALUS_CLANGXX") or "clang++", "-O1",
                                                "-fsanitize=address", "-Wno-override-module", "-c", ll, "-o", obj)
                    self.assertEqual(compiled.returncode, 0, compiled.stderr)
                    # Unboxed fixed arrays fold cleanly at -O1; also verify ASan load/store instrumentation on a boxed array.
                    boxed_src = self.dir / "boxed_array.sal"
                    boxed_src.write_text(
                        "module m;\nfn read_at(a: [f64; 1025], i: i32) -> f64 { a[i] }\n"
                        "fn main() { var a = [1.0; 1025]; a[0] = 5.0; io::println(read_at(a, 0)); }\n",
                        encoding="utf-8",
                    )
                    boxed_ll = self.run_command(SALUS, "emit-llvm", "--sanitize-native", boxed_src)
                    self.assertEqual((boxed_ll.returncode, boxed_ll.stderr), (0, ""))
                    ll.write_text(boxed_ll.stdout, encoding="utf-8")
                    compiled_b = self.run_command(os.environ.get("SALUS_CLANGXX") or "clang++", "-O1",
                                                  "-fsanitize=address", "-Wno-override-module", "-c", ll, "-o", obj)
                    self.assertEqual(compiled_b.returncode, 0, compiled_b.stderr)
                    symbols = self.run_command("nm", "-u", obj)
                    self.assertEqual(symbols.returncode, 0, symbols.stderr)
                    self.assertIn("__asan_report_load", symbols.stdout)
                    self.assertIn("__asan_report_store", symbols.stdout)

    # 기대한 패닉이 있어도 stderr에 ASan 진단이 더 섞이면 observe가 실패로 보고해야 한다.
    def test_expected_panic_cannot_hide_an_extra_sanitizer_diagnostic(self):
        _, points, cases = measure.audit.load_plan(measure.HERE / "plan.json")
        case = cases["div-zero"]
        source = measure.source_for(case)
        path = self.dir / "div-zero.sal"
        path.write_text(source, encoding="utf-8")
        flags = ["--sanitize-native"] if SANITIZE_NATIVE else []
        built = self.run_command(SALUS, "build", *flags, *TRACE, "-o", self.bin, path.name)
        self.assertEqual((built.returncode, built.stderr), (0, ""))
        native = measure.run([self.bin], self.dir)
        events, errors = measure.timeline(native, measure.run([self.bin], self.dir, merge=True))
        self.assertEqual((native.returncode, errors), (1, []))
        diagnostic = "AddressSanitizer: test diagnostic"
        native.stderr = diagnostic + "\n" + native.stderr
        row, errors = measure.observe(case, source, native, points, [diagnostic, *events])
        self.assertEqual(row["outcome"], case["outcome"])
        self.assertIn("unexpected stderr: " + diagnostic, errors)

    def test_sanitized_build_requires_its_own_runtime_and_preserves_the_output(self):
        driver = self.dir / "salus"
        shutil.copy2(SALUS, driver)
        release = self.dir / "libsalus_rt.a"
        release.symlink_to(SALUS.parent / release.name)
        self.src.write_bytes((ROOT / "examples/arrays.sal").read_bytes())
        self.bin.write_bytes(b"old artifact")
        command = [driver, "build", "--sanitize-native", "-o", self.bin, self.src]
        bad = self.run_command(*command)
        self.assertEqual((bad.returncode, self.bin.read_bytes()), (2, b"old artifact"))
        self.assertIn("libsalus_rt_sanitized.a", bad.stderr)
        self.assertNotIn("make sanitized-runtime", bad.stderr)
        reserved = self.dir / "libsalus_rt_sanitized.a"
        collision = self.run_command(driver, "build", "-o", reserved, self.src)
        self.assertEqual(collision.returncode, 2)
        self.assertFalse(reserved.exists())
        reserved.symlink_to(release)
        measurement = self.run_command(sys.executable, "-IB", measure.HERE / "measure.py",
                                       "--salus", driver, "--sanitize-native")
        self.assertEqual(measurement.returncode, 2, measurement.stdout)
        self.assertIn("lacks ASan/UBSan instrumentation", json.loads(measurement.stdout)["error"])
        reserved.unlink()
        if SANITIZE_NATIVE:
            release.unlink()
            reserved.symlink_to(SALUS.parent / reserved.name)
            built = self.run_command(*command)
            self.assertEqual((built.returncode, built.stdout, built.stderr), (0, "", ""))
            run = self.run_command(self.bin)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "5 mg\n9 mg\n", ""))

    def mutate_native_ir(self, before, after, extra_ir=""):
        clang = shutil.which(os.environ.get("SALUS_CLANGXX") or "clang++")
        self.assertIsNotNone(clang)
        wrapper = self.dir / "mutate native IR"
        wrapper.write_text(f'''#!{sys.executable}
import os, sys
from pathlib import Path
ll = next(Path(a) for a in sys.argv[1:] if a.endswith(".ll"))
ir = ll.read_text()
assert {before!r} in ir
ll.write_text(ir.replace({before!r}, {after!r}) + {extra_ir!r})
os.execv({clang!r}, [{clang!r}, *sys.argv[1:]])
''', encoding="utf-8")
        wrapper.chmod(0o700)
        return patch.dict(os.environ, SALUS_CLANGXX=str(wrapper))

    def test_shifted_native_bounds_diagnostic_is_caught_at_the_registered_source_site(self):
        _, points, cases = measure.audit.load_plan(measure.HERE / "plan.json")
        case = cases["out-of-bounds"]
        with self.mutate_native_ir("i32 5, i32 11", "i32 5, i32 12"):
            wrong = measure.measure_case(case, measure.source_for(case), SALUS, self.dir, points)
        mir, native = wrong["engines"]["mir"], wrong["engines"]["native"]
        self.assertEqual(mir["effects"], native["effects"])
        self.assertEqual(mir["outcome"], {"panic": {"code": "bounds", "site": "read-index"}})
        self.assertIsNone(native["outcome"])
        self.assertTrue(any("native: unexpected panic site or diagnostic" in m for m in wrong["failures"]))

    def test_wrong_unwind_observation_fails_despite_correct_audits_and_panic(self):
        _, points, cases = measure.audit.load_plan(measure.HERE / "plan.json")
        case = cases["unwind-assert"]
        with self.mutate_native_ir("mir.drop.unwind", "mir.drop.normal"):
            row = measure.measure_case(case, measure.source_for(case), SALUS, self.dir, points)
        vm, native = row["engines"]["mir"], row["engines"]["native"]
        self.assertEqual((vm["effects"], vm["outcome"]), (native["effects"], native["outcome"]))
        self.assertTrue(any("native: guard drop sites or effect order" in m for m in row["failures"]))

    def test_skipping_native_landing_pad_drops_only_breaks_the_unwind_scenario(self):
        _, points, cases = measure.audit.load_plan(measure.HERE / "plan.json")
        replacement = "\ndefine internal void @skip.drop(ptr %value, i32 %depth) { ret void }\n"
        with self.mutate_native_ir("call void @salus_owned_drop(", "call void @skip.drop(", replacement):
            normal, panic = [measure.measure_case(cases[n], measure.source_for(cases[n]), SALUS, self.dir, points)
                             for n in ("drop-normal", "unwind-assert")]
        self.assertEqual(normal["failures"], [])
        self.assertEqual(panic["engines"]["native"]["effects"], ["stdout:body"])
        self.assertEqual(panic["engines"]["native"]["outcome"], panic["engines"]["mir"]["outcome"])
        self.assertIn("MIR and native execution records differ", panic["failures"])

    # 한 백엔드에만 넣은 오답은 엔진 간 비교에서, 양쪽에 같은 오답을 넣은 경우는 독립 기대값과의 대조에서 검출해야 한다.
    def test_independently_wrong_native_branch_and_agreeing_wrong_backends_are_caught(self):
        _, points, cases = measure.audit.load_plan(measure.HERE / "plan.json")
        case = cases["branch-true"]
        source = measure.source_for(case)
        with self.mutate_native_ir("icmp sgt i32", "icmp sle i32"):
            wrong = measure.measure_case(case, source, SALUS, self.dir, points)
        self.assertEqual(wrong["engines"]["mir"]["outcome"], {"return": "i32:1"})
        self.assertEqual(wrong["engines"]["native"]["outcome"], {"return": "i32:-1"})
        self.assertIn("MIR and native execution records differ", wrong["failures"])
        both = measure.measure_case(case, source.replace("n > 0", "n <= 0"), SALUS, self.dir, points)
        self.assertEqual(both["engines"]["mir"], both["engines"]["native"])
        self.assertTrue(any("mir effects" in f for f in both["failures"]))
        self.assertTrue(any("native outcome" in f for f in both["failures"]))


    # ----- 빌드한 실행 파일의 실행 기록 -----------------------------------------------------------------
    # 기록은 실제 워커 수(0·지정·자동)로 실행한 그대로이며, 기록하지 않는 실행과 출력·감사·진단·종료 코드가 같다.
    # 재생할 수 있는 결과(성공, 언어 패닉)는 게시하고, 기준 실행기에는 없는 CPU 풀의 한계로 멈춘 실행은 게시하지 않는다.

    POOL_NOTE = ("salus: no recording was saved: the native CPU worker pool stopped this run at a limit that replay "
                 "does not have; the same run with --job-workers 0 does not use the pool\n")

    def record_env(self):
        return dict(os.environ, XDG_STATE_HOME=str(self.dir / "record state"))

    def assert_recorded_like_plain(self, args, record, input=None):
        """기록하지 않은 실행과 기록한 실행이 같고, 그 기록을 AST·MIR이 같은 결과로 재생하는지 본다."""
        env = self.record_env()
        plain = self.run_command(self.bin, *args, input=input)
        recorded = self.run_command(self.bin, *args, "--record", record, input=input, env=env)
        self.assertEqual((recorded.returncode, recorded.stdout, recorded.stderr),
                         (plain.returncode, plain.stdout, plain.stderr), args)
        info = json.loads(self.run_command(SALUS, "replay", record, "--info", env=env).stdout)
        self.assertEqual(info["engine"], "native")
        fixture = []
        if input:
            (self.dir / "input.txt").write_text(input)
            fixture = ["--input", self.dir / "input.txt"]
        for engine in ("ast", "mir"):
            again = self.run_command(SALUS, "replay", record, *fixture, "--engine", engine, env=env)
            self.assertEqual((again.returncode, again.stdout, again.stderr),
                             (plain.returncode, plain.stdout, plain.stderr), (args, engine))
        return plain

    def test_native_recording_skips_cpu_pool_limits_and_records_the_reference_run(self):
        self.src.write_text("module grades; fn one() -> i32 { 1 }\nasync fn main() { io::println(1);\n"
                            "    task::scope(async |s| { s.spawn_parallel(one()); }).await; }")
        self.build()
        env = self.record_env()
        record = self.dir / "grades.salrec"
        plain = self.run_command(self.bin, "--job-worker-order", "High,Low")
        self.assertEqual((plain.returncode, plain.stdout), (1, "1\n"))
        unserved = self.run_command(self.bin, "--job-worker-order", "High,Low", "--record", record, env=env)
        self.assertEqual((unserved.returncode, unserved.stdout, unserved.stderr),
                         (1, "1\n", plain.stderr + self.POOL_NOTE))
        self.assertFalse(record.exists())
        for flags in (["--job-workers", "0"], ["--job-worker-order", "Normal"], ["--job-workers", "2"]):
            self.assert_recorded_like_plain(flags, self.dir / f"grades {'-'.join(flags)}.salrec")
        capture = '''module capture;
fn score(rows: [[str; 2]; 2]) -> i32 { let row = rows[0]; text::byte_len(row[0]) }
async fn main() {
    let shared = io::read_line();
    let tiles = [[shared; 2]; 2];
    task::scope(async |outer| {
        var n: i32 = 0;
        while n < 256 { outer.spawn_parallel(score(tiles)); n += 1; }
        EXTRA
        var i: i32 = 0;
        while i < 256 { let count = outer.join_next().await; assert(count == text::byte_len(shared)); i += 1; }
    }).await;
    io::println("done");
}'''
        nested = "task::scope(async |inner| { inner.spawn_parallel(score(tiles)); }).await;"
        for extra, line, message in (("", "x" * (320 * 1024) + "\n", "native CPU pool capture limit of 64 MiB exceeded"),
                                     (nested, "a\n", "native CPU pool limit of 256 pending or running jobs")):
            with self.subTest(message=message):
                self.src.write_text(capture.replace("EXTRA", extra))
                self.build()
                plain = self.run_command(self.bin, "--job-workers", "2", input=line)
                self.assertEqual((plain.returncode, plain.stdout), (1, ""))
                self.assertTrue(plain.stderr.endswith(f"[E_RUNTIME] {message}\n"), plain.stderr)
                limited = self.run_command(self.bin, "--job-workers", "2", "--record", record, input=line, env=env)
                self.assertEqual((limited.returncode, limited.stdout, limited.stderr),
                                 (1, "", plain.stderr + self.POOL_NOTE))
                self.assertFalse(record.exists())
                # 같은 프로그램을 기준 실행기로 실행하면 성공하며 그 실행은 기록하고 재생한다.
                reference = self.assert_recorded_like_plain(["--job-workers", "0"], self.dir / f"{len(line)}.salrec",
                                                            input=line)
                self.assertEqual((reference.returncode, reference.stdout, reference.stderr), (0, "done\n", ""))

    def test_native_recording_publishes_task_panics_double_panics_and_deadlocks_once(self):
        bomb = GUARDS + '''
struct Bomb { ~Bomb() { trace::audit("secondary"); assert(false); } }
async fn first(ch: Channel<i32>) { let b = Bomb {}; ch.recv().await; }
async fn second(ch: Channel<i32>) { let g = make("after-halt"); ch.recv().await; }
async fn fail() { assert(false); }
async fn main() {
    let ch = channel::bounded(1);
    task::scope(async |s| { s.spawn(first(ch)); s.spawn(second(ch)); s.spawn(fail()); }).await;
}'''
        cancel = GUARDS + '''
struct Bomb { label: str; ~Bomb() { trace::audit(self.label); assert(false); } }
async fn child() {
    let older = OLDER;
    let newer = Bomb { label: "newer" };
    time::sleep_until(7).await;
}
async fn main() {
    let ok = task::timeout_at(3, async |s| { s.spawn(child()); }).await;
    io::println(ok);
}'''
        deadlock = GUARDS + '''
async fn main() {
    let g = make("main"); let ch = channel::bounded(2);
    ch.recv().await;
}'''
        pooled = GUARDS + '''
fn first(n: i32) -> i32 { 7 / n }
fn second(n: i32) -> i32 { assert(n != 0); 0 }
async fn main() {
    let parent = make("parent");
    task::scope(async |s| {
        s.spawn_parallel(second(0), task::Priority::Low);
        s.spawn_parallel(first(0), task::Priority::High);
        s.spawn_parallel(second(0), task::Priority::High);
    }).await;
}'''
        sibling = GUARDS + '''
fn bad(n: i32) -> i32 { 1 / n }
async fn report() { io::println("sibling"); }
async fn main() {
    let guard = make("parent");
    task::scope(async |s| {
        s.spawn(report());
        s.spawn_parallel(bad(0));
        io::println("after dispatch");
    }).await;
}'''
        # 소멸자가 있는 잡은 풀 스레드에서도 자기 논리 차례에만 실행되고 그동안 스케줄러는 결과를 기다린다. 그 잡의 이중
        # 패닉은 풀 스레드에서 곧바로 게시하며, 앞서 달린 뒤 잡(0 나눗셈)의 패닉이 아니라 이 위치를 기록한다.
        pooled_bomb = '''module pooledbomb;
struct Bomb { ~Bomb() { assert(false); } }
fn explode(ok: bool) -> i32 { let guard = Bomb {}; assert(ok); 0 }
fn spin(n: i32) -> i32 { var i: i32 = 0; while i < 50000 { i += 1; } i / n }
fn bomb(ok: bool) -> i32 { explode(ok) }
async fn main() {
    io::println("start");
    task::scope(async |s| { s.spawn_parallel(spin(1)); s.spawn_parallel(bomb(false)); s.spawn_parallel(spin(0)); }).await;
}'''
        cases = [("bomb", bomb, [["--schedule", "sender-first"], ["--schedule", "receiver-first"]], "double panic"),
                 ("pooled bomb", pooled_bomb, [["--job-workers", w] for w in ("0", "1", "2", "4")] +
                  [["--job-worker-order", "Normal"]], "double panic while unwinding"),
                 ("older", cancel.replace("OLDER", 'make("older")'), [[]], "assertion failed"),
                 ("bombs", cancel.replace("OLDER", 'Bomb { label: "older" }'), [[]], "double panic while unwinding"),
                 ("deadlock", deadlock, [[]], "task deadlock"),
                 ("pooled", pooled, [["--job-workers", w] for w in ("0", "1", "2", "4")], "i32 division by zero"),
                 ("sibling", sibling, [["--schedule", order, "--job-workers", w] for order in ("sender-first",
                  "receiver-first") for w in ("0", "2")], "i32 division by zero")]
        for name, source, runs, message in cases:
            self.src.write_text(source, encoding="utf-8")
            self.build()
            for args in runs:
                with self.subTest(name=name, args=args):
                    plain = self.assert_recorded_like_plain(args, self.dir / f"{name} {' '.join(args)}.salrec")
                    self.assertEqual(plain.returncode, 1)
                    self.assertIn(message, plain.stderr.splitlines()[-1])

    def test_async_tcp_io_reactor_ast_and_native(self):
        source = '''module async_io_reactor;
async fn srv(port_ch: Channel<i32>) {
    let listener = tcp::listen_loopback_plaintext(0);
    let p = tcp::port(listener);
    port_ch.send(p).await;
    let stream = tcp::accept(listener, 3000);
    let buf = bytes::new(2);
    let n = tcp::read(stream, buf, 2, 3000);
    assert(n == 2);
    let w = tcp::write(stream, buf, 3000);
    assert(w == 2);
    tcp::close_stream(stream);
    tcp::close_listener(listener);
}
async fn cli(port_ch: Channel<i32>) {
    let p = port_ch.recv().await;
    let stream = tcp::try_connect_loopback_plaintext(p, 3000);
    let st = tcp::connect_status(stream);
    assert(st == 0);
    let msg = bytes::from_text("ok", 2);
    let w = tcp::write(stream, msg, 3000);
    assert(w == 2);
    let reply = bytes::new(2);
    let r = tcp::read(stream, reply, 2, 3000);
    assert(r == 2);
    io::println(bytes::get(reply, 0));
    tcp::close_stream(stream);
}
async fn main() {
    let ch = channel::bounded(1);
    task::scope(async |s| {
        s.spawn(srv(ch));
        s.spawn(cli(ch));
    }).await;
}
'''
        self.src.write_text(source, encoding="utf-8")
        self.build()
        for label, cmd in (
            ("ast", [str(SALUS), "run", str(self.src)]),
            ("mir", [str(SALUS), "run", "--engine", "mir", str(self.src)]),
            ("native", [str(self.bin)]),
        ):
            with self.subTest(engine=label):
                res = self.run_command(*cmd)
                self.assertEqual((res.returncode, res.stdout, res.stderr), (0, "111\n", ""), f"{label}: {res.stderr}")

if __name__ == "__main__":
    if len(sys.argv) > 1 and Path(sys.argv[1]).is_file():
        SALUS = Path(sys.argv.pop(1)).resolve()
    if "--sanitize-native" in sys.argv:
        sys.argv.remove("--sanitize-native")
        SANITIZE_NATIVE = True
    unittest.main()
