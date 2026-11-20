const assert = require("node:assert/strict");
const { execFileSync } = require("node:child_process");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const { before, test } = require("node:test");
const { checkSource, diagnosticOffsets } = require("../src/lint.cjs");

const root = path.resolve(__dirname, "../../..");
const prototype = path.join(root, "compiler/prototype");
const compiler = path.join(prototype, "build", process.platform === "win32" ? "salus.exe" : "salus");

before(() => execFileSync("make", ["-C", prototype]));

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
  await assert.rejects(checkSource(process.execPath, "old"), /make -C compiler\/prototype/);
  for (const input of ["bad", "zero", "chatty"]) {
    await assert.rejects(checkSource(process.execPath, input), error => {
      assert.match(error.message, /올바른 진단/);
      assert.doesNotMatch(error.message, /private-source-text/);
      return true;
    });
  }
  await assert.rejects(checkSource(process.execPath, "large"), /출력 한도/);
  const controller = new AbortController();
  const pending = checkSource(process.execPath, "wait", controller.signal);
  controller.abort();
  await assert.rejects(pending, /취소/);
  await assert.rejects(checkSource(process.execPath, "wait", controller.signal), /취소/);
});
