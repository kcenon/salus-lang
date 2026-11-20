const assert = require("node:assert/strict");
const fs = require("node:fs/promises");
const os = require("node:os");
const path = require("node:path");
const { setTimeout: delay } = require("node:timers/promises");
const test = require("node:test");
const { inspectSource } = require("../src/inspect.cjs");
const { runSuite } = require("../src/test-process.cjs");
const { queryImpact } = require("../src/impact.cjs");

const compiler = process.env.SALUS_TEST_COMPILER || path.resolve(__dirname, "../../../compiler/prototype/build/salus");
async function work(t) {
  const dir = await fs.mkdtemp(path.join(os.tmpdir(), "salus tests ' $ "));
  t.after(() => fs.rm(dir, {recursive: true, force: true}));
  return dir;
}

test("the compiler discovers real test names and keeps a test with an incomplete body in the editor", async () => {
  const source = 'module tests;\n/* #[test] fn fake() {} */\nfn plain() { let x = "#[test]"; }\n' +
    '#[test] /* 😀 */ fn first() { missing + ; }\n#[test]\nasync fn second() { assert(true); }';
  const data = await inspectSource(compiler, source);
  const marked = data.symbols.filter(s => s.test).map(s => [s.name, s.selectionRange.start]);
  assert.deepEqual(marked.sort(([a], [b]) => a.localeCompare(b)), [
    ["first", {line: 3, character: source.split("\n")[3].indexOf("first")}], ["second", {line: 5, character: 9}]
  ]);
});

test("compiler test tags survive a broken body and the editor runner enforces the selected ID", async t => {
  const file = path.join(await work(t), "trace.sal");
  const source = 'module links; #[verifies("CAP", "A")] #[test] fn limit() { assert(true); }\n' +
    '#[test] #[verifies("CAP-X")] fn similar() { assert(false); }';
  const doc = await inspectSource(compiler, source.replace("assert(true);", "bad + ;"));
  assert.deepEqual(doc.symbols.filter(s => s.test).map(s => [s.name, s.verifies]).sort(),
    [["limit", ["A", "CAP"]], ["similar", ["CAP-X"]]]);
  await fs.writeFile(file, source);
  const signal = new AbortController().signal;
  const passed = await runSuite(compiler, file, ["limit"], "both", undefined, signal, undefined, "CAP");
  assert.deepEqual(passed.cases.map(c => [c.status, c.verifies]), [["passed", ["A", "CAP"]]]);
  await fs.writeFile(file, source.replace('"CAP", "A"', '"MOVED"'));
  const stale = await runSuite(compiler, file, ["limit"], "ast", undefined, signal, undefined, "CAP");
  assert.deepEqual(stale.cases, []);
  assert.ok(stale.errors.every(e => e.code === "E_TEST_NONE"));
});

test("the VS Code runner returns each requested case, source panic and sanitized compiler failure", async t => {
  const file = path.join(await work(t), "값.sal");
  await fs.writeFile(file, 'module suite;\n#[test] fn pass() { io::println("OUTPUT-CANARY"); }\n' +
    '#[test] fn stop() { assert(false); }\n#[test] fn ignored() { assert(false); }');
  const signal = new AbortController().signal;
  const report = await runSuite(compiler, file, ["stop", "pass"], "both", undefined, signal);
  assert.deepEqual(report.cases.map(c => [c.name, c.status]), [["pass", "passed"], ["stop", "failed"]]);
  assert.deepEqual(report.cases[1].failure, {line: 3, column: 21, code: "E_RUNTIME", message: "assertion failed"});
  assert.doesNotMatch(JSON.stringify(report), /OUTPUT-CANARY/);
  await fs.writeFile(file, 'module suite; #[test] fn pass() { absent; }');
  const invalid = await runSuite(compiler, file, ["pass"], "ast", undefined, signal);
  assert.equal(invalid.errors[0].code, "E_NAME");
});

test("unstructured tool output and incomplete successful reports cannot pass an editor test", async t => {
  const dir = await work(t), fake = path.join(dir, "fake"), file = path.join(dir, "source.sal");
  for (const output of ["PRIVATE-OUTPUT", JSON.stringify({ salusTests: 1, engines: "ast", cases: [], errors: [] })]) {
    await fs.writeFile(fake, "#!/bin/sh\nprintf '%s' '" + output + "'\n", { mode: 0o700 });
    await assert.rejects(runSuite(fake, file, ["missing"], "ast", undefined, new AbortController().signal),
      error => /테스트 결과/.test(error.message) && !error.message.includes("PRIVATE-OUTPUT"));
  }
});

test("history queries pass a literal scope, report errors and cancel the Git process tree", async t => {
  const dir = await work(t);
  const missing = path.join(dir, "untracked [x].sal");
  const failed = await queryImpact(compiler, ["trace", "--impact", "HEAD", missing], dir, new AbortController().signal);
  assert.equal(failed.code, 2);
  assert.ok(failed.text.includes(missing) && failed.text.includes("E_IMPACT_GIT"));
  if (process.platform === "win32") return;
  const slow = path.join(dir, "slow history");
  await fs.writeFile(slow, "#!/bin/sh\n(sleep 0.5; echo done > finished) &\necho started > started\nwait\n", {mode: 0o755});
  const job = new AbortController();
  const pending = queryImpact(slow, ["trace", "--impact", "HEAD", missing], dir, job.signal);
  for (let i = 0; i < 100; i++) {
    if (await fs.access(path.join(dir, "started")).then(() => true, () => false)) break;
    await delay(10);
  }
  await fs.access(path.join(dir, "started"));
  job.abort();
  assert.equal(await pending, undefined);
  await delay(600);
  await assert.rejects(fs.stat(path.join(dir, "finished")), {code: "ENOENT"});
});

// 취소를 테스트 결과에만 표시하면 링커가 계속 돌 수 있다. 자식 프로세스와 임시 빌드 파일까지 정리됐는지 확인한다.
test("cancelling a native test also stops its linker children and removes the private test build", async t => {
  const dir = await work(t), script = path.join(dir, "slow");
  await fs.writeFile(script, '#!/bin/sh\n(sleep 0.6; echo leaked > child-finished) &\n' +
    'echo "$TMPDIR" > started\nwait\n', { mode: 0o700 });
  const cancel = new AbortController();
  const run = runSuite(script, path.join(dir, "source.sal"), ["one"], "both", undefined, cancel.signal);
  const rejection = assert.rejects(run, /취소/);
  const started = path.join(dir, "started");
  let privateDir;
  for (let i = 0; i < 100 && !privateDir; ++i) {
    try { privateDir = (await fs.readFile(started, "utf8")).trim(); } catch { await delay(15); }
  }
  assert.ok(privateDir);
  cancel.abort();
  await rejection;
  await delay(650);
  await assert.rejects(fs.stat(privateDir), { code: "ENOENT" });
  await assert.rejects(fs.stat(path.join(dir, "child-finished")), { code: "ENOENT" });
});
