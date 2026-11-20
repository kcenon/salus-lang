const assert = require("node:assert/strict");
const { spawn } = require("node:child_process");
const { once } = require("node:events");
const path = require("node:path");
const test = require("node:test");
const { TextDocument } = require("vscode-languageserver-textdocument");
const { createMessageConnection, StreamMessageReader, StreamMessageWriter, CancellationTokenSource } =
  require("vscode-jsonrpc/node");

const compiler = process.env.SALUS_TEST_COMPILER || path.resolve(__dirname, "../../../compiler/prototype/build/salus");
const server = process.env.SALUS_TEST_LANGUAGE_SERVER || path.resolve(__dirname, "../src/language-server.cjs");
const uri = "file:///workspace/%ED%95%9C%EA%B8%80%20scratch.sal";
const textDocument = { uri };

async function connect(t, { resolve, hierarchical = true } = {}) {
  const child = spawn(process.execPath, [server, "--stdio"], { stdio: ["pipe", "pipe", "pipe"] });
  const exited = once(child, "exit");
  const rpc = createMessageConnection(new StreamMessageReader(child.stdout), new StreamMessageWriter(child.stdin));
  let stderr = "";
  child.stderr.setEncoding("utf8").on("data", chunk => { stderr += chunk; });
  const warnings = [];
  rpc.onNotification("window/logMessage", msg => warnings.push(msg.message));
  if (resolve) rpc.onRequest("salus/resolveCompiler", resolve);
  rpc.listen();
  t.after(async () => {
    try {
      await rpc.sendRequest("shutdown");
      await rpc.sendNotification("exit");
      const [code] = await exited;
      assert.equal(code, 0, stderr);
      assert.doesNotMatch(stderr + warnings.join(""), /PRIVATE-SENTINEL/);
    } finally {
      rpc.dispose();
      child.kill();
    }
  });
  const { capabilities } = await rpc.sendRequest("initialize", {
    processId: process.pid, rootUri: null,
    capabilities: { textDocument: { documentSymbol: { hierarchicalDocumentSymbolSupport: hierarchical } } },
    initializationOptions: resolve ? { clientResolvesCompiler: true } : { compilerPath: compiler }
  });
  assert.equal(capabilities.positionEncoding, "utf-16");
  assert.equal(capabilities.textDocumentSync.change, 2);
  for (const feature of ["hoverProvider", "definitionProvider", "referencesProvider", "documentSymbolProvider",
    "documentFormattingProvider"])
    assert.equal(capabilities[feature], true);
  await rpc.sendNotification("initialized", {});
  return {
    rpc, warnings,
    open: (text, version = 1) => rpc.sendNotification("textDocument/didOpen", {
      textDocument: { uri, languageId: "salus", version, text } }),
    change: (version, ...contentChanges) => rpc.sendNotification("textDocument/didChange", {
      textDocument: { uri, version }, contentChanges }),
    ask: (name, params = {}, token) => rpc.sendRequest("textDocument/" + name,
      { textDocument, ...params }, ...(token ? [token] : [])),
  };
}

function position(lines, line, text, within = 0) {
  const start = lines[line].indexOf(text);
  assert.notEqual(start, -1);
  return { line, character: start + within };
}
function deferred() {
  let resolve;
  const promise = new Promise(done => { resolve = done; });
  return { promise, resolve };
}

// 오래된 버전의 위치를 새 버퍼에 쓰지 않도록 같은 문서의 버전과 UTF-16 위치를 함께 검사한다.
test("module repair uses the requested open document version and its UTF-16 position", async t => {
  const ls = await connect(t);
  const hint = version => ls.rpc.sendRequest("salus/missingModule", { uri, version });
  const prefix = "/* 😀 */ ";
  await ls.open(prefix + "fn main() {}");
  assert.deepEqual(await hint(1), { line: 0, character: prefix.length });
  await ls.change(2, { text: "module demo; fn main() {}" });
  assert.equal(await hint(1), null);
  assert.equal(await hint(2), null);
});

test("stdio navigation uses checked bindings, fields, type annotations and safe hovers", { timeout: 15000 }, async t => {
  const ls = await connect(t);
  const lines = ["\ufeffmodule live; /* 한😀 */ struct Dose { mg: f64[mg]; }",
    "fn get(d: [Dose;1]) -> f64[mg] {",
    "  let mg = d[0].mg;",
    "  let box = { let mg = mg + 1[mg]; Dose { mg } };",
    '  let hidden = f"PRIVATE-SENTINEL {mg}";',
    "  box.mg", "}", "async fn child() {}",
    "async fn launch() { task::scope(async |s| { s.spawn(child()); }).await; }",
    "fn check(n: i32) -> i32 post(result: result == n) { n }"];
  await ls.open(lines.join("\r\n"));
  const ask = (method, line, word, i = 0, extra) => ls.ask(method, { position: position(lines, line, word, i), ...extra });
  const outline = await ls.ask("documentSymbol");
  assert.deepEqual(outline.map(s => s.name), ["Dose", "get", "child", "launch", "check"]);
  assert.deepEqual(outline[0].children.map(s => s.name), ["mg"]);
  assert.deepEqual(outline[0].selectionRange.start, position(lines, 0, "Dose"));
  assert.equal(outline[1].range.end.line, 6);
  assert.deepEqual((await ask("definition", 1, "Dose")).map(d => d.range.start), [position(lines, 0, "Dose")]);
  assert.deepEqual((await ask("definition", 3, "mg +")).map(d => d.range.start), [position(lines, 2, "mg =")]);
  const shorthand = await ask("definition", 3, "mg }");
  assert.deepEqual(shorthand.map(d => d.range.start), [position(lines, 0, "mg:"), position(lines, 3, "mg =")]);
  assert.ok(shorthand.every(loc => loc.uri === uri));
  assert.equal((await ask("hover", 3, "mg }")).contents.value, "let mg: f64[mg]");
  assert.equal((await ask("hover", 5, "box")).contents.value, "let box: Dose");
  assert.equal(await ask("hover", 4, "PRIVATE-SENTINEL"), null);
  assert.deepEqual((await ask("definition", 8, "s.spawn")).map(d => d.range.start), [position(lines, 8, "|s|", 1)]);
  assert.deepEqual((await ask("definition", 9, "result ==")).map(d => d.range.start), [position(lines, 9, "result:")]);
  for (const includeDeclaration of [false, true]) {
    const refs = await ask("references", 0, "mg:", 0, { context: { includeDeclaration } });
    assert.deepEqual(refs.map(r => r.range.start), [
      ...(includeDeclaration ? [position(lines, 0, "mg:")] : []), position(lines, 2, ".mg", 1),
      position(lines, 3, "mg }"), position(lines, 5, ".mg", 1)
    ]);
  }
  assert.doesNotMatch(JSON.stringify(outline), /PRIVATE-SENTINEL/);
  await ls.change(2, { range: { start: position(lines, 3, "let box", 4), end: position(lines, 3, "let box", 7) },
    text: "fresh" }, { range: { start: position(lines, 5, "box"), end: position(lines, 5, "box", 3) }, text: "fresh" });
  assert.equal((await ls.ask("hover", { position: { line: 5, character: 2 } })).contents.value, "let fresh: Dose");
  await ls.rpc.sendNotification("textDocument/didClose", { textDocument });
  assert.deepEqual(await ls.ask("documentSymbol"), []);
});

test("stale edits, request cancellation and tool changes cannot reuse an old symbol snapshot", { timeout: 15000 }, async t => {
  const started = deferred(), release = deferred();
  let calls = 0;
  const ls = await connect(t, { hierarchical: false, resolve: async () => {
    if (++calls === 1) { started.resolve(); await release.promise; }
    return compiler;
  }});
  await ls.open("module first; fn before() {}");
  const cancellation = new CancellationTokenSource();
  const one = ls.ask("hover", { position: { line: 0, character: 17 } }, cancellation.token);
  const stale = ls.ask("documentSymbol");
  await started.promise;
  cancellation.cancel();
  assert.equal(await one, null);
  await ls.change(2, { text: "module second; struct Next { member: str; }" });
  const next = await ls.ask("documentSymbol");
  assert.deepEqual(next.map(x => x.name), ["Next", "member"]);
  assert.equal(next[1].containerName, "Next");
  assert.equal(next[0].location.uri, uri);
  assert.deepEqual(await stale, []);
  release.resolve();
  await ls.ask("definition", { position: { line: 0, character: 23 } });
  assert.equal(calls, 2);
  await ls.rpc.sendNotification("salus/configurationChanged");
  await ls.ask("documentSymbol");
  assert.equal(calls, 3);
  await ls.rpc.sendNotification("textDocument/didClose", { textDocument });
  await ls.open("module reopened; fn new_name() {}");
  assert.deepEqual((await ls.ask("documentSymbol")).map(x => x.name), ["new_name"]);
  assert.equal(calls, 4);
});

test("a failed compiler can recover on the same version without exposing its stderr", { timeout: 15000 }, async t => {
  let calls = 0;
  const ls = await connect(t, { resolve: () => ++calls === 1 ? "/missing/PRIVATE-SENTINEL" : compiler });
  await ls.open("module ok; fn restored() {}");
  assert.deepEqual(await ls.ask("documentSymbol"), []);
  assert.deepEqual((await ls.ask("documentSymbol")).map(s => s.name), ["restored"]);
  assert.equal(calls, 2);
  assert.equal(ls.warnings.length, 1);
});

test("document formatting returns minimal UTF-16 edits, follows indentation and preserves literal bytes", async t => {
  const ls = await connect(t);
  const prefix = "// 그대로 😀\r\nmodule fmt;\r\n\r\nfn main() {\r\n";
  const text = prefix + 'let x=f"😀 { 2 + 3 }";\r\n}\r\n';
  await ls.open(text);
  const opts = { options: { tabSize: 2, insertSpaces: true } };
  const edits = await ls.ask("formatting", opts);
  assert.equal(edits.length, 1);
  assert.deepEqual(edits[0].range.start, { line: 4, character: 0 });
  const doc = TextDocument.create(uri, "salus", 1, text);
  const formatted = TextDocument.applyEdits(doc, edits);
  assert.equal(formatted, prefix + '  let x = f"😀 { 2 + 3 }";\r\n}\r\n');
  await ls.change(2, { text: formatted });
  assert.deepEqual(await ls.ask("formatting", opts), []);
  const tabEdits = await ls.ask("formatting", { options: { tabSize: 8, insertSpaces: false } });
  assert.equal(TextDocument.applyEdits(TextDocument.create(uri, "salus", 2, formatted), tabEdits),
    formatted.replace("  let", "\tlet"));
  await ls.change(3, { text: 'module x;fn broken() { let s = "PRIVATE-SENTINEL' });
  assert.deepEqual(await ls.ask("formatting", opts), []);
  assert.deepEqual(ls.warnings, []);
});

test("formatting cancels hung compiler lookups on edits, close, config changes and client cancellation",
  { timeout: 15000 }, async t => {
    let gate;
    const ls = await connect(t, { resolve: async () => {
      if (gate) {
        const current = gate;
        gate = undefined;
        current.started.resolve();
        await current.finish.promise;
      }
      return compiler;
    } });
    const source = "module x;fn main(){}";
    await ls.open(source);
    const options = { options: { insertSpaces: true, tabSize: 4 } };
    for (const action of ["navigation", "change", "close", "config", "cancel"]) {
      const waiting = gate = { started: deferred(), finish: deferred() };
      const token = new CancellationTokenSource();
      const pending = ls.ask("formatting", options, token.token);
      await waiting.started.promise;
      if (action === "navigation") {
        assert.equal((await ls.ask("documentSymbol"))[0].name, "main");
        waiting.finish.resolve();
        assert.equal((await pending).length, 1);
        token.dispose();
        continue;
      }
      if (action === "change") await ls.change(2, { text: source + " " });
      if (action === "close") {
        await ls.rpc.sendNotification("textDocument/didClose", { textDocument });
        await ls.open(source, 2);
      }
      if (action === "config") await ls.rpc.sendNotification("salus/configurationChanged");
      if (action === "cancel") token.cancel();
      assert.deepEqual(await pending, []);
      waiting.finish.resolve();
      token.dispose();
    }
    assert.equal((await ls.ask("formatting", options)).length, 1);
    assert.deepEqual(ls.warnings, []);
  });

test("a tool that exits successfully with no format response cannot erase a buffer", async t => {
  const ls = await connect(t, { resolve: () => "/usr/bin/true" });
  await ls.open('module app;fn main(){let s="PRIVATE-SENTINEL";}');
  for (let i = 0; i < 2; ++i) assert.deepEqual(await ls.ask("formatting", { options: {} }), []);
  assert.equal(ls.warnings.length, 1);
});
