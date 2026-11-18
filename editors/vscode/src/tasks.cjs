const path = require("node:path");
const fs = require("node:fs/promises");
const vscode = require("vscode");
const { resolveCompiler, resolveClang, savedSource, programDirectory } = require("./compiler.cjs");

const exe = process.platform === "win32" ? ".exe" : "";
const foldCase = process.platform === "win32" || process.platform === "darwin";
let sequence = 0;

async function prepare(arg, context) {
  const uri = await savedSource(arg);
  if (!uri) return undefined;
  const compiler = await resolveCompiler({ uri, isUntitled: false }, context);
  const source = uri.fsPath;
  return {
    uri, source, compiler, name: path.basename(source),
    cwd: programDirectory(source),
    scope: vscode.workspace.getWorkspaceFolder(uri) || vscode.TaskScope.Global
  };
}

// <source directory>/.salus-build/<source name without .sal>
function artifact(target) {
  const base = path.posix.basename(target.uri.path);
  let stem = base.replace(/\.sal$/i, "");
  if (stem === "" || stem === "." || stem === "..") stem = base;
  const dir = target.uri.with({ path: path.posix.join(path.posix.dirname(target.uri.path), ".salus-build") });
  const uri = target.uri.with({ path: path.posix.join(dir.path, stem + exe) });
  return { dir, file: uri.fsPath };
}

async function ensureOutput(output) {
  await fs.mkdir(output.dir.fsPath, { recursive: true });
  if (!(await fs.lstat(output.dir.fsPath)).isDirectory()) throw new Error(".salus-build에 실제 빌드 폴더가 필요합니다.");
  const canonical = path.join(await fs.realpath(output.dir.fsPath), path.basename(output.file));
  return foldCase ? canonical.toLowerCase() : canonical;
}

// Resolves true only when this exact task's process reported exit code 0.
function execute(task) {
  const id = task.definition.id;
  const mine = event => event.execution.task.definition.type === "salus" && event.execution.task.definition.id === id;
  return new Promise((resolve, reject) => {
    let code;
    let settled = false;
    const subscriptions = [];
    const finish = error => {
      if (settled) return;
      settled = true;
      subscriptions.forEach(s => s.dispose());
      if (error) reject(error);
      else resolve(code === 0);
    };
    subscriptions.push(
      vscode.tasks.onDidEndTaskProcess(event => { if (mine(event)) code = event.exitCode; }),
      vscode.tasks.onDidEndTask(event => { if (mine(event)) finish(); })
    );
    vscode.tasks.executeTask(task).then(undefined, () => finish(new Error("작업을 시작하지 못했습니다.")));
  });
}

function activateTasks(context) {
  const busy = new Set();

  function task(target, label, command, args, { build = false, compiler = true, clang } = {}) {
    const definition = { type: "salus", id: `${process.pid}-${++sequence}` };
    const options = { cwd: target.cwd };
    if (clang) options.env = { SALUS_CLANGXX: clang };
    const result = new vscode.Task(definition, target.scope, `${label}: ${target.name}`, "salus",
      new vscode.ProcessExecution(command, args, options), compiler ? ["$salus-compiler"] : []);
    if (build) result.group = vscode.TaskGroup.Build;
    result.presentationOptions = {
      reveal: vscode.TaskRevealKind.Always, focus: !build, panel: vscode.TaskPanelKind.Shared, clear: true
    };
    return result;
  }

  // Holds the artifact path until release() so no other build can replace it in between.
  async function build(target) {
    const clang = await resolveClang(target.uri);
    const output = artifact(target);
    const key = await ensureOutput(output);
    if (busy.has(key)) throw new Error("같은 산출물을 만드는 작업이 이미 진행 중입니다.");
    busy.add(key);
    const release = () => busy.delete(key);
    try {
      const ok = await execute(task(target, "빌드", target.compiler,
        ["build", "-o", output.file, target.source], { build: true, clang }));
      if (!ok) throw new Error(`${target.name} 빌드를 완료하지 못했습니다. 작업 터미널을 확인하세요.`);
      return { output, release };
    } catch (error) {
      release();
      throw error;
    }
  }

  const commands = {
    async "salus.runFile"(target) {
      const engine = vscode.workspace.getConfiguration("salus.run", target.uri).get("engine", "ast");
      const args = engine === "mir" ? ["run", "--engine", "mir", target.source] : ["run", target.source];
      await vscode.tasks.executeTask(task(target, "실행", target.compiler, args));
    },
    async "salus.buildFile"(target) {
      const { output, release } = await build(target);
      release();
      vscode.window.showInformationMessage(`빌드한 실행 파일은 ${output.file}에 있습니다.`);
    },
    async "salus.buildAndRunFile"(target) {
      const { output, release } = await build(target);
      execute(task(target, "실행", output.file, [], { compiler: false }))
        .catch(error => vscode.window.showErrorMessage(error.message))
        .finally(release);
    }
  };

  for (const [name, handler] of Object.entries(commands)) {
    context.subscriptions.push(vscode.commands.registerCommand(name, async arg => {
      try {
        const target = await prepare(arg, context);
        if (target) await handler(target);
      } catch (error) {
        vscode.window.showErrorMessage(error.message);
      }
    }));
  }
}

module.exports = { activateTasks };
