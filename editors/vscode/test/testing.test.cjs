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

// 가져온 모듈의 행을 시험 문서의 같은 행으로 표시하면 다른 코드가 강조된다. 실패는 테스트 위치와 origin으로, 오류는 그 모듈 경로로 받는다.
test("the runner keeps failures and errors from imported modules apart from the test document", async t => {
  const dir = await work(t), file = path.join(dir, "app.sal");
  await fs.mkdir(path.join(dir, "lib"));
  const library = path.join(dir, "lib", "calc.sal");
  await fs.writeFile(library, "module lib.calc;\nexport fn checked(x: i32) -> i32\n    pre(x >= 0)\n{\n    x\n}\n");
  await fs.writeFile(file, "module app;\nimport lib.calc;\n#[test]\nfn negative() { let v = calc::checked(-1); }\n");
  const signal = new AbortController().signal;
  const failed = await runSuite(compiler, file, ["negative"], "both", undefined, signal);
  assert.deepEqual(failed.cases[0].failure, {line: 4, column: 4, code: "E_RUNTIME", message: "precondition failed in `checked`",
    origin: {file: library, line: 3, column: 5}});
  await fs.writeFile(library, "module lib.calc;\nexport fn checked(x: i32) -> i32 { true }\n");
  const invalid = await runSuite(compiler, file, ["negative"], "ast", undefined, signal);
  assert.deepEqual(invalid.errors.map(e => [e.file, e.line, e.code]), [[library, 2, "E_TYPE"]]);
});

// 중첩된 checks 소스는 프로젝트 entry의 디렉터리에서 모듈을 찾는다. 선택한 파일·이름만 실행하므로
// 다른 checks 파일의 같은 이름 실패 테스트와 같은 파일의 실패 테스트는 결과에 섞이지 않는다.
test("a selected nested check runs with its project's module root and nothing else", async t => {
  const dir = await work(t), src = path.join(dir, "src"), mods = path.join(src, "mods");
  await fs.mkdir(mods, {recursive: true});
  const manifest = path.join(dir, "p.salproj"), file = path.join(mods, "a.sal");
  await fs.writeFile(manifest, 'entry "src/app.sal";\nchecks "src/mods";\n');
  await fs.writeFile(path.join(src, "app.sal"), "module app;\nimport mods.b;\nfn main() { io::println(b::two()); }\n");
  await fs.writeFile(path.join(mods, "b.sal"), "module mods.b;\nexport fn two() -> i32 { 2 }\n#[test]\nfn valid() { assert(false); }\n");
  await fs.writeFile(file, "module mods.a;\nimport mods.b;\n#[test]\nfn valid() { assert(b::two() == 2); }\n" +
    "#[test]\nfn broken() { assert(false); }\n");
  const signal = new AbortController().signal;
  const alone = await runSuite(compiler, file, ["valid"], "ast", undefined, signal);
  assert.deepEqual(alone.errors.map(e => e.code), ["E_MODULE_NOT_FOUND"]);
  const { findProject } = require("../src/lint.cjs");
  const owner = await findProject(compiler, file, dir, signal);
  assert.equal(owner?.manifest, manifest);
  for (const engines of ["ast", "both"]) {
    const report = await runSuite(compiler, file, ["valid"], engines, undefined, signal, undefined, undefined, owner.manifest);
    assert.deepEqual(report.cases.map(c => [c.file, c.name, c.status]), [[file, "valid", "passed"]]);
    assert.deepEqual(report.errors, []);
  }
  // --project를 모르는 이전 컴파일러는 사용법 오류로 끝난다. 이때만 프로젝트 없이 같은 선택을 다시 실행한다.
  const legacy = path.join(dir, "legacy"), log = path.join(dir, "legacy.log");
  await fs.writeFile(legacy, "#!/usr/bin/env node\nconst args = process.argv.slice(2);\n" +
    "require('node:fs').appendFileSync(" + JSON.stringify(log) + ", JSON.stringify(args) + '\\n');\n" +
    "if (args.includes('--project')) { console.error('salus test: invalid test option or extra path; see salus --help'); " +
    "process.exit(2); }\nprocess.exit(require('node:child_process').spawnSync(" + JSON.stringify(compiler) +
    ", args, {stdio: 'inherit'}).status ?? 2);\n", {mode: 0o700});
  const old = await runSuite(legacy, file, ["valid"], "ast", undefined, signal, undefined, undefined, manifest);
  assert.deepEqual(old.errors.map(e => e.code), ["E_MODULE_NOT_FOUND"]);
  assert.equal((await fs.readFile(log, "utf8")).trim().split("\n").length, 2);
  // 새 컴파일러가 소속을 거부하면 프로젝트 없이 몰래 다시 실행하지 않는다.
  const stranger = path.join(dir, "other.sal");
  await fs.writeFile(stranger, "module other;\n#[test]\nfn valid() {}\n");
  await assert.rejects(runSuite(compiler, stranger, ["valid"], "ast", undefined, signal, undefined, undefined, manifest),
    /Salus test report/);
});

test("unstructured tool output and incomplete successful reports cannot pass an editor test", async t => {
  const dir = await work(t), fake = path.join(dir, "fake"), file = path.join(dir, "source.sal");
  for (const output of ["PRIVATE-OUTPUT", JSON.stringify({ salusTests: 1, engines: "ast", cases: [], errors: [] })]) {
    await fs.writeFile(fake, "#!/bin/sh\nprintf '%s' '" + output + "'\n", { mode: 0o700 });
    await assert.rejects(runSuite(fake, file, ["missing"], "ast", undefined, new AbortController().signal),
      error => /Salus test report/.test(error.message) && !error.message.includes("PRIVATE-OUTPUT"));
  }
});

test("directive-restricted tests report executed engines and unsupported status", async t => {
  const dir = await work(t), file = path.join(dir, "e2.sal");
  await fs.writeFile(file, "// engines: mir, native\nmodule t;\n#[test]\nfn only() { assert(true); }\n");
  const signal = new AbortController().signal;
  const both = await runSuite(compiler, file, ["only"], "both", undefined, signal);
  assert.equal(both.engines, "mir,native");
  assert.deepEqual(both.engine_sets, ["mir,native"]);
  assert.equal(both.without_ast, 1);
  assert.deepEqual(both.cases.map(c => [c.name, c.status, c.engines]), [["only", "passed", ["mir", "native"]]]);
  assert.deepEqual(both.errors, []);

  const ast = await runSuite(compiler, file, ["only"], "ast", undefined, signal);
  assert.equal(ast.engines, "none");
  assert.deepEqual(ast.engine_sets, []);
  assert.deepEqual(ast.cases.map(c => [c.name, c.status, c.engines]), [["only", "unsupported", []]]);
  assert.match(ast.cases[0].reason, /not supported on engine ast/);
  assert.deepEqual(ast.errors, []);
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
  const rejection = assert.rejects(run, /cancelled/);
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

test("compiler inspects #[test(\"ID\")] metadata and runSuite filters by --test-id", async t => {
  const dir = await work(t);
  const file = path.join(dir, "test_ids.sal");
  const source = [
    "module unit_ids;",
    '#[test("UT-01")] #[verifies("REQ-A")] fn first_unit() { assert(true); }',
    '#[test("UT-02")] #[verifies("REQ-A")] fn second_unit() { assert(false); }',
    ""
  ].join("\n");
  await fs.writeFile(file, source);
  const inspected = await inspectSource(compiler, source);
  const syms = inspected.symbols.filter(s => s.test).map(s => [s.name, s.test_id, s.verifies]);
  assert.deepEqual(syms.sort(([a], [b]) => a.localeCompare(b)), [
    ["first_unit", "UT-01", ["REQ-A"]],
    ["second_unit", "UT-02", ["REQ-A"]]
  ]);
  const signal = new AbortController().signal;
  const report = await runSuite(compiler, file, ["first_unit"], "ast", undefined, signal, undefined, undefined, undefined, "UT-01");
  assert.deepEqual(report.cases.map(c => [c.name, c.test_id, c.status]), [["first_unit", "UT-01", "passed"]]);
});

test("reports.cjs sanitizes HTML offline and discovers project build/verify reports", async t => {
  const { sanitizeReportHtml, discoverProjectReports } = require("../src/reports.cjs");
  const raw = '<html><head><meta http-equiv="Content-Security-Policy" content="script-src *"><style>body{}</style>' +
    '<script>alert(1)</script></head><body><h1>Report</h1><SCRIPT src="bad.js"></SCRIPT></body></html>';
  const clean = sanitizeReportHtml(raw);
  assert.doesNotMatch(clean, /<script/i);
  assert.match(clean, /default-src 'none'; style-src 'unsafe-inline'; img-src data:;/);
  assert.match(clean, /<style>body\{\}<\/style>/);

  const dir = await work(t);
  const repDir = path.join(dir, "dist/report");
  await fs.mkdir(repDir, { recursive: true });
  await fs.writeFile(path.join(repDir, "build-report.html"), "<html></html>");
  await fs.writeFile(path.join(repDir, "build-report.md"), "# Build Report");
  await fs.writeFile(path.join(repDir, "verification-report.md"), "# Verification Report");
  await fs.writeFile(path.join(repDir, "sbom.cdx.json"), "{}");
  await fs.writeFile(path.join(repDir, "audit.json"), "{}");
  const found = discoverProjectReports(dir, undefined);
  assert.deepEqual(found.map(f => f.file), [
    "build-report.html",
    "build-report.md",
    "verification-report.md",
    "sbom.cdx.json",
    "audit.json"
  ]);
});

test("project-lang.cjs parses all 7 .salproj directives, completions and links", async t => {
  const { parseProjectDirectives, projectCompletions, projectLinks } = require("../src/project-lang.cjs");
  const text = [
    "// header",
    'entry "src/app.sal";',
    'runtime_backend "standalone";',
    'report "dist/report";',
    'report_format "all";'
  ].join("\n");
  const parsed = parseProjectDirectives(text);
  assert.deepEqual(parsed.map(p => [p.key, p.value]), [
    ["entry", "src/app.sal"],
    ["runtime_backend", "standalone"],
    ["report", "dist/report"],
    ["report_format", "all"]
  ]);
  assert.deepEqual(projectCompletions('report_format "').map(c => c.label), ["json", "markdown", "html", "both", "all"]);
  assert.deepEqual(projectCompletions('runtime_backend "s').map(c => c.label), ["standalone"]);
  assert.ok(projectCompletions("re").some(c => c.label === "requirements"));
  const dir = await work(t);
  const links = projectLinks(text, dir);
  assert.deepEqual(links.map(l => [l.key, l.targetPath]), [
    ["entry", path.join(dir, "src/app.sal")],
    ["report", path.join(dir, "dist/report")]
  ]);
});
