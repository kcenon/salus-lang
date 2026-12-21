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
    if (options.files) {
      // 여러 파일 트리이다. 키는 디렉터리 기준 상대 경로이고 entry가 디버그할 시작 파일(또는 .salproj)이다.
      for (const [name, text] of Object.entries(options.files)) {
        fs.mkdirSync(path.dirname(path.join(this.directory, name)), { recursive: true });
        fs.writeFileSync(path.join(this.directory, name), text);
      }
      this.program = path.join(this.directory, options.entry);
    } else {
      this.program = path.join(this.directory, "시험 'file'.sal");
      fs.writeFileSync(this.program, "\uFEFF" + lines.join("\r\n") + "\r\n");
    }
    this.pending = [];
    this.history = [];
    this.bus = new EventEmitter();
    this.seq = 0;
    this.stdout = "";
    this.stderr = "";
    this.panics = options.panics;
    const Session = options.Session || SalusDebugSession;
    this.session = new Session({
      run: options.run,
      send: message => {
        this.history.push(message);
        this.pending.push(message);
        this.bus.emit("message");
      },
      launch: config => {
        const { program, schedulePath, scheduleInput, scheduleFingerprint, replayFile, replayInput, recordFile, keepSources,
          sourcesFrom, resumeRecordFile, resumeKeepSources, authenticateSources, requireSourceAuth, showStrings } = config;
        // 실행 기록 재생은 확장과 같은 인수(replay FILE --source PROGRAM [--input FILE] [--sources-from DIR] --debug
        // --editor)로, 기록하는 세션은 debug --editor --record FILE [--keep-sources DIR]로 시작한다(recordings.cjs의
        // replayArgs·recordArgs). 재생 구성의 resumeRecordFile은 replayArgs와 같이 --editor 뒤의 --record다.
        // options.argv가 있으면 그 함수가 구성에서 만든 인수(이전 판 확장의 replayArgs 등)를 쓴다.
        // 키는 시험이 소유한 상태 디렉터리(options.state)에서만 쓴다.
        const args = options.argv ? options.argv(config) : replayFile
          ? ["replay", replayFile, "--source", program, ...(replayInput ? ["--input", replayInput] : []),
            ...(sourcesFrom ? ["--sources-from", sourcesFrom] : []),
            ...(requireSourceAuth ? ["--require-source-auth"] : []), "--debug", "--editor",
            ...(showStrings ? ["--show-strings"] : []),
            ...(resumeRecordFile ? ["--record", resumeRecordFile] : []),
            ...(resumeKeepSources ? ["--keep-sources", resumeKeepSources] : []),
            ...(authenticateSources ? ["--authenticate-sources"] : [])]
          : ["debug", "--editor", ...(showStrings ? ["--show-strings"] : []), ...(recordFile ? ["--record", recordFile] : []),
            ...(keepSources ? ["--keep-sources", keepSources] : []),
            ...(authenticateSources ? ["--authenticate-sources"] : []),
            ...(schedulePath ? ["--schedule-path", schedulePath] : []),
            ...(scheduleFingerprint ? ["--expect-replay", scheduleFingerprint] : []),
            ...(scheduleInput ? ["--input", scheduleInput] : []), program];
        this.child = spawn(options.binary || binary, [...(options.prefix || []), ...args],
          { stdio: ["pipe", "pipe", "pipe", "pipe", "pipe"],
            env: options.state ? { ...process.env, XDG_STATE_HOME: options.state } : process.env });
        this.child.stdout.setEncoding("utf8").on("data", text => { this.stdout += text; });
        this.child.stderr.setEncoding("utf8").on("data", text => { this.stderr += text; });
        if (options.observeBridge) this.child.stdio[4].on("data", options.observeBridge);
        options.onSpawn?.(this.child);
        if (options.observeCommands) {
          const commands = this.child.stdio[3];
          const write = commands.write.bind(commands);
          commands.write = (chunk, ...rest) => { options.observeCommands(chunk); return write(chunk, ...rest); };
        }
        // null은 대화형 입력을 열어 두고, 입력이 없으면 데이터 없이 EOF만 보낸다. 빈 문자열도 쓰기로 처리되어 일찍
        // 끝난 자식에게 EPIPE를 낼 수 있으므로 end("")를 쓰지 않는다. 실제 입력의 전달 오류는 숨기지 않는다.
        if (options.input !== null) options.input ? this.child.stdin.end(options.input) : this.child.stdin.end();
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
  assert.ok(!c.history.some(m => m.event === "output" && m.body.output.includes("Could not evaluate breakpoint condition")));
});

test("invalid, protected and effectful conditions stay unverified; a false condition still permits stepping", async t => {
  const c = new Client(t, visits, { panics: true });
  await c.start([], true);
  await c.event("stopped");
  const invalid = [
    [{ condition: "id == id" }, /bool, i32, and f64/], [{ condition: "note == note" }, /bool, i32, and f64/],
    [{ condition: "unknown > 0" }, /scope/], [{ condition: "mass > 1[s]" }, /units/i],
    [{ condition: "n + 1" }, /bool/], [{ condition: "io::read_line()" }, /scalar/],
    [{ condition: "false && io::read_line()" }, /scalar/], [{ condition: "true || id == id" }, /bool, i32, and f64/],
    [{ condition: 'note == "DO-NOT-ECHO"' }, /scalar/], [{ condition: "n >" }, /syntax/],
    [{ hitCondition: "%0" }, /Hit count/], [{ hitCondition: "2147483648" }, /Hit count/]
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
  assert.match(breakpoints.at(-2).message, /single line/);
  assert.match(breakpoints.at(-1).message, /too long/);
  assert.equal((await c.step("stepIn")).reason, "step");
  assert.equal((await c.stack())[0].line, 3);
  await c.request("continue", { threadId: 1 });
  assert.equal((await c.event("exited")).body.exitCode, 0);
  await c.event("terminated");
  assert.equal(c.history.filter(m => m.event === "output" && m.body.output.includes("Could not evaluate breakpoint condition")).length, 1);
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
  assert.match(info.description, /zero/);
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
  assert.match((await c.request("exceptionInfo", {threadId: 1})).description, /unwinding/);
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
  assert.match((await c.event("stopped")).body.text, /deadlock/);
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
      assert.match((await c.event("stopped")).body.text, /input/);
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
  assert.match(stop.description, /41 -> 73/);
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
  assert.match(body.description, /-3 -> 4/);
  assert.equal((await c.stack())[0].line, 5);
  await c.request("setDataBreakpoints", {breakpoints: []});
  await c.request("continue", {threadId: 1});
  await c.event("terminated");
  assert.equal(c.stdout, "ready\n4\n");
});

// -- 로컬 모듈을 연결한 프로그램 ------------------------------------------------------
// review/g2-coverage/linked의 ward/left.sal과 ward/right.sal은 5행 5열에 같은 지역 이름 n을 가진 같은 문장이 있다.
// 조건은 한 파일에서만 참이 되게 골라, 줄 번호만 비교하는 잘못된 구현이 다른 파일에서 멈추면 실패하게 한다.

const reviewLinked = path.resolve(__dirname, "../../../review/g2-coverage/linked");
const BASELINE = "b0e89a860de3a1d7945bde528f8d81ce00d273d7"; // 연결 디버깅 이전 판의 어댑터와 컴파일러이다.
const positive = value => Number.isSafeInteger(value) && value > 0;
const sha256 = bytes => require("node:crypto").createHash("sha256").update(bytes).digest("hex");

function linkedTree(extra = {}) {
  const files = {};
  for (const name of ["app.sal", "unwind.sal", "tasks.sal", "ward/left.sal", "ward/right.sal", "care/res.sal", "care/clock.sal"])
    files[name] = fs.readFileSync(path.join(reviewLinked, name), "utf8");
  return { ...files, ...extra };
}

function writeTree(t, files) {
  const directory = fs.mkdtempSync(path.join(os.tmpdir(), "salus linked "));
  t.after(() => fs.rmSync(directory, { recursive: true, force: true }));
  for (const [name, text] of Object.entries(files)) {
    fs.mkdirSync(path.dirname(path.join(directory, name)), { recursive: true });
    fs.writeFileSync(path.join(directory, name), text);
  }
  return directory;
}

// FD 3/4를 직접 다루는 최소 클라이언트이다. 이벤트를 순서대로 하나씩 꺼낸다.
function rawBridge(t, program, args = [], tool = binary) {
  const child = spawn(tool, ["debug", "--editor", ...args, program], { stdio: ["pipe", "pipe", "pipe", "pipe", "pipe"] });
  const bridge = { child, stdout: "", stderr: "", lines: [], queue: [], waiters: [] };
  child.stdout.setEncoding("utf8").on("data", text => { bridge.stdout += text; });
  child.stderr.setEncoding("utf8").on("data", text => { bridge.stderr += text; });
  child.stdio[3].on("error", () => {});
  child.stdin.end();
  bridge.exited = new Promise((resolve, reject) => { child.once("error", reject); child.once("close", resolve); });
  const reader = require("node:readline").createInterface({ input: child.stdio[4], crlfDelay: Infinity });
  reader.on("line", line => {
    bridge.lines.push(line);
    const message = JSON.parse(line);
    const waiter = bridge.waiters.shift();
    if (waiter) waiter(message);
    else bridge.queue.push(message);
  });
  bridge.next = () => new Promise((resolve, reject) => {
    if (bridge.queue.length) return resolve(bridge.queue.shift());
    const timer = setTimeout(() => reject(new Error("bridge event timed out after " + bridge.lines.slice(-2).join(" | "))), 7000);
    bridge.waiters.push(message => { clearTimeout(timer); resolve(message); });
  });
  bridge.send = text => child.stdio[3].write(text + "\n");
  t.after(() => child.kill());
  return bridge;
}

test("a linked program refuses a bridge client that never acknowledges the source table before any effect", async t => {
  const directory = writeTree(t, linkedTree());
  const bridge = rawBridge(t, path.join(directory, "app.sal"));
  const ready = await bridge.next();
  assert.deepEqual([ready.event, ready.linkedSources, ready.hotReload], ["ready", 4, false]);
  // 이전 클라이언트가 이해하는 lines는 여전히 시작 소스의 줄뿐이다.
  assert.deepEqual(ready.lines, [5, 8, 9, 10, 11]);
  bridge.send("panic on");
  bridge.send("go");
  assert.equal(await bridge.exited, 1);
  assert.equal(bridge.stdout, "");
  assert.match(bridge.stderr, /app\.sal:2:8: \[E_MODULE_UNSUPPORTED\] this editor debugger cannot show the files/);
  assert.ok(bridge.lines.every(line => !/"event":"(site|panic|source|text)"/.test(line)), bridge.lines.join("\n"));
});

test("the linked bridge streams each loaded source in bounded chunks and binds rules per file", async t => {
  // 원문 청크 경계가 UTF-8 글자 가운데에 걸리도록 끝에 3바이트 글자를 길게 붙인다. 줄 번호는 바뀌지 않는다.
  const padded = fs.readFileSync(path.join(reviewLinked, "ward/right.sal"), "utf8") + "// " + "가".repeat(3000) + "\n";
  const directory = writeTree(t, linkedTree({ "ward/right.sal": padded }));
  const file = name => path.join(directory, name);
  const bridge = rawBridge(t, file("app.sal"));
  assert.equal((await bridge.next()).linkedSources, 4);
  bridge.send("sources 1");
  const sources = [];
  for (let i = 0; i < 4; ++i) sources.push(await bridge.next());
  assert.deepEqual(sources.map(s => [s.event, s.id, s.path, s.module]), [
    ["source", 0, file("app.sal"), ""], ["source", 1, file("ward/left.sal"), "ward.left"],
    ["source", 2, file("care/res.sal"), "care.res"], ["source", 3, file("ward/right.sal"), "ward.right"]]);
  for (const s of sources) {
    const bytes = fs.readFileSync(s.path);
    assert.deepEqual([s.hash, s.size], [sha256(bytes), bytes.length]);
    assert.equal(s.pathEncoding, undefined);
  }
  assert.deepEqual(sources[0].lines, [5, 8, 9, 10, 11]);
  assert.deepEqual(sources[1].lines, sources[3].lines);
  assert.ok(sources[1].lines.includes(5));
  bridge.send("text 3");
  const chunks = [];
  for (let received = 0; received < sources[3].size;) {
    const chunk = await bridge.next();
    assert.deepEqual([chunk.event, chunk.id, chunk.offset], ["text", 3, received]);
    chunks.push(Buffer.from(chunk.data, "base64"));
    received += chunks.at(-1).length;
  }
  assert.ok(chunks.length > 2);
  assert.ok(bridge.lines.every(line => line.length < 4200));
  assert.equal(Buffer.concat(chunks).toString("utf8"), padded);
  // 같은 n == 3 조건을 두 파일의 5행에 각각 건다. res.sal 5행(소멸자)에는 n이 없다.
  for (const [id, where] of [[1, "1:5"], [2, "3:5"], [3, "2:5"], [4, "0:7"]]) bridge.send(`bp ${id} ${where}\th\tcn == 3`);
  const bound = [];
  for (let i = 0; i < 4; ++i) bound.push(await bridge.next());
  assert.deepEqual(bound.map(b => [b.event, b.id, b.problem]),
    [["bound", 1, ""], ["bound", 2, ""], ["bound", 3, "scope"], ["bound", 4, "line"]]);
  bridge.send("go");
  const matched = [];
  let stack;
  for (;;) {
    const message = await bridge.next();
    if (message.event === "taskEnd") break;
    assert.equal(message.event, "site");
    assert.ok(Number.isInteger(message.source), JSON.stringify(message));
    if (message.line === 5 && message.lineEntry && [1, 3].includes(message.source)) {
      bridge.send("match");
      const { ids } = await bridge.next();
      matched.push([message.source, ids]);
      if (ids.length) {
        bridge.send("stack");
        stack = await bridge.next();
      }
    }
    bridge.send("go");
  }
  assert.deepEqual(matched, [[1, []], [3, [2]]]);
  assert.deepEqual(stack.frames.map(f => [f.name, f.source, f.line, f.column]),
    [["ward.right::twice", 3, 5, 5], ["main", 0, 11, 5]]);
  assert.deepEqual(stack.frames[0].locals.map(l => [l.name, l.value]), [["n", "3"]]);
  assert.equal(await bridge.exited, 0);
  assert.equal(bridge.stdout, "body\n");
});

test("the linked bridge answers only for loaded source numbers and has no path-reading command", async t => {
  const directory = writeTree(t, linkedTree());
  for (const request of ["text 4", "text " + path.join(directory, "care/clock.sal"), "text -1"]) {
    const bridge = rawBridge(t, path.join(directory, "app.sal"));
    await bridge.next();
    bridge.send("sources 1");
    for (let i = 0; i < 4; ++i) await bridge.next();
    bridge.send(request);
    // 계약 밖의 요청은 프로그램을 시작하지 않고 세션을 끝낸다.
    assert.equal(await bridge.exited, 0);
    assert.equal(bridge.stdout, "");
    assert.ok(bridge.lines.every(line => !line.includes('"event":"text"')));
  }
});

// launch 응답 전에 각 파일의 중단점을 설정한다. VS Code가 시작할 때 저장된 모든 중단점을 보내는 순서와 같다.
async function startLinked(c, files, launchOptions = {}) {
  await c.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
  const launch = c.raw("launch", { program: c.program, ...launchOptions });
  await c.event("initialized");
  const early = {};
  for (const [name, specs] of Object.entries(files)) {
    early[name] = (await c.request("setBreakpoints", { source: { path: path.join(c.directory, name) }, breakpoints: specs })).breakpoints;
  }
  if (c.panics) await c.request("setExceptionBreakpoints", { filters: ["panic"] });
  await c.request("configurationDone");
  const response = await launch;
  assert.equal(response.success, true, response.message);
  return early;
}

const frames = stack => stack.map(f => [f.name, f.source.path, f.line, f.column]);

test("VS Code breakpoints in two modules with the same line, column and local names stay file-specific", async t => {
  const c = new Client(t, null, { files: linkedTree(), entry: "app.sal" });
  const file = name => path.join(c.directory, name);
  const early = await startLinked(c, {
    "app.sal": [{ line: 5 }], "ward/left.sal": [{ line: 5, condition: "n == 3" }],
    "ward/right.sal": [{ line: 5, condition: "n == 3" }], "care/clock.sal": [{ line: 15 }]
  });
  for (const list of Object.values(early)) {
    assert.deepEqual(list.map(b => [b.verified, b.message]), [[false, "Preparing program..."]]);
  }
  const ids = Object.fromEntries(Object.entries(early).map(([name, [b]]) => [name, b.id]));
  const first = await c.event("stopped");
  assert.deepEqual(first.body.hitBreakpointIds, [ids["app.sal"]]);
  const latest = id => c.history.filter(m => m.event === "breakpoint" && m.body.breakpoint.id === id).at(-1).body.breakpoint;
  for (const name of ["app.sal", "ward/left.sal", "ward/right.sal"]) assert.equal(latest(ids[name]).verified, true, name);
  assert.deepEqual([latest(ids["care/clock.sal"]).verified, latest(ids["care/clock.sal"]).message],
    [false, "File is not part of this debug session."]);
  assert.deepEqual(frames(await c.stack()), [["twice", file("app.sal"), 5, 5], ["main", file("app.sal"), 11, 5]]);
  // 바뀐 바이트가 없으면 같은 판이다(여러 파일 핫 리로드는 아래 시험들).
  assert.deepEqual(await c.request("salus/reload"), { status: "unchanged", revision: 1 });
  // 왼쪽 모듈의 같은 줄은 n == 2로 지나간다. 줄 번호만 비교하면 여기서 멈춘다.
  const second = (await c.step("continue"));
  assert.deepEqual(second.hitBreakpointIds, [ids["ward/right.sal"]]);
  const stack = await c.stack();
  assert.deepEqual(frames(stack), [["ward.right::twice", file("ward/right.sal"), 5, 5], ["main", file("app.sal"), 11, 5]]);
  assert.equal(stack[0].source.sourceReference, undefined);
  assert.equal((await c.locals(stack[0])).values.n, "3");
  // 파일마다 목록을 바꾼다. 남긴 규칙의 id는 그대로이다.
  assert.deepEqual((await c.request("setBreakpoints", { source: { path: file("ward/left.sal") }, breakpoints: [] })).breakpoints, []);
  const kept = await c.request("setBreakpoints", { source: { path: file("ward/right.sal") }, breakpoints: [{ line: 5, condition: "n == 3" }] });
  assert.deepEqual(kept.breakpoints.map(b => [b.id, b.verified]), [[ids["ward/right.sal"], true]]);
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.equal(c.history.filter(m => m.event === "stopped").length, 2);
  assert.equal(c.history.find(m => m.event === "exited").body.exitCode, 0);
  assert.equal(c.stdout, "body\n");
});

// ----- 여러 파일 핫 리로드(리비전별 소스 표 판 1) -----------------------------------------------------------------
// 두 모듈은 같은 줄·열에 같은 함수 이름과 지역 이름을 쓴다. 판을 섞으면 다른 모듈의 원문이나 줄에서 멈춘다.
const twinModule = name => `module ward.${name};\n\nexport fn twice(n: i32) -> i32 {\n    let k: i32 = n + n;\n    k\n}\n`;
const twinTree = () => ({
  "app.sal": "module app;\nimport ward.left;\nimport ward.right;\nfn main() {\n" +
    "    io::println(left::twice(1));\n    io::println(right::twice(1));\n" +
    "    io::println(left::twice(2));\n    io::println(right::twice(2));\n}\n",
  "ward/left.sal": twinModule("left"), "ward/right.sal": twinModule("right"), "ward/unused.sal": twinModule("unused")
});

test("a linked reload applies saved edits of two modules as one revision and the stopped frame keeps its original text", async t => {
  const commands = [];
  const c = new Client(t, null, { files: twinTree(), entry: "app.sal",
    observeCommands: text => commands.push(...String(text).split("\n").filter(Boolean)) });
  const file = name => path.join(c.directory, name);
  const original = { left: fs.readFileSync(file("ward/left.sal"), "utf8"), right: fs.readFileSync(file("ward/right.sal"), "utf8") };
  const early = await startLinked(c, { "ward/left.sal": [{ line: 5 }], "ward/right.sal": [{ line: 5, condition: "n == 2" }] });
  const participants = c.history.find(m => m.event === "salus/sources").body.files.map(f => f.path);
  assert.deepEqual(participants, [file("app.sal"), file("ward/left.sal"), file("ward/right.sal")]);
  assert.deepEqual(commands.slice(0, 2), ["sources 1", "revisions 1"]);
  await c.event("stopped");
  assert.deepEqual(frames(await c.stack()), [["ward.left::twice", file("ward/left.sal"), 5, 5], ["main", file("app.sal"), 5, 5]]);
  assert.deepEqual(await c.request("salus/reload"), { status: "unchanged", revision: 1 });
  fs.writeFileSync(file("ward/left.sal"), original.left.replace("n + n", "n * 10"));
  fs.writeFileSync(file("ward/right.sal"), original.right.replace("n + n", "n * 100"));
  assert.deepEqual(await c.request("salus/reload"), { status: "applied", revision: 2 });
  const reloads = commands.filter(line => line.startsWith("reload "));
  assert.equal(reloads.length, 2);
  // 조건 규칙은 새 판에 같은 파일의 같은 줄로 다시 건다. 다른 모듈의 같은 줄 번호로 옮기지 않는다.
  assert.ok(commands.slice(commands.indexOf(reloads[1])).some(line => /^bp \d+ 2:5\th\tcn == 2$/.test(line)), commands.join("\n"));
  const [active, caller] = await c.stack();
  assert.equal(active.name, "ward.left::twice");
  assert.equal(active.source.name, "left.sal (at debug start)");
  assert.equal((await c.request("source", { sourceReference: active.source.sourceReference })).content, original.left);
  assert.deepEqual([caller.source.path, caller.source.sourceReference], [file("app.sal"), undefined]);
  assert.equal((await c.locals(active)).values.k, "2");
  // right::twice(1)은 새 판(n * 100)이고 조건 n == 2가 거짓이다. 다음 정지는 새 판의 left::twice(2)다.
  assert.deepEqual((await c.step("continue")).hitBreakpointIds, [early["ward/left.sal"][0].id]);
  const [fresh] = await c.stack();
  assert.deepEqual([fresh.source.path, fresh.source.sourceReference, fresh.line, fresh.column], [file("ward/left.sal"), undefined, 5, 5]);
  assert.equal((await c.locals(fresh)).values.k, "20");
  assert.deepEqual((await c.step("continue")).hitBreakpointIds, [early["ward/right.sal"][0].id]);
  assert.equal((await c.locals((await c.stack())[0])).values.k, "200");
  // 공개하지 않은 (판, 파일)의 참조는 열지 않는다.
  assert.equal((await c.raw("source", { sourceReference: 2 * 3 + 2 })).success, false);
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.equal(c.stdout, "2\n100\n20\n200\n");
});

test("failed linked reloads change no code, breakpoint or source and a corrected save applies once", async t => {
  const c = new Client(t, null, { files: twinTree(), entry: "app.sal" });
  const file = name => path.join(c.directory, name);
  const right = fs.readFileSync(file("ward/right.sal"), "utf8");
  await startLinked(c, { "ward/left.sal": [{ line: 5 }] });
  await c.event("stopped");
  const refuse = async (edit, pattern) => {
    edit();
    const answer = await c.raw("salus/reload");
    assert.equal(answer.success, false);
    assert.match(answer.message, pattern);
  };
  // 새 바이트의 오류 위치는 그 파일의 이름과 줄·UTF-16 열이다(보조 평면 문자 하나는 두 단위).
  await refuse(() => fs.writeFileSync(file("ward/right.sal"), right.replace("let k: i32 = n + n;", "/* 😀 */ let k: i32 = n +;")),
    /Modified source failed checks\. \[E_SYNTAX\] right\.sal line 4 column 30/);
  await refuse(() => fs.writeFileSync(file("ward/right.sal"), right.replace("export fn", "fn")), /Restart the debug session/);
  await refuse(() => fs.writeFileSync(file("ward/right.sal"), right.replace("module ward.right;", "module ward.right;\nimport ward.unused;")),
    /Linked file set, module names, imports, or load order changed/);
  await refuse(() => fs.rmSync(file("ward/right.sal")), /\[E_MODULE_NOT_FOUND\] app\.sal line 3 column 8/);
  // 실패한 시도는 판·원문·정지 위치를 바꾸지 않는다. 같은 정지에서 고친 저장을 적용한다.
  const [kept] = await c.stack();
  assert.deepEqual([kept.name, kept.line, kept.source.path, kept.source.sourceReference], ["ward.left::twice", 5, file("ward/left.sal"), undefined]);
  fs.writeFileSync(file("ward/right.sal"), right.replace("n + n", "n - 1"));
  assert.deepEqual(await c.request("salus/reload"), { status: "applied", revision: 2 });
  await c.request("continue", { threadId: 1 });
  await c.event("stopped");
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.equal(c.stdout, "2\n0\n4\n1\n");
});

test("a linked reload is stale when the compiler reads bytes other than the ones the adapter confirmed", async t => {
  const c = new Client(t, null, { files: twinTree(), entry: "app.sal", observeCommands: text => {
    // 어댑터가 읽고 식별값을 계산한 뒤, 처리계가 읽기 전에 다른 저장이 끼어든다.
    if (String(text).startsWith("reload ")) fs.writeFileSync(path.join(c.directory, "ward/left.sal"), twinModule("left").replace("n + n", "n * 3"));
  } });
  await startLinked(c, { "ward/left.sal": [{ line: 5 }] });
  await c.event("stopped");
  fs.writeFileSync(path.join(c.directory, "ward/left.sal"), twinModule("left").replace("n + n", "n * 7"));
  const stale = await c.raw("salus/reload");
  assert.deepEqual([stale.success, stale.message], [false, "The file changed again after saving. Re-apply edits."]);
  await c.request("continue", { threadId: 1 });
  await c.event("stopped");
  assert.equal((await c.locals((await c.stack())[0])).values.k, "4");
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.equal(c.stdout, "2\n2\n4\n4\n");
});

test("a linked reload whose compiler ends before answering is never reported as applied", async t => {
  const c = new Client(t, null, { files: twinTree(), entry: "app.sal", observeCommands: text => {
    if (String(text).startsWith("reload ")) c.child.kill("SIGKILL");
  } });
  await startLinked(c, { "ward/left.sal": [{ line: 5 }] });
  await c.event("stopped");
  fs.writeFileSync(path.join(c.directory, "ward/left.sal"), twinModule("left").replace("n + n", "n * 10"));
  const answer = await c.raw("salus/reload");
  assert.deepEqual([answer.success, answer.message], [false, "Debug session ended before apply completed."]);
  await c.event("terminated");
  assert.equal(c.history.some(m => m.command === "salus/reload" && m.success), false);
  assert.equal(c.history.some(m => m.event === "invalidated"), false);
});

// 로더의 같은 논리 경로 ward/pump.sal이 가리키는 실제 파일이 바뀌는 경우다. 적용하거나 같은 바이트를 확인한 뒤에는 지금
// 가리키는 파일이 참여 파일이고 그 경로로 처음 건 중단점도 이 세션의 소스가 된다. 이미 소스로 정한 요청 경로는 원래 소스
// 번호와 적중 횟수를 그대로 쓴다. 저장 시 적용은 적용 전에도 링크가 지금 가리키는 파일의 저장에만 반응한다.
const { participates } = require("../src/debug-adapter.cjs");
test("a retargeted module link is followed by reload, auto-save eligibility and breakpoints without moving bound rules", async t => {
  const pump = n => `module ward.pump;\nexport fn pick(n: i32) -> i32 {\n    let answer = n + ${n};\n    answer\n}\n`;
  const c = new Client(t, null, { entry: "app.sal", files: {
    "app.sal": "module app;\nimport ward.pump;\nfn main() {\n    io::println(pump::pick(1));\n" +
      "    io::println(pump::pick(2));\n    io::println(pump::pick(3));\n}\n",
    "first.sal": pump(1), "second.sal": pump(20), "copy.sal": pump(20), "other.sal": "module unrelated;\n" } });
  const file = name => path.join(c.directory, name);
  const link = file("ward/pump.sal");
  fs.mkdirSync(path.dirname(link));
  fs.symlinkSync(file("first.sal"), link);
  const retarget = name => { fs.rmSync(link); fs.symlinkSync(file(name), link); };
  await startLinked(c, {}, { stopOnEntry: true });
  await c.event("stopped");
  const announced = () => c.history.filter(m => m.event === "salus/sources").at(-1).body.files;
  const eligible = () => ["ward/pump.sal", "first.sal", "second.sal", "copy.sal", "other.sal"].map(name => participates(announced(), file(name)));
  assert.deepEqual(eligible(), [true, true, false, false, false]);
  // 링크만 바꾼 저장도 적용 전에 새 대상의 저장을 참여로 본다(첫 자동 적용). 이전 대상은 더는 해당하지 않는다.
  retarget("second.sal");
  assert.deepEqual(eligible(), [true, false, true, false, false]);
  const rules = [{ line: 3, hitCondition: "2" }, { line: 4, hitCondition: "1" }];
  const [early, pause] = (await c.request("setBreakpoints", { source: { path: file("second.sal") }, breakpoints: rules })).breakpoints;
  for (const b of [early, pause]) assert.deepEqual([b.verified, b.message], [false, "File is not part of this debug session."]);
  const announcements = c.history.filter(m => m.event === "salus/sources").length;
  assert.deepEqual(await c.request("salus/reload"), { status: "applied", revision: 2 });
  assert.equal(c.history.filter(m => m.event === "salus/sources").length, announcements + 1);
  assert.equal(announced().find(f => f.path === link).real, fs.realpathSync.native(file("second.sal")));
  // 세션 파일이 된 경로의 조건 규칙을 새 판에 걸고, 처리계가 확인하면 확인됨으로 알린다.
  await c.take("migrated breakpoint", m => m.event === "breakpoint" && m.body.breakpoint.id === early.id && m.body.breakpoint.verified);
  // pick(1)은 3행의 첫 방문이라 지나가고 4행에서 멈춘다. 같은 바이트의 다른 파일로 링크를 바꾸면 판은 그대로다.
  assert.deepEqual((await c.step("continue")).hitBreakpointIds, [pause.id]);
  retarget("copy.sal");
  assert.deepEqual(await c.request("salus/reload"), { status: "unchanged", revision: 2 });
  assert.deepEqual(eligible(), [true, false, false, true, false]);
  // 이미 소스로 정한 second.sal 경로의 재전송은 같은 규칙(id·적중 횟수)이다. 두 번째 방문에서 멈추면 횟수가 이어졌다.
  const again = (await c.request("setBreakpoints", { source: { path: file("second.sal") }, breakpoints: rules })).breakpoints;
  assert.deepEqual(again.map(b => [b.id, b.verified]), [[early.id, true], [pause.id, true]]);
  const second = await c.step("continue");
  assert.deepEqual(second.hitBreakpointIds, [early.id]);
  const [frame] = await c.stack();
  assert.deepEqual([frame.name, frame.source.path, frame.line], ["ward.pump::pick", link, 3]);
  assert.equal((await c.request("evaluate", { expression: "n", frameId: frame.id, context: "watch" })).result, "2");
  (await c.request("setBreakpoints", { source: { path: file("second.sal") }, breakpoints: [] })).breakpoints;
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.equal(c.stdout, "21\n22\n23\n");
});

// 링크를 잠시 지웠거나 대상이 없는 링크로 바꾼 동안에는 로더가 그 경로로 어느 파일도 읽지 못한다. 그때 이전 대상(first.sal)의
// 저장은 참여가 아니다(마지막으로 알린 실제 경로로 대신 판정하지 않는다). 로더의 어휘 경로 자체의 저장은 계속 참여다. 새
// 파일로 링크를 복구하면 그 저장만 참여가 되고 적용한 판이 새 본문을 실행한다.
test("a deleted or dangling module link stops matching its previous target until the link is restored", async t => {
  const pump = n => `module ward.pump;\nexport fn pick(n: i32) -> i32 {\n    let answer = n + ${n};\n    answer\n}\n`;
  const c = new Client(t, null, { entry: "app.sal", files: {
    "app.sal": "module app;\nimport ward.pump;\nfn main() {\n    io::println(pump::pick(1));\n    io::println(pump::pick(2));\n}\n",
    "first.sal": pump(1) } });
  const file = name => path.join(c.directory, name);
  const link = file("ward/pump.sal");
  fs.mkdirSync(path.dirname(link));
  fs.symlinkSync(file("first.sal"), link);
  await startLinked(c, {}, { stopOnEntry: true });
  await c.event("stopped");
  const announced = () => c.history.filter(m => m.event === "salus/sources").at(-1).body.files;
  const eligible = () => ["ward/pump.sal", "first.sal", "fresh.sal"].map(name => participates(announced(), file(name)));
  assert.deepEqual(eligible(), [true, true, false]);
  fs.rmSync(link);
  assert.deepEqual(eligible(), [true, false, false]);
  fs.symlinkSync(file("missing.sal"), link);
  assert.deepEqual(eligible(), [true, false, false]);
  fs.rmSync(link);
  fs.writeFileSync(file("fresh.sal"), pump(30));
  fs.symlinkSync(file("fresh.sal"), link);
  assert.deepEqual(eligible(), [true, false, true]);
  assert.deepEqual(await c.request("salus/reload"), { status: "applied", revision: 2 });
  assert.equal(announced().find(f => f.path === link).real, fs.realpathSync.native(file("fresh.sal")));
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.equal(c.stdout, "31\n32\n");
});

// 서로 다른 두 모듈의 같은 이름 파일(west/common.sal, east/common.sal)의 같은 행·UTF-16 열 오류는 논리 모듈 이름으로
// 구별한다. 파일 이름이 유일하면 이전 표시 그대로다.
test("compile errors in two same-named module files at the same UTF-16 position name their logical modules", async t => {
  const common = (side, value) => `﻿module ${side}.common;\r\nexport fn value() -> i32 {\r\n    /* 한😀 */ ${value}\r\n}\r\n`;
  const files = { "app.sal": "module app;\nimport west.door;\nimport east.room;\nfn main() {\n" +
    "    io::println(door::read());\n    io::println(room::read());\n}\n" };
  for (const [side, via, value] of [["west", "door", 11], ["east", "room", 22]]) {
    files[`${side}/${via}.sal`] = `module ${side}.${via};\nimport ${side}.common;\nexport fn read() -> i32 { common::value() }\n`;
    files[`${side}/common.sal`] = common(side, value);
  }
  const c = new Client(t, null, { files, entry: "app.sal" });
  await startLinked(c, {}, { stopOnEntry: true });
  await c.event("stopped");
  const messages = [];
  for (const [side, value] of [["west", 11], ["east", 22]]) {
    const target = path.join(c.directory, side, "common.sal");
    fs.writeFileSync(target, common(side, "no_value()"));
    const answer = await c.raw("salus/reload");
    assert.equal(answer.success, false);
    messages.push(answer.message);
    fs.writeFileSync(target, common(side, value));
  }
  assert.deepEqual(messages, ["west.common", "east.common"].map(module =>
    `Modified source failed checks. [E_NAME] common.sal (${module}) line 3 column 15`));
  fs.writeFileSync(path.join(c.directory, "west/door.sal"), files["west/door.sal"].replace("common::value()", "unknown()"));
  assert.match((await c.raw("salus/reload")).message, /\[E_NAME\] door\.sal line 3 column \d+$/);
  fs.writeFileSync(path.join(c.directory, "west/door.sal"), files["west/door.sal"]);
  assert.deepEqual(await c.request("salus/reload"), { status: "unchanged", revision: 1 });
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.equal(c.stdout, "11\n22\n");
});

// 처리계가 같은 바이트(unchanged)라고 답해도 어댑터가 읽은 후보의 지문이 현재 판과 다르면 그 답을 믿지 않는다. 적용했거나
// 바뀌지 않았다고 알리지 않고 세션을 끝낸다(대역 브리지).
test("an unchanged reply for a candidate that differs from the current revision is never reported as a success", async t => {
  const directory = writeTree(t, twinTree());
  const files = ["app.sal", "ward/left.sal", "ward/right.sal"].map(name => path.join(directory, name));
  const texts = files.map(name => fs.readFileSync(name));
  const framed = Buffer.concat([Buffer.from("salus-linked-sources-v1\n"), ...texts.flatMap(b => [Buffer.from(b.length + ":"), b])]);
  const combined = sha256(framed);
  const script = path.join(directory, "bridge.cjs");
  fs.writeFileSync(script, `
const fs = require("node:fs");
const send = event => fs.writeSync(4, JSON.stringify(event) + "\\n");
const files = ${JSON.stringify(files)}, hashes = ${JSON.stringify(texts.map(sha256))}, sizes = ${JSON.stringify(texts.map(b => b.length))};
send({event: "ready", breakpointRules: true, panicBreakpoints: true, dataBreakpoints: true, hotReload: false, revision: 1,
  hash: "${combined}", lines: [5], linkedSources: 3, linkedReload: 1});
let buffer = "";
fs.createReadStream(null, {fd: 3, encoding: "utf8"}).on("data", text => {
  buffer += text;
  for (let end; (end = buffer.indexOf("\\n")) >= 0; buffer = buffer.slice(end + 1)) {
    const line = buffer.slice(0, end);
    if (line === "sources 1") files.forEach((p, id) => send({event: "source", id, path: p, module: ["", "ward.left", "ward.right"][id],
      hash: hashes[id], size: sizes[id], lines: id ? [4, 5] : [5]}));
    if (line === "go") send({event: "site", task: 1, frame: 1, depth: 1, source: 0, line: 5, column: 5, lineEntry: true});
    if (line === "stack") send({event: "stack", frames: [{id: 1, name: "main", source: 0, line: 5, column: 5, locals: []}]});
    if (line.startsWith("reload ")) send({event: "reloaded", status: "unchanged", revision: 1, hash: "${combined}", lines: [5]});
  }
});`);
  const c = new Client(t, null, { files: { "app.sal": texts[0].toString() }, entry: "app.sal", binary: process.execPath, prefix: [script] });
  c.program = files[0];
  await startLinked(c, {}, { stopOnEntry: true });
  await c.event("stopped");
  fs.writeFileSync(files[1], twinModule("left").replace("n + n", "n * 10"));
  const answer = await c.raw("salus/reload");
  assert.deepEqual([answer.success, answer.message], [false, "Debug session ended before apply completed."]);
  await c.event("terminated");
  assert.equal(c.history.some(m => m.command === "salus/reload" && m.success), false);
});

test("a deleted module keeps the historic text of each revision for the frames that ran it", async t => {
  const c = new Client(t, null, { files: twinTree(), entry: "app.sal" });
  const file = name => path.join(c.directory, name);
  await startLinked(c, { "ward/left.sal": [{ line: 5 }] });
  await c.event("stopped");
  const edited = twinModule("left").replace("n + n", "n * 10");
  fs.writeFileSync(file("ward/left.sal"), edited);
  assert.equal((await c.request("salus/reload")).revision, 2);
  await c.request("continue", { threadId: 1 });
  await c.event("stopped");
  fs.rmSync(file("ward/left.sal"));
  const [frame] = await c.stack();
  assert.equal(frame.source.name, "left.sal (revision 2)");
  assert.equal(frame.source.sourceReference, 3 + 1 + 1);
  assert.equal((await c.request("source", { sourceReference: frame.source.sourceReference })).content, edited);
  const pinned = await c.request("setBreakpoints", { source: frame.source, breakpoints: [{ line: 4 }] });
  assert.equal(pinned.breakpoints[0].verified, false);
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.equal(c.stdout, "2\n2\n20\n4\n");
});

test("a linked reload works under a directory named with a literal ${...} and non-ASCII text", async t => {
  const base = "${workspaceFolder} 연결/";
  const files = Object.fromEntries(Object.entries(twinTree()).map(([name, text]) => [base + name, text]));
  const c = new Client(t, null, { files, entry: base + "app.sal" });
  const left = path.join(c.directory, base, "ward/left.sal");
  await startLinked(c, { [base + "ward/left.sal"]: [{ line: 5 }] });
  await c.event("stopped");
  fs.writeFileSync(left, twinModule("left").replace("n + n", "n * 10"));
  assert.deepEqual(await c.request("salus/reload"), { status: "applied", revision: 2 });
  assert.equal((await c.stack())[0].source.name, "left.sal (at debug start)");
  await c.request("continue", { threadId: 1 });
  await c.event("stopped");
  const [fresh] = await c.stack();
  assert.deepEqual([fresh.source.path, fresh.source.sourceReference], [left, undefined]);
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.equal(c.stdout, "2\n2\n20\n4\n");
});

test("reloadOnSave participants are the loaded files, matched by their path or the real path they follow now", async t => {
  const directory = writeTree(t, twinTree());
  const real = fs.realpathSync.native(path.join(directory, "ward/left.sal"));
  const alias = path.join(directory, "alias.sal");
  fs.symlinkSync(path.join(directory, "ward/left.sal"), alias);
  const files = [{ path: path.join(directory, "app.sal"), real: fs.realpathSync.native(path.join(directory, "app.sal")) },
    { path: path.join(directory, "ward/left.sal"), real }];
  assert.equal(participates(files, path.join(directory, "ward", "..", "app.sal")), true);
  assert.equal(participates(files, alias), true);
  assert.equal(participates(files, path.join(directory, "ward/unused.sal")), false);
  assert.equal(participates(files, "ward/left.sal"), false);
  assert.equal(participates(undefined, path.join(directory, "app.sal")), false);
  // 어휘 경로를 지금 따라갈 수 없는 항목의 이전 실제 경로는 별칭 판정에 쓰지 않는다. 어휘 경로 자체는 그대로 참여다.
  const gone = [{ path: path.join(directory, "ward/gone.sal"), real }];
  assert.equal(participates(gone, alias), false);
  assert.equal(participates(gone, real), false);
  assert.equal(participates(gone, path.join(directory, "ward/gone.sal")), true);
});

// 직전 판(17cad04) 어댑터는 연결 세션에서 판을 협상하지 않는다. 이 처리계는 그 클라이언트에 새 판 명령·이벤트를 보내지
// 않으며, 이 어댑터는 판을 제안하지 않는 직전 처리계(SALUS_BASELINE_LINKED_RELOAD_COMPILER)와 이전처럼 거부한다.
const LINKED_RELOAD_BASELINE = "17cad04c4836cf53e52923fd22c030119ffa9dec";
test("linked hot reload is negotiated only between this adapter and this compiler", async t => {
  const repo = path.resolve(__dirname, "../../..");
  const old = spawnSync("git", ["-C", repo, "show", LINKED_RELOAD_BASELINE + ":editors/vscode/src/debug-adapter.cjs"]);
  if (old.status !== 0) return t.skip("the parent adapter needs the repository history");
  const directory = fs.mkdtempSync(path.join(os.tmpdir(), "salus parent adapter "));
  t.after(() => fs.rmSync(directory, { recursive: true, force: true }));
  fs.writeFileSync(path.join(directory, "debug-adapter.cjs"), old.stdout);
  const { SalusDebugSession: ParentSession } = require(path.join(directory, "debug-adapter.cjs"));
  const wire = [];
  const commands = [];
  const parent = new Client(t, null, { files: twinTree(), entry: "app.sal", Session: ParentSession,
    observeBridge: chunk => wire.push(String(chunk)), observeCommands: text => commands.push(...String(text).split("\n").filter(Boolean)) });
  await startLinked(parent, { "ward/left.sal": [{ line: 5 }] });
  await parent.event("stopped");
  fs.writeFileSync(path.join(parent.directory, "ward/left.sal"), twinModule("left").replace("n + n", "n * 10"));
  const refused = await parent.raw("salus/reload");
  assert.equal(refused.success, false);
  await parent.request("continue", { threadId: 1 });
  await parent.event("stopped");
  assert.equal((await parent.locals((await parent.stack())[0])).values.k, "4");
  await parent.request("continue", { threadId: 1 });
  await parent.event("terminated");
  assert.equal(parent.stdout, "2\n2\n4\n4\n");
  assert.ok(!commands.some(line => line.startsWith("revisions") || line.startsWith("reload")), commands.join("\n"));
  const events = wire.join("").trim().split("\n").map(line => JSON.parse(line));
  assert.equal(events.find(e => e.event === "ready").hotReload, false);
  assert.ok(events.every(e => e.revision === undefined || e.event === "ready") &&
    events.every(e => e.event !== "reloaded"), "the parent client never receives a new revision");
  const baseline = process.env.SALUS_BASELINE_LINKED_RELOAD_COMPILER;
  if (!baseline) return;
  const sent = [];
  const c = new Client(t, null, { files: twinTree(), entry: "app.sal", binary: baseline,
    observeCommands: text => sent.push(...String(text).split("\n").filter(Boolean)) });
  await startLinked(c, { "ward/left.sal": [{ line: 5 }] });
  await c.event("stopped");
  const answer = await c.raw("salus/reload");
  assert.deepEqual([answer.success, answer.message], [false, "This Salus binary does not support hot-reloading function bodies for multi-file programs. " +
    "Update Salus or restart the debug session to run edited modules."]);
  assert.ok(!sent.some(line => line.startsWith("revisions") || line.startsWith("reload")), sent.join("\n"));
  assert.equal(c.history.some(m => m.event === "salus/sources"), false);
  await c.request("continue", { threadId: 1 });
  await c.event("stopped");
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.equal(c.stdout, "2\n2\n4\n4\n");
});

// 기록하는 연결 세션은 ready의 recordReload로 판을 협상한다. 적용한 판마다 정지 지점과 그 정지의 실행 순번, 판의 해시가
// v2 기록에 남는다. 이 확장은 그 기록을 판별 원문 저장소로 여는 "sources"로 판별한다(재생은 아래의 sourcesFrom 시험들).
// CLI는 그 저장소(replay --sources-from) 없이는 재생하지 않는다. 실패한 적용은 교체 지점을 남기지 않는다.
test("a recorded linked session negotiates revisions through recordReload and keeps each applied revision", async t => {
  const state = fs.mkdtempSync(path.join(os.tmpdir(), "salus reload state "));
  t.after(() => fs.rmSync(state, { recursive: true, force: true }));
  const commands = [];
  const record = path.join(state, "revised.salrec");
  const c = new Client(t, null, { files: twinTree(), entry: "app.sal", state,
    observeCommands: text => commands.push(...String(text).split("\n").filter(Boolean)) });
  const file = name => path.join(c.directory, name);
  const left = fs.readFileSync(file("ward/left.sal"), "utf8");
  await startLinked(c, { "ward/left.sal": [{ line: 5 }] }, { recordFile: record });
  assert.deepEqual(commands.slice(0, 2), ["sources 1", "revisions 1"]);
  assert.deepEqual(c.history.find(m => m.event === "salus/sources").body.files.map(f => f.path),
    [file("app.sal"), file("ward/left.sal"), file("ward/right.sal")]);
  await c.event("stopped");
  assert.deepEqual(await c.request("salus/reload"), { status: "unchanged", revision: 1 });
  fs.writeFileSync(file("ward/left.sal"), left.replace("n + n", "n +"));
  assert.match((await c.raw("salus/reload")).message, /Modified source failed checks\. \[E_SYNTAX\] left\.sal line 4/);
  fs.writeFileSync(file("ward/left.sal"), left.replace("n + n", "n * 10"));
  assert.deepEqual(await c.request("salus/reload"), { status: "applied", revision: 2 });
  const [active] = await c.stack();
  assert.equal(active.source.name, "left.sal (at debug start)");
  await c.request("continue", { threadId: 1 });
  await c.event("stopped");
  assert.equal((await c.locals((await c.stack())[0])).values.k, "20");
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.equal(c.stdout, "2\n2\n20\n4\n");
  const env = { ...process.env, XDG_STATE_HOME: state };
  const revised = { version: 2, engine: "mir", input: "empty", events: 0, sources: 3, debugger: false,
    replayable: false, interrupted: false };
  let sequence;
  for (const query of [["--info"], ["--info", "--debug-sources", "1"]]) {
    const info = JSON.parse(execFileSync(binary, ["replay", record, ...query], { encoding: "utf8", env }));
    sequence = info.reloads?.[0]?.sequence;
    assert.match(String(sequence), /^[1-9][0-9]*$/);
    assert.deepEqual(info, { ...revised, sourcesFrom: true,
      reloads: [{ task: "1", revision: 1, source: 1, line: 5, column: 5, changed: [1], sequence }] });
    assert.equal(require("../src/replay-profiles.cjs").recordingMode(info, query.length > 1), "sources");
  }
  // 요약 질의는 교체 지점 목록 대신 그 수를 쓴다.
  const summary = JSON.parse(execFileSync(binary, ["replay", record, "--info", "--debug-sources", "1", "--summary"],
    { encoding: "utf8", env }));
  assert.deepEqual(summary, { ...revised, reloadCount: 1, sourcesFrom: true });
  assert.equal(require("../src/replay-profiles.cjs").summaryMode(summary), "sources");
  assert.deepEqual(await require("../src/replay-profiles.cjs").readRecordingInfo(spawn, binary, record, { env }),
    { info: summary, level: "summary", mode: "sources" });
  const refused = spawnSync(binary, ["replay", record], { encoding: "utf8", env });
  assert.deepEqual([refused.status, refused.stdout, refused.stderr], [2, "",
    "salus: this session reloaded function bodies; replay it with --sources-from DIR holding the sources of every " +
    "revision (salus debug --keep-sources DIR saves them)\n"]);
});

// 직전 판 어댑터(b029412)는 기록하는 세션의 recordReload를 모르므로 판을 협상하지 않고 이전처럼 거부한다. 이 어댑터는
// recordReload를 알리지 않는 직전 처리계(SALUS_BASELINE_RECORD_RELOAD_COMPILER)와 reload를 보내지 않고 거부한다.
// 어느 조합도 교체 지점을 남기지 않으므로 기록은 완주한 v2다.
const RECORD_RELOAD_BASELINE = "b029412be5889baff3314d3d6bbf2df002825cf2";
test("recorded linked reload is negotiated only between this adapter and this compiler", async t => {
  const repo = path.resolve(__dirname, "../../..");
  const old = spawnSync("git", ["-C", repo, "show", RECORD_RELOAD_BASELINE + ":editors/vscode/src/debug-adapter.cjs"]);
  const runs = [];
  if (old.status === 0) {
    const directory = fs.mkdtempSync(path.join(os.tmpdir(), "salus parent adapter "));
    t.after(() => fs.rmSync(directory, { recursive: true, force: true }));
    fs.writeFileSync(path.join(directory, "debug-adapter.cjs"), old.stdout);
    runs.push({ label: "parent adapter", Session: require(path.join(directory, "debug-adapter.cjs")).SalusDebugSession,
      message: /^기록하는 디버그 세션은 시작할 때 읽은 파일 묶음을 기록하므로/ });
  }
  const baseline = process.env.SALUS_BASELINE_RECORD_RELOAD_COMPILER;
  if (baseline) runs.push({ label: "parent compiler", binary: baseline,
    message: /^This Salus binary does not hot-reload multi-file programs during a recorded debug session\. Update Salus or/ });
  if (!runs.length) return t.skip("the parent adapter needs the repository history");
  for (const { label, Session, binary: tool, message } of runs) {
    const state = fs.mkdtempSync(path.join(os.tmpdir(), "salus reload state "));
    t.after(() => fs.rmSync(state, { recursive: true, force: true }));
    const record = path.join(state, "fixed.salrec");
    const sent = [];
    const c = new Client(t, null, { files: twinTree(), entry: "app.sal", state, Session, binary: tool,
      observeCommands: text => sent.push(...String(text).split("\n").filter(Boolean)) });
    await startLinked(c, { "ward/left.sal": [{ line: 5 }] }, { recordFile: record });
    await c.event("stopped");
    fs.writeFileSync(path.join(c.directory, "ward/left.sal"), twinModule("left").replace("n + n", "n * 10"));
    const answer = await c.raw("salus/reload");
    assert.equal(answer.success, false, label);
    assert.match(answer.message, message, label);
    assert.ok(!sent.some(line => line.startsWith("revisions") || line.startsWith("reload")), label + ": " + sent.join("\n"));
    assert.equal(c.history.some(m => m.event === "salus/sources"), false, label);
    await c.request("continue", { threadId: 1 });
    await c.event("stopped");
    assert.equal((await c.locals((await c.stack())[0])).values.k, "4", label);
    await c.request("continue", { threadId: 1 });
    await c.event("terminated");
    assert.equal(c.stdout, "2\n2\n4\n4\n", label);
    const info = JSON.parse(execFileSync(binary, ["replay", record, "--info"],
      { encoding: "utf8", env: { ...process.env, XDG_STATE_HOME: state } }));
    assert.deepEqual(info, { version: 2, engine: "mir", input: "empty", events: 0, sources: 3, debugger: false }, label);
  }
});

test("replayed and pinned linked sessions refuse to reload without sending a reload", async t => {
  const state = fs.mkdtempSync(path.join(os.tmpdir(), "salus reload state "));
  t.after(() => fs.rmSync(state, { recursive: true, force: true }));
  const sent = [];
  const record = path.join(state, "linked.salrec");
  const c = new Client(t, null, { files: twinTree(), entry: "app.sal", state });
  await startLinked(c, {}, { recordFile: record });
  await c.event("terminated");
  assert.equal(c.stdout, "2\n2\n4\n4\n");
  const replay = new Client(t, null, { files: twinTree(), entry: "app.sal", state });
  await startLinked(replay, { "ward/left.sal": [{ line: 5 }] }, { replayFile: record });
  await replay.event("stopped");
  assert.match((await replay.raw("salus/reload")).message, /^Recording replay fixes/);
  await replay.request("continue", { threadId: 1 });
  await replay.event("stopped");
  await replay.request("continue", { threadId: 1 });
  await replay.event("terminated");
  assert.equal(replay.stdout, "2\n2\n4\n4\n");
  // 스케줄 경로를 고정한 세션도 증인을 바꾸지 않도록 판 1에 고정한다.
  const pinned = new Client(t, null, { files: twinTree(), entry: "app.sal", state,
    observeCommands: text => sent.push(...String(text).split("\n").filter(Boolean)) });
  await startLinked(pinned, { "ward/left.sal": [{ line: 5 }] }, { schedulePath: "v1" });
  await pinned.event("stopped");
  assert.equal((await pinned.raw("salus/reload")).message, "Sources are fixed during deterministic replay. Apply edits in a regular F5 debug session.");
  assert.ok(!sent.some(line => line.startsWith("revisions") || line.startsWith("reload")), sent.join("\n"));
  await pinned.request("continue", { threadId: 1 });
  await pinned.event("stopped");
  await pinned.request("continue", { threadId: 1 });
  await pinned.event("terminated");
  assert.equal(pinned.stdout, "2\n2\n4\n4\n");
});

test("linked stepping crosses modules by frame and a panic stops in the library before unwinding", async t => {
  const c = new Client(t, null, { files: linkedTree(), entry: "unwind.sal", panics: true });
  const file = name => path.join(c.directory, name);
  await startLinked(c, {}, { stopOnEntry: true });
  assert.equal((await c.event("stopped")).body.reason, "entry");
  assert.deepEqual(frames(await c.stack()), [["main", file("unwind.sal"), 5, 5]]);
  await c.step("stepIn");
  assert.deepEqual(frames(await c.stack()).map(f => f.slice(0, 3)),
    [["ward.left::make", file("ward/left.sal"), 7], ["main", file("unwind.sal"), 5]]);
  await c.step("stepOut");
  assert.deepEqual(frames(await c.stack()).map(f => f.slice(0, 3)), [["main", file("unwind.sal"), 6]]);
  await c.step("next");
  assert.deepEqual(frames(await c.stack()).map(f => f.slice(0, 3)), [["main", file("unwind.sal"), 7]]);
  await c.step("stepIn");
  assert.deepEqual(frames(await c.stack()).map(f => f.slice(0, 3)),
    [["ward.right::check", file("ward/right.sal"), 9], ["main", file("unwind.sal"), 7]]);
  const panic = await c.step("continue");
  assert.deepEqual([panic.reason, panic.description], ["exception", "Runtime panic"]);
  assert.equal((await c.request("exceptionInfo", { threadId: 1 })).exceptionId, "E_RUNTIME");
  const original = fs.readFileSync(file("ward/right.sal"), "utf8");
  const [check, main] = await c.stack();
  assert.deepEqual(frames([check, main]), [["ward.right::check", file("ward/right.sal"), 9, original.split("\n")[8].indexOf("assert") + 1],
    ["main", file("unwind.sal"), 7, 13]]);
  const value = async name => (await c.request("evaluate", { expression: name, frameId: check.id, context: "watch" })).result;
  assert.deepEqual([await value("ok"), await value("g")], ["false", "Guard { label: <masked> }"]);
  // 멈춘 동안 저장한 편집은 실행 중인 원문을 바꾸지 않는다. 참조는 디버그 시작 때의 바이트를 연다.
  fs.writeFileSync(file("ward/right.sal"), original.replace("assert(ok)", "assert(true)"));
  const [stale] = await c.stack();
  assert.equal(stale.source.path, file("ward/right.sal"));
  assert.ok(positive(stale.source.sourceReference));
  assert.equal((await c.request("source", { sourceReference: stale.source.sourceReference })).content, original);
  const pinned = await c.request("setBreakpoints", { source: stale.source, breakpoints: [{ line: 9 }] });
  assert.equal(pinned.breakpoints[0].verified, false);
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.equal(c.history.find(m => m.event === "exited").body.exitCode, 1);
  assert.match(c.stderr, /ward\/right\.sal:9:58: \[E_RUNTIME\]/);
});

// CRLF, BOM, 보조 평면과 결합 문자가 있는 라이브러리의 열과 원문을 확인한다. 프로젝트 파일은 entry가 하위 디렉터리에 있다.
const wideText = "﻿module lib.wide;\r\nexport fn twice(n: i32) -> i32 {\r\n" +
  '    let id = Phi::new("LINKED-PRIVATE-CANARY");\r\n    let note = "LINKED-TEXT-CANARY";\r\n' +
  "    /* 😀 é 한 */ let doubled = n + n;\r\n    doubled\r\n}\r\n";
const wideTree = {
  "proj.salproj": 'entry "src/app.sal";\n',
  "src/app.sal": "module app;\r\nimport lib.wide;\r\nfn main() {\r\n    io::println(wide::twice(2));\r\n}\r\n",
  "src/lib/wide.sal": wideText
};

for (const changed of [false, true]) {
  test(`a linked library keeps UTF-16 columns and its ${changed ? "compiler" : "verified disk"} snapshot after edits and deletion`, async t => {
    const commands = [];
    let edited = false;
    const library = () => path.join(c.directory, "src/lib/wide.sal");
    const c = new Client(t, null, { files: wideTree, entry: "proj.salproj",
      observeCommands: text => commands.push(...String(text).split("\n").filter(Boolean)),
      // ready를 받은 직후, 어댑터가 디스크를 읽기 전에 라이브러리를 바꾼다. 어댑터는 컴파일러의 원문을 받아야 한다.
      observeBridge: chunk => {
        if (changed && !edited && String(chunk).includes('"linkedSources"')) {
          edited = true;
          fs.writeFileSync(library(), wideText.replace("n + n", "n * 3"));
        }
      } });
    await startLinked(c, { "src/lib/wide.sal": [{ line: 5 }], "src/app.sal": [{ line: 4, condition: "true" }] });
    assert.deepEqual(commands.filter(line => /^(sources|text|bp) /.test(line)),
      ["sources 1", ...(changed ? ["text 1"] : []), commands.find(line => line.startsWith("bp "))]);
    assert.match(commands.find(line => line.startsWith("bp ")), /^bp \d+ 0:4\th\tctrue$/);
    assert.equal((await c.event("stopped")).body.reason, "breakpoint");
    assert.deepEqual((await c.stack()).map(f => [f.name, f.line]), [["main", 4]]);
    await c.step("continue");
    const [twice, main] = await c.stack();
    const line = wideText.split("\r\n")[4];
    assert.deepEqual([twice.name, twice.line, twice.column], ["lib.wide::twice", 5, line.indexOf("let") + 1]);
    assert.equal(main.source.path, path.join(c.directory, "src/app.sal"));
    assert.equal(twice.source.path, library());
    assert.equal(positive(twice.source.sourceReference), changed);
    const { values } = await c.locals(twice);
    assert.deepEqual(values, { n: "2", id: "<masked>", note: "<masked>" });
    for (const name of ["id", "note"]) {
      assert.equal((await c.request("evaluate", { expression: name, frameId: twice.id, context: "hover" })).result, "<masked>");
    }
    assert.equal((await c.raw("evaluate", { expression: 'text::byte_len(note)', frameId: twice.id })).success, false);
    fs.rmSync(library());
    const [removed] = await c.stack();
    assert.ok(positive(removed.source.sourceReference));
    assert.equal((await c.request("source", { sourceReference: removed.source.sourceReference })).content, wideText);
    await c.request("continue", { threadId: 1 });
    await c.event("terminated");
    assert.equal(c.stdout, "4\n");
    // 원문 요청은 실제 소스 텍스트를 돌려준다. 그 밖의 모든 메시지에는 실행 중인 값이 가려진 채로만 나간다.
    assert.doesNotMatch(JSON.stringify(c.history.filter(m => m.command !== "source")), /LINKED-(PRIVATE|TEXT)-CANARY/);
  });
}

test("a pinned cooperative schedule replays a lost update inside a module with a library data breakpoint", async t => {
  const files = {
    "lib/race.sal": "module lib.race;\n\nexport fn increment(cell: AtomicI32) {\n    let previous = cell.load();\n" +
      "    cell.store(previous + 1);\n}\n\nexport async fn update(cell: AtomicI32) { increment(cell); }\n",
    "app.sal": "module app;\nimport lib.race;\n\nexport async fn main() -> i32 {\n    let cell = AtomicI32::new(0);\n" +
      "    task::scope(async |s| {\n        s.spawn(race::update(cell));\n        s.spawn(race::update(cell));\n    }).await;\n" +
      "    let count = cell.load();\n    assert(count == 2);\n    count\n}\n"
  };
  const directory = writeTree(t, files);
  const explored = spawnSync(binary, ["run", "--engine", "mir", "--explore-schedules", "--fingerprint", path.join(directory, "app.sal")],
    { encoding: "utf8" });
  const report = JSON.parse(explored.stdout);
  assert.deepEqual([report.status, report.linked.debugger, report.failure.line], ["panic", false, 11]);
  const pinned = { schedulePath: report.failure.schedulePath, scheduleFingerprint: report.fingerprint, stopOnPanic: true };
  const c = new Client(t, null, { files, entry: "app.sal" });
  const race = path.join(c.directory, "lib/race.sal");
  await startLinked(c, { "lib/race.sal": [{ line: 5, condition: "previous == 0" }] }, pinned);
  assert.equal((await c.event("stopped")).body.reason, "breakpoint");
  const [increment] = await c.stack();
  assert.deepEqual([increment.name, increment.source.path, increment.line], ["lib.race::increment", race, 5]);
  assert.equal((await c.request("threads")).threads[0].name, "Salus Task 2");
  const info = await c.request("dataBreakpointInfo", { name: "cell", frameId: increment.id });
  assert.equal((await c.request("setDataBreakpoints", { breakpoints: [{ dataId: info.dataId }] })).breakpoints[0].verified, true);
  // 이 경로에서는 작업 2가 저장하기 전에 작업 3도 같은 0을 읽는다.
  const second = await c.step("continue");
  assert.equal(second.reason, "breakpoint");
  assert.equal((await c.request("threads")).threads[0].name, "Salus Task 3");
  assert.equal((await c.locals((await c.stack())[0])).values.previous, "0");
  await c.request("setBreakpoints", { source: { path: race }, breakpoints: [] });
  // 첫 저장만 값을 바꾼다(0 → 1). 두 번째 저장은 같은 1을 쓰므로 데이터 중단점이 멈추지 않는다.
  const data = await c.step("continue");
  assert.deepEqual([data.reason, data.description], ["data breakpoint", "AtomicI32 value changed (0 -> 1)"]);
  assert.deepEqual((await c.stack()).map(f => [f.name, f.source.path, f.line]).slice(0, 2),
    [["lib.race::increment", race, 5], ["lib.race::update", race, 8]]);
  assert.equal((await c.step("continue")).reason, "exception");
  const [main] = await c.stack();
  assert.deepEqual([main.name, main.source.path, main.line], ["main", path.join(c.directory, "app.sal"), 11]);
  assert.equal((await c.locals(main)).values.count, "1");
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.equal(c.history.find(m => m.event === "exited").body.exitCode, 1);
  // 탐색한 뒤 모듈이 바뀌면 첫 정지와 프로그램 효과 전에 거부한다.
  const edited = new Client(t, null, { files: { ...files, "lib/race.sal": files["lib/race.sal"] + "// edited\n" }, entry: "app.sal" });
  await edited.request("initialize", { adapterID: "salus", pathFormat: "path" });
  const launch = edited.raw("launch", { program: edited.program, ...pinned });
  await edited.request("configurationDone");
  const refused = await launch;
  assert.equal(refused.success, false);
  assert.match(refused.message, /Cannot start schedule replay/);
  await edited.event("terminated");
  assert.equal(edited.history.filter(m => m.event === "stopped").length, 0);
  assert.match(edited.stderr, /replay source has changed/);
});

// 연결 디버깅 이전 판의 어댑터는 소스 목록 판을 승인하지 않는다. 새 컴파일러는 가져온 파일을 시작 소스의 줄로
// 보여 주게 두지 않고 프로그램 효과 전에 끝낸다. 단일 파일은 이전 어댑터로도 그대로 디버깅한다.
test("an adapter from before linked debugging cannot misreport imported files with this compiler", async t => {
  const repo = path.resolve(__dirname, "../../..");
  const old = spawnSync("git", ["-C", repo, "show", BASELINE + ":editors/vscode/src/debug-adapter.cjs"]);
  if (old.status !== 0) return t.skip("the baseline adapter needs the repository history");
  const directory = fs.mkdtempSync(path.join(os.tmpdir(), "salus old adapter "));
  t.after(() => fs.rmSync(directory, { recursive: true, force: true }));
  fs.writeFileSync(path.join(directory, "debug-adapter.cjs"), old.stdout);
  const { SalusDebugSession: OldSession } = require(path.join(directory, "debug-adapter.cjs"));
  const c = new Client(t, null, { files: linkedTree(), entry: "app.sal", Session: OldSession });
  await c.start([5]);
  await c.event("terminated");
  assert.equal(c.history.filter(m => m.event === "stopped").length, 0);
  assert.equal(c.history.find(m => m.event === "exited").body.exitCode, 1);
  assert.equal(c.stdout, "");
  assert.match(c.stderr, /app\.sal:2:8: \[E_MODULE_UNSUPPORTED\]/);
  const single = new Client(t, source, { Session: OldSession });
  await single.start([10]);
  await single.event("stopped");
  assert.deepEqual((await single.stack()).map(f => [f.name, f.line, f.column]), [["main", 10, source[9].indexOf("let") + 1]]);
  await single.request("continue", { threadId: 1 });
  await single.event("terminated");
  assert.equal(single.stdout, "6\n");
});

// 이 어댑터는 ready에 linkedSources가 없으면 이전 명령만 보낸다. 실제 이전 컴파일러가 있으면
// (SALUS_BASELINE_COMPILER) 그것으로, 없으면 이전 프로토콜만 아는 대역 브리지로 확인한다.
test("this adapter keeps the original protocol with a compiler from before linked debugging", async t => {
  const baseline = process.env.SALUS_BASELINE_COMPILER;
  const directory = fs.mkdtempSync(path.join(os.tmpdir(), "salus old bridge "));
  t.after(() => fs.rmSync(directory, { recursive: true, force: true }));
  const log = path.join(directory, "commands.log");
  const script = path.join(directory, "bridge.cjs");
  fs.writeFileSync(script, `
const fs = require("node:fs");
const send = event => fs.writeSync(4, JSON.stringify(event) + "\\n");
send({event: "ready", breakpointRules: true, panicBreakpoints: true, dataBreakpoints: true, hotReload: false,
  revision: 1, hash: "0".repeat(64), lines: [10, 11]});
const sites = [{event: "site", task: 1, frame: 1, depth: 1, line: 10, column: 16, lineEntry: true},
  {event: "site", task: 1, frame: 1, depth: 1, line: 11, column: 5, lineEntry: true}];
let buffer = "";
fs.createReadStream(null, {fd: 3, encoding: "utf8"}).on("data", text => {
  buffer += text;
  for (let end; (end = buffer.indexOf("\\n")) >= 0; buffer = buffer.slice(end + 1)) {
    const line = buffer.slice(0, end);
    fs.appendFileSync(process.argv[2], line + "\\n");
    if (line.startsWith("bp ")) send({event: "bound", id: Number(line.split(" ")[1]), problem: ""});
    if (line === "match") send({event: "matches", ids: [], errors: []});
    if (line === "stack") send({event: "stack", frames: [{id: 1, name: "main", line: 10, column: 16, locals: []}]});
    if (line === "go") { if (sites.length) send(sites.shift()); else process.exit(0); }
  }
});`);
  const fake = new Client(t, source, { binary: process.execPath, prefix: [script, log] });
  await fake.start([10, { line: 11, condition: "true" }]);
  await fake.event("stopped");
  const [main] = await fake.stack();
  assert.deepEqual([main.name, main.line, main.column, main.source.path, main.source.sourceReference],
    ["main", 10, 16, fake.program, undefined]);
  await fake.request("continue", { threadId: 1 });
  await fake.event("terminated");
  const sent = fs.readFileSync(log, "utf8").split("\n").filter(Boolean);
  assert.ok(sent.includes("go"));
  assert.ok(sent.every(line => !line.startsWith("sources") && !line.startsWith("text ") && !/^bp \d+ \d+:/.test(line)), sent.join("\n"));
  if (!baseline) return;
  const single = new Client(t, source, { binary: baseline });
  await single.start([10]);
  await single.event("stopped");
  assert.equal((await single.stack())[0].line, 10);
  await single.request("continue", { threadId: 1 });
  await single.event("terminated");
  assert.equal(single.stdout, "6\n");
  // 이전 컴파일러는 연결한 프로그램을 첫 import에서 거부한다. 어댑터는 launch를 실패로 끝내고 기다리지 않는다.
  const linked = new Client(t, null, { files: linkedTree(), entry: "app.sal", binary: baseline });
  await linked.request("initialize", { adapterID: "salus", pathFormat: "path" });
  const launch = linked.raw("launch", { program: linked.program });
  await linked.request("configurationDone");
  const refused = await launch;
  assert.equal(refused.success, false);
  assert.match(refused.message, /reported errors before starting/);
  await linked.event("terminated");
  assert.match(linked.stderr, /E_MODULE_UNSUPPORTED/);
});

// UTF-8이 아닌 디렉터리 이름은 DAP 경로 문자열로 옮길 수 없다. 브리지는 바이트를 16진으로 보내고, 어댑터는 다른
// 파일로 대응시키지 않고 디버그 시작 때 읽은 원문의 참조로만 연다(UTF-8 이름만 허용하는 파일 시스템에서는 건너뛴다).
test("a source under a non-UTF-8 directory is opened only by reference with its original bytes", async t => {
  const parent = fs.mkdtempSync(path.join(os.tmpdir(), "salus raw path "));
  t.after(() => fs.rmSync(parent, { recursive: true, force: true }));
  const raw = Buffer.concat([Buffer.from(parent + "/"), Buffer.from([0x72, 0xff, 0x77])]);
  try { fs.mkdirSync(Buffer.concat([raw, Buffer.from("/lib")]), { recursive: true }); }
  catch { return t.skip("this file system accepts only UTF-8 names"); }
  const library = "module lib.calc;\nexport fn half(n: i32) -> i32 {\n    let h = n / 2;\n    h\n}\n";
  fs.writeFileSync(Buffer.concat([raw, Buffer.from("/lib/calc.sal")]), library);
  const program = Buffer.concat([raw, Buffer.from("/app.sal")]);
  fs.writeFileSync(program, "module app;\nimport lib.calc;\nfn main() {\n    io::println(calc::half(8));\n    io::println(calc::half(8));\n}\n");
  // Node의 실행 인수는 문자열만 받으므로 셸의 printf로 원래 바이트를 만들어 넘긴다.
  const shell = ["-c", 'exec "$0" debug --editor "$(printf "%s/r\\377w/app.sal" "$SALUS_RAW_PARENT")"'];
  process.env.SALUS_RAW_PARENT = parent;
  t.after(() => { delete process.env.SALUS_RAW_PARENT; });
  const direct = spawn("/bin/sh", [...shell, binary], { stdio: ["pipe", "pipe", "pipe", "pipe", "pipe"] });
  t.after(() => direct.kill());
  direct.stdin.end();
  const events = require("node:readline").createInterface({ input: direct.stdio[4] })[Symbol.asyncIterator]();
  assert.equal(JSON.parse((await events.next()).value).linkedSources, 2);
  direct.stdio[3].write("sources 1\n");
  const sources = [JSON.parse((await events.next()).value), JSON.parse((await events.next()).value)];
  assert.deepEqual(sources.map(s => [s.pathEncoding, s.path]),
    [["hex", program.toString("hex")], ["hex", Buffer.concat([raw, Buffer.from("/lib/calc.sal")]).toString("hex")]]);
  direct.kill();
  const c = new Client(t, null, { files: { "visible.sal": "" }, entry: "visible.sal", binary: "/bin/sh", prefix: [...shell, binary] });
  const launchArgs = { stopOnEntry: true };
  await startLinked(c, {}, launchArgs);
  await c.event("stopped");
  await c.step("stepIn");
  const [half] = await c.stack();
  assert.equal(half.name, "lib.calc::half");
  assert.equal(half.source.path, undefined);
  assert.ok(positive(half.source.sourceReference));
  assert.equal((await c.request("source", { sourceReference: half.source.sourceReference })).content, library);
  // 원래 바이트의 경로로 읽은 저장을 새 판으로 적용한다. 새 판의 프레임도 그 판의 원문 참조로만 연다.
  const edited = library.replace("n / 2", "n / 4");
  fs.writeFileSync(Buffer.concat([raw, Buffer.from("/lib/calc.sal")]), edited);
  assert.deepEqual(await c.request("salus/reload"), { status: "applied", revision: 2 });
  await c.step("stepOut");
  await c.step("stepIn");
  const [later] = await c.stack();
  assert.deepEqual([later.name, later.source.path, later.source.name], ["lib.calc::half", undefined, "calc.sal (revision 2)"]);
  assert.equal((await c.request("source", { sourceReference: later.source.sourceReference })).content, edited);
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.equal(c.stdout, "4\n2\n");
});

// 중단점의 파일은 요청 경로와 소스 표의 선언 경로로 정한다. ward/air.sal은 body.sal을 가리키는 심볼릭 링크이고
// 컴파일러는 그 경로 그대로 ward.air를 불러온다. 멈춘 동안(entry) 또는 ready를 받은 직후 소스 표보다 먼저 링크를
// 지우거나 이미 불러온 다른 모듈 wind.sal로 바꿔도, air 경로의 요청은 처음의 ward.air 규칙만 다루고 wind 규칙은 그대로다.
const aliasTree = {
  "app.sal": "module app;\nimport ward.air;\nimport ward.wind;\nfn main() {\n    let a = air::get(1);\n" +
    "    let b = wind::get(2);\n    io::println(a + b);\n}\n",
  "ward/body.sal": "module ward.air;\nexport fn get(n: i32) -> i32 {\n    let v = n + 10;\n    v\n}\n",
  "ward/wind.sal": "module ward.wind;\nexport fn get(n: i32) -> i32 {\n    let v = n + 20;\n    v\n}\n"
};

for (const timing of ["entry", "ready"]) for (const change of ["unlink", "retarget"]) {
  test(`a breakpoint path keeps its file after the symlink is ${change === "unlink" ? "deleted" : "retargeted to another module"} at ${timing}`, async t => {
    let changed = false;
    const air = () => path.join(c.directory, "ward/air.sal");
    const mutate = () => {
      changed = true;
      fs.unlinkSync(air());
      if (change === "retarget") fs.symlinkSync("wind.sal", air());
    };
    const c = new Client(t, null, { files: aliasTree, entry: "app.sal",
      observeBridge: chunk => { if (timing === "ready" && !changed && String(chunk).includes('"linkedSources"')) mutate(); } });
    fs.symlinkSync("body.sal", air());
    const wind = path.join(c.directory, "ward/wind.sal");
    const specs = { air: [{ line: 3, condition: "n == 1" }], wind: [{ line: 3 }] };
    const set = async (file, breakpoints) => (await c.request("setBreakpoints", { source: { path: file }, breakpoints })).breakpoints;
    let ids;
    if (timing === "ready") {
      const early = await startLinked(c, { "ward/air.sal": specs.air, "ward/wind.sal": specs.wind });
      ids = { air: early["ward/air.sal"][0].id, wind: early["ward/wind.sal"][0].id };
      assert.ok(changed);
      // 소스 표보다 먼저 링크가 바뀌었어도 ready 전에 건 규칙은 사라지지 않고 ward.air에서 확인된다.
      const first = await c.event("stopped");
      assert.deepEqual([first.body.reason, first.body.hitBreakpointIds], ["breakpoint", [ids.air]]);
      const latest = id => c.history.filter(m => m.event === "breakpoint" && m.body.breakpoint.id === id).at(-1).body.breakpoint;
      assert.deepEqual([latest(ids.air).verified, latest(ids.wind).verified], [true, true]);
      const [get] = await c.stack();
      assert.deepEqual([get.name, get.source.path, get.line], ["ward.air::get", air(), 3]);
      // 실행 중인 원문은 바뀐 링크가 아니라 디버그 시작 때의 바이트이다.
      assert.ok(positive(get.source.sourceReference));
      assert.equal((await c.request("source", { sourceReference: get.source.sourceReference })).content, aliasTree["ward/body.sal"]);
    } else {
      await startLinked(c, {}, { stopOnEntry: true });
      assert.equal((await c.event("stopped")).body.reason, "entry");
      const [a] = await set(air(), specs.air);
      const [w] = await set(wind, specs.wind);
      // 조건 규칙은 실행기가 ward.air의 3행에 묶었다고 답한 뒤 확인된다.
      const bound = await c.take("air rule bound", m => m.event === "breakpoint" && m.body.breakpoint.id === a.id);
      assert.deepEqual([bound.body.breakpoint.verified, w.verified], [true, true]);
      ids = { air: a.id, wind: w.id };
      mutate();
    }
    // 같은 경로로 다시 보내면 같은 규칙(같은 id)이고, 비우면 그 규칙만 지워진다.
    const again = await set(air(), specs.air);
    assert.deepEqual(again.map(b => [b.id, b.verified]), [[ids.air, true]]);
    assert.deepEqual(await set(air(), []), []);
    const next = await c.step("continue");
    assert.deepEqual([next.reason, next.hitBreakpointIds], ["breakpoint", [ids.wind]]);
    const [get] = await c.stack();
    assert.deepEqual([get.name, get.source.path, get.line], ["ward.wind::get", wind, 3]);
    assert.equal(get.source.sourceReference, undefined);
    await c.request("continue", { threadId: 1 });
    await c.event("terminated");
    assert.equal(c.history.filter(m => m.event === "stopped").length, 2);
    assert.equal(c.stdout, "33\n");
  });
}

// 소스 표의 경로가 각 소스의 식별이다. ward/air.sal은 original.sal(ward.air, 23)을 가리키는 링크이고 ward/wind.sal은
// ward.wind(37)를 선언한 일반 파일이다. 컴파일러가 두 파일을 읽은 뒤, 어댑터가 소스 표를 받기 전(ready)에 air 링크를
// wind.sal로 바꾼다. 그러면 air의 지금 실제 경로는 wind의 정확한 경로와 같아지지만, 등록 순서와 무관하게 두 경로의
// 중단점은 각자의 모듈에서만 멈춘다. 링크가 원래 가리키던 original.sal은 표에 없는 파일이므로 다른 소스를 고르지 않는다.
const imposterTree = first => ({
  "app.sal": `module app;\nimport ward.${first};\nimport ward.${first === "air" ? "wind" : "air"};\n` +
    "fn main() {\n    io::println(air::get());\n    io::println(wind::get());\n}\n",
  "ward/original.sal": "module ward.air;\nexport fn get() -> i32 {\n    let v: i32 = 23;\n    v\n}\n",
  "ward/wind.sal": "module ward.wind;\nexport fn get() -> i32 {\n    let v: i32 = 37;\n    v\n}\n"
});

for (const first of ["air", "wind"]) for (const early of [false, true]) for (const which of ["air", "wind", "both"]) {
  test(`${which} breakpoints set ${early ? "before ready" : "at entry"} stay in their module when ${first} loads first and the air link is retargeted before the source table`, async t => {
    let bridge = "";
    const c = new Client(t, null, { files: imposterTree(first), entry: "app.sal",
      observeBridge: chunk => {
        if (!bridge.includes('"linkedSources"') && String(chunk).includes('"linkedSources"')) {
          fs.unlinkSync(file("ward/air.sal"));
          fs.symlinkSync("wind.sal", file("ward/air.sal"));
        }
        bridge += chunk;
      } });
    const file = name => path.join(c.directory, name);
    fs.symlinkSync("original.sal", file("ward/air.sal"));
    const names = which === "both" ? ["air", "wind"] : [which];
    const spec = [{ line: 3 }];
    const set = async name => (await c.request("setBreakpoints", { source: { path: file(`ward/${name}.sal`) }, breakpoints: spec })).breakpoints;
    const ids = {};
    if (early) {
      const given = await startLinked(c, { ...Object.fromEntries(names.map(name => [`ward/${name}.sal`, spec])), "ward/original.sal": spec },
        { stopOnEntry: true });
      for (const name of [...names, "original"]) ids[name] = given[`ward/${name}.sal`][0].id;
    } else await startLinked(c, {}, { stopOnEntry: true });
    assert.equal((await c.event("stopped")).body.reason, "entry");
    // 컴파일러는 import 순서대로 등록한다. 등록한 경로는 링크가 아니라 선언한 경로 그대로다.
    const sources = bridge.split("\n").filter(line => line.includes('"event":"source"')).map(line => JSON.parse(line));
    assert.deepEqual(sources.map(s => [s.id, s.path, s.module]), [[0, file("app.sal"), ""],
      ...(first === "air" ? [[1, file("ward/air.sal"), "ward.air"], [2, file("ward/wind.sal"), "ward.wind"]]
        : [[1, file("ward/wind.sal"), "ward.wind"], [2, file("ward/air.sal"), "ward.air"]])]);
    const latest = id => c.history.filter(m => m.event === "breakpoint" && m.body.breakpoint.id === id).at(-1).body.breakpoint;
    if (early) {
      for (const name of names) assert.deepEqual([latest(ids[name]).verified, latest(ids[name]).line], [true, 3], name);
      assert.deepEqual([latest(ids.original).verified, latest(ids.original).message], [false, "File is not part of this debug session."]);
    } else {
      for (const name of names) {
        const [b] = await set(name);
        assert.deepEqual([b.verified, b.line], [true, 3], name);
        ids[name] = b.id;
      }
      const [stray] = await set("original");
      assert.deepEqual([stray.verified, stray.message], [false, "File is not part of this debug session."]);
    }
    if (which === "both") {
      assert.notEqual(ids.air, ids.wind);
      // 같은 경로로 다시 보내면 같은 규칙이다.
      for (const name of names) assert.deepEqual((await set(name)).map(b => b.id), [ids[name]]);
    }
    const stops = [];
    for (;;) {
      await c.request("continue", { threadId: 1 });
      const next = await c.take("stop or end", m => m.type === "event" && ["stopped", "terminated"].includes(m.event));
      if (next.event === "terminated") break;
      const [get] = await c.stack();
      stops.push([next.body.hitBreakpointIds, get.name, get.source.path, get.line]);
      // air의 원문은 디버그 시작 때의 original.sal이다. 링크가 바뀌었으므로 참조로 연다.
      if (get.name === "ward.air::get")
        assert.equal((await c.request("source", { sourceReference: get.source.sourceReference })).content, imposterTree(first)["ward/original.sal"]);
      else assert.equal(get.source.sourceReference, undefined);
    }
    const expected = { air: [[ids.air], "ward.air::get", file("ward/air.sal"), 3], wind: [[ids.wind], "ward.wind::get", file("ward/wind.sal"), 3] };
    assert.deepEqual(stops, names.map(name => expected[name]));
    assert.equal(c.history.find(m => m.event === "exited").body.exitCode, 0);
    assert.equal(c.stdout, "23\n37\n");
  });
}

// 한 파일을 두 경로(선언한 링크와 그 물리 파일)로 부를 수 있어도 중단점 목록은 하나다. 다른 경로로 비우면 그 파일의
// 규칙이 지워지고, 바뀌지 않은 규칙을 다른 경로로 다시 보내면 같은 id와 이미 센 적중 횟수가 남는다. 단일 소스에서는
// 링크가 program이고, 연결한 프로그램에서는 링크가 ward.air를 선언한 경로다.
const twoNames = linked => linked ? {
  files: { "app.sal": "module app;\nimport ward.air;\nfn main() {\n    let a = air::get(1);\n    let b = air::get(2);\n    io::println(a + b);\n}\n",
    "ward/implementation.sal": "module ward.air;\nexport fn get(n: i32) -> i32 {\n    n\n}\n" },
  entry: "app.sal", link: "ward/air.sal", physical: "ward/implementation.sal", second: 5, name: "ward.air::get"
} : {
  files: { "implementation.sal": "module trial;\nfn get(n: i32) -> i32 {\n    n\n}\nfn main() {\n    let a = get(1);\n    let b = get(2);\n" +
    "    io::println(a + b);\n}\n" },
  entry: "main.sal", link: "main.sal", physical: "implementation.sal", second: 7, name: "get"
};

function twoNameClient(t, linked) {
  const fixture = twoNames(linked);
  const c = new Client(t, null, { files: fixture.files, entry: fixture.entry });
  fs.symlinkSync(path.basename(fixture.physical), path.join(c.directory, fixture.link));
  const file = name => path.join(c.directory, name);
  const set = async (name, breakpoints) => (await c.request("setBreakpoints", { source: { path: file(name) }, breakpoints })).breakpoints;
  return { c, fixture, file, set };
}

for (const linked of [false, true]) for (const early of [true, false]) for (const via of ["physical", "link"]) {
  test(`${linked ? "linked" : "single-source"}: a breakpoint set through the ${via} path and cleared through the other ${early ? "before launch" : "at entry"} never stops`, async t => {
    const { c, fixture, set } = twoNameClient(t, linked);
    const other = via === "physical" ? "link" : "physical";
    await c.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
    const started = c.raw("launch", { program: c.program, stopOnEntry: !early });
    await c.event("initialized");
    if (early) {
      assert.equal((await set(fixture[via], [{ line: 3 }])).length, 1);
      assert.deepEqual(await set(fixture[other], []), []);
    }
    await c.request("configurationDone");
    assert.equal((await started).success, true);
    if (!early) {
      assert.equal((await c.event("stopped")).body.reason, "entry");
      const [b] = await set(fixture[via], [{ line: 3 }]);
      assert.equal(b.verified, true);
      assert.deepEqual(await set(fixture[other], []), []);
      await c.request("continue", { threadId: 1 });
    }
    await c.event("terminated");
    assert.equal(c.history.filter(m => m.event === "stopped").length, early ? 0 : 1);
    assert.equal(c.history.find(m => m.event === "exited").body.exitCode, 0);
    assert.equal(c.stdout, "3\n");
  });

  if (!early || via === "link") continue;
  test(`${linked ? "linked" : "single-source"}: an unchanged counted rule resent through the declared link keeps its id and hit count`, async t => {
    const { c, fixture, file, set } = twoNameClient(t, linked);
    const rule = [{ line: 3, condition: "n > 0", hitCondition: "2" }];
    await c.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
    const started = c.raw("launch", { program: c.program });
    await c.event("initialized");
    // 첫 호출(n == 1)이 지난 뒤, 두 번째 호출 직전에 멈춘다. 단일 소스에서는 같은 파일이므로 한 목록에 넣는다.
    const [counted] = await set(fixture.physical, linked ? rule : [...rule, { line: fixture.second }]);
    if (linked) await set(fixture.entry, [{ line: fixture.second }]);
    await c.request("configurationDone");
    assert.equal((await started).success, true);
    assert.equal((await c.event("stopped")).body.reason, "breakpoint");
    assert.deepEqual((await c.stack())[0].line, fixture.second);
    const [same] = await set(fixture.link, rule);
    assert.deepEqual([same.id, same.verified], [counted.id, true]);
    const hit = await c.step("continue");
    assert.deepEqual(hit.hitBreakpointIds, [counted.id]);
    const [get] = await c.stack();
    assert.deepEqual([get.name, get.source.path, get.line], [fixture.name, file(fixture.link), 3]);
    assert.equal((await c.locals(get)).values.n, "2");
    await c.request("continue", { threadId: 1 });
    await c.event("terminated");
    assert.equal(c.stdout, "3\n");
  });
}

// 소스 크기에는 임의의 상한이 없다. 64 MiB를 넘는 라이브러리도 디스크 바이트 또는 컴파일러의 청크로 해시를 확인해 받는다.
// 실제 컴파일러 대신 같은 판을 말하는 대역 브리지를 쓴다. 이 Node가 보관할 수 없는 크기만 이유와 함께 거부한다.
const LARGE = 64 * 1024 * 1024 + 53;
const largeBridge = `
const fs = require("node:fs");
const { createHash } = require("node:crypto");
const [entry, library, size, stream] = process.argv.slice(2);
const sha = bytes => createHash("sha256").update(bytes).digest("hex");
const send = event => fs.writeSync(4, JSON.stringify(event) + "\\n");
const head = Buffer.from("module lib.big;\\n/*");
const big = Buffer.alloc(["unrepresentable", "overbuffer"].includes(stream) ? 64 : Number(size), 0x20);
head.copy(big);
big.write("*/\\nexport fn get() -> i32 { 13 }\\n", big.length - 33);
const app = fs.readFileSync(entry);
send({event: "ready", breakpointRules: true, panicBreakpoints: true, dataBreakpoints: true, hotReload: false,
  revision: 1, hash: sha(app), lines: [3], linkedSources: 2});
let buffer = "";
fs.createReadStream(null, {fd: 3, encoding: "utf8"}).on("data", text => {
  buffer += text;
  for (let end; (end = buffer.indexOf("\\n")) >= 0; buffer = buffer.slice(end + 1)) {
    const line = buffer.slice(0, end);
    if (line === "sources 1") {
      send({event: "source", id: 0, path: entry, module: "", hash: sha(app), size: app.length, lines: [3]});
      send({event: "source", id: 1, path: library, module: "lib.big", hash: sha(big), size: Number(size), lines: [3]});
    }
    if (line === "text 1") {
      if (stream !== "stream" && stream !== "oversized") process.exit(3);
      // 컴파일러와 같은 3072바이트 청크이다(mir_debug.cpp의 text_chunk). oversized는 한 이벤트에 3075바이트(base64 4100자)를 보낸다.
      const step = stream === "oversized" ? 3075 : 3072;
      for (let offset = 0; offset < big.length; offset += step)
        send({event: "text", id: 1, offset, data: big.subarray(offset, offset + step).toString("base64")});
    }
    if (line === "stack") send({event: "stack", frames: [{id: 1, name: "lib.big::get", line: 3, column: 1, source: 1, locals: []}]});
    if (line === "go") {
      if (process.stopped) process.exit(0);
      process.stopped = true;
      send({event: "site", task: 1, frame: 1, depth: 1, line: 3, column: 1, lineEntry: true, source: 1});
    }
  }
});`;

const largeTitles = { unrepresentable: "beyond this runtime's string limit is refused with its reason",
  overbuffer: "beyond this runtime's Buffer limit is refused with that reason first",
  oversized: "chunk longer than one bridge text event ends the launch as an ordinary protocol error" };
// 두 한계는 런타임마다 다르다(예: Node 18 Linux의 MAX_LENGTH는 2^32, macOS의 이 판은 2^53 - 1). 문자열 한계 사례는 Buffer로는
// 담을 수 있지만 ⌈N/4⌉이 문자열 최대 길이를 넘는 가장 작은 크기를, Buffer 한계 사례는 그 한계보다 큰 안전한 정수를 알린다.
// 어댑터는 이 크기를 할당하지 않는다(알린 크기만 검사한다).
const { MAX_LENGTH: BUFFER_LIMIT, MAX_STRING_LENGTH: STRING_LIMIT } = require("node:buffer").constants;
const STRING_CASE = 4 * STRING_LIMIT + 1;
for (const mode of ["disk", "stream", "unrepresentable", "overbuffer", "oversized"]) {
  const skip = mode === "unrepresentable" && STRING_CASE > BUFFER_LIMIT ? "this runtime's Buffer limit is below the string case"
    : mode === "overbuffer" && BUFFER_LIMIT >= Number.MAX_SAFE_INTEGER ? "this runtime's Buffer limit is not below a safe integer"
    : false;
  test(`a linked source ${largeTitles[mode] || "over 64 MiB is accepted from " + mode}`, { timeout: 60000, skip }, async t => {
    const scratch = fs.mkdtempSync(path.join(os.tmpdir(), "salus large source "));
    t.after(() => fs.rmSync(scratch, { recursive: true, force: true }));
    const script = path.join(scratch, "bridge.cjs");
    fs.writeFileSync(script, largeBridge);
    const size = { unrepresentable: STRING_CASE, overbuffer: Number.MAX_SAFE_INTEGER, oversized: 4096 }[mode] || LARGE;
    const options = { files: { "app.sal": "module app;\nimport lib.big;\nfn main() { io::println(big::get()); }\n",
      "lib/big.sal": "" }, entry: "app.sal", binary: process.execPath };
    const c = new Client(t, null, options);
    const library = path.join(c.directory, "lib/big.sal");
    // 브리지 인수는 launch 때 읽으므로 임시 디렉터리를 만든 뒤 채운다. 디스크 모드에서는 브리지와 같은 바이트를 파일로 쓴다.
    options.prefix = [script, c.program, library, String(size), mode];
    if (mode === "disk") {
      const big = Buffer.alloc(LARGE, 0x20);
      Buffer.from("module lib.big;\n/*").copy(big);
      big.write("*/\nexport fn get() -> i32 { 13 }\n", LARGE - 33);
      fs.writeFileSync(library, big);
    } else fs.rmSync(library);
    await c.request("initialize", { adapterID: "salus", pathFormat: "path" });
    const started = c.raw("launch", { program: c.program, stopOnEntry: true });
    await c.request("configurationDone");
    const response = await started;
    if (mode === "unrepresentable") {
      assert.equal(response.success, false);
      // 문자열 한계는 UTF-16 코드 단위로 알린다. 바이트 수는 소스의 크기에만 붙는다. ⌈N/4⌉ = 한계 + 1이다.
      assert.equal(response.message, `Linked source big.sal (${STRING_CASE} bytes) decodes to at least ${STRING_LIMIT + 1} UTF-16 ` +
        `code units, exceeding Node maximum string length (${STRING_LIMIT} UTF-16 code units).`);
      await c.event("terminated");
      return;
    }
    if (mode === "overbuffer") {
      // Buffer로 담을 수 없는 크기는 문자열 한계보다 먼저 Buffer 한계로 알린다.
      assert.deepEqual([response.success, response.message], [false, `Linked source big.sal (${Number.MAX_SAFE_INTEGER} bytes) ` +
        `exceeds Node Buffer maximum size (${BUFFER_LIMIT} bytes) and cannot be debugged.`]);
      await c.event("terminated");
      return;
    }
    if (mode === "oversized") {
      assert.deepEqual([response.success, response.message], [false, "Received invalid message on Salus debug channel; aborted debugging."]);
      await c.event("terminated");
      assert.equal(c.history.filter(m => m.event === "stopped").length, 0);
      return;
    }
    assert.equal(response.success, true, response.message);
    assert.equal((await c.event("stopped")).body.reason, "entry");
    const [get] = await c.stack();
    assert.deepEqual([get.name, get.source.path, get.line], ["lib.big::get", library, 3]);
    assert.equal(positive(get.source.sourceReference), mode === "stream");
    if (mode === "stream") {
      const { content } = await c.request("source", { sourceReference: get.source.sourceReference });
      assert.equal(content.length, LARGE);
      assert.ok(content.startsWith("module lib.big;\n/*") && content.endsWith("export fn get() -> i32 { 13 }\n"));
    }
    await c.request("continue", { threadId: 1 });
    await c.event("terminated");
    assert.equal(c.history.find(m => m.event === "exited").body.exitCode, 0);
  });
}

// 문자열 한계는 바이트 수가 아니라 디코딩한 UTF-16 길이다. node:buffer의 MAX_STRING_LENGTH만 8192로 바꿔 어댑터를 따로 불러
// 실제 CLI·FD로 확인한다. 한글 4200자(12,000바이트 넘음)는 8192 코드 단위 안이므로 받고, 같은 크기의 ASCII는 이유와 함께
// 거부한다. conversion은 디코딩 자체가 플랫폼 한계 오류를 내는 경우이다. 디스크 원문과 컴파일러 원문(FD) 모두 같다.
function limitedSession(limit) {
  const Module = require("node:module");
  const file = require.resolve("../src/debug-adapter.cjs");
  const cached = require.cache[file];
  const load = Module._load;
  delete require.cache[file];
  Module._load = function (request, ...rest) {
    const loaded = load.call(this, request, ...rest);
    return request === "node:buffer" ? { ...loaded, constants: { ...loaded.constants, MAX_STRING_LENGTH: limit } } : loaded;
  };
  try { return require(file).SalusDebugSession; }
  finally {
    Module._load = load;
    require.cache[file] = cached;
  }
}

const hanHead = "module lib.han;\nexport fn get() -> i32 {\n    let v: i32 = 13;\n    v\n}\n// ";
const hanText = hanHead + "가".repeat(4200) + "\n";
const asciiText = hanHead + "a".repeat(Buffer.byteLength(hanText) - hanHead.length - 1) + "\n";

for (const mode of ["disk", "stream"]) for (const kind of ["hangul", "ascii", "conversion"]) {
  test(`a ${{ hangul: "Hangul", ascii: "same-size ASCII", conversion: "platform-rejected" }[kind]} library under a simulated 8192-unit string limit is ${kind === "hangul" ? "debugged" : "refused with its reason"} from ${mode}`, async t => {
    const text = kind === "ascii" ? asciiText : hanText;
    const bytes = Buffer.byteLength(text);
    assert.ok(bytes > 12000 && (kind === "ascii" ? text.length > 8192 : text.length < 8192));
    if (kind === "conversion") {
      const toString = Buffer.prototype.toString;
      Buffer.prototype.toString = function (...args) {
        if (this.length === bytes && args[0] === "utf8")
          throw Object.assign(new Error("Cannot create a string longer than 0x1fffffe8 characters"), { code: "ERR_STRING_TOO_LONG" });
        return toString.apply(this, args);
      };
      t.after(() => { Buffer.prototype.toString = toString; });
    }
    const commands = [];
    const library = () => path.join(c.directory, "lib/han.sal");
    const c = new Client(t, null, { Session: limitedSession(8192), entry: "app.sal",
      files: { "app.sal": "module app;\nimport lib.han;\nfn main() {\n    io::println(han::get());\n}\n", "lib/han.sal": text },
      observeCommands: chunk => commands.push(...String(chunk).split("\n").filter(Boolean)),
      // 컴파일러가 읽은 뒤, 소스 표를 처리하기 전에 지워 어댑터가 FD로 원문을 받게 한다.
      observeBridge: chunk => { if (mode === "stream" && String(chunk).includes('"linkedSources"') && fs.existsSync(library())) fs.rmSync(library()); } });
    await c.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
    const started = c.raw("launch", { program: c.program });
    await c.event("initialized");
    await c.request("setBreakpoints", { source: { path: library() }, breakpoints: [{ line: 3 }] });
    await c.request("configurationDone");
    const response = await started;
    assert.equal(commands.includes("text 1"), mode === "stream");
    if (kind !== "hangul") {
      const result = kind === "ascii" ? `(${text.length} UTF-16 code units)` : "";
      assert.deepEqual([response.success, response.message], [false, `Linked source han.sal (${bytes} bytes) decoded length ${result} ` +
        "exceeds Node maximum string length (8192 UTF-16 code units)."]);
      await c.event("terminated");
      assert.equal(c.history.filter(m => m.event === "stopped").length, 0);
      assert.equal(c.stdout, "");
      return;
    }
    assert.equal(response.success, true, response.message);
    assert.equal((await c.event("stopped")).body.reason, "breakpoint");
    const [get] = await c.stack();
    assert.deepEqual([get.name, get.source.path, get.line], ["lib.han::get", library(), 3]);
    if (mode === "stream") assert.equal((await c.request("source", { sourceReference: get.source.sourceReference })).content, text);
    else assert.equal(get.source.sourceReference, undefined);
    await c.request("continue", { threadId: 1 });
    await c.event("terminated");
    assert.equal(c.stdout, "13\n");
  });
}

// ----- 저장한 v2 기록의 읽기 전용 디버거 재생(salus replay --debug --editor) -----------------------------------
// 회귀 자료 linked-v2.salrec은 공개한 합성 시험 키로 봉인했다. 기록한 트리와 다른 디렉터리로 옮긴 사본에서 재생한다.
const recordingCases = path.resolve(__dirname, "../../../tests/prototype/cases/recording");
const FIXTURE_KEY = "d4516c2586738bb00d5970b286a36f72f5b198b9e455009a2afbc68d5040a563";
const recordedTree = () => Object.fromEntries(["app.sal", "ward/left.sal", "ward/base.sal", "ward/right.sal"]
  .map(name => [name, fs.readFileSync(path.join(recordingCases, "linked", name), "utf8")]));

function keyState(t, key = FIXTURE_KEY) {
  const state = fs.mkdtempSync(path.join(os.tmpdir(), "salus replay state "));
  t.after(() => fs.rmSync(state, { recursive: true, force: true }));
  fs.mkdirSync(path.join(state, "salus"), { mode: 0o700 });
  fs.writeFileSync(path.join(state, "salus/record.key"), Buffer.from(key, "hex"), { mode: 0o600 });
  return state;
}

function replayClient(t, record, state, options = {}) {
  const c = new Client(t, null, { files: recordedTree(), entry: "app.sal", state, panics: options.panics,
    input: options.input ?? "terminal text the program never reads\n" });
  const copy = path.join(c.directory, "..", path.basename(c.directory) + " recording.salrec");
  fs.copyFileSync(record, copy);
  t.after(() => fs.rmSync(copy, { force: true }));
  return { c, record: copy, file: name => path.join(c.directory, name) };
}

const said = (c, pattern) => c.history.some(m => m.event === "output" && pattern.test(m.body.output));
// 어댑터는 종료 코드만으로 기록 대조를 통과한 완주와 대조 없이 멈춘 세션을 구별할 수 없으므로, 일치·재현을 주장하지 않는다.
const NO_CLAIM = /same schedule|finished replay|reproduced|matched/i;

test("a v2 recording replays read-only under the adapter from a moved tree and stops in the module that panicked", async t => {
  const state = keyState(t);
  const { c, record, file } = replayClient(t, path.join(recordingCases, "linked-v2.salrec"), state, { panics: true });
  const before = fs.readFileSync(record);
  const early = await startLinked(c, { "ward/left.sal": [{ line: 4 }], "ward/right.sal": [{ line: 4 }] },
    { stopOnEntry: true, replayFile: record });
  assert.equal(early["ward/left.sal"][0].verified, false);
  assert.equal((await c.event("stopped")).body.reason, "entry");
  assert.deepEqual(frames(await c.stack()), [["main", file("app.sal"), 5, 5]]);
  const hit = await c.step("continue");
  assert.deepEqual(hit.hitBreakpointIds, [early["ward/left.sal"][0].id]);
  const stack = await c.stack();
  assert.deepEqual(frames(stack), [["ward.left::dose", file("ward/left.sal"), 4, 5], ["main", file("app.sal"), 10, 5]]);
  assert.equal((await c.locals(stack[0])).values.n, "0");
  // 메인 프레임의 line은 입력에서 읽은 문자열이므로 가린다.
  assert.equal((await c.locals(stack[1])).values.line, "<masked>");
  const reload = await c.raw("salus/reload");
  assert.equal(reload.success, false);
  assert.match(reload.message, /Recording replay fixes the recorded file bundle read-only/);
  // 멈춘 동안 바꾼 디스크 파일은 실행 중인 원문을 바꾸지 않는다. 참조는 재생을 확인한 바이트를 연다.
  const left = fs.readFileSync(file("ward/left.sal"), "utf8");
  fs.writeFileSync(file("ward/left.sal"), left.replace("100 / n", "100 / (n + 1)"));
  const [pinned] = await c.stack();
  assert.ok(positive(pinned.source.sourceReference));
  assert.equal((await c.request("source", { sourceReference: pinned.source.sourceReference })).content, left);
  const panic = await c.step("continue");
  assert.equal(panic.reason, "exception");
  assert.equal((await c.request("exceptionInfo", { threadId: 1 })).exceptionId, "E_RUNTIME");
  const [fault] = await c.stack();
  assert.deepEqual([fault.name, fault.line, fault.column], ["ward.left::dose", 4, left.split("\n")[3].indexOf("100 / n") + 1 + 4]);
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.equal(c.history.find(m => m.event === "exited").body.exitCode, 1);
  // 종료 코드 1은 기록한 패닉과 같은 결과만의 근거가 아니므로 재현했다고 알리지 않는다. 일반 종료 알림만 남는다.
  assert.ok(said(c, /Salus program exited \(code 1\)\./));
  assert.ok(!said(c, NO_CLAIM));
  assert.equal(c.stdout, "read 4\n");
  assert.ok(c.stderr.endsWith(`${file("ward/left.sal")}:4:21: [E_RUNTIME] i32 division by zero\n`), c.stderr);
  assert.ok(!c.stderr.includes("/linked/"), "the recorded path must not appear");
  assert.deepEqual(fs.readFileSync(record), before);
});

test("disconnecting a replay at a breakpoint leaves the recording unchanged and the next replay completes", async t => {
  const state = keyState(t);
  const first = replayClient(t, path.join(recordingCases, "linked-v2.salrec"), state);
  const before = fs.readFileSync(first.record);
  const stamp = fs.statSync(first.record).mtimeMs;
  await startLinked(first.c, { "ward/left.sal": [{ line: 4 }] }, { replayFile: first.record });
  await first.c.event("stopped");
  await first.c.request("disconnect", { terminateDebuggee: true });
  await first.c.event("terminated");
  await new Promise(resolve => first.c.child.exitCode !== null || first.c.child.signalCode ? resolve() : first.c.child.once("close", resolve));
  assert.ok(!said(first.c, NO_CLAIM));
  assert.ok(!said(first.c, /Could not verify recording replay/));
  assert.deepEqual([fs.readFileSync(first.record), fs.statSync(first.record).mtimeMs], [before, stamp]);
  const again = new Client(t, null, { files: recordedTree(), entry: "app.sal", state });
  await startLinked(again, {}, { replayFile: first.record });
  await again.event("terminated");
  assert.equal(again.history.find(m => m.event === "exited").body.exitCode, 1);
  assert.equal(again.stdout, "read 4\n");
});

// 봉투는 Monocypher로 따로 봉인한다. 평문은 문서의 v2 형식대로 시험이 직접 만든다(test_cli.py의 record_payload와 같다).
function sealer(t) {
  const directory = fs.mkdtempSync(path.join(os.tmpdir(), "salus sealer "));
  t.after(() => fs.rmSync(directory, { recursive: true, force: true }));
  const program = path.join(directory, "seal");
  fs.writeFileSync(path.join(directory, "seal.c"), `#include "monocypher.h"
#include <stdio.h>
#include <stdlib.h>
int main(int argc, char** argv) {
  unsigned char key[32], nonce[24], mac[16];
  for (int i = 0; i < 32; ++i) sscanf(argv[1] + 2 * i, "%2hhx", &key[i]);
  FILE* in = fopen(argv[3], "rb"); static unsigned char plain[1 << 20], cipher[1 << 20];
  size_t n = fread(plain, 1, sizeof plain, in); fclose(in);
  FILE* random = fopen("/dev/urandom", "rb"); if (fread(nonce, 1, 24, random) != 24) return 1; fclose(random);
  crypto_aead_lock(cipher, mac, key, nonce, (const unsigned char*)argv[2], 8, plain, n);
  FILE* out = fopen(argv[4], "wb");
  fwrite(argv[2], 1, 8, out); fwrite(nonce, 1, 24, out); fwrite(mac, 1, 16, out); fwrite(cipher, 1, n, out);
  return fclose(out) != 0;
}
`);
  const third = path.join(compiler, "third_party/monocypher");
  execFileSync("cc", ["-std=c99", "-O1", "-I", third, path.join(directory, "seal.c"), path.join(third, "monocypher.c"), "-o", program]);
  return (target, plain) => {
    fs.writeFileSync(path.join(directory, "plain"), plain);
    execFileSync(program, [FIXTURE_KEY, "SALREC02", path.join(directory, "plain"), target]);
    fs.chmodSync(target, 0o600);
  };
}

function v2Payload(directory, consumed, { events, outcome }) {
  const u32 = value => { const b = Buffer.alloc(4); b.writeUInt32LE(value); return b; };
  const field = bytes => Buffer.concat([u32(bytes.length), bytes]);
  const names = ["", "ward.left", "ward.base", "ward.right"];
  const texts = ["app.sal", "ward/left.sal", "ward/base.sal", "ward/right.sal"].map(name => fs.readFileSync(path.join(directory, name)));
  const combined = sha256(Buffer.concat([Buffer.from("salus-linked-sources-v1\n"),
    ...texts.map(text => Buffer.concat([Buffer.from(text.length + ":"), text]))]));
  const input = sha256(Buffer.concat([Buffer.from("salus-replay-input-v1\n" + combined), consumed]));
  const event = ([kind, value, width]) => { const b = Buffer.alloc(17); b.writeUInt8(kind); b.writeBigUInt64LE(BigInt(value), 1);
    b.writeBigUInt64LE(BigInt(width), 9); return b; };
  return Buffer.concat([field(Buffer.from(path.join(directory, "app.sal"))), field(Buffer.from(`v1.${combined}.${input}`)),
    u32(4), ...names.map((name, i) => Buffer.concat([field(Buffer.from(name)), Buffer.from(sha256(texts[i]))])),
    Buffer.from([4 | 8]), u32(consumed.length), consumed, outcome, u32(events.length), ...events.map(event), u32(0)]);
}

test("a replay that diverges after running exits 2 without a completion notice; early refusals fail the launch", async t => {
  const state = keyState(t);
  const seal = sealer(t);
  const outcome = result => { const b = Buffer.alloc(5); b.writeUInt8(1); b.writeInt32LE(result, 1); return b; };
  const consumed = Buffer.from("synthetic-long\n");
  for (const [label, events, result, stdout, message] of [
    ["matching", [[1, 3, 0]], 14, "read 14\n20\n40\n", undefined],
    ["other result", [[1, 3, 0]], 15, "read 14\n20\n40\n", /Could not verify recording replay \(exit code 2\)/],
    ["residual tape", [[1, 3, 0], [1, 9, 0]], 14, "read 14\n20\n40\n", /Could not verify recording replay \(exit code 2\)/]]) {
    const c = new Client(t, null, { files: recordedTree(), entry: "app.sal", state });
    const record = path.join(c.directory, "crafted.salrec");
    seal(record, v2Payload(c.directory, consumed, { events, outcome: outcome(result) }));
    await startLinked(c, {}, { replayFile: record });
    await c.event("terminated");
    const code = label === "matching" ? 0 : 2;
    assert.equal(c.history.find(m => m.event === "exited").body.exitCode, code, label + c.stderr);
    assert.equal(c.stdout, stdout, label);
    assert.ok(!said(c, NO_CLAIM), label);
    if (code === 0) assert.ok(!c.history.some(m => m.event === "output" && m.body.category !== "telemetry"), label);
    if (code === 2) {
      assert.ok(said(c, message), label);
      assert.match(c.stderr, /^salus: (?:Schedule replay unfinished|replay input consumption or outcome differs)/m, label);
      const notice = c.history.find(m => m.event === "output" && message.test(m.body.output));
      assert.equal(notice.body.category, "important");
    }
  }
  // 바뀐 모듈과 다른 키는 ready 전에 거부한다. launch가 실패하고 정지·종료 코드 이벤트·프로그램 출력이 없다.
  // 거부한 자식은 stdin을 읽지 않고 끝나므로 단말 입력 없이 EOF만 준다.
  for (const label of ["stale module", "wrong key"]) {
    const other = label === "wrong key" ? keyState(t, "11".repeat(32)) : state;
    const { c, record, file } = replayClient(t, path.join(recordingCases, "linked-v2.salrec"), other, { input: "" });
    if (label === "stale module") fs.appendFileSync(file("ward/base.sal"), "// edited\n");
    await c.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
    const launch = c.raw("launch", { program: c.program, replayFile: record, stopOnEntry: true });
    await c.event("initialized");
    await c.request("configurationDone");
    const refused = await launch;
    assert.equal(refused.success, false, label);
    assert.match(refused.message, /Cannot start recording replay/);
    await c.event("terminated");
    assert.ok(!c.history.some(m => m.event === "stopped" || m.event === "exited"), label);
    assert.equal(c.stdout, "");
    assert.match(c.stderr, label === "wrong key" ? /authentication failed/ : /^salus: replay source has changed\n$/);
  }
});

const { execFile } = require("node:child_process");
const { promisify } = require("node:util");
const { readRecordingInfo, recordingMode, summaryMode, SUMMARY_MAX_BYTES } = require("../src/replay-profiles.cjs");
const repo = path.resolve(__dirname, "../../..");

// 확인한 기록과 키(published synthetic key)로 실제 CLI 조합을 확인한다. 이 판의 CLI는 요약 질의로 답한다. --summary를
// 모르는 직전 판 CLI는 SALUS_BASELINE_RECORD_RELOAD_COMPILER, --debug-sources도 모르는 그 이전 CLI는
// SALUS_BASELINE_REPLAY_COMPILER가 있으면 그것을, 없으면 그 옵션을 같은 문법 거부로 답하고 나머지를 이 CLI에 넘기는 대역을
// 쓴다. 이전 확장은 그 판의 replay-profiles.cjs를 git에서 꺼내 협상하지 않은 --info만 읽는다.
const BEFORE_REPLAY_DEBUG = "14abb18db09d5ad76d543a99cca6b213af97cdf9";
test("both generations of the CLI and the extension pick a debugger only for a negotiated v2 recording", async t => {
  const directory = await fs.promises.mkdtemp(path.join(os.tmpdir(), "salus replay info "));
  t.after(() => fs.promises.rm(directory, {recursive: true, force: true}));
  const state = path.join(directory, "state");
  await fs.promises.mkdir(path.join(state, "salus"), {recursive: true, mode: 0o700});
  await fs.promises.writeFile(path.join(state, "salus/record.key"), Buffer.from(FIXTURE_KEY, "hex"), {mode: 0o600});
  const cases = recordingCases;
  const v2 = path.join(directory, "linked-v2.salrec"), v1 = path.join(directory, "single-v1.salrec");
  for (const file of [v2, v1]) await fs.promises.copyFile(path.join(cases, path.basename(file)), file);
  const options = {env: {...process.env, XDG_STATE_HOME: state}, timeout: 10000, maxBuffer: 8192};
  const exec = promisify(execFile);
  const stand = async (name, option) => {
    const tool = path.join(directory, name);
    await fs.promises.writeFile(tool, "#!/bin/sh\nfor a in \"$@\"; do if [ \"$a\" = " + option + " ]; then " +
      "printf 'salus: invalid or repeated replay option\\nusage: salus replay SESSION.salrec --info\\n' >&2; exit 2; fi; done\n" +
      "exec '" + binary.replace(/'/g, "'\\''") + "' \"$@\"\n", {mode: 0o755});
    return tool;
  };
  const parentCli = process.env.SALUS_BASELINE_RECORD_RELOAD_COMPILER || await stand("salus before summary", "--summary");
  const oldCli = process.env.SALUS_BASELINE_REPLAY_COMPILER || await stand("salus before replay debugging", "--debug-sources");
  const pick = async (tool, file) => {
    const { level, mode } = await readRecordingInfo(spawn, tool, file, options);
    return [level, mode];
  };
  assert.deepEqual(await pick(binary, v2), ["summary", "debug"]);
  assert.deepEqual(await pick(binary, v1), ["summary", "debug"]);
  assert.deepEqual(await pick(parentCli, v2), ["negotiated", "debug"]);
  assert.deepEqual(await pick(parentCli, v1), ["negotiated", "debug"]);
  assert.deepEqual(await pick(oldCli, v2), ["legacy", "run"]);
  assert.deepEqual(await pick(oldCli, v1), ["legacy", "debug"]);
  const old = spawnSync("git", ["-C", repo, "show", BEFORE_REPLAY_DEBUG + ":editors/vscode/src/replay-profiles.cjs"]);
  if (old.status === 0) {
    const legacy = path.join(directory, "old-replay-profiles.cjs");
    await fs.promises.writeFile(legacy, old.stdout);
    const { recordingMode: oldMode } = require(legacy);
    const info = async (tool, file, extra = []) => JSON.parse((await exec(tool, ["replay", file, "--info", ...extra], options)).stdout);
    // 이전 확장 + 새 CLI는 이전처럼 v2를 noDebug로, v1을 디버거로 연다. 협상 응답(true)은 이전 확장이 열지 않는다.
    assert.equal(oldMode(await info(binary, v2)), "run");
    assert.equal(oldMode(await info(binary, v1)), "debug");
    assert.equal(oldMode(await info(binary, v2, ["--debug-sources", "1"])), undefined);
  }
  // 다른 키는 인증 실패이며 이전 질의로 다시 묻지 않는다.
  const other = path.join(directory, "other");
  await fs.promises.mkdir(path.join(other, "salus"), {recursive: true, mode: 0o700});
  await fs.promises.writeFile(path.join(other, "salus/record.key"), Buffer.alloc(32, 7), {mode: 0o600});
  const calls = [];
  const counted = (file, args, opts) => { calls.push(args); return spawn(file, args, opts); };
  await assert.rejects(readRecordingInfo(counted, binary, v2, {...options, env: {...options.env, XDG_STATE_HOME: other}}),
    error => error.code === 2 && /authentication failed/.test(error.stderr));
  assert.equal(calls.length, 1);
  // 응답하지 않는 도구의 시간 초과도 대체하지 않는다.
  const slow = path.join(directory, "slow salus");
  await fs.promises.writeFile(slow, "#!/bin/sh\nexec sleep 5\n", {mode: 0o755});
  calls.length = 0;
  await assert.rejects(readRecordingInfo(counted, slow, v2, {...options, timeout: 200}), error => error.killed === true);
  assert.equal(calls.length, 1);
});

// salus build로 만든 실행 파일이 소스 없이 스스로 남긴 v2 기록(engine native)을, 이 판의 확장은 협상한 메타데이터로
// 읽어 같은 트리의 MIR 디버거 재생으로 연다. 실패한 모듈 파일에서 멈추고 원래 패닉(종료 코드 1)으로 끝난다.
// 이전 확장은 native v2를 형식 밖으로 두고, native v1은 이전처럼 v1의 모양만 보고 디버거로 연다.
// SALUS_BASELINE_NATIVE_RECORD_COMPILER(이 단위 직전 판의 CLI)가 있으면 그 판독기가 기록을 거부하는지도 본다.
test("a native v2 recording from a built executable opens read-only in the replay debugger", async t => {
  const clang = process.env.SALUS_CLANGXX || "clang++";
  if (spawnSync(clang, ["--version"]).status !== 0) return t.skip("clang++ is required for salus build");
  const state = keyState(t);
  const work = fs.mkdtempSync(path.join(os.tmpdir(), "salus native record "));
  t.after(() => fs.rmSync(work, { recursive: true, force: true }));
  const tree = path.join(work, "tree");
  for (const [name, text] of Object.entries(recordedTree())) {
    fs.mkdirSync(path.dirname(path.join(tree, name)), { recursive: true });
    fs.writeFileSync(path.join(tree, name), text);
  }
  fs.writeFileSync(path.join(tree, "single.sal"), "module single;\nfn main() -> i32 { io::println(io::read_line()); -7 }\n");
  const env = { ...process.env, XDG_STATE_HOME: state };
  const pump = path.join(work, "pump"), single = path.join(work, "single");
  execFileSync(binary, ["build", "-o", pump, path.join(tree, "app.sal")], { env });
  execFileSync(binary, ["build", "-o", single, path.join(tree, "single.sal")], { env });
  fs.rmSync(tree, { recursive: true, force: true }); // 실행 파일은 소스 없이 기록한다.
  const v2 = path.join(work, "linked native.salrec"), v1 = path.join(work, "single native.salrec");
  const ran = spawnSync(pump, ["--record", v2, "--embed-input"], { input: "abcd\n", env, timeout: 20000 });
  assert.equal(ran.status, 1, ran.stderr.toString());
  assert.equal(ran.stdout.toString(), "read 4\n");
  assert.match(ran.stderr.toString(), /^audit:read 4\n.*ward\/left\.sal:4:21: \[E_RUNTIME\] i32 division by zero\n$/s);
  const scalar = spawnSync(single, ["--record", v1], { input: "x\r\n", env, timeout: 20000 });
  // io::read_line은 줄 끝(CRLF)까지 돌려주고 io::println이 개행을 더한다.
  assert.deepEqual([scalar.status, scalar.stdout.toString(), scalar.stderr.toString()], [0, "x\r\n\n", ""]);
  const exec = promisify(execFile);
  const options = { env, timeout: 10000, maxBuffer: 8192 };
  const linked = await readRecordingInfo(spawn, binary, v2, options);
  assert.equal(linked.mode, "debug");
  assert.deepEqual(linked.info, { version: 2, engine: "native", input: "embedded", events: linked.info.events,
    sources: 4, debugger: true });
  const plain = await readRecordingInfo(spawn, binary, v1, options);
  assert.deepEqual([plain.mode, plain.info], ["debug", { version: 1, engine: "native", input: "external", events: 0 }]);
  // 같은 기록의 협상하지 않은 응답은 debugger:false이고 noDebug 실행으로 연다(AST·MIR v2와 같다).
  const info = async (file, extra = []) => JSON.parse((await exec(binary, ["replay", file, "--info", ...extra], options)).stdout);
  const raw = await info(v2);
  assert.deepEqual(raw, { ...linked.info, debugger: false });
  assert.equal(recordingMode(raw, false), "run");
  assert.equal(recordingMode(raw, true), undefined);
  assert.equal(recordingMode(linked.info, false), undefined);
  assert.deepEqual(await info(v1, ["--debug-sources", "1"]), await info(v1));
  const old = spawnSync("git", ["-C", repo, "show", BEFORE_REPLAY_DEBUG + ":editors/vscode/src/replay-profiles.cjs"]);
  if (old.status === 0) {
    const legacy = path.join(work, "old-replay-profiles.cjs");
    fs.writeFileSync(legacy, old.stdout);
    const { recordingMode: oldMode } = require(legacy);
    assert.equal(oldMode(raw), undefined); // 이전 확장의 v2 엔진은 ast·mir뿐이다.
    assert.equal(oldMode(await info(v1)), "debug");
  }
  const previous = process.env.SALUS_BASELINE_NATIVE_RECORD_COMPILER;
  if (previous) {
    for (const file of [v1, v2]) {
      const refused = spawnSync(previous, ["replay", file, "--info"], { env });
      assert.deepEqual([refused.status, refused.stdout.toString(), refused.stderr.toString()],
        [2, "", "salus: invalid or unsupported recording\n"]);
    }
  }
  const { c, record, file } = replayClient(t, v2, state);
  const before = fs.readFileSync(record);
  await startLinked(c, { "ward/left.sal": [{ line: 4 }] }, { replayFile: record });
  assert.equal((await c.event("stopped")).body.reason, "breakpoint");
  assert.deepEqual(frames(await c.stack())[0], ["ward.left::dose", file("ward/left.sal"), 4, 5]);
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.equal(c.history.find(m => m.event === "exited").body.exitCode, 1);
  assert.equal(c.stdout, "read 4\n");
  assert.deepEqual(fs.readFileSync(record), before);
});

// 사용자가 DAP로 끊지 않아도 명령 파이프(FD 3)가 EOF에 이르면 처리계는 끝내지 않은 재생을 대조 없이 멈추고 0으로
// 끝낸다. 첫 go 직전, 첫 정지, 프로그램이 첫 줄을 출력한 뒤에 닫아도 어댑터는 일치했다고 알리지 않고, 기록은 그대로이며,
// 같은 기록을 다시 열면 끝까지 재생한다.
test("closing the command pipe of a v2 replay never claims the recording was verified", async t => {
  const state = keyState(t);
  const fixture = path.join(recordingCases, "linked-v2.salrec");
  const before = fs.readFileSync(fixture);
  for (const cut of ["before go", "at entry", "after output"]) {
    let child;
    const c = new Client(t, null, { files: recordedTree(), entry: "app.sal", state, onSpawn: spawned => {
      child = spawned;
      if (cut !== "before go") return;
      const commands = spawned.stdio[3];
      const write = commands.write.bind(commands);
      commands.write = (chunk, ...rest) => {
        if (!/(^|\n)go\n/.test(String(chunk))) return write(chunk, ...rest);
        commands.end();
        return true;
      };
    } });
    const record = path.join(c.directory, "copy.salrec");
    fs.copyFileSync(fixture, record);
    const breakpoints = cut === "after output" ? { "ward/left.sal": [{ line: 4 }] } : {};
    await startLinked(c, breakpoints, { replayFile: record, stopOnEntry: cut === "at entry" });
    if (cut !== "before go") {
      await c.event("stopped");
      child.stdio[3].end();
    }
    await c.event("terminated");
    if (child.exitCode === null && child.signalCode === null) await new Promise(resolve => child.once("close", resolve));
    assert.ok(child.exitCode === 0 || child.signalCode !== null, `${cut}: ${child.exitCode} ${c.stderr}`);
    assert.equal(c.stdout, cut === "after output" ? "read 4\n" : "", cut);
    assert.ok(!said(c, NO_CLAIM), cut);
    assert.ok(!said(c, /Could not verify recording replay/), cut);
    assert.ok(!c.stderr.includes("E_RUNTIME"), cut);
    assert.deepEqual(fs.readFileSync(record), before, cut);
  }
  const again = new Client(t, null, { files: recordedTree(), entry: "app.sal", state });
  const record = path.join(again.directory, "copy.salrec");
  fs.copyFileSync(fixture, record);
  await startLinked(again, {}, { replayFile: record });
  await again.event("terminated");
  assert.equal(again.history.find(m => m.event === "exited").body.exitCode, 1);
  assert.equal(again.stdout, "read 4\n");
});

// ----- 기록하는 여러 파일 디버그 세션(F5의 recordFile, salus debug --editor --record) ------------------------------
// 키는 시험이 만든 빈 상태 디렉터리에서 세션이 성립할 때 처음 만든다. 기록 메타데이터는 같은 상태로 실제 CLI에 묻는다.
const BEFORE_DEBUG_RECORD = "d8fbfe2596522de7c098a226380ee942e21a7342";

function freshState(t) {
  const state = fs.mkdtempSync(path.join(os.tmpdir(), "salus record state "));
  t.after(() => fs.rmSync(state, { recursive: true, force: true }));
  return state;
}
const recordInfo = (file, state, extra = []) => JSON.parse(execFileSync(binary, ["replay", file, "--info", ...extra],
  { encoding: "utf8", env: { ...process.env, XDG_STATE_HOME: state } }));
const closed = child => new Promise(resolve => child.exitCode !== null || child.signalCode ? resolve() : child.once("close", resolve));
const STORED = { version: 2, engine: "mir", sources: 4 };

test("F5 with recordFile saves a linked session stopped in an imported file and continued to its end, which replays", async t => {
  const state = freshState(t);
  const c = new Client(t, null, { files: recordedTree(), entry: "app.sal", state, input: "synthetic-long\nunused tail\n" });
  const record = path.join(c.directory, "세션 기록.salrec");
  const file = name => path.join(c.directory, name);
  await startLinked(c, { "ward/right.sal": [{ line: 4 }] }, { recordFile: record });
  assert.equal((await c.event("stopped")).body.reason, "breakpoint");
  const stack = await c.stack();
  assert.deepEqual(frames(stack), [["ward.right::dose", file("ward/right.sal"), 4, 5], ["main", file("app.sal"), 11, 5]]);
  assert.equal((await c.locals(stack[0])).values.n, "5");
  // 기록하는 연결 세션도 판을 협상한다. 같은 바이트의 적용은 판을 만들지 않으므로 교체 지점을 남기지 않는다.
  assert.deepEqual(await c.request("salus/reload"), { status: "unchanged", revision: 1 });
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  await closed(c.child);
  assert.equal(c.history.find(m => m.event === "exited").body.exitCode, 0);
  assert.equal(c.stdout, "read 14\n20\n40\n");
  assert.ok(!said(c, /Could not save|Saved /));
  assert.deepEqual(recordInfo(record, state), { ...STORED, input: "external", events: 1, debugger: false });
  assert.deepEqual(recordInfo(record, state, ["--debug-sources", "1"]), { ...STORED, input: "external", events: 1, debugger: true });
  assert.equal(fs.statSync(path.join(state, "salus/record.key")).mode & 0o777, 0o600);
  // 다른 위치의 같은 트리에서 어댑터의 읽기 전용 재생으로 열면 같은 모듈의 같은 줄에서 멈추고 끝까지 대조한다.
  const again = new Client(t, null, { files: recordedTree(), entry: "app.sal", state });
  const input = path.join(again.directory, "input.txt");
  fs.writeFileSync(input, "synthetic-long\nanother tail\n");
  await startLinked(again, { "ward/right.sal": [{ line: 4 }] }, { replayFile: record, replayInput: input });
  await again.event("stopped");
  assert.deepEqual(frames(await again.stack())[0], ["ward.right::dose", path.join(again.directory, "ward/right.sal"), 4, 5]);
  await again.request("continue", { threadId: 1 });
  await again.event("terminated");
  assert.equal(again.history.find(m => m.event === "exited").body.exitCode, 0);
  assert.equal(again.stdout, "read 14\n20\n40\n");
});

// Stop(disconnect)은 기록하는 세션의 FD 3만 닫는다. 처리계는 그 EOF를 중지로 보고 관찰한 앞부분을 게시한 뒤 0으로 끝난다.
// go 직전에 닫혀도 소스 목록을 승인했으므로 성립한 세션이다. 확장은 두 질의 관례 모두에서 이 기록을 중단 기록으로 알아보고,
// 이전 확장은 형식 밖으로 보고 열지 않는다.
// 이 판의 CLI가 쓰는 중단 기록은 끝난 자리("end")를 담고 그 자리까지 재생한다("ended"). 정지에서 끝나면 그 정지(오른쪽
// 모듈 4행, 순번 10), 첫 go 전이면 "start"다. 0.34.0 확장의 상세 판별은 "end"를 모르는 필드로 무시해 이전처럼 "interrupted"로
// 알리고, 요약은 그 확장의 한도(177바이트)를 넘으므로 그 확장의 재생 명령은 기록을 열 수 없다고 알린다. 어느 쪽도 열지 않는다.
test("stopping a recorded linked session at a breakpoint or before go leaves an interrupted recording", async t => {
  const state = freshState(t);
  const options = { env: { ...process.env, XDG_STATE_HOME: state }, timeout: 10000, maxBuffer: 8192 };
  const directory = fs.mkdtempSync(path.join(os.tmpdir(), "salus old extension "));
  t.after(() => fs.rmSync(directory, { recursive: true, force: true }));
  const legacy = path.join(directory, "replay-profiles.cjs");
  const old = spawnSync("git", ["-C", repo, "show", BEFORE_DEBUG_RECORD + ":editors/vscode/src/replay-profiles.cjs"]);
  if (old.status === 0) fs.writeFileSync(legacy, old.stdout);
  for (const cut of ["breakpoint", "before go"]) {
    let child;
    const c = new Client(t, null, { files: recordedTree(), entry: "app.sal", state, input: "synthetic-long\n", onSpawn: spawned => {
      child = spawned;
      if (cut !== "before go") return;
      const commands = spawned.stdio[3];
      const write = commands.write.bind(commands);
      commands.write = (chunk, ...rest) => {
        if (!/(^|\n)go\n/.test(String(chunk))) return write(chunk, ...rest);
        commands.end();
        return true;
      };
    } });
    const record = path.join(c.directory, cut + ".salrec");
    await startLinked(c, cut === "breakpoint" ? { "ward/right.sal": [{ line: 4 }] } : {}, { recordFile: record });
    if (cut === "breakpoint") {
      await c.event("stopped");
      await c.request("disconnect", { terminateDebuggee: true });
    }
    await c.event("terminated");
    await closed(child);
    assert.deepEqual([child.exitCode, child.signalCode], [0, null], cut + ": " + c.stderr);
    assert.equal(c.stdout, cut === "breakpoint" ? "read 14\n20\n" : "", cut);
    assert.ok(!c.stderr.includes("E_RUNTIME"), cut);
    const end = cut === "breakpoint"
      ? { kind: "site", task: "1", revision: 1, source: 3, line: 4, column: 5, sequence: "10" }
      : { kind: "start", task: "0", revision: 0, source: 0, line: 0, column: 0, sequence: "0" };
    const expected = { ...STORED, input: cut === "breakpoint" ? "external" : "empty", events: cut === "breakpoint" ? 1 : 0,
      debugger: false, replayable: false, interrupted: true, reloads: [], end };
    for (const extra of [[], ["--debug-sources", "1"]]) assert.deepEqual(recordInfo(record, state, extra), expected, cut);
    const { reloads, ...summary } = expected;
    assert.deepEqual(recordInfo(record, state, ["--debug-sources", "1", "--summary"]), { ...summary, reloadCount: 0 }, cut);
    assert.deepEqual(await readRecordingInfo(spawn, binary, record, options),
      { info: { ...summary, reloadCount: 0 }, level: "summary", mode: "ended" }, cut);
    assert.equal(recordingMode(expected, false), "ended");
    const previous = extensionAt(t, "8efb95b");
    if (previous) {
      assert.equal(previous["replay-profiles"].recordingMode(expected, false), "interrupted", cut);
      await assert.rejects(previous["replay-profiles"].readRecordingInfo(spawn, binary, record, options),
        error => error.code === "ERR_CHILD_PROCESS_STDIO_MAXBUFFER", cut);
    }
    if (fs.existsSync(legacy)) {
      const { recordingMode: oldMode } = require(legacy);
      assert.equal(oldMode(expected, true), undefined, cut);
      assert.equal(oldMode(expected, false), undefined, cut);
    }
  }
});

// 교체 지점이 많은 정상 기록도 확장의 실제 판별 경로(readRecordingInfo → 실제 CLI 자식 프로세스)에서 "reloaded"다.
// 기록하는 세션에서 같은 정지에 멈춘 채 본문을 번갈아 저장해 적용한다(여러 파일 v2 120번, 단일 소스 v1 180번).
// 두 상세 응답 모두 예전 출력 한도(8,192바이트)를 넘는다. 이 판의 CLI에는 교체 지점 수와 상관없이 짧은 요약으로 묻는다.
// 요약을 모르는 직전 판 CLI(SALUS_BASELINE_RECORD_RELOAD_COMPILER, 없으면 --summary만 그 문법 거부로 답하는 대역)의
// 상세 응답은 모으지 않고 조각마다 판별한다. 실제 직전 판 판독기는 여러 판 v2를 거부하며, 그 거부는 다시 묻지 않는다.
test("recordings with many reload points are classified through the real --info query", async t => {
  const state = freshState(t);
  const exec = promisify(execFile);
  const { INFO_MAX_BYTES } = require("../src/replay-profiles.cjs");
  const options = { env: { ...process.env, XDG_STATE_HOME: state }, timeout: 10000, maxBuffer: 8192 };
  const reloadMany = async (c, file, bodies, count) => {
    for (let i = 0; i < count; ++i) {
      fs.writeFileSync(file, bodies[i % 2]);
      assert.deepEqual(await c.request("salus/reload"), { status: "applied", revision: i + 2 });
    }
  };
  const linked = new Client(t, null, { files: twinTree(), entry: "app.sal", state });
  const revised = path.join(linked.directory, "many revisions.salrec");
  await startLinked(linked, { "ward/left.sal": [{ line: 5 }] }, { recordFile: revised });
  await linked.event("stopped");
  await reloadMany(linked, path.join(linked.directory, "ward/left.sal"),
    [twinModule("left").replace("n + n", "n * 10"), twinModule("left")], 120);
  await linked.request("setBreakpoints", { source: { path: path.join(linked.directory, "ward/left.sal") }, breakpoints: [] });
  await linked.request("continue", { threadId: 1 });
  await linked.event("terminated");
  await closed(linked.child);
  assert.equal(linked.stdout, "2\n2\n4\n4\n");
  const lines = ["module solo;", "fn pick() -> i32 {", "    let n: i32 = 1;", "    n", "}", "fn main() {", "    io::println(pick());", "}"];
  const single = new Client(t, lines, { state });
  const edited = path.join(single.directory, "many edits.salrec");
  const text = fs.readFileSync(single.program, "utf8");
  await single.start([4], false, true, { recordFile: edited });
  await single.event("stopped");
  await reloadMany(single, single.program, [text.replace("= 1", "= 2"), text], 180);
  await single.request("continue", { threadId: 1 });
  await single.event("terminated");
  await closed(single.child);
  assert.equal(single.stdout, "1\n");
  const baseline = process.env.SALUS_BASELINE_RECORD_RELOAD_COMPILER;
  let parent = baseline;
  if (!parent) {
    parent = path.join(state, "salus before summary");
    fs.writeFileSync(parent, "#!/bin/sh\nfor a in \"$@\"; do if [ \"$a\" = --summary ]; then " +
      "printf 'salus: invalid or repeated replay option\\nusage: salus replay SESSION.salrec --info\\n' >&2; exit 2; fi; done\n" +
      "exec '" + binary.replace(/'/g, "'\\''") + "' \"$@\"\n", { mode: 0o755 });
  }
  for (const [record, count, version] of [[revised, 120, 2], [edited, 180, 1]]) {
    const raw = await exec(binary, ["replay", record, "--info", "--debug-sources", "1"], { ...options, maxBuffer: INFO_MAX_BYTES });
    assert.ok(raw.stdout.length > 8192, `${version}: ${raw.stdout.length}`);
    await assert.rejects(exec(binary, ["replay", record, "--info", "--debug-sources", "1"], options),
      error => error.code === "ERR_CHILD_PROCESS_STDIO_MAXBUFFER");
    const { reloads, ...rest } = JSON.parse(raw.stdout);
    assert.equal(reloads.length, count);
    const brief = await exec(binary, ["replay", record, "--info", "--debug-sources", "1", "--summary"], options);
    assert.deepEqual(JSON.parse(brief.stdout), { ...rest, reloadCount: count });
    // 실제 CLI가 쓴 요약 한 줄이다. 순번을 담은 v2 여러 판 기록은 끝에 "sourcesFrom"이 붙는다(입력 방식·수의 자릿수에
    // 따라 161바이트를 넘을 수 있다. replay.test.cjs의 한도 시험을 본다).
    const { sourcesFrom, ...head } = rest;
    assert.equal(brief.stdout, JSON.stringify({ ...head, reloadCount: count,
      ...(sourcesFrom === undefined ? {} : { sourcesFrom }) }) + "\n");
    assert.ok(Buffer.byteLength(brief.stdout) <= SUMMARY_MAX_BYTES, brief.stdout);
    assert.equal(rest.sourcesFrom, true, brief.stdout);
    // 끝까지 실행한 여러 판 기록은 판별 원문 저장소로 연다("sources"). 0.36.0과 함께 나온 CLI부터 단일 소스(v1)도 같다.
    const mode = "sources";
    assert.deepEqual(await readRecordingInfo(spawn, binary, record, options),
      { info: { ...rest, reloadCount: count }, level: "summary", mode }, `${version}`);
    const calls = [];
    const counted = (file, args, opts) => { calls.push(args); return spawn(file, args, opts); };
    if (baseline) {
      await assert.rejects(readRecordingInfo(counted, parent, record, options),
        error => error.code === 2 && error.stderr === "salus: invalid or unsupported recording\n");
    } else {
      assert.deepEqual(await readRecordingInfo(counted, parent, record, options),
        { info: { ...rest, reloadCount: count }, level: "negotiated", mode }, `${version} ${parent}`);
    }
    assert.deepEqual(calls.map(args => args.slice(2)), [["--info", "--debug-sources", "1", "--summary"],
      ["--info", "--debug-sources", "1"]]);
  }
});

test("a destination that appears during a recorded session is never replaced and the adapter reports the unsaved recording", async t => {
  const state = freshState(t);
  const c = new Client(t, null, { files: recordedTree(), entry: "app.sal", state, input: "synthetic\n" });
  const record = path.join(c.directory, "경합.salrec");
  await startLinked(c, { "ward/right.sal": [{ line: 4 }] }, { recordFile: record });
  await c.event("stopped");
  fs.writeFileSync(record, "winner");
  fs.chmodSync(record, 0o640);
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  // 프로그램은 ward.right에서 패닉했지만 기록을 게시하지 못했으므로 2로 끝나고, 이긴 파일은 바이트·권한 그대로다.
  assert.equal(c.history.find(m => m.event === "exited").body.exitCode, 2);
  assert.equal(c.stdout, "read 9\n40\n");
  assert.match(c.stderr, /salus: recording already exists; choose a new filename\n$/);
  const notice = c.history.find(m => m.event === "output" && /Could not save recording \(exit code 2\)/.test(m.body.output));
  assert.equal(notice?.body.category, "important");
  assert.ok(!said(c, /Saved|Salus program exited/));
  assert.deepEqual([fs.readFileSync(record, "utf8"), fs.statSync(record).mode & 0o777], ["winner", 0o640]);
  // 이미 있는 목적지는 프로그램 효과 전에 거부하므로 launch가 실패한다. 정지·종료 코드 이벤트와 출력이 없다.
  // 거부한 자식은 stdin을 읽지 않으므로 입력 없이 EOF만 준다.
  const d = new Client(t, null, { files: recordedTree(), entry: "app.sal", state });
  await d.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
  const launch = d.raw("launch", { program: d.program, recordFile: record });
  await d.event("initialized");
  await d.request("configurationDone");
  const refused = await launch;
  assert.equal(refused.success, false);
  assert.match(refused.message, /Cannot start recorded debug session/);
  await d.event("terminated");
  assert.ok(!d.history.some(m => m.event === "stopped" || m.event === "exited"));
  assert.deepEqual([d.stdout, d.stderr], ["", "salus: recording already exists; choose a new filename\n"]);
  assert.equal(fs.readFileSync(record, "utf8"), "winner");
});

// 기록하는 연결 세션이 io::read_line()에서 프로그램 입력을 기다리는 동안의 Stop이다. 어댑터는 명령 채널(FD 3)만 닫고,
// 처리계는 그 EOF를 직접 보고 기다리던 입력을 더 읽지 않은 채 중단 기록을 게시해 강제 종료(GRACE 뒤 SIGKILL) 전에 0으로
// 끝난다. 명령 채널이 열린 채 프로그램 입력만 끝나면 이전처럼 그 입력의 EOF로 끝까지 실행한다.
const waitingTree = () => ({
  "app.sal": "module waiting;\nimport care.reply;\nfn main() -> i32 {\n    io::println(\"waiting\");\n" +
    "    let line = io::read_line();\n    io::println(line);\n    trace::audit(\"finished\");\n    io::println(\"after\");\n" +
    "    reply::code(text::byte_len(line))\n}\n",
  "care/reply.sal": "module care.reply;\nexport fn code(n: i32) -> i32 {\n    100 / (n - 5) - 25\n}\n"
});
async function eventually(label, condition) {
  for (const deadline = Date.now() + 7000; !condition();) {
    if (Date.now() > deadline) throw new Error("Timed out waiting for " + label);
    await new Promise(resolve => setTimeout(resolve, 10));
  }
}

test("Stop while a recorded linked program waits for input publishes the interrupted recording without SIGKILL", async t => {
  const state = freshState(t);
  for (const plan of ["stop", "stop then late input", "program input EOF"]) {
    const c = new Client(t, null, { files: waitingTree(), entry: "app.sal", state, input: null });
    const record = path.join(c.directory, plan.replace(/ /g, "-") + ".salrec");
    await startLinked(c, {}, { recordFile: record });
    c.child.stdin.on("error", () => {});
    await eventually("the program prompt", () => c.stdout === "waiting\n");
    const started = Date.now();
    if (plan === "program input EOF") c.child.stdin.end("half");
    else {
      await c.request("disconnect", { terminateDebuggee: true });
      if (plan === "stop then late input") setTimeout(() => { if (c.child.stdin.writable) c.child.stdin.write("LATE\n"); }, 300);
    }
    await c.event("terminated");
    await closed(c.child);
    assert.deepEqual([c.child.exitCode, c.child.signalCode], [0, null], plan + ": " + c.stderr);
    if (plan === "program input EOF") {
      assert.equal(c.stdout, "waiting\nhalf\nafter\n");
      assert.match(c.stderr, /audit:finished\n/);
      assert.deepEqual(recordInfo(record, state), { ...STORED, sources: 2, input: "external", events: 0, debugger: false });
      continue;
    }
    assert.ok(Date.now() - started < 1500, plan + " waited for the forced stop");
    await new Promise(resolve => setTimeout(resolve, 400));
    assert.equal(c.stdout, "waiting\n", plan);
    assert.doesNotMatch(c.stderr, /audit:finished|E_RUNTIME/, plan);
    // 끝난 자리는 io::read_line()의 읽기(5행 16열)이고, 그 전 정지는 4·5행의 두 사이트다.
    assert.deepEqual(recordInfo(record, state), { ...STORED, sources: 2, input: "empty", events: 0, debugger: false, replayable: false,
      interrupted: true, reloads: [], end: { kind: "input", task: "1", revision: 1, source: 0, line: 5, column: 16, sequence: "2" } },
      plan);
  }
});

// ----- 연결한 프로그램의 스케줄 탐색 결과를 디버거로 열고 저장한다 -----
// 두 모듈 lib/left.sal·lib/right.sal의 같은 3행이 입력에 따라 실패한다. 빈 입력은 상한(256회)에 걸려 종료 코드 3으로
// 끝나며 그동안 반환값 1과 2를 찾는다. 시작 파일은 .salproj에서 떨어진 src/에 있고, 경로에 공백·한글·문자 그대로의 ${...}가 있다.
const SCHEDULE_ROOT = "탐색 ${workspaceFolder} 폴더";
const checkModule = name => `module lib.${name};\nexport fn check(count: i32) {\n    assert(count == 2);\n}\n`;
// ----- 여러 판 기록의 편집기 재생(sourcesFrom) -----------------------------------------------------------------
// 기록하는 F5 세션(recordFile + keepSources)이 판을 게시하고, 실행 기록 재생(replayFile + sourcesFrom)이 실제 CLI로 그
// 기록을 기록한 정지에서 다시 적용한다. 프레임은 그 프레임이 시작한 판의 원문으로 연다. 디스크 바이트가 그 판과 같으면
// 원래 경로, 아니면 그 판의 원문 참조(저장소의 바이트)다.
const lines = (c, name) => c.history.filter(m => m.event === "output" && m.body.output.startsWith(name)).map(m => m.body);

async function recordUsageRevisions(t, state, authenticateSources = false) {
  const c = new Client(t, null, { files: twinTree(), entry: "app.sal", state });
  const file = name => path.join(c.directory, name);
  const record = path.join(state, "revised.salrec"), kept = path.join(state, "kept");
  const original = { left: twinModule("left"), right: twinModule("right") };
  const edited = { left: original.left.replace("n + n", "n * 10"), right: original.right.replace("n + n", "n * 100") };
  await startLinked(c, { "ward/left.sal": [{ line: 5 }] }, { recordFile: record, keepSources: kept, authenticateSources });
  await c.event("stopped");
  fs.writeFileSync(file("ward/left.sal"), edited.left);
  assert.deepEqual(await c.request("salus/reload"), { status: "applied", revision: 2 });
  await c.step("continue");
  fs.writeFileSync(file("ward/right.sal"), edited.right);
  assert.deepEqual(await c.request("salus/reload"), { status: "applied", revision: 3 });
  await c.request("setBreakpoints", { source: { path: file("ward/left.sal") }, breakpoints: [] });
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  await closed(c.child);
  assert.equal(c.stdout, "2\n2\n20\n200\n");
  // 저장소에는 판 1의 세 파일과 판 2의 left.sal, 판 3의 right.sal이 해시 이름으로 있다.
  const texts = [fs.readFileSync(file("app.sal"), "utf8"), original.left, original.right, edited.left, edited.right];
  assert.deepEqual(fs.readdirSync(kept).sort(), [...texts.map(sha256), ...(authenticateSources ? [".salus-source-auth"] : [])].sort());
  return { record, kept, original, edited };
}

test("a real authenticated single-source recording without reloads replays and displays the retained source", async t => {
  const state = freshState(t);
  const recordFile = path.join(state, "session.salrec"), keepSources = path.join(state, "kept");
  const first = ["module auth;", "fn main() {", "    io::println(7);", "}"];
  const record = new Client(t, first, { state });
  const original = fs.readFileSync(record.program, "utf8");
  await record.start([], false, true, { recordFile, keepSources, authenticateSources: true });
  await record.event("terminated");
  await closed(record.child);
  assert.equal(record.stdout, "7\n");
  const replay = new Client(t, first.map(line => line.replace("println(7)", "println(99)")), { state });
  await replay.start([], true, true, { replayFile: recordFile, sourcesFrom: keepSources, requireSourceAuth: true });
  await replay.event("stopped");
  const [frame] = await replay.stack();
  assert.ok(positive(frame.source.sourceReference));
  assert.equal((await replay.request("source", { sourceReference: frame.source.sourceReference })).content, original);
  await replay.request("continue", { threadId: 1 });
  await replay.event("terminated");
  await closed(replay.child);
  assert.equal(replay.stdout, "7\n");
});

test("a real authenticated linked replay opens retained revisions after the working tree changes", async t => {
  const state = freshState(t);
  const { record, kept, original, edited } = await recordUsageRevisions(t, state, true);
  const c = new Client(t, null, { files: twinTree(), entry: "app.sal", state });
  const left = path.join(c.directory, "ward/left.sal");
  fs.writeFileSync(left, original.left.replace("n + n", "n * 99"));
  await startLinked(c, { "ward/left.sal": [{ line: 5 }] },
    { replayFile: record, sourcesFrom: kept, requireSourceAuth: true });
  await c.event("stopped");
  const [first] = await c.stack();
  assert.ok(positive(first.source.sourceReference));
  assert.equal((await c.request("source", { sourceReference: first.source.sourceReference })).content, original.left);
  await c.step("continue");
  const [second] = await c.stack();
  assert.ok(positive(second.source.sourceReference));
  assert.notEqual(second.source.sourceReference, first.source.sourceReference);
  assert.equal((await c.request("source", { sourceReference: second.source.sourceReference })).content, edited.left);
  await c.request("setBreakpoints", { source: { path: left }, breakpoints: [] });
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  await closed(c.child);
  assert.equal(c.stdout, "2\n2\n20\n200\n");
});

test("a kept revision recording replays from its source store and every frame opens the text of its own revision", async t => {
  const state = freshState(t);
  const { record, kept, original, edited } = await recordUsageRevisions(t, state);
  // 디스크가 판 1인 트리다. 판 2·3의 바뀐 파일은 저장소에서 온다.
  const commands = [];
  const c = new Client(t, null, { files: twinTree(), entry: "app.sal", state,
    observeCommands: text => commands.push(...String(text).split("\n").filter(Boolean)) });
  const file = name => path.join(c.directory, name);
  const early = await startLinked(c, { "ward/left.sal": [{ line: 5 }], "ward/right.sal": [{ line: 5, condition: "n == 2" }] },
    { replayFile: record, sourcesFrom: kept });
  assert.deepEqual(commands.slice(0, 2), ["sources 1", "revisions 1"]);
  // 재생 세션은 저장 시 적용의 참여 파일을 알리지 않는다.
  assert.equal(c.history.some(m => m.event === "salus/sources"), false);
  assert.deepEqual((await c.event("stopped")).body.hitBreakpointIds, [early["ward/left.sal"][0].id]);
  assert.deepEqual(frames(await c.stack()), [["ward.left::twice", file("ward/left.sal"), 5, 5], ["main", file("app.sal"), 5, 5]]);
  assert.equal((await c.stack())[0].source.sourceReference, undefined);
  // 함수 본문 적용은 보내지 않고 이전 읽기 전용 재생과 같이 거부한다.
  assert.match((await c.raw("salus/reload")).message, /^Recording replay fixes the recorded file bundle read-only/);
  assert.ok(!commands.some(line => line.startsWith("reload")), commands.join("\n"));
  // 계속하면 기록한 순번에서 판 2를 적용해 디버그 콘솔에 알린다. 다음 정지는 판 2로 시작한 left::twice(2)다.
  assert.deepEqual((await c.step("continue")).hitBreakpointIds, [early["ward/left.sal"][0].id]);
  assert.deepEqual(lines(c, "Applied recorded function bodies"), [{ category: "console",
    output: "Applied recorded function bodies left.sal line 5 column 5 (task 1). Revision 2\n" }]);
  const [active, caller] = await c.stack();
  assert.deepEqual([active.name, active.source.name, active.source.path], ["ward.left::twice", "left.sal (recorded revision 2)",
    file("ward/left.sal")]);
  assert.ok(positive(active.source.sourceReference));
  assert.equal((await c.request("source", { sourceReference: active.source.sourceReference })).content, edited.left);
  assert.deepEqual([caller.name, caller.source.path, caller.source.sourceReference, caller.line], ["main", file("app.sal"),
    undefined, 7]);
  assert.equal((await c.locals(active)).values.k, "20");
  // 판 3은 이 정지에서 적용한다. right::twice(2)는 판 3으로 실행되며 판마다 다시 건 조건 중단점(n == 2)에서 멈춘다.
  assert.deepEqual((await c.step("continue")).hitBreakpointIds, [early["ward/right.sal"][0].id]);
  const [right] = await c.stack();
  assert.equal(right.source.name, "right.sal (recorded revision 3)");
  assert.equal((await c.request("source", { sourceReference: right.source.sourceReference })).content, edited.right);
  assert.equal((await c.locals(right)).values.k, "200");
  assert.equal(commands.filter(line => /^bp \d+ 2:5\th\tcn == 2$/.test(line)).length, 3, commands.join("\n"));
  // 판의 원문 참조는 읽기 전용이며 중단점을 받지 않는다. 공개하지 않은 (판, 파일)의 참조는 열지 않는다.
  const refused = await c.request("setBreakpoints", { source: { sourceReference: right.source.sourceReference },
    breakpoints: [{ line: 5 }] });
  assert.deepEqual([refused.breakpoints[0].verified, refused.breakpoints[0].message],
    [false, "Recorded revision source. Set breakpoints on the saved original file."]);
  assert.equal((await c.raw("source", { sourceReference: 2 * 3 + 1 })).success, false);
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.equal(c.stdout, "2\n2\n20\n200\n");
  assert.equal(c.history.find(m => m.event === "exited").body.exitCode, 0);
  assert.equal(lines(c, "Applied recorded function bodies").length, 2);
  assert.ok(!said(c, NO_CLAIM));
  // 디스크가 마지막 판인 트리에서는 판 1의 left.sal이 처리계가 보낸 원문(저장소의 바이트)이고 판 2의 left.sal은 원래 경로다.
  const last = new Client(t, null, { files: { ...twinTree(), "ward/left.sal": edited.left, "ward/right.sal": edited.right },
    entry: "app.sal", state });
  await startLinked(last, { "ward/left.sal": [{ line: 5 }] }, { replayFile: record, sourcesFrom: kept });
  await last.event("stopped");
  const [historic] = await last.stack();
  assert.equal(historic.source.name, "left.sal (recorded revision 1)");
  assert.equal((await last.request("source", { sourceReference: historic.source.sourceReference })).content, original.left);
  // 판 1의 원문 참조는 이전과 같은 문구로 중단점을 거부한다.
  assert.equal((await last.request("setBreakpoints", { source: { sourceReference: historic.source.sourceReference },
    breakpoints: [{ line: 5 }] })).breakpoints[0].message, "Snapshot source loaded when debugging began. Set breakpoints on the saved original file.");
  await last.step("continue");
  const leftPath = path.join(last.directory, "ward/left.sal");
  const [current] = await last.stack();
  assert.deepEqual([current.source.path, current.source.sourceReference], [leftPath, undefined]);
  // 원래 경로를 작성자 없는 FIFO로 바꿔도 스택 응답은 기다리지 않고 메모리에 있는 판 2의 원문 참조다. 차단 읽기라면 아래의
  // 지연 작성자가 3초 뒤 FIFO를 열 때까지 이벤트 루프가 멈춘다.
  fs.rmSync(leftPath);
  execFileSync("mkfifo", [leftPath]);
  const writer = spawn(process.execPath, ["-e", "setTimeout(() => { const fs = require('node:fs'); const fd = fs.openSync(" +
    "process.argv[1], fs.constants.O_RDWR | fs.constants.O_NONBLOCK); fs.writeSync(fd, 'x'); fs.closeSync(fd); }, 3000)",
    leftPath], { stdio: "ignore" });
  t.after(() => writer.kill());
  const asked = Date.now();
  const [piped] = await last.stack();
  assert.ok(Date.now() - asked < 1000, `stackTrace waited ${Date.now() - asked} ms on a FIFO`);
  assert.equal(piped.source.name, "left.sal (recorded revision 2)");
  assert.equal((await last.request("source", { sourceReference: piped.source.sourceReference })).content, edited.left);
  // 크기가 다른 큰 일반 파일은 읽지 않고(해시가 같을 수 없다) 같은 원문 참조로 연다.
  fs.rmSync(leftPath);
  fs.writeFileSync(leftPath, Buffer.alloc(8 << 20, 0x20));
  const sizes = [];
  const readFileSync = fs.readFileSync;
  fs.readFileSync = (file, ...rest) => {
    sizes.push(typeof file === "number" ? fs.fstatSync(file).size : fs.statSync(file).size);
    return readFileSync(file, ...rest);
  };
  let large;
  try { [large] = await last.stack(); } finally { fs.readFileSync = readFileSync; }
  assert.equal(large.source.name, "left.sal (recorded revision 2)");
  assert.ok(!sizes.includes(8 << 20), sizes.join(","));
  await last.request("continue", { threadId: 1 });
  await last.event("terminated");
  assert.equal(last.stdout, "2\n2\n20\n200\n");
});

test("revisions recorded before the first go and twice at one stop are announced in order and reverted bytes open at their path", async t => {
  const state = freshState(t);
  const c = new Client(t, null, { files: twinTree(), entry: "app.sal", state });
  const file = name => path.join(c.directory, name);
  const record = path.join(state, "early.salrec"), kept = path.join(state, "kept");
  const ten = twinModule("left").replace("n + n", "n * 10");
  // 구성을 마치기 전(첫 go 전)에 판 2를 적용한 뒤, left.sal:5의 첫 정지에서 판 3(right)과 판 4(left를 판 1로 되돌림)를 적용한다.
  await c.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
  const launch = c.raw("launch", { program: c.program, recordFile: record, keepSources: kept });
  await c.event("initialized");
  await c.request("setBreakpoints", { source: { path: file("ward/left.sal") }, breakpoints: [{ line: 5 }] });
  assert.equal((await launch).success, true);
  fs.writeFileSync(file("ward/left.sal"), ten);
  assert.deepEqual(await c.request("salus/reload"), { status: "applied", revision: 2 });
  await c.request("configurationDone");
  await c.event("stopped");
  fs.writeFileSync(file("ward/right.sal"), twinModule("right").replace("n + n", "n * 100"));
  assert.deepEqual(await c.request("salus/reload"), { status: "applied", revision: 3 });
  fs.writeFileSync(file("ward/left.sal"), twinModule("left"));
  assert.deepEqual(await c.request("salus/reload"), { status: "applied", revision: 4 });
  await c.request("setBreakpoints", { source: { path: file("ward/left.sal") }, breakpoints: [] });
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  await closed(c.child);
  assert.equal(c.stdout, "10\n100\n4\n200\n");
  const sequence = recordInfo(record, state).reloads.map(point => point.sequence);
  assert.deepEqual([sequence[0], sequence[1] === sequence[2]], ["0", true]);
  // 디스크는 판 1(= 판 4의 left.sal)이다. 첫 문장에서 멈추는 재생이다.
  const replay = new Client(t, null, { files: twinTree(), entry: "app.sal", state });
  const at = name => path.join(replay.directory, name);
  const early = await startLinked(replay, { "ward/left.sal": [{ line: 5 }] }, { replayFile: record, sourcesFrom: kept,
    stopOnEntry: true });
  assert.equal((await replay.event("stopped")).body.reason, "entry");
  assert.deepEqual(lines(replay, "Applied recorded function bodies").map(body => body.output),
    ["Applied recorded function bodies before program start. Revision 2\n"]);
  // main은 처음부터 판 2로 실행한다. app.sal의 판 2 바이트는 디스크와 같으므로 원래 경로다.
  const [entry] = await replay.stack();
  assert.deepEqual([entry.name, entry.source.path, entry.source.sourceReference], ["main", at("app.sal"), undefined]);
  assert.deepEqual((await replay.step("continue")).hitBreakpointIds, [early["ward/left.sal"][0].id]);
  const [stopped] = await replay.stack();
  assert.equal(stopped.source.name, "left.sal (recorded revision 2)");
  assert.equal((await replay.request("source", { sourceReference: stopped.source.sourceReference })).content, ten);
  assert.equal((await replay.locals(stopped)).values.k, "10");
  // 같은 정지에서 판 3과 판 4를 차례로 알린다. 판 4로 시작한 left::twice(2)는 디스크와 같은 바이트이므로 원래 경로다.
  await replay.step("continue");
  assert.deepEqual(lines(replay, "Applied recorded function bodies").slice(1).map(body => body.output),
    ["Applied recorded function bodies left.sal line 5 column 5 (task 1). Revision 3\n",
     "Applied recorded function bodies left.sal line 5 column 5 (task 1). Revision 4\n"]);
  const [reverted] = await replay.stack();
  assert.deepEqual([reverted.source.path, reverted.source.sourceReference], [at("ward/left.sal"), undefined]);
  assert.equal((await replay.locals(reverted)).values.k, "4");
  await replay.request("continue", { threadId: 1 });
  await replay.event("terminated");
  assert.equal(replay.stdout, "10\n100\n4\n200\n");
});

// keepSources 없는 기록 구성의 시작 실패는 0.33.0과 같은 문구다. 이미 있는 기록 파일을 목적지로 주어 두 판의 어댑터를 같은
// CLI로 나란히 시작한다.
test("a recording launch without keepSources keeps the 0.33.0 failure wording", async t => {
  const parent = extensionAt(t, EDITOR_REPLAY_BASELINE);
  const sessions = [["current", SalusDebugSession], ...(parent ? [["0.33.0", parent["debug-adapter"].SalusDebugSession]] : [])];
  const answers = [];
  const prevLocale = process.env.SALUS_LOCALE;
  process.env.SALUS_LOCALE = "ko";
  try {
    for (const [label, Session] of sessions) {
      const state = freshState(t);
      const c = new Client(t, ["module solo;", "fn main() {", "    io::println(1);", "}"], { state, input: "", Session });
      const record = path.join(state, "taken.salrec");
      fs.writeFileSync(record, "already here");
      await c.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
      const launch = c.raw("launch", { program: c.program, recordFile: record });
      await c.event("initialized");
      await c.request("configurationDone");
      const answer = await launch;
      await c.event("terminated");
      assert.equal(fs.readFileSync(record, "utf8"), "already here", label);
      answers.push([answer.success, answer.message]);
    }
    assert.deepEqual(answers[0], [false, "기록하는 디버그 세션을 시작하지 못했습니다. 기록 파일이 이미 있거나 그 디렉터리·암호화 " +
      "키에 쓸 수 없는지, 입력 파일을 읽을 수 있는지 디버그 터미널의 salus 메시지를 확인하세요. 기록은 저장하지 않았습니다."]);
    if (parent) assert.deepEqual(answers[1], answers[0]);
  } finally {
    if (prevLocale === undefined) delete process.env.SALUS_LOCALE;
    else process.env.SALUS_LOCALE = prevLocale;
  }
});

// 시작 파일이 FIFO나 장치 파일이면 어댑터는 그 읽기를 기다리지 않고(처리계도 그 경로에서 기다리게 된다) 처리계를 띄우기
// 전에 정의된 오류로 시작을 끝낸다. 종류는 열지 않고 stat으로 보므로 읽기 권한이 없는(000) FIFO와 열 수 없을 수 있는
// /dev/tty도 같고, 여러 판 재생 구성(저장소에 시작 소스가 있어 CLI라면 재생할 수 있다)도 같다. 차단 읽기라면 FIFO에서는
// 아래의 지연 작성자가 열 때까지 멈추고, 열기만 검사하면 000 FIFO는 CLI를 띄우며 /dev/null은 빈 원문으로 처리계를 띄운다.
const NOT_REGULAR = "Program in launch configuration is not a regular file (FIFO or device). Specify a Salus source file or .salproj.";
function delayedWriter(t, fifo) {
  const writer = spawn(process.execPath, ["-e", "setTimeout(() => { try { const fs = require('node:fs'); const fd = " +
    "fs.openSync(process.argv[1], fs.constants.O_RDWR | fs.constants.O_NONBLOCK); fs.writeSync(fd, 'x'); fs.closeSync(fd); " +
    "} catch {} }, 3000)", fifo], { stdio: "ignore" });
  t.after(() => writer.kill());
}
async function refusedLaunch(c, config) {
  await c.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
  const asked = Date.now();
  const answer = await c.raw("launch", config);
  const waited = Date.now() - asked;
  await c.event("terminated");
  return { answer, waited };
}
test("a FIFO or device file as the program fails the launch at once without starting the compiler", async t => {
  const fifo = new Client(t, ["module solo;", "fn main() {}"], {});
  fs.rmSync(fifo.program);
  execFileSync("mkfifo", [fifo.program]);
  delayedWriter(t, fifo.program);
  const locked = new Client(t, ["module solo;", "fn main() {}"], {});
  fs.rmSync(locked.program);
  execFileSync("mkfifo", [locked.program]);
  fs.chmodSync(locked.program, 0);
  const cases = [[fifo, { program: fifo.program }], [locked, { program: locked.program }],
    [new Client(t, ["module solo;", "fn main() {}"], {}), { program: "/dev/null" }],
    [new Client(t, ["module solo;", "fn main() {}"], {}), { program: "/dev/tty" }]];
  // 판별 원문 저장소로 재생하는 구성(replayFile·sourcesFrom)에는 이 검사를 하지 않는다(0.36.0, 아래 시험).
  for (const [c, config] of cases) {
    const { answer, waited } = await refusedLaunch(c, config);
    assert.ok(waited < 1000, `launch waited ${waited} ms on ${config.program}`);
    assert.deepEqual([answer.success, answer.message], [false, NOT_REGULAR], JSON.stringify(config));
    assert.equal(c.child, undefined, config.program);
  }
  // 디렉터리·없는 경로·읽기 권한 없는 정규 파일은 어댑터가 거르지 않고 처리계를 띄워 그 진단으로 시작 실패를 알린다.
  // 권한 비트를 우회해 읽을 수 있는 계정이면 000 정규 파일은 읽기 실패의 전제가 성립하지 않으므로 대조하지 않는다.
  const unreadable = new Client(t, ["module solo;", "fn main() {}"], { input: "" });
  fs.chmodSync(unreadable.program, 0);
  let readable = true;
  try { fs.closeSync(fs.openSync(unreadable.program, "r")); } catch { readable = false; }
  for (const [c, program] of [[new Client(t, ["module solo;"], { input: "" }), os.tmpdir()],
    [new Client(t, ["module solo;"], { input: "" }), path.join(os.tmpdir(), "salus missing " + process.pid + ".sal")],
    ...(readable ? [] : [[unreadable, unreadable.program]])]) {
    const { answer } = await refusedLaunch(c, { program });
    assert.equal(answer.success, false, program);
    assert.notEqual(answer.message, NOT_REGULAR, program);
    assert.ok(c.child, program);
    assert.match(c.stderr, /^salus: cannot read/, program);
  }
});

// 실시간 리로드의 후보 파일이 작성자 없는 FIFO로 바뀌어도 어댑터와 처리계 모두 기다리지 않는다. 그 파일은 읽을 수 없는
// 파일과 같으므로(어댑터는 '!'로 세고 처리계도 정규 파일만 읽는다) 지운 경우와 같은 답이다. 단일 소스는 어댑터가 요청을
// 보내지 않고 읽을 수 없다고 답한다. 처리계가 차단 읽기라면 지연 작성자가 열 때까지(3초) 답이 없다.
test("a hot reload whose candidate became a FIFO answers at once like one whose file was deleted", async t => {
  const answers = {};
  for (const kind of ["deleted", "fifo"]) {
    const c = new Client(t, null, { files: twinTree(), entry: "app.sal" });
    await startLinked(c, { "ward/left.sal": [{ line: 5 }] });
    await c.event("stopped");
    const left = path.join(c.directory, "ward/left.sal");
    fs.rmSync(left);
    if (kind === "fifo") {
      execFileSync("mkfifo", [left]);
      delayedWriter(t, left);
    }
    const asked = Date.now();
    const answer = await c.raw("salus/reload");
    answers[kind] = { success: answer.success, message: answer.message, waited: Date.now() - asked };
    // 실패한 적용은 판을 바꾸지 않는다. 멈춘 호출과 다음 호출 모두 판 1로 끝난다.
    await c.step("continue");
    await c.request("continue", { threadId: 1 });
    await c.event("terminated");
    assert.equal(c.stdout, "2\n2\n4\n4\n", kind);
  }
  assert.ok(answers.fifo.waited < 1000, `salus/reload waited ${answers.fifo.waited} ms on a FIFO`);
  assert.deepEqual([answers.fifo.success, answers.fifo.message], [answers.deleted.success, answers.deleted.message]);
  assert.match(answers.fifo.message, /^Modified source failed checks\. \[E_MODULE_NOT_FOUND\] app\.sal line 2 column 8$/);
  const solo = new Client(t, ["module solo;", "fn main() {", "    io::println(1);", "}"], {});
  await solo.start([3]);
  await solo.event("stopped");
  fs.rmSync(solo.program);
  execFileSync("mkfifo", [solo.program]);
  delayedWriter(t, solo.program);
  const asked = Date.now();
  const refused = await solo.raw("salus/reload");
  assert.ok(Date.now() - asked < 1000, `single-source salus/reload waited ${Date.now() - asked} ms`);
  assert.deepEqual([refused.success, refused.message], [false, "Cannot read the source file being debugged."]);
  await solo.request("continue", { threadId: 1 });
  await solo.event("terminated");
  assert.equal(solo.stdout, "1\n");
});

test("a missing revision text ends the replay instead of showing another revision as that one", async t => {
  const state = freshState(t);
  const { record, kept, edited } = await recordUsageRevisions(t, state);
  // 처리계가 판 2를 확인한 뒤 저장소의 그 파일이 사라졌다. 어댑터는 디스크(판 1)를 판 2로 보이지 않고 끝낸다.
  const c = new Client(t, null, { files: twinTree(), entry: "app.sal", state });
  await startLinked(c, { "ward/left.sal": [{ line: 5 }] }, { replayFile: record, sourcesFrom: kept });
  await c.event("stopped");
  const moved = path.join(state, "moved");
  fs.renameSync(path.join(kept, sha256(edited.left)), moved);
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.ok(said(c, /^Original source of recorded revision 2 \(left\.sal\) is missing on disk and in the source store; stopping debugging\.\n$/));
  assert.equal(c.history.filter(m => m.event === "stopped").length, 1);
  assert.equal(lines(c, "Applied recorded function bodies").length, 0);
});

// 어느 조합도 조용히 다른 판의 원문을 보이지 않는다. 아래 세 시험이 조합마다 그 끝을 고정한다.
const EDITOR_REPLAY_BASELINE = "3363f6b";
const NEEDS_SOURCES = "salus: this session reloaded function bodies; replay it with --sources-from DIR holding the sources " +
  "of every revision (salus debug --keep-sources DIR saves them)\n";

// 이전 판 확장의 세 모듈(어댑터, 기록 판별, 기록 명령)을 git에서 꺼낸다. 기록 명령이 require하는 vscode는 빈 대역이다.
// 저장소 기록이 없으면 undefined다.
function extensionAt(t, commit) {
  const files = ["debug-adapter.cjs", "replay-profiles.cjs", "recordings.cjs"];
  const shown = files.map(name => spawnSync("git", ["-C", repo, "show", commit + ":editors/vscode/src/" + name]));
  if (shown.some(result => result.status !== 0)) return undefined;
  const directory = fs.mkdtempSync(path.join(os.tmpdir(), "salus parent extension "));
  t.after(() => fs.rmSync(directory, { recursive: true, force: true }));
  files.forEach((name, i) => fs.writeFileSync(path.join(directory, name), shown[i].stdout));
  fs.mkdirSync(path.join(directory, "node_modules/vscode"), { recursive: true });
  fs.writeFileSync(path.join(directory, "node_modules/vscode/index.js"), "module.exports = {};\n");
  return Object.fromEntries(files.map(name => [name.slice(0, -4), require(path.join(directory, name))]));
}

// 0.33.0 확장 + 이 판의 CLI: 실행 기록 재생 명령은 요약을 "reloaded"로 판별해 열지 않는다. 손으로 쓴 시작 구성(0.33.0이
// 모르는 sourcesFrom을 적어도)은 0.33.0의 replayArgs가 --sources-from 없이 넘기므로, 처리계가 ready 전에 원문 저장소가
// 필요하다는 문구와 종료 코드 2로 거부하고 0.33.0 어댑터는 시작 실패로 알린다. 프로그램 출력·정지는 없다.
test("the 0.33.0 extension never opens a revision recording: its command reports it and its own arguments are refused before ready", async t => {
  const parent = extensionAt(t, EDITOR_REPLAY_BASELINE);
  if (!parent) return t.skip("the parent extension needs the repository history");
  const state = freshState(t);
  const { record, kept } = await recordUsageRevisions(t, state);
  const summary = recordInfo(record, state, ["--debug-sources", "1", "--summary"]);
  assert.equal(parent["replay-profiles"].summaryMode(summary), "reloaded");
  assert.equal(summaryMode(summary), "sources");
  const argv = config => parent.recordings.replayArgs(config, true);
  const c = new Client(t, null, { files: twinTree(), entry: "app.sal", state, input: "",
    Session: parent["debug-adapter"].SalusDebugSession, argv });
  assert.deepEqual(argv({ replayFile: record, program: c.program, sourcesFrom: kept }),
    ["replay", record, "--source", c.program, "--debug", "--editor"]);
  await c.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
  const launch = c.raw("launch", { program: c.program, replayFile: record, sourcesFrom: kept });
  await c.event("initialized");
  await c.request("configurationDone");
  const answer = await launch;
  assert.deepEqual([answer.success, answer.message],
    [false, "실행 기록 재생을 시작하지 못했습니다. 터미널에서 소스, 입력 또는 암호화 키의 진단을 확인하세요."]);
  await c.event("terminated");
  assert.deepEqual([c.stdout, c.stderr], ["", NEEDS_SOURCES]);
  assert.equal(c.history.some(m => m.event === "stopped"), false);
});

// 판을 협상하지 않는 클라이언트의 처리계 쪽 규칙이다. 0.33.0 어댑터의 FD 대화를 이 시험 도우미가 만든 이 판의 인수
// (--sources-from 포함)로 돌린다. 0.33.0 확장 자체는 이 인수를 만들지 않는다(위 시험). 그 어댑터는 replayReload를 모르므로
// sources 1만 승인하고 go를 보내며, 처리계는 기록한 판을 알리지 않고 프로그램 효과 전에 종료 코드 2로 끝낸다.
test("a client that accepts the source table but not revisions is stopped before any effect even when given --sources-from", async t => {
  const parent = extensionAt(t, EDITOR_REPLAY_BASELINE);
  if (!parent) return t.skip("the parent adapter needs the repository history");
  const state = freshState(t);
  const { record, kept } = await recordUsageRevisions(t, state);
  const sent = [];
  const c = new Client(t, null, { files: twinTree(), entry: "app.sal", state, Session: parent["debug-adapter"].SalusDebugSession,
    observeCommands: text => sent.push(...String(text).split("\n").filter(Boolean)) });
  await startLinked(c, { "ward/left.sal": [{ line: 5 }] }, { replayFile: record, sourcesFrom: kept });
  await c.event("terminated");
  assert.ok(sent.includes("sources 1") && !sent.includes("revisions 1"), sent.join("\n"));
  assert.equal(c.history.some(m => m.event === "stopped"), false);
  assert.equal(c.stdout, "");
  assert.equal(c.stderr, "salus: this editor debugger cannot show the recorded revisions of this replay; update the " +
    "Salus extension, or run salus replay --sources-from DIR --debug in a terminal\n");
});

// 이 판의 어댑터는 기록한 판을 알리는 처리계와만 연다. 이전 CLI(SALUS_BASELINE_EDITOR_REVISION_REPLAY_COMPILER, 없으면 그
// 거부를 흉내 내는 대역)는 ready 전에 거부하므로 시작이 실패하고, 판을 알리지 않는 처리계와는 시작하지 않는다.
test("this adapter starts a revision replay only with a compiler that announces the recorded revisions", async t => {
  const state = freshState(t);
  const { record, kept } = await recordUsageRevisions(t, state);
  const tools = fs.mkdtempSync(path.join(os.tmpdir(), "salus old cli "));
  t.after(() => fs.rmSync(tools, { recursive: true, force: true }));
  const quoted = "'" + binary.replace(/'/g, "'\\''") + "'";
  let parentCli = process.env.SALUS_BASELINE_EDITOR_REVISION_REPLAY_COMPILER;
  if (!parentCli) {
    parentCli = path.join(tools, "salus before editor revision replay");
    fs.writeFileSync(parentCli, "#!/bin/sh\nfor a in \"$@\"; do if [ \"$a\" = --sources-from ]; then for b in \"$@\"; do " +
      "if [ \"$b\" = --editor ]; then printf 'salus: replay --debug --editor cannot replay a reloaded recording yet; use " +
      "replay --debug in a terminal\\n' >&2; exit 2; fi; done; fi; done\nexec " + quoted + " \"$@\"\n", { mode: 0o755 });
  }
  const refused = new Client(t, null, { files: twinTree(), entry: "app.sal", state, binary: parentCli, input: "" });
  await refused.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
  const launch = refused.raw("launch", { program: refused.program, replayFile: record, sourcesFrom: kept });
  await refused.event("initialized");
  await refused.request("configurationDone");
  const answer = await launch;
  assert.equal(answer.success, false);
  assert.match(answer.message, /^Cannot start multi-revision recording replay\./);
  await refused.event("terminated");
  assert.equal(refused.stderr, "salus: replay --debug --editor cannot replay a reloaded recording yet; use replay --debug in a terminal\n");
  // 판을 알리지 않는 처리계(여기서는 --sources-from을 빼고 여러 판이 아닌 기록을 재생하는 대역)와는 시작하지 않는다.
  const complete = path.join(state, "complete.salrec");
  const plain = new Client(t, null, { files: twinTree(), entry: "app.sal", state });
  execFileSync(binary, ["run", "--engine", "mir", "--record", complete, plain.program],
    { env: { ...process.env, XDG_STATE_HOME: state } });
  const silent = path.join(tools, "salus without revisions");
  fs.writeFileSync(silent, "#!/bin/sh\nskip=0\nfor a in \"$@\"; do shift; if [ $skip = 1 ]; then skip=0; continue; fi; " +
    "if [ \"$a\" = --sources-from ]; then skip=1; continue; fi; set -- \"$@\" \"$a\"; done\nexec " + quoted + " \"$@\"\n",
    { mode: 0o755 });
  const guarded = new Client(t, null, { files: twinTree(), entry: "app.sal", state, binary: silent });
  await guarded.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
  const started = guarded.raw("launch", { program: guarded.program, replayFile: complete, sourcesFrom: kept });
  await guarded.event("initialized");
  await guarded.request("configurationDone");
  const result = await started;
  assert.deepEqual([result.success, result.message], [false, "This Salus binary does not support editor replay of multi-revision recordings. " +
    "Update Salus or run `salus replay --sources-from DIR --debug` in a terminal."]);
  await guarded.event("terminated");
  assert.equal(guarded.stdout, "");
  const strict = new Client(t, null, { files: twinTree(), entry: "app.sal", state, binary: silent,
    argv: config => ["replay", config.replayFile, "--source", config.program, "--debug", "--editor"] });
  await strict.request("initialize", { adapterID: "salus", pathFormat: "path" });
  const unauthenticated = strict.raw("launch", { program: strict.program, replayFile: complete, sourcesFrom: kept,
    requireSourceAuth: true });
  await strict.event("initialized");
  await strict.request("configurationDone");
  const blocked = await unauthenticated;
  assert.equal(blocked.success, false);
  assert.match(blocked.message, /^Salus did not authenticate the source store\./);
  await strict.event("terminated");
  assert.equal(strict.stdout, "");
  // sourcesFrom은 replayFile과 함께 절대 경로로만 받는다.
  const bad = new Client(t, null, { files: twinTree(), entry: "app.sal", state });
  await bad.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
  for (const args of [{ replayFile: record, sourcesFrom: "kept" }, { sourcesFrom: kept }, { replayFile: record, sourcesFrom: 3 }]) {
    const reply = await bad.raw("launch", { program: bad.program, ...args });
    assert.deepEqual([reply.success, reply.message], [false, "Specify an absolute directory path in sourcesFrom when using replayFile."], JSON.stringify(args));
  }
});

const scheduleTree = () => ({
  [SCHEDULE_ROOT + "/src/lib/race.sal"]: "module lib.race;\n\nexport fn increment(cell: AtomicI32) {\n    let previous = cell.load();\n" +
    "    cell.store(previous + 1);\n}\n\nexport async fn update(cell: AtomicI32) { increment(cell); }\n",
  [SCHEDULE_ROOT + "/src/lib/left.sal"]: checkModule("left"),
  [SCHEDULE_ROOT + "/src/lib/right.sal"]: checkModule("right"),
  [SCHEDULE_ROOT + "/src/app.sal"]: "module app;\nimport std.io;\nimport lib.race;\nimport lib.left;\nimport lib.right;\n\n" +
    "export async fn main() -> i32 {\n    let gate = text::field(io::read_line(), \"|\", 0);\n    let cell = AtomicI32::new(0);\n" +
    "    task::scope(async |s| {\n        s.spawn(race::update(cell));\n        s.spawn(race::update(cell));\n    }).await;\n" +
    "    let count = cell.load();\n    if gate == \"LEFT\" { left::check(count); }\n    if gate == \"RIGHT\" { right::check(count); }\n" +
    "    io::println(count);\n    count\n}\n",
  [SCHEDULE_ROOT + "/race.salproj"]: 'entry "src/app.sal";\n',
  [SCHEDULE_ROOT + "/empty.txt"]: "",
  [SCHEDULE_ROOT + "/left.txt"]: "LEFT|SCHEDULE-INPUT-CANARY\n",
  [SCHEDULE_ROOT + "/right.txt"]: "RIGHT|SCHEDULE-INPUT-CANARY\n"
});
const PARENT_EXTENSION = "7b3ba53fa1d07c4e9b0ba4a1e40b096554dc4eef"; // 탐색 결과를 디버거로 열기 전 판이다.

// schedules.cjs가 쓰는 vscode API의 대역이다. Quick Pick마다 picks의 다음 선택 함수가 항목을 고른다.
function fakeVscode(settings, picks, folder) {
  const log = { picks: [], started: [], info: [], replayed: [] };
  const vscode = {
    ProgressLocation: { Notification: 15 }, DebugConfigurationProviderTriggerKind: { Dynamic: 2 },
    workspace: { isTrusted: true, getWorkspaceFolder: () => folder,
      getConfiguration: () => ({ get: (key, fallback) => settings[key] ?? fallback }) },
    window: {
      withProgress: (_, task) => task({}, { isCancellationRequested: false, onCancellationRequested: () => ({ dispose() {} }) }),
      showQuickPick: async (items, options) => { log.picks.push({ items, options }); return picks.shift()?.(items); },
      showInformationMessage: async message => { log.info.push(message); }
    },
    debug: { startDebugging: async (_, config) => { log.started.push(config); return true; } }
  };
  return { vscode, log, replay: async (target, options) => { log.replayed.push(options); } };
}

// 확장의 schedules.cjs를 vscode 대역으로 읽는다. 같은 파일을 다른 대역으로 다시 읽을 수 있게 캐시를 비운다.
function loadSchedules(file, vscode) {
  const Module = require("node:module");
  const dependents = [file, path.join(path.dirname(file), "compiler.cjs")];
  const load = Module._load;
  for (const name of dependents) delete require.cache[name];
  Module._load = function (request, ...rest) { return request === "vscode" ? vscode : load.call(this, request, ...rest); };
  try { return require(file); }
  finally {
    Module._load = load;
    for (const name of dependents) delete require.cache[name];
  }
}

// 부모 판의 schedules.cjs·replay-profiles.cjs를 꺼내 둔다. 저장소 이력이 없으면 undefined다.
function parentExtension(t) {
  const files = {};
  for (const name of ["schedules.cjs", "replay-profiles.cjs"]) {
    const old = spawnSync("git", ["-C", repo, "show", PARENT_EXTENSION + ":editors/vscode/src/" + name]);
    if (old.status !== 0) return undefined;
    files[name] = old.stdout;
  }
  const directory = fs.mkdtempSync(path.join(os.tmpdir(), "salus parent extension "));
  t.after(() => fs.rmSync(directory, { recursive: true, force: true }));
  for (const [name, text] of Object.entries(files)) fs.writeFileSync(path.join(directory, name), text);
  // require 캐시는 실제 경로를 키로 쓴다(macOS의 임시 디렉터리는 심볼릭 링크 아래에 있다).
  return fs.realpathSync(path.join(directory, "schedules.cjs"));
}

// 실제 부모 판 CLI(SALUS_BASELINE_SCHEDULE_COMPILER) 또는 그 CLI와 같은 거부를 내는 대역에 탐색 인수를 기록하는 래퍼를 씌운다.
function scheduleCli(directory, kind) {
  const log = path.join(directory, kind + " calls.log");
  const file = path.join(directory, "salus " + kind);
  const quote = text => "'" + text.replace(/'/g, "'\\''") + "'";
  const baseline = kind === "parent" && process.env.SALUS_BASELINE_SCHEDULE_COMPILER;
  const refuse = option => `for a in "$@"; do if [ "$a" = ${option} ]; then printf "salus: unknown, incomplete or repeated option ` +
    `'%s'\\nusage: salus check FILE\\n" ${option} >&2; exit 2; fi; done\n`;
  fs.writeFileSync(file, "#!/bin/sh\nfor a in \"$@\"; do printf '%s\\037' \"$a\"; done >> " + quote(log) + "; printf '\\n' >> " +
    quote(log) + "\n" + (kind !== "current" && !baseline ? refuse("--debug-sources") : "") +
    (kind === "ancient" ? refuse("--fingerprint") : "") + "exec " + quote(baseline || binary) + " \"$@\"\n", { mode: 0o755 });
  const calls = () => fs.existsSync(log) ? fs.readFileSync(log, "utf8").split("\n").filter(Boolean)
    .map(line => line.split("\x1f").slice(0, -1)) : [];
  return { file, calls, reset: () => fs.rmSync(log, { force: true }) };
}

// 디버그 구성을 debug.cjs와 같이 해석해 실제 어댑터로 시작한다(파일 URL·폴더 상대 경로를 절대 경로로).
function resolvedLaunch(config, folder) {
  const absolute = value => value === undefined ? undefined : path.resolve(folder || "", readConfigPath(value, folder));
  return { ...config, program: absolute(config.program), scheduleInput: absolute(config.scheduleInput) };
}

const { readConfigPath } = require("../src/replay-profiles.cjs");

function scheduleWorld(t, tool = binary) {
  const c = new Client(t, null, { files: scheduleTree(), entry: SCHEDULE_ROOT + "/src/app.sal", input: null });
  const root = path.join(c.directory, SCHEDULE_ROOT);
  const target = { uri: { toString: () => "file://" + encodeURI(c.program) }, source: c.program, compiler: tool, cwd: path.dirname(c.program) };
  return { c, root, target, folder: { uri: { fsPath: root } }, file: name => path.join(root, name) };
}

test("a linked exploration opens the chosen normal result or module panic in the MIR debugger with the explored path", async t => {
  const { c, target, folder, file } = scheduleWorld(t);
  const schedules = require.resolve("../src/schedules.cjs");
  // 명시한 빈 입력: 상한에 걸린 탐색(종료 코드 3)이 찾은 반환값 1을 고르면 첫 문장에서 멈추고, 계속하면 그 결과로 끝난다.
  const normal = fakeVscode({ inputFile: "empty.txt" }, [items => items.find(item => item.result === 1)], folder);
  await loadSchedules(schedules, normal.vscode).exploreSchedules(target, path.join(c.directory, "store"), false, normal.replay);
  const [menu] = normal.log.picks;
  assert.match(menu.options.title, /^Salus Schedule Exploration - 256 runs - Run limit - 4 files$/);
  assert.deepEqual(menu.items.filter(i => i.store || i.run).map(i => i.label),
    ["$(save) Save replay profile from list...", "$(terminal) Replay with MIR interpreter without debugger..."]);
  const [config] = normal.log.started;
  assert.deepEqual([config.stopOnEntry, config.stopOnPanic, config.name], [true, undefined, "Salus Replay - app.sal - return 1"]);
  assert.equal(readConfigPath(config.scheduleInput), file("empty.txt"));
  assert.equal(readConfigPath(config.program), c.program);
  await c.start([], false, true, resolvedLaunch(config));
  assert.equal((await c.event("stopped")).body.reason, "entry");
  assert.deepEqual((await c.stack()).map(f => [f.name, f.source.path]), [["main", c.program]]);
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.deepEqual([c.stdout, c.history.find(m => m.event === "exited").body.exitCode], ["1\n", 0]);
  assert.deepEqual([normal.log.replayed, fs.existsSync(path.join(c.directory, "store"))], [[], false]);

  // 외부 입력으로 찾은 모듈 패닉: 패닉한 실제 모듈 파일의 3행에서 stopOnPanic으로 멈추고, 보호 값과 입력 원문은 나가지 않는다.
  const p = scheduleWorld(t);
  const panic = fakeVscode({ inputFile: "left.txt" }, [items => items[0]], p.folder);
  await loadSchedules(schedules, panic.vscode).exploreSchedules(p.target, path.join(p.c.directory, "store"), false, panic.replay);
  assert.equal(panic.log.picks[0].items[0].label, "Runtime Panic - left.sal line 3");
  const [pinned] = panic.log.started;
  assert.deepEqual([pinned.stopOnPanic, pinned.stopOnEntry, pinned.name], [true, undefined, "Salus Replay - app.sal - panic left.sal line 3"]);
  const left = p.file("src/lib/left.sal");
  const breakpoints = await startLinked(p.c, { [SCHEDULE_ROOT + "/src/lib/race.sal"]: [{ line: 5, condition: "previous == 0" }] },
    resolvedLaunch(pinned));
  assert.equal(breakpoints[SCHEDULE_ROOT + "/src/lib/race.sal"][0].verified, false);
  assert.equal((await p.c.event("stopped")).body.reason, "breakpoint");
  assert.equal((await p.c.step("continue")).reason, "breakpoint");
  assert.equal((await p.c.step("continue")).reason, "exception");
  const [check, main] = await p.c.stack();
  assert.deepEqual([check.name, check.source.path, check.line, main.source.path], ["lib.left::check", left, 3, p.c.program]);
  assert.equal((await p.c.locals(check)).values.count, "1");
  assert.equal((await p.c.locals(main)).values.gate, "<masked>");
  await assert.rejects(p.c.request("salus/reload"), /Sources are fixed during deterministic replay/);
  await p.c.request("continue", { threadId: 1 });
  await p.c.event("terminated");
  assert.equal(p.c.history.find(m => m.event === "exited").body.exitCode, 1);
  assert.doesNotMatch(JSON.stringify(p.c.history), /SCHEDULE-INPUT-CANARY/);
});

test("saved linked witnesses are kept apart by panic file, resumed, deleted and refuse a changed input byte or module", async t => {
  const { c, root, target, folder, file } = scheduleWorld(t);
  const schedules = require.resolve("../src/schedules.cjs");
  const store = path.join(c.directory, "store");
  // 목록 안의 저장 항목과 저장 명령. 두 경로 모두 실행·디버그 세션을 만들지 않는다.
  const fromList = fakeVscode({ inputFile: "left.txt" }, [items => items.find(i => i.store), items => items[0]], folder);
  await loadSchedules(schedules, fromList.vscode).exploreSchedules(target, store, false, fromList.replay);
  assert.ok(fromList.log.picks[1].items.every(i => !i.store && !i.run));
  const direct = fakeVscode({ inputFile: "right.txt" }, [items => items[0]], folder);
  await loadSchedules(schedules, direct.vscode).exploreSchedules(target, store, true, direct.replay);
  assert.ok(direct.log.picks[0].items.every(i => !i.store && !i.run));
  for (const ui of [fromList, direct]) assert.deepEqual([ui.log.started, ui.log.replayed], [[], []]);
  const { profiles } = require("../src/replay-profiles.cjs");
  const saved = await profiles(store, () => true, root);
  assert.deepEqual(saved.map(e => e.config.name.replace(/ · [0-9a-f]{12}$/, "")).sort(),
    ["Salus Replay - app.sal - panic left.sal line 3", "Salus Replay - app.sal - panic right.sal line 3"]);
  assert.deepEqual(saved.map(e => e.config.schedulePath)[0], saved.map(e => e.config.schedulePath)[1]);
  // 폴더 안의 구성은 폴더 상대 경로이고, 문자 그대로의 ${...}는 file:./ 표기로 변수 치환을 피한다.
  assert.ok(saved.every(e => e.config.program === "src/app.sal" && /^(left|right)\.txt$/.test(e.config.scheduleInput)));
  for (const name of fs.readdirSync(store)) assert.doesNotMatch(fs.readFileSync(path.join(store, name), "utf8"), /CANARY|assert/);
  // 저장한 스케줄 재현: 오른쪽 모듈의 패닉에서 멈춘다.
  const resume = fakeVscode({}, [items => items.find(i => /right/.test(i.label))], folder);
  await loadSchedules(schedules, resume.vscode).replaySaved(target, store);
  const [config] = resume.log.started;
  await c.start([], false, true, resolvedLaunch(config, root));
  assert.equal((await c.event("stopped")).body.reason, "exception");
  const [check] = await c.stack();
  assert.deepEqual([check.source.path, check.line], [file("src/lib/right.sal"), 3]);
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.equal(c.history.find(m => m.event === "exited").body.exitCode, 1);
  // 입력 한 바이트(같은 길이)나 가져온 모듈이 바뀌면 첫 정지·출력·감사 전에 거부하고 일반 실행으로 바꾸지 않는다.
  for (const [label, name, edit] of [["input", "right.txt", text => text.replace("CANARY", "CANARX")],
    ["module", "src/lib/race.sal", text => text + "// edited\n"]]) {
    const world = scheduleWorld(t);
    fs.writeFileSync(world.file(name), edit(fs.readFileSync(world.file(name), "utf8")));
    await world.c.request("initialize", { adapterID: "salus", pathFormat: "path" });
    const launch = world.c.raw("launch", resolvedLaunch({ ...config, program: world.c.program }, world.root));
    await world.c.request("configurationDone");
    const refused = await launch;
    assert.equal(refused.success, false, label);
    assert.match(refused.message, /Cannot start schedule replay/);
    await world.c.event("terminated");
    assert.equal(world.c.history.filter(m => m.event === "stopped").length, 0, label);
    assert.equal(world.c.stdout, "", label);
    assert.equal(world.c.stderr, `salus: replay ${label === "input" ? "input" : "source"} has changed\n`, label);
  }
  // 삭제는 고른 항목 하나만 지운다.
  const remove = fakeVscode({}, [items => items.find(i => !i.entry), items => items.find(i => /left/.test(i.label))], folder);
  await loadSchedules(schedules, remove.vscode).replaySaved(target, store);
  assert.deepEqual((await profiles(store, () => true, root)).map(e => e.config.name.replace(/ · [0-9a-f]{12}$/, "")),
    ["Salus Replay - app.sal - panic right.sal line 3"]);
});

test("old CLIs and the parent extension keep the noDebug MIR replay for linked explorations without saving", async t => {
  const schedules = require.resolve("../src/schedules.cjs");
  const { c, target, folder, file } = scheduleWorld(t);
  const store = path.join(c.directory, "store");
  const run = items => items[0];
  // 이 판의 메뉴에서 고르는 지문 고정 MIR 실행은 디버거·저장과 섞이지 않는다.
  const terminal = fakeVscode({ inputFile: "left.txt" }, [items => items.find(i => i.run), run], folder);
  await loadSchedules(schedules, terminal.vscode).exploreSchedules(target, store, false, terminal.replay);
  assert.deepEqual([terminal.log.started, terminal.log.replayed.length, fs.existsSync(store)], [[], 1, false]);
  const pinned = terminal.log.replayed[0];
  assert.match(pinned.scheduleFingerprint, /^v1\./);
  for (const kind of ["parent", "ancient"]) {
    const cli = scheduleCli(c.directory, kind);
    for (const save of [false, true]) {
      cli.reset();
      const ui = fakeVscode({ inputFile: "left.txt" }, [run], folder);
      const outcome = loadSchedules(schedules, ui.vscode).exploreSchedules({ ...target, compiler: cli.file }, store, save, ui.replay);
      if (kind === "ancient" && save) {
        // --fingerprint도 모르는 CLI에는 저장하지 않고 갱신을 안내한다.
        await assert.rejects(outcome, /0\.9\.0 or newer/);
        assert.equal(cli.calls().length, 2);
        continue;
      }
      await outcome;
      const calls = cli.calls().map(args => args.slice(args.indexOf("--schedule-depth") + 2, -1));
      assert.deepEqual(calls.slice(0, 2), [["--input", file("left.txt"), "--debug-sources", "1", "--fingerprint"],
        ["--input", file("left.txt"), "--fingerprint"]]);
      assert.deepEqual([ui.log.started, fs.existsSync(store)], [[], false], kind);
      if (kind === "parent") {
        // 협상하지 않은 연결 보고서는 이전 판과 같은 목록(디버그·저장 항목 없음)과 같은 지문 고정 MIR 실행이다.
        assert.ok(ui.log.picks[0].items.every(i => !i.store && !i.run));
        assert.match(ui.log.picks[0].options.placeHolder, /cannot be debugged directly here/);
        assert.deepEqual(ui.log.replayed, [pinned]);
        assert.equal(ui.log.info.length, save ? 1 : 0);
      }
    }
  }
  // 부모 판의 실제 확장 + 이 판의 CLI: 기본 질의의 debugger:false를 받아 이전처럼 디버거 없이 재현하고 저장하지 않는다.
  const parent = parentExtension(t);
  if (!parent) return t.skip("the parent extension needs the repository history");
  for (const save of [false, true]) {
    const ui = fakeVscode({ inputFile: "left.txt" }, [run], folder);
    await loadSchedules(parent, ui.vscode).exploreSchedules(target, store, save, ui.replay);
    assert.deepEqual([ui.log.started, ui.log.replayed, fs.existsSync(store)], [[], [pinned], false]);
  }
});

// ----- 중단 기록의 끝난 자리까지 재생한다(ready의 replayEnd, ends 1) ------------------------------------------------
// 터미널의 debug --record로 끝나기 전에 멈춘 세션을 기록한 뒤, 같은 바이트의 트리를 어댑터로 재생한다. 어댑터는 처리계와 끝난
// 자리를 협상하고, 끝난 정지에서 중단점·필터와 상관없이 멈춰 정지 사유와 디버그 콘솔로 알리며, 그 자리의 계속·단계 실행은
// 거부 응답으로 답해 세션을 그대로 둔다. 처리계는 그 정지에서 프로그램을 더 실행하지 않는다.
const END_REFUSED = "The recorded session ended at this point. Continuing or stepping would leave the recording; inspect variables/call stack and stop the debug session.";
const END_REFUSED_KO = "기록한 세션이 이 자리에서 끝났습니다. 계속하거나 단계 실행하면 기록에 없는 실행이 되므로 진행하지 " +
  "않습니다. 변수와 호출 스택을 확인한 뒤 디버그 세션을 중지하세요.";
let interruptedSerial = 0;
function recordInterrupted(t, state, files, commands, { entry = "app.sal", input } = {}) {
  const tree = writeTree(t, files);
  const record = path.join(state, `interrupted-${++interruptedSerial}.salrec`);
  const fixture = input === undefined ? [] : ["--input", path.join(tree, "input.txt")];
  if (input !== undefined) fs.writeFileSync(path.join(tree, "input.txt"), input);
  const result = spawnSync(binary, ["debug", "--record", record, ...fixture, path.join(tree, entry)],
    { input: commands, env: { ...process.env, XDG_STATE_HOME: state } });
  assert.equal(result.status, 0, String(result.stderr));
  return { record, stdout: String(result.stdout), fixture: fixture[1] };
}

test("an interrupted recording replays under the adapter up to the stop where it ended and refuses to run past it", async t => {
  const state = freshState(t);
  const { record, stdout, fixture } = recordInterrupted(t, state, recordedTree(), "b 3:4\nc\nq\n", { input: "synthetic-long\n" });
  assert.equal(stdout, "read 14\n20\n");
  const sent = [];
  const c = new Client(t, null, { files: recordedTree(), entry: "app.sal", state,
    observeCommands: text => sent.push(...String(text).split("\n").filter(Boolean)) });
  const file = name => path.join(c.directory, name);
  // 끝난 자리와 다른 줄에 중단점을 두어도 끝난 정지에서 멈춘다. 그 전의 중단점은 그대로 동작한다.
  await startLinked(c, { "ward/left.sal": [{ line: 4 }] },
    { replayFile: record, replayInput: fixture, stopOnEntry: true, stopOnPanic: true });
  assert.equal((await c.event("stopped")).body.reason, "entry");
  assert.deepEqual(sent.slice(0, 2), ["sources 1", "ends 1"]);
  assert.equal((await c.step("continue")).reason, "breakpoint");
  const last = await c.step("continue");
  assert.deepEqual([last.reason, last.description], ["end", "End of recording"]);
  const before = sent.length;
  assert.ok(said(c, /^The recorded session ended at this location \(right\.sal at line 4, column 5 \(task 1\)\)\. Continuing or stepping/));
  const frames = await c.stack();
  assert.deepEqual([frames[0].name, frames[0].source.path, frames[0].line], ["ward.right::dose", file("ward/right.sal"), 4]);
  assert.equal((await c.locals(frames[0])).values.n, "5");
  for (const command of ["continue", "next", "stepIn", "stepOut"]) {
    const refused = await c.raw(command, { threadId: 1 });
    assert.deepEqual([refused.success, refused.message], [false, END_REFUSED], command);
  }
  // 거부한 뒤에도 같은 정지다. go를 보내지 않았으므로 프로그램 출력도 기록 세션의 출력 그대로다.
  assert.deepEqual((await c.stack()).map(f => f.name), frames.map(f => f.name));
  assert.ok(!sent.slice(before).includes("go"), sent.slice(before).join("\n"));
  await new Promise(resolve => setTimeout(resolve, 200));
  assert.equal(c.stdout, stdout);
  await c.request("disconnect", { terminateDebuggee: true });
  await c.event("terminated");
  assert.equal(c.stdout, stdout);
  assert.doesNotMatch(c.stderr, /reached the end/);
});

test("the end of an interrupted recording is a panic stop, the read the program waited on, or the start", async t => {
  const state = freshState(t);
  // 패닉에서 멈춘 세션: 패닉 필터를 켜지 않아도 그 패닉에서 멈추고 예외 정보를 보인다.
  const panic = recordInterrupted(t, state, recordedTree(), "panic on\nc\nq\n", { input: "synthetic\n" });
  const p = new Client(t, null, { files: recordedTree(), entry: "app.sal", state });
  await startLinked(p, {}, { replayFile: panic.record, replayInput: panic.fixture });
  const stop = (await p.event("stopped")).body;
  assert.deepEqual([stop.reason, stop.description, stop.text], ["exception", "End of recording - Runtime panic", "division by zero."]);
  assert.equal((await p.request("exceptionInfo", { threadId: 1 })).exceptionId, "E_RUNTIME");
  assert.deepEqual([(await p.raw("continue", { threadId: 1 })).message], [END_REFUSED]);
  assert.equal(p.stdout, panic.stdout);
  await p.request("disconnect", { terminateDebuggee: true });
  await p.event("terminated");
  // 입력을 기다리던 자리: 기록한 앞부분을 다 읽은 뒤의 읽기에서 멈춘다. 처리계는 그 읽기에 EOF를 주지 않는다.
  const waiting = new Client(t, null, { files: waitingTree(), entry: "app.sal", state, input: null });
  const record = path.join(waiting.directory, "waited.salrec");
  await startLinked(waiting, {}, { recordFile: record });
  waiting.child.stdin.on("error", () => {});
  await eventually("the program prompt", () => waiting.stdout === "waiting\n");
  waiting.child.stdin.write("ha");
  await new Promise(resolve => setTimeout(resolve, 200));
  await waiting.request("disconnect", { terminateDebuggee: true });
  await waiting.event("terminated");
  await closed(waiting.child);
  // 기록은 소비한 두 바이트의 해시만 담는다(--embed-input 없음). 재생에는 같은 바이트의 입력 파일을 준다.
  const consumed = path.join(state, "consumed.txt");
  fs.writeFileSync(consumed, "ha");
  const w = new Client(t, null, { files: waitingTree(), entry: "app.sal", state });
  await startLinked(w, {}, { replayFile: record, replayInput: consumed });
  const read = (await w.event("stopped")).body;
  assert.deepEqual([read.reason, read.description], ["end", "End of recording - Waiting for input"]);
  assert.ok(said(w, /^The recorded session ended at this input wait \(app\.sal at line 5, column 16 \(task 1\)\)\./));
  const [frame] = await w.stack();
  assert.deepEqual([frame.name, frame.line, frame.column], ["main", 5, 16]);
  assert.equal((await w.raw("stepIn", { threadId: 1 })).message, END_REFUSED);
  assert.equal(w.stdout, "waiting\n");
  await w.request("disconnect", { terminateDebuggee: true });
  await w.event("terminated");
  // 첫 go 전에 끝난 세션: 프로그램을 시작하지 않고 알린 뒤 처리계가 0으로 끝난다.
  const early = recordInterrupted(t, state, recordedTree(), "q\n");
  const s = new Client(t, null, { files: recordedTree(), entry: "app.sal", state });
  await startLinked(s, { "app.sal": [{ line: 5 }] }, { replayFile: early.record, stopOnEntry: true });
  await s.event("terminated");
  assert.ok(said(s, /^The recorded session ended before the program started\./));
  assert.equal(s.history.some(m => m.event === "stopped"), false);
  assert.equal(s.history.find(m => m.event === "exited").body.exitCode, 0);
  assert.deepEqual([s.stdout, s.stderr], ["", "salus: reached the end of the interrupted recording: the session ended before the " +
    "program started\n"]);
});

// 여러 판 중단 기록: 판 2를 적용한 뒤 판 2로 시작한 호출(left.sal 5행 두 번째 통과)에서 멈춘 세션이다. 재생은 판을 기록한
// 순번에서 알리고 그 판의 원문으로 끝난 정지를 연다.
test("an interrupted revision recording replays from its source store up to its end in the frame of revision 2", async t => {
  const state = freshState(t);
  const c = new Client(t, null, { files: twinTree(), entry: "app.sal", state });
  const file = name => path.join(c.directory, name);
  const record = path.join(state, "stopped.salrec"), kept = path.join(state, "kept");
  await startLinked(c, { "ward/left.sal": [{ line: 5 }] }, { recordFile: record, keepSources: kept });
  await c.event("stopped");
  fs.writeFileSync(file("ward/left.sal"), twinModule("left").replace("n + n", "n * 10"));
  assert.deepEqual(await c.request("salus/reload"), { status: "applied", revision: 2 });
  await c.step("continue");
  await c.request("disconnect", { terminateDebuggee: true });
  await c.event("terminated");
  await closed(c.child);
  assert.equal(c.stdout, "2\n2\n");
  const info = recordInfo(record, state, ["--debug-sources", "1", "--summary"]);
  assert.deepEqual([info.sourcesFrom, info.end], [true, { kind: "site", task: "1", revision: 2, source: 1, line: 5, column: 5,
    sequence: "9" }]);
  assert.equal(summaryMode(info), "endedSources");
  fs.writeFileSync(file("ward/left.sal"), twinModule("left"));
  const r = new Client(t, null, { files: twinTree(), entry: "app.sal", state });
  await startLinked(r, {}, { replayFile: record, sourcesFrom: kept });
  const stop = (await r.event("stopped")).body;
  assert.deepEqual([stop.reason, stop.description], ["end", "End of recording"]);
  assert.equal(lines(r, "Applied recorded function bodies").length, 1);
  const frames = await r.stack();
  assert.equal(frames[0].source.name, "left.sal (recorded revision 2)");
  assert.equal((await r.locals(frames[0])).values.k, "20");
  assert.equal((await r.raw("next", { threadId: 1 })).message, END_REFUSED);
  assert.equal(r.stdout, "2\n2\n");
  await r.request("disconnect", { terminateDebuggee: true });
  await r.event("terminated");
});

// 조합: 0.34.0 확장(8efb95b)과 이 판의 CLI. 그 확장의 재생 명령은 새 중단 기록의 요약이 한도(177바이트)를 넘어 열지 못하고,
// 상세 판별은 끝난 자리를 모르는 필드로 무시해 이전처럼 "interrupted"로 알린다. 손으로 쓴 시작 구성으로 그 어댑터를 열면
// 끝난 자리를 협상하지 않으므로(ends 1을 보내지 않는다) 처리계는 이전과 같은 이벤트를 보내고, 그 어댑터가 끝난 정지에서
// go를 보내면 끝난 자리의 한 줄과 종료 코드 0으로 끝난다. 끝난 자리 뒤의 출력은 없다.
test("the 0.34.0 extension never runs past the end of an interrupted recording from this CLI", async t => {
  const parent = extensionAt(t, "8efb95b");
  if (!parent) return t.skip("the parent extension needs the repository history");
  const state = freshState(t);
  const { record, stdout, fixture } = recordInterrupted(t, state, recordedTree(), "b 3:4\nc\nq\n", { input: "synthetic-long\n" });
  const options = { env: { ...process.env, XDG_STATE_HOME: state }, timeout: 10000 };
  await assert.rejects(parent["replay-profiles"].readRecordingInfo(spawn, binary, record, options),
    error => error.code === "ERR_CHILD_PROCESS_STDIO_MAXBUFFER");
  assert.equal(parent["replay-profiles"].recordingMode(recordInfo(record, state), false), "interrupted");
  const reached = "salus: reached the end of the interrupted recording: the session stopped at ";
  for (const breakpoints of [[], [{ line: 4 }]]) {
    const sent = [];
    const c = new Client(t, null, { files: recordedTree(), entry: "app.sal", state,
      Session: parent["debug-adapter"].SalusDebugSession,
      observeCommands: text => sent.push(...String(text).split("\n").filter(Boolean)) });
    await startLinked(c, { "ward/right.sal": breakpoints }, { replayFile: record, replayInput: fixture });
    if (breakpoints.length) {
      // 끝난 정지는 그 어댑터에 보통 정지와 같은 바이트다. 계속하면 처리계가 끝낸다.
      assert.equal((await c.event("stopped")).body.reason, "breakpoint");
      await c.request("continue", { threadId: 1 });
    }
    await c.event("terminated");
    await closed(c.child);
    assert.deepEqual([c.child.exitCode, c.stdout], [0, stdout], c.stderr);
    assert.ok(c.stderr.endsWith(reached + path.join(c.directory, "ward/right.sal") + ":4:5 (task 1)\n"), c.stderr);
    assert.ok(!sent.includes("ends 1"));
    assert.equal(c.history.filter(m => m.event === "stopped").length, breakpoints.length);
  }
});

// 조합: 이 판의 확장과 끝난 자리를 모르는 직전 판 CLI(SALUS_BASELINE_INTERRUPTED_REPLAY_COMPILER, 없으면 그 거부를 흉내
// 내는 대역). 새 중단 기록은 그 CLI가 기록을 열기 전에 거부하므로 명령은 열지 않고, 손으로 쓴 구성은 ready 전에 시작이
// 실패한다. 그 CLI가 쓴 중단 기록은 이 판의 확장이 다시 기록하라고 알린다.
test("this extension with a CLI that does not know recorded ends opens neither kind of interrupted recording", async t => {
  const state = freshState(t);
  const { record, fixture } = recordInterrupted(t, state, recordedTree(), "b 3:4\nc\nq\n", { input: "synthetic-long\n" });
  const tools = fs.mkdtempSync(path.join(os.tmpdir(), "salus old cli "));
  t.after(() => fs.rmSync(tools, { recursive: true, force: true }));
  let parentCli = process.env.SALUS_BASELINE_INTERRUPTED_REPLAY_COMPILER;
  if (!parentCli) {
    parentCli = path.join(tools, "salus before interrupted replay");
    fs.writeFileSync(parentCli, "#!/bin/sh\nprintf 'salus: invalid or unsupported recording\\n' >&2\nexit 2\n", { mode: 0o755 });
  }
  const options = { env: { ...process.env, XDG_STATE_HOME: state }, timeout: 10000 };
  await assert.rejects(readRecordingInfo(spawn, parentCli, record, options), error => error.code === 2 &&
    error.stderr === "salus: invalid or unsupported recording\n");
  const c = new Client(t, null, { files: recordedTree(), entry: "app.sal", state, binary: parentCli, input: "" });
  await c.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
  const launch = c.raw("launch", { program: c.program, replayFile: record, replayInput: fixture });
  await c.event("initialized");
  await c.request("configurationDone");
  const answer = await launch;
  assert.deepEqual([answer.success, answer.message],
    [false, "Cannot start recording replay. Check terminal diagnostics for source, input, or encryption key."]);
  await c.event("terminated");
  assert.deepEqual([c.stdout, c.stderr], ["", "salus: invalid or unsupported recording\n"]);
  if (process.env.SALUS_BASELINE_INTERRUPTED_REPLAY_COMPILER) {
    const tree = writeTree(t, recordedTree());
    const old = path.join(state, "old.salrec");
    const made = spawnSync(parentCli, ["debug", "--record", old, path.join(tree, "app.sal")], { input: "q\n", env: options.env });
    assert.equal(made.status, 0, String(made.stderr));
    for (const cli of [parentCli, binary]) {
      const { mode } = await readRecordingInfo(spawn, cli, old, options);
      assert.equal(mode, "interrupted", cli);
    }
  }
});

// 첫 go 전에 끝난 중단 기록의 요약은 소비한 입력이 없어도 저장 방식에 따라 "empty" 또는 "embedded"다. 실제 CLI가 만든 요약을
// 판정기에 넣는다(리로드 없는 기록은 "ended", 첫 go 전에 리로드한 여러 판 기록은 "endedSources"). 외부 입력 파일을 준 세션도
// 소비한 바이트가 없으므로 "empty"다. 어느 경우든 CLI 재생은 프로그램을 시작하지 않고 0으로 끝난다.
async function recordBeforeStart(t, state, args, reload) {
  const tree = writeTree(t, twinTree());
  const record = path.join(state, `start-${++interruptedSerial}.salrec`);
  const kept = path.join(state, `start-kept-${interruptedSerial}`);
  const extra = reload ? ["--keep-sources", kept] : [];
  const child = spawn(binary, ["debug", "--record", record, ...extra, ...args(tree), path.join(tree, "app.sal")],
    { env: { ...process.env, XDG_STATE_HOME: state } });
  let stderr = "";
  child.stderr.on("data", chunk => { stderr += chunk; });
  const prompts = count => eventually(`prompt ${count}`, () => stderr.split("(salus) ").length > count);
  await prompts(1);
  if (reload) {
    fs.writeFileSync(path.join(tree, "ward/left.sal"), twinModule("left").replace("n + n", "n * 10"));
    child.stdin.write("reload\n");
    await prompts(2);
    assert.match(stderr, /\(revision 2\)/);
  }
  child.stdin.end("q\n");
  await closed(child);
  assert.equal(child.exitCode, 0, stderr);
  return { record, kept };
}

test("the real CLI summaries of recordings that ended before the start open for every input mode", async t => {
  const state = freshState(t);
  const options = { env: { ...process.env, XDG_STATE_HOME: state }, timeout: 10000 };
  const inputs = [
    ["no input", () => [], "empty"],
    ["embedded input", () => ["--embed-input"], "embedded"],
    ["an input file", tree => { fs.writeFileSync(path.join(tree, "input.txt"), "unused\n");
      return ["--input", path.join(tree, "input.txt")]; }, "empty"]];
  for (const [label, args, input] of inputs) {
    for (const reload of [false, true]) {
      const { record, kept } = await recordBeforeStart(t, state, args, reload);
      const mode = reload ? "endedSources" : "ended";
      const summary = recordInfo(record, state, ["--debug-sources", "1", "--summary"]);
      assert.deepEqual([summary.input, summary.end.kind, summary.reloadCount], [input, "start", reload ? 1 : 0], label);
      assert.equal(summaryMode(summary), mode, `${label}, reload ${reload}`);
      assert.equal(recordingMode(recordInfo(record, state, ["--debug-sources", "1"]), true), mode, label);
      assert.equal((await readRecordingInfo(spawn, binary, record, options)).mode, mode, label);
      const replayed = spawnSync(binary, ["replay", record, ...(reload ? ["--sources-from", kept] : [])],
        { encoding: "utf8", env: options.env });
      assert.deepEqual([replayed.status, replayed.stdout, replayed.stderr], [0, "", "salus: reached the end of the " +
        "interrupted recording: the session ended before the program started\n"], label);
    }
  }
  // 소비한 바이트가 있다는 "external"은 첫 go 전의 끝과 함께 올 수 없다(CLI 판독기도 거부한다).
  const forged = { ...recordInfo((await recordBeforeStart(t, state, () => [], false)).record, state,
    ["--debug-sources", "1", "--summary"]), input: "external" };
  assert.equal(summaryMode(forged), undefined);
});

// ----- 단일 소스 프로그램의 여러 판·중단 기록 재생(0.36.0) ------------------------------------------------------------------
// 단일 소스 프로그램(v1)의 기록하는 세션도 keepSources로 판별 원문을 저장하고, 실행 기록 재생은 그 여러 판 기록과 끝난 자리를
// 담은 중단 기록을 연결한 프로그램과 같은 방식으로 연다. 처리계는 소스 목록 없이 revisions 1·ends 1로 협상한다.
const SOLO = ["module solo;", "fn step(n: i32) -> i32 {", "    let k: i32 = n + 1;", "    k", "}", "fn main() {",
  "    var i: i32 = 0;", "    var total: i32 = 0;", "    while i < 3 {", "        total = total + step(i);", "        i = i + 1;",
  "    }", "    io::println(total);", "}"];
const ASK = ["module ask;", "fn step(n: i32) -> i32 {", "    let k: i32 = n + 1;", "    k", "}", "fn main() {",
  "    let line = io::read_line();", "    var i: i32 = 0;", "    var total: i32 = text::byte_len(line);", "    while i < 3 {",
  "        total = total + step(i);", "        i = i + 1;", "    }", "    io::println(total);", "}"];
const SINGLE_BASELINE = process.env.SALUS_BASELINE_SINGLE_SOURCE_REPLAY_COMPILER;
const SINGLE_PARENT_EXTENSION = "b699fef";
const RECORDED_BREAKPOINT_TEXT = "Recorded revision source. Set breakpoints on the saved original file.";

// SOLO를 어댑터의 기록하는 세션(recordFile·keepSources)으로 기록한다. 두 번째 반복의 10행 정지에서 step 본문을 바꾼다.
async function recordSoloRevision(t, state) {
  const c = new Client(t, SOLO, { state, input: "" });
  const record = path.join(state, "solo.salrec"), kept = path.join(state, "solo kept");
  const first = fs.readFileSync(c.program);
  const edited = Buffer.from(first.toString("utf8").replace("n + 1", "n * 10"));
  await c.start([10], false, true, { recordFile: record, keepSources: kept });
  await c.event("stopped");
  await c.request("continue", { threadId: 1 });
  await c.event("stopped");
  fs.writeFileSync(c.program, edited);
  assert.deepEqual(await c.request("salus/reload"), { status: "applied", revision: 2 });
  await c.request("setBreakpoints", { source: { path: c.program }, breakpoints: [] });
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  await closed(c.child);
  assert.equal(c.stdout, "31\n");
  return { record, kept, first, edited };
}

test("keepSources records a single-file session whose replay from the store shows each recorded revision read-only", async t => {
  const state = freshState(t);
  const { record, kept, first, edited } = await recordSoloRevision(t, state);
  assert.deepEqual(fs.readdirSync(kept).sort(), [sha256(first), sha256(edited)].sort());
  // 실제 CLI의 요약·상세 응답이 모두 "sources"다.
  const summary = recordInfo(record, state, ["--debug-sources", "1", "--summary"]);
  assert.deepEqual(summary, { version: 1, engine: "mir", input: "empty", events: 0, replayable: false, interrupted: false,
    reloadCount: 1, sourcesFrom: true });
  assert.equal(summaryMode(summary), "sources");
  for (const extra of [[], ["--debug-sources", "1"]])
    assert.equal(recordingMode(recordInfo(record, state, extra), extra.length > 0), "sources");
  assert.equal((await readRecordingInfo(spawn, binary, record, { env: { ...process.env, XDG_STATE_HOME: state },
    timeout: 10000 })).mode, "sources");
  // 다른 위치의 같은 판 1 원문으로 재생한다. 판 1은 그 디스크 바이트, 판 2는 저장소의 원문이다.
  const replay = new Client(t, SOLO, { state, input: "" });
  const name = path.basename(replay.program);
  await replay.start([3], false, true, { replayFile: record, sourcesFrom: kept });
  assert.equal((await replay.event("stopped")).body.reason, "breakpoint");
  const [entry] = await replay.stack();
  assert.deepEqual([entry.source, entry.line], [{ name, path: replay.program }, 3]);
  await replay.request("continue", { threadId: 1 });
  assert.equal((await replay.event("stopped")).body.reason, "breakpoint");
  assert.deepEqual(lines(replay, "Applied recorded function bodies").map(body => [body.output, body.category]),
    [[`Applied recorded function bodies ${name} line 10 column 9 (task 1). Revision 2\n`, "console"]]);
  const stack = await replay.stack();
  assert.deepEqual(stack.map(frame => [frame.name, frame.source.name, frame.source.sourceReference, frame.line]),
    [["step", `${name} (recorded revision 2)`, 2, 3], ["main", name, undefined, 10]]);
  assert.equal((await replay.request("source", { source: stack[0].source, sourceReference: 2 })).content,
    edited.toString("utf8"));
  const refused = await replay.request("setBreakpoints", { source: stack[0].source, breakpoints: [{ line: 3 }] });
  assert.deepEqual(refused.breakpoints.map(b => [b.verified, b.message]), [[false, RECORDED_BREAKPOINT_TEXT]]);
  assert.equal((await replay.raw("salus/reload")).success, false);
  // 디스크가 판 2의 바이트가 되면 판 2의 프레임은 원래 경로로, 판 1의 프레임은 그 판의 원문 참조로 연다.
  fs.writeFileSync(replay.program, edited);
  const swapped = await replay.stack();
  assert.deepEqual(swapped.map(frame => [frame.source.name, frame.source.sourceReference]),
    [[name, undefined], [`${name} (recorded revision 1)`, 1]]);
  assert.equal((await replay.request("source", { source: swapped[1].source, sourceReference: 1 })).content,
    first.toString("utf8"));
  await replay.request("setBreakpoints", { source: { path: replay.program }, breakpoints: [] });
  await replay.request("continue", { threadId: 1 });
  await replay.event("terminated");
  await closed(replay.child);
  assert.deepEqual([replay.stdout, replay.child.exitCode], ["31\n", 0]);
  // 판 1의 원문이 디스크에도 저장소에도 없으면 처리계가 ready 전에 거부해 시작하지 못한다.
  const moved = new Client(t, [...SOLO, "// moved"], { state, input: "" });
  const empty = fs.mkdtempSync(path.join(state, "empty "));
  await moved.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
  const launch = moved.raw("launch", { program: moved.program, replayFile: record, sourcesFrom: empty });
  await moved.event("initialized");
  await moved.request("configurationDone");
  assert.equal((await launch).success, false);
  assert.match(moved.stderr, /replay source for revision 1, file 0 is neither at its path nor in the --sources-from directory/);
  assert.equal(moved.stdout, "");
});

// 실제 CLI가 쓴 단일 소스 중단 기록의 요약을 입력 방식(empty·embedded·external)과 끝난 자리 종류(start·site·panic·data·input)
// 마다 판정기에 넣는다. 모두 "ended"(여러 판이면 "endedSources")이고, 0.35.0 확장은 같은 요약을 "stopped"·"reloaded"로 보고
// 열지 않는다.
test("the real CLI summaries of single-file interrupted recordings open for every input mode and kind of end", async t => {
  const state = freshState(t);
  const env = { ...process.env, XDG_STATE_HOME: state };
  const directory = fs.mkdtempSync(path.join(os.tmpdir(), "salus single ends "));
  t.after(() => fs.rmSync(directory, { recursive: true, force: true }));
  const write = (name, text) => { const file = path.join(directory, name); fs.writeFileSync(file, text); return file; };
  const solo = write("solo.sal", SOLO.join("\n") + "\n"), ask = write("ask.sal", ASK.join("\n") + "\n");
  const boom = write("boom.sal", "module boom;\nfn ratio(n: i32) -> i32 {\n    100 / n\n}\nfn main() {\n" +
    "    io::println(ratio(4));\n    io::println(ratio(0));\n}\n");
  const race = write("race.sal", "module race;\nfn increment(cell: AtomicI32) {\n    let previous = cell.load();\n" +
    "    cell.store(previous + 1);\n}\nasync fn update(cell: AtomicI32) {\n    increment(cell);\n}\n" +
    "export async fn main() -> i32 {\n    let cell = AtomicI32::new(0);\n    task::scope(async |s| {\n" +
    "        s.spawn(update(cell));\n        s.spawn(update(cell));\n    }).await;\n    io::println(cell.load());\n    cell.load()\n}\n");
  const input = write("input.txt", "synthetic-long\nunused tail");
  const cases = [
    ["start", "empty", solo, [], "q\n"], ["start", "embedded", ask, ["--embed-input", "--input", input], "q\n"],
    ["site", "empty", solo, [], "b 10\nc\nq\n"], ["site", "external", ask, ["--input", input], "b 11\nc\nq\n"],
    ["site", "embedded", ask, ["--embed-input", "--input", input], "b 11\nc\nq\n"],
    ["panic", "empty", boom, [], "panic on\nc\nq\n"], ["data", "empty", race, ["--schedule", "sender-first"], "b 3\nc\nwatch cell\nc\nq\n"]];
  const parent = extensionAt(t, SINGLE_PARENT_EXTENSION);
  let serial = 0;
  const check = async (record, kind, mode, label) => {
    const summary = recordInfo(record, state, ["--debug-sources", "1", "--summary"]);
    assert.equal(summary.end.kind, kind, label);
    assert.equal(summaryMode(summary), mode, label);
    for (const extra of [[], ["--debug-sources", "1"]])
      assert.equal(recordingMode(recordInfo(record, state, extra), extra.length > 0), mode, label);
    assert.equal((await readRecordingInfo(spawn, binary, record, { env, timeout: 10000 })).mode, mode, label);
    if (parent) assert.ok(["stopped", "reloaded"].includes(parent["replay-profiles"].summaryMode(summary)), label);
    return summary;
  };
  for (const [kind, mode, program, args, commands] of cases) {
    const label = `${kind} ${mode}`;
    const record = path.join(directory, `${++serial}.salrec`);
    const session = spawnSync(binary, ["debug", "--record", record, ...args, program], { input: commands, env, encoding: "utf8" });
    assert.equal(session.status, 0, label + ": " + session.stderr);
    assert.equal((await check(record, kind, "ended", label)).input, mode, label);
  }
  // 입력을 기다리던 자리의 끝은 기록하는 편집기 세션의 중지(FD 3 EOF)로 만든다.
  const waiting = new Client(t, ASK, { state, input: null });
  const record = path.join(state, "waiting.salrec");
  await waiting.start([], false, true, { recordFile: record });
  await new Promise(resolve => setTimeout(resolve, 200));
  await waiting.request("disconnect", { terminateDebuggee: true });
  await waiting.event("terminated");
  await closed(waiting.child);
  assert.equal(waiting.child.exitCode, 0, waiting.stderr);
  await check(record, "input", "ended", "input");
  // 여러 판 중단 기록(리로드 뒤 q)은 "endedSources"다.
  const revised = path.join(directory, "revised.salrec");
  const original = fs.readFileSync(solo, "utf8");
  const live = spawn(binary, ["debug", "--record", revised, "--keep-sources", path.join(directory, "kept"), solo],
    { env, stdio: ["pipe", "pipe", "pipe"] });
  let transcript = "";
  live.stderr.setEncoding("utf8").on("data", text => { transcript += text; });
  const prompts = async count => { while ((transcript.match(/\(salus\) /g) || []).length < count) await new Promise(r => setTimeout(r, 10)); };
  await prompts(1);
  live.stdin.write("b 10\nc\nc\n");
  await prompts(4);
  fs.writeFileSync(solo, original.replace("n + 1", "n * 10"));
  live.stdin.end("reload\nq\n");
  await closed(live);
  assert.match(transcript, /\(revision 2\)/);
  await check(revised, "site", "endedSources", "revised");
});

// 기록의 끝난 자리에서 어댑터는 중단점과 상관없이 멈추고(정지 사유 "기록의 끝"), 계속·단계 실행을 거부한다. 협상하지 않은
// 0.35.0 어댑터도 처리계가 그 정지의 go에서 끝내므로 기록에 없는 실행을 보이지 않는다.
test("a single-file interrupted recording replays up to its end in this adapter and stops there in the 0.35.0 adapter", async t => {
  const state = freshState(t);
  const c = new Client(t, SOLO, { state, input: "" });
  const record = path.join(state, "stopped.salrec");
  await c.start([10], false, true, { recordFile: record });
  await c.event("stopped");
  await c.request("continue", { threadId: 1 });
  await c.event("stopped");
  await c.request("disconnect", { terminateDebuggee: true });
  await c.event("terminated");
  await closed(c.child);
  assert.equal(c.child.exitCode, 0, c.stderr);
  const end = recordInfo(record, state).end;
  assert.deepEqual([end.kind, end.source, end.line, end.column], ["site", 0, 10, 9]);
  const replay = new Client(t, SOLO, { state, input: "" });
  const name = path.basename(replay.program);
  await replay.start([], false, true, { replayFile: record });
  const stopped = (await replay.event("stopped")).body;
  assert.deepEqual([stopped.reason, stopped.description], ["end", "End of recording"]);
  assert.ok(said(replay, new RegExp(`The recorded session ended at this location \\(${name.replace(/[.*+?^${}()|[\]\\]/g, "\\$&")} at line 10, column 9 \\(task 1\\)\\)`)));
  const [frame] = await replay.stack();
  assert.deepEqual([frame.name, frame.source.path, frame.line], ["main", replay.program, 10]);
  const step = await replay.raw("next", { threadId: 1 });
  assert.equal(step.success, false);
  assert.match(step.message, /The recorded session ended at this point/);
  await replay.request("disconnect", { terminateDebuggee: true });
  await replay.event("terminated");
  await closed(replay.child);
  assert.equal(replay.stdout, "");
  const parent = extensionAt(t, SINGLE_PARENT_EXTENSION);
  if (!parent) return t.skip("the parent extension needs the repository history");
  // 0.35.0 어댑터는 ends 1을 보내지 않는다. 처음 정지(stopOnEntry)에서 계속하면 처리계가 끝난 정지의 go에서 한 줄과 0으로 끝낸다.
  const old = new Client(t, SOLO, { state, input: "", Session: parent["debug-adapter"].SalusDebugSession });
  await old.start([], true, true, { replayFile: record });
  await old.event("stopped");
  await old.request("continue", { threadId: 1 });
  await old.event("terminated");
  await closed(old.child);
  assert.deepEqual([old.stdout, old.child.exitCode], ["", 0]);
  assert.match(old.stderr, /salus: reached the end of the interrupted recording: the session stopped at .*:10:9 \(task 1\)\n$/);
});

// 조합: 이 판의 확장과 직전 판 CLI(SALUS_BASELINE_SINGLE_SOURCE_REPLAY_COMPILER), 0.35.0 확장과 이 판의 CLI. 어느 조합도
// 기록에 없는 실행이나 다른 판의 원문을 보이지 않는다.
test("single-file revision replays end safely in both combinations with the previous extension and CLI", async t => {
  const state = freshState(t);
  const { record, kept } = await recordSoloRevision(t, state);
  const summary = recordInfo(record, state, ["--debug-sources", "1", "--summary"]);
  const parent = extensionAt(t, SINGLE_PARENT_EXTENSION);
  if (parent) {
    // 0.35.0 확장: 실행 기록 재생 명령은 "reloaded"로 알리고 열지 않는다. 손으로 쓴 sourcesFrom 구성은 그 어댑터가 판을
    // 알리는 연결 ready만 받으므로 시작하지 않는다(go를 보내지 않는다).
    assert.equal(parent["replay-profiles"].summaryMode(summary), "reloaded");
    const old = new Client(t, SOLO, { state, input: "", Session: parent["debug-adapter"].SalusDebugSession,
      argv: config => parent.recordings.replayArgs(config, true) });
    await old.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
    const launch = old.raw("launch", { program: old.program, replayFile: record, sourcesFrom: kept });
    await old.event("initialized");
    await old.request("configurationDone");
    const answer = await launch;
    assert.equal(answer.success, false);
    assert.match(answer.message, /여러 판 실행 기록의 편집기 재생을 지원하지 않습니다/);
    await old.event("terminated");
    await closed(old.child);
    assert.equal(old.stdout, "");
  }
  if (!SINGLE_BASELINE) return t.skip("SALUS_BASELINE_SINGLE_SOURCE_REPLAY_COMPILER is not set");
  // 이 판의 확장 + 직전 판 CLI: 새 단일 소스 기록은 그 CLI가 메타데이터부터 거부해 열지 않는다. 손으로 쓴 구성도 ready 전에
  // 끝나 시작하지 못한다. keepSources는 그 CLI의 사용법 오류로 시작하지 못하고 아무것도 만들지 않는다.
  await assert.rejects(readRecordingInfo(spawn, SINGLE_BASELINE, record, { env: { ...process.env, XDG_STATE_HOME: state },
    timeout: 10000 }), error => error.code === 2 && error.stderr === "salus: invalid or unsupported recording\n");
  const replay = new Client(t, SOLO, { state, input: "", binary: SINGLE_BASELINE });
  await replay.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
  const launch = replay.raw("launch", { program: replay.program, replayFile: record, sourcesFrom: kept });
  await replay.event("initialized");
  await replay.request("configurationDone");
  assert.equal((await launch).success, false);
  assert.equal(replay.stdout, "");
  const fresh = new Client(t, SOLO, { state, input: "", binary: SINGLE_BASELINE });
  const target = path.join(state, "never.salrec"), store = path.join(state, "never kept");
  await fresh.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
  const started = fresh.raw("launch", { program: fresh.program, recordFile: target, keepSources: store });
  await fresh.event("initialized");
  await fresh.request("configurationDone");
  const answer = await started;
  assert.equal(answer.success, false);
  assert.match(answer.message, /source store support/);
  await fresh.event("terminated");
  assert.ok(fresh.stderr.startsWith("salus: --keep-sources requires a program that imports local modules\n"), fresh.stderr);
  assert.deepEqual([fs.existsSync(target), fs.existsSync(store)], [false, false]);
});

// 판별 원문 저장소로 재생하는 구성은 시작 파일의 종류를 어댑터가 거르지 않고 처리계에 맡긴다(처리계는 그 경로를 기다리지
// 않고 읽고 저장소의 원문을 쓴다). 원래 경로가 FIFO·권한 없는 FIFO·디렉터리·없는 경로·읽기 권한 없는 파일·링크 고리여도
// 단일 소스와 연결한 프로그램 모두 재생하며, 그 경로의 프레임은 기록한 판의 읽기 전용 원문으로 연다. 저장소 없는 단일 소스
// 재생은 이전 검사 그대로다(FIFO는 시작하지 않고, 그 밖의 경로는 처리계의 진단으로 시작 실패).
const SPECIAL_PATHS = {
  fifo: file => execFileSync("mkfifo", [file]),
  "locked fifo": file => { execFileSync("mkfifo", [file]); fs.chmodSync(file, 0); },
  directory: file => fs.mkdirSync(file),
  missing: () => {},
  unreadable: file => { fs.writeFileSync(file, "module locked;\n"); fs.chmodSync(file, 0); },
  loop: file => fs.symlinkSync(path.basename(file), file)
};
const readsAnyway = () => { // 권한 비트를 우회하는 계정이면 권한 없는 경로의 전제가 성립하지 않는다.
  const probe = path.join(os.tmpdir(), "salus probe " + process.pid);
  fs.writeFileSync(probe, "x"); fs.chmodSync(probe, 0);
  try { fs.closeSync(fs.openSync(probe, "r")); return true; } catch { return false; } finally { fs.rmSync(probe, { force: true }); }
};

test("a replay from a source store leaves a special or missing start file to the CLI and shows the recorded text", async t => {
  const state = freshState(t);
  const privileged = readsAnyway();
  const solo = await recordSoloRevision(t, state);
  const linked = await recordUsageRevisions(t, state);
  for (const [kind, make] of Object.entries(SPECIAL_PATHS)) {
    if (privileged && (kind === "unreadable" || kind === "locked fifo")) continue;
    // 단일 소스: 두 판 모두 저장소에서 온다. 끝까지 재생하고 두 판의 프레임이 원문 참조다.
    const single = new Client(t, SOLO, { state, input: "" });
    fs.rmSync(single.program);
    make(single.program);
    const asked = Date.now();
    await single.start([3], false, true, { replayFile: solo.record, sourcesFrom: solo.kept });
    assert.ok(Date.now() - asked < 3000, kind);
    await single.event("stopped");
    const [first] = await single.stack();
    assert.deepEqual([first.source.sourceReference, first.source.name], [1, `${path.basename(single.program)} (recorded revision 1)`],
      kind);
    assert.equal((await single.request("source", { source: first.source, sourceReference: 1 })).content,
      solo.first.toString("utf8"), kind);
    await single.request("setBreakpoints", { source: { path: single.program }, breakpoints: [] });
    await single.request("continue", { threadId: 1 });
    await single.event("terminated");
    await closed(single.child);
    assert.deepEqual([single.stdout, single.child.exitCode], ["31\n", 0], kind + ": " + single.stderr);
    // 연결한 프로그램: 시작 소스(app.sal)만 바꾼다. 처리계가 판 1의 app.sal을 저장소에서 읽고 어댑터는 text로 받는다.
    const c = new Client(t, null, { files: twinTree(), entry: "app.sal", state, input: "" });
    fs.rmSync(c.program);
    make(c.program);
    await startLinked(c, {}, { replayFile: linked.record, sourcesFrom: linked.kept });
    await c.event("terminated");
    await closed(c.child);
    assert.deepEqual([c.stdout, c.child.exitCode], ["2\n2\n20\n200\n", 0], kind + ": " + c.stderr);
  }
});

test("a single-file replay without a source store keeps the start file checks and reports each open failure", async t => {
  const state = freshState(t);
  const recorder = new Client(t, SOLO, { state, input: "" });
  const record = path.join(state, "stopped.salrec");
  await recorder.start([10], false, true, { recordFile: record });
  await recorder.event("stopped");
  await recorder.request("disconnect", { terminateDebuggee: true });
  await recorder.event("terminated");
  await closed(recorder.child);
  const privileged = readsAnyway();
  for (const [kind, make] of Object.entries(SPECIAL_PATHS)) {
    if (privileged && (kind === "unreadable" || kind === "locked fifo")) continue;
    const c = new Client(t, SOLO, { state, input: "" });
    fs.rmSync(c.program);
    make(c.program);
    const asked = Date.now();
    const { answer } = await refusedLaunch(c, { program: c.program, replayFile: record });
    assert.ok(Date.now() - asked < 3000, kind);
    assert.equal(answer.success, false, kind);
    if (kind === "fifo" || kind === "locked fifo") {
      assert.deepEqual([answer.message, c.child], [NOT_REGULAR, undefined], kind);
    } else {
      assert.ok(c.child, kind);
      await closed(c.child);
      assert.equal(c.child.exitCode, 2, kind);
      assert.equal(c.stderr, "salus: cannot read recorded source; use --source FILE\n", kind);
    }
  }
});

// 저장소 없는 재생도 ready의 hash와 같은 판 1의 원문을 보관한다. 끝난 자리에서 디스크 파일을 덮어쓰면 그 프레임은 바뀐
// 파일이 아니라 보관한 원문의 읽기 전용 참조(디버그 시작 시점)로 열린다. 연결한 프로그램도 같다.
test("after the disk changes at the end of an interrupted recording the stack opens the replayed text, not the new file", async t => {
  const state = freshState(t);
  const recorder = new Client(t, SOLO, { state, input: "" });
  const record = path.join(state, "stopped.salrec");
  await recorder.start([10], false, true, { recordFile: record });
  await recorder.event("stopped");
  await recorder.request("disconnect", { terminateDebuggee: true });
  await recorder.event("terminated");
  await closed(recorder.child);
  const replay = new Client(t, SOLO, { state, input: "" });
  const name = path.basename(replay.program);
  const original = fs.readFileSync(replay.program, "utf8");
  await replay.start([], false, true, { replayFile: record });
  assert.equal((await replay.event("stopped")).body.reason, "end");
  const [before] = await replay.stack();
  assert.deepEqual([before.source.path, before.source.sourceReference], [replay.program, undefined]);
  fs.writeFileSync(replay.program, "// 다른 파일\n");
  const [after] = await replay.stack();
  assert.deepEqual([after.source.name, after.source.sourceReference, after.line], [`${name} (at debug start)`, 1, 10]);
  assert.equal((await replay.request("source", { source: after.source, sourceReference: 1 })).content, original);
  const refused = await replay.request("setBreakpoints", { source: after.source, breakpoints: [{ line: 3 }] });
  assert.equal(refused.breakpoints[0].verified, false);
  // 같은 크기의 같은 바이트로 되돌리면 다시 원래 경로다.
  fs.writeFileSync(replay.program, original);
  assert.equal((await replay.stack())[0].source.sourceReference, undefined);
  await replay.request("disconnect", { terminateDebuggee: true });
  await replay.event("terminated");
  // 연결한 프로그램의 리로드 없는 중단 기록도 같다.
  const linkedRecorder = new Client(t, null, { files: twinTree(), entry: "app.sal", state, input: "" });
  const linkedRecord = path.join(state, "linked stopped.salrec");
  await startLinked(linkedRecorder, { "ward/left.sal": [{ line: 5 }] }, { recordFile: linkedRecord });
  await linkedRecorder.event("stopped");
  await linkedRecorder.request("disconnect", { terminateDebuggee: true });
  await linkedRecorder.event("terminated");
  await closed(linkedRecorder.child);
  const c = new Client(t, null, { files: twinTree(), entry: "app.sal", state, input: "" });
  const left = path.join(c.directory, "ward/left.sal");
  await startLinked(c, {}, { replayFile: linkedRecord });
  assert.equal((await c.event("stopped")).body.reason, "end");
  assert.deepEqual((await c.stack()).map(f => [f.source.path, f.source.sourceReference]),
    [[left, undefined], [c.program, undefined]]);
  fs.writeFileSync(left, "// 다른 파일\n");
  const [moved] = await c.stack();
  assert.deepEqual([moved.source.name, typeof moved.source.sourceReference], ["left.sal (at debug start)", "number"]);
  assert.equal((await c.request("source", { source: moved.source, sourceReference: moved.source.sourceReference })).content,
    twinModule("left"));
  await c.request("disconnect", { terminateDebuggee: true });
  await c.event("terminated");
});

// 디버그 콘솔의 판 적용·끝난 자리 알림은 파일 이름에 LF가 있어도 한 줄이다.
test("console notices of a recorded revision and of the end stay on one line for a file name with a line break", async t => {
  const state = freshState(t);
  const { record, kept } = await recordSoloRevision(t, state);
  const replay = new Client(t, SOLO, { state, input: "" });
  const broken = path.join(replay.directory, "two\nlines.sal");
  fs.renameSync(replay.program, broken);
  replay.program = broken;
  await replay.start([3], false, true, { replayFile: record, sourcesFrom: kept });
  await replay.event("stopped");
  await replay.request("continue", { threadId: 1 });
  await replay.event("stopped");
  const [notice] = lines(replay, "Applied recorded function bodies");
  assert.equal(notice.output, "Applied recorded function bodies two lines.sal line 10 column 9 (task 1). Revision 2\n");
  await replay.request("setBreakpoints", { source: { path: replay.program }, breakpoints: [] });
  await replay.request("continue", { threadId: 1 });
  await replay.event("terminated");
});

// 출시한 처리계가 보낸 ready 형식마다(139923a: lines, 03ef4fa: +breakpointRules, a6d8cea·f3c0e3f(0.13, 실행 기록 도입):
// +panicBreakpoints, 1b8ce43: +hotReload·revision·hash, 75c7080 이후: +dataBreakpoints) 일반 디버깅과 완주 기록 재생을 대역
// 처리계로 열어 b699fef 어댑터와 결과(시작 성공, 정지, 프레임의 경로·줄, 종료)가 같은지 본다. hash를 알리는 형식은 실제
// 처리계와 같이 그 파일의 해시를 보낸다. 이 판이 더한 조건(재생의 판 1 보관)은 hash를 알린 처리계에만 적용한다. 출시한 적이
// 없는 필드 조합(잘못된 해시, hotReload 없이 hash만, hotReload:true인 재생 등)과의 호환은 주장하지 않는다(그런 ready는 이
// 어댑터가 형식 밖으로 거부할 수 있다).
test("ready events of the released CLI formats open general and finished replay sessions like the b699fef adapter", async t => {
  const parent = extensionAt(t, SINGLE_PARENT_EXTENSION);
  const directory = fs.mkdtempSync(path.join(os.tmpdir(), "salus ready formats "));
  t.after(() => fs.rmSync(directory, { recursive: true, force: true }));
  const script = path.join(directory, "bridge.cjs");
  fs.writeFileSync(script, `
const fs = require("node:fs");
const send = event => fs.writeSync(4, JSON.stringify(event) + "\\n");
send(JSON.parse(fs.readFileSync(process.argv[2], "utf8")));
const sites = [{event: "site", task: 1, frame: 1, depth: 1, line: 2, column: 5, lineEntry: true}];
let buffer = "";
fs.createReadStream(null, {fd: 3, encoding: "utf8"}).on("data", text => {
  buffer += text;
  for (let end; (end = buffer.indexOf("\\n")) >= 0; buffer = buffer.slice(end + 1)) {
    const line = buffer.slice(0, end);
    if (line.startsWith("bp ")) send({event: "bound", id: Number(line.split(" ")[1]), problem: ""});
    if (line === "match") send({event: "matches", ids: [], errors: []});
    if (line === "stack") send({event: "stack", frames: [{id: 1, name: "main", line: 2, column: 5, locals: []}]});
    if (line === "go") { if (sites.length) send(sites.shift()); else process.exit(0); }
  }
});`);
  const lines = ["module solo;", "fn main() {", "    io::println(1);", "}"];
  const formats = (hash) => ({
    "139923a": { event: "ready", lines: [3] },
    "03ef4fa": { event: "ready", breakpointRules: true, lines: [3] },
    "f3c0e3f": { event: "ready", breakpointRules: true, panicBreakpoints: true, lines: [3] },
    "1b8ce43": { event: "ready", breakpointRules: true, panicBreakpoints: true, hotReload: false, revision: 1, hash, lines: [3] },
    "75c7080": { event: "ready", breakpointRules: true, panicBreakpoints: true, dataBreakpoints: true, hotReload: false,
      revision: 1, hash, lines: [3] }
  });
  const run = async (Session, ready, launch) => {
    const c = new Client(t, lines, { binary: process.execPath, prefix: [script, ready], input: "",
      ...(Session ? { Session } : {}) });
    const readyFile = ready;
    const event = JSON.parse(fs.readFileSync(readyFile, "utf8"));
    if (event.hash === "HASH") fs.writeFileSync(readyFile, JSON.stringify({ ...event, hash: sha256(fs.readFileSync(c.program)) }));
    await c.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
    const answer = c.raw("launch", { program: c.program, stopOnEntry: true, ...launch });
    await c.event("initialized");
    await c.request("configurationDone");
    const response = await answer;
    if (!response.success) { await c.event("terminated"); return { success: false, message: response.message }; }
    const reason = (await c.event("stopped")).body.reason;
    const [frame] = await c.stack();
    await c.request("continue", { threadId: 1 });
    await c.event("terminated");
    return { success: true, reason, frame: [frame.name, frame.source.path === c.program, frame.source.sourceReference, frame.line] };
  };
  let serial = 0;
  for (const [commit, ready] of Object.entries(formats("HASH"))) {
    for (const launch of [{}, { replayFile: path.join(directory, "finished.salrec") }]) {
      const file = path.join(directory, `ready-${++serial}.json`);
      fs.writeFileSync(file, JSON.stringify(ready));
      const now = await run(undefined, file, launch);
      assert.deepEqual(now, { success: true, reason: "entry", frame: ["main", true, undefined, 2] }, `${commit} ${launch.replayFile}`);
      if (!parent) continue;
      const before = path.join(directory, `ready-${++serial}.json`);
      fs.writeFileSync(before, JSON.stringify(ready));
      assert.deepEqual(await run(parent["debug-adapter"].SalusDebugSession, before, launch), now, `${commit} parent`);
    }
  }
});

// 프레임의 원문은 디스크 바이트 기준이다(일반 디버깅·연결 재생·b699fef의 단일 소스 완주 재생 모두). 어댑터는 편집기의 저장하지
// 않은 버퍼를 보지 않으므로, 디스크가 기록한 판과 같으면 버퍼와 상관없이 원래 경로를 돌려준다. 이 판과 b699fef 어댑터의 응답이
// 같은지 단일 소스 완주 재생과 일반 디버깅에서 대조한다(남긴 경계: 확장 README).
test("the frame source follows the disk bytes like the b699fef adapter, whatever an unsaved editor buffer holds", async t => {
  const parent = extensionAt(t, SINGLE_PARENT_EXTENSION);
  if (!parent) return t.skip("the parent extension needs the repository history");
  const state = freshState(t);
  const program = ["module solo;", "fn main() {", "    io::println(1);", "}"];
  const recorder = new Client(t, program, { state, input: "" });
  const record = path.join(state, "done.salrec");
  await recorder.start([], false, true, { recordFile: record });
  await recorder.event("terminated");
  await closed(recorder.child);
  const answers = [];
  for (const Session of [SalusDebugSession, parent["debug-adapter"].SalusDebugSession]) {
    for (const launch of [{ replayFile: record }, {}]) {
      const c = new Client(t, program, { state, input: "", Session });
      await c.start([3], false, true, launch);
      await c.event("stopped");
      const [frame] = await c.stack();
      answers.push([JSON.stringify(launch), frame.source.path === c.program, frame.source.sourceReference]);
      await c.request("continue", { threadId: 1 });
      await c.event("terminated");
    }
  }
  assert.deepEqual(answers.slice(0, 2), answers.slice(2));
  assert.deepEqual(answers.slice(0, 2).map(a => a.slice(1)), [[true, undefined], [true, undefined]]);
});

// ----- 끝난 자리에서 실제 실행으로 이어 가기(재생 구성의 resumeAfterEnd, resumes 1·resume) ------------------------------------
// 재생 구성의 resumeAfterEnd를 켜면 어댑터는 ends 1 뒤에 resumes 1로 협상하고, 끝난 자리에서 계속·단계 실행을 실제 실행으로
// 이어 간다. 넘어가는 순간 디버그 콘솔에 알린다. 끄면(기본값) 이전과 같이 거부하고 resumes 1을 보내지 않는다. 기준은 같은
// 프로그램을 중단 없이 디버그한 출력이다.
const RESUMED_NOTICE = "Resuming live execution from the end of the recording. Output, input, and scheduling from this point are not checked against the recording.";
const RESUMED_START_NOTICE = "The recorded session ended before the program started; resuming from the beginning live per resumeAfterEnd. Output, input, and scheduling are not checked against the recording.";
const RESUME_UPGRADE_TEXT = "This Salus binary does not support resuming past the end of a recording. Update Salus or stop the debug session.";
const RESUME_BASELINE = process.env.SALUS_BASELINE_RESUME_COMPILER;
const consoleLines = c => c.history.filter(m => m.event === "output" && m.body.category === "console").map(m => m.body.output);
// 이전 판의 어댑터 모듈 하나만 git에서 꺼낸다(그 어댑터는 Node 기본 모듈만 쓴다). 저장소 기록이 없으면 undefined다.
function adapterAt(t, commit) {
  const shown = spawnSync("git", ["-C", repo, "show", commit + ":editors/vscode/src/debug-adapter.cjs"]);
  if (shown.status !== 0) return undefined;
  const directory = fs.mkdtempSync(path.join(os.tmpdir(), "salus parent adapter "));
  t.after(() => fs.rmSync(directory, { recursive: true, force: true }));
  fs.writeFileSync(path.join(directory, "debug-adapter.cjs"), shown.stdout);
  return require(path.join(directory, "debug-adapter.cjs"));
}
// 서로 다른 임시 디렉터리에서 실행한 두 세션의 표준 오류를 비교할 수 있게 디렉터리를 같은 자리표시로 바꾼다.
// 보낸 명령 가운데 끝난 자리·이어 가기의 협상과 요청이다.
const protocol = word => ["ends 1", "resumes 1", "resume"].includes(word);
const relative = c => c.stderr.replaceAll(c.directory, "<directory>");

// SOLO를 어댑터의 기록하는 세션으로 기록하고 10행의 두 번째 정지에서 중지한다(끝난 자리는 그 정지).
async function recordSoloStop(t, state) {
  const c = new Client(t, SOLO, { state, input: "" });
  const record = path.join(state, `solo-stop-${++interruptedSerial}.salrec`);
  await c.start([10], false, true, { recordFile: record });
  await c.event("stopped");
  await c.request("continue", { threadId: 1 });
  await c.event("stopped");
  await c.request("disconnect", { terminateDebuggee: true });
  await c.event("terminated");
  await closed(c.child);
  assert.equal(c.stdout, "");
  return record;
}

test("resumeAfterEnd continues or steps past the end of an interrupted recording for real and says so", async t => {
  const state = freshState(t);
  const record = await recordSoloStop(t, state);
  for (const request of ["continue", "next"]) {
    const sent = [];
    const c = new Client(t, SOLO, { state, input: "",
      observeCommands: text => sent.push(...String(text).split("\n").filter(Boolean)) });
    await c.start([], false, true, { replayFile: record, resumeAfterEnd: true });
    const stop = (await c.event("stopped")).body;
    assert.deepEqual([stop.reason, stop.description], ["end", "End of recording"]);
    assert.deepEqual(sent.filter(protocol), ["ends 1", "resumes 1"]);
    assert.ok(said(c, /at line \d+, column \d+ \(task \d+\)\)\. Continue or step to resume live execution from this point \(resumeAfterEnd\)\.\n$/));
    assert.equal(consoleLines(c).includes(RESUMED_NOTICE + "\n"), false);
    const before = sent.length;
    await c.request(request, { threadId: 1 });
    if (request === "next") {
      const step = (await c.event("stopped")).body;
      assert.equal(step.reason, "step");
      const [frame] = await c.stack();
      assert.deepEqual([frame.name, frame.line], ["main", 11]);
      await c.request("continue", { threadId: 1 });
    }
    await c.event("terminated");
    await closed(c.child);
    assert.deepEqual(sent.slice(before, before + 2), ["resume", "go"]);
    assert.deepEqual(sent.filter(protocol), ["ends 1", "resumes 1", "resume"]);
    assert.equal(consoleLines(c).filter(line => line === RESUMED_NOTICE + "\n").length, 1);
    assert.deepEqual([c.stdout, c.stderr, c.child.exitCode], ["6\n", "", 0]);
  }
  // 끄면(기본값, 참이 아닌 값) resumes 1을 보내지 않고 이전과 같이 거부한다.
  for (const resumeAfterEnd of [undefined, false, "yes"]) {
    const sent = [];
    const c = new Client(t, SOLO, { state, input: "",
      observeCommands: text => sent.push(...String(text).split("\n").filter(Boolean)) });
    await c.start([], false, true, { replayFile: record, resumeAfterEnd });
    await c.event("stopped");
    assert.deepEqual((await c.raw("continue", { threadId: 1 })).message, END_REFUSED);
    assert.deepEqual(sent.filter(protocol), ["ends 1"]);
    await c.request("disconnect", { terminateDebuggee: true });
    await c.event("terminated");
    assert.equal(c.stdout, "");
  }
});

test("resumeAfterEnd runs a recording that ended before the start from the beginning and resumes a panic stop", async t => {
  const state = freshState(t);
  const full = new Client(t, null, { files: recordedTree(), entry: "app.sal", state, input: "" });
  await startLinked(full, {}, {});
  await full.event("terminated");
  await closed(full.child);
  const early = recordInterrupted(t, state, recordedTree(), "q\n");
  const s = new Client(t, null, { files: recordedTree(), entry: "app.sal", state, input: "" });
  await startLinked(s, {}, { replayFile: early.record, resumeAfterEnd: true });
  await s.event("terminated");
  await closed(s.child);
  assert.deepEqual(consoleLines(s).filter(line => line.startsWith("The recorded session")), [RESUMED_START_NOTICE + "\n"]);
  assert.deepEqual([s.stdout, relative(s), s.child.exitCode], [full.stdout, relative(full), full.child.exitCode]);
  // 패닉에서 멈춘 세션: 이어 간 계속은 그 패닉을 실제로 되감아 중단 없는 디버그와 같은 출력·종료 코드로 끝난다.
  const panic = recordInterrupted(t, state, recordedTree(), "panic on\nc\nq\n", { input: "synthetic\n" });
  const whole = new Client(t, null, { files: recordedTree(), entry: "app.sal", state, input: "" });
  await startLinked(whole, {}, { scheduleInput: panic.fixture });
  await whole.event("terminated");
  await closed(whole.child);
  const p = new Client(t, null, { files: recordedTree(), entry: "app.sal", state, input: "" });
  await startLinked(p, {}, { replayFile: panic.record, replayInput: panic.fixture, resumeAfterEnd: true });
  const stop = (await p.event("stopped")).body;
  assert.deepEqual([stop.reason, stop.description], ["exception", "End of recording - Runtime panic"]);
  await p.request("continue", { threadId: 1 });
  await p.event("terminated");
  await closed(p.child);
  assert.equal(whole.child.exitCode, 1);
  assert.deepEqual([p.stdout, relative(p), p.child.exitCode], [whole.stdout, relative(whole), whole.child.exitCode]);
});

// 조합: 0.36.0 확장(eca9b21)과 이 판의 CLI, 이 판의 확장과 직전 판 CLI(SALUS_BASELINE_RESUME_COMPILER). 어느 조합도 이어 가지
// 않는다. 0.36.0 어댑터는 resumeAfterEnd를 모르므로 resumes 1을 보내지 않고 이전과 같이 거부하며, 이 판의 어댑터는
// "resumable"이 없는 끝난 자리에서 이어 가기를 거부한다.
test("resumeAfterEnd never runs past the end with the 0.36.0 adapter or with the previous CLI", async t => {
  const state = freshState(t);
  const record = await recordSoloStop(t, state);
  const parent = adapterAt(t, "eca9b21");
  if (parent) {
    const sent = [];
    const old = new Client(t, SOLO, { state, input: "", Session: parent.SalusDebugSession,
      observeCommands: text => sent.push(...String(text).split("\n").filter(Boolean)) });
    await old.start([], false, true, { replayFile: record, resumeAfterEnd: true });
    assert.equal((await old.event("stopped")).body.reason, "end");
    assert.equal((await old.raw("continue", { threadId: 1 })).message, END_REFUSED_KO);
    assert.deepEqual(sent.filter(protocol), ["ends 1"]);
    await old.request("disconnect", { terminateDebuggee: true });
    await old.event("terminated");
    assert.equal(old.stdout, "");
  }
  if (!RESUME_BASELINE) return t.skip("SALUS_BASELINE_RESUME_COMPILER is not set");
  const sent = [];
  const c = new Client(t, SOLO, { state, input: "", binary: RESUME_BASELINE,
    observeCommands: text => sent.push(...String(text).split("\n").filter(Boolean)) });
  await c.start([], false, true, { replayFile: record, resumeAfterEnd: true });
  assert.equal((await c.event("stopped")).body.reason, "end");
  assert.ok(said(c, /Continuing or stepping is not allowed/));
  for (const command of ["continue", "next"]) {
    const refused = await c.raw(command, { threadId: 1 });
    assert.deepEqual([refused.success, refused.message], [false, RESUME_UPGRADE_TEXT]);
  }
  assert.deepEqual(sent.filter(protocol), ["ends 1", "resumes 1"]);
  await c.request("disconnect", { terminateDebuggee: true });
  await c.event("terminated");
  assert.equal(c.stdout, "");
  if (!parent) t.skip("the parent extension needs the repository history");
});

// 끝난 정지도 중단점 방문으로 센다: 6행의 두 번째 방문(i = 1)에서 끝낸 기록을 resumeAfterEnd로 이어 가면, 적중·조건 중단점의
// 다음 정지가 같은 중단점으로 처음부터 디버그한 세션과 같다(끝난 정지에서 match를 묻는다). 끄면 이전처럼 묻지 않는다.
const FIVE = ["module five;", "fn main() {", "    var i: i32 = 0;", "    var total: i32 = 0;", "    while i < 5 {",
  "        total = total + i;", "        i = i + 1;", "    }", "    io::println(total);", "}"];
test("resumeAfterEnd counts the end stop as a breakpoint visit so later hits match an uninterrupted debug session", async t => {
  const state = freshState(t);
  const r = new Client(t, FIVE, { state, input: "" });
  const record = path.join(state, "five.salrec");
  await r.start([6], false, true, { recordFile: record });
  await r.event("stopped");
  await r.request("continue", { threadId: 1 });
  await r.event("stopped");
  await r.request("disconnect", { terminateDebuggee: true });
  await r.event("terminated");
  await closed(r.child);
  const valueOf = async c => (await c.locals((await c.stack())[0])).values.i;
  async function stops(c) {
    const seen = [];
    let done = false;
    const ended = c.event("terminated").then(() => { done = true; });
    for (;;) {
      const stopped = c.take("stopped", m => m.type === "event" && m.event === "stopped");
      stopped.catch(() => {}); // 세션이 끝나면 기다리던 정지는 오지 않는다.
      await Promise.race([stopped, ended]);
      if (done) return seen;
      seen.push(await valueOf(c));
      await c.request("continue", { threadId: 1 });
    }
  }
  for (const [spec, after] of [[{ line: 6, hitCondition: "%2" }, ["3"]], [{ line: 6, hitCondition: ">=4" }, ["3", "4"]],
    [{ line: 6, hitCondition: "%2", condition: "i >= 1" }, ["2", "4"]]]) {
    const plain = new Client(t, FIVE, { state, input: "" });
    await plain.start([spec], false, true, {});
    const all = await stops(plain);
    assert.deepEqual(all.filter(v => Number(v) > 1), after, JSON.stringify(spec));
    const sent = [];
    const c = new Client(t, FIVE, { state, input: "",
      observeCommands: text => sent.push(...String(text).split("\n").filter(Boolean)) });
    await c.start([spec], false, true, { replayFile: record, resumeAfterEnd: true });
    assert.deepEqual(await stops(c), ["1", ...after], JSON.stringify(spec));
    assert.equal(c.stdout, "10\n");
    assert.deepEqual(sent.filter(word => word === "match").length > 0, true);
  }
  // resumeAfterEnd를 끈 재생은 끝난 정지에서 match를 보내지 않는다(이전과 같은 명령).
  const sent = [];
  const off = new Client(t, FIVE, { state, input: "",
    observeCommands: text => sent.push(...String(text).split("\n").filter(Boolean)) });
  await off.start([{ line: 6, hitCondition: "%2" }], false, true, { replayFile: record });
  assert.equal((await off.event("stopped")).body.reason, "end");
  await off.stack();
  assert.deepEqual(sent.filter(word => word === "match"), ["match"]);
  await off.request("disconnect", { terminateDebuggee: true });
  await off.event("terminated");
});

// ----- 이어 간 세션을 새 기록으로 남기기(재생 구성의 resumeRecordFile, replay --debug --editor --record) ------------------------
// resumeAfterEnd와 함께 준 resumeRecordFile은 처리계 인수 --record로 끝난 자리에서 이어 간 세션 전체를 새 기록으로 남긴다.
// 채널 협상은 resumeAfterEnd와 같다. 이어 가지 않고 끝내면 아무것도 저장하지 않고 디버그 콘솔에 알린다.
const RESUMED_NOT_RECORDED = "Did not save a new recording (resumeRecordFile) because execution did not resume past the recording end.";
const RESUMED_SAVED = "Saved the resumed session as a new recording (resumeRecordFile).";
const RESUMED_UNSAVED = "Could not save resumeRecordFile. Check the debug terminal for salus diagnostics or whether a file already exists.";
const RESUMED_UNCONFIRMED = "Salus exited on signal, so saving resumeRecordFile could not be confirmed.";
const RESUME_RECORD_EARLY = "Cannot start recording replay. Check terminal diagnostics for resumeRecordFile permissions, Salus support, source/input, and encryption key.";
const RESUME_RECORD_CONFIG = "Specify an absolute file path in resumeRecordFile with replayFile and resumeAfterEnd(true).";
const RECORD_RESUMED_BASELINE = process.env.SALUS_BASELINE_RECORD_RESUMED_COMPILER;
// 이전 판 확장의 src 전체를 git에서 꺼낸다(vscode 모듈은 빈 대역). 저장소 기록이 없으면 undefined다.
function extensionSourcesAt(t, commit) {
  const listed = spawnSync("git", ["-C", repo, "ls-tree", "--name-only", commit, "editors/vscode/src/"], { encoding: "utf8" });
  if (listed.status !== 0 || !listed.stdout.trim()) return undefined;
  const directory = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), "salus parent sources ")));
  t.after(() => fs.rmSync(directory, { recursive: true, force: true }));
  for (const file of listed.stdout.trim().split("\n")) {
    const shown = spawnSync("git", ["-C", repo, "show", commit + ":" + file]);
    if (shown.status !== 0) return undefined;
    fs.writeFileSync(path.join(directory, path.basename(file)), shown.stdout);
  }
  fs.mkdirSync(path.join(directory, "node_modules/vscode"), { recursive: true });
  fs.writeFileSync(path.join(directory, "node_modules/vscode/index.js"), "module.exports = {};\n");
  return name => require(path.join(directory, name));
}
// 처리계가 ready 전에 끝나는 시작이다. 편집기와 같은 순서(initialize, launch, configurationDone)로 보내고 launch 응답을 받는다.
async function earlyLaunch(c, config) {
  await c.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
  const launch = c.raw("launch", { program: c.program, ...config });
  await c.event("initialized");
  await c.request("configurationDone");
  const answer = await launch;
  await c.event("terminated");
  await closed(c.child);
  return answer;
}

// 기록 파일을 편집기 재생(go)으로 끝까지 연 (표준 출력, 종료 코드)다. 끝난 자리가 없는 완주 기록이면 일반 재생과 같다.
async function replayToTheEnd(t, state, record) {
  const c = new Client(t, SOLO, { state, input: "" });
  await c.start([], false, true, { replayFile: record });
  await c.event("terminated");
  await closed(c.child);
  return [c.stdout, c.child.exitCode];
}

test("resumed editor reload preserves the active frame and records the new linked revision", async t => {
  const state = freshState(t);
  const files = {
    "app.sal": "module app;\nimport ward.step;\nfn main() {\n    io::println(step::run(1));\n    io::println(step::run(2));\n}\n",
    "ward/step.sal": "module ward.step;\nexport fn run(n: i32) -> i32 {\n    let value: i32 = n + 1;\n    value\n}\n",
  };
  const options = { state, input: "", files, entry: "app.sal" };
  const childSource = client => path.join(client.directory, "ward/step.sal");
  const start = new Client(t, null, options);
  const record = path.join(state, "parent.salrec");
  await startLinked(start, { "ward/step.sal": [{ line: 3 }] }, { recordFile: record });
  assert.equal((await start.event("stopped")).body.reason, "breakpoint");
  await start.request("disconnect", { terminateDebuggee: true });
  await start.event("terminated");
  await closed(start.child);
  assert.equal(start.child.exitCode, 0);
  const parent = fs.readFileSync(record);

  const c = new Client(t, null, options);
  const child = childSource(c);
  const next = path.join(state, "child.salrec");
  const kept = path.join(state, "child sources");
  await startLinked(c, {}, { replayFile: record, resumeAfterEnd: true, resumeRecordFile: next, resumeKeepSources: kept });
  assert.equal((await c.event("stopped")).body.reason, "end");
  assert.equal((await c.raw("salus/reload")).success, false);
  assert.equal(fs.existsSync(kept), false);
  await c.request("next", { threadId: 1 });
  await c.event("salus/resumeReload");
  assert.equal((await c.event("stopped")).body.reason, "step");
  assert.equal((await c.stack())[0].line, 4);
  const first = files["ward/step.sal"];
  const edited = first.replace("n + 1", "n * 10");
  fs.writeFileSync(child, edited);
  assert.deepEqual(await c.request("salus/reload"), { status: "applied", revision: 2 });
  const frame = (await c.stack())[0];
  assert.equal(frame.source.path, child);
  assert.equal((await c.request("source", { sourceReference: frame.source.sourceReference })).content, first);
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  await closed(c.child);
  assert.deepEqual([c.child.exitCode, c.stdout], [0, "2\n20\n"]);
  assert.deepEqual(fs.readFileSync(record), parent);
  assert.deepEqual(recordInfo(next, state).reloads.map(point => point.changed), [[1]]);
  assert.equal(fs.readFileSync(path.join(kept, sha256(edited)), "utf8"), edited);

  fs.writeFileSync(child, "no longer matches any revision");
  fs.unlinkSync(c.program);
  assert.equal(execFileSync(binary, ["replay", next, "--sources-from", kept], {
    encoding: "utf8", env: { ...process.env, XDG_STATE_HOME: state }
  }), "2\n20\n");
});

test("resumeRecordFile saves the resumed session as a recording that replays like the uninterrupted run", async t => {
  const state = freshState(t);
  const record = await recordSoloStop(t, state);
  const before = fs.readFileSync(record);
  for (const request of ["continue", "next"]) {
    const next = path.join(state, `resumed-${request}.salrec`);
    const sent = [];
    const c = new Client(t, SOLO, { state, input: "",
      observeCommands: text => sent.push(...String(text).split("\n").filter(Boolean)) });
    await c.start([], false, true, { replayFile: record, resumeAfterEnd: true, resumeRecordFile: next });
    assert.equal((await c.event("stopped")).body.reason, "end");
    await c.request(request, { threadId: 1 });
    if (request === "next") {
      assert.equal((await c.event("stopped")).body.reason, "step");
      await c.request("continue", { threadId: 1 });
    }
    await c.event("terminated");
    await closed(c.child);
    assert.deepEqual([c.stdout, c.stderr, c.child.exitCode], ["6\n", "", 0]);
    assert.deepEqual(sent.filter(protocol), ["ends 1", "resumes 1", "resume"]);
    assert.equal(consoleLines(c).includes(RESUMED_NOT_RECORDED + "\n"), false);
    // 새 기록은 끝까지 간 기록이다. 끝난 자리 없이 재생되고 이어 간 세션과 같은 출력이다. 원 기록은 그대로다.
    const info = recordInfo(next, state);
    assert.deepEqual([info.version, info.engine, info.input, info.interrupted], [1, "mir", "empty", undefined]);
    assert.deepEqual(await replayToTheEnd(t, state, next), ["6\n", 0]);
    assert.deepEqual(fs.readFileSync(record), before);
  }
  // 이어 간 뒤 다시 멈춘 정지에서 중지하면 명령 채널만 닫아(기록하는 세션과 같다) 그 정지를 끝난 자리로 담은 새 중단 기록을
  // 남긴다. 그 기록도 그 자리까지 재생하고, 재생 구성으로 또 이어 갈 수 있다.
  const again = path.join(state, "again.salrec");
  const s = new Client(t, SOLO, { state, input: "" });
  await s.start([10], false, true, { replayFile: record, resumeAfterEnd: true, resumeRecordFile: again });
  assert.equal((await s.event("stopped")).body.reason, "breakpoint");
  await s.request("continue", { threadId: 1 });
  assert.equal((await s.event("stopped")).body.reason, "end");
  await s.request("continue", { threadId: 1 });
  assert.equal((await s.event("stopped")).body.reason, "breakpoint");
  await s.request("disconnect", { terminateDebuggee: true });
  await s.event("terminated");
  await closed(s.child);
  assert.deepEqual([s.stdout, s.child.exitCode, s.child.signalCode], ["", 0, null]);
  const stopped = recordInfo(again, state);
  assert.deepEqual([stopped.interrupted, stopped.end.kind, stopped.end.line], [true, "site", 10]);
  const chained = path.join(state, "chained.salrec");
  const r = new Client(t, SOLO, { state, input: "" });
  await r.start([], false, true, { replayFile: again, resumeAfterEnd: true, resumeRecordFile: chained });
  assert.equal((await r.event("stopped")).body.reason, "end");
  assert.deepEqual((await r.stack())[0].line, 10);
  await r.request("continue", { threadId: 1 });
  await r.event("terminated");
  await closed(r.child);
  assert.deepEqual([r.stdout, r.child.exitCode], ["6\n", 0]);
  assert.deepEqual(await replayToTheEnd(t, state, chained), ["6\n", 0]);
  // 이어 가지 않고 끝내면(끝난 자리에서 중지) 새 기록을 남기지 않고 디버그 콘솔에 알린다.
  const unused = path.join(state, "unused.salrec");
  const c = new Client(t, SOLO, { state, input: "" });
  await c.start([], false, true, { replayFile: record, resumeAfterEnd: true, resumeRecordFile: unused });
  assert.equal((await c.event("stopped")).body.reason, "end");
  await c.request("disconnect", { terminateDebuggee: true });
  await c.event("terminated");
  await closed(c.child);
  assert.equal(fs.existsSync(unused), false);
  assert.deepEqual(consoleLines(c).filter(line => line === RESUMED_NOT_RECORDED + "\n").length, 1);
  assert.deepEqual(fs.readFileSync(record), before);
});

test("resumeRecordFile refuses an existing file and a configuration without resumeAfterEnd before the program runs", async t => {
  const state = freshState(t);
  const record = await recordSoloStop(t, state);
  const existing = path.join(state, "existing.salrec");
  fs.writeFileSync(existing, "keep");
  const c = new Client(t, SOLO, { state, input: "" });
  const answer = await earlyLaunch(c, { replayFile: record, resumeAfterEnd: true, resumeRecordFile: existing });
  assert.deepEqual([answer.success, answer.message], [false, RESUME_RECORD_EARLY]);
  assert.deepEqual([c.stdout, c.stderr], ["", "salus: recording already exists; choose a new filename\n"]);
  assert.equal(fs.readFileSync(existing, "utf8"), "keep");
  for (const config of [{ replayFile: record, resumeRecordFile: path.join(state, "a.salrec") },
    { replayFile: record, resumeAfterEnd: "yes", resumeRecordFile: path.join(state, "a.salrec") },
    { replayFile: record, resumeAfterEnd: true, resumeRecordFile: "a.salrec" },
    { resumeAfterEnd: true, resumeRecordFile: path.join(state, "a.salrec") }]) {
    const d = new Client(t, SOLO, { state, input: "" });
    await d.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
    const refused = await d.raw("launch", { program: d.program, ...config });
    assert.deepEqual([refused.success, refused.message], [false, RESUME_RECORD_CONFIG], JSON.stringify(config));
    assert.equal(d.child, undefined);
  }
  assert.equal(fs.existsSync(path.join(state, "a.salrec")), false);
});

// 세션 도중 다른 프로세스가 resumeRecordFile을 먼저 만들면 처리계는 게시하지 못하고(덮어쓰지 않는다) 종료 코드 2로 끝난다.
// 어댑터는 목적지가 있다는 것만으로 저장했다고 하지 않고 처리계의 결과로 저장하지 못했다고 알린다(0.38.1).
test("resumeRecordFile reports the CLI's failed publish when another process created the file during the session", async t => {
  const state = freshState(t);
  const record = await recordSoloStop(t, state);
  const next = path.join(state, "raced.salrec");
  const c = new Client(t, SOLO, { state, input: "" });
  await c.start([], false, true, { replayFile: record, resumeAfterEnd: true, resumeRecordFile: next });
  assert.equal((await c.event("stopped")).body.reason, "end");
  fs.writeFileSync(next, "other");
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  await closed(c.child);
  assert.deepEqual([c.stdout, c.stderr, c.child.exitCode],
    ["6\n", "salus: recording already exists; choose a new filename\n", 2]);
  assert.equal(fs.readFileSync(next, "utf8"), "other");
  const lines = consoleLines(c);
  assert.deepEqual([lines.includes(RESUMED_SAVED + "\n"), lines.filter(line => line === RESUMED_UNSAVED + "\n").length],
    [false, 1]);
});

test("resumeRecordFile does not report a foreign destination as saved after signal termination", async t => {
  const state = freshState(t);
  const record = await recordSoloStop(t, state);
  for (const stage of ["before resume", "awaiting resumed", "after resumed"]) await t.test(stage, async t => {
    const next = path.join(state, `${stage}.salrec`);
    const c = new Client(t, SOLO, { state, input: "" });
    await c.start([], false, true, { replayFile: record, resumeAfterEnd: true, resumeRecordFile: next });
    assert.equal((await c.event("stopped")).body.reason, "end");
    if (stage === "after resumed") {
      await c.request("next", { threadId: 1 });
      assert.equal((await c.event("stopped")).body.reason, "step");
    } else if (stage === "awaiting resumed") {
      const receive = c.session.receive.bind(c.session);
      let held = "";
      c.session.receive = chunk => { held += chunk; };
      await c.request("continue", { threadId: 1 });
      await eventually("the undelivered resumed event", () => held.includes('{"event":"resumed"}\n'));
      c.session.receive = receive;
    }
    fs.writeFileSync(next, "other", { flag: "wx" });
    assert.equal(c.child.kill("SIGKILL"), true);
    await c.event("terminated");
    await closed(c.child);
    assert.deepEqual([c.child.exitCode, c.child.signalCode], [null, "SIGKILL"]);
    assert.equal(fs.readFileSync(next, "utf8"), "other");
    const notice = stage === "before resume" ? RESUMED_NOT_RECORDED : RESUMED_UNCONFIRMED;
    assert.deepEqual(consoleLines(c).filter(line => line.includes("resumeRecordFile")), [notice + "\n"]);
  });
});

// 조합: 0.37.0 확장(96f646e)과 이 판의 CLI는 resumeRecordFile을 모르므로 --record 없이 이어 가고 아무것도 저장하지 않는다.
// 이 판의 확장과 직전 판 CLI(SALUS_BASELINE_RECORD_RESUMED_COMPILER)는 그 CLI가 모르는 --record를 사용법 오류로 거부하므로
// 프로그램을 시작하지 않고 시작 실패로 알린다.
test("resumeRecordFile with the 0.37.0 extension saves nothing and with the previous CLI never starts", async t => {
  const state = freshState(t);
  const record = await recordSoloStop(t, state);
  const load = extensionSourcesAt(t, "96f646e");
  const parent = load && { recordings: load("recordings.cjs"), "debug-adapter": load("debug-adapter.cjs") };
  if (parent) {
    const next = path.join(state, "parent.salrec");
    const argv = config => parent.recordings.replayArgs(config, true);
    const config = { replayFile: record, resumeAfterEnd: true, resumeRecordFile: next };
    const old = new Client(t, SOLO, { state, input: "", Session: parent["debug-adapter"].SalusDebugSession, argv });
    assert.deepEqual(argv({ ...config, program: old.program }), ["replay", record, "--source", old.program, "--debug", "--editor"]);
    await old.start([], false, true, config);
    assert.equal((await old.event("stopped")).body.reason, "end");
    await old.request("continue", { threadId: 1 });
    await old.event("terminated");
    await closed(old.child);
    assert.deepEqual([old.stdout, old.stderr, old.child.exitCode], ["6\n", "", 0]);
    assert.equal(fs.existsSync(next), false);
  }
  if (!RECORD_RESUMED_BASELINE) return t.skip("SALUS_BASELINE_RECORD_RESUMED_COMPILER is not set");
  const next = path.join(state, "baseline.salrec");
  const c = new Client(t, SOLO, { state, input: "", binary: RECORD_RESUMED_BASELINE });
  const answer = await earlyLaunch(c, { replayFile: record, resumeAfterEnd: true, resumeRecordFile: next });
  assert.deepEqual([answer.success, answer.message], [false, RESUME_RECORD_EARLY]);
  assert.equal(c.stdout, "");
  assert.ok(c.stderr.startsWith("salus: invalid or repeated replay option\n"), c.stderr);
  assert.equal(fs.existsSync(next), false);
  if (!parent) t.skip("the parent extension needs the repository history");
});

// 어댑터가 처리계의 {"event":"resumed"}를 처리하기 전에 중지가 와도(그 줄을 대역 스트림에 붙잡아 재현한다) resumeRecordFile이
// 있으면 명령 채널만 닫으므로, 이미 이어 간 처리계가 그 자리를 담은 새 중단 기록을 게시하고 콘솔은 저장했다고 알린다.
// resumeRecordFile 없는 재생의 중지는 0.37.0 어댑터와 같다(신호로 끝낸다).
test("resumeRecordFile stops gracefully even before the adapter handles resumed so the resumed session is saved", async t => {
  const { PassThrough } = require("node:stream");
  const state = freshState(t);
  const record = await recordSoloStop(t, state);
  const next = path.join(state, "racing.salrec");
  const held = [];
  let holding = true, ended = false, relay;
  const release = () => {
    holding = false;
    // 중지 후에는 앞선 이벤트를 무시해도 같은 청크 안의 이어 가기 응답까지 읽어야 한다.
    relay.write(Buffer.concat([Buffer.from('{"event":"taskEnd","task":2}\n'), ...held.splice(0)]));
    if (ended) relay.end();
  };
  const c = new Client(t, SOLO, { state, input: "", onSpawn: child => {
    const real = child.stdio[4];
    relay = new PassThrough();
    real.on("data", chunk => {
      if (holding && String(chunk).includes('{"event":"resumed"')) held.push(chunk);
      else if (held.length) held.push(chunk);
      else relay.write(chunk);
    });
    real.on("end", () => { ended = true; if (!holding) relay.end(); });
    child.stdio[4] = relay;
  } });
  await c.start([], false, true, { replayFile: record, resumeAfterEnd: true, resumeRecordFile: next });
  assert.equal((await c.event("stopped")).body.reason, "end");
  await c.request("continue", { threadId: 1 });
  await eventually("the held resumed event", () => held.length > 0);
  await c.request("disconnect", { terminateDebuggee: true });
  release();
  await c.event("terminated");
  await closed(c.child);
  assert.deepEqual([c.child.exitCode, c.child.signalCode, c.stdout], [0, null, ""]);
  assert.equal(fs.existsSync(next), true);
  assert.deepEqual(recordInfo(next, state).end, recordInfo(record, state).end);
  assert.deepEqual(consoleLines(c).filter(line => line.includes("resumeRecordFile")), [RESUMED_SAVED + "\n"]);
  // resumeRecordFile 없는 재생의 끝난 자리에서의 중지는 0.37.0 어댑터와 같은 종료(신호)다.
  const load = extensionSourcesAt(t, "96f646e");
  if (!load) return t.skip("the parent extension needs the repository history");
  const stops = [];
  const prevLocale = process.env.SALUS_LOCALE;
  process.env.SALUS_LOCALE = "ko";
  try {
    for (const Session of [load("debug-adapter.cjs").SalusDebugSession, SalusDebugSession]) {
      const sent = [];
      const s = new Client(t, SOLO, { state, input: "", Session,
        observeCommands: text => sent.push(...String(text).split("\n").filter(Boolean)) });
      await s.start([], false, true, { replayFile: record, resumeAfterEnd: true });
      assert.equal((await s.event("stopped")).body.reason, "end");
      await s.request("disconnect", { terminateDebuggee: true });
      await s.event("terminated");
      await closed(s.child);
      stops.push([s.child.exitCode, s.child.signalCode, sent, s.stdout, consoleLines(s)]);
    }
  } finally {
    if (prevLocale === undefined) delete process.env.SALUS_LOCALE;
    else process.env.SALUS_LOCALE = prevLocale;
  }
  const currentCommands = stops[1][2];
  assert.equal(currentCommands[currentCommands.indexOf("resumes 1") + 1], "resumeload 1");
  stops[1][2] = currentCommands.filter(command => command !== "resumeload 1");
  assert.deepEqual(stops[1], stops[0]);
  assert.equal(stops[0][1], "SIGTERM");
});

// 입력의 끝을 본 뒤 더 읽은 세션은 일반 resumed 응답으로 이어 가며 저장 결과만 알린다.
const READS = ["module reads;", "fn main() {", "    let first = io::read_line();", "    io::println(first);",
  "    var i: i32 = 0;", "    while i < 2 {", "        i = i + 1;", "    }", "    let second = io::read_line();",
  "    io::println(second);", "}"];
test("resumeRecordFile accepts resumed without inputEnded and saves after reading past EOF", async t => {
  const state = freshState(t);
  const middle = path.join(state, "middle.txt"), longer = path.join(state, "longer.txt");
  fs.writeFileSync(middle, "alpha");
  fs.writeFileSync(longer, "alphabeta\n");
  const r = new Client(t, READS, { state, input: "" });
  const cut = path.join(state, "cut.salrec");
  await r.start([7], false, true, { recordFile: cut, scheduleInput: middle });
  assert.equal((await r.event("stopped")).body.reason, "breakpoint");
  await r.request("disconnect", { terminateDebuggee: true });
  await r.event("terminated");
  await closed(r.child);
  const runs = [];
  for (const resumeRecordFile of [undefined, path.join(state, "cut-next.salrec")]) {
    let bridge = "";
    const c = new Client(t, READS, { state, input: "", observeBridge: chunk => { bridge += chunk; } });
    c.program = r.program;
    await c.start([], false, true, { replayFile: cut, replayInput: longer, resumeAfterEnd: true,
      ...(resumeRecordFile ? { resumeRecordFile } : {}) });
    assert.equal((await c.event("stopped")).body.reason, "end");
    await c.request("continue", { threadId: 1 });
    await c.event("terminated");
    await closed(c.child);
    const resumed = bridge.trim().split("\n").map(JSON.parse).filter(message => message.event === "resumed");
    assert.deepEqual(resumed, [resumeRecordFile ? { event: "resumed" } : { event: "resumed", hotReload: true }]);
    runs.push([c.stdout, c.child.exitCode, consoleLines(c).filter(line => line.includes("resumeRecordFile"))]);
    if (resumeRecordFile) assert.equal(fs.existsSync(resumeRecordFile), true);
  }
  assert.deepEqual(runs[0], ["alpha\nbeta\n\n", 0, []]);
  assert.deepEqual(runs[1], ["alpha\nbeta\n\n", 0, [RESUMED_SAVED + "\n"]]);
});

const structuredProgram = [
  "module dbg_dap_struct;",
  "struct Inner { x: i32; note: str; }",
  "struct Outer { inner: Inner; code: u32; }",
  "struct SecretWrap { tag: i32; phi: Phi<str>; }",
  "struct Empty {}",
  "enum Mode { Idle, Active(i32), Named { code: u32 } }",
  "fn main() {",
  '    let outer = Outer { inner: Inner { x: 7, note: "NESTED-CANARY" }, code: 9 };',
  '    let wrapped = SecretWrap { tag: 1, phi: Phi::new("WRAP-PHI-CANARY") };',
  "    let empty = Empty {};",
  "    let mode_a = Mode::Active(11);",
  "    let mode_n = Mode::Named { code: 12 };",
  '    let tup = (3, "TUP-CANARY");',
  "    var vec = Vec::<i32>::new();",
  "    vec.push(21);",
  "    vec.push(22);",
  "    let arr: [i32; 2] = [31, 32];",
  '    let shared = Arc::new(Inner { x: 55, note: "ARC-CANARY" });',
  '    let plain: str = "PLAIN-CANARY";',
  '    let phi = Phi::new("PHI-CANARY");',
  "    let atomic = AtomicI32::new(44);",
  "    io::println(42);",
  "}"
];

test("structured locals expand via DAP variablesReference without exposing .atomic and stale refs fail", async t => {
  const c = new Client(t, structuredProgram);
  const stopLine = structuredProgram.findIndex(line => line.includes("io::println(42);")) + 1;
  await c.start([stopLine]);
  assert.equal((await c.event("stopped")).body.reason, "breakpoint");
  const [frame] = await c.stack();
  const { scopes } = await c.request("scopes", { frameId: frame.id });
  const { variables } = await c.request("variables", { variablesReference: scopes[0].variablesReference });
  assert.ok(variables.every(v => !Object.hasOwn(v, "atomic")));
  const byName = Object.fromEntries(variables.map(v => [v.name, v]));

  assert.equal(byName.empty.value, "<opaque>");
  assert.equal(byName.empty.variablesReference, 0);
  assert.equal(byName.atomic.value, "<opaque>");
  assert.equal(byName.atomic.variablesReference, 0);
  assert.equal(byName.plain.value, "<masked>");
  assert.equal(byName.phi.value, "<masked>");
  assert.equal(byName.wrapped.value, "<masked>");
  assert.equal(byName.wrapped.variablesReference, 0);

  assert.ok(byName.outer.variablesReference > 0);
  assert.equal(byName.outer.namedVariables, 2);
  const outerKids = (await c.request("variables", { variablesReference: byName.outer.variablesReference })).variables;
  const outerByName = Object.fromEntries(outerKids.map(v => [v.name, v]));
  assert.equal(outerByName.code.value, "9");
  assert.ok(outerByName.inner.variablesReference > 0);
  assert.equal(outerByName.inner.namedVariables, 2);
  const innerKids = (await c.request("variables", { variablesReference: outerByName.inner.variablesReference })).variables;
  assert.deepEqual(innerKids.map(v => [v.name, v.value]), [["x", "7"], ["note", "<masked>"]]);

  assert.ok(byName.mode_a.variablesReference > 0);
  assert.equal(byName.mode_a.namedVariables, 1);
  assert.deepEqual((await c.request("variables", { variablesReference: byName.mode_a.variablesReference })).variables.map(v => [v.name, v.value]), [["_0", "11"]]);

  assert.ok(byName.mode_n.variablesReference > 0);
  assert.equal(byName.mode_n.namedVariables, 1);
  assert.deepEqual((await c.request("variables", { variablesReference: byName.mode_n.variablesReference })).variables.map(v => [v.name, v.value]), [["code", "12"]]);

  assert.ok(byName.tup.variablesReference > 0);
  assert.equal(byName.tup.namedVariables, 2);
  assert.deepEqual((await c.request("variables", { variablesReference: byName.tup.variablesReference })).variables.map(v => [v.name, v.value]), [["_0", "3"], ["_1", "<masked>"]]);

  assert.ok(byName.shared.variablesReference > 0);
  assert.equal(byName.shared.namedVariables, 1);
  const sharedKids = (await c.request("variables", { variablesReference: byName.shared.variablesReference })).variables;
  assert.equal(sharedKids[0].name, "value");
  assert.ok(sharedKids[0].variablesReference > 0);

  for (const [name, expected] of [["vec", ["21", "22"]], ["arr", ["31", "32"]]]) {
    assert.ok(byName[name].variablesReference > 0, name);
    assert.equal(byName[name].indexedVariables, 2, name);
    const items = (await c.request("variables", { variablesReference: byName[name].variablesReference })).variables;
    assert.deepEqual(items.map(v => [v.name, v.value]), [["[0]", expected[0]], ["[1]", expected[1]]], name);
  }

  const evalOuter = await c.request("evaluate", { expression: "outer", frameId: frame.id, context: "watch" });
  assert.equal(evalOuter.variablesReference, byName.outer.variablesReference);

  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  const stale = await c.raw("variables", { variablesReference: byName.outer.variablesReference });
  assert.equal(stale.success, false);
  assert.equal(stale.message, "Frame or variable is no longer from the current stop.");
  assert.doesNotMatch(JSON.stringify(c.history.filter(m => m.command !== "source")), /(NESTED|TUP|ARC|PLAIN|WRAP-PHI|PHI)-CANARY/);
});

test("showStrings: true reveals non-PHI text while Phi<str> and PatientId remain masked", async t => {
  const c = new Client(t, structuredProgram);
  const stopLine = structuredProgram.findIndex(line => line.includes("io::println(42);")) + 1;
  await c.start([stopLine], false, true, { showStrings: true });
  assert.equal((await c.event("stopped")).body.reason, "breakpoint");
  const [frame] = await c.stack();
  const { scopes } = await c.request("scopes", { frameId: frame.id });
  const { variables } = await c.request("variables", { variablesReference: scopes[0].variablesReference });
  const byName = Object.fromEntries(variables.map(v => [v.name, v]));

  assert.equal(byName.plain.value, '"PLAIN-CANARY"');
  assert.equal(byName.phi.value, "<masked>");
  assert.equal(byName.wrapped.value, "<masked>");
  assert.equal(byName.wrapped.variablesReference, 0);
  const tupKids = (await c.request("variables", { variablesReference: byName.tup.variablesReference })).variables;
  assert.equal(tupKids[1].value, '"TUP-CANARY"');
  const outerKids = (await c.request("variables", { variablesReference: byName.outer.variablesReference })).variables;
  const innerRef = outerKids.find(v => v.name === "inner").variablesReference;
  const innerKids = (await c.request("variables", { variablesReference: innerRef })).variables;
  assert.equal(innerKids.find(v => v.name === "note").value, '"NESTED-CANARY"');

  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.doesNotMatch(JSON.stringify(c.history.filter(m => m.command !== "source")), /(WRAP-PHI|PHI)-CANARY/);

  // Defense-in-depth: even with showStrings: true, PatientId locals from the bridge stay <masked>.
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "salus pid mask "));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  const script = path.join(dir, "bridge.cjs");
  fs.writeFileSync(script, `
const fs = require("node:fs");
const send = event => fs.writeSync(4, JSON.stringify(event) + "\\n");
send({event: "ready", lines: [2]});
let buffer = "";
fs.createReadStream(null, {fd: 3, encoding: "utf8"}).on("data", text => {
  buffer += text;
  for (let end; (end = buffer.indexOf("\\n")) >= 0; buffer = buffer.slice(end + 1)) {
    const line = buffer.slice(0, end);
    if (line === "stack") send({event: "stack", frames: [{id: 1, name: "main", line: 2, column: 5, locals: [
      {name: "pid", type: "PatientId", value: "PID-CANARY"},
      {name: "label", type: "str", value: '"PLAIN-CANARY"'}
    ]}]});
    if (line === "go") {
      if (!globalThis.sentSite) { globalThis.sentSite = true; send({event: "site", task: 1, frame: 1, depth: 1, line: 2, column: 5, lineEntry: true}); }
      else process.exit(0);
    }
  }
});`);
  const pidClient = new Client(t, ["module pid;", "fn main() { io::println(1); }"], { binary: process.execPath, prefix: [script], input: "" });
  await pidClient.start([2], false, true, { showStrings: true });
  assert.equal((await pidClient.event("stopped")).body.reason, "breakpoint");
  const [pidFrame] = await pidClient.stack();
  const pidVars = (await pidClient.locals(pidFrame)).values;
  assert.deepEqual(pidVars, { pid: "<masked>", label: '"PLAIN-CANARY"' });
  assert.equal((await pidClient.request("evaluate", { expression: "pid", frameId: pidFrame.id, context: "watch" })).result, "<masked>");
  await pidClient.request("continue", { threadId: 1 });
  await pidClient.event("terminated");
  assert.doesNotMatch(JSON.stringify(pidClient.history.filter(m => m.command !== "source")), /PID-CANARY/);
});

test("showStrings combined with recordFile is rejected before launching a child", async t => {
  const c = new Client(t, source);
  await c.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
  const refused = await c.raw("launch", { program: c.program, showStrings: true, recordFile: path.join(c.directory, "out.salrec") });
  assert.deepEqual([refused.success, refused.message], [false, "Cannot combine showStrings with recordFile."]);
  assert.equal(c.child, undefined);
});

test("runMode: 'native' without noDebug: true emits console notice and runs MIR debugger", async t => {
  const c = new Client(t, source);
  await c.start([], true, true, { runMode: "native" });
  assert.equal((await c.event("stopped")).body.reason, "entry");
  assert.ok(consoleLines(c).some(line =>
    line.includes("runMode 'native' only applies when \"noDebug\": true; starting MIR debugger instead.")));
  await c.request("continue", { threadId: 1 });
  await c.event("terminated");
  assert.equal(c.stdout, "6\n");
});

test("live_io program launched under MIR debug reports actionable native noDebug/task hint", async t => {
  const liveProgram = ["module live;", "fn main() {", "    let buf = bytes::new(1);", "}"];
  const c = new Client(t, liveProgram, { input: "" });
  await c.request("initialize", { adapterID: "salus", linesStartAt1: true, columnsStartAt1: true, pathFormat: "path" });
  const launch = c.raw("launch", { program: c.program });
  await c.event("initialized");
  await c.request("configurationDone");
  const refused = await launch;
  assert.equal(refused.success, false);
  assert.equal(refused.message,
    'This program uses native live I/O or extern "C" FFI, which cannot run under the MIR debugger. Run it without debugging ("noDebug": true with "runMode": "native") or launch via Salus tasks.');
  await c.event("terminated");
});
