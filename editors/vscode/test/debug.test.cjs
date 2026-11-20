const assert = require("node:assert/strict");
const { execFileSync, spawn, spawnSync } = require("node:child_process");
const { EventEmitter } = require("node:events");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const { before, test } = require("node:test");
const { SalusDebugSession } = require("../src/debug-adapter.cjs");

const compiler = path.resolve(__dirname, "../../../compiler/prototype");
const binary = process.env.SALUS_TEST_COMPILER || path.join(compiler, "build/salus");
before(() => { if (!process.env.SALUS_TEST_COMPILER) execFileSync("make", ["-C", compiler, "-j4"]); });

const source = [
  "module inspect;",
  "fn twice(n: i32) -> i32 {",
  "    let doubled = n + n;",
  "    doubled",
  "}",
  "fn main() {",
  '    let id = Phi::new("DEBUG-PROTECTED-CANARY");',
  '    let note = "DEBUG-TEXT-CANARY";',
  "    let amount: i32 = 3;",
  "    /* 한😀 */ let result = twice(amount);",
  "    io::println(result);",
  "}"
];

class Client {
  constructor(t, lines, options = {}) {
    this.directory = fs.mkdtempSync(path.join(os.tmpdir(), "salus debug "));
    this.program = path.join(this.directory, "시험 'file'.sal");
    fs.writeFileSync(this.program, "\uFEFF" + lines.join("\r\n") + "\r\n");
    this.pending = [];
    this.history = [];
    this.bus = new EventEmitter();
    this.seq = 0;
    this.stdout = "";
    this.stderr = "";
    this.panics = options.panics;
    this.session = new SalusDebugSession({
      run: options.run,
      send: message => {
        this.history.push(message);
        this.pending.push(message);
        this.bus.emit("message");
      },
      launch: ({ program, schedulePath, scheduleInput }) => {
        const args = ["debug", "--editor", ...(schedulePath ? ["--schedule-path", schedulePath] : []),
          ...(scheduleInput ? ["--input", scheduleInput] : []), program];
        this.child = spawn(options.binary || binary, args,
          { stdio: ["pipe", "pipe", "pipe", "pipe", "pipe"] });
        this.child.stdout.setEncoding("utf8").on("data", text => { this.stdout += text; });
        this.child.stderr.setEncoding("utf8").on("data", text => { this.stderr += text; });
        if (options.observeBridge) this.child.stdio[4].on("data", options.observeBridge);
        if (options.input !== null) this.child.stdin.end(options.input || "");
        return options.launchGate ? options.launchGate.then(() => this.child) : this.child;
      }
    });
    t.after(() => {
      this.session.dispose();
      fs.rmSync(this.directory, { recursive: true, force: true });
    });
  }

  take(label, match) {
    return new Promise((resolve, reject) => {
      const done = () => {
        const index = this.pending.findIndex(match);
        if (index < 0) return;
        clearTimeout(timer);
        this.bus.off("message", done);
        resolve(this.pending.splice(index, 1)[0]);
      };
      const timer = setTimeout(() => {
        this.bus.off("message", done);
        reject(new Error("Timed out waiting for " + label + "; events: " +
          this.history.map(m => m.event || m.command).join(", ")));
      }, 7000);
      this.bus.on("message", done);
      done();
    });
  }

  raw(command, args = {}) {
    const seq = ++this.seq;
    const response = this.take(command, m => m.type === "response" && m.request_seq === seq);
    this.session.handleMessage({ seq, type: "request", command, arguments: args });
    return response;
  }

  async request(command, args) {
    const response = await this.raw(command, args);
    assert.equal(response.success, true, command + ": " + response.message);
    return response.body;
  }

  event(name) { return this.take(name, m => m.type === "event" && m.event === name); }

  // 초기화 이벤트 뒤 중단점과 예외 필터를 설정하고 실행 구성을 마친 다음 launch 응답을 기다린다. 어댑터와 편집기 사이의 실제 순서를 따른다.
  async start(lines = [], stopOnEntry = false, oneBased = true, launchOptions = {}) {
    this.capabilities = await this.request("initialize", {
      adapterID: "salus", linesStartAt1: oneBased, columnsStartAt1: oneBased, pathFormat: "path"
    });
    const launch = this.raw("launch", { program: this.program, stopOnEntry, ...launchOptions });
    await this.event("initialized");
    const bp = await this.request("setBreakpoints", {
      source: { path: this.program }, breakpoints: lines.map(line => typeof line === "number" ? { line } : line)
    });
    if (this.panics) await this.request("setExceptionBreakpoints", { filters: ["panic"] });
    await this.request("configurationDone");
    const response = await launch;
    assert.equal(response.success, true, response.message);
    return bp.breakpoints;
  }

  async stack() {
    const { stackFrames } = await this.request("stackTrace", { threadId: 1 });
    return stackFrames;
  }

  async locals(frame) {
    const { scopes } = await this.request("scopes", { frameId: frame.id });
    const ref = scopes[0].variablesReference;
    const { variables } = await this.request("variables", { variablesReference: ref });
    return { ref, values: Object.fromEntries(variables.map(v => [v.name, v.value])) };
  }

  async step(command) {
    await this.request(command, { threadId: 1 });
    return (await this.event("stopped")).body;
  }
}

const visits = [
  "module visits;",
  "fn sample(n: i32, mass: f64[mg], flag: bool) {",
  '    let id = Phi::new("RULE-PRIVATE-CANARY");',
  '    let note = "RULE-TEXT-CANARY";',
  "    io::println(n); io::println(n);",
  "}",
  "fn main() {",
  "    sample(0, 250[mg], true);",
  "    sample(1, 1000[mg], true);",
  "    sample(2, 2000[mg], false);",
  "    sample(3, 500[mg], true);",
  "    sample(4, 4000[mg], true);",
  "}"
];

test("typed conditions count matching line entries and retain counters when VS Code resends the list", async t => {
  const c = new Client(t, visits);
  const dose = { line: 5, condition: "(mass as f64[g]) >= 1[g]", hitCondition: "2" };
  const flag = { line: 5, condition: "flag", hitCondition: "%2" };
  const [a, b] = await c.start([dose, flag]);
  for (const [n, id] of [[1, b.id], [2, a.id], [4, b.id]]) {
    assert.deepEqual((await c.event("stopped")).body.hitBreakpointIds, [id]);
    const [frame] = await c.stack();
    assert.equal((await c.locals(frame)).values.n, String(n));
    const { breakpoints } = await c.request("setBreakpoints", { source: { path: c.program }, breakpoints: [flag, dose] });
    assert.deepEqual(breakpoints.map(bp => [bp.id, bp.verified]), [[b.id, true], [a.id, true]]);
    await c.request("continue", { threadId: 1 });
  }
  await c.event("terminated");
  assert.equal(c.stdout, "0\n0\n1\n1\n2\n2\n3\n3\n4\n4\n");
  assert.doesNotMatch(JSON.stringify(c.history), /RULE-(PRIVATE|TEXT)-CANARY/);
});

// n == 0일 때 단락 평가로 8 / n을 피해야 한다. 조건 계산 오류 출력은 없어야 한다.
test("short-circuit breakpoint conditions guard division in the program's lexical scope", async t => {
  const c = new Client(t, visits);
  const [either, guarded] = await c.start([
    { line: 5, condition: "n == 0 || n > 0 && 8 / n == 4" },
    { line: 5, condition: "n != 0 && 8 / n == 2" }
  ]);
  for (const rule of [either, guarded]) {
    await c.take("compiled condition", m => m.event === "breakpoint" &&
      m.body.breakpoint.id === rule.id && m.body.breakpoint.verified);
  }
  for (const [n, rule] of [[0, either], [2, either], [3, guarded], [4, guarded]]) {
    assert.deepEqual((await c.event("stopped")).body.hitBreakpointIds, [rule.id]);
    const [frame] = await c.stack();
    assert.equal((await c.locals(frame)).values.n, String(n));
    await c.request("continue", { threadId: 1 });
  }
  assert.equal((await c.event("exited")).body.exitCode, 0);
  await c.event("terminated");
  assert.ok(!c.history.some(m => m.event === "output" && m.body.output.includes("조건을 계산")));
});

test("invalid, protected and effectful conditions stay unverified; a false condition still permits stepping", async t => {
  const c = new Client(t, visits, { panics: true });
  await c.start([], true);
  await c.event("stopped");
  const invalid = [
    [{ condition: "id == id" }, /bool, i32, f64/], [{ condition: "note == note" }, /bool, i32, f64/],
    [{ condition: "unknown > 0" }, /범위/], [{ condition: "mass > 1[s]" }, /단위/],
    [{ condition: "n + 1" }, /bool/], [{ condition: "io::read_line()" }, /스칼라/],
    [{ condition: "false && io::read_line()" }, /스칼라/], [{ condition: "true || id == id" }, /bool, i32, f64/],
    [{ condition: 'note == "DO-NOT-ECHO"' }, /스칼라/], [{ condition: "n >" }, /문법/],
    [{ hitCondition: "%0" }, /적중 횟수/], [{ hitCondition: "2147483648" }, /적중 횟수/]
  ];
  const specs = invalid.map(([spec]) => ({ line: 5, ...spec }));
  specs.push({ line: 3, condition: "false" }, { line: 5, condition: "1 / (n - n) > 0" },
    { line: 5, condition: "true\ngo" }, { line: 5, condition: "x".repeat(1025) });
  const { breakpoints } = await c.request("setBreakpoints", { source: { path: c.program }, breakpoints: specs });
  for (const [i, [, message]] of invalid.entries()) {
    const update = await c.take("invalid condition", m => m.event === "breakpoint" && m.body.breakpoint.id === breakpoints[i].id);
    assert.equal(update.body.breakpoint.verified, false);
    assert.match(update.body.breakpoint.message, message);
  }
  assert.match(breakpoints.at(-2).message, /한 줄/);
  assert.match(breakpoints.at(-1).message, /깁니다/);
  assert.equal((await c.step("stepIn")).reason, "step");
  assert.equal((await c.stack())[0].line, 3);
  await c.request("continue", { threadId: 1 });
  assert.equal((await c.event("exited")).body.exitCode, 0);
  await c.event("terminated");
  assert.equal(c.history.filter(m => m.event === "output" && m.body.output.includes("조건을 계산")).length, 1);
  assert.doesNotMatch(JSON.stringify(c.history), /DO-NOT-ECHO|RULE-(PRIVATE|TEXT)-CANARY/);
});

test("replacing and removing breakpoints resets counts and preserves independent rules on the same line", async t => {
  const c = new Client(t, visits);
  const fromTwo = { line: 5, hitCondition: ">=2" }, second = { line: 5, hitCondition: "2" };
  const update = async specs => (await c.request("setBreakpoints", { source: { path: c.program }, breakpoints: specs })).breakpoints;
  const [first] = await c.start([fromTwo]);
  assert.deepEqual((await c.event("stopped")).body.hitBreakpointIds, [first.id]);
  assert.equal((await c.locals((await c.stack())[0])).values.n, "1");
  const [changed] = await update([second]);
  assert.notEqual(changed.id, first.id);
  await c.request("continue", { threadId: 1 });
  assert.deepEqual((await c.event("stopped")).body.hitBreakpointIds, [changed.id]);
  assert.equal((await c.locals((await c.stack())[0])).values.n, "3");
  await update([]);
  const [added] = await update([second]);
  assert.notEqual(added.id, changed.id);
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.equal(c.history.filter(m => m.event === "stopped").length, 2);
});

test("a breakpoint installed while waiting for input can stop at the very next site with binary64 precision", async t => {
  const c = new Client(t, [
    "module precision;", "fn main() {", "    let reading = 1.0000000000000002;",
    '    io::println("waiting");', "    let line = io::read_line();", "    io::println(reading);", "}"
  ], { input: null });
  await c.start();
  if (!c.stdout.includes("waiting")) await new Promise(resolve => c.child.stdout.once("data", resolve));
  const { breakpoints: [bp] } = await c.request("setBreakpoints", {
    source: { path: c.program }, breakpoints: [{ line: 6, condition: "reading > 1.0" }]
  });
  c.child.stdin.end("RULE-INPUT-CANARY\n");
  assert.deepEqual((await c.event("stopped")).body.hitBreakpointIds, [bp.id]);
  assert.equal((await c.stack())[0].line, 6);
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.doesNotMatch(JSON.stringify(c.history), /RULE-INPUT-CANARY/);
});

test("a session-wide hit count reads the innermost scalar across separate cooperative tasks", async t => {
  const c = new Client(t, [
    "module workers;", "async fn worker(n: i32) {", "    if true {", "        let n = n + 10;",
    "        io::println(n);", "    }", "}", "async fn main() {", "    task::scope(async |s| {",
    "        s.spawn(worker(5)); s.spawn(worker(5)); s.spawn(worker(5));", "    }).await;", "}"
  ]);
  const [bp] = await c.start([{ line: 5, condition: "n == 15", hitCondition: ">=2" }]);
  const threads = [];
  for (let i = 0; i < 2; i++) {
    assert.deepEqual((await c.event("stopped")).body.hitBreakpointIds, [bp.id]);
    threads.push((await c.request("threads")).threads[0].name);
    assert.equal((await c.locals((await c.stack())[0])).values.n, "15");
    await c.request("continue", { threadId: 1 });
  }
  await c.event("terminated");
  assert.notEqual(threads[0], threads[1]);
  assert.equal(c.stdout, "15\n15\n15\n");
});

test("a real breakpoint stops before I/O, inspects masked lexical locals and steps through a call", async t => {
  const c = new Client(t, source);
  await c.start([10, 5]);
  const stopped = await c.event("stopped");
  assert.equal(stopped.body.reason, "breakpoint");
  assert.equal(c.stdout, "");
  const bound = await c.request("setBreakpoints", { source: { path: c.program }, breakpoints: [{line: 10}, {line: 5}] });
  assert.deepEqual(bound.breakpoints.map(b => b.verified), [true, false]);
  const other = await c.request("setBreakpoints", { source: { path: path.join(c.directory, "other.sal") }, breakpoints: [{line: 10}] });
  assert.equal(other.breakpoints[0].verified, false);
  const [main] = await c.stack();
  assert.deepEqual([main.name, main.line, main.column], ["main", 10, source[9].indexOf("let") + 1]);
  const a = await c.locals(main);
  assert.equal(a.values.amount, "3");
  assert.equal(a.values.id, "<masked>");
  assert.equal(a.values.note, "<masked>");
  assert.equal(a.values.result, undefined);
  const watch = await c.request("evaluate", { expression: "note", frameId: main.id, context: "watch" });
  assert.equal(watch.result, "<masked>");
  assert.equal((await c.raw("evaluate", { expression: "twice(amount)", frameId: main.id })).success, false);
  await c.step("stepIn");
  const [child, caller] = await c.stack();
  assert.deepEqual([child.name, child.line, caller.name, caller.line], ["twice", 3, "main", 10]);
  assert.deepEqual((await c.locals(child)).values, {n: "3"});
  assert.equal((await c.locals(caller)).values.note, "<masked>");
  const stale = await c.raw("variables", { variablesReference: a.ref });
  assert.ok(!stale.success || !stale.body.variables.length);
  await c.step("next");
  const [tail] = await c.stack();
  assert.equal(tail.line, 4);
  assert.equal((await c.locals(tail)).values.doubled, "6");
  await c.step("stepOut");
  const [returned] = await c.stack();
  assert.equal(returned.line, 11);
  assert.equal((await c.locals(returned)).values.result, "6");
  await c.request("continue", { threadId: 1 });
  assert.equal((await c.event("exited")).body.exitCode, 0);
  await c.event("terminated");
  assert.equal(c.stdout, "6\n");
  assert.equal(c.stderr, "");
  assert.doesNotMatch(JSON.stringify(c.history), /DEBUG-(PROTECTED|TEXT)-CANARY/);
  assert.equal(c.history.filter(m => m.event === "terminated").length, 1);
});

test("step over skips recursive callees, accepts zero-based positions and replaces breakpoints", async t => {
  const c = new Client(t, [
    "module rec;",
    "fn count(n: i32) -> i32 {",
    "    if n > 0 { count(n - 1) } else { 7 }",
    "}",
    "fn main() {",
    "    let result = count(3);",
    "    io::println(result);",
    "}"
  ]);
  await c.start([], true, false);
  assert.equal((await c.event("stopped")).body.reason, "entry");
  const [entry] = await c.stack();
  assert.deepEqual([entry.line, entry.column], [5, 4]);
  await c.request("setBreakpoints", {source: {path: c.program}, breakpoints: [{line: 2}]});
  await c.request("setBreakpoints", {source: {path: c.program}, breakpoints: []});
  await c.step("next");
  const [next] = await c.stack();
  assert.deepEqual([next.name, next.line], ["main", 6]);
  assert.equal((await c.locals(next)).values.result, "7");
  await c.request("disconnect");
  await c.event("terminated");
  assert.ok(c.child.exitCode !== null || c.child.signalCode !== null);
  assert.equal(c.stdout, "");
});

test("cooperative child breakpoints can step out and let the waiting parent complete", async t => {
  const c = new Client(t, [
    "module tasks;",
    "async fn send(ch: Channel<i32>) {",
    "    let value: i32 = 7;",
    "    ch.send(value).await;",
    "}",
    "async fn main() {",
    "    let ch = channel::bounded(1);",
    "    task::scope(async |scope| {",
    "        scope.spawn(send(ch));",
    "        let result = ch.recv().await;",
    "        io::println(result);",
    "    }).await;",
    "}"
  ]);
  await c.start([4]);
  assert.equal((await c.event("stopped")).body.reason, "breakpoint");
  const [child] = await c.stack();
  assert.equal(child.name, "send");
  assert.equal((await c.locals(child)).values.value, "7");
  await c.step("stepOut");
  const [parent] = await c.stack();
  assert.equal(parent.name, "main");
  await c.request("continue", {threadId: 1});
  assert.equal((await c.event("exited")).body.exitCode, 0);
  await c.event("terminated");
  assert.equal(c.stdout, "7\n");
});

test("program stdin stays separate from debugger commands and a runtime diagnostic retains its exit status", async t => {
  const c = new Client(t, [
    "module input;",
    "fn main() {",
    "    let item = io::read_line();",
    '    assert(text::field(item, "\\n", 0) == "keyboard");',
    "    io::println(42);",
    "    assert(false);",
    "}"
  ], { input: "keyboard\n" });
  await c.start([4]);
  await c.event("stopped");
  assert.equal((await c.locals((await c.stack())[0])).values.item, "<masked>");
  await c.request("continue", {threadId: 1});
  assert.equal((await c.event("exited")).body.exitCode, 1);
  await c.event("terminated");
  assert.equal(c.stdout, "42\n");
  assert.match(c.stderr, /E_RUNTIME/);
  assert.doesNotMatch(JSON.stringify(c.history), /keyboard/);
});

test("runtime panic exposes the exact operator, lexical locals and caller before cleanup", async t => {
  const lines = [
    "module panic_scope;",
    "struct Guard { ~Guard() { trace::audit(\"cleanup\"); } }",
    "fn divide(divisor: i32) -> i32 {",
    "    let guard = Guard {};",
    '    let secret = Phi::new("PANIC-PRIVATE-CANARY");',
    '    let note = "PANIC-TEXT-CANARY";',
    "    let value = { let expired: i32 = 17; expired }",
    "        /* 한😀 */ / divisor;",
    "    value",
    "}",
    'fn main() { io::println("ready"); io::println(divide(0)); }'
  ];
  let wire = "";
  const c = new Client(t, lines, { panics: true, observeBridge: chunk => { wire += chunk; } });
  const normal = spawnSync(binary, ["run", "--engine", "mir", c.program], { encoding: "utf8" });
  await c.start([], false, false);
  assert.equal(c.capabilities.supportsExceptionInfoRequest, true);
  assert.ok(c.capabilities.exceptionBreakpointFilters.some(f => f.filter === "panic" && f.default === false));
  const { body } = await c.event("stopped");
  assert.equal(body.reason, "exception");
  const info = await c.request("exceptionInfo", { threadId: 1 });
  assert.deepEqual([info.exceptionId, info.breakMode, info.description], ["E_RUNTIME", "always", body.text]);
  assert.match(info.description, /0/);
  const [inner, outer] = await c.stack();
  assert.deepEqual([inner.name, inner.line, inner.column], ["divide", 7, lines[7].indexOf("/ divisor")]);
  assert.deepEqual([outer.name, outer.line, outer.column], ["main", 10, lines[10].indexOf("divide(0)")]);
  const { values, ref } = await c.locals(inner);
  assert.deepEqual(values, { divisor: "0", guard: "<opaque>", secret: "<masked>", note: "<masked>" });
  assert.equal((await c.raw("exceptionInfo", {threadId: 99})).success, false);
  assert.equal(c.stderr, "");
  await c.request("continue", {threadId: 1});
  assert.equal((await c.event("exited")).body.exitCode, 1);
  await c.event("terminated");
  assert.equal(normal.status, 1);
  assert.equal(c.stderr, normal.stderr);
  assert.equal(c.stdout, normal.stdout);
  assert.match(c.stderr, /^audit:cleanup\n/);
  assert.equal((await c.raw("variables", {variablesReference: ref})).success, false);
  assert.equal((await c.raw("exceptionInfo", {threadId: 1})).success, false);
  assert.doesNotMatch(JSON.stringify(c.history), /CANARY|expired/);
  assert.doesNotMatch(wire, /CANARY/);
  const panics = wire.trim().split("\n").map(line => JSON.parse(line)).filter(event => event.event === "panic");
  assert.deepEqual(panics, [{ event: "panic", task: 1, frame: 2, depth: 2, line: 8,
    column: inner.column + 1, kind: "division", unwinding: false }]);
});

test("a child panic and a second panic during cleanup each stop once in their own frames", async t => {
  const c = new Client(t, [
    "module double_panic;",
    "struct Bomb { ~Bomb() { assert(false); } }",
    "async fn parked(ch: Channel<i32>) { let bomb = Bomb {}; ch.recv().await; }",
    "async fn root_cause(n: i32) { assert(n > 0); }",
    "async fn main() {",
    "    let ch = channel::bounded(1);",
    "    task::scope(async |s| { s.spawn(parked(ch)); s.spawn(root_cause(0)); }).await;",
    "}"
  ], { panics: true });
  await c.start();
  assert.equal((await c.event("stopped")).body.reason, "exception");
  const child = (await c.stack())[0];
  assert.deepEqual([child.name, child.line, (await c.locals(child)).values.n], ["root_cause", 4, "0"]);
  const firstThread = (await c.request("threads")).threads[0].name;
  const second = await c.step("continue");
  assert.equal(second.reason, "exception");
  assert.match((await c.request("exceptionInfo", {threadId: 1})).description, /정리/);
  assert.notEqual((await c.request("threads")).threads[0].name, firstThread);
  assert.deepEqual((await c.stack()).map(f => f.line), [2, 3]);
  await c.request("continue", {threadId: 1});
  assert.equal((await c.event("exited")).body.exitCode, 1);
  assert.match(c.stderr, /double panic while unwinding: assertion failed/);
  assert.equal(c.history.filter(m => m.event === "stopped").length, 2);
});

test("a scheduler deadlock stops at the chosen blocked receive before any parked task unwinds", async t => {
  const c = new Client(t, [
    "module blocked;",
    'struct Guard { ~Guard() { trace::audit("release"); } }',
    "async fn receiver(ch: Channel<i32>, seq: i32) {",
    "    let guard = Guard {};",
    "    ch.recv().await;",
    "}",
    "async fn main() {",
    "    let ch = channel::bounded(1); let guard = Guard {};",
    "    task::scope(async |s| { s.spawn(receiver(ch, 11)); s.spawn(receiver(ch, 22)); }).await;",
    "}"
  ], { panics: true });
  await c.start();
  assert.match((await c.event("stopped")).body.text, /교착/);
  const [frame] = await c.stack();
  assert.deepEqual([frame.name, frame.line, (await c.locals(frame)).values.seq], ["receiver", 5, "11"]);
  assert.equal(c.stderr, "");
  await c.request("continue", {threadId: 1});
  assert.equal((await c.event("exited")).body.exitCode, 1);
  assert.match(c.stderr, /^(audit:release\n){3}.*task deadlock:/);
  assert.equal(c.history.filter(m => m.event === "stopped").length, 1);
});

test("the exception filter can change while the faulting input instruction is waiting", async t => {
  for (const enabled of [true, false]) {
    const c = new Client(t, ["module input;", "fn main() { let s = io::read_line(); }"],
      { panics: !enabled, input: null });
    await c.start([2]);
    await c.event("stopped");
    assert.equal((await c.raw("exceptionInfo", {threadId: 1})).success, false);
    await c.request("continue", {threadId: 1});
    const { breakpoints } = await c.request("setExceptionBreakpoints", { filters: enabled ? ["panic"] : [] });
    assert.deepEqual(breakpoints.map(b => b.verified), enabled ? [true] : []);
    c.child.stdin.end(Buffer.from([0xff, 10]));
    if (enabled) {
      assert.match((await c.event("stopped")).body.text, /입력/);
      await c.request("continue", {threadId: 1});
    }
    assert.equal((await c.event("exited")).body.exitCode, 1);
    assert.equal(c.history.filter(m => m.body?.reason === "exception").length, Number(enabled));
  }
});

test("an explored failure replays in the debugger at the lost update with the original scalar", async t => {
  const src = fs.readFileSync(path.resolve(__dirname, "../../../examples/lost_update.sal"), "utf8").split("\n");
  const c = new Client(t, src);
  const run = spawnSync(binary, ["run", "--explore-schedules", c.program], {encoding: "utf8"});
  assert.equal(run.status, 1);
  const { failure } = JSON.parse(run.stdout);
  await c.start([], false, true, { schedulePath: failure.schedulePath, stopOnPanic: true });
  assert.equal((await c.event("stopped")).body.reason, "exception");
  const [frame] = await c.stack();
  assert.deepEqual([frame.name, frame.line, (await c.locals(frame)).values.count], ["main", failure.line, "1"]);
  await c.request("continue", {threadId: 1});
  assert.equal((await c.event("exited")).body.exitCode, 1);
  assert.equal(c.stderr, run.stderr);
  assert.equal(c.history.filter(m => m.event === "stopped").length, 1);
});

test("lexical scopes, shadowing and moves reflect the real frame and aggregate text stays private", async t => {
  const c = new Client(t, [
    "module scopes;",
    "struct Box { label: str; }",
    "fn consume(value: Box) {}",
    "fn main() {",
    '    let hidden = Box { label: "AGGREGATE-CANARY" };',
    '    let tags = ["AGGREGATE-CANARY", "AGGREGATE-CANARY"];',
    "    let outer: i32 = 1;",
    "    {",
    "        let outer: i32 = 2;",
    "        let local: i32 = 5;",
    "        consume(hidden);",
    "        assert(outer == 2);",
    "    }",
    "    assert(outer == 1);",
    "}"
  ]);
  await c.start([11, 12, 14]);
  await c.event("stopped");
  const before = (await c.locals((await c.stack())[0])).values;
  assert.deepEqual([before.local, before.outer], ["5", "2"]);
  assert.ok(before.hidden && before.tags);
  await c.step("continue");
  const moved = (await c.locals((await c.stack())[0])).values;
  assert.notEqual(moved.hidden, before.hidden);
  await c.step("continue");
  const after = (await c.locals((await c.stack())[0])).values;
  assert.equal(after.outer, "1");
  assert.equal(after.local, undefined);
  await c.request("continue", {threadId: 1});
  assert.equal((await c.event("exited")).body.exitCode, 0);
  await c.event("terminated");
  assert.doesNotMatch(JSON.stringify(c.history), /AGGREGATE-CANARY/);
});

test("pause takes effect at the next statement after program stdin is released", async t => {
  const c = new Client(t, [
    "module pause;",
    "fn main() {",
    "    io::println(17);",
    "    let input = io::read_line();",
    "    io::println(18);",
    "}"
  ], { input: null });
  await c.start([4]);
  await c.event("stopped");
  assert.equal((await c.stack())[0].line, 4);
  await c.request("continue", {threadId: 1});
  await c.request("pause", {threadId: 1});
  c.child.stdin.end("resume-program-stdin\n");
  assert.equal((await c.event("stopped")).body.reason, "pause");
  assert.equal((await c.stack())[0].line, 5);
  assert.equal(c.stdout, "17\n");
  await c.request("continue", {threadId: 1});
  await c.event("terminated");
  assert.equal(c.stdout, "17\n18\n");
});

test("a source diagnostic or missing compiler completes launch and terminates exactly once", async t => {
  for (const tool of [binary, "/nonexistent/salus-debug-test"]) {
    const c = new Client(t, ["module bad; fn main(){ let value = missing; }"], { binary: tool });
    await c.request("initialize", {adapterID: "salus", pathFormat: "path"});
    const launch = c.raw("launch", { program: c.program });
    const configured = c.raw("configurationDone");
    const result = await launch;
    assert.equal(result.success, false);
    await configured;
    await c.event("terminated");
    assert.equal(c.history.filter(m => m.event === "terminated").length, 1);
    assert.equal(c.history.filter(m => m.event === "stopped").length, 0);
  }
});

// 실행 위치 이벤트에는 실제 멈출 수 있는 줄만 포함한다. 일반 문자열과 보호 문자열의 표식이 외부 프로토콜에 새는지도 별도로 검사한다.
test("the native bridge emits only executable locations and masks both kinds of text before serializing", { timeout: 8000 }, async t => {
  const directory = fs.mkdtempSync(path.join(os.tmpdir(), "salus native debug "));
  const program = path.join(directory, "scope.sal");
  fs.writeFileSync(program, source.join("\n"));
  const child = spawn(binary, ["debug", "--editor", program], {stdio: ["pipe", "pipe", "pipe", "pipe", "pipe"]});
  const exited = new Promise((resolve, reject) => { child.once("error", reject); child.once("close", resolve); });
  t.after(() => { child.kill(); fs.rmSync(directory, {recursive: true, force: true}); });
  child.stdin.end();
  const events = [];
  const reader = require("node:readline").createInterface({input: child.stdio[4], crlfDelay: Infinity});
  for await (const line of reader) {
    assert.doesNotMatch(line, /DEBUG-(PROTECTED|TEXT)-CANARY/);
    const msg = JSON.parse(line);
    events.push(msg);
    if (msg.event === "ready") {
      assert.deepEqual(msg.lines, [3, 4, 7, 8, 9, 10, 11]);
      child.stdio[3].write("go\n");
    } else if (msg.event === "site") {
      if (msg.line === 10) assert.equal(msg.column, source[9].indexOf("let") + 1);
      child.stdio[3].write(msg.line === 10 ? "stack\n" : "go\n");
    } else if (msg.event === "stack") {
      const values = Object.fromEntries(msg.frames[0].locals.map(v => [v.name, v.value]));
      assert.deepEqual([values.id, values.note, values.amount], ["<masked>", "<masked>", "3"]);
      child.stdio[3].write("go\n");
    }
  }
  assert.equal(await exited, 0);
  assert.equal(events.filter(e => e.event === "stack").length, 1);
  assert.equal(events.filter(e => e.event === "taskEnd").length, 1);
});

test("Run Without Debugging delegates to an ordinary interpreter and ignores breakpoints", async t => {
  let stdout = "";
  const c = new Client(t, source, {
    run({ program, runMode }, { signal, onStart }) {
      assert.equal(runMode, "mir");
      return new Promise((resolve, reject) => {
        const child = spawn(binary, ["run", "--engine", runMode, program], { signal });
        child.stdout.setEncoding("utf8").on("data", chunk => { stdout += chunk; });
        child.once("spawn", onStart).once("close", resolve).once("error", reject);
        child.stdin.end();
      });
    }
  });
  await c.start([10], true, true, { noDebug: true, runMode: "mir" });
  assert.equal((await c.event("exited")).body.exitCode, 0);
  await c.event("terminated");
  assert.equal(stdout, "6\n");
  assert.equal(c.child, undefined);
  assert.equal(c.history.some(m => m.event === "stopped"), false);
});

test("ordinary launch reports a setup failure and preserves a later build exit code", async t => {
  for (const accepted of [false, true]) {
    const c = new Client(t, source, { run: async (_args, { onStart }) => {
      if (accepted) onStart();
      throw Object.assign(new Error("시험 빌드 오류"), { exitCode: 2 });
    } });
    await c.request("initialize", {});
    const response = await c.raw("launch", { program: c.program, noDebug: true });
    assert.equal(response.success, accepted);
    if (accepted) assert.equal((await c.event("exited")).body.exitCode, 2);
    else assert.equal(response.message, "시험 빌드 오류");
    await c.event("terminated");
    assert.equal(c.history.filter(m => m.event === "terminated").length, 1);
  }
});

test("stopping an ordinary launch waits for its task to end and answers a pending launch", async t => {
  for (const accepted of [false, true]) {
    let finish;
    let signal;
    const c = new Client(t, source, { run: (_args, options) => {
      signal = options.signal;
      if (accepted) options.onStart();
      return new Promise(resolve => { finish = resolve; });
    } });
    await c.request("initialize", {});
    const launch = c.raw("launch", { program: c.program, noDebug: true });
    await c.request("terminate");
    assert.ok(signal.aborted);
    assert.ok(!c.history.some(m => m.event === "terminated"));
    finish(0);
    assert.equal((await launch).success, accepted);
    if (accepted) assert.equal((await c.event("exited")).body.exitCode, 130);
    await c.event("terminated");
    assert.equal(c.history.filter(m => m.event === "terminated").length, 1);
  }
});

test("stepping back to a caller skips a sibling call at the same depth", async t => {
  for (const action of ["stepOut", "next"]) {
    const c = new Client(t, [
      "module siblings;",
      "fn first(n: i32) -> i32 {",
      "    n + 1",
      "}",
      "fn second(n: i32) -> i32 {",
      "    n + 1",
      "}",
      "fn main() {",
      "    let total = first(1) + second(2);",
      "    io::println(total);",
      "}"
    ]);
    await c.start([3]);
    await c.event("stopped");
    assert.deepEqual((await c.stack()).map(f => f.name), ["first", "main"]);
    await c.step(action);
    const [caller] = await c.stack();
    assert.deepEqual([caller.name, caller.line], ["main", 10]);
    await c.request("continue", {threadId: 1});
    await c.event("terminated");
    assert.equal(c.stdout, "5\n");
  }
});

// 정지 중 제어 파이프를 닫으면 println 전에 종료 코드 0으로 끝나야 한다. stdout은 비어 있다.
test("closing the editor control pipe at a breakpoint ends the native process before its effect", {timeout: 8000}, async t => {
  const directory = fs.mkdtempSync(path.join(os.tmpdir(), "salus debug close "));
  const program = path.join(directory, "closing.sal");
  fs.writeFileSync(program, 'module closing; fn main() { io::println("after stop"); }');
  const child = spawn(binary, ["debug", "--editor", program], {stdio: ["pipe", "pipe", "pipe", "pipe", "pipe"]});
  t.after(() => { child.kill(); fs.rmSync(directory, {recursive: true, force: true}); });
  const exited = new Promise((resolve, reject) => { child.once("error", reject); child.once("close", resolve); });
  let stdout = "";
  child.stdout.on("data", data => { stdout += data; });
  const reader = require("node:readline").createInterface({ input: child.stdio[4] });
  let paused = false;
  for await (const line of reader) {
    const {event} = JSON.parse(line);
    if (event === "ready") child.stdio[3].write("go\n");
    if (event === "site") { paused = true; child.stdio[3].end(); }
  }
  assert.ok(paused);
  assert.equal(await exited, 0);
  assert.equal(stdout, "");
});

test("disconnect during launch answers immediately and reaps a late process", async t => {
  let release;
  const launchGate = new Promise(resolve => { release = resolve; });
  const c = new Client(t, source, {launchGate});
  await c.request("initialize", {adapterID: "salus", pathFormat: "path"});
  const launching = c.raw("launch", {program: c.program});
  const closed = new Promise(resolve => c.child.once("close", resolve));
  await c.request("disconnect");
  assert.equal((await launching).success, false);
  await c.event("terminated");
  release();
  await closed;
  assert.equal(c.history.filter(m => m.event === "terminated").length, 1);
  assert.equal(c.stdout, "");
});

test("hot reload keeps the active stack and source snapshot while rebinding conditional breakpoints", async t => {
  const c = new Client(t, [
    "module replace;", "fn pick(x: i32) -> i32 {", "    let n = x + 0;", "    n", "}",
    "fn main() {", "    io::println(pick(2));", "    io::println(pick(2));", "}"
  ]);
  const original = fs.readFileSync(c.program, "utf8");
  await c.start([{line: 4, condition: "x == 2"}]);
  await c.event("stopped");
  assert.equal((await c.locals((await c.stack())[0])).values.n, "2");
  fs.writeFileSync(c.program, original.replace("x + 0", "unknown()"));
  assert.ok((await c.stack())[0].source.sourceReference, "an independently saved edit must not relabel the old frame");
  assert.equal((await c.raw("salus/reload")).success, false);
  const [stale] = await c.stack();
  assert.ok(stale.source.sourceReference);
  const historical = await c.request("setBreakpoints", {source: stale.source, breakpoints: [{line: 4}]});
  assert.equal(historical.breakpoints[0].verified, false);
  assert.equal((await c.request("source", {sourceReference: stale.source.sourceReference})).content, original);
  fs.writeFileSync(c.program, original.replace("x + 0", "x + 10"));
  assert.deepEqual(await c.request("salus/reload"), {status: "applied", revision: 2});
  assert.equal((await c.stack())[0].source.sourceReference, stale.source.sourceReference);
  assert.equal((await c.step("continue")).reason, "breakpoint");
  const [active, caller] = await c.stack();
  assert.equal(active.source.path, c.program);
  assert.equal(caller.source.sourceReference, stale.source.sourceReference);
  assert.equal((await c.locals(active)).values.n, "12");
  assert.equal((await c.raw("source", {sourceReference: 999})).success, false);
  await c.request("continue", {threadId: 1});
  await c.event("terminated");
  assert.equal(c.stdout, "2\n12\n");
});

test("a reload requested during program input takes effect at the next executable site", async t => {
  const c = new Client(t, [
    "module waiting;", "fn value() -> i32 { 2 }", "fn main() {", '    io::println("ready");',
    "    let input = io::read_line();", "    io::println(value());", "}"
  ], {input: null});
  await c.start();
  if (!c.stdout.includes("ready")) await new Promise(resolve => c.child.stdout.once("data", resolve));
  fs.writeFileSync(c.program, fs.readFileSync(c.program, "utf8").replace("{ 2 }", "{ 13 }"));
  const change = c.raw("salus/reload");
  c.child.stdin.end("typed\n");
  assert.equal((await change).body.revision, 2);
  await c.event("terminated");
  assert.equal(c.stdout, "ready\n13\n");
});

const watchedProgram = ["module watch;",
  "fn prime(watched: AtomicI32) {",
  "    io::println(watched.load());",
  "}",
  "async fn worker(shared: AtomicI32, other: AtomicI32) {",
  "    let seen = shared.load();",
  "    other.store(seen + 1);",
  "    shared.store(seen);",
  "    io::println(seen + 10);",
  "    shared.store(seen + 32);",
  "    io::println(shared.load());",
  "}",
  "async fn main() {",
  "    let cell = AtomicI32::new(41);",
  "    let other = AtomicI32::new(0);",
  "    prime(cell);",
  "    task::scope(async |s| {",
  "        s.spawn(worker(cell, other));",
  "    }).await;",
  "    io::println(other.load());",
  "}"
];

test("a write data breakpoint follows an AtomicI32 into a child task alias after the issuing frame returned", async t => {
  const c = new Client(t, watchedProgram);
  await c.start([3]);
  await c.event("stopped");
  const [prime] = await c.stack();
  assert.equal(prime.name, "prime");
  const { dataId } = await c.request("dataBreakpointInfo",
    { variablesReference: (await c.locals(prime)).ref, name: "watched" });
  const [bp] = (await c.request("setDataBreakpoints",
    { breakpoints: [{ dataId, accessType: "write" }] })).breakpoints;
  assert.equal(bp.verified, true);


  await c.request("continue", { threadId: 1 });
  const stop = (await c.event("stopped")).body;
  assert.equal(stop.reason, "data breakpoint");
  assert.deepEqual(stop.hitBreakpointIds, [bp.id]);
  assert.match(stop.description, /41 → 73/);
  const frames = await c.stack();
  assert.deepEqual([frames[0].name, frames[0].line], ["worker", 10]);
  assert.ok(!frames.some(frame => frame.name === "prime"));
  assert.equal((await c.locals(frames[0])).values.seen, "41");
  assert.ok(!c.stdout.includes("73\n"));

  await c.request("continue", { threadId: 1 });
  assert.equal((await c.event("exited")).body.exitCode, 0);
  await c.event("terminated");
  assert.equal(c.stdout, "41\n51\n73\n42\n");
  assert.equal(c.history.filter(m => m.event === "stopped").length, 2);
});

test("data breakpoint info and setDataBreakpoints verify each item and keep stable ids when the list is replaced", async t => {
  const c = new Client(t, watchedProgram);
  await c.start([3]);
  assert.equal(c.capabilities.supportsDataBreakpoints, true);
  await c.event("stopped");
  const [prime, main] = await c.stack();
  assert.deepEqual([prime.name, main.name], ["prime", "main"]);
  const { ref } = await c.locals(prime);
  const info = args => c.request("dataBreakpointInfo", args);
  const own = await info({ variablesReference: ref, name: "watched" });
  const other = await info({ frameId: main.id, name: "other" });
  for (const issued of [own, other]) {
    assert.equal(typeof issued.dataId, "string");
    assert.deepEqual(issued.accessTypes, ["write"]);
    assert.equal(issued.canPersist, false);
  }
  assert.equal((await info({ variablesReference: ref, name: "shared" })).dataId, null);


  const peer = new Client(t, watchedProgram);
  await peer.start([3]);
  await peer.event("stopped");
  const [peerFrame] = await peer.stack();
  const foreign = (await peer.request("dataBreakpointInfo",
    { frameId: peerFrame.id, name: "watched" })).dataId;
  assert.equal(typeof foreign, "string");
  assert.notEqual(foreign, own.dataId);

  const set = async list => (await c.request("setDataBreakpoints", { breakpoints: list })).breakpoints;
  const write = id => ({ dataId: id, accessType: "write" });
  const first = await set([
    write(own.dataId), write(other.dataId),
    write(7), write("never-issued"), write(foreign),
    { dataId: own.dataId, accessType: "read" },
    { ...write(own.dataId), condition: "true" }
  ]);
  assert.deepEqual(first.map(b => b.verified), [true, true, false, false, false, false, false]);
  assert.ok(Number.isInteger(first[0].id) && Number.isInteger(first[1].id));
  assert.notEqual(first[0].id, first[1].id);
  const again = await set([write(other.dataId)]);
  assert.deepEqual(again.map(b => [b.verified, b.id]), [[true, first[1].id]]);


  await c.request("continue", { threadId: 1 });
  const stop = (await c.event("stopped")).body;
  assert.equal(stop.reason, "data breakpoint");
  assert.deepEqual(stop.hitBreakpointIds, [first[1].id]);
  const [top] = await c.stack();
  assert.deepEqual([top.name, top.line], ["worker", 7]);
  const workerRef = (await c.locals(top)).ref;
  assert.equal((await info({ variablesReference: workerRef, name: "shared" })).dataId, own.dataId);
  assert.equal((await info({ variablesReference: workerRef, name: "seen" })).dataId, null);

  for (const scope of [{variablesReference: ref}, {frameId: prime.id}]) {
    assert.equal((await info({...scope, name: "watched"})).dataId, null);
  }

  await c.request("continue", { threadId: 1 });
  assert.equal((await c.event("exited")).body.exitCode, 0);
  await c.event("terminated");
  assert.equal(c.history.filter(m => m.event === "stopped").length, 2);
});

// stdin을 기다리는 동안 켠 데이터 중단점도 store에서 -3 → 4 변화로 5번째 줄에 정지해야 한다.
test("a data breakpoint can be enabled while the store expression is blocked reading stdin", async t => {
  const c = new Client(t, [
    "module input;", "fn main() {", "    let cell = AtomicI32::new(-3);", '    io::println("ready");',
    "    cell.store(text::byte_len(io::read_line()));", "    io::println(cell.load());", "}"
  ], {input: null});
  await c.start([4]);
  await c.event("stopped");
  const [frame] = await c.stack();
  const {dataId} = await c.request("dataBreakpointInfo", {frameId: frame.id, name: "cell"});
  const ready = new Promise(resolve => c.child.stdout.once("data", resolve));
  await c.request("continue", {threadId: 1});
  await ready;
  const {breakpoints: [watch]} = await c.request("setDataBreakpoints", {breakpoints: [{dataId}]});
  c.child.stdin.end("abc\n");
  const {body} = await c.event("stopped");
  assert.deepEqual([body.reason, body.hitBreakpointIds], ["data breakpoint", [watch.id]]);
  assert.match(body.description, /-3 → 4/);
  assert.equal((await c.stack())[0].line, 5);
  await c.request("setDataBreakpoints", {breakpoints: []});
  await c.request("continue", {threadId: 1});
  await c.event("terminated");
  assert.equal(c.stdout, "ready\n4\n");
});
