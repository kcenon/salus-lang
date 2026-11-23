const assert = require("node:assert/strict");
const { spawn } = require("node:child_process");
const { once } = require("node:events");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const { pathToFileURL } = require("node:url");
const test = require("node:test");
const { TextDocument } = require("vscode-languageserver-textdocument");
const { createMessageConnection, StreamMessageReader, StreamMessageWriter, CancellationTokenSource } =
  require("vscode-jsonrpc/node");

const compiler = process.env.SALUS_TEST_COMPILER || path.resolve(__dirname, "../../../compiler/prototype/build/salus");
const server = process.env.SALUS_TEST_LANGUAGE_SERVER || path.resolve(__dirname, "../src/language-server.cjs");
const uri = "file:///workspace/%ED%95%9C%EA%B8%80%20scratch.sal";
const textDocument = { uri };

async function connect(t, { resolve, hierarchical = true, documentUri = uri, env } = {}) {
  const child = spawn(process.execPath, [server, "--stdio"], { env, stdio: ["pipe", "pipe", "pipe"] });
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
  const target = { uri: documentUri };
  return {
    rpc, warnings,
    open: (text, version = 1) => rpc.sendNotification("textDocument/didOpen", {
      textDocument: { ...target, languageId: "salus", version, text } }),
    change: (version, ...contentChanges) => rpc.sendNotification("textDocument/didChange", {
      textDocument: { ...target, version }, contentChanges }),
    ask: (name, params = {}, token) => rpc.sendRequest("textDocument/" + name,
      { textDocument: target, ...params }, ...(token ? [token] : [])),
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

test("stdio navigation uses the live buffer and saved transitive modules from the project root", { skip: process.platform === "win32" }, async t => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "salus navigation "));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  const src = path.join(dir, "src"), checks = path.join(dir, "checks");
  const parts = path.join(src, "ward"), name = path.join(checks, "sample.sal");
  const manifest = path.join(dir, "program.salproj"), tool = path.join(dir, "salus"), queries = path.join(dir, "queries");
  const quote = s => "'" + s.replaceAll("'", "'\\''") + "'";
  const install = (comment = "") => fs.writeFileSync(tool, `#!/bin/sh\n${comment}\n` +
    `if [ "$1" = project ]; then printf '%s\n' "$2" >> ${quote(queries)}; fi\n` +
    `exec ${quote(compiler)} "$@"\n`, { mode: 0o755 });
  install();
  fs.mkdirSync(parts, { recursive: true });
  fs.mkdirSync(checks);
  fs.writeFileSync(name, "module checks; fn saved_only() {}\n");
  fs.writeFileSync(manifest, 'entry "src/entry.sal"; checks "checks";\n');
  const manifestTime = new Date(1700000000000);
  fs.utimesSync(manifest, manifestTime, manifestTime);
  fs.writeFileSync(path.join(src, "entry.sal"), "module entry; fn main() {}\n");
  fs.writeFileSync(path.join(parts, "outer.sal"), "module ward.outer; import ward.inner; " +
    "export fn make() -> inner::Dose { inner::make() }\n");
  const inner = path.join(parts, "inner.sal");
  const library = (type, value) => `module ward.inner; export struct Dose { export value: ${type}; } ` +
    `export fn make() -> Dose { Dose { value: ${value} } }\n`;
  fs.writeFileSync(inner, library("i32", "4"));
  const documentUri = "vscode-remote://ssh-remote+test/checks/sample.sal";
  const ls = await connect(t, { documentUri, resolve: params => {
    assert.deepEqual(params, { uri: documentUri, navigation: true });
    return { executable: tool, name, workspace: dir };
  } });
  const lines = ["module checks; import ward.outer;", "struct Dose { value: bool; }", "fn work() {",
    "  let sample = outer::make();", "  let amount = sample.value;", "}"];
  await ls.open(lines.join("\r\n"));
  const ask = (kind, line, word) => ls.ask(kind, { position: position(lines, line, word) });
  assert.equal((await ask("hover", 3, "sample")).contents.value, "let sample: ward.inner::Dose");
  assert.equal((await ask("hover", 4, "value")).contents.value, "value: i32");
  assert.deepEqual(await ask("definition", 4, "value"), []);
  assert.deepEqual(await ask("definition", 3, "make"), []);
  assert.deepEqual((await ls.ask("documentSymbol")).map(s => s.name), ["Dose", "work"]);

  fs.writeFileSync(inner, library("str", '"new"'));
  assert.equal((await ask("hover", 4, "amount")).contents.value, "let amount: str");
  fs.unlinkSync(inner);
  assert.equal((await ask("hover", 4, "amount")).contents.value, "let amount");
  assert.deepEqual((await ls.ask("documentSymbol")).map(s => s.name), ["Dose", "work"]);
  fs.writeFileSync(inner, library("bool", "true"));
  assert.equal((await ask("hover", 4, "value")).contents.value, "value: bool");
  const queried = () => fs.readFileSync(queries, "utf8").trimEnd().split("\n");
  assert.deepEqual(queried(), [manifest]);

  const replacement = path.join(dir, "new");
  fs.cpSync(src, replacement, { recursive: true });
  fs.writeFileSync(path.join(replacement, "ward", "inner.sal"), library("f64", "4"));
  fs.writeFileSync(manifest, 'entry "new/entry.sal"; checks "checks";\n');
  fs.utimesSync(manifest, manifestTime, manifestTime);
  assert.equal((await ask("hover", 4, "value")).contents.value, "value: f64");
  assert.deepEqual(queried(), [manifest, manifest]);

  install("# updated compiler wrapper");
  assert.equal((await ask("hover", 4, "value")).contents.value, "value: f64");
  assert.deepEqual(queried(), [manifest, manifest, manifest]);
  await ls.rpc.sendNotification("salus/configurationChanged");
  assert.equal((await ask("hover", 4, "value")).contents.value, "value: f64");
  assert.deepEqual(queried(), [manifest, manifest, manifest, manifest]);
});

test("named LSP inspection retries only the old compiler's exact argument refusal", { skip: process.platform === "win32" }, async t => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "salus previous inspect "));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  const log = path.join(dir, "calls"), tool = path.join(dir, "compiler");
  const quote = s => "'" + s.replaceAll("'", "'\\''") + "'";
  const install = diagnostic => fs.writeFileSync(tool, `#!/bin/sh\nprintf '%s\n' "$#" >> ${quote(log)}\n` +
    `if [ "$#" -gt 2 ]; then printf '%s\n' ${quote(diagnostic)} >&2; exit 2; fi\n` +
    `exec ${quote(compiler)} "$@"\n`, { mode: 0o755 });
  install("salus: expected inspect FILE or inspect --stdin\nusage: salus check FILE");
  const documentUri = pathToFileURL(path.join(dir, "live.sal")).href;
  const ls = await connect(t, { documentUri, resolve: () => path.basename(tool),
    env: { ...process.env, PATH: dir + path.delimiter + process.env.PATH } });
  const source = "module live; import ward.never; fn local() { let answer = 42; }";
  const at = { position: { line: 0, character: source.indexOf("answer") } };
  await ls.open(source);
  assert.equal((await ls.ask("hover", at)).contents.value, "let answer: f64");
  assert.equal(fs.readFileSync(log, "utf8"), "3\n2\n");
  assert.equal((await ls.ask("hover", at)).contents.value, "let answer: f64");
  assert.equal(fs.readFileSync(log, "utf8"), "3\n2\n2\n");
  install("salus: PRIVATE-SENTINEL runtime failure");
  assert.equal(await ls.ask("hover", at), null);
  assert.equal(fs.readFileSync(log, "utf8"), "3\n2\n2\n3\n");
  assert.equal(ls.warnings.length, 1);
});

test("editing aborts an outstanding named inspection shared by navigation requests", { timeout: 15000, skip: process.platform === "win32" }, async t => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "salus inspect cancellation "));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  const tool = path.join(dir, "compiler"), marker = path.join(dir, "started");
  const quote = s => "'" + s.replaceAll("'", "'\\''") + "'";
  fs.writeFileSync(tool, `#!/bin/sh\nif [ "$#" -gt 2 ]; then : > ${quote(marker)}; exec sleep 30; fi\n` +
    `exec ${quote(compiler)} "$@"\n`, { mode: 0o755 });
  const started = deferred();
  const watcher = fs.watch(dir, () => { if (fs.existsSync(marker)) started.resolve(); });
  t.after(() => watcher.close());
  const ls = await connect(t, { documentUri: pathToFileURL(path.join(dir, "live.sal")).href, resolve: () => tool });
  await ls.open("module live; import ward.old; fn old() {}\n");
  const cancellation = new CancellationTokenSource();
  const canceled = ls.ask("hover", { position: { line: 0, character: 33 } }, cancellation.token);
  const stale = ls.ask("documentSymbol");
  await started.promise;
  cancellation.cancel();
  assert.equal(await canceled, null);
  await ls.change(2, { text: "module live; fn fresh() {}\n" });
  assert.deepEqual(await stale, []);
  assert.deepEqual((await ls.ask("documentSymbol")).map(s => s.name), ["fresh"]);
  assert.deepEqual(ls.warnings, []);
  cancellation.dispose();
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
