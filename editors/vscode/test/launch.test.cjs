const test = require("node:test");
const assert = require("node:assert/strict");
const path = require("node:path");
const fs = require("node:fs");
const os = require("node:os");
const { spawnSync } = require("node:child_process");
const { parse } = require("jsonc-parser");
const { planLaunch } = require(process.env.SALUS_TEST_LAUNCH_CONFIG || "../src/launch-config.cjs");
const { configPath, readConfigPath } = require("../src/replay-profiles.cjs");
const { taskProcess } = require("../src/task-process.cjs");
const { buildProfileArgs, buildTaskArgs } = require("../src/task-provider.cjs");

const profile = {type: "salus", request: "launch", name: "합성 · 예제", program: "한글/프로필 '$x'.sal", runMode: "mir"};
const spaces = {insertSpaces: true, tabSize: 2, eol: "\n"};
function add(text, settings = spaces) {
  const edit = planLaunch(text, profile, settings);
  assert.ok(edit);
  const out = text.slice(0, edit.offset) + edit.content + text.slice(edit.offset + edit.length);
  const errors = [];
  const data = parse(out.replace(/^\uFEFF/, ""), errors, {allowTrailingComma: true});
  assert.deepEqual(errors, []);
  assert.deepEqual(data.configurations.at(-1), profile);
  assert.equal(planLaunch(out, profile, settings), undefined);
  return out;
}

test("creates a launch file in empty or comment-only buffers and keeps its BOM and line endings", () => {
  for (const text of ["", "  ", "// 한글 😀", "\uFEFF/* 설명 */\r\n", "\uFEFF\r\n\t"]) {
    const out = add(text, {insertSpaces: false, tabSize: 8, eol: "\r\n"});
    assert.ok(out.startsWith(text));
    assert.match(out, /\r\n\t"version": "0\.2\.0",\r\n/);
    assert.doesNotMatch(out, /(?<!\r)\n/);
  }
});

test("adds the first configurations property without moving comments on existing properties", () => {
  const text = '{\n  "version": "0.2.0" // 원래 버전의 주석\n}\n';
  assert.ok(add(text).startsWith('{\n  "version": "0.2.0", // 원래 버전의 주석\n  "configurations": ['));
  for (const empty of ["{}", "{ /* root */ }", '{ "configurations": [] }',
    '{ "configurations": [/* trailing from empty array */] }']) add(empty);
});

// 설정을 다시 직렬화하면 기존 주석이 다른 항목에 붙을 수 있다. 새 프로필을 넣은 뒤에도 원래 위치와 쉼표 스타일을 확인한다.
test("keeps comment association and trailing-comma style when adding to populated arrays", () => {
  const old = '{"name":"다른 작업","program":"other.sal","arguments":["}", "/*", "//"]}';
  for (const comma of ["", ","]) {
    const head = '\uFEFF{\r\n\t"compounds": [],\r\n\t"configurations": [\r\n\t\t' + old;
    const tail = '\r\n\t], // 배열 설명\r\n\t"inputs": [],\r\n}\r\n';
    const out = add(head + comma + " // 기존 작업 😀" + tail, {insertSpaces: false, tabSize: 8, eol: "\r\n"});
    assert.ok(out.startsWith(head + ", // 기존 작업 😀\r\n\t\t{\r\n"));
    assert.ok(out.endsWith("\r\n\t\t}" + comma + tail));
  }
  assert.ok(add('{"configurations":[{"name":"first"}, /* 끝 메모 */]}').includes('{"name":"first"}, /* 끝 메모 */'));
});

test("identifies an equivalent profile by value and rejects competing names without overwriting", () => {
  const reversed = Object.fromEntries(Object.entries(profile).reverse());
  assert.equal(planLaunch(JSON.stringify({configurations: [reversed]}), profile, spaces), undefined);
  const other = {...profile, runMode: "native"};
  for (const data of [{configurations: [other]}, {configurations: [profile, other]}, {configurations: [other, profile]},
    {compounds: [{name: profile.name, configurations: []}]}, {configurations: [profile], compounds: [{name: profile.name}]}])
    assert.throws(() => planLaunch(JSON.stringify(data), profile, spaces),
      /Duplicate launch configuration name|Another launch configuration already uses the name/);
});

test("refuses malformed or ambiguous launch files before editing", () => {
  for (const text of ['{"configurations": [}', "[]", '{"configurations": {}}',
    '{"configurations":[],"configurations":[]}', '{"compounds": false}', '/* unfinished'])
    assert.throws(() => planLaunch(text, profile, spaces), /launch\.json/);
});

test("project paths preserve source names and input fixtures that look like editor variables", () => {
  const root = path.resolve("폴더 # % 😀"), relocated = path.resolve("옮긴 폴더");
  for (const child of ["normal.sal", "sub/한글 '$x'.sal", "sub/값 ${file}%20.sal", "file:./literal.sal"]) {
    const file = path.join(root, child);
    const stored = configPath(file, root);
    assert.ok(!stored.includes("${"));
    assert.equal(path.resolve(relocated, readConfigPath(stored, relocated)), path.join(relocated, child));
  }
  const external = path.resolve("외부 ${file} #.txt");
  assert.equal(readConfigPath(configPath(external, root), root), external);
});

test("task processes receive literal path, cwd, linker and argv bytes after VS Code substitution", {skip: process.platform === "win32"}, t => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "salus ${file} "));
  t.after(() => fs.rmSync(dir, {recursive: true, force: true}));
  const clang = path.join(dir, "my ${file} linker");
  const args = ["", " ", "'\"\n", "${", "${file}", "${file}${workspaceFolder}", "자료\\$x", "ends in newline\n"];
  const script = 'const fs=require("node:fs"); console.log(JSON.stringify([process.cwd(),process.env.SALUS_CLANGXX,process.argv.slice(1),fs.readFileSync(0,"hex")]));process.exit(19)';
  const child = taskProcess(process.execPath, ["-e", script, "--", ...args], dir, clang);
  assert.ok(child.args.every(arg => !arg.includes("${")));
  const result = spawnSync(child.command, child.args, {...child.options, input: Buffer.from([0, 10, 255]), encoding: "utf8"});
  assert.equal(result.status, 19, result.stderr);
  assert.deepEqual(JSON.parse(result.stdout), [fs.realpathSync(dir), clang, args, "000aff"]);
  assert.deepEqual(taskProcess("salus", ["check", "x.sal"], "/tmp", "clang++"),
    {command: "salus", args: ["check", "x.sal"], options: {cwd: "/tmp", env: {SALUS_CLANGXX: "clang++"}}});
});

test("buildProfileArgs returns empty array for defaults and emits configured build profile flags", () => {
  const ws = path.resolve("/tmp/salus-ws");
  assert.deepEqual(buildProfileArgs({}, ws), []);
  assert.deepEqual(buildProfileArgs({
    profile: "debug",
    safetyClass: "",
    backend: "",
    reportDir: "",
    reportFormat: "",
    verifyReproducible: false,
    strictReport: false
  }, ws), []);

  // Invalid enum values are ignored cleanly without corrupting CLI flags.
  assert.deepEqual(buildProfileArgs({ safetyClass: "D", backend: "llvm", reportFormat: "xml" }, ws), []);

  const configured = new Map([
    ["profile", "release"],
    ["safetyClass", "C"],
    ["backend", "kcenon"],
    ["reportDir", "dist/report"],
    ["reportFormat", "all"],
    ["verifyReproducible", true],
    ["strictReport", true]
  ]);
  const cfgObj = { get: (key, fallback) => configured.has(key) ? configured.get(key) : fallback };
  assert.deepEqual(buildProfileArgs(cfgObj, ws), [
    "--release",
    "--safety-class", "C",
    "--backend", "kcenon",
    "--report", path.join(ws, "dist/report"),
    "--report-format", "all",
    "--verify-reproducible",
    "--strict-report"
  ]);
});

test("buildTaskArgs constructs CLI arguments for declarative salus tasks", () => {
  const ws = path.resolve("/tmp/salus-ws");
  assert.deepEqual(buildTaskArgs({
    command: "build",
    output: "build/app",
    profile: "release",
    safetyClass: "B",
    backend: "standalone",
    reportDir: "dist/out",
    reportFormat: "html",
    verifyReproducible: true,
    strictReport: true,
    target: "app.salproj"
  }, ws), [
    "build",
    "-o", path.join(ws, "build/app"),
    "--release",
    "--safety-class", "B",
    "--backend", "standalone",
    "--report", path.join(ws, "dist/out"),
    "--report-format", "html",
    "--verify-reproducible",
    "--strict-report",
    path.join(ws, "app.salproj")
  ]);

  assert.deepEqual(buildTaskArgs({
    command: "verify",
    reportDir: "dist/verify",
    reportFormat: "both",
    verifyReproducible: true,
    target: "app.salproj"
  }, ws), [
    "verify",
    "--report", path.join(ws, "dist/verify"),
    "--report-format", "both",
    "--verify-reproducible",
    path.join(ws, "app.salproj")
  ]);

  assert.deepEqual(buildTaskArgs({ command: "test", engines: "both", target: "tests" }, ws), [
    "test", "--engines", "both", path.join(ws, "tests")
  ]);
  assert.deepEqual(buildTaskArgs({ command: "audit", backend: "kcenon", safetyClass: "C", target: "app.sal" }, ws), [
    "audit", "--backend", "kcenon", "--safety-class", "C", path.join(ws, "app.sal")
  ]);
  assert.deepEqual(buildTaskArgs({ command: "sbom", backend: "standalone", args: ["--format", "spdx"], target: "app.salproj" }, ws), [
    "sbom", "--backend", "standalone", "--format", "spdx", path.join(ws, "app.salproj")
  ]);
  assert.deepEqual(buildTaskArgs({ command: "provenance", backend: "standalone", args: ["-b", "dist/app"], target: "app.salproj" }, ws), [
    "provenance", "--backend", "standalone", "-b", "dist/app", path.join(ws, "app.salproj")
  ]);
  assert.deepEqual(buildTaskArgs({
    command: "verify-binary",
    args: ["--provenance", "dist/prov.json", "--policy", "fail-closed"],
    target: "dist/app"
  }, ws), [
    "verify-binary", "--provenance", "dist/prov.json", "--policy", "fail-closed", path.join(ws, "dist/app")
  ]);
  assert.deepEqual(buildTaskArgs({ command: "lint", args: ["--deny-warnings"], target: "src/app.sal" }, ws), [
    "lint", "--deny-warnings", path.join(ws, "src/app.sal")
  ]);
  assert.deepEqual(buildTaskArgs({ command: "trace", args: ["--json"], target: "src" }, ws), [
    "trace", "--json", path.join(ws, "src")
  ]);

  assert.throws(() => buildTaskArgs({ command: "unknown" }, ws), /Unsupported Salus task command/);
});
