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
  while (!condition()) {
    if (Date.now() >= deadline) throw new Error("Timed out waiting for " + label);
    await sleep(50);
  }
}

async function run() {
  const vscode = require("vscode");
  const work = process.env.SALUS_TEST_WORKSPACE;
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
  fs.writeFileSync(path.join(work, "passed"), extension.packageJSON.version);
}

if (require.main === module) {
  const app = process.argv[2];
  assert.ok(app, "Pass the path to the VS Code desktop executable.");
  const extension = path.resolve(process.argv[3] || extensionRoot);
  const prototype = path.join(repo, "compiler/prototype");
  execFileSync("make", ["-C", prototype], { stdio: "inherit" });
  // Short profile paths also fit the macOS extension host's Unix sockets.
  const temp = fs.mkdtempSync(path.join(process.platform === "darwin" ? "/tmp" : os.tmpdir(), "svlint-"));
  try {
    const work = path.join(temp, "workspace");
    fs.mkdirSync(path.join(work, ".vscode"), { recursive: true });
    fs.copyFileSync(path.join(repo, "tests/prototype/cases/unit.sal"), path.join(work, "case.sal"));
    const binary = process.platform === "win32" ? "salus.exe" : "salus";
    fs.writeFileSync(path.join(work, ".vscode/settings.json"), JSON.stringify({
      "salus.lint.compilerPath": path.join(prototype, "build", binary), "files.autoSave": "off"
    }));
    const env = { ...process.env, SALUS_TEST_WORKSPACE: work, SALUS_TEST_EXTENSION: extension };
    delete env.ELECTRON_RUN_AS_NODE;
    delete env.VSCODE_IPC_HOOK_CLI;
    const result = spawnSync(app, ["--disable-updates", "--disable-workspace-trust", "--skip-welcome",
      "--skip-release-notes", "--user-data-dir=" + path.join(temp, "profile"),
      "--extensions-dir=" + path.join(temp, "extensions"), "--extensionDevelopmentPath=" + extension,
      "--extensionTestsPath=" + __filename, work], { stdio: "inherit", timeout: 90000, env });
    if (result.error) throw result.error;
    assert.equal(result.status, 0, "VS Code extension host failed");
    assert.equal(fs.readFileSync(path.join(work, "passed"), "utf8"), require("../package.json").version);
    console.log("Salus lint passed in the VS Code extension host.");
  } finally {
    fs.rmSync(temp, { recursive: true, force: true });
  }
}

module.exports = { run };
