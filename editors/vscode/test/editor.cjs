const assert = require("node:assert/strict");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const { execFileSync, spawnSync } = require("node:child_process");
const { setTimeout: sleep } = require("node:timers/promises");

const extensionRoot = path.resolve(__dirname, "..");
const repo = path.resolve(extensionRoot, "../..");

async function until(label, condition) {
  const deadline = Date.now() + 10000;
  while (!(await condition())) {
    if (Date.now() >= deadline) throw new Error("Timed out waiting for " + label);
    await sleep(50);
  }
}

// 연결 세션의 수동 적용·저장 시 적용은 확장의 공개 API 상태를 쓴다. 명령과 onDidSave는 activeDebugSession을 대상으로
// 하고, 참여 파일은 확장이 onDidReceiveDebugSessionCustomEvent로 받은 salus/sources로 안다. 어댑터 추적기의 stopped
// 전송은 그 처리보다 먼저일 수 있으므로, 같은 세션 id의 salus/sources 수신과 활성 세션 일치를 기다린 뒤에 적용한다.
// 확장의 수신기는 활성화 때 먼저 등록되어 같은 이벤트를 이 수신기보다 먼저 처리한다.
function linkedSessionWatch(vscode) {
  const announced = new Set();
  const listener = vscode.debug.onDidReceiveDebugSessionCustomEvent(event => {
    if (event.session?.type === "salus" && event.event === "salus/sources") announced.add(event.session.id);
  });
  const state = (session, sent) => ({ session: Boolean(session), stopped: sent.some(m => m.event === "stopped"),
    sources: Boolean(session) && announced.has(session.id),
    active: Boolean(session) && vscode.debug.activeDebugSession?.id === session.id });
  return {
    async ready(label, session, sent) {
      const ok = s => s.session && s.stopped && s.sources && s.active;
      try { await until(label, () => ok(state(session(), sent))); }
      catch (error) { throw new Error(error.message + " " + JSON.stringify(state(session(), sent))); }
    },
    // 명령을 한 번만 실행하고 결과와 함께, 실패 진단(요청 전송 여부, DAP 응답, 활성 세션 일치)을 짧게 돌려준다.
    async reload(session, sent, received) {
      const before = received.filter(m => m.command === "salus/reload").length;
      const result = await vscode.commands.executeCommand("salus.reloadFunctions");
      const asked = received.filter(m => m.command === "salus/reload");
      const last = asked.length > before ? asked.at(-1) : undefined;
      const reply = last && sent.find(m => m.type === "response" && m.request_seq === last.seq);
      const detail = JSON.stringify({ result: result && typeof result === "object" ? { status: result.status, revision: result.revision } : result,
        sent: asked.length - before, response: reply ? { success: reply.success, message: String(reply.message ?? "").slice(0, 200),
          status: reply.body?.status } : null, ...state(session(), sent) });
      return { result, detail };
    },
    dispose: () => listener.dispose()
  };
}

async function checkDebugger(vscode, work) {
  const file = path.join(work, "실제 debug.sal");
  const uri = vscode.Uri.file(file);
  const original = [
    "module editor_debug;",
    "fn twice(n: i32) -> i32 {",
    "    let doubled = n + n;",
    "    doubled",
    "}",
    "fn main() {",
    '    let id = Phi::new("VS-PRIVATE-CANARY");',
    "    let amount: i32 = 1;",
    "    let result = twice(amount);",
    "    let typed = io::read_line();",
    '    assert(text::field(typed, "\\n", 0) == "from-terminal");',
    "    assert(result == 6);",
    "    io::println(result);",
    "    probe(0); probe(1); probe(2); probe(3);",
    "    loop_probe();",
    "}",
    "fn probe(n: i32) {",
    "    io::println(n);",
    "    let Ticket::Queued(saved) = Ticket::Queued(n) else { return; };",
    "    match Ticket::Queued(saved) {",
    "        Ticket::Queued(count) if count == 3 => io::println(count),",
    "        _ => {},",
    "    }",
    "}",
    "enum Ticket { Queued(i32), Idle }",
    "fn loop_probe() {",
    "    var cursor: i32 = 0;",
    "    var ratio: f64[1] = 0.25;",
    "    while let Ticket::Queued(index) = Ticket::Queued(cursor) {",
    "        if index == 3 { break; }",
    "        cursor += 1;",
    "        ratio += 0.25[1];",
    "    }",
    "}"
  ].join("\n");
  fs.writeFileSync(file, original);
  const document = await vscode.workspace.openTextDocument(uri);
  const editor = await vscode.window.showTextDocument(document);
  assert.ok(await editor.edit(edit => edit.replace(
    new vscode.Range(document.positionAt(0), document.positionAt(original.length)), original.replace("= 1;", "= 3;"))));
  assert.ok(document.isDirty);
  const bp = new vscode.SourceBreakpoint(new vscode.Location(uri, new vscode.Position(8, 0)));
  const probeLine = original.split("\n").indexOf("    io::println(n);");
  const counted = new vscode.SourceBreakpoint(new vscode.Location(uri, new vscode.Position(probeLine, 0)), true,
    "n != 0 && 8 / n >= 2", "2");
  const armLine = original.split("\n").findIndex(line => line.includes("Ticket::Queued(count)"));
  const arm = new vscode.SourceBreakpoint(new vscode.Location(uri, new vscode.Position(armLine, 0)), true,
    "if let value = saved { match count { 3 => value == 3, _ => false } } else { false }");
  const loopLine = original.split("\n").findIndex(line => line.includes("cursor += 1"));
  const loop = new vscode.SourceBreakpoint(new vscode.Location(uri, new vscode.Position(loopLine, 0)), true, "index == 1");
  const messages = [];
  let session;
  const tracker = vscode.debug.registerDebugAdapterTrackerFactory("salus", {
    createDebugAdapterTracker(s) {
      session = s;
      return { onDidSendMessage: m => messages.push(m) };
    }
  });
  function stopped() { return messages.filter(msg => msg.event === "stopped"); }
  const stack = async () => (await session.customRequest("stackTrace", { threadId: 1 })).stackFrames;
  let terminal;
  try {
    vscode.debug.addBreakpoints([bp, counted, arm, loop]);
    if (vscode.workspace.workspaceFolders?.length) {
      await vscode.commands.executeCommand("workbench.action.debug.start");
    } else {
      assert.ok(await vscode.commands.executeCommand("salus.debugFile", uri));
    }
    await until("editor source breakpoint", () => stopped().length === 1);
    assert.equal(stopped()[0].body.reason, "breakpoint");
    assert.equal(fs.readFileSync(file, "utf8"), document.getText());
    const [main] = await stack();
    assert.deepEqual([main.name, main.line], ["main", 9]);
    const { scopes } = await session.customRequest("scopes", { frameId: main.id });
    const { variables } = await session.customRequest("variables", { variablesReference: scopes[0].variablesReference });
    const values = Object.fromEntries(variables.map(v => [v.name, v.value]));
    assert.equal(values.amount, "3");
    assert.equal(values.id, "<masked>");
    await session.customRequest("stepIn", {threadId: 1});
    await until("editor step into call", () => stopped().length === 2);
    assert.deepEqual((await stack()).map(f => [f.name, f.line]), [["twice", 3], ["main", 9]]);
    await session.customRequest("stepOut", {threadId: 1});
    await until("editor return to caller", () => stopped().length === 3);
    assert.equal((await stack())[0].line, 10);
    terminal = vscode.window.terminals.find(t => t.name === "Salus Debug - " + path.basename(file));
    assert.ok(terminal);
    terminal.sendText("from-terminal");
    await session.customRequest("continue", {threadId: 1});
    await until("second matching call in the editor", () => stopped().length === 4);
    assert.equal(stopped()[3].body.reason, "breakpoint");
    const [probe] = await stack();
    assert.deepEqual([probe.name, probe.line], ["probe", probeLine + 1]);
    const value = await session.customRequest("evaluate", { expression: "n", frameId: probe.id, context: "watch" });
    assert.equal(value.result, "2");
    await session.customRequest("continue", {threadId: 1});
    await until("selected match arm in the debugger", () => stopped().length === 5);
    const [selected] = await stack();
    assert.deepEqual([selected.name, selected.line], ["probe", armLine + 1]);
    assert.equal((await session.customRequest("evaluate", {expression: "count", frameId: selected.id, context: "watch"})).result, "3");
    assert.equal((await session.customRequest("evaluate", {expression: "saved", frameId: selected.id, context: "watch"})).result, "3");
    await session.customRequest("continue", {threadId: 1});
    await until("second while-let iteration", () => stopped().length === 6);
    const [iteration] = await stack();
    assert.deepEqual([iteration.name, iteration.line], ["loop_probe", loopLine + 1]);
    for (const expression of ["index", "cursor"]) {
      const current = await session.customRequest("evaluate", {expression, frameId: iteration.id, context: "watch"});
      assert.equal(current.result, "1");
    }
    const loopScopes = await session.customRequest("scopes", {frameId: iteration.id});
    const locals = await session.customRequest("variables", {variablesReference: loopScopes.scopes[0].variablesReference});
    const ratio = locals.variables.find(v => v.name === "ratio");
    assert.deepEqual([ratio.type, ratio.value], ["f64[1]", "0.5"]);
    await session.customRequest("continue", {threadId: 1});
    await until("debug session terminated", () => messages.some(m => m.event === "terminated"));
    assert.equal(messages.find(m => m.event === "exited").body.exitCode, 0);
    assert.doesNotMatch(JSON.stringify(messages), /VS-PRIVATE-CANARY|from-terminal/);
  } finally {
    if (session && vscode.debug.activeDebugSession?.id === session.id) await vscode.debug.stopDebugging(session);
    vscode.debug.removeBreakpoints([bp, counted, arm, loop]);
    terminal?.dispose();
    tracker.dispose();
  }
}

// 0 나눗셈 위치와 지역 변수를 디버거 이벤트로 확인한다. 보호된 문자열에 넣은 표식이 이벤트에 섞이면 실패시킨다.
async function checkPanic(vscode, work) {
  const uri = vscode.Uri.file(path.join(work, "실행 오류.sal"));
  fs.writeFileSync(uri.fsPath, [
    "module editor_panic;",
    "fn divide(n: i32) -> i32 {",
    '    let id = Phi::new("EDITOR-PANIC-CANARY");',
    "    7 / n",
    "}",
    "fn main() { io::println(divide(0)); }"
  ].join("\n"));
  await vscode.window.showTextDocument(await vscode.workspace.openTextDocument(uri));
  const messages = [];
  let session;
  const tracker = vscode.debug.registerDebugAdapterTrackerFactory("salus", {
    createDebugAdapterTracker(s) {
      session = s;
      return { onDidSendMessage: m => messages.push(m) };
    }
  });
  try {
    assert.ok(await vscode.debug.startDebugging(vscode.workspace.getWorkspaceFolder(uri), {
      type: "salus", request: "launch", name: "Salus 오류 확인", program: uri.fsPath, stopOnEntry: true
    }));
    await until("editor entry", () => messages.some(m => m.body?.reason === "entry"));
    const init = messages.find(m => m.command === "initialize");
    assert.ok(init.body.exceptionBreakpointFilters.some(f => f.filter === "panic" && !f.default));
    assert.ok((await session.customRequest("setExceptionBreakpoints", { filters: ["panic"] })).breakpoints[0].verified);
    await session.customRequest("continue", {threadId: 1});
    await until("exception in the editor", () => messages.some(m => m.body?.reason === "exception"));
    const info = await session.customRequest("exceptionInfo", {threadId: 1});
    assert.deepEqual([info.exceptionId, info.breakMode], ["E_RUNTIME", "always"]);
    const { stackFrames } = await session.customRequest("stackTrace", {threadId: 1});
    assert.deepEqual(stackFrames.map(f => [f.name, f.line]), [["divide", 4], ["main", 6]]);
    const variable = async expression => (await session.customRequest("evaluate", {
      expression, frameId: stackFrames[0].id, context: "watch"
    })).result;
    assert.equal(await variable("n"), "0");
    assert.equal(await variable("id"), "<masked>");
    await session.customRequest("continue", {threadId: 1});
    await until("panic session terminated", () => messages.some(m => m.event === "terminated"));
    assert.equal(messages.find(m => m.event === "exited").body.exitCode, 1);
    assert.doesNotMatch(JSON.stringify(messages), /EDITOR-PANIC-CANARY/);
  } finally {
    if (session && vscode.debug.activeDebugSession?.id === session.id) await vscode.debug.stopDebugging(session);
    vscode.window.terminals.find(t => t.name === "Salus Debug - " + path.basename(uri.fsPath))?.dispose();
    tracker.dispose();
  }
}

async function checkSchedules(vscode, work) {
  const uri = vscode.Uri.file(path.join(work, "스케줄 경합.sal"));
  const inputName = "고정 입력 $x.txt";
  const input = path.join(work, inputName);
  const gate = '    let text = io::read_line(); assert(text::field(text, "|", 0) == "GO");';
  const source = fs.readFileSync(path.join(repo, "examples/lost_update.sal"), "utf8").replace("    let cell =", gate + "\n    let cell =");
  fs.writeFileSync(uri.fsPath, source);
  fs.writeFileSync(input, "GO|EDITOR-INPUT-CANARY\n");
  await vscode.window.showTextDocument(await vscode.workspace.openTextDocument(uri));
  const folder = vscode.workspace.getWorkspaceFolder(uri);
  const scope = folder ? vscode.ConfigurationTarget.Workspace : vscode.ConfigurationTarget.Global;
  const config = vscode.workspace.getConfiguration("salus.explore", uri);
  const sessions = [];
  const tracker = vscode.debug.registerDebugAdapterTrackerFactory("salus", {
    createDebugAdapterTracker(session) {
      const messages = [];
      sessions.push({session, messages});
      return { onDidSendMessage: message => messages.push(message) };
    }
  });
  let accept;
  try {
    await config.update("inputFile", inputName, scope);
    const pick = vscode.commands.executeCommand("salus.exploreSchedules", uri);
    // 이 격리된 VS Code 창에서 실제 첫 Quick Pick 항목(패닉)을 수락한다.
    accept = setInterval(() => vscode.commands.executeCommand("workbench.action.acceptSelectedQuickOpenItem"), 150);
    await until("exploration result selected in the editor", () => sessions.length === 1);
    clearInterval(accept);
    await pick;
    const {session, messages} = sessions[0];
    await until("reproduced panic", () => messages.some(m => m.body?.reason === "exception"));
    const {stackFrames} = await session.customRequest("stackTrace", {threadId: 1});
    assert.equal(source.split("\n")[stackFrames[0].line - 1].trim(), "assert(count == 2);");
    assert.equal((await session.customRequest("evaluate", {expression: "count", frameId: stackFrames[0].id})).result, "1");
    assert.equal((await session.customRequest("evaluate", {expression: "text", frameId: stackFrames[0].id})).result, "<masked>");
    assert.doesNotMatch(JSON.stringify(messages), /EDITOR-INPUT-CANARY/);
    const schedulePath = session.configuration.schedulePath;
    const scheduleFingerprint = session.configuration.scheduleFingerprint;
    assert.match(schedulePath, /^v1\./);
    assert.match(scheduleFingerprint, /^v1\.[0-9a-f]{64}\.[0-9a-f]{64}$/);
    await session.customRequest("continue", {threadId: 1});
    await until("replayed debug session ended", () => messages.some(m => m.event === "terminated"));
    assert.equal(messages.find(m => m.event === "exited").body.exitCode, 1);
    async function runWitness(runMode, expected) {
      const index = sessions.length;
      assert.ok(await vscode.debug.startDebugging(folder, {
        type: "salus", request: "launch", name: "Salus 스케줄 " + runMode, program: uri.fsPath,
        schedulePath, scheduleInput: inputName, scheduleFingerprint, runMode
      }, {noDebug: true}));
      await until("schedule run " + runMode, () => sessions[index]?.messages.some(m => m.event === "terminated"));
      assert.equal(sessions[index].messages.find(m => m.event === "exited").body.exitCode, expected);
    }
    for (const mode of ["ast", "mir", "native"]) await runWitness(mode, 1);

    async function pickFirst(command) {
      accept = setInterval(() => vscode.commands.executeCommand("workbench.action.acceptSelectedQuickOpenItem"), 150);
      try { await vscode.commands.executeCommand(command, uri); }
      finally { clearInterval(accept); }
    }
    // 기존의 세 항목 결과 목록(panic, 성공 결과, 저장)에서 바로 저장한다.
    const beforeSave = sessions.length;
    const fromList = vscode.commands.executeCommand("salus.exploreSchedules", uri);
    await sleep(400);
    await vscode.commands.executeCommand("workbench.action.quickOpenSelectNext");
    await vscode.commands.executeCommand("workbench.action.quickOpenSelectNext");
    await vscode.commands.executeCommand("workbench.action.acceptSelectedQuickOpenItem");
    accept = setInterval(() => vscode.commands.executeCommand("workbench.action.acceptSelectedQuickOpenItem"), 150);
    try { await fromList; } finally { clearInterval(accept); }
    assert.equal(sessions.length, beforeSave);
    await pickFirst("salus.saveSchedule");
    const index = sessions.length;
    await pickFirst("salus.replaySavedSchedule");
    await until("saved result stopped at its panic", () => sessions[index]?.messages.some(m => m.body?.reason === "exception"));
    const saved = sessions[index].session;
    assert.equal(saved.configuration.scheduleFingerprint, scheduleFingerprint);
    assert.equal(saved.configuration.schedulePath, schedulePath);
    await saved.customRequest("continue", {threadId: 1});
    await until("saved result terminated", () => sessions[index].messages.some(m => m.event === "terminated"));
    // 이 편집은 애플리케이션 동작을 그대로 둔다. 오래된 재실행은 여전히 해당 바이트를 거부해야 한다.
    fs.writeFileSync(input, "GO|OTHER-CANARY\n");
    for (const mode of ["ast", "mir", "native"]) await runWitness(mode, 2);
  } finally {
    fs.writeFileSync(input, "GO|EDITOR-INPUT-CANARY\n");
    clearInterval(accept);
    if (sessions.some(s => s.session.id === vscode.debug.activeDebugSession?.id)) await vscode.debug.stopDebugging();
    await config.update("inputFile", undefined, scope);
    tracker.dispose();
  }
}

// 협상을 모르는 이전 CLI와의 계약이다. 그 CLI의 연결 탐색 보고서(debugger:false)는 새 확장에서도 디버그·저장 항목 없이
// 선택한 경로를 MIR 실행으로 재현한다. 실패가 시작 소스에 있든 가져온 모듈에 있든 디버그 세션을 열지 않고 저장 기록도
// 남기지 않는다. 실제 부모 판 CLI(SALUS_BASELINE_SCHEDULE_COMPILER)가 있으면 그것을, 없으면 같은 문법 거부를 내고 나머지를
// 이 판의 CLI에 넘기는 대역을 쓴다. 이 판의 CLI와의 즉시 디버그·저장·재개는 checkLinkedScheduleDebugger가 확인한다.
async function checkLinkedSchedules(vscode, work, compiler) {
  const dir = path.join(work, "linked schedule");
  fs.mkdirSync(path.join(dir, "lib"), { recursive: true });
  const library = path.join(dir, "lib", "calc.sal");
  fs.writeFileSync(library, "module lib.calc;\nexport fn divide(n: i32) -> i32 {\n    100 / n\n}\n");
  const uri = vscode.Uri.file(path.join(dir, "app.sal"));
  fs.writeFileSync(uri.fsPath, "module app;\nfn main() {}\n");
  const sessions = [];
  const listener = vscode.debug.onDidStartDebugSession(session => sessions.push(session));
  const exits = [];
  const ended = vscode.tasks.onDidEndTaskProcess(event => exits.push(event));
  const quote = text => "'" + text.replace(/'/g, "'\\''") + "'";
  const baseline = process.env.SALUS_BASELINE_SCHEDULE_COMPILER;
  const old = path.join(dir, "salus before linked schedule debugging");
  fs.writeFileSync(old, "#!/bin/sh\n" + (baseline ? "" : "for a in \"$@\"; do if [ \"$a\" = --debug-sources ]; then printf " +
    "\"salus: unknown, incomplete or repeated option '--debug-sources'\\nusage: salus check FILE\\n\" >&2; exit 2; fi; done\n") +
    "exec " + quote(baseline || compiler) + " \"$@\"\n", { mode: 0o755 });
  const folder = Boolean(vscode.workspace.workspaceFolders?.length);
  const target = folder ? vscode.ConfigurationTarget.Workspace : vscode.ConfigurationTarget.Global;
  const tools = vscode.workspace.getConfiguration("salus", uri);
  const prior = folder ? tools.inspect("compilerPath")?.workspaceValue : tools.inspect("compilerPath")?.globalValue;
  let accept;
  try {
    await tools.update("compilerPath", old, target);
    for (const [divisor, origin] of [["0", library], ["1", uri.fsPath]]) {
      const body = origin === library ? "io::println(calc::divide(DIV));" : "let q = calc::divide(DIV); assert(q == 1);";
      fs.writeFileSync(uri.fsPath, "module app;\nimport std.io;\nimport lib.calc;\nfn main() {\n    " +
        body.replace("DIV", divisor) + "\n}\n");
      for (const command of ["salus.exploreSchedules", "salus.saveSchedule"]) {
        const before = exits.length;
        accept = setInterval(() => vscode.commands.executeCommand("workbench.action.acceptSelectedQuickOpenItem"), 150);
        try { await vscode.commands.executeCommand(command, uri); }
        finally { clearInterval(accept); }
        await until("linked schedule replay " + command, () => exits.length > before);
        const finished = exits.at(-1);
        assert.equal(finished.exitCode, 1);
        const args = finished.execution.task.execution.args;
        assert.deepEqual(args.slice(0, 3), ["run", "--engine", "mir"]);
        assert.match(args[args.indexOf("--schedule-path") + 1], /^v1/);
        assert.match(args[args.indexOf("--expect-replay") + 1], /^v1\./);
      }
    }
    assert.equal(sessions.length, 0, "an old CLI keeps the linked schedule explorer on its noDebug replay");
  } finally {
    clearInterval(accept);
    listener.dispose();
    ended.dispose();
    await tools.update("compilerPath", prior, target);
  }
}

// 연결 스케줄 증인의 임시 트리다. 첫 호스트가 만들어 저장하고, 재시작한 호스트가 같은 경로에서 다시 연다.
// witness에는 저장한 경로 토큰과 지문만 남겨 재시작 뒤의 구성과 비교한다.
const LINKED_LEFT_INPUT = "LEFT|LINKED-EXPLORE-CANARY\n";
function linkedScheduleTree(work) {
  const dir = path.join(work, "연결 탐색 ${x} 디버그");
  return { dir, entry: path.join(dir, "src", "app.sal"), input: path.join(dir, "left.txt"),
    project: path.join(dir, "탐색.salproj"), witness: path.join(work, "연결 스케줄 증인.json") };
}

// 이 판의 CLI와 확장: 시작 파일이 .salproj에서 떨어진 src/에 있는 연결 프로그램을 .salproj 편집기에서 탐색한다.
// 명시한 빈 입력에서는 상한(종료 코드 3)에 걸린 탐색이 찾은 반환값 1을 골라 첫 문장에서 멈추고, 계속하면 1을 출력하고
// 끝난다. 외부 입력에서 고른 lib/left.sal 3행의 패닉은 그 모듈 파일에서 멈춘다. 같은 패닉을 저장한 뒤 .salproj에서
// 저장한 스케줄 재현으로 다시 열고, 입력 한 바이트를 바꾸면 저장한 구성은 프로그램 효과 전에 종료 코드 2로 거부한다.
// 저장 항목은 남겨 두고, 재시작한 호스트(checkReopenedLinkedSchedule)가 다시 연 뒤 삭제한다.
async function checkLinkedScheduleDebugger(vscode, work) {
  const { dir, entry, input, project: manifest, witness } = linkedScheduleTree(work);
  fs.mkdirSync(path.join(dir, "src", "lib"), { recursive: true });
  const check = name => `module lib.${name};\nexport fn check(count: i32) {\n    assert(count == 2);\n}\n`;
  fs.writeFileSync(path.join(dir, "src/lib/race.sal"), "module lib.race;\n\nexport fn increment(cell: AtomicI32) {\n" +
    "    let previous = cell.load();\n    cell.store(previous + 1);\n}\n\nexport async fn update(cell: AtomicI32) { increment(cell); }\n");
  fs.writeFileSync(path.join(dir, "src/lib/left.sal"), check("left"));
  fs.writeFileSync(path.join(dir, "src/lib/right.sal"), check("right"));
  fs.writeFileSync(entry, "module app;\nimport std.io;\nimport lib.race;\nimport lib.left;\nimport lib.right;\n\n" +
    "export async fn main() -> i32 {\n    let gate = text::field(io::read_line(), \"|\", 0);\n    let cell = AtomicI32::new(0);\n" +
    "    task::scope(async |s| {\n        s.spawn(race::update(cell));\n        s.spawn(race::update(cell));\n    }).await;\n" +
    "    let count = cell.load();\n    if gate == \"LEFT\" { left::check(count); }\n    if gate == \"RIGHT\" { right::check(count); }\n" +
    "    io::println(count);\n    count\n}\n");
  const project = vscode.Uri.file(manifest);
  fs.writeFileSync(project.fsPath, 'entry "src/app.sal";\n');
  const relative = name => path.relative(vscode.workspace.workspaceFolders?.[0]?.uri.fsPath || path.dirname(entry), path.join(dir, name));
  fs.writeFileSync(path.join(dir, "empty.txt"), "");
  fs.writeFileSync(input, LINKED_LEFT_INPUT);
  await vscode.window.showTextDocument(await vscode.workspace.openTextDocument(project));
  const scope = vscode.workspace.workspaceFolders?.length ? vscode.ConfigurationTarget.Workspace : vscode.ConfigurationTarget.Global;
  const config = vscode.workspace.getConfiguration("salus.explore", vscode.Uri.file(entry));
  const sessions = [];
  const tracker = vscode.debug.registerDebugAdapterTrackerFactory("salus", {
    createDebugAdapterTracker(session) {
      const messages = [];
      sessions.push({ session, messages });
      return { onDidSendMessage: m => messages.push(m) };
    }
  });
  const seen = (index, match) => sessions[index]?.messages.some(match);
  const stoppedOn = (index, reason) => until("linked schedule stopped on " + reason, () =>
    seen(index, m => m.event === "stopped" && m.body.reason === reason));
  async function finished(index) {
    await until("linked schedule session end", () => seen(index, m => m.event === "terminated"));
    return sessions[index].messages.find(m => m.event === "exited")?.body.exitCode;
  }
  let accept;
  async function pickFirst(command) {
    accept = setInterval(() => vscode.commands.executeCommand("workbench.action.acceptSelectedQuickOpenItem"), 150);
    try { await vscode.commands.executeCommand(command, project); }
    finally { clearInterval(accept); }
  }
  try {
    // 정상 결과: 상한에 걸린 탐색의 첫 항목(반환값 1)이 진입점에서 멈추고 계속하면 그 결과로 끝난다.
    await config.update("inputFile", relative("empty.txt"), scope);
    let index = sessions.length;
    await pickFirst("salus.exploreSchedules");
    await stoppedOn(index, "entry");
    let { session } = sessions[index];
    assert.equal(session.configuration.program, entry);
    assert.equal(session.configuration.stopOnEntry, true);
    assert.match(session.configuration.name, /- return 1$/);
    await session.customRequest("continue", { threadId: 1 });
    assert.equal(await finished(index), 0);
    // 외부 입력의 모듈 패닉: 패닉한 실제 모듈 파일에서 멈추고 입력 원문은 디버거 메시지에 나가지 않는다.
    await config.update("inputFile", relative("left.txt"), scope);
    index = sessions.length;
    await pickFirst("salus.exploreSchedules");
    await stoppedOn(index, "exception");
    ({ session } = sessions[index]);
    const [frame] = (await session.customRequest("stackTrace", { threadId: 1 })).stackFrames;
    assert.deepEqual([frame.name, frame.source.path, frame.line], ["lib.left::check", path.join(dir, "src/lib/left.sal"), 3]);
    assert.equal((await session.customRequest("evaluate", { expression: "count", frameId: frame.id })).result, "1");
    await assert.rejects(session.customRequest("salus/reload"));
    await session.customRequest("continue", { threadId: 1 });
    assert.equal(await finished(index), 1);
    assert.doesNotMatch(JSON.stringify(sessions[index].messages), /LINKED-EXPLORE-CANARY/);
    const pinned = session.configuration;
    // 저장은 실행 없이 같은 증인을 남기고, .salproj에서 저장한 스케줄 재현으로 다시 연다.
    index = sessions.length;
    await pickFirst("salus.saveSchedule");
    await sleep(300);
    assert.equal(sessions.length, index, "saving does not start a session");
    await pickFirst("salus.replaySavedSchedule");
    await stoppedOn(index, "exception");
    ({ session } = sessions[index]);
    assert.match(session.configuration.name, /- panic left\.sal line 3/);
    assert.deepEqual([session.configuration.schedulePath, session.configuration.scheduleFingerprint],
      [pinned.schedulePath, pinned.scheduleFingerprint]);
    await session.customRequest("continue", { threadId: 1 });
    assert.equal(await finished(index), 1);
    // 재시작한 호스트가 같은 저장 항목을 다시 여는지 비교할 경로 토큰과 지문만 남긴다.
    fs.writeFileSync(witness, JSON.stringify({ schedulePath: pinned.schedulePath, scheduleFingerprint: pinned.scheduleFingerprint }));
    // 입력의 한 바이트를 바꾸면 저장한 구성은 효과 전에 거부한다. 디버거 경로의 같은 거부는 모달 대화 상자를 열므로
    // 명시적 noDebug로 확인하고, 그 launch 실패는 Node 어댑터 시험이 확인한다.
    fs.writeFileSync(input, "LEFT|LINKED-EXPLORE-CANARX\n");
    index = sessions.length;
    assert.ok(await vscode.debug.startDebugging(vscode.workspace.getWorkspaceFolder(project), session.configuration, { noDebug: true }));
    assert.equal(await finished(index), 2);
  } finally {
    clearInterval(accept);
    fs.writeFileSync(input, LINKED_LEFT_INPUT);
    if (sessions.some(s => s.session.id === vscode.debug.activeDebugSession?.id)) await vscode.debug.stopDebugging();
    await config.update("inputFile", undefined, scope);
    tracker.dispose();
  }
}

// 로컬 모듈을 연결한 프로그램을 실제 편집기에서 디버그한다. 시작 파일이 .salproj 옆이 아닌 하위 디렉터리에 있고,
// 두 모듈의 같은 5행 5열(같은 지역 이름 n)에 파일마다 다른 조건 중단점을 건다. 사용자가 고른 .salproj에서
// salus.debugFile을 실행하고, 멈춘 위치·편집기에 열린 문서·스냅숏 원문이 모두 실제 파일을 가리키는지 확인한다.
async function checkLinkedDebugger(vscode, work) {
  const dir = path.join(work, "연결 디버그");
  const src = path.join(dir, "src");
  fs.mkdirSync(path.join(src, "ward"), { recursive: true });
  fs.mkdirSync(path.join(src, "care"), { recursive: true });
  for (const name of ["app.sal", "ward/left.sal", "ward/right.sal", "care/res.sal"])
    fs.copyFileSync(path.join(repo, "review/g2-coverage/linked", name), path.join(src, name));
  // 공유 fixture의 main은 마지막 호출 right::twice(3)를 꼬리 식으로 끝내므로 step out 뒤에 멈출 호출자 문장이 없다.
  // 이 임시 트리에서만 결과를 지역 변수에 담고 다음 12행에서 돌려주게 바꿔, 호출자로 돌아온 실제 정지를 확인한다.
  const entryText = fs.readFileSync(path.join(src, "app.sal"), "utf8");
  const tail = "    twice(1) + left::twice(2) + right::twice(3)\n";
  assert.ok(entryText.includes(tail), "the shared linked fixture ends main with its tail call on line 11");
  fs.writeFileSync(path.join(src, "app.sal"),
    entryText.replace(tail, "    let result = twice(1) + left::twice(2) + right::twice(3);\n    result\n"));
  const project = vscode.Uri.file(path.join(dir, "연결.salproj"));
  fs.writeFileSync(project.fsPath, 'entry "src/app.sal";\n');
  const left = vscode.Uri.file(path.join(src, "ward/left.sal"));
  const right = vscode.Uri.file(path.join(src, "ward/right.sal"));
  const app = path.join(src, "app.sal");
  const original = fs.readFileSync(right.fsPath, "utf8");
  const at = (uri, line, condition) =>
    new vscode.SourceBreakpoint(new vscode.Location(uri, new vscode.Position(line - 1, 0)), true, condition);
  const breakpoints = [at(left, 5, "n == 3"), at(right, 5, "n == 3")];
  const messages = [];
  let session;
  const tracker = vscode.debug.registerDebugAdapterTrackerFactory("salus", {
    createDebugAdapterTracker(s) {
      session = s;
      return { onDidSendMessage: m => messages.push(m) };
    }
  });
  const stopped = () => messages.filter(m => m.event === "stopped");
  const stack = async () => (await session.customRequest("stackTrace", { threadId: 1 })).stackFrames;
  const shown = () => vscode.window.activeTextEditor?.document.uri.fsPath;
  try {
    vscode.debug.addBreakpoints(breakpoints);
    await vscode.window.showTextDocument(await vscode.workspace.openTextDocument(project));
    assert.ok(await vscode.commands.executeCommand("salus.debugFile", project));
    await until("linked breakpoint in the right module", () => stopped().length === 1);
    assert.equal(session.configuration.program, app);
    const [twice, main] = await stack();
    assert.deepEqual([twice.name, twice.source.path, twice.line, twice.column], ["ward.right::twice", right.fsPath, 5, 5]);
    assert.deepEqual([main.name, main.source.path, main.line], ["main", app, 11]);
    assert.equal((await session.customRequest("evaluate", { expression: "n", frameId: twice.id, context: "watch" })).result, "3");
    // VS Code가 멈춘 위치로 연 문서도 실제 오른쪽 모듈 파일이다.
    await until("stopped module revealed in the editor", () => shown() === right.fsPath);
    // 멈춘 동안 저장한 편집은 실행 중인 원문을 바꾸지 않는다. 함수 본문 적용은 새 판으로 적용하고, 멈춘 프레임은 옛 원문이다.
    fs.writeFileSync(right.fsPath, original.replace("n + n", "n * n"));
    const [stale] = await stack();
    assert.ok(stale.source.sourceReference);
    const snapshot = await vscode.workspace.openTextDocument(vscode.debug.asDebugSourceUri(stale.source, session));
    assert.equal(snapshot.getText(), original);
    const change = await vscode.commands.executeCommand("salus.reloadFunctions");
    assert.deepEqual([change?.status, change?.revision], ["applied", 2]);
    assert.equal((await stack())[0].source.sourceReference, stale.source.sourceReference);
    await session.customRequest("stepOut", { threadId: 1 });
    await until("returned to the entry source", () => stopped().length === 2);
    assert.equal(stopped()[1].body.reason, "step");
    const [caller] = await stack();
    assert.deepEqual([caller.name, caller.source.path, caller.line], ["main", app, 12]);
    assert.equal(caller.source.sourceReference, undefined);
    await until("entry source revealed in the editor", () => shown() === app);
    await session.customRequest("continue", { threadId: 1 });
    await until("linked debug session terminated", () => messages.some(m => m.event === "terminated"));
    assert.equal(messages.find(m => m.event === "exited").body.exitCode, 0);
    // 왼쪽 모듈의 같은 줄(n == 2)에서는 멈추지 않았다.
    assert.equal(stopped().length, 2);
    const left5 = messages.filter(m => m.event === "breakpoint" && m.body.breakpoint.line === 5).map(m => m.body.breakpoint);
    assert.ok(left5.length >= 2 && left5.slice(-2).every(b => b.verified), JSON.stringify(left5));
  } finally {
    fs.writeFileSync(right.fsPath, original);
    if (session && vscode.debug.activeDebugSession?.id === session.id) await vscode.debug.stopDebugging(session);
    vscode.debug.removeBreakpoints(breakpoints);
    vscode.window.terminals.find(t => t.name === "Salus Debug - app.sal")?.dispose();
    tracker.dispose();
  }
}

async function pinProjectProfile(vscode, uri) {
  const choice = vscode.commands.executeCommand("salus.addLaunchConfiguration", uri);
  const accept = setInterval(() => vscode.commands.executeCommand("workbench.action.acceptSelectedQuickOpenItem"), 150);
  try { return await choice; }
  finally { clearInterval(accept); }
}

// 따옴표·$·한글이 섞인 파일명으로 .salus-build 출력 경로와 인자 인용을 검증한다.
async function checkRunProfiles(vscode, work, compiler) {
  const name = "실행 'profile $x'.sal";
  const file = path.join(work, name);
  const output = path.join(work, ".salus-build", path.parse(name).name);
  const uri = vscode.Uri.file(file);
  const folder = vscode.workspace.getWorkspaceFolder(uri);
  const config = vscode.workspace.getConfiguration("salus.run", uri);
  const target = folder ? vscode.ConfigurationTarget.Workspace : vscode.ConfigurationTarget.Global;
  fs.writeFileSync(file, "module profiles; fn main() { assert(false); }\n");
  const doc = await vscode.workspace.openTextDocument(uri);
  const edit = async text => {
    const editor = await vscode.window.showTextDocument(doc);
    assert.ok(await editor.edit(e => e.replace(new vscode.Range(doc.positionAt(0), doc.positionAt(doc.getText().length)), text)));
  };
  const valid = 'module profiles; fn main() { io::println("프로필 실행"); }\n';
  const sessions = [], tasks = [];
  const bp = new vscode.SourceBreakpoint(new vscode.Location(uri, new vscode.Position(0, 0)));
  const tracker = vscode.debug.registerDebugAdapterTrackerFactory("salus", {
    createDebugAdapterTracker(session) {
      const messages = [];
      sessions.push({ session, messages });
      return { onDidSendMessage: message => messages.push(message) };
    }
  });
  const listener = vscode.tasks.onDidEndTaskProcess(({ execution, exitCode }) => {
    const { process, args } = execution.task.execution;
    tasks.push({ process, args, code: exitCode });
  });
  const defaultRun = () => vscode.commands.executeCommand("workbench.action.debug.run");
  const profile = { type: "salus", request: "launch", name: "Salus 고정 파일", program: file, runMode: "native", stopOnEntry: true };
  const nativeRun = () => vscode.debug.startDebugging(folder, folder ? profile.name : profile, { noDebug: true });
  async function exercise(start, code, during) {
    const firstTask = tasks.length, next = sessions.length;
    await start();
    await until("ordinary launch", () => sessions.length > next);
    const { session, messages } = sessions[next];
    if (during) await during(session);
    await until("ordinary session exit", () => messages.some(m => m.event === "terminated"));
    assert.deepEqual(messages.filter(m => m.event === "exited").map(m => m.body.exitCode), [code],
      JSON.stringify({config: session.configuration, tasks: tasks.slice(firstTask)}));
    assert.equal(messages.filter(m => m.event === "terminated").length, 1);
    assert.ok(!messages.some(m => m.event === "stopped"));
    return tasks.slice(firstTask);
  }
  const build = { process: compiler, args: ["build", "-o", output, file], code: 0 };
  const native = { process: output, args: [], code: 0 };
  try {
    vscode.debug.addBreakpoints([bp]);
    await edit(valid);
    await config.update("engine", undefined, target);
    assert.deepEqual(await exercise(defaultRun, 0), [{ process: compiler, args: ["run", file], code: 0 }]);
    assert.equal(fs.readFileSync(file, "utf8"), valid);
    await vscode.window.showTextDocument(doc);
    await config.update("engine", "mir", target);
    assert.deepEqual(await exercise(defaultRun, 0), [{ process: compiler, args: ["run", "--engine", "mir", file], code: 0 }]);

    if (folder) {
      const launch = { ...profile, program: "${workspaceFolder}/" + name };
      const launchUri = vscode.Uri.joinPath(folder.uri, ".vscode", "launch.json");
      const pinned = vscode.Uri.joinPath(folder.uri, "고정 ${file}.sal");
      fs.writeFileSync(pinned.fsPath, 'module pin; fn main() { io::println("pinned"); }');
      const exe = path.join(work, ".salus-build", "고정 ${file}");
      const observer = path.join(work, "project compiler"), log = observer + ".jsonl";
      fs.writeFileSync(observer, "#!/usr/bin/env node\nconst args=process.argv.slice(2);\n" +
        "if (['run','build'].includes(args[0])) require('node:fs').appendFileSync(" + JSON.stringify(log) +
        ", JSON.stringify(args)+'\\n');\nprocess.exit(require('node:child_process').spawnSync(" + JSON.stringify(compiler) +
        ",args,{stdio:'inherit'}).status ?? 2);", {mode: 0o755});
      const tools = vscode.workspace.getConfiguration("salus", uri);
      const previousCompiler = tools.inspect("compilerPath").workspaceValue;
      await tools.update("compilerPath", observer, target);
      for (const mode of ["ast", "mir", "native"]) {
        await config.update("engine", mode, target);
        await vscode.window.showTextDocument(await vscode.workspace.openTextDocument(pinned));
        const added = await pinProjectProfile(vscode, pinned);
        assert.equal(added?.status, mode === "mir" ? "pending" : "saved");
        const launchDoc = await vscode.workspace.openTextDocument(launchUri);
        if (mode === "mir") {
          assert.ok(launchDoc.isDirty);
          assert.doesNotMatch(fs.readFileSync(launchUri.fsPath, "utf8"), /사용자가 편집 중인 설명/);
          assert.match(launchDoc.getText(), /사용자가 편집 중인 설명/);
          assert.ok(await launchDoc.save());
        }
        await until("pinned configuration in launch.json", () => vscode.workspace.getConfiguration("launch", pinned)
          .get("configurations", []).some(c => c.name === added.name));
        const saved = fs.readFileSync(launchUri.fsPath, "utf8");
        assert.equal((await pinProjectProfile(vscode, pinned))?.status, "exists");
        assert.equal(fs.readFileSync(launchUri.fsPath, "utf8"), saved);
        await vscode.window.showTextDocument(doc);
        const runPinned = () => vscode.debug.startDebugging(folder, added.name, {noDebug: true});
        const args = ["run", ...(mode === "mir" ? ["--engine", "mir"] : []), pinned.fsPath];
        const finished = await exercise(runPinned, 0);
        assert.deepEqual(finished.map(t => t.code), mode === "native" ? [0, 0] : [0]);
        assert.deepEqual(JSON.parse(fs.readFileSync(log, "utf8").trimEnd().split("\n").at(-1)),
          mode === "native" ? ["build", "-o", exe, pinned.fsPath] : args);
        if (mode === "native") assert.equal(execFileSync(exe, {encoding: "utf8"}), "pinned\n");
        if (mode === "ast") {
          const editor = await vscode.window.showTextDocument(launchDoc);
          const offset = launchDoc.getText().indexOf("[") + 1;
          assert.ok(offset > 0);
          assert.ok(await editor.edit(edit => edit.insert(launchDoc.positionAt(offset),
            '\n    // 사용자가 편집 중인 설명\n    ' + JSON.stringify(launch) + ',')));
        }
      }
      await tools.update("compilerPath", previousCompiler, target);
      assert.match(fs.readFileSync(launchUri.fsPath, "utf8"), /사용자가 편집 중인 설명/);
      await config.update("engine", "mir", target);
      await until("named launch configuration", () => vscode.workspace.getConfiguration("launch", uri)
        .get("configurations", []).some(c => c.name === profile.name));
      await vscode.window.showTextDocument(await vscode.workspace.openTextDocument(vscode.Uri.file(path.join(work, "case.sal"))));
    }
    assert.deepEqual(await exercise(nativeRun, 0), [build, native]);
    assert.equal(execFileSync(output, { encoding: "utf8" }), "프로필 실행\n");

    const next = sessions.length, beforeDebug = tasks.length;
    assert.ok(await vscode.debug.startDebugging(folder, folder ? profile.name : profile));
    await until("MIR stop in the same launch profile", () => sessions[next]?.messages.some(m => m.event === "stopped"));
    const debug = sessions[next].session;
    const { stackFrames } = await debug.customRequest("stackTrace", { threadId: 1 });
    assert.equal(fs.realpathSync(stackFrames[0].source.path), fs.realpathSync(file));
    assert.equal(stackFrames[0].line, 1);
    await debug.customRequest("continue", { threadId: 1 });
    await until("MIR debug session exit", () => sessions[next].messages.some(m => m.event === "terminated"));
    assert.equal(tasks.length, beforeDebug);

    await edit("module profiles; fn main() { let value = unknown; }");
    assert.deepEqual(await exercise(nativeRun, 1), [{ ...build, code: 1 }]);
    assert.equal(execFileSync(output, { encoding: "utf8" }), "프로필 실행\n");

    await edit("module profiles; fn main() { let line = io::read_line(); }");
    const cancelled = await exercise(nativeRun, 130, async session => {
      await until("interactive native task", () => vscode.tasks.taskExecutions.some(e => e.task.execution.process === output));
      await vscode.debug.stopDebugging(session);
    });
    assert.deepEqual(cancelled.map(t => t.process), [compiler, output]);
    await edit(valid);
    assert.deepEqual(await exercise(nativeRun, 0), [build, native]);
  } finally {
    vscode.debug.removeBreakpoints([bp]);
    listener.dispose();
    tracker.dispose();
  }
}

async function checkEnumEditing(vscode, work) {
  const uri = vscode.Uri.file(path.join(work, "열거형.sal"));
  const source = fs.readFileSync(path.join(repo, "examples/enum.sal"), "utf8");
  fs.writeFileSync(uri.fsPath, source);
  const doc = await vscode.workspace.openTextDocument(uri);
  const editor = await vscode.window.showTextDocument(doc);
  const position = (needle, delta = 0) => doc.positionAt(source.indexOf(needle) + delta);
  await until("enum variant definition", async () => {
    const defs = await vscode.commands.executeCommand("vscode.executeDefinitionProvider", uri, position("Job::Queued(3)", 5));
    return defs?.some(d => d.range.start.isEqual(position("Queued(i32)")));
  });
  const symbols = await vscode.commands.executeCommand("vscode.executeDocumentSymbolProvider", uri);
  const job = symbols.find(s => s.name === "Job" && s.kind === vscode.SymbolKind.Enum);
  assert.ok(job?.children.find(s => s.name === "Held" && s.kind === vscode.SymbolKind.EnumMember)
    ?.children.some(s => s.name === "count" && s.kind === vscode.SymbolKind.Field));
  const binding = position('f"queued {count}"', 10);
  const defs = await vscode.commands.executeCommand("vscode.executeDefinitionProvider", uri, binding);
  assert.ok(defs.some(d => d.range.start.isEqual(position('count) => f"queued'))));
  const hover = await vscode.commands.executeCommand("vscode.executeHoverProvider", uri, binding);
  assert.ok(hover.some(h => h.contents.some(c => /\bcount\b.*\bi32\b/.test(typeof c === "string" ? c : c.value))),
    JSON.stringify(hover));
  const arm = doc.lineAt(position('Job::Held { count, .. } => f"held').line);
  await editor.edit(edit => edit.delete(arm.rangeIncludingLineBreak));
  await until("missing enum variant in unsaved buffer", () =>
    vscode.languages.getDiagnostics(uri).some(d => d.code === "E_MATCH" && d.message.includes("Job::Held")));
  assert.equal(fs.readFileSync(uri.fsPath, "utf8"), source);
  await editor.edit(edit => edit.insert(arm.range.start, arm.text + "\n"));
  await doc.save();
}

// 저장하지 않은 let-else 본문을 바꿔 제어가 끝까지 흘러갔을 때의 진단을 본다. 디스크의 원본과 편집 버퍼를 구별하는 시험이다.
async function checkPatternBindings(vscode, work) {
  const uri = vscode.Uri.file(path.join(work, "패턴 바인딩.sal"));
  const source = fs.readFileSync(path.join(repo, "examples/pattern_bindings.sal"), "utf8");
  fs.writeFileSync(uri.fsPath, source);
  const doc = await vscode.workspace.openTextDocument(uri);
  const editor = await vscode.window.showTextDocument(doc);
  const start = doc.positionAt(source.indexOf("return \"idle\";"));
  const word = new vscode.Range(start, start.translate(0, "return ".length));
  const use = doc.positionAt(source.indexOf("= count {") + 2);
  const decl = doc.positionAt(source.indexOf("Queued(count)") + "Queued(".length);
  await until("let-else binder definition in the next statement", async () =>
    (await vscode.commands.executeCommand("vscode.executeDefinitionProvider", uri, use))?.some(d => d.range.start.isEqual(decl)));
  await editor.edit(edit => edit.delete(word));
  const diagnostics = () => vscode.languages.getDiagnostics(uri).filter(d => d.code === "E_MATCH");
  await until("fallthrough from an unsaved let-else", () => diagnostics().some(d => d.message.includes("must exit")));
  assert.equal(fs.readFileSync(uri.fsPath, "utf8"), source);
  await editor.edit(edit => edit.insert(start, "return "));
  await until("restored let-else", () => diagnostics().length === 0);
  assert.equal(doc.getText(), source);
  await doc.save();
}

async function checkMutableEditing(vscode, work) {
  const uri = vscode.Uri.file(path.join(work, "묶음 처리 시간.sal"));
  const source = fs.readFileSync(path.join(repo, "examples/batch_latency.sal"), "utf8");
  fs.writeFileSync(uri.fsPath, source);
  const doc = await vscode.workspace.openTextDocument(uri);
  const editor = await vscode.window.showTextDocument(doc);
  const assignment = doc.positionAt(source.indexOf("slow += 1"));
  const declaration = doc.positionAt(source.indexOf("var slow") + "var ".length);
  await until("definition of reassigned var", async () =>
    (await vscode.commands.executeCommand("vscode.executeDefinitionProvider", uri, assignment))
      ?.some(d => d.range.start.isEqual(declaration)));
  const hover = await vscode.commands.executeCommand("vscode.executeHoverProvider", uri, assignment);
  const details = hover.flatMap(h => h.contents.map(c => typeof c === "string" ? c : c.value));
  assert.ok(details.some(d => /\bvar\b.*\bslow\b.*\bi32\b/.test(d)), JSON.stringify(details));
  const keyword = new vscode.Range(declaration.translate(0, -4), declaration.translate(0, -1));
  await editor.edit(edit => edit.replace(keyword, "let"));
  await until("unsaved assignment to an immutable binding", () => vscode.languages.getDiagnostics(uri).some(d =>
    d.code === "E_TYPE" && d.range.start.isEqual(assignment) && d.message.includes("slow")));
  assert.equal(fs.readFileSync(uri.fsPath, "utf8"), source);
  await editor.edit(edit => edit.replace(keyword, "var"));
  await until("restored mutable declaration", () => !vscode.languages.getDiagnostics(uri).some(d => d.code === "E_TYPE"));
  await doc.save();
}

async function checkLoopEditing(vscode, work) {
  const uri = vscode.Uri.file(path.join(work, "응답 반복.sal"));
  const source = fs.readFileSync(path.join(repo, "examples/loops.sal"), "utf8");
  fs.writeFileSync(uri.fsPath, source);
  const doc = await vscode.workspace.openTextDocument(uri);
  const editor = await vscode.window.showTextDocument(doc);
  const use = doc.positionAt(source.indexOf("match code") + "match ".length);
  const binder = "while let Record::Line(";
  const decl = doc.positionAt(source.indexOf(binder) + binder.length);
  await until("while-let definition inside the loop", async () =>
    (await vscode.commands.executeCommand("vscode.executeDefinitionProvider", uri, use))?.some(d => d.range.start.isEqual(decl)));
  const head = "    while let Record::Line(code) = read_record() {";
  const start = doc.positionAt(source.indexOf(head));
  const modified = "    let record = read_record();\n    while let Record::Line(code) = record {";
  await editor.edit(edit => edit.replace(doc.lineAt(start.line).range, modified));
  await until("unsaved move on loop back edge", () => vscode.languages.getDiagnostics(uri).some(d =>
    d.code === "E_MOVE" && d.range.start.line === start.line + 1 && d.message.includes("record")));
  assert.equal(fs.readFileSync(uri.fsPath, "utf8"), source);
  await editor.edit(edit => edit.replace(new vscode.Range(start, doc.lineAt(start.line + 1).range.end), head));
  await until("restored loop producer", () => !vscode.languages.getDiagnostics(uri).some(d => d.code === "E_MOVE"));
  assert.equal(doc.getText(), source);
  await doc.save();
}

async function checkNavigation(vscode, work) {
  const uri = vscode.Uri.file(path.join(work, "언어 서버 $ module.sal"));
  const original = "module nav; struct Dose { mg: f64[mg]; }\n" +
    "fn read(d: Dose) -> f64[mg] { let amount = d.mg; /* 한😀 */ amount }\n";
  fs.writeFileSync(uri.fsPath, original);
  const doc = await vscode.workspace.openTextDocument(uri);
  const editor = await vscode.window.showTextDocument(doc);
  const config = vscode.workspace.getConfiguration("salus.lint", uri);
  const target = vscode.workspace.workspaceFolders?.length ? vscode.ConfigurationTarget.Workspace : vscode.ConfigurationTarget.Global;
  const has = code => vscode.languages.getDiagnostics(uri).some(d => d.source === "Salus" && d.code === code);
  const point = word => doc.positionAt(doc.getText().lastIndexOf(word));
  const query = (name, word) => vscode.commands.executeCommand("vscode.execute" + name + "Provider", uri, point(word));
  try {
    await until("missing main in program lint mode", () => has("E_NAME"));
    await config.update("requireMain", false, target);
    await until("library checked without main", () => !has("E_NAME"));
    const previous = doc.positionAt(original.indexOf("amount ="));
    await until("definition from the language server", async () => (await query("Definition", "amount"))
      ?.some(d => d.uri?.toString() === uri.toString() && d.range.start.isEqual(previous)));
    const outline = await vscode.commands.executeCommand("vscode.executeDocumentSymbolProvider", uri);
    assert.ok(outline.some(s => s.name === "Dose" && s.children.some(member => member.name === "mg")));
    assert.ok(outline.some(s => s.name === "read"));
    const refs = await query("Reference", "amount");
    assert.deepEqual(refs.map(x => x.range.start.character).sort((a, b) => a - b),
      [previous.character, point("amount").character]);
    const updated = original.replaceAll("amount", "unsaved_value");
    await editor.edit(edit => edit.replace(new vscode.Range(doc.positionAt(0), doc.positionAt(original.length)), updated));
    const hover = await query("Hover", "unsaved_value");
    assert.ok(hover.some(h => h.contents.some(part => /f64.*mg/.test(typeof part === "string" ? part : part.value))));
    const [def] = await query("Definition", "unsaved_value");
    assert.ok(def.range.start.isEqual(doc.positionAt(updated.indexOf("unsaved_value ="))));
    assert.equal(fs.readFileSync(uri.fsPath, "utf8"), original);
    const edits = await vscode.commands.executeCommand("vscode.executeFormatDocumentProvider", uri,
      { tabSize: 2, insertSpaces: true });
    let preview = updated;
    for (const { range, newText } of edits.sort((a, b) => b.range.start.compareTo(a.range.start)))
      preview = preview.slice(0, doc.offsetAt(range.start)) + newText + preview.slice(doc.offsetAt(range.end));
    assert.match(preview, /struct Dose \{\n  mg: f64\[mg\];/);
    await vscode.window.showTextDocument(doc, { preserveFocus: false });
    await vscode.commands.executeCommand("workbench.action.focusActiveEditorGroup");
    await vscode.commands.executeCommand("editor.action.formatDocument");
    await until("Format Document formatted the unsaved buffer", () => /struct Dose \{\n\s+mg:/.test(doc.getText()));
    assert.equal(fs.readFileSync(uri.fsPath, "utf8"), original);
    const editorConfig = vscode.workspace.getConfiguration("editor", doc);
    try {
      await editorConfig.update("formatOnSave", true, target, true);
      const compact = 'module nav;fn run(){let x="한 😀";}';
      await editor.edit(edit => edit.replace(new vscode.Range(doc.positionAt(0), doc.positionAt(doc.getText().length)), compact));
      assert.ok(await doc.save());
      assert.match(fs.readFileSync(uri.fsPath, "utf8"), /fn run\(\) \{\n[ \t]+let x = "한 😀";\n\}/);
    } finally {
      await editorConfig.update("formatOnSave", undefined, target, true);
    }
  } finally {
    await config.update("requireMain", undefined, target);
  }
}

async function checkImportedDefinitions(vscode, work) {
  const directory = path.join(work, "정의 # 100%");
  fs.mkdirSync(path.join(directory, "ward"), { recursive: true });
  const origin = vscode.Uri.file(path.join(directory, "source.sal"));
  const target = vscode.Uri.file(path.join(directory, "ward", "rate.sal"));
  const library = "module ward.rate; /* 😀 */ export fn get() -> Dose { Dose { value: 6 } }\r\n" +
    "export struct Dose { /* 😀 */ export value: i32; }\r\n";
  const source = "module client; import ward.rate as clinic;\n" +
    "fn main() { let d: clinic::Dose = clinic::get(); io::println(d.value); }\n";
  fs.writeFileSync(origin.fsPath, source);
  fs.writeFileSync(target.fsPath, "\ufeff" + library);
  const main = await vscode.workspace.openTextDocument(origin);
  await vscode.window.showTextDocument(main);
  const query = word => vscode.commands.executeCommand("vscode.executeDefinitionProvider", origin,
    main.positionAt(source.indexOf(word)));
  const matches = (definitions, row, name) => definitions?.some(item => item.uri?.toString() === target.toString() &&
    item.range.start.isEqual(new vscode.Position(row, library.split("\r\n")[row].indexOf(name))) &&
    item.range.end.character === item.range.start.character + name.length);
  await until("imported function definition", async () => matches(await query("get"), 0, "get"));
  assert.ok(matches(await query("Dose"), 1, "Dose"));
  assert.ok(matches(await query("value"), 1, "value"));
  const doc = await vscode.workspace.openTextDocument(target);
  const editor = await vscode.window.showTextDocument(doc);
  assert.ok(await editor.edit(edit => edit.insert(new vscode.Position(0, 0), "/* unsaved shift */\n")));
  await until("stale imported definition suppressed", async () => (await query("get"))?.length === 0);
  assert.equal(fs.readFileSync(target.fsPath, "utf8"), "\ufeff" + library);
  assert.ok(await editor.edit(edit => edit.delete(doc.lineAt(0).rangeIncludingLineBreak)));
  await until("definition restored after undoing the target edit", async () => matches(await query("get"), 0, "get"));
}

// 래퍼 스크립트가 test 호출 인자를 JSONL로 기록한다. 입력 파일 설정이 실제로 전달되는지 확인한다.
async function checkTests(vscode, work, compiler) {
  const file = path.join(work, "검사 모음.sal"), uri = vscode.Uri.file(file);
  const original = 'module suite;\n#[test] #[verifies("CASE-A")]\nfn first() { assert(false); }\n#[verifies("CASE-B")] #[test]\n' +
    'fn second() { let line = io::read_line(); assert(line == "fixture\\n"); }\n';
  fs.writeFileSync(file, original);
  const doc = await vscode.workspace.openTextDocument(uri);
  const editor = await vscode.window.showTextDocument(doc);
  const config = vscode.workspace.getConfiguration("salus", uri);
  const target = vscode.workspace.workspaceFolders?.length ? vscode.ConfigurationTarget.Workspace : vscode.ConfigurationTarget.Global;
  const wrapper = path.join(work, "observer for test explorer"), log = wrapper + ".jsonl";
  fs.writeFileSync(wrapper, "#!/usr/bin/env node\nconst args = process.argv.slice(2);\n" +
    "if (args[0] === 'test') require('node:fs').appendFileSync(" + JSON.stringify(log) + ", JSON.stringify(args)+'\\n');\n" +
    "process.exit(require('node:child_process').spawnSync(" + JSON.stringify(compiler) + ", args, {stdio:'inherit'}).status ?? 2);\n",
    {mode: 0o755});
  const calls = () => fs.existsSync(log) ? fs.readFileSync(log, "utf8").trim().split("\n").map(s => JSON.parse(s)) : [];
  try {
    fs.writeFileSync(path.join(work, "suite input.txt"), "fixture\n");
    await config.update("test.inputFile", "suite input.txt", target);
    assert.deepEqual(await vscode.commands.executeCommand("salus.testFile", uri), {passed: 1, failed: 1});
    assert.ok(await editor.edit(edit => edit.replace(new vscode.Range(2, 20, 2, 25), "true")));
    assert.ok(doc.isDirty);
    await config.update("test.engines", "both", target);
    assert.deepEqual(await vscode.commands.executeCommand("salus.testFile", uri), {passed: 2, failed: 0});
    assert.equal(fs.readFileSync(file, "utf8"), original.replace("false", "true"));
    await config.update("compilerPath", wrapper, target);
    const accept = setInterval(() => vscode.commands.executeCommand("workbench.action.acceptSelectedQuickOpenItem"), 150);
    try {
      assert.deepEqual(await vscode.commands.executeCommand("salus.testById", uri), {passed: 1, failed: 0});
      assert.ok(calls().some(args => args.includes("--verifies") && args.includes("CASE-A") &&
        args.includes("first") && !args.includes("second") && args.includes("--engines=both")));
    } finally { clearInterval(accept); }
    await vscode.commands.executeCommand("testing.refreshTests");
    await vscode.window.showTextDocument(doc);
    editor.selection = new vscode.Selection(4, 14, 4, 14);
    await vscode.commands.executeCommand("testing.runAtCursor");
    await until("Test Explorer ran only the test at the cursor", () =>
      calls().some(args => args.includes("second") && !args.includes("first") && args.includes("--engines=ast")));
    if (vscode.workspace.workspaceFolders?.length) {
      const other = path.join(work, "unopened.sal");
      fs.writeFileSync(other, "module other; #[test] fn unopened_case() { assert(true); }");
      await vscode.commands.executeCommand("testing.refreshTests");
      await vscode.commands.executeCommand("testing.runAll");
      await until("Run All discovers the unopened module", () => calls().some(args => args.includes("unopened_case")));
    }
    const legacy = path.join(work, "compiler without test discovery");
    fs.writeFileSync(legacy, "#!/bin/sh\ncat >/dev/null\necho '{\"version\":1,\"symbols\":[],\"occurrences\":[]}'\n", {mode: 0o755});
    await config.update("compilerPath", legacy, target);
    assert.deepEqual(await vscode.commands.executeCommand("salus.testFile", uri), {passed: 0, failed: 1});
  } finally {
    await config.update("compilerPath", undefined, target);
    await config.update("test.engines", undefined, target);
    await config.update("test.inputFile", undefined, target);
  }
}

// 매니페스트와 entry 디렉터리(src)가 다르고, 시험 파일은 src/mods에 있다. 작업 폴더 창에서는 매니페스트가
// 작업 폴더의 하위 디렉터리(조상)에 있고, 작업 폴더 없는 단일 파일 창에서는 a.sal 옆(src/mods)에 두고 entry를
// "../app.sal"로 가리킨다. 어느 쪽이든 Test Explorer의 실행 처리기는 이 파일의 프로젝트를 찾아 entry 디렉터리를
// 모듈 뿌리로 넘겨야 하며, 고른 파일과 이름만 실행해야 한다. b.sal에는 같은 이름의 실패 테스트가, a.sal에는
// 일부러 실패하는 이웃 테스트가 있다.
async function checkProjectTests(vscode, work, compiler) {
  const folder = Boolean(vscode.workspace.workspaceFolders?.length);
  const dir = path.join(work, "프로젝트 시험"), mods = path.join(dir, "src", "mods");
  fs.mkdirSync(mods, { recursive: true });
  const manifest = folder ? path.join(dir, "p.salproj") : path.join(mods, "p.salproj");
  const file = path.join(mods, "a.sal"), sibling = path.join(mods, "b.sal");
  fs.writeFileSync(manifest, folder ? 'entry "src/app.sal";\nchecks "src/mods";\n' : 'entry "../app.sal";\nchecks ".";\n');
  fs.writeFileSync(path.join(dir, "src", "app.sal"), "module app;\nimport mods.b;\nfn main() { io::println(b::two()); }\n");
  fs.writeFileSync(sibling, "module mods.b;\nexport fn two() -> i32 { 2 }\n#[test]\nfn valid() { assert(false); }\n");
  fs.writeFileSync(file, "module mods.a;\nimport mods.b;\n#[test]\nfn valid() { assert(b::two() == 2); }\n" +
    "#[test]\nfn broken() { assert(false); }\n");
  const uri = vscode.Uri.file(file);
  const config = vscode.workspace.getConfiguration("salus", uri);
  // 단일 파일 창에는 작업 공간 설정이 없으므로 격리된 시험 프로필의 사용자 설정에 쓰고, 끝나면 이전 값으로 되돌린다.
  const target = folder ? vscode.ConfigurationTarget.Workspace : vscode.ConfigurationTarget.Global;
  const inspected = config.inspect("compilerPath");
  const prior = folder ? inspected?.workspaceValue : inspected?.globalValue;
  const wrapper = path.join(work, "observer for project tests"), log = wrapper + ".jsonl";
  fs.writeFileSync(wrapper, "#!/usr/bin/env node\nconst args = process.argv.slice(2);\n" +
    "if (args[0] === 'test') require('node:fs').appendFileSync(" + JSON.stringify(log) + ", JSON.stringify(args)+'\\n');\n" +
    "process.exit(require('node:child_process').spawnSync(" + JSON.stringify(compiler) + ", args, {stdio:'inherit'}).status ?? 2);\n",
    { mode: 0o755 });
  const calls = () => fs.existsSync(log) ? fs.readFileSync(log, "utf8").trim().split("\n").map(s => JSON.parse(s)) : [];
  try {
    await config.update("compilerPath", wrapper, target);
    const doc = await vscode.workspace.openTextDocument(uri);
    const editor = await vscode.window.showTextDocument(doc);
    // 모듈 뿌리가 a.sal의 디렉터리라면 두 테스트 모두 E_MODULE_NOT_FOUND 오류(0 통과, 2 실패)가 된다.
    assert.deepEqual(await vscode.commands.executeCommand("salus.testFile", uri), { passed: 1, failed: 1 });
    assert.ok(calls().length > 0 && calls().every(args => args.at(-1) === file &&
      args[args.indexOf("--project") + 1] === manifest && !args.includes(sibling)));
    fs.rmSync(log, { force: true });
    editor.selection = new vscode.Selection(3, 4, 3, 4);
    await vscode.commands.executeCommand("testing.runAtCursor");
    await until("Test Explorer ran the nested test with its project", () => calls().some(args =>
      args.includes("--project") && args.at(-1) === file && args.includes("valid") && !args.includes("broken")));
    assert.ok(calls().every(args => args.at(-1) === file && !args.includes("broken")));
  } finally {
    await config.update("compilerPath", prior, target);
  }
}

async function checkRunAndBuild(vscode, work, extension) {
  const source = path.join(work, "온도 'sample $x'.sal");
  const uri = vscode.Uri.file(source);
  const output = path.join(work, ".salus-build", path.parse(source).name);
  const original = 'module probe; #[req("REQ-RUN")] fn main() { let n: i32 = 0; assert(n == 0 || 8 / n > 1); ' +
    'let ticks = AtomicI32::new(0); while ticks.load() < 2 { ticks.store(ticks.load() + 1); } ' +
    'let visited = ticks.load(); assert(visited == 2); ' +
    'let "REPLY" = "REPLY" else { assert(false); }; assert(if let "대기" = "대기" { true } else { false }); ' +
    'assert(match "ACK" { "ACK" if false => false, "OK" | "ACK" => true, _ => false }); ' +
    'assert(!(n != 0 && 8 / n > 1)); let Ticket::Queued(raw) = Ticket::Queued(n) else { return; }; ' +
    'io::println(match Ticket::Queued(if let 0 = raw { 0 } else { raw }) { ' +
    'Ticket::Queued(value) => match value { -2..0 | 0 if n == 0 => "disk", _ => "wrong" }, Ticket::Idle => "idle" }); }\n' +
    '#[test] #[verifies("REQ-RUN")] fn smoke() {}\nenum Ticket { Idle, Queued(i32) }\n';
  const changed = original.replace("disk", "saved editor");
  fs.writeFileSync(source, original);
  const doc = await vscode.workspace.openTextDocument(uri);
  let editor = await vscode.window.showTextDocument(doc);
  const replace = text => editor.edit(edit => edit.replace(
    new vscode.Range(doc.positionAt(0), doc.positionAt(doc.getText().length)), text));
  const config = vscode.workspace.getConfiguration("salus", uri);
  const target = vscode.workspace.workspaceFolders?.length ? vscode.ConfigurationTarget.Workspace : vscode.ConfigurationTarget.Global;
  const bundled = path.join(extension.extensionPath, "bin", "salus");
  const packaged = fs.existsSync(bundled);
  const compiler = packaged ? bundled : config.get("lint.compilerPath");
  // 패키지로 설치하면 저장소 컴파일러, PATH 재정의, 소스 체크아웃이 필요 없다.
  if (packaged) await config.update("lint.compilerPath", undefined, target);
  const ended = [];
  const events = vscode.tasks.onDidEndTaskProcess(event => {
    const execution = event.execution.task.execution;
    ended.push({ process: execution.process, args: execution.args, code: event.exitCode });
  });
  async function command(id, count) {
    const start = ended.length;
    await vscode.commands.executeCommand(id, uri);
    await until(id, () => ended.length >= start + count);
    return ended.slice(start);
  }
  async function interact(id, arg, lines) {
    const start = ended.length;
    let running;
    const started = vscode.tasks.onDidStartTaskProcess(event => { running = event; });
    try {
      await vscode.commands.executeCommand(id, ...(arg ? [arg] : []));
      await until("interactive process for " + id, () => !!running);
      const terminals = await Promise.all(vscode.window.terminals.map(async terminal => [terminal, await terminal.processId]));
      const matching = terminals.find(([, pid]) => pid === running.processId);
      assert.ok(matching, "No terminal for " + id + " PID " + running.processId);
      for (const line of lines) matching[0].sendText(line);
      await until("interactive process exit for " + id, () => ended.length > start);
      return ended.slice(start);
    } finally {
      started.dispose();
    }
  }
  try {
    const run = "salus.runFile";
    const history = path.join(work, "Git 기록 [선택]");
    fs.mkdirSync(history);
    const item = path.join(history, "entry.sal"), itemUri = vscode.Uri.file(item);
    fs.writeFileSync(item, original);
    fs.writeFileSync(path.join(history, "other.sal"), 'module other; #[test] #[verifies("REQ-RUN")] fn related() {}');
    const git = (...args) => execFileSync("git", ["-C", history, "-c", "user.name=Salus Test",
      "-c", "user.email=salus@example.invalid", "-c", "commit.gpgsign=false", "-c", "core.hooksPath=/dev/null", ...args],
    {stdio: "pipe"});
    git("init", "-q");
    git("add", "entry.sal", "other.sal");
    git("commit", "-qm", "initial");
    const historyDoc = await vscode.workspace.openTextDocument(itemUri);
    const historyEditor = await vscode.window.showTextDocument(historyDoc);
    assert.ok(await historyEditor.edit(edit => edit.insert(new vscode.Position(0, 0), "// unsaved\n")));
    for (const resource of [itemUri, vscode.Uri.file(history)]) {
      const acceptRange = setInterval(() => vscode.commands.executeCommand("workbench.action.acceptSelectedQuickOpenItem"), 150);
      try {
        const report = await vscode.commands.executeCommand("salus.traceImpact", resource);
        assert.equal(report?.code, 0);
        if (resource.fsPath === item) assert.match(report.text, /2 changed functions, 1 ID, 1 test to rerun/);
        else {
          assert.match(report.text, /3 changed functions, 1 ID, 2 tests to rerun/);
          assert.ok(report.text.includes("retest other.sal:"));
        }
        assert.ok(report.text.includes("retest entry.sal:"));
      } finally { clearInterval(acceptRange); }
    }
    assert.ok(historyDoc.isDirty);
    assert.equal(fs.readFileSync(item, "utf8"), original);
    assert.ok(await historyEditor.edit(edit => edit.delete(new vscode.Range(0, 0, 1, 0))));
    await historyDoc.save();
    editor = await vscode.window.showTextDocument(doc);
    const replies = fs.readFileSync(path.join(repo, "examples/string_patterns.sal"), "utf8");
    assert.ok(await replace(replies.replace('        _ => "unknown",\n', "")));
    await until("string match requires an unguarded fallback", () =>
      vscode.languages.getDiagnostics(uri).some(d => d.code === "E_MATCH" && d.message.includes("missing other strings") &&
        d.range.start.isEqual(doc.positionAt(doc.getText().indexOf("match code")))));
    assert.ok(await replace(replies));
    await until("restored string fallback", () => !vscode.languages.getDiagnostics(uri).some(d => d.code === "E_MATCH"));
    assert.ok(await replace(original.replace(', _ => "wrong"', "")));
    await until("match lint reports a missing value in the unsaved buffer", () =>
      vscode.languages.getDiagnostics(uri).some(d => d.code === "E_MATCH" && d.message.includes("missing")));
    assert.ok(await replace(changed));
    await until("match lint clears after restoring coverage", () =>
      !vscode.languages.getDiagnostics(uri).some(d => d.code === "E_MATCH"));
    assert.equal(fs.readFileSync(source, "utf8"), original);
    const [ast] = await command(run, 1);
    assert.equal(fs.readFileSync(source, "utf8"), changed);
    assert.equal(ast.process, compiler);
    assert.equal(ast.args[0], "run");
    assert.equal(ast.args.at(-1), source);
    assert.equal(ast.code, 0);
    assert.deepEqual(await command("salus.traceFile", 1), [{process: compiler, args: ["trace", source], code: 0}]);
    await config.update("run.engine", "mir", target);
    assert.deepEqual(await command(run, 1), [{ process: compiler, args: ["run", "--engine", "mir", source], code: 0 }]);
    const picked = command("salus.runFileWith", 1);
    const accept = setInterval(() => vscode.commands.executeCommand("workbench.action.acceptSelectedQuickOpenItem"), 150);
    try {
      assert.deepEqual(await picked, [ast]);
    } finally {
      clearInterval(accept);
    }
    assert.deepEqual(await command(run, 1), [{ process: compiler, args: ["run", "--engine", "mir", source], code: 0 }]);

    const build = { process: compiler, args: ["build", "-o", output, source], code: 0 };
    assert.deepEqual(await command("salus.buildFile", 1), [build]);
    assert.equal(execFileSync(output, { encoding: "utf8" }), "saved editor\n");
    await replace(changed.replace("saved editor", "new binary"));
    assert.deepEqual(await command("salus.buildAndRunFile", 2), [build, { process: output, args: [], code: 0 }]);
    assert.equal(execFileSync(output, { encoding: "utf8" }), "new binary\n");
    await config.update("run.engine", "native", target);
    assert.deepEqual(await command(run, 2), [build, { process: output, args: [], code: 0 }]);
    await replace(fs.readFileSync(path.join(repo, "examples/cpu_jobs.sal"), "utf8"));
    await config.update("native.jobWorkers", 2, target);
    await config.update("native.jobStats", true, target);
    assert.deepEqual(await command(run, 2), [build, { process: output, args: ["--job-workers", "2", "--job-stats"], code: 0 }]);
    await config.update("native.workerPriorities", [["Low", "Normal"], ["High"]], target);
    assert.deepEqual(await command(run, 2), [build, { process: output, args: ["--job-workers", "2",
      "--job-worker-order", "Low,Normal", "--job-worker-order", "High", "--job-stats"], code: 0 }]);
    await config.update("native.workerPriorities", undefined, target);
    await config.update("native.jobWorkers", undefined, target);
    await config.update("native.jobStats", undefined, target);
    await replace(changed.replace("saved editor", "new binary"));
    assert.deepEqual(await command("salus.buildFile", 1), [build]);
    await config.update("run.engine", "mir", target);

    const linker = path.join(work, "test clang++");
    fs.writeFileSync(linker, "#!/bin/sh\nexit 1\n", { mode: 0o755 });
    await config.update("native.clangPath", linker, target);
    assert.deepEqual(await command("salus.buildAndRunFile", 1), [{ ...build, code: 2 }]);
    assert.equal(execFileSync(output, { encoding: "utf8" }), "new binary\n");

    // 실제 Salus 빌드가 링커를 기다리는 동안 취소한다.
    fs.writeFileSync(linker, '#!/bin/sh\n: > "$0.ready"\nexec sleep 20\n');
    const beforeCancel = ended.length;
    const pending = vscode.commands.executeCommand("salus.buildAndRunFile", uri);
    await until("linker started", () => fs.existsSync(linker + ".ready"));
    const active = vscode.tasks.taskExecutions.find(task => task.task.execution.process === compiler &&
      task.task.execution.args.includes(output));
    assert.ok(active);
    active.terminate();
    await pending;
    await until("cancelled build ended", () => ended.length > beforeCancel);
    assert.equal(ended.length, beforeCancel + 1);
    assert.notEqual(ended[beforeCancel].code, 0);
    assert.equal(execFileSync(output, { encoding: "utf8" }), "new binary\n");
    await config.update("native.clangPath", undefined, target);

    await replace('module probe; fn main() { io::println(5[mg] + 1[s]); }');
    assert.deepEqual(await command("salus.buildAndRunFile", 1), [{ ...build, code: 1 }]);
    assert.equal(execFileSync(output, { encoding: "utf8" }), "new binary\n");

    await config.update("compilerPath", compiler, target);
    await config.update("lint.compilerPath", path.join(work, "unavailable old checker"), target);
    await replace('module probe; fn main() { let seen = AtomicI32::new(0); while let raw = io::read_line() { ' +
      'let line = text::field(raw, "\\n", 0); if line == "skip" { seen.store(1); continue; } ' +
      'assert(line == "keyboard"); break; } let count = seen.load(); assert(count == 1); }');
    assert.deepEqual(await interact(run, uri, ["skip", "keyboard"]),
      [{ process: compiler, args: ["run", "--engine", "mir", source], code: 0 }]);

    // 이 라이브러리에는 main이 없다. :quit 시 종료 상태 1은 터미널이
    // make()를 평가하고 소유된 값을 유지했으며 종료할 때 그 소멸자를 실행했음을 증명한다.
    const library = "module console; struct Last { ~Last() { assert(false); } } fn make() -> Last { Last {} }";
    await replace(library);
    assert.deepEqual(await interact("salus.startRepl", uri, ["let retained = make()", ":quit"]),
      [{ process: compiler, args: ["repl", source], code: 1 }]);
    assert.equal(fs.readFileSync(source, "utf8"), library);
    const plain = await vscode.workspace.openTextDocument({ language: "plaintext", content: "" });
    await vscode.window.showTextDocument(plain);
    assert.deepEqual(await interact("salus.startRepl", undefined, [":quit"]),
      [{ process: compiler, args: ["repl"], code: 0 }]);
  } finally {
    events.dispose();
  }
  await config.update("lint.compilerPath", packaged ? undefined : compiler, target);
  await config.update("compilerPath", undefined, target);
  await checkTests(vscode, work, compiler);
  await checkProjectTests(vscode, work, compiler);
  await checkNavigation(vscode, work);
  await checkImportedDefinitions(vscode, work);
  await checkEnumEditing(vscode, work);
  await checkPatternBindings(vscode, work);
  await checkLoopEditing(vscode, work);
  await checkMutableEditing(vscode, work);
  await checkDebugger(vscode, work);
  await checkPanic(vscode, work);
  await checkSchedules(vscode, work);
  await checkLinkedSchedules(vscode, work, compiler);
  await checkLinkedScheduleDebugger(vscode, work);
  await checkLinkedDebugger(vscode, work);
  await checkLinkedHotReload(vscode, work);
  await checkLinkedReloadLink(vscode, work);
  await checkRunProfiles(vscode, work, compiler);
  if (vscode.workspace.workspaceFolders?.length) {
    const witness = vscode.Uri.file(path.join(work, "스케줄 경합.sal"));
    const pinned = await pinProjectProfile(vscode, witness);
    assert.equal(pinned?.status, "saved");
    assert.match(pinned.name, /panic/);
  }
  await checkRecording(vscode, work, compiler);
  await checkLinkedRecording(vscode, work, compiler);
  await checkLinkedDebugRecording(vscode, work, compiler);
  await checkHotReload(vscode, work, compiler);
  await checkDataBreakpoints(vscode, work);
}

async function checkDataBreakpoints(vscode, work) {
  const uri = vscode.Uri.file(path.join(work, "공유 셀.sal"));
  fs.copyFileSync(path.join(repo, "examples", "lost_update.sal"), uri.fsPath);
  await vscode.window.showTextDocument(await vscode.workspace.openTextDocument(uri));
  const bp = new vscode.SourceBreakpoint(new vscode.Location(uri, new vscode.Position(11, 0)));
  const stops = [];
  let session, ended = false;
  const tracker = vscode.debug.registerDebugAdapterTrackerFactory("salus", {
    createDebugAdapterTracker(s) {
      session = s;
      return {onDidSendMessage(m) {
        if (m.event === "stopped") stops.push(m.body);
        if (m.event === "terminated") ended = true;
      }};
    }
  });
  try {
    vscode.debug.addBreakpoints([bp]);
    assert.ok(await vscode.debug.startDebugging(vscode.workspace.getWorkspaceFolder(uri), {
      type: "salus", request: "launch", name: "AtomicI32 값 변경", program: uri.fsPath
    }));
    await until("shared cell in the editor's Variables view", () => stops.length === 1);
    const {stackFrames} = await session.customRequest("stackTrace", {threadId: 1});
    const {scopes} = await session.customRequest("scopes", {frameId: stackFrames[0].id});
    const {variablesReference} = scopes[0];
    const {variables} = await session.customRequest("variables", {variablesReference});
    assert.ok(variables.some(v => v.name === "cell" && v.type === "AtomicI32"));
    const info = await session.customRequest("dataBreakpointInfo", {variablesReference, name: "cell"});
    assert.deepEqual(info.accessTypes, ["write"]);
    const {breakpoints: [watch]} = await session.customRequest("setDataBreakpoints", {
      breakpoints: [{dataId: info.dataId, accessType: "write"}]
    });
    assert.ok(watch.verified);
    for (const [index, text] of ["0 -> 1", "1 -> 2"].entries()) {
      await session.customRequest("continue", {threadId: 1});
      await until("atomic writer in the editor", () => stops.length === index + 2);
      const hit = stops[index + 1];
      assert.equal(hit.reason, "data breakpoint");
      assert.deepEqual(hit.hitBreakpointIds, [watch.id]);
      assert.ok(hit.description.includes(text));
      const [writer, caller] = (await session.customRequest("stackTrace", {threadId: 1})).stackFrames;
      assert.deepEqual([writer.name, writer.line, writer.column, caller.name], ["increment", 5, 10, "update"]);
    }
    await session.customRequest("setDataBreakpoints", {breakpoints: []});
    await session.customRequest("continue", {threadId: 1});
    await until("data breakpoint session completed", () => ended);
  } finally {
    vscode.debug.removeBreakpoints([bp]);
    tracker.dispose();
  }
}

// 한 .salproj로 연 연결 프로그램에서 가져온 두 모듈의 본문을 편집기에서 고쳐 수동·자동으로 적용한다. 수동 명령은
// 저장하지 않은 문서를 저장하지 않고, reloadOnSave가 꺼져 있거나 세션과 무관한 파일을 저장하면 요청을 보내지 않는다.
// 멈춘 이전 판의 프레임은 그 판의 원문을 열고, 새 호출은 새 본문을 실행한다.
async function checkLinkedHotReload(vscode, work) {
  const dir = path.join(work, "연결 핫 리로드");
  const src = path.join(dir, "src");
  fs.mkdirSync(path.join(src, "ward"), { recursive: true });
  const twin = side => `module ward.${side};\n\nexport fn twice(n: i32) -> i32 {\n    let k: i32 = n + n;\n    k\n}\n`;
  for (const side of ["left", "right"]) fs.writeFileSync(path.join(src, "ward", side + ".sal"), twin(side));
  const app = path.join(src, "app.sal");
  fs.writeFileSync(app, "module app;\nimport ward.left;\nimport ward.right;\nfn main() {\n" +
    "    io::println(left::twice(1));\n    io::println(right::twice(1));\n" +
    "    io::println(left::twice(2));\n    io::println(right::twice(2));\n}\n");
  fs.writeFileSync(path.join(src, "notes.sal"), "module notes;\nfn main() {}\n");
  const project = vscode.Uri.file(path.join(dir, "핫 리로드.salproj"));
  fs.writeFileSync(project.fsPath, 'entry "src/app.sal";\n');
  const [left, right, notes] = ["ward/left.sal", "ward/right.sal", "notes.sal"].map(name => vscode.Uri.file(path.join(src, name)));
  const docs = [];
  for (const uri of [left, right, notes]) docs.push(await vscode.workspace.openTextDocument(uri));
  const replace = async (doc, before, after) => {
    const offset = doc.getText().indexOf(before);
    assert.ok(offset >= 0, before);
    const edit = new vscode.WorkspaceEdit();
    edit.replace(doc.uri, new vscode.Range(doc.positionAt(offset), doc.positionAt(offset + before.length)), after);
    assert.ok(await vscode.workspace.applyEdit(edit));
  };
  const folder = vscode.workspace.getWorkspaceFolder(left);
  const target = folder ? vscode.ConfigurationTarget.Workspace : vscode.ConfigurationTarget.Global;
  const config = vscode.workspace.getConfiguration("salus.debug", left);
  const bp = new vscode.SourceBreakpoint(new vscode.Location(left, new vscode.Position(4, 0)));
  const sent = [];
  const received = [];
  let session;
  const tracker = vscode.debug.registerDebugAdapterTrackerFactory("salus", {
    createDebugAdapterTracker(s) {
      session = s;
      return { onDidSendMessage: m => sent.push(m), onWillReceiveMessage: m => received.push(m) };
    }
  });
  const watch = linkedSessionWatch(vscode);
  const stopped = () => sent.filter(m => m.event === "stopped");
  const requests = () => received.filter(m => m.command === "salus/reload").length;
  const stack = async () => (await session.customRequest("stackTrace", { threadId: 1 })).stackFrames;
  const value = async (frame, name) => (await session.customRequest("evaluate", { expression: name, frameId: frame.id, context: "watch" })).result;
  try {
    vscode.debug.addBreakpoints([bp]);
    await vscode.window.showTextDocument(await vscode.workspace.openTextDocument(project));
    assert.ok(await vscode.commands.executeCommand("salus.debugFile", project));
    await until("linked hot reload stop 1", () => stopped().length === 1);
    await watch.ready("linked hot reload session ready", () => session, sent);
    assert.equal(session.configuration.program, app);
    assert.ok(sent.some(m => m.event === "salus/sources"));
    // 편집기에서만 고친 두 모듈은 저장하지 않았으므로 적용할 바이트가 없다. 명령은 그 문서를 저장하지 않는다.
    await replace(docs[0], "n + n", "n * 10");
    await replace(docs[1], "n + n", "n * 100");
    const unsaved = await watch.reload(() => session, sent, received);
    assert.equal(unsaved.result?.status, "unchanged", unsaved.detail);
    assert.ok(docs[0].isDirty && docs[1].isDirty);
    // 저장 시 적용이 꺼져 있으면 참여 파일을 저장해도 요청을 보내지 않는다.
    const quiet = requests();
    assert.ok(await docs[0].save());
    assert.ok(await docs[1].save());
    await sleep(500);
    assert.equal(requests(), quiet);
    const applied = await watch.reload(() => session, sent, received);
    assert.deepEqual([applied.result?.status, applied.result?.revision], ["applied", 2], applied.detail);
    const [old, caller] = await stack();
    assert.equal(old.name, "ward.left::twice");
    assert.ok(old.source.sourceReference);
    const archived = await vscode.workspace.openTextDocument(vscode.debug.asDebugSourceUri(old.source, session));
    assert.equal(archived.getText(), twin("left"));
    assert.equal(await value(old, "k"), "2");
    assert.deepEqual([caller.source.path, caller.source.sourceReference], [app, undefined]);
    await config.update("reloadOnSave", true, target);
    // 세션과 무관한 파일을 저장하면 요청을 보내지 않는다. 참여 파일의 저장은 다음 판을 적용한다.
    const unrelated = requests();
    await replace(docs[2], "fn main() {}", "fn main() { }");
    assert.ok(await docs[2].save());
    await sleep(500);
    assert.equal(requests(), unrelated);
    await replace(docs[1], "n * 100", "n * 1000");
    assert.ok(await docs[1].save());
    await until("automatic linked reload on save", () => sent.some(m => m.command === "salus/reload" && m.body?.revision === 3));
    await session.customRequest("continue", { threadId: 1 });
    await until("linked hot reload stop 2", () => stopped().length === 2);
    const [fresh] = await stack();
    assert.deepEqual([fresh.name, fresh.source.path, fresh.source.sourceReference, fresh.line], ["ward.left::twice", left.fsPath, undefined, 5]);
    assert.equal(await value(fresh, "k"), "20");
    await session.customRequest("continue", { threadId: 1 });
    await until("linked hot reload session terminated", () => sent.some(m => m.event === "terminated"));
    assert.equal(sent.find(m => m.event === "exited").body.exitCode, 0);
  } finally {
    await config.update("reloadOnSave", undefined, target);
    vscode.debug.removeBreakpoints([bp]);
    if (session && vscode.debug.activeDebugSession?.id === session.id) await vscode.debug.stopDebugging(session);
    vscode.window.terminals.find(t => t.name === "Salus Debug - app.sal")?.dispose();
    tracker.dispose();
    watch.dispose();
  }
}

// 가져온 모듈 경로가 심볼릭 링크이고 디버그 중 링크가 같은 모듈의 다른 파일로 바뀐다. 저장 시 적용은 적용 전에도 링크가
// 지금 가리키는 새 대상의 저장에 반응해 첫 판을 적용하고, 이전 대상 파일의 저장에는 반응하지 않는다. 링크를 잠시 지웠거나
// 대상이 없는 링크인 구간의 이전 대상 저장도 요청을 보내지 않는다.
async function checkLinkedReloadLink(vscode, work) {
  const dir = path.join(work, "연결 링크 리로드");
  fs.mkdirSync(path.join(dir, "ward"), { recursive: true });
  const pump = n => `module ward.pump;\nexport fn pick(n: i32) -> i32 {\n    let answer = n + ${n};\n    answer\n}\n`;
  const [first, second] = ["first.sal", "second.sal"].map(name => vscode.Uri.file(path.join(dir, name)));
  fs.writeFileSync(first.fsPath, pump(1));
  fs.writeFileSync(second.fsPath, pump(20));
  const link = path.join(dir, "ward/pump.sal");
  fs.symlinkSync(first.fsPath, link);
  const app = vscode.Uri.file(path.join(dir, "app.sal"));
  fs.writeFileSync(app.fsPath, "module app;\nimport ward.pump;\nfn main() {\n    io::println(pump::pick(1));\n" +
    "    io::println(pump::pick(2));\n}\n");
  const folder = vscode.workspace.getWorkspaceFolder(app);
  const target = folder ? vscode.ConfigurationTarget.Workspace : vscode.ConfigurationTarget.Global;
  const config = vscode.workspace.getConfiguration("salus.debug", second);
  const bp = new vscode.SourceBreakpoint(new vscode.Location(app, new vscode.Position(3, 0)));
  const fresh = new vscode.SourceBreakpoint(new vscode.Location(second, new vscode.Position(3, 0)));
  const sent = [];
  const received = [];
  let session;
  const tracker = vscode.debug.registerDebugAdapterTrackerFactory("salus", {
    createDebugAdapterTracker(s) {
      session = s;
      return { onDidSendMessage: m => sent.push(m), onWillReceiveMessage: m => received.push(m) };
    }
  });
  const watch = linkedSessionWatch(vscode);
  const requests = () => received.filter(m => m.command === "salus/reload").length;
  const save = async (uri, before, after) => {
    const doc = await vscode.workspace.openTextDocument(uri);
    const offset = doc.getText().indexOf(before);
    assert.ok(offset >= 0, before);
    const edit = new vscode.WorkspaceEdit();
    edit.replace(uri, new vscode.Range(doc.positionAt(offset), doc.positionAt(offset + before.length)), after);
    assert.ok(await vscode.workspace.applyEdit(edit));
    assert.ok(await doc.save());
  };
  try {
    await config.update("reloadOnSave", true, target);
    vscode.debug.addBreakpoints([bp]);
    assert.ok(await vscode.commands.executeCommand("salus.debugFile", app));
    await until("linked link stop", () => sent.some(m => m.event === "stopped"));
    await watch.ready("linked link session ready", () => session, sent);
    // 링크를 지운 구간과 대상이 없는 링크 구간에도 이전 대상의 저장은 요청을 보내지 않는다.
    fs.rmSync(link);
    await save(first, "n + 1", "n + 2");
    fs.symlinkSync(path.join(dir, "missing.sal"), link);
    await save(first, "n + 2", "n + 3");
    fs.rmSync(link);
    fs.symlinkSync(second.fsPath, link);
    // 새 대상으로 복구한 뒤에도 이전 대상의 저장은 요청을 보내지 않는다.
    await save(first, "n + 3", "n + 4");
    await sleep(500);
    assert.equal(requests(), 0);
    await save(second, "n + 20", "n + 30");
    await until("first automatic reload through the retargeted link",
      () => sent.some(m => m.command === "salus/reload" && m.body?.revision === 2));
    assert.equal(requests(), 1);
    // 적용한 판의 새 본문이 실행된다(pick(1) = 1 + 30).
    const answered = count => {
      const asked = received.filter(m => m.command === "setBreakpoints" && m.arguments.source.path === second.fsPath &&
        m.arguments.breakpoints.length === count).at(-1);
      return asked && sent.find(m => m.type === "response" && m.request_seq === asked.seq);
    };
    vscode.debug.addBreakpoints([fresh]);
    await until("new body breakpoint answered", () => answered(1));
    assert.equal(answered(1).body.breakpoints[0].verified, true);
    const stops = () => sent.filter(m => m.event === "stopped").length;
    const before = stops();
    await session.customRequest("continue", { threadId: 1 });
    await until("new body stop", () => stops() > before);
    const [frame] = (await session.customRequest("stackTrace", { threadId: 1 })).stackFrames;
    assert.equal((await session.customRequest("evaluate", { expression: "answer", frameId: frame.id, context: "watch" })).result, "31");
    vscode.debug.removeBreakpoints([fresh]);
    await until("new body breakpoint removed", () => answered(0));
    await session.customRequest("continue", { threadId: 1 });
    await until("linked link session terminated", () => sent.some(m => m.event === "terminated"));
    assert.equal(sent.find(m => m.event === "exited").body.exitCode, 0);
  } finally {
    await config.update("reloadOnSave", undefined, target);
    vscode.debug.removeBreakpoints([bp, fresh]);
    if (session && vscode.debug.activeDebugSession?.id === session.id) await vscode.debug.stopDebugging(session);
    vscode.window.terminals.find(t => t.name === "Salus Debug - app.sal")?.dispose();
    tracker.dispose();
    watch.dispose();
  }
}

async function checkHotReload(vscode, work, compiler) {
  const uri = vscode.Uri.file(path.join(work, "핫 리로드.sal"));
  const record = path.join(work, "revision history.salrec");
  const original = [
    "module live;", "fn pick(x: i32) -> i32 {", "    let n = x + 0;", "    n", "}",
    "fn main() {", "    io::println(pick(3));", "    io::println(pick(3));", "    io::println(pick(3));", "}"
  ].join("\n");
  fs.writeFileSync(uri.fsPath, original);
  const doc = await vscode.workspace.openTextDocument(uri);
  const edit = async (before, after) => {
    const editor = await vscode.window.showTextDocument(doc);
    const offset = doc.getText().indexOf(before);
    assert.ok(offset >= 0);
    assert.ok(await editor.edit(e => e.replace(new vscode.Range(doc.positionAt(offset), doc.positionAt(offset + before.length)), after)));
  };
  const folder = vscode.workspace.getWorkspaceFolder(uri);
  const target = folder ? vscode.ConfigurationTarget.Workspace : vscode.ConfigurationTarget.Global;
  const config = vscode.workspace.getConfiguration("salus.debug", uri);
  const bp = new vscode.SourceBreakpoint(new vscode.Location(uri, new vscode.Position(3, 0)), true, "x == 3");
  const messages = [];
  let session;
  const tracker = vscode.debug.registerDebugAdapterTrackerFactory("salus", {
    createDebugAdapterTracker(s) { session = s; return { onDidSendMessage: m => messages.push(m) }; }
  });
  async function inspect(number, expected) {
    await until("hot reload stop " + number, () => messages.filter(m => m.event === "stopped").length >= number);
    const {stackFrames} = await session.customRequest("stackTrace", {threadId: 1});
    const value = await session.customRequest("evaluate", {frameId: stackFrames[0].id, expression: "n"});
    assert.equal(value.result, String(expected));
    return stackFrames;
  }
  try {
    vscode.debug.addBreakpoints([bp]);
    assert.ok(await vscode.debug.startDebugging(folder, {type: "salus", request: "launch", name: "실행 중 함수 교체",
      program: uri.fsPath, recordFile: folder ? path.basename(record) : record}));
    await inspect(1, 3);
    await edit("x + 0", "x + 10");
    assert.ok(doc.isDirty);
    const change = await vscode.commands.executeCommand("salus.reloadFunctions");
    assert.equal(change?.revision, 2);
    assert.equal(doc.isDirty, false);
    const [old] = (await session.customRequest("stackTrace", {threadId: 1})).stackFrames;
    const archived = await vscode.workspace.openTextDocument(vscode.debug.asDebugSourceUri(old.source, session));
    assert.equal(archived.getText(), original);
    await session.customRequest("continue", {threadId: 1});
    const [active, caller] = await inspect(2, 13);
    assert.equal(active.source.path, uri.fsPath);
    assert.ok(caller.source.sourceReference);
    await config.update("reloadOnSave", true, target);
    await edit("x + 10", "x + 20");
    assert.ok(await doc.save());
    await until("automatic reload on save", () => messages.some(m => m.command === "salus/reload" && m.body?.revision === 3));
    await session.customRequest("continue", {threadId: 1});
    await inspect(3, 23);
    await session.customRequest("continue", {threadId: 1});
    await until("recorded debug session ended", () => messages.some(m => m.event === "terminated") && fs.existsSync(record));
    const info = JSON.parse(execFileSync(compiler, ["replay", record, "--info"], {encoding: "utf8"}));
    assert.equal(info.replayable, false);
    assert.deepEqual(info.reloads.map(p => p.revision), [1, 2]);
  } finally {
    await config.update("reloadOnSave", undefined, target);
    vscode.debug.removeBreakpoints([bp]);
    tracker.dispose();
  }
}


// 창을 다시 열 때는 직전 세션에서 보존한 기록을 실제로 불러온다. 새 기록을 만들어 재시작 오류를 가리지 않도록 한다.
async function checkRecording(vscode, work, compiler, reopen = false) {
  const uri = vscode.Uri.file(path.join(work, "시간 기록.sal"));
  const file = vscode.Uri.file(path.join(work, "실행 기록.salrec"));
  const input = vscode.Uri.file(path.join(work, "합성 입력.txt"));
  const folder = vscode.workspace.getWorkspaceFolder(uri);
  if (!reopen) {
    fs.writeFileSync(uri.fsPath, [
      "module actual;", "async fn main() -> i32 {", "    let line = io::read_line();",
      "    time::sleep_until(3).await;", "    let count = text::byte_len(line);",
      "    assert(count == 5);", "    count", "}"
    ].join("\n"));
    fs.writeFileSync(input.fsPath, "abcd\nunused\n");
  }
  await vscode.window.showTextDocument(await vscode.workspace.openTextDocument(uri));
  if (!reopen) {
    await vscode.commands.executeCommand("salus.recordRun", uri, { file, input, embedInput: true });
    await until("recording published by the interpreter task", () => fs.existsSync(file.fsPath));
    const meta = JSON.parse(execFileSync(compiler, ["replay", file.fsPath, "--info"], {encoding: "utf8"}));
    assert.equal(meta.input, "embedded");
    assert.equal(meta.events, 1);
    fs.unlinkSync(input.fsPath);
  }
  const sessions = [];
  const ended = new Set();
  const terminating = vscode.debug.onDidTerminateDebugSession(s => ended.add(s.id));
  const tracker = vscode.debug.registerDebugAdapterTrackerFactory("salus", {
    createDebugAdapterTracker(session) {
      const messages = [];
      sessions.push({ session, messages });
      return { onDidSendMessage: m => messages.push(m) };
    }
  });
  const bp = new vscode.SourceBreakpoint(new vscode.Location(uri, new vscode.Position(5, 0)));
  const config = {name: "기록 재생", type: "salus", request: "launch", program: uri.fsPath,
    replayFile: folder ? path.basename(file.fsPath) : file.fsPath};
  async function finish(index) {
    await until("recorded session exit", () => sessions[index]?.messages.some(m => m.event === "exited") &&
      ended.has(sessions[index].session.id));
    assert.equal(sessions[index].messages.find(m => m.event === "exited").body.exitCode, 0);
  }
  try {
    vscode.debug.addBreakpoints([bp]);
    if (reopen) assert.ok(await vscode.debug.startDebugging(folder, {...config, stopOnEntry: true}));
    else await vscode.commands.executeCommand("salus.replayRecording", uri, { file });
    const stop = reason => until("recorded session " + reason, () =>
      sessions[0]?.messages.some(m => m.event === "stopped" && m.body.reason === reason));
    await stop("entry");
    const {session} = sessions[0];
    await session.customRequest("continue", {threadId: 1});
    await stop("breakpoint");
    const {stackFrames} = await session.customRequest("stackTrace", {threadId: 1});
    const count = await session.customRequest("evaluate", {frameId: stackFrames[0].id, expression: "count"});
    assert.equal(count.result, "5");
    await session.customRequest("continue", {threadId: 1});
    await finish(0);
    assert.ok(await vscode.debug.startDebugging(folder, {...config, runMode: "ast"}, {noDebug: true}));
    await finish(1);
  } finally {
    vscode.debug.removeBreakpoints([bp]);
    tracker.dispose();
    terminating.dispose();
  }
}

// 로컬 모듈을 연결한 프로그램의 v2 기록을 실제 명령 경로에서 재생한다. .salproj를 연 상태에서도 프로젝트의 entry가
// 시작 소스다. 이 판의 CLI는 협상 질의에 debugger:true로 답하므로 첫 문장·패닉에서 멈추는 디버거로 열고, 가져온
// 모듈에서 멈춰 그 파일의 실제 원문과 값을 본다. 실제 이전 CLI(또는 같은 거부를 내는 대역)는 이전처럼 noDebug로
// 재생한다. 인증 실패 같은 다른 오류는 이전 질의로 다시 묻지 않는다. 기록 엔진은 위에서 정했으므로 run.engine 설정과 무관하다.
async function checkLinkedRecording(vscode, work, compiler) {
  const dir = path.join(work, "병동 기록");
  fs.cpSync(path.join(repo, "tests/prototype/cases/recording/linked"), path.join(dir, "src"), { recursive: true });
  const project = vscode.Uri.file(path.join(dir, "병동.salproj"));
  fs.writeFileSync(project.fsPath, 'entry "src/app.sal";\n');
  const entry = path.join(dir, "src", "app.sal");
  const input = vscode.Uri.file(path.join(dir, "합성 입력.txt"));
  const embedded = vscode.Uri.file(path.join(dir, "포함.salrec"));
  const external = vscode.Uri.file(path.join(dir, "외부.salrec"));
  fs.writeFileSync(input.fsPath, "synthetic-long\n");
  await vscode.window.showTextDocument(await vscode.workspace.openTextDocument(project));
  // 앞선 검사가 남긴 run.engine에 기대지 않는다. 기록마다 엔진을 명시해 recordRun이 .salproj와 entry 범위의
  // 실효 설정을 따르는지 두 엔진으로 확인하고, 바꾼 범위의 원래 값은 실패해도 되돌린다.
  const run = vscode.workspace.getConfiguration("salus.run", project);
  const scope = vscode.workspace.workspaceFolders?.length ? vscode.ConfigurationTarget.Workspace : vscode.ConfigurationTarget.Global;
  const scoped = () => scope === vscode.ConfigurationTarget.Workspace ? run.inspect("engine")?.workspaceValue : run.inspect("engine")?.globalValue;
  const previous = scoped();
  async function record(engine, file, options) {
    await run.update("engine", engine, scope);
    for (const uri of [project, vscode.Uri.file(entry)])
      assert.equal(vscode.workspace.getConfiguration("salus.run", uri).get("engine"), engine);
    await vscode.commands.executeCommand("salus.recordRun", project, { file, input, ...options });
    await until(`linked ${engine} recording published`, () => fs.existsSync(file.fsPath));
  }
  try {
    await record("ast", embedded, { embedInput: true });
    fs.writeFileSync(input.fsPath, "synthetic\n");
    await record("mir", external, {});
  } finally {
    await run.update("engine", previous, scope);
  }
  assert.equal(scoped(), previous);
  // 협상하지 않은 --info는 이전 확장을 위해 debugger:false 그대로이고, 소스 목록 판 1을 협상한 질의만 true다.
  for (const [file, engine, kind] of [[embedded, "ast", "embedded"], [external, "mir", "external"]]) {
    const info = { version: 2, engine, input: kind, events: 1, sources: 4, debugger: false };
    assert.deepEqual(JSON.parse(execFileSync(compiler, ["replay", file.fsPath, "--info"], {encoding: "utf8"})), info);
    assert.deepEqual(JSON.parse(execFileSync(compiler, ["replay", file.fsPath, "--info", "--debug-sources", "1"],
      {encoding: "utf8"})), { ...info, debugger: true });
  }
  const right = path.join(dir, "src", "ward", "right.sal");
  const base = path.join(dir, "src", "ward", "base.sal");
  const folder = Boolean(vscode.workspace.workspaceFolders?.length);
  const target = folder ? vscode.ConfigurationTarget.Workspace : vscode.ConfigurationTarget.Global;
  const tools = vscode.workspace.getConfiguration("salus", project);
  const priorCompiler = folder ? tools.inspect("compilerPath")?.workspaceValue : tools.inspect("compilerPath")?.globalValue;
  // 확장이 보낸 replay 인수를 기록하고 exec로 실제 CLI에 넘긴다(편집기 브리지의 FD 3·4도 그대로 넘어간다). legacy이면
  // 이 단위 이전 CLI(SALUS_BASELINE_REPLAY_COMPILER)를, 없으면 그 CLI와 같은 문법 거부를 내는 대역을 쓴다.
  const log = path.join(dir, "replay calls.log");
  const quote = text => "'" + text.replace(/'/g, "'\\''") + "'";
  const wrapper = legacy => {
    const file = path.join(dir, legacy ? "salus before replay debugging" : "salus observer");
    const baseline = legacy && process.env.SALUS_BASELINE_REPLAY_COMPILER;
    fs.writeFileSync(file, "#!/bin/sh\nif [ \"$1\" = replay ]; then for a in \"$@\"; do printf '%s\\037' \"$a\"; done >> " +
      quote(log) + "; printf '\\n' >> " + quote(log) + "; fi\n" +
      (legacy && !baseline ? "if [ \"$1\" = replay ]; then for a in \"$@\"; do if [ \"$a\" = --debug-sources ]; then " +
        "printf 'salus: invalid or repeated replay option\\nusage: salus replay SESSION.salrec --info\\n' >&2; exit 2; fi; done; fi\n" : "") +
      "exec " + quote(baseline || compiler) + " \"$@\"\n", { mode: 0o755 });
    return file;
  };
  const calls = () => fs.existsSync(log) ? fs.readFileSync(log, "utf8").split("\n").filter(Boolean)
    .map(line => line.split("\x1f").slice(0, -1)) : [];
  const sessions = [];
  const tracker = vscode.debug.registerDebugAdapterTrackerFactory("salus", {
    createDebugAdapterTracker(session) {
      const messages = [];
      sessions.push({ session, messages });
      return { onDidSendMessage: m => messages.push(m) };
    }
  });
  const seen = (index, match) => sessions[index]?.messages.some(match);
  const stopped = (index, reason) => until("linked replay stopped on " + reason, () =>
    seen(index, m => m.event === "stopped" && m.body.reason === reason));
  async function finished(index) {
    await until("linked replay end", () => seen(index, m => m.event === "terminated"));
    return sessions[index].messages.find(m => m.event === "exited")?.body.exitCode;
  }
  const original = fs.readFileSync(base);
  const bp = new vscode.SourceBreakpoint(new vscode.Location(vscode.Uri.file(right), new vscode.Position(3, 0)));
  try {
    await tools.update("compilerPath", wrapper(false), target);
    // 새 CLI와 새 확장: 첫 문장(시작 소스)에서 멈추고, 가져온 모듈의 중단점에서 그 파일의 원문·값을 본다.
    vscode.debug.addBreakpoints([bp]);
    let index = sessions.length;
    await vscode.commands.executeCommand("salus.replayRecording", project, { file: embedded });
    await stopped(index, "entry");
    let { session } = sessions[index];
    assert.notEqual(session.configuration.noDebug, true);
    assert.equal(session.configuration.program, entry);
    assert.equal(session.configuration.stopOnEntry, true);
    let frames = (await session.customRequest("stackTrace", { threadId: 1 })).stackFrames;
    assert.equal(frames[0].source.path, entry);
    await session.customRequest("continue", { threadId: 1 });
    await stopped(index, "breakpoint");
    frames = (await session.customRequest("stackTrace", { threadId: 1 })).stackFrames;
    assert.deepEqual(frames.map(f => [f.name, f.source.path, f.line]), [["ward.right::dose", right, 4], ["main", entry, 11]]);
    assert.equal((await session.customRequest("evaluate", { frameId: frames[0].id, expression: "n" })).result, "5");
    // 디스크 바이트가 재생에서 확인한 해시와 같으므로 스냅숏 참조가 아니라 그 파일 자체를 연다.
    assert.equal(frames[0].source.sourceReference || 0, 0);
    const shown = await vscode.workspace.openTextDocument(vscode.Uri.file(frames[0].source.path));
    assert.equal(shown.lineAt(3).text, fs.readFileSync(right, "utf8").split("\n")[3]);
    await assert.rejects(session.customRequest("salus/reload"), /read-only/);
    await session.customRequest("continue", { threadId: 1 });
    assert.equal(await finished(index), 0);
    // 종료 코드 0은 명령 채널이 닫혀 대조 없이 멈춘 세션과 구별되지 않으므로 어댑터는 일치했다고 주장하지 않는다.
    // 완주의 근거는 중단점을 지나 continue로 끝까지 진행한 이 세션의 흐름과 종료 코드 0이다.
    assert.ok(!seen(index, m => m.event === "output" && /Resuming live execution|not checked against the recording|Could not verify recording replay/.test(m.body.output)));
    assert.deepEqual(calls()[0], ["replay", embedded.fsPath, "--info", "--debug-sources", "1", "--summary"]);
    vscode.debug.removeBreakpoints([bp]);
    // 외부 입력 기록은 원래 입력으로 같은 패닉(ward/right.sal)에서 멈춘 뒤 종료 코드 1로 끝난다.
    index = sessions.length;
    await vscode.commands.executeCommand("salus.replayRecording", vscode.Uri.file(entry), { file: external, input });
    await stopped(index, "entry");
    ({ session } = sessions[index]);
    assert.equal(session.configuration.replayInput, input.fsPath);
    await session.customRequest("continue", { threadId: 1 });
    await stopped(index, "exception");
    frames = (await session.customRequest("stackTrace", { threadId: 1 })).stackFrames;
    assert.deepEqual([frames[0].source.path, frames[0].line], [right, 4]);
    await session.customRequest("continue", { threadId: 1 });
    assert.equal(await finished(index), 1);
    // 이미 아는 구성의 명시적 noDebug 시작은 디버거 없이 그대로 재생한다.
    index = sessions.length;
    assert.ok(await vscode.debug.startDebugging(vscode.workspace.getWorkspaceFolder(project), { name: "v2 noDebug",
      type: "salus", request: "launch", program: entry, replayFile: embedded.fsPath }, { noDebug: true }));
    assert.equal(await finished(index), 0);
    assert.ok(!seen(index, m => m.event === "stopped"));
    // 가져온 모듈을 고치면 프로그램 효과 전에 거부한다(종료 코드 2). 디버거 경로의 같은 거부는 launch 실패로 VS Code의
    // 모달 대화 상자를 열므로 여기서는 명시적 noDebug 구성으로 확인하고, 그 launch 응답은 Node 어댑터 시험이 확인한다.
    fs.writeFileSync(base, original.toString().replace("n * 2", "n * 3"));
    index = sessions.length;
    assert.ok(await vscode.debug.startDebugging(vscode.workspace.getWorkspaceFolder(project), { name: "v2 stale",
      type: "salus", request: "launch", program: entry, replayFile: embedded.fsPath }, { noDebug: true }));
    assert.equal(await finished(index), 2);
    fs.writeFileSync(base, original);
    // 인증에 실패한 기록은 이전 질의로 다시 묻지 않고 세션을 만들지 않는다.
    const forged = vscode.Uri.file(path.join(dir, "바뀐.salrec"));
    const bytes = fs.readFileSync(embedded.fsPath);
    bytes[bytes.length - 1] ^= 1;
    fs.writeFileSync(forged.fsPath, bytes, { mode: 0o600 });
    fs.rmSync(log, { force: true });
    index = sessions.length;
    await vscode.commands.executeCommand("salus.replayRecording", project, { file: forged });
    assert.deepEqual(calls(), [["replay", forged.fsPath, "--info", "--debug-sources", "1", "--summary"]]);
    assert.equal(sessions.length, index);
    // 이전 CLI와 새 확장: 요약·협상 질의를 차례로 문법 오류로 거부하면 이전 --info로 다시 묻고 v2를 noDebug로 재생한다.
    fs.rmSync(log, { force: true });
    await tools.update("compilerPath", wrapper(true), target);
    index = sessions.length;
    await vscode.commands.executeCommand("salus.replayRecording", project, { file: embedded });
    assert.equal(await finished(index), 0);
    assert.equal(sessions[index].session.configuration.noDebug, true);
    assert.ok(!seen(index, m => m.event === "stopped"), "an old CLI keeps the noDebug replay");
    assert.deepEqual(calls().slice(0, 3), [["replay", embedded.fsPath, "--info", "--debug-sources", "1", "--summary"],
      ["replay", embedded.fsPath, "--info", "--debug-sources", "1"], ["replay", embedded.fsPath, "--info"]]);
  } finally {
    vscode.debug.removeBreakpoints([bp]);
    fs.writeFileSync(base, original);
    await tools.update("compilerPath", priorCompiler, target);
    tracker.dispose();
  }
}

// 로컬 모듈을 연결한 프로그램을 기존 F5 시작 구성의 recordFile로 기록한다. program에 .salproj를 주면 그 entry가 시작
// 소스이고, 프로그램은 디버그 터미널에서 한 줄을 읽는다. 가져온 모듈의 중단점에서 멈춘 뒤 끝까지 계속한 세션은 재생할 수
// 있는 v2 기록이고, 같은 자리에서 중지(Stop)한 세션은 FD 3의 EOF로 끝나 관찰한 앞부분만 담은 중단 기록이다. 확장의
// 실행 기록 재생은 두 기록을 모두 디버거로 열며, 중단 기록은 저장한 끝에서 멈춘다.
async function checkLinkedDebugRecording(vscode, work, compiler) {
  const dir = path.join(work, "기록하는 디버그");
  fs.cpSync(path.join(repo, "tests/prototype/cases/recording/linked"), path.join(dir, "src"), { recursive: true });
  const project = vscode.Uri.file(path.join(dir, "기록.salproj"));
  fs.writeFileSync(project.fsPath, 'entry "src/app.sal";\n');
  const entry = path.join(dir, "src", "app.sal");
  const right = path.join(dir, "src", "ward", "right.sal");
  const complete = path.join(dir, "완주.salrec"), stopped = path.join(dir, "중지.salrec");
  const input = vscode.Uri.file(path.join(dir, "입력.txt"));
  fs.writeFileSync(input.fsPath, "synthetic-long\nunused tail\n");
  const folder = vscode.workspace.getWorkspaceFolder(project);
  const info = (file, extra = []) => JSON.parse(execFileSync(compiler, ["replay", file, "--info", ...extra], { encoding: "utf8" }));
  const quote = text => "'" + text.replace(/'/g, "'\\''") + "'";
  const sessions = [];
  const tracker = vscode.debug.registerDebugAdapterTrackerFactory("salus", {
    createDebugAdapterTracker(session) {
      const messages = [];
      sessions.push({ session, messages });
      return { onDidSendMessage: m => messages.push(m) };
    }
  });
  const seen = (index, match) => sessions[index]?.messages.some(match);
  const terminals = [];
  async function launch(recordFile) {
    const index = sessions.length;
    const before = new Set(vscode.window.terminals);
    assert.ok(await vscode.debug.startDebugging(folder, { type: "salus", request: "launch", name: "연결 기록 · " + path.basename(recordFile),
      program: project.fsPath, recordFile }));
    let terminal;
    await until("debug terminal of the recorded session", () =>
      (terminal = vscode.window.terminals.find(t => !before.has(t) && t.name === "Salus Debug - app.sal")));
    terminals.push(terminal);
    terminal.sendText("synthetic-long");
    await until("imported-file breakpoint of the recorded session", () => seen(index, m => m.event === "stopped"));
    const { session } = sessions[index];
    assert.equal(session.configuration.program, entry);
    assert.equal(session.configuration.recordFile, recordFile);
    const frames = (await session.customRequest("stackTrace", { threadId: 1 })).stackFrames;
    assert.deepEqual(frames.map(f => [f.name, f.source.path, f.line]), [["ward.right::dose", right, 4], ["main", entry, 11]]);
    assert.equal((await session.customRequest("evaluate", { frameId: frames[0].id, expression: "n" })).result, "5");
    return { index, session };
  }
  const bp = new vscode.SourceBreakpoint(new vscode.Location(vscode.Uri.file(right), new vscode.Position(3, 0)));
  const tools = vscode.workspace.getConfiguration("salus", project);
  const target = folder ? vscode.ConfigurationTarget.Workspace : vscode.ConfigurationTarget.Global;
  const priorCompiler = folder ? tools.inspect("compilerPath")?.workspaceValue : tools.inspect("compilerPath")?.globalValue;
  try {
    vscode.debug.addBreakpoints([bp]);
    const meta = { version: 2, engine: "mir", input: "external", events: 1, sources: 4 };
    // 끝까지 계속한 세션: 종료 코드 0, 재생할 수 있는 완주 기록이다. 어댑터는 저장 실패를 알리지 않는다.
    let run = await launch(complete);
    await run.session.customRequest("continue", { threadId: 1 });
    await until("recorded linked session finished", () => seen(run.index, m => m.event === "terminated") && fs.existsSync(complete));
    assert.equal(sessions[run.index].messages.find(m => m.event === "exited").body.exitCode, 0);
    assert.ok(!seen(run.index, m => m.event === "output" && /Could not save recording/.test(m.body.output)));
    assert.deepEqual(info(complete), { ...meta, debugger: false });
    assert.deepEqual(info(complete, ["--debug-sources", "1"]), { ...meta, debugger: true });
    assert.equal(execFileSync(compiler, ["replay", complete, "--input", input.fsPath, "--engine", "ast"], { encoding: "utf8" }),
      "read 14\n20\n40\n");
    // 같은 중단점에서 중지한 세션: 강제 종료 없이 끝나며 세션이 끝난 뒤 읽을 수 있는 중단 기록이 남는다.
    run = await launch(stopped);
    await vscode.debug.stopDebugging(run.session);
    await until("interrupted recording published after Stop", () =>
      seen(run.index, m => m.event === "terminated") && fs.existsSync(stopped));
    const interrupted = { ...meta, debugger: false, replayable: false, interrupted: true };
    const siteEnd = { kind: "site", sequence: "10", task: "1", revision: 1, source: 3, line: 4, column: 5 };
    const checkInterrupted = (file, fields) => {
      const expected = { ...interrupted, ...fields };
      assert.deepEqual(info(file), { ...expected, reloads: [] });
      assert.deepEqual(info(file, ["--debug-sources", "1"]), { ...expected, reloads: [] });
      assert.deepEqual(info(file, ["--debug-sources", "1", "--summary"]), { ...expected, reloadCount: 0 });
    };
    checkInterrupted(stopped, { end: siteEnd });
    assert.equal(sessions[run.index].messages.find(m => m.event === "exited").body.exitCode, 0);
    assert.deepEqual([fs.statSync(complete).mode & 0o777, fs.statSync(stopped).mode & 0o777], [0o600, 0o600]);
    // 프로그램이 디버그 터미널의 입력을 기다리는 동안 중지해도 처리계가 명령 채널의 EOF를 직접 보고 중단 기록을 게시한다
    // (강제 종료되면 파일이 생기지 않는다). 아무 입력도 소비하지 않았으므로 사건·입력이 없다.
    const waiting = path.join(dir, "입력 대기 중지.salrec");
    const waitingProgram = path.join(dir, "src", "waiting.sal");
    fs.writeFileSync(waitingProgram, 'module recorded.waiting;\nimport ward.left;\nimport ward.right;\nfn main() {\n' +
      '    io::println("waiting");\n    let line = io::read_line();\n    io::println(line);\n}\n');
    // 읽기 직전에 보이는 프롬프트와 읽기 사이트의 go까지 관찰한다. 명령 채널의 EOF는 그 go 뒤에 처리된다.
    const prompt = path.join(dir, "waiting.stdout"), commands = path.join(dir, "waiting.commands");
    const observer = path.join(dir, "observe waiting");
    fs.writeFileSync(observer, '#!/bin/bash\nif [ "$1" = debug ] && [ "$4" = ' + quote(waiting) + ' ]; then\n' +
      '  exec ' + quote(compiler) + ' "$@" > ' + quote(prompt) + ' 3< <(tee ' + quote(commands) + ' <&3)\nfi\n' +
      'exec ' + quote(compiler) + ' "$@"\n', { mode: 0o755 });
    await tools.update("compilerPath", observer, target);
    const waitingIndex = sessions.length;
    const before = new Set(vscode.window.terminals);
    assert.ok(await vscode.debug.startDebugging(folder, { type: "salus", request: "launch", name: "입력 대기 기록",
      program: waitingProgram, recordFile: waiting }));
    await until("debug terminal of the waiting session", () => {
      const terminal = vscode.window.terminals.find(t => !before.has(t) && t.name === "Salus Debug - waiting.sal");
      if (terminal) terminals.push(terminal);
      return terminal;
    });
    await until("program reaches its input read", () => fs.existsSync(prompt) && fs.readFileSync(prompt, "utf8") === "waiting\n" &&
      fs.existsSync(commands) && fs.readFileSync(commands, "utf8").split("\n").filter(line => line === "go").length === 3);
    await vscode.debug.stopDebugging(sessions[waitingIndex].session);
    await until("interrupted recording published while waiting for input", () => fs.existsSync(waiting) &&
      seen(waitingIndex, m => m.event === "terminated"));
    checkInterrupted(waiting, { input: "empty", events: 0,
      end: { kind: "input", sequence: "2", task: "1", revision: 1, source: 0, line: 6, column: 16 } });
    assert.equal(sessions[waitingIndex].messages.find(m => m.event === "exited").body.exitCode, 0);
    assert.equal(fs.readFileSync(prompt, "utf8"), "waiting\n");
    // 실행 기록 재생에서 요약 질의와 실제 재생 인수를 따로 확인한다.
    const log = path.join(dir, "replay calls.log");
    const wrapper = path.join(dir, "salus observer");
    fs.writeFileSync(wrapper, "#!/bin/sh\nif [ \"$1\" = replay ]; then for a in \"$@\"; do printf '%s\\037' \"$a\"; done >> " +
      quote(log) + "; printf '\\n' >> " + quote(log) + "; fi\nexec " + quote(compiler) + " \"$@\"\n", { mode: 0o755 });
    const calls = () => fs.existsSync(log) ? fs.readFileSync(log, "utf8").split("\n").filter(Boolean)
      .map(line => line.split("\x1f").slice(0, -1)) : [];
    await tools.update("compilerPath", wrapper, target);
    let index = sessions.length;
    await vscode.commands.executeCommand("salus.replayRecording", project, { file: vscode.Uri.file(stopped), input });
    await until("interrupted replay entry stop", () => seen(index, m => m.event === "stopped" && m.body.reason === "entry"));
    const replay = sessions[index].session;
    assert.notEqual(replay.configuration.noDebug, true);
    await replay.customRequest("continue", { threadId: 1 });
    await until("interrupted replay reaches the recorded end", () => seen(index, m => m.event === "stopped" && m.body.reason === "end"));
    const [endFrame] = (await replay.customRequest("stackTrace", { threadId: 1 })).stackFrames;
    assert.deepEqual([endFrame.name, endFrame.source.path, endFrame.line, endFrame.column], ["ward.right::dose", right, 4, 5]);
    await assert.rejects(replay.customRequest("continue", { threadId: 1 }), /The recorded session ended at this point/);
    await vscode.debug.stopDebugging(replay);
    await until("interrupted replay ends on Stop", () => seen(index, m => m.event === "terminated"));
    assert.equal(sessions[index].messages.find(m => m.event === "exited").body.exitCode, 128 + os.constants.signals.SIGTERM);
    const queried = file => ["replay", file, "--info", "--debug-sources", "1", "--summary"];
    const replayed = file => ["replay", file, "--source", entry, "--input", input.fsPath, "--debug", "--editor"];
    assert.deepEqual(calls(), [queried(stopped), replayed(stopped)]);
    // 완주 기록은 이 판의 CLI와 확장에서 디버거로 열리며, 기록할 때 멈춘 모듈의 같은 줄에서 다시 멈춘다.
    index = sessions.length;
    await vscode.commands.executeCommand("salus.replayRecording", project, { file: vscode.Uri.file(complete), input });
    await until("replayed entry stop", () => seen(index, m => m.event === "stopped" && m.body.reason === "entry"));
    const { session } = sessions[index];
    assert.notEqual(session.configuration.noDebug, true);
    await session.customRequest("continue", { threadId: 1 });
    await until("replayed module breakpoint", () => seen(index, m => m.event === "stopped" && m.body.reason === "breakpoint"));
    const [frame] = (await session.customRequest("stackTrace", { threadId: 1 })).stackFrames;
    assert.deepEqual([frame.source.path, frame.line], [right, 4]);
    await session.customRequest("continue", { threadId: 1 });
    await until("replay of the recorded debug session", () => seen(index, m => m.event === "terminated"));
    assert.equal(sessions[index].messages.find(m => m.event === "exited").body.exitCode, 0);
    assert.deepEqual(calls(), [queried(stopped), replayed(stopped), queried(complete), replayed(complete)]);
    // 중단·교체 필드가 replayable 없이 붙은 모순된 v2 응답은 열지 않는다. 다시 묻거나 입력을 묻거나 세션을 만들지 않는다.
    const contradictory = path.join(dir, "salus contradictory");
    for (const extra of [{ interrupted: true }, { reloadCount: 1 }, { reloads: [{ task: "1", revision: 1, line: 2, column: 1 }] }]) {
      fs.rmSync(log, { force: true });
      // 기록 메타데이터 질의(replay FILE --info ...)만 가로채 모순된 응답을 내고 한 번의 추가 쓰기로 기록한다. 린트·프로젝트
      // 검사 같은 그 밖의 호출은 실제 컴파일러로 넘긴다.
      fs.writeFileSync(contradictory, "#!/bin/sh\nif [ \"$1\" = replay ] && [ \"$3\" = --info ]; then\n" +
        "  line=; for a in \"$@\"; do line=\"$line$a$(printf '\\037')\"; done\n  printf '%s\\n' \"$line\" >> " + quote(log) + "\n" +
        "  printf '%s\\n' " + quote(JSON.stringify({ ...meta, debugger: true, ...extra })) + "\n  exit 0\nfi\n" +
        "exec " + quote(compiler) + " \"$@\"\n", { mode: 0o755 });
      await tools.update("compilerPath", contradictory, target);
      const count = sessions.length;
      await vscode.commands.executeCommand("salus.replayRecording", project, { file: vscode.Uri.file(complete) });
      assert.deepEqual(calls(), [["replay", complete, "--info", "--debug-sources", "1", "--summary"]], JSON.stringify(extra));
      assert.equal(sessions.length, count);
    }
  } finally {
    vscode.debug.removeBreakpoints([bp]);
    await tools.update("compilerPath", priorCompiler, target);
    for (const terminal of terminals) terminal.dispose();
    tracker.dispose();
  }
}

// 재시작한 VS Code에서 첫 호스트(checkLinkedScheduleDebugger)가 저장한 연결 패닉 증인을 .salproj의 저장한 스케줄
// 재현으로 다시 연다. 실제 확장의 디스크 저장 항목만 쓰며, 컴파일러 호출을 기록하는 래퍼로 재실행 전에 새 탐색이
// 없었음을 확인한다. 끝나면 목록의 삭제 항목으로 지워 이어지는 단일 소스 동적 구성 시험(checkReopenedProfile)이
// 이 항목을 고르지 않게 한다.
async function checkReopenedLinkedSchedule(vscode, work) {
  const { dir, entry, input, project: manifest, witness } = linkedScheduleTree(work);
  const project = vscode.Uri.file(manifest);
  const expected = JSON.parse(fs.readFileSync(witness, "utf8"));
  assert.equal(fs.readFileSync(input, "utf8"), LINKED_LEFT_INPUT, "the first host restored left.txt");
  await vscode.window.showTextDocument(await vscode.workspace.openTextDocument(project));
  const extension = vscode.extensions.getExtension("salus-lang.salus");
  await extension.activate();
  const folder = vscode.workspace.getWorkspaceFolder(project);
  const target = folder ? vscode.ConfigurationTarget.Workspace : vscode.ConfigurationTarget.Global;
  const tools = vscode.workspace.getConfiguration("salus", project);
  const prior = folder ? tools.inspect("compilerPath")?.workspaceValue : tools.inspect("compilerPath")?.globalValue;
  const bundled = path.join(extension.extensionPath, "bin", "salus");
  const real = tools.get("compilerPath", "").trim() || tools.get("lint.compilerPath", "").trim() ||
    (fs.existsSync(bundled) ? bundled : path.join(repo, "compiler/prototype/build/salus"));
  const log = path.join(dir, "reopened calls.log");
  const wrapper = path.join(dir, "salus reopened observer");
  const quote = text => "'" + text.replace(/'/g, "'\\''") + "'";
  fs.writeFileSync(wrapper, "#!/bin/sh\nfor a in \"$@\"; do printf '%s\\037' \"$a\"; done >> " + quote(log) +
    "; printf '\\n' >> " + quote(log) + "\nexec " + quote(real) + " \"$@\"\n", { mode: 0o755 });
  const calls = () => fs.existsSync(log) ? fs.readFileSync(log, "utf8").split("\n").filter(Boolean)
    .map(line => line.split("\x1f").slice(0, -1)) : [];
  const sessions = [];
  const tracker = vscode.debug.registerDebugAdapterTrackerFactory("salus", {
    createDebugAdapterTracker(session) {
      const messages = [];
      sessions.push({ session, messages });
      return { onDidSendMessage: m => messages.push(m) };
    }
  });
  let accept;
  try {
    await tools.update("compilerPath", wrapper, target);
    accept = setInterval(() => vscode.commands.executeCommand("workbench.action.acceptSelectedQuickOpenItem"), 150);
    try { await vscode.commands.executeCommand("salus.replaySavedSchedule", project); }
    finally { clearInterval(accept); }
    await until("reopened linked witness stopped on its panic", () =>
      sessions[0]?.messages.some(m => m.event === "stopped" && m.body.reason === "exception"));
    const { session, messages } = sessions[0];
    const config = session.configuration;
    // 리터럴 ${x}가 든 경로가 폴더(file:./…)·빈 창(file:///…) 표기에서 변수 치환 없이 실제 파일로 풀렸다.
    assert.deepEqual([config.program, config.scheduleInput], [entry, input]);
    assert.ok(entry.includes("${x}"));
    assert.deepEqual([config.schedulePath, config.scheduleFingerprint], [expected.schedulePath, expected.scheduleFingerprint]);
    assert.match(config.name, /- panic left\.sal line 3/);
    const [frame] = (await session.customRequest("stackTrace", { threadId: 1 })).stackFrames;
    assert.deepEqual([frame.name, frame.source.path, frame.line], ["lib.left::check", path.join(dir, "src/lib/left.sal"), 3]);
    assert.equal((await session.customRequest("evaluate", { expression: "count", frameId: frame.id })).result, "1");
    await session.customRequest("continue", { threadId: 1 });
    await until("reopened linked witness ended", () => messages.some(m => m.event === "terminated") &&
      vscode.debug.activeDebugSession?.id !== session.id);
    assert.equal(messages.find(m => m.event === "exited").body.exitCode, 1);
    assert.doesNotMatch(JSON.stringify(messages), /LINKED-EXPLORE-CANARY/);
    // 디버거는 저장한 토큰·지문·입력으로 열렸고, 그 앞에 탐색 질의는 한 번도 없었다.
    const debugCall = calls().find(args => args[0] === "debug");
    assert.ok(debugCall, JSON.stringify(calls()));
    for (const [option, value] of [["--schedule-path", expected.schedulePath], ["--expect-replay", expected.scheduleFingerprint],
      ["--input", input]]) assert.equal(debugCall[debugCall.indexOf(option) + 1], value);
    assert.ok(!calls().some(args => args.includes("--explore-schedules")), "replaying a saved witness does not explore again");
    // 목록의 삭제 항목으로 지운다.
    const removing = vscode.commands.executeCommand("salus.replaySavedSchedule", project);
    await sleep(400);
    await vscode.commands.executeCommand("workbench.action.quickOpenSelectNext");
    await vscode.commands.executeCommand("workbench.action.acceptSelectedQuickOpenItem");
    accept = setInterval(() => vscode.commands.executeCommand("workbench.action.acceptSelectedQuickOpenItem"), 150);
    try { await removing; } finally { clearInterval(accept); }
    assert.equal(sessions.length, 1, "deleting does not start a session");
    // 남은 항목이 없으면 명령은 목록 없이 안내만 하고 끝난다. 목록이 열리면 이 대기가 실패한다.
    let settled = false;
    vscode.commands.executeCommand("salus.replaySavedSchedule", project).then(() => { settled = true; });
    await until("the deleted witness is no longer offered", () => settled);
    assert.equal(sessions.length, 1);
  } finally {
    clearInterval(accept);
    if (sessions.some(s => s.session.id === vscode.debug.activeDebugSession?.id)) await vscode.debug.stopDebugging();
    await tools.update("compilerPath", prior, target);
    tracker.dispose();
  }
}

async function checkReopenedProfile(vscode, work) {
  const uri = vscode.Uri.file(path.join(work, "스케줄 경합.sal"));
  await vscode.window.showTextDocument(await vscode.workspace.openTextDocument(uri));
  await vscode.extensions.getExtension("salus-lang.salus").activate();
  const sessions = [];
  const ended = new Set();
  const termination = vscode.debug.onDidTerminateDebugSession(session => ended.add(session.id));
  const tracker = vscode.debug.registerDebugAdapterTrackerFactory("salus", {
    createDebugAdapterTracker(session) {
      const messages = [];
      sessions.push({session, messages});
      return {onDidSendMessage: m => messages.push(m)};
    }
  });
  async function finish(index) {
    await until("saved debugger outcome after restarting VS Code", () => sessions[index]?.messages.some(m =>
      m.event === "stopped" || m.event === "terminated" || (m.command === "launch" && !m.success)));
    const {session, messages} = sessions[index];
    assert.equal(messages.find(m => m.event === "stopped")?.body.reason, "exception", JSON.stringify({
      configuration: session.configuration, outcome: messages.filter(m => m.event === "stopped" || m.command === "launch")
    }));
    assert.match(session.configuration.scheduleFingerprint, /^v1\./);
    const {stackFrames} = await session.customRequest("stackTrace", {threadId: 1});
    assert.equal((await session.customRequest("evaluate", {expression: "count", frameId: stackFrames[0].id})).result, "1");
    await session.customRequest("continue", {threadId: 1});
    await until("saved session ended", () => messages.some(m => m.event === "terminated") &&
      ended.has(session.id) && vscode.debug.activeDebugSession?.id !== session.id);
    assert.equal(messages.find(m => m.event === "exited").body.exitCode, 1);
  }
  let accept;
  try {
    const direct = vscode.commands.executeCommand("salus.replaySavedSchedule", uri);
    accept = setInterval(() => vscode.commands.executeCommand("workbench.action.acceptSelectedQuickOpenItem"), 150);
    await until("persisted Salus configuration available", () => sessions.length > 0);
    clearInterval(accept);
    await direct;
    await finish(0);
    await vscode.window.showTextDocument(await vscode.workspace.openTextDocument(uri));
    const pick = vscode.commands.executeCommand("workbench.action.debug.selectandstart", "salus");
    accept = setInterval(() => vscode.commands.executeCommand("workbench.action.acceptSelectedQuickOpenItem"), 150);
    await until("dynamic saved configuration selected", () => sessions.length > 1);
    clearInterval(accept);
    await pick;
    await finish(1);
    await vscode.window.showTextDocument(await vscode.workspace.openTextDocument(uri));
    const folder = vscode.workspace.getWorkspaceFolder(uri);
    if (folder) {
      // 활성 동적 구성과 이름이 같은 영구 항목이 없으면, launch 파일을 다시 불러올 때
      // VS Code가 첫 번째 항목을 다시 선택한다.
      const launch = vscode.Uri.joinPath(folder.uri, ".vscode", "launch.json");
      const text = Buffer.from(await vscode.workspace.fs.readFile(launch)).toString("utf8");
      assert.ok(text.includes(sessions[1].session.configuration.scheduleFingerprint));
      assert.ok(text.includes("사용자가 편집 중인 설명"));
      const first = {type: "salus", request: "launch", name: "unrelated later launch", program: "case.sal", stopOnEntry: true};
      const updated = text.replace(/("configurations"\s*:\s*\[)/, (_, open) => open + JSON.stringify(first) + ",");
      await vscode.workspace.fs.writeFile(launch, Buffer.from(updated));
      await until("launch configuration reloaded", () => vscode.workspace.getConfiguration("launch", uri)
        .get("configurations", [])[0]?.name === first.name);
    }
    await vscode.commands.executeCommand("workbench.action.debug.start");
    await finish(2);
  } finally {
    clearInterval(accept);
    termination.dispose();
    tracker.dispose();
  }
}

async function checkMultipleDiagnostics(vscode, work) {
  const file = path.join(work, "피보나치.sal");
  const original = fs.readFileSync(path.join(repo, "examples/fibonacci.sal"), "utf8");
  fs.writeFileSync(file, original);
  const doc = await vscode.workspace.openTextDocument(vscode.Uri.file(file));
  const editor = await vscode.window.showTextDocument(doc);
  const findings = () => vscode.languages.getDiagnostics(doc.uri).filter(d => d.source === "Salus");
  const replace = text => editor.edit(edit =>
    edit.replace(new vscode.Range(doc.positionAt(0), doc.positionAt(doc.getText().length)), text));
  const first = original.replace("let small = fib(10);", "let small = ;");
  const both = first.replace("let largest = fib(46);", "let largest = ;");
  const expected = both.split("\n").flatMap((line, i) => line.includes("= ;") ? [i] : []);
  assert.ok(await replace(both));
  await until("two grammar errors in the same unsaved function", () => findings().length === 2);
  assert.deepEqual(findings().map(d => d.range.start.line), expected);
  assert.ok(findings().every(d => d.code === "E_SYNTAX" && doc.getText(d.range) === ";"));
  assert.equal(fs.readFileSync(file, "utf8"), original);
  const config = vscode.workspace.getConfiguration("salus.lint", doc.uri);
  const target = vscode.workspace.workspaceFolders?.length
    ? vscode.ConfigurationTarget.Workspace : vscode.ConfigurationTarget.Global;
  try {
    await config.update("maxErrors", 1, target);
    await until("one configured grammar error", () => findings().length === 1);
    await config.update("maxErrors", undefined, target);
    await until("both errors after restoring the limit", () => findings().length === 2);
    assert.ok(await replace(first));
    await until("only the unfixed line", () => findings().length === 1 && findings()[0].range.start.line === expected[0]);
    assert.ok(await replace(original));
    await until("all Fibonacci edits fixed", () => findings().length === 0);
    assert.ok(await doc.save());
  } finally {
    await config.update("maxErrors", undefined, target);
  }
}

// 관측된 초안 8개 각각의 E_SYNTAX에 대해 '모듈 선언 추가' 빠른 수정이 제공되어야 한다.
async function checkModuleFix(vscode, work) {
  const trials = path.join(repo, "review/ai-authoring/observed/original");
  const reviewed = path.join(work, "reviewed");
  fs.mkdirSync(reviewed);
  const docs = fs.readdirSync(trials, { withFileTypes: true }).filter(d => d.isDirectory());
  assert.equal(docs.length, 8);
  async function actionFor(doc) {
    let action;
    await until("module quick fix", async () => {
      const error = vscode.languages.getDiagnostics(doc.uri).find(d => d.source === "Salus" && d.code === "E_SYNTAX");
      if (!error) return false;
      const actions = await vscode.commands.executeCommand("vscode.executeCodeActionProvider", doc.uri, error.range, "quickfix");
      action = actions.find(a => a.title === "Add module declaration");
      return !!action;
    });
    return () => vscode.commands.executeCommand(action.command.command, ...action.command.arguments);
  }
  for (const { name } of docs) {
    const source = fs.readFileSync(path.join(trials, name, "draft.sal"), "utf8");
    const doc = await vscode.workspace.openTextDocument({ language: "salus", content: source });
    const editor = await vscode.window.showTextDocument(doc);
    const apply = await actionFor(doc);
    await apply();
    assert.equal(doc.getText(editor.selection), "demo");
    await editor.edit(edit => edit.replace(editor.selection, "study"));
    const corrected = "module study;\n" + source;
    assert.equal(doc.getText(), corrected);
    await apply();
    assert.equal(doc.getText(), corrected, "a stale quick fix cannot change the new version");
    fs.writeFileSync(path.join(reviewed, name + ".sal"), corrected);
    await vscode.commands.executeCommand("workbench.action.revertAndCloseActiveEditor");
  }
  const copy = vscode.Uri.file(path.join(work, "commented.sal"));
  const original = "// 😀 header\r\n/* 😀 */ fn main() {}\r\n";
  fs.writeFileSync(copy.fsPath, original);
  const doc = await vscode.workspace.openTextDocument(copy);
  await vscode.window.showTextDocument(doc);
  await (await actionFor(doc))();
  assert.equal(doc.getText(), original.replace("fn main", "module demo;\r\nfn main"));
  await until("module diagnostic cleared", () => !vscode.languages.getDiagnostics(copy).some(d => d.source === "Salus"));
  assert.equal(fs.readFileSync(copy.fsPath, "utf8"), original);
}

// 저장한 문서의 편집 버퍼를 시작 소스로, 디스크의 로컬 모듈과 함께 검사한다. 모듈의 진단은 그 모듈 파일에 두고
// 시작 문서에는 import 위치의 요약만 남긴다. 같은 모듈을 가져오는 두 문서가 진단을 함께 소유한다.
async function checkModuleLint(vscode, work) {
  const dir = path.join(work, "모듈 lint dir");
  fs.mkdirSync(path.join(dir, "lib"), { recursive: true });
  const library = vscode.Uri.file(path.join(dir, "lib", "util.sal"));
  const good = "module lib.util;\nexport fn twice(n: i32) -> i32 { n + n }\n";
  const bad = "module lib.util;\nexport fn twice(n: i32) -> i32 { let s = \"😀\"; true }\n";
  fs.writeFileSync(library.fsPath, bad);
  const entry = vscode.Uri.file(path.join(dir, "app.sal"));
  const other = vscode.Uri.file(path.join(dir, "other.sal"));
  // 주석 속 같은 철자가 실제 import보다 앞서거나, 실제 import 안에 주석이 있어도 요약은 실제 이름을 가리키고
  // 모듈 저장은 이 문서를 다시 검사해야 한다.
  const commented = "module other;\nimport /* normal comment */ lib.util;\nfn main() {}\n";
  fs.writeFileSync(entry.fsPath, "module app;\nfn main() { let stale = missing; }\n");
  fs.writeFileSync(other.fsPath, commented);
  const salus = uri => vscode.languages.getDiagnostics(uri).filter(d => d.source === "Salus");
  const doc = await vscode.workspace.openTextDocument(entry);
  const editor = await vscode.window.showTextDocument(doc);
  assert.ok(await editor.edit(edit => edit.replace(
    new vscode.Range(doc.positionAt(0), doc.positionAt(doc.getText().length)),
    "module app;\n// import lib.util;\nimport lib.util;\nfn main() {}")));
  assert.ok(doc.isDirty);
  await until("imported module diagnostic in its own file", () => salus(library).length === 1 && salus(entry).length === 1);
  const [inLibrary] = salus(library);
  const libraryLine = bad.split("\n")[1];
  assert.deepEqual([inLibrary.code, inLibrary.range.start.line, inLibrary.range.start.character],
    ["E_TYPE", 1, libraryLine.indexOf("true")]);
  const [summary] = salus(entry);
  assert.equal(summary.code, "E_TYPE");
  assert.equal(doc.getText(summary.range), "lib.util");
  assert.equal(summary.range.start.line, 2, "the summary marks the real import, not the comment");
  assert.equal(summary.relatedInformation[0].location.uri.toString(), library.toString());
  assert.ok(summary.relatedInformation[0].location.range.isEqual(inLibrary.range));
  const second = await vscode.workspace.openTextDocument(other);
  await until("second importer", () => salus(other).length === 1);
  const [commentedSummary] = salus(other);
  assert.equal(second.getText(commentedSummary.range), "lib.util");
  assert.deepEqual([commentedSummary.range.start.line, commentedSummary.range.start.character],
    [1, commented.split("\n")[1].indexOf("lib.util")]);
  assert.equal(salus(library).length, 1, "two importers report the same module error once");
  await vscode.languages.setTextDocumentLanguage(doc, "plaintext");
  await until("first importer closed", () => salus(entry).length === 0);
  assert.equal(salus(library).length, 1, "the remaining importer still owns the module diagnostic");
  // 모듈을 고쳐 저장하면 그 모듈을 가져오는 열린 문서도 다시 검사한다.
  const opened = await vscode.workspace.openTextDocument(library);
  const libraryEditor = await vscode.window.showTextDocument(opened);
  assert.ok(await libraryEditor.edit(edit => edit.replace(
    new vscode.Range(opened.positionAt(0), opened.positionAt(opened.getText().length)), good)));
  // 모듈 파일 자신의 검사는 main이 없다는 E_NAME을 따로 낼 수 있다. 여기서는 가져온 쪽이 보고한 E_TYPE만 본다.
  const reported = () => salus(library).filter(d => d.code === "E_TYPE");
  await until("dirty module hides disk-based diagnostics", () => reported().length === 0);
  assert.ok(await opened.save());
  await until("importer rechecked after saving the module", () => salus(other).length === 0 && reported().length === 0);
  await vscode.languages.setTextDocumentLanguage(second, "plaintext");
  await vscode.languages.setTextDocumentLanguage(opened, "plaintext");
}

async function checkProject(vscode, work) {
  const dir = path.join(work, "프로젝트 자료");
  fs.mkdirSync(dir);
  for (const name of ["traceability.salproj", "traceability.sal", "traceability.requirements.txt"])
    fs.copyFileSync(path.join(repo, "examples", name), path.join(dir, name));
  const uri = vscode.Uri.file(path.join(dir, "traceability.salproj"));
  const doc = await vscode.workspace.openTextDocument(uri);
  assert.equal(doc.languageId, "salus-project");
  const editor = await vscode.window.showTextDocument(doc);
  const end = doc.positionAt(doc.getText().length);
  await editor.edit(edit => edit.insert(end, 'entry "second.sal";'));
  const errors = () => vscode.languages.getDiagnostics(uri).filter(d => d.source === "Salus");
  await until("duplicate project entry", () => errors().some(d => d.code === "E_PROJECT"));
  await editor.edit(edit => edit.delete(new vscode.Range(end, doc.positionAt(doc.getText().length))));
  await until("corrected project", () => errors().length === 0);
  const exits = [];
  const listener = vscode.tasks.onDidEndTaskProcess(e => exits.push(e));
  try {
    for (const id of ["salus.runProject", "salus.verifyProject"]) {
      await vscode.commands.executeCommand(id, uri);
      await until(id, () => exits.length);
      const finished = exits.shift();
      assert.equal(finished.exitCode, 0);
      assert.equal(path.basename(finished.execution.task.execution.args.at(-1)),
        id === "salus.runProject" ? "traceability.sal" : "traceability.salproj");
    }
    const folder = vscode.workspace.getWorkspaceFolder(uri);
    assert.ok(await vscode.debug.startDebugging(folder, { type: "salus", name: "Project entry",
      request: "launch", program: uri.fsPath, stopOnEntry: true }));
    await until("project debugger on entry source", () =>
      vscode.debug.activeDebugSession?.configuration.program === path.join(dir, "traceability.sal"));
    await vscode.debug.stopDebugging(vscode.debug.activeDebugSession);
    await until("project debug ended", () => !vscode.debug.activeDebugSession);
  } finally { listener.dispose(); }
}

async function run() {
  const vscode = require("vscode");
  const work = process.env.SALUS_TEST_WORKSPACE;
  if (process.env.SALUS_TEST_REOPEN === "1") {
    await checkReopenedLinkedSchedule(vscode, work);
    await checkReopenedProfile(vscode, work);
    await checkRecording(vscode, work, undefined, true);
    fs.writeFileSync(path.join(work, "reopened"), "passed");
    return;
  }
  await checkMultipleDiagnostics(vscode, work);
  await checkProject(vscode, work);
  await checkModuleFix(vscode, work);
  await checkModuleLint(vscode, work);
  if (process.env.SALUS_TEST_SINGLE === "1") {
    assert.equal(vscode.workspace.workspaceFolders?.length || 0, 0);
    const extension = vscode.extensions.getExtension("salus-lang.salus");
    await extension.activate();
    assert.equal(fs.realpathSync(extension.extensionPath), fs.realpathSync(process.env.SALUS_TEST_EXTENSION));
    await checkRunAndBuild(vscode, work, extension);
    fs.writeFileSync(path.join(work, "passed"), extension.packageJSON.version);
    return;
  }
  assert.equal(fs.realpathSync(vscode.workspace.workspaceFolders[0].uri.fsPath), fs.realpathSync(work));
  assert.ok(vscode.workspace.isTrusted);
  const file = path.join(work, "case.sal");
  const original = fs.readFileSync(file, "utf8");
  const doc = await vscode.workspace.openTextDocument(vscode.Uri.file(file));
  assert.equal(doc.languageId, "salus");
  const editor = await vscode.window.showTextDocument(doc);
  const diagnostics = () => vscode.languages.getDiagnostics(doc.uri).filter(d => d.source === "Salus");
  const has = code => diagnostics().length === 1 && diagnostics()[0].code === code;
  const replace = async text => {
    const range = new vscode.Range(doc.positionAt(0), doc.positionAt(doc.getText().length));
    assert.ok(await editor.edit(edit => edit.replace(range, text)));
  };

  await until("E_UNIT on open", () => has("E_UNIT"));
  const extension = vscode.extensions.getExtension("salus-lang.salus");
  assert.ok(extension.isActive);
  assert.equal(fs.realpathSync(extension.extensionPath), fs.realpathSync(process.env.SALUS_TEST_EXTENSION));
  assert.equal(diagnostics()[0].severity, vscode.DiagnosticSeverity.Error);
  assert.equal(diagnostics()[0].range.start.line, 4);
  assert.equal(diagnostics()[0].range.start.character, 21);
  assert.equal(doc.getText(diagnostics()[0].range), "+");

  await replace(original.replace("mass + elapsed", "mass / elapsed"));
  await until("unsaved correction", () => diagnostics().length === 0);
  assert.ok(doc.isDirty);
  assert.equal(fs.readFileSync(file, "utf8"), original);
  const unicodeLine = '    io::println("😀한"); let bad = missing;';
  await replace(original.replace("    io::println(mass + elapsed);", unicodeLine));
  await until("unsaved E_NAME", () => has("E_NAME"));
  assert.equal(diagnostics()[0].range.start.character, unicodeLine.indexOf("missing"));
  await vscode.commands.executeCommand("salus.lintDocument");
  assert.ok(has("E_NAME"));

  const other = await vscode.workspace.openTextDocument({ language: "salus", content: original });
  await until("independent untitled diagnostic", () =>
    vscode.languages.getDiagnostics(other.uri).some(d => d.source === "Salus" && d.code === "E_UNIT"));
  assert.ok(other.isUntitled && has("E_NAME"));

  const config = vscode.workspace.getConfiguration("salus.lint", doc.uri);
  const target = vscode.ConfigurationTarget.Workspace;
  await config.update("enabled", false, target);
  await until("lint disabled", () => diagnostics().length === 0);
  await vscode.commands.executeCommand("salus.lintDocument");
  assert.equal(diagnostics().length, 0);
  await config.update("enabled", true, target);
  await until("lint re-enabled", () => has("E_NAME"));
  const compiler = config.get("compilerPath");
  await config.update("compilerPath", path.join(work, "missing checker"), target);
  await until("missing checker warning", () => has("lint.compiler"));
  assert.equal(diagnostics()[0].severity, vscode.DiagnosticSeverity.Warning);
  await config.update("compilerPath", compiler, target);
  await until("checker restored", () => has("E_NAME"));
  const branches = fs.readFileSync(path.join(repo, "examples/branches.sal"), "utf8");
  await replace(branches.replace("if n > 0", "if n"));
  await until("non-boolean if condition", () => has("E_TYPE"));
  assert.equal(doc.getText(diagnostics()[0].range), "n");
  await replace(branches);
  await until("valid branches", () => diagnostics().length === 0);
  const logical = "module conditions; fn main() { let n: i32 = 0; let active = n != 0 && 8 / n > 1; }";
  await replace(logical.replace("8 / n > 1", "7"));
  await until("boolean operand in the unsaved buffer", () => has("E_TYPE"));
  assert.equal(doc.getText(diagnostics()[0].range), "7");
  await replace(logical);
  await until("corrected short-circuit expression", () => diagnostics().length === 0);
  const contracts = fs.readFileSync(path.join(repo, "examples/contracts.sal"), "utf8");
  await replace(contracts.replace("post(result: result >= 0)", "post(result: result)"));
  await until("non-boolean postcondition", () => has("E_TYPE"));
  const predicate = diagnostics()[0].range.start;
  assert.equal(doc.lineAt(predicate.line).text.slice(predicate.character), "result)");
  await replace(contracts);
  await until("valid contracts", () => diagnostics().length === 0);
  const arrays = fs.readFileSync(path.join(repo, "examples/arrays.sal"), "utf8");
  await replace(arrays.replace("samples[index]", "samples[true]"));
  await until("non-integer array index", () => has("E_TYPE"));
  const index = diagnostics()[0].range.start;
  assert.equal(doc.lineAt(index.line).text.slice(index.character), "true]");
  await replace(arrays);
  await until("valid array access", () => diagnostics().length === 0);
  const guards = fs.readFileSync(path.join(repo, "examples/guards.sal"), "utf8");
  await replace(guards.replace("io::println(owner.label)", "io::println(first.label)"));
  await until("use after moving a guard", () => has("E_MOVE"));
  const moved = diagnostics()[0].range.start;
  assert.ok(doc.lineAt(moved.line).text.slice(moved.character).startsWith("first.label"));
  await replace(guards);
  await until("valid owner", () => diagnostics().length === 0);
  const channel = fs.readFileSync(path.join(repo, "examples/channel.sal"), "utf8");
  await replace(channel.replace("ch.send(value)", "ch.send(true)"));
  await until("wrong channel payload", () => has("E_TYPE"));
  const payload = diagnostics()[0].range.start;
  assert.ok(doc.lineAt(payload.line).text.slice(payload.character).startsWith("true"));
  await replace(channel);
  await until("valid async channel program", () => diagnostics().length === 0);
  const jobs = fs.readFileSync(path.join(repo, "examples/cpu_jobs.sal"), "utf8");
  await replace(jobs.replace("in tile {", "in true {"));
  await until("array for diagnostic on the iterable", () => diagnostics().some(d => d.message.includes("expects a fixed array")));
  const iterable = diagnostics().find(d => d.message.includes("expects a fixed array")).range.start;
  assert.ok(doc.lineAt(iterable.line).text.slice(iterable.character).startsWith("true"));
  await replace(jobs.replace("task::Priority::High", "task::Priority::Urgent"));
  await until("invalid CPU job priority", () => diagnostics().some(d => d.message.includes("unknown job priority")));
  await replace(jobs);
  await until("valid concurrent tasks and prioritized CPU jobs", () => diagnostics().length === 0);
  const ranges = fs.readFileSync(path.join(repo, "review/thread-pool/tile_jobs.sal"), "utf8");
  await replace(ranges.replace("0..jobs", "0..true"));
  await until("range end type in the unsaved buffer", () => diagnostics().some(d => d.message.includes("range end expects i32")));
  const bound = diagnostics().find(d => d.message.includes("range end expects i32")).range.start;
  assert.ok(doc.lineAt(bound.line).text.slice(bound.character).startsWith("true"));
  await replace(ranges);
  await until("typed ranges captured by CPU jobs", () => diagnostics().length === 0);
  const timeout = fs.readFileSync(path.join(repo, "examples/timeout.sal"), "utf8");
  await replace(timeout.replace("timeout_at(3", "timeout_at(true"));
  await until("invalid timer deadline", () => has("E_TYPE"));
  const deadline = diagnostics()[0].range.start;
  assert.ok(doc.lineAt(deadline.line).text.slice(deadline.character).startsWith("true"));
  await replace(timeout);
  await until("valid timed scope", () => diagnostics().length === 0);
  const atomic = fs.readFileSync(path.join(repo, "examples/atomic.sal"), "utf8");
  await replace(atomic.replace("cell.store(1)", "cell.store(true)"));
  await until("invalid atomic store", () => has("E_TYPE"));
  const stored = diagnostics()[0].range.start;
  assert.ok(doc.lineAt(stored.line).text.slice(stored.character).startsWith("true"));
  await replace(atomic);
  await until("valid atomic program and i32 entry result", () => diagnostics().length === 0);
  await replace(original);
  assert.ok(await doc.save());
  await until("E_UNIT on save", () => has("E_UNIT"));
  await vscode.languages.setTextDocumentLanguage(doc, "plaintext");
  await until("previous language's diagnostics removed", () => diagnostics().length === 0);
  await checkRunAndBuild(vscode, work, extension);
  fs.writeFileSync(path.join(work, "passed"), extension.packageJSON.version);
}

if (require.main === module) {
  const app = process.argv[2];
  assert.ok(app, "Pass the path to the VS Code desktop executable.");
  const extension = path.resolve(process.argv[3] || extensionRoot);
  const single = process.argv[4] === "--single";
  const prototype = path.join(repo, "compiler/prototype");
  execFileSync("make", ["-C", prototype], { stdio: "inherit" });
  // 짧은 프로필 경로는 macOS 확장 호스트의 Unix 소켓에도 들어맞는다.
  const temp = fs.mkdtempSync(path.join(process.platform === "darwin" ? "/tmp" : os.tmpdir(), "svlint-"));
  try {
    const work = path.join(temp, "workspace");
    fs.mkdirSync(path.join(work, ".vscode"), { recursive: true });
    fs.copyFileSync(path.join(repo, "tests/prototype/cases/unit.sal"), path.join(work, "case.sal"));
    const binary = process.platform === "win32" ? "salus.exe" : "salus";
    const bundled = path.join(extension, "bin", binary);
    const settings = { "salus.lint.compilerPath": fs.existsSync(bundled) ? bundled : path.join(prototype, "build", binary),
      "files.autoSave": "off" };
    const profile = path.join(temp, "profile/User/settings.json");
    fs.mkdirSync(path.dirname(profile), { recursive: true });
    // 편집기 동작은 포커스된 코드 편집기를 대상으로 한다. 새 작업 공간은 채팅 입력에 포커스가 간 상태로 열릴 수 있다.
    fs.writeFileSync(profile, JSON.stringify({ ...(single ? settings : {}),
      "workbench.secondarySideBar.defaultVisibility": "hidden" }));
    if (!single) fs.writeFileSync(path.join(work, ".vscode/settings.json"), JSON.stringify(settings));
    const env = { ...process.env, SALUS_TEST_WORKSPACE: work, SALUS_TEST_EXTENSION: extension,
      XDG_STATE_HOME: path.join(temp, "private-state"), SALUS_TEST_SINGLE: single ? "1" : "0" };
    delete env.ELECTRON_RUN_AS_NODE;
    delete env.VSCODE_IPC_HOOK_CLI;
    const linuxCiFlags = process.platform === "linux" && (process.env.CI || process.env.SALUS_VSCODE_NO_SANDBOX === "1")
      ? ["--no-sandbox", "--disable-gpu", "--disable-dev-shm-usage"] : [];
    const args = [...linuxCiFlags, "--disable-updates", "--disable-workspace-trust", "--skip-welcome",
      "--skip-release-notes", "--user-data-dir=" + path.join(temp, "profile"),
      "--extensions-dir=" + path.join(temp, "extensions"), "--extensionDevelopmentPath=" + extension,
      "--extensionTestsPath=" + __filename, single ? path.join(work, "case.sal") : work];
    const timeoutMs = Number(process.env.SALUS_EDITOR_TEST_TIMEOUT_MS || 180000);
    for (const reopen of ["0", "1"]) {
      const result = spawnSync(app, args, { stdio: "inherit", timeout: timeoutMs, env: {...env, SALUS_TEST_REOPEN: reopen} });
      if (result.error) throw result.error;
      assert.equal(result.status, 0, "VS Code extension host failed (reopen=" + reopen + ")");
    }
    const study = path.join(repo, "review", "ai-authoring");
    execFileSync("python3", ["-IB", path.join(study, "replay.py"), path.join(study, "observed", "original"),
      "--salus", settings["salus.lint.compilerPath"], "--reviewed", path.join(work, "reviewed"), "--require-pass"]);
    assert.equal(fs.readFileSync(path.join(work, "passed"), "utf8"), require("../package.json").version);
    assert.equal(fs.readFileSync(path.join(work, "reopened"), "utf8"), "passed");
    console.log("Salus Test Explorer, formatting, navigation, lint, interactive REPL, AST/MIR execution, native builds, launch profiles, encrypted record/replay (v1 and linked v2 debugger, old-CLI v2 noDebug, recorded linked F5 sessions completed and stopped), hot reload, data breakpoints, linked schedule results debugged, saved, reopened after restarting VS Code and deleted (old-CLI noDebug kept), linked multi-file and MIR debugging with linked hot reload passed in the VS Code extension host.");
  } finally {
    fs.rmSync(temp, { recursive: true, force: true });
  }
}

module.exports = { run };
