const assert = require("node:assert/strict");
const { execFileSync } = require("node:child_process");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const { before, test } = require("node:test");
const { checkSource, diagnosticOffsets, findProject, localImports } = require("../src/lint.cjs");

const root = path.resolve(__dirname, "../../..");
const prototype = path.join(root, "compiler/prototype");
const compiler = process.env.SALUS_TEST_COMPILER ||
  path.join(prototype, "build", process.platform === "win32" ? "salus.exe" : "salus");

before(() => {
  if (!process.env.SALUS_TEST_COMPILER) execFileSync("make", ["-C", prototype]);
});

test("reads the unsaved source, checks without running main and accepts a correction", async () => {
  const source = fs.readFileSync(path.join(root, "tests/prototype/cases/unit.sal"), "utf8");
  assert.equal((await checkSource(compiler, source))[0].code, "E_UNIT");
  assert.deepEqual(await checkSource(compiler, source.replace("mass + elapsed", "mass / elapsed")), []);
  assert.deepEqual(await checkSource(compiler, 'module demo; fn main() { io::println("side effect"); let n: i32 = 1 / 0; }'), []);
});

// 진입 파일을 만들지 않고 프로젝트 선언 버퍼만 검사해 저장 전 린트와 실행 시 파일 탐색의 경계를 확인한다.
test("checks an unsaved project declaration without opening its entry", async () => {
  const check = source => checkSource(compiler, source, undefined, true, 50, true);
  assert.deepEqual(await check('entry "not-on-disk.sal";'), []);
  const [error] = await check('// 😀\nentry "one.sal";\nentry "two.sal";');
  assert.deepEqual([error.code, error.line, error.column], ["E_PROJECT", 3, 1]);
});

test("keeps each compiler code, position and message on real Salus fixtures", async () => {
  for (const [name, code, line, column] of [
    ["unit", "E_UNIT", 5, 22], ["frame", "E_SPACE", 5, 33],
    ["phi", "E_PHI", 4, 26], ["i32-range", "E_TYPE", 3, 22]
  ]) {
    const source = fs.readFileSync(path.join(root, "tests/prototype/cases", name + ".sal"), "utf8");
    const [finding] = await checkSource(compiler, source);
    assert.deepEqual([finding.code, finding.line, finding.column], [code, line, column]);
    assert.ok(finding.message.length > 0);
  }
  assert.equal((await checkSource(compiler, ""))[0].code, "E_SYNTAX");
});

test("keeps independent diagnostics and clears only corrected lines in the current buffer", async () => {
  const original = fs.readFileSync(path.join(root, "examples/fibonacci.sal"), "utf8");
  const one = original.replace("let small = fib(10);", "let small = ;");
  const two = one.replace("let largest = fib(46);", "let largest = ;");
  const rows = two.split("\n");
  const expected = rows.flatMap((line, i) => line.includes("= ;") ? [[i + 1, line.indexOf(";") + 1]] : []);
  const many = await checkSource(compiler, two);
  assert.deepEqual(many.map(f => [f.line, f.column]), expected);
  assert.deepEqual(many.map(f => f.code), ["E_SYNTAX", "E_SYNTAX"]);
  assert.deepEqual(await checkSource(compiler, two, undefined, true, 1), many.slice(0, 1));
  assert.deepEqual(await checkSource(compiler, one), many.slice(0, 1));
  assert.deepEqual(await checkSource(compiler, original), []);
});

// 저장 경로로 이름 붙인 버퍼는 디스크의 시작 파일이 아니라 이 버퍼를 검사하고, 로컬 모듈은 그 경로의 디렉터리에서 읽는다.
test("checks the unsaved entry buffer against on-disk modules beside its saved path", async t => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "salus lint modules "));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  const app = path.join(dir, "app dir", "app.sal");
  // 모듈 이름은 식별자여야 하므로 공백은 모듈 뿌리 쪽 경로에 둔다.
  const util = path.join(dir, "app dir", "lib", "util.sal");
  fs.mkdirSync(path.dirname(util), { recursive: true });
  fs.writeFileSync(util, "module lib.util;\n// 😀\nexport fn twice(n: i32) -> i32 { n + n }\n");
  fs.writeFileSync(app, "module app;\nfn main() { let stale = missing; }\n"); // 디스크의 낡은 시작 파일
  const buffer = "module app;\nimport std.io;\nimport lib.util;\nfn main() { io::println(util::twice(21)); }\n";
  const where = { name: app };
  assert.deepEqual(await checkSource(compiler, buffer, undefined, true, 50, false, where), []);
  const [wrong] = await checkSource(compiler, buffer.replace("twice(21)", "twice(true)"), undefined, true, 50, false, where);
  assert.deepEqual([wrong.file, wrong.line, wrong.code], [undefined, 4, "E_TYPE"]);
  // 가져온 모듈의 오류는 그 모듈의 절대 경로와 그 파일의 행·열로 돌아온다.
  fs.writeFileSync(util, "module lib.util;\n// 😀\nexport fn twice(n: i32) -> i32 { true }\n");
  const [foreign] = await checkSource(compiler, buffer, undefined, true, 50, false, where);
  assert.deepEqual([foreign.file, foreign.line, foreign.column, foreign.code], [util, 3, 34, "E_TYPE"]);
  // 프로세스 작업 디렉터리가 아니라 버퍼의 디렉터리를 쓴다. 디렉터리 없는 이름은 로컬 import를 정직하게 거부한다.
  const [bare] = await checkSource(compiler, buffer);
  assert.deepEqual([bare.file, bare.line, bare.column, bare.code], [undefined, 3, 8, "E_MODULE_UNSUPPORTED"]);
});

// 프로젝트의 checks 소스는 entry의 디렉터리를 모듈 뿌리로 쓴다. 작업 폴더 밖이나 범위 밖의 파일은 프로젝트가 아니다.
test("finds the project that owns a check source and uses its module root", async t => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "salus lint project "));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  const write = (name, text) => {
    fs.mkdirSync(path.dirname(path.join(dir, name)), { recursive: true });
    fs.writeFileSync(path.join(dir, name), text);
    return path.join(dir, name);
  };
  write("lib/base.sal", "module lib.base;\nexport fn one() -> i32 { 1 }\n");
  const entry = write("app.sal", "module app;\nimport lib.base;\nfn main() { let x = base::one(); }\n");
  const check = write("checks/more checks/extra.sal", "module extra;\nimport lib.base as origin;\n#[test]\nfn one() { assert(origin::one() == 1); }\n");
  const outside = write("other/loose.sal", "module loose;\nfn main() {}\n");
  const manifest = write("demo.salproj", 'entry "app.sal";\nchecks "checks";\n');
  const cache = new Map();
  assert.deepEqual(await findProject(compiler, check, dir, undefined, cache), { manifest, root: dir, entry: false });
  assert.deepEqual(await findProject(compiler, entry, dir, undefined, cache), { manifest, root: dir, entry: true });
  assert.equal(await findProject(compiler, outside, dir, undefined, cache), undefined);
  assert.equal(await findProject(compiler, check, undefined, undefined, cache), undefined); // 작업 폴더가 없으면 위로 찾지 않는다.
  const source = fs.readFileSync(check, "utf8");
  const [alone] = await checkSource(compiler, source, undefined, false, 50, false, { name: check });
  assert.deepEqual([alone.line, alone.code], [2, "E_MODULE_NOT_FOUND"]);
  assert.deepEqual(await checkSource(compiler, source, undefined, false, 50, false, { name: check, manifest }), []);
  const [broken] = await checkSource(compiler, source.replace("== 1", "== true"), undefined, false, 50, false,
    { name: check, manifest });
  assert.deepEqual([broken.file, broken.line, broken.code], [undefined, 4, "E_TYPE"]);
});

// 시작 문서의 요약 위치와 모듈 저장 시 재검사 대상은 소스 머리의 실제 import 선언에서만 얻는다.
// 각 위치를 컴파일러가 디렉터리 없는 이름에서 첫 로컬 import에 보고하는 E_MODULE_UNSUPPORTED와 대조한다.
test("finds only real header imports at the compiler's UTF-16 positions", async () => {
  const names = source => localImports(source).map(found => [found.name, source.slice(found.start, found.end)]);
  const cases = [
    ["module app;\n// import lib.util;\nimport lib.util;\nfn main() {}", [["lib.util", "lib.util"]]],
    ["module app;\nimport /* normal comment */ lib.util;\nfn main() {}", [["lib.util", "lib.util"]]],
    ["module app;\nimport east.rate /* 😀 */ as /* 한 */ clinic;\nimport west.rate as lab;\nfn main() {}",
      [["east.rate", "east.rate"], ["west.rate", "west.rate"]]],
    ["module app;\nexport /* 😀 */ import lib.rate.{public_rate as current, Dose,};\nimport lib.other;\nfn main() {}",
      [["lib.rate", "lib.rate"], ["lib.other", "lib.other"]]],
    ["﻿/* 한 /* import nested.x; */ 😀 */ module app;\nimport std.io;\n/* 😀 */ import lib /* a */ . /* /* b */ */ " +
      "util; // import other.z;\nimport med.dose;\nimport dose.rate;\nfn main() { let s = \"import fake.z;\"; }\n",
    [["lib.util", "lib /* a */ . /* /* b */ */ util"], ["dose.rate", "dose.rate"]]],
  ];
  for (const [source, expected] of cases) {
    assert.deepEqual(names(source), expected);
    const [first] = localImports(source);
    const [reported] = await checkSource(compiler, source);
    assert.equal(reported.code, "E_MODULE_UNSUPPORTED");
    const lines = source.split("\n");
    const lineStart = lines.slice(0, reported.line - 1).reduce((sum, line) => sum + line.length + 1, 0);
    const [column] = diagnosticOffsets(lines[reported.line - 1], reported.column, reported.line === 1);
    assert.equal(first.start, lineStart + column, JSON.stringify(source));
  }
  // 문자열·뒤따르는 항목·닫히지 않은 주석·깨진 이름의 같은 철자는 import가 아니다. 표준 라이브러리도 제외한다.
  for (const source of ["module app;\nfn main() { let s = \"import lib.util;\"; }\n", "module app;\nfn main() {}\nimport lib.util;\n",
    "module app;\n/* /* */ import lib.util;\n", "module app;\nimport std.io;\nimport med;\n",
    "module app;\nimport fn.util;\n", "module app;\nimportlib.util;\n", "module app;\n\"x\" import lib.util;\n",
    "module app;\nimport lib.util as fn;\nimport lib.other;\n", "module app;\nimport lib.util as ;\nimport lib.other;\n"]) {
    assert.deepEqual(localImports(source), [], JSON.stringify(source));
  }
  // 모듈 선언이 없어도 컴파일러처럼 머리의 import를 읽고, `;`가 빠진 import는 그 이름까지만 읽는다.
  assert.deepEqual(names("import lib.util;\nfn main() {}"), [["lib.util", "lib.util"]]);
  assert.deepEqual(names("module app;\nimport a.b\nimport c.d;\n"), [["a.b", "a.b"]]);
  assert.deepEqual(names("module app;\nimport lib..util;\nimport c.d;\n"), [["lib", "lib"]]); // `..`는 구분점이 아니다.
});

// 같은 진단의 열이 BOM·탭·보조 평면 문자를 지나도 실제 VS Code 위치와 맞는지 대조한다.
test("maps Unicode, BOM, tab and end-of-line positions to VS Code UTF-16 ranges", () => {
  const line = "\uFEFF한😀\tx";
  assert.deepEqual(diagnosticOffsets(line, 1, true), [1, 2]);
  assert.deepEqual(diagnosticOffsets(line, 2, true), [2, 4]);
  assert.deepEqual(diagnosticOffsets(line, 3, true), [4, 5]);
  assert.deepEqual(diagnosticOffsets(line, 4, true), [5, 6]);
  assert.deepEqual(diagnosticOffsets(line, 1, false), [0, 1]);
  assert.deepEqual(diagnosticOffsets(line, 5, true), [6, 6]);
  assert.deepEqual(diagnosticOffsets(line, Number.MAX_SAFE_INTEGER), [6, 6]);
  assert.deepEqual(diagnosticOffsets("", 1), [0, 0]);
});

test("reports missing and incompatible tools, rejects mixed output and cancels in-flight checks", async t => {
  const previous = process.cwd();
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "salus tool "));
  t.after(() => {
    process.chdir(previous);
    fs.rmSync(dir, { recursive: true, force: true });
  });
  // Node는 고정된 첫 인수 'check'를 작업 디렉터리의 스크립트로 취급한다.
  // 이로써 모든 플랫폼에서 실제 프로세스 스트림과 종료 코드를 검사한다.
  process.chdir(dir);
  fs.writeFileSync("check", `
    const input = require("node:fs").readFileSync(0, "utf8");
    const args = process.argv.slice(2).join(" ");
    if (input === "legacy") {
      if (args === "--library --max-errors 50 --stdin editor.sal") {
        console.error("usage: salus check [--library] FILE\\n       salus check [--library] --stdin NAME");
        process.exitCode = 2;
      } else if (args === "--library --stdin editor.sal") {
        console.error("editor.sal:2:3: [E_NAME] legacy diagnostic"); process.exitCode = 1;
      } else process.exit(3);
    } else if (args !== "--max-errors 50 --stdin editor.sal") process.exit(3);
    else if (input === "old") {
      console.error("usage: salus check FILE"); process.exitCode = 2;
    } else if (input === "bad") {
      console.error("editor.sal:1:2: [E_TEST] ok\\nprivate-source-text"); process.exitCode = 1;
    } else if (input === "zero") {
      console.error("editor.sal:0:2: [E_TEST] invalid position"); process.exitCode = 1;
    } else if (input === "chatty") {
      process.stdout.write("unexpected stdout");
    } else if (input === "large") {
      process.stderr.write("x".repeat(70000)); process.exitCode = 1;
    } else if (input === "wait") {
      setTimeout(() => {}, 30000);
    } else {
      console.error("editor.sal:1:2: [E_TEST] first\\r\\neditor.sal:3:1: [E_OTHER] second");
      process.exitCode = 1;
    }
  `);
  assert.deepEqual(await checkSource(process.execPath, "진단"), [
    { line: 1, column: 2, code: "E_TEST", message: "first" },
    { line: 3, column: 1, code: "E_OTHER", message: "second" }
  ]);
  assert.deepEqual(await checkSource(process.execPath, "legacy", undefined, false),
    [{ line: 2, column: 3, code: "E_NAME", message: "legacy diagnostic" }]);
  await assert.rejects(checkSource(path.join(dir, "missing checker"), ""), /compilerPath/);
  await assert.rejects(checkSource(process.execPath, "old"), /stdin check support/);
  for (const input of ["bad", "zero", "chatty"]) {
    await assert.rejects(checkSource(process.execPath, input), error => {
      assert.match(error.message, /valid diagnostics/);
      assert.doesNotMatch(error.message, /private-source-text/);
      return true;
    });
  }
  await assert.rejects(checkSource(process.execPath, "large"), /buffer limit/);
  const controller = new AbortController();
  const pending = checkSource(process.execPath, "wait", controller.signal);
  controller.abort();
  await assert.rejects(pending, /cancelled/);
  await assert.rejects(checkSource(process.execPath, "wait", controller.signal), /cancelled/);
});

test("clinical-lint.cjs filters stdlib warnings, parses JSON and builds plaintext QuickFix edits", () => {
  const { isStdlibPath, buildClinicalLintArgs, parseClinicalLintOutput, buildPlaintextReasonEdit } = require("../src/clinical-lint.cjs");
  assert.equal(isStdlibPath("/repo/stdlib/salus/dicom.sal"), true);
  assert.equal(isStdlibPath("/repo/src/app.sal"), false);
  assert.deepEqual(
    buildClinicalLintArgs({ filePath: "/repo/app.sal", isProject: false, requireMain: true, includeStdlib: false }),
    ["lint", "--json", "/repo/app.sal"]
  );
  assert.deepEqual(
    buildClinicalLintArgs({ filePath: "/repo/app.sal", isProject: false, requireMain: false, includeStdlib: true }),
    ["lint", "--json", "--library", "--include-stdlib", "/repo/app.sal"]
  );
  assert.deepEqual(
    buildClinicalLintArgs({ filePath: "/repo/app.salproj", isProject: true, requireMain: false, includeStdlib: true }),
    ["lint", "--json", "--include-stdlib", "/repo/app.salproj"]
  );

  const app = "/repo/src/app.sal";
  const sample = JSON.stringify({
    warnings: [
      { file: "/repo/stdlib/salus/dicom.sal", line: 57, column: 5, function: "f", code: "W_MED_UNSAFE_BLOCK", message: "stdlib warn", fix: "stdlib fix" },
      { file: app, line: 12, column: 3, function: "main", code: "W_MED_PLAINTEXT_NO_REASON", message: "missing reason", fix: "add reason" }
    ]
  });
  const filtered = parseClinicalLintOutput(sample, app, false);
  assert.deepEqual(filtered.map(w => [w.code, w.line, w.column]), [["W_MED_PLAINTEXT_NO_REASON", 12, 3]]);
  assert.equal(parseClinicalLintOutput(sample, "/repo/proj.salproj", true).length, 2);

  const line = "  #[allow(plaintext)] let raw = id.reveal(\"audit\");";
  const edit = buildPlaintextReasonEdit(line);
  assert.ok(edit);
  assert.equal(line.slice(0, edit.start) + edit.newText + line.slice(edit.end),
    '  #[allow(plaintext, reason = "clinical rationale")] let raw = id.reveal("audit");');
  assert.equal(buildPlaintextReasonEdit('#[allow(plaintext, reason = "ok")]'), null);
});

test("safety-views.cjs splits project vs stdlib audit findings and scans safety boundary lines", () => {
  const { groupTraceRows, splitAuditByScope, findSafetyBoundaryLines } = require("../src/safety-views.cjs");
  const grouped = groupTraceRows({
    salusTrace: 1,
    rows: [
      { id: "REQ-1", kind: "requirement", implementations: [{ file: "a.sal", line: 1 }], tests: [{ file: "a.sal", line: 5 }] },
      { id: "REQ-2", kind: "requirement", implementations: [{ file: "a.sal", line: 9 }], tests: [] },
      { id: "RC-1", kind: "risk_control", hazard: "HZ-1", implementations: [], tests: [] }
    ],
    errors: []
  });
  assert.deepEqual(grouped.summary, { total: 3, traced: 1, untested: 1, unimplemented: 1, errorCount: 0 });

  const split = splitAuditByScope({
    runtime_backend: "standalone",
    unsafe_blocks: [
      { file: "/repo/stdlib/salus/dicom.sal", line: 57, function: "b" },
      { file: "/repo/src/qc.sal", line: 10, function: "u" }
    ],
    plaintext_allows: [{ file: "/repo/src/qc.sal", line: 2, function: "p" }],
    extern_functions: [],
    live_io_capabilities: [{ file: "/repo/src/qc.sal", line: 20, function: "io", may_block: true }]
  });
  assert.equal(split.counts.stdlibTotal, 1);
  assert.equal(split.counts.projectUnsafe, 1);
  assert.equal(split.counts.projectPlaintext, 1);
  assert.equal(split.counts.projectBlockingIo, 1);

  const src = [
    "// unsafe { ignored comment",
    "/* /* nested unsafe { */ */",
    'let s = "unsafe { #[allow(plaintext)]";',
    "unsafe {",
    "  #[allow(plaintext)]",
    "}"
  ].join("\n");
  assert.deepEqual(findSafetyBoundaryLines(src).map(h => [h.line, h.kind]), [
    [3, "unsafe"],
    [4, "plaintext"]
  ]);
});

test("codelens.cjs finds trace attributes, requirements lines, and test CodeLenses", () => {
  const { findTraceAttributeMatches, findTestsInSource, findRequirementLine, buildCodeLenses } = require("../src/codelens.cjs");
  const src = [
    'module sample;',
    '#[req("REQ-10")]',
    'fn main() {}',
    '#[test("UT-01")]',
    '#[verifies("REQ-10", "RC-20")]',
    'fn test_req10() { assert(true); }'
  ].join("\n");
  const attrs = findTraceAttributeMatches(src);
  assert.deepEqual(attrs.map(a => [a.kind, a.id, a.line]), [
    ["req", "REQ-10", 1],
    ["test_id", "UT-01", 3],
    ["verifies", "REQ-10", 4],
    ["verifies", "RC-20", 4]
  ]);
  const tests = findTestsInSource(src);
  assert.deepEqual(tests, [{ name: "test_req10", testId: "UT-01", attrLine: 3, fnLine: 5, hasMain: true }]);
  const reqText = "# comment REQ-10\nREQ-10: Dose calculation\nRC-20 Hazard\n";
  assert.deepEqual(findRequirementLine(reqText, "REQ-10"), { line: 1, startCol: 0, endCol: 6 });
  const lenses = buildCodeLenses(src, id => id === "REQ-10" ? { tests: [{ name: "test_req10" }] } : undefined);
  assert.ok(lenses.some(l => l.kind === "run-test" && l.title === "Run Test" && l.line === 3));
  assert.ok(lenses.some(l => l.kind === "debug-test" && l.title === "Debug main()" && l.line === 3));
  assert.ok(lenses.some(l => l.kind === "trace-id" && l.title === "Traced: 1 test(s)" && l.line === 1));
});
