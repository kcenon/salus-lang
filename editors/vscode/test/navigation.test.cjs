const assert = require("node:assert/strict");
const { spawn } = require("node:child_process");
const { once } = require("node:events");
const { createHash } = require("node:crypto");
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

test("nested enum pattern bindings and variant names retain UTF-16 navigation ranges", async t => {
  const ls = await connect(t);
  const lines = [
    "module patterns;",
    "enum Leaf { Empty, Number(i32, i32) }",
    "enum Envelope { Wrapped { item: Leaf, stamp: i32 } }",
    "fn get(value: Envelope) -> i32 {",
    "  match value {",
    "    Envelope::Wrapped { item: /* 😀 */ Leaf::Number(-1..=0, count), .. } if count > 0 => count,",
    "    _ => 0,",
    "  }",
    "}",
  ];
  await ls.open(lines.join("\n"));
  const ask = (method, token, add = 0) => ls.ask(method, { position: position(lines, 5, token, add) });
  const binder = position(lines, 5, "count)");
  assert.deepEqual((await ask("definition", "count >")).map(loc => loc.range), [{
    start: binder, end: { line: binder.line, character: binder.character + "count".length },
  }]);
  assert.equal((await ask("hover", "count >")).contents.value, "count: i32");
  assert.deepEqual((await ask("definition", "Number(")).map(loc => loc.range.start),
    [position(lines, 1, "Number(")]);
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
  const documentUri = "vscode-remote://ssh-remote+first@Test.Host/checks/sample.sal";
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
  const outer = fs.readFileSync(path.join(parts, "outer.sal"), "utf8");
  const make = outer.indexOf("make");
  const targetUri = "vscode-remote://ssh-remote+first@Test.Host/src/ward/outer.sal";
  const definition = [{ uri: targetUri, range: { start: { line: 0, character: make }, end: { line: 0, character: make + 4 } } }];
  assert.deepEqual(await ask("definition", 3, "make"), definition);
  const differentUser = targetUri.replace("first@", "second@");
  const sameUser = targetUri.replace("ssh-remote+first@", "ssh-remote%2Bfirst%40");
  const dirty = "// unsaved edit\n" + outer;
  await ls.rpc.sendNotification("textDocument/didOpen", { textDocument: { uri: differentUser, languageId: "salus", version: 1, text: dirty } });
  assert.deepEqual(await ask("definition", 3, "make"), definition);
  await ls.rpc.sendNotification("textDocument/didOpen", { textDocument: { uri: sameUser, languageId: "salus", version: 1, text: dirty } });
  assert.deepEqual(await ask("definition", 3, "make"), []);
  await ls.rpc.sendNotification("textDocument/didClose", { textDocument: { uri: sameUser } });
  assert.deepEqual(await ask("definition", 3, "make"), definition);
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

test("imported definitions preserve encoded file paths and avoid stale open target buffers", async t => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "salus 정의 # 100% "));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  const target = path.join(dir, "ward", "rate.sal"), name = path.join(dir, "live.sal");
  fs.mkdirSync(path.dirname(target));
  const declaration = "module ward.rate; /* 😀 */ export fn get() -> Dose { Dose { value: 4, secret: 3 } }";
  const fields = "export struct Dose { /* 😀 */ export value: i32; secret: i32; }";
  const content = "\ufeff" + declaration + "\r\n" + fields + "\r\n";
  fs.writeFileSync(target, content);
  const targetUri = pathToFileURL(target).href;
  const openedUri = targetUri.replace(/rate\.sal$/, "%72ate.sal");
  const documentUri = pathToFileURL(name).href;
  const ls = await connect(t, { documentUri });
  const lines = ["module live; import ward.rate;", "fn work(x: rate::Dose) {", "  let a = rate::get();",
    "  let v = a.value;", "}", "fn private_field(x: rate::Dose) { let q = x.secret; }"];
  await ls.open(lines.join("\n"));
  const ask = (method, line, word, more = {}) => ls.ask(method, { position: position(lines, line, word), ...more });
  const location = (uri, line, start, length) => [{ uri, range: { start: { line, character: start },
    end: { line, character: start + length } } }];
  assert.deepEqual(await ask("definition", 1, "Dose"), location(targetUri, 1, fields.indexOf("Dose"), 4));
  assert.deepEqual(await ask("definition", 2, "get"), location(targetUri, 0, declaration.indexOf("get"), 3));
  assert.deepEqual(await ask("definition", 3, "value"), location(targetUri, 1, fields.indexOf("value"), 5));
  assert.deepEqual(await ask("definition", 5, "secret"), []);
  assert.deepEqual(await ask("references", 2, "get", { context: { includeDeclaration: true } }), []);
  assert.deepEqual((await ls.ask("documentSymbol")).map(s => s.name), ["work", "private_field"]);
  await ls.rpc.sendNotification("textDocument/didOpen", {
    textDocument: { uri: openedUri, languageId: "salus", version: 1, text: content } });
  assert.deepEqual(await ask("definition", 2, "get"), location(openedUri, 0, declaration.indexOf("get") + 1, 3));
  const changed = content.replace("\ufeff", "\ufeff/* 한 줄 이동 */\r\n");
  await ls.rpc.sendNotification("textDocument/didChange", {
    textDocument: { uri: openedUri, version: 2 }, contentChanges: [{ text: changed }] });
  assert.deepEqual(await ask("definition", 2, "get"), []);
  assert.equal((await ask("hover", 2, "get")).contents.value, "rate::get -> ward.rate::Dose");
  fs.writeFileSync(target, changed);
  assert.deepEqual(await ask("definition", 2, "get"), location(openedUri, 1, declaration.indexOf("get"), 3));

  // Windows와 일부 macOS 파일 시스템에서는 이름의 대소문자가 달라도 같은 파일을 열 수 있다.
  await ls.rpc.sendNotification("textDocument/didClose", { textDocument: { uri: openedUri } });
  const upper = path.join(path.dirname(target), "RATE.sal");
  let aliasesTarget = false;
  try { fs.writeFileSync(upper, "module unrelated;\n", { flag: "wx" }); }
  catch (error) { if (error.code !== "EEXIST") throw error; aliasesTarget = true; }
  await ls.rpc.sendNotification("textDocument/didOpen", {
    textDocument: { uri: pathToFileURL(upper).href, languageId: "salus", version: 1, text: "module unsaved;" } });
  assert.deepEqual(await ask("definition", 2, "get"), aliasesTarget ? [] : location(targetUri, 1, declaration.indexOf("get"), 3));
});

test("definition resolves each module alias to the original function, type, and field", async t => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "salus aliases "));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  const modules = {};
  for (const zone of ["east", "west"]) {
    const target = path.join(dir, zone, "rate.sal");
    const lines = [`module ${zone}.rate;`, "export struct Dose { export value: i32; }",
      "export fn get() -> Dose { Dose { value: 3 } }"];
    fs.mkdirSync(path.dirname(target));
    fs.writeFileSync(target, lines.join("\n") + "\n");
    modules[zone] = { uri: pathToFileURL(target).href, lines };
  }
  const documentUri = pathToFileURL(path.join(dir, "app.sal")).href;
  const ls = await connect(t, { documentUri });
  const lines = [
    "module app; import east.rate as clinic; import west.rate as lab; import east.rate as duplicate;",
    "fn use_all(dose: duplicate::Dose) {",
    "  let a: clinic::Dose = clinic::get();",
    "  let b: lab::Dose = lab::get();",
    "  let x = a.value;",
    "  let y = b.value;",
    "}",
  ];
  await ls.open(lines.join("\n"));
  for (const [line, name, zone, targetLine] of [
    [1, "Dose", "east", 1], [2, "Dose", "east", 1], [3, "Dose", "west", 1],
    [2, "get", "east", 2], [3, "get", "west", 2], [4, "value", "east", 1], [5, "value", "west", 1],
  ]) {
    const { uri, lines: target } = modules[zone];
    const character = target[targetLine].indexOf(name);
    assert.deepEqual(await ls.ask("definition", { position: position(lines, line, name) }),
      [{ uri, range: { start: { line: targetLine, character }, end: { line: targetLine, character: character + name.length } } }]);
  }
});

test("named re-exports navigate through a facade and preserve direct origins", async t => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "salus re-exports # "));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  const docs = new Map();
  const write = (relative, lines) => {
    const name = path.join(dir, relative);
    fs.mkdirSync(path.dirname(name), { recursive: true });
    fs.writeFileSync(name, lines.join("\n") + "\n");
    const uri = pathToFileURL(name).href;
    docs.set(uri, name);
    return uri;
  };
  const origin = ["module lib.model;", "export struct Dose { /* 😀 */ export value: i32; }",
    "export fn make() -> Dose { Dose { value: 6 } }"];
  const bridge = ["module api.core;", "export import lib.model.{ /* 😀 */ make as supply, Dose as Item };"];
  const facade = ["module api.public_api;", "export import api.core.{ /* 😀 */ supply as get, Item as Reading };"];
  const consumer = ["module app;", "import api.public_api as api;",
    "fn main() { let x: api::Reading = api::get(); io::println(x.value); }"];
  const originalUri = write("lib/model.sal", origin);
  const bridgeUri = write("api/core.sal", bridge);
  const facadeUri = write("api/public_api.sal", facade);
  const documentUri = write("app.sal", consumer);
  write("program.salproj", ['entry "app.sal";', 'checks ".";']);
  const ls = await connect(t, { documentUri, resolve: ({ uri }) => ({ executable: compiler, name: docs.get(uri), workspace: dir }) });
  await ls.open(consumer.join("\n"));
  for (const [uri, lines] of [[bridgeUri, bridge], [facadeUri, facade]])
    await ls.rpc.sendNotification("textDocument/didOpen", { textDocument: { uri, version: 1, languageId: "salus",
      text: lines.join("\n") + "\n" } });
  const ask = (uri, lines, row, word) => ls.ask("definition", { textDocument: { uri }, position: position(lines, row, word) });
  const loc = (uri, lines, row, word) => {
    const start = position(lines, row, word);
    return [{ uri, range: { start, end: { line: row, character: start.character + word.length } } }];
  };
  assert.deepEqual(await ask(documentUri, consumer, 2, "get"), loc(facadeUri, facade, 1, "get"));
  assert.deepEqual(await ask(documentUri, consumer, 2, "Reading"), loc(facadeUri, facade, 1, "Reading"));
  assert.deepEqual(await ask(documentUri, consumer, 2, "value"), []);
  assert.deepEqual(await ask(facadeUri, facade, 1, "get"), loc(bridgeUri, bridge, 1, "supply"));
  assert.deepEqual(await ask(bridgeUri, bridge, 1, "supply"), loc(originalUri, origin, 2, "make"));
  assert.deepEqual(await ask(bridgeUri, bridge, 1, "Item"), loc(originalUri, origin, 1, "Dose"));
  const direct = [...consumer];
  direct[1] += " import lib.model;";
  await ls.change(2, { text: direct.join("\n") });
  assert.deepEqual(await ask(documentUri, direct, 2, "get"), loc(originalUri, origin, 2, "make"));
  assert.deepEqual(await ask(documentUri, direct, 2, "Reading"), loc(originalUri, origin, 1, "Dose"));
  assert.deepEqual(await ask(documentUri, direct, 2, "value"), loc(originalUri, origin, 1, "value"));
});

test("definition paths from a tool must name a directly imported source below the module root", { skip: process.platform === "win32" }, async t => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "salus malformed navigation "));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  const tool = path.join(dir, "compiler"), payload = path.join(dir, "response.json");
  const quote = s => "'" + s.replaceAll("'", "'\\''") + "'";
  fs.writeFileSync(tool, `#!/bin/sh\ncat ${quote(payload)}\n`, { mode: 0o755 });
  const ls = await connect(t, { documentUri: pathToFileURL(path.join(dir, "live.sal")).href, resolve: () => tool });
  const line = "module live; import ward.rate; fn local() { rate::get(); }";
  const start = line.indexOf("get"), range = { start: { line: 0, character: start }, end: { line: 0, character: start + 3 } };
  const definition = "module ward.rate; export fn get() {}\n";
  const target = path.join(dir, "ward", "rate.sal"), column = definition.indexOf("get");
  const definitionRange = { start: { line: 0, character: column }, end: { line: 0, character: column + 3 } };
  fs.mkdirSync(path.dirname(target));
  fs.writeFileSync(target, definition);
  const sha256 = createHash("sha256").update(definition).digest("hex");
  const reply = (path, targetRange = definitionRange) => fs.writeFileSync(payload, JSON.stringify({ version: 1, symbols: [],
    occurrences: [{ range, definition: { source: 1, range: targetRange } }], definitionSources: { 1: { path, sha256 } } }));
  await ls.open(line);
  reply("ward/rate.sal");
  assert.deepEqual(await ls.ask("definition", { position: range.start }), [{ uri: pathToFileURL(target).href, range: definitionRange }]);
  for (const path of ["../rate.sal", "/ward/rate.sal", "ward/%2e%2e/rate.sal", "ward/other.sal", "https://outside/rate.sal"]) {
    reply(path);
    assert.deepEqual(await ls.ask("definition", { position: range.start }), [], path);
  }
  reply("ward/rate.sal", { start: { line: -1, character: 0 }, end: { line: -1, character: 3 } });
  assert.deepEqual(await ls.ask("definition", { position: range.start }), []);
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

test("native salus lsp stdio parity covers initialize, incremental didChange, symbols, completion and missingModule", async t => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "salus-native-lsp-"));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  const child = spawn(compiler, ["lsp"], { stdio: ["pipe", "pipe", "pipe"] });
  const exited = once(child, "exit");
  const rpc = createMessageConnection(new StreamMessageReader(child.stdout), new StreamMessageWriter(child.stdin));
  let stderr = "";
  child.stderr.setEncoding("utf8").on("data", chunk => { stderr += chunk; });
  rpc.listen();
  t.after(async () => {
    try {
      await rpc.sendRequest("shutdown");
      await rpc.sendNotification("exit");
      const [code] = await exited;
      assert.equal(code, 0, stderr);
    } finally {
      rpc.dispose();
      child.kill();
    }
  });

  const { capabilities } = await rpc.sendRequest("initialize", {
    processId: process.pid,
    rootUri: pathToFileURL(dir).href,
    capabilities: { textDocument: { documentSymbol: { hierarchicalDocumentSymbolSupport: true } } }
  });
  assert.equal(capabilities.positionEncoding, "utf-16");
  assert.equal(capabilities.textDocumentSync, 2);

  const fileUri = pathToFileURL(path.join(dir, "app.sal")).href;
  const target = { uri: fileUri };
  const initial = "module app;\nstruct Dose { mg: f64; }\nfn main() -> f64 {\n  let d = Dose { mg: 1.5 };\n  d.mg\n}\n";
  await rpc.sendNotification("textDocument/didOpen", {
    textDocument: { uri: fileUri, languageId: "salus", version: 1, text: initial }
  });

  const symbols = await rpc.sendRequest("textDocument/documentSymbol", { textDocument: target });
  const doseSym = symbols.find(s => s.name === "Dose");
  assert.ok(doseSym);
  assert.deepEqual(doseSym.children.map(c => c.name), ["mg"]);

  const hover = await rpc.sendRequest("textDocument/hover", {
    textDocument: target,
    position: { line: 4, character: 2 }
  });
  assert.ok(hover && hover.contents && hover.contents.value.includes("Dose"));

  const defs = await rpc.sendRequest("textDocument/definition", {
    textDocument: target,
    position: { line: 4, character: 2 }
  });
  assert.ok(defs && defs.range && defs.range.start.line === 3);

  // Incremental change adding incomplete `d.` on line 4 triggers live dot completion.
  await rpc.sendNotification("textDocument/didChange", {
    textDocument: { uri: fileUri, version: 2 },
    contentChanges: [{
      range: { start: { line: 4, character: 2 }, end: { line: 4, character: 6 } },
      text: "d."
    }]
  });
  const dotItems = await rpc.sendRequest("textDocument/completion", {
    textDocument: target,
    position: { line: 4, character: 4 }
  });
  assert.ok(dotItems.some(i => i.label === "mg" && i.kind === 5));

  await rpc.sendNotification("textDocument/didChange", {
    textDocument: { uri: fileUri, version: 3 },
    contentChanges: [{ text: "module app;\nimport salus.\nfn main() {}\n" }]
  });
  const stdItems = await rpc.sendRequest("textDocument/completion", {
    textDocument: target,
    position: { line: 1, character: "import salus.".length }
  });
  assert.ok(stdItems.some(i => i.label === "http"));
  assert.ok(!stdItems.some(i => i.label === "obs"));

  const missingUri = pathToFileURL(path.join(dir, "missing.sal")).href;
  await rpc.sendNotification("textDocument/didOpen", {
    textDocument: { uri: missingUri, languageId: "salus", version: 1, text: "/* 😀 */ fn main() {}\n" }
  });
  const missingPos = await rpc.sendRequest("salus/missingModule", { uri: missingUri, version: 1 });
  assert.deepEqual(missingPos, { line: 0, character: "/* 😀 */ ".length });

  const hintDocUri = pathToFileURL(path.join(dir, "hints.sal")).href;
  const hintSrc = [
    "module hints;",
    "fn main() {",
    "  let inferred = 500[mg];",
    "  let explicitly: i32 = 1;",
    '  let hidden = Phi::new("X");',
    "}"
  ].join("\n") + "\n";
  await rpc.sendNotification("textDocument/didOpen", {
    textDocument: { uri: hintDocUri, languageId: "salus", version: 1, text: hintSrc }
  });
  const hints = await rpc.sendRequest("textDocument/inlayHint", { textDocument: { uri: hintDocUri } });
  assert.ok(hints.some(h => h.position.line === 2 && h.label.includes("mg")));
  assert.ok(!hints.some(h => h.position.line === 3));
  assert.ok(hints.some(h => h.position.line === 4 && h.label.includes("Phi")));
  const sem = await rpc.sendRequest("textDocument/semanticTokens/full", { textDocument: { uri: hintDocUri } });
  assert.ok(Array.isArray(sem.data) && sem.data.length >= 5 && sem.data.length % 5 === 0);
});

test("dx-tools.cjs builds salus new, pkg, and units CLI argument arrays", () => {
  const { buildNewProjectArgs, buildPkgArgs, buildUnitsArgs } = require("../src/dx-tools.cjs");
  assert.deepEqual(buildNewProjectArgs({ template: "service", backend: "kcenon", targetDir: "/tmp/svc" }), [
    "new", "--template", "service", "--backend", "kcenon", "/tmp/svc"
  ]);
  assert.deepEqual(buildPkgArgs("add", "/ws/salus.salproj", "vendor_mod=./vendor/mod"), [
    "pkg", "add", "/ws/salus.salproj", "vendor_mod=./vendor/mod"
  ]);
  assert.deepEqual(buildPkgArgs("remove", "/ws/salus.lock", "vendor_mod"), [
    "pkg", "remove", "/ws/salus.lock", "vendor_mod"
  ]);
  assert.deepEqual(buildPkgArgs("update", "/ws/salus.lock"), ["pkg", "update", "/ws/salus.lock"]);
  assert.deepEqual(buildPkgArgs("update", "/ws/salus.lock", "vendor_mod"), ["pkg", "update", "/ws/salus.lock", "vendor_mod"]);
  assert.deepEqual(buildPkgArgs("lock", "/ws/salus.lock", "a=./a b=./b"), [
    "pkg", "lock", "-o", "/ws/salus.lock", "a=./a", "b=./b"
  ]);
  assert.deepEqual(buildPkgArgs("verify", "/ws/salus.salproj"), ["pkg", "verify", "/ws/salus.salproj"]);
  assert.throws(() => buildPkgArgs("add", "./vendor/mod"), /Package argument is required/);
  assert.deepEqual(buildUnitsArgs({ mode: "format", kind: "dose", value: "500", unit: "mg" }), [
    "units", "format", "--kind", "dose", "500", "mg"
  ]);
  assert.deepEqual(buildUnitsArgs({ mode: "parse-entry", allowAlias: "mcg=ug", entry: "500 mg" }), [
    "units", "parse-entry", "--allow-alias", "mcg=ug", "500 mg"
  ]);
});
