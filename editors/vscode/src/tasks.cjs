const path = require("node:path");
const os = require("node:os");
const fs = require("node:fs/promises");
const vscode = require("vscode");
const { resolveCompiler, resolveClang, savedProgram, programDirectory, readableFile, replayDirectory } = require("./compiler.cjs");
const { exploreSchedules, replaySaved, registerProfiles, scheduleArgs } = require("./schedules.cjs");
const { registerProjectLaunch } = require("./launch.cjs");
const { taskProcess } = require("./task-process.cjs");
const { activateImpact } = require("./impact.cjs");
const { buildProfileArgs } = require("./task-provider.cjs");
const { t } = require("./i18n.cjs");

const { recordRun, replayRecording, replayArgs, activateSourceStore } = require("./recordings.cjs");

const exe = process.platform === "win32" ? ".exe" : "";
const foldCase = process.platform === "win32" || process.platform === "darwin";
let sequence = 0;

async function prepare(arg, context, options) {
  const program = await savedProgram(arg, context, options);
  if (!program) return undefined;
  const { uri, project } = program;
  const compiler = program.compiler || await resolveCompiler({ uri, isUntitled: false }, context);
  const source = uri.fsPath;
  return {
    uri, project, source, compiler, name: path.basename(source),
    cwd: programDirectory(source),
    scope: vscode.workspace.getWorkspaceFolder(uri) || vscode.TaskScope.Global
  };
}

async function emptyConsole(context) {
  if (!vscode.workspace.isTrusted) throw new Error(t("Salus programs can only run in a trusted workspace."));
  const folders = vscode.workspace.workspaceFolders || [];
  const folder = folders.length > 1 ? await vscode.window.showWorkspaceFolderPick({ placeHolder: t("Select workspace folder to open REPL") }) : folders[0];
  if (folders.length > 1 && !folder) return;
  const uri = folder?.uri || context.globalStorageUri;
  const compiler = await resolveCompiler({ uri, isUntitled: false }, context);
  return { uri, compiler, name: folder?.name || "Salus", cwd: folder?.uri.fsPath || os.homedir(),
    scope: folder || vscode.TaskScope.Global };
}

// <소스 디렉터리>/.salus-build/<.sal을 뺀 소스 이름>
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
  if (!(await fs.lstat(output.dir.fsPath)).isDirectory()) throw new Error(t(".salus-build must be a real directory."));
  const canonical = path.join(await fs.realpath(output.dir.fsPath), path.basename(output.file));
  return foldCase ? canonical.toLowerCase() : canonical;
}

// 대화형 프로그램이 입력을 받을 수 있도록 VS Code가 작업을 수락하면 반환한다.
// 그 완료는 이 제출에 속하며, 수락이 확정되기 전에 끝나는 경우도 포함한다.
// 시작·종료 이벤트는 이번에 요청한 실행과 연결한다. 취소나 매우 빠른 종료가 있어도 호출자에게 정확한 작업 상태를 돌려준다.
async function startTask(task, { signal, onStart } = {}) {
  if (signal?.aborted) throw new Error(t("Execution cancelled."));
  const id = task.definition.id;
  const mine = event => event.execution.task.definition.type === "salus" && event.execution.task.definition.id === id;
  let execution, complete;
  let code = 1;
  const done = new Promise(resolve => { complete = resolve; });
  const cancel = () => execution?.terminate();
  function cleanup() {
    processStart.dispose();
    processEnd.dispose();
    taskEnd.dispose();
    signal?.removeEventListener("abort", cancel);
  }
  // VS Code는 터미널 프로세스가 종료 대상으로 등록되기 전에 작업을 수락할 수 있다.
  const processStart = vscode.tasks.onDidStartTaskProcess(event => {
    if (!mine(event)) return;
    execution = event.execution;
    if (signal?.aborted) cancel();
  });
  const processEnd = vscode.tasks.onDidEndTaskProcess(event => {
    if (!mine(event)) return;
    execution = undefined;
    if (Number.isInteger(event.exitCode)) code = event.exitCode;
  });
  const taskEnd = vscode.tasks.onDidEndTask(event => {
    if (!mine(event)) return;
    cleanup();
    complete(signal?.aborted ? 130 : code);
  });
  signal?.addEventListener("abort", cancel, { once: true });
  try {
    await vscode.tasks.executeTask(task);
  } catch {
    cleanup();
    throw new Error(t("Failed to start Salus task."));
  }
  if (!signal?.aborted) onStart?.();
  return { done };
}

function createSalusTask(target, label, command, args, { build = false, compiler = true, clang } = {}) {
  const firstArg = Array.isArray(args) ? args[0] : undefined;
  const taskCommand = typeof firstArg === "string" && /^[a-z][a-z0-9-]*$/.test(firstArg) ? firstArg : "exec";
  const definition = { type: "salus", command: taskCommand, id: `${process.pid}-${++sequence}` };
  const processInfo = taskProcess(command, args, target.cwd, clang);
  const result = new vscode.Task(definition, target.scope, `${label}: ${target.name}`, "salus",
    new vscode.ProcessExecution(processInfo.command, processInfo.args, processInfo.options), compiler ? ["$salus-compiler"] : []);
  if (build) result.group = vscode.TaskGroup.Build;
  result.presentationOptions = {
    reveal: vscode.TaskRevealKind.Always, focus: !build, panel: vscode.TaskPanelKind.Shared, clear: true
  };
  return result;
}

function activateTasks(context) {
  const busy = new Set();
  const savedSchedules = path.join(context.globalStorageUri.fsPath, "schedules-v1");
  registerProfiles(context, savedSchedules);
  registerProjectLaunch(context, savedSchedules);
  activateImpact(context);
  activateSourceStore(context);

  const task = createSalusTask;

  // release()까지 산출물 경로를 붙잡아 그 사이 다른 빌드가 이를 교체하지 못하게 한다.
  // 현재 소스와 출력 경로를 정해 네이티브 빌드를 실행한다. 실행 명령은 빌드의 성공 여부를 확인한 다음 산출물을 사용한다.
  async function build(target, options) {
    const clang = await resolveClang(target.uri);
    const output = artifact(target);
    const key = await ensureOutput(output);
    if (busy.has(key)) throw new Error(t("Another build for the same output artifact is already running."));
    busy.add(key);
    const release = () => busy.delete(key);
    try {
      const buildCfg = vscode.workspace.getConfiguration("salus.build", target.uri);
      const profileArgs = buildProfileArgs(buildCfg, target.cwd);
      const job = await startTask(task(target, t("Build"), target.compiler,
        ["build", "-o", output.file, ...profileArgs, ...scheduleArgs({schedulePath: options?.schedulePath,
          scheduleFingerprint: options?.scheduleFingerprint}), target.source], { build: true, clang }), options);
      const code = await job.done;
      if (code !== 0) {
        const error = new Error(t("Build failed for {0}. Check the task terminal.", target.name));
        error.exitCode = code;
        throw error;
      }
      return { output, release };
    } catch (error) {
      release();
      throw error;
    }
  }

  async function startProgram(target, mode, options) {
    if (options?.replayFile) {
      const args = replayArgs({ ...options, program: target.source, runMode: mode }, false);
      return startTask(task(target, t("Replay Recording"), target.compiler, args), options);
    }
    if (options?.recordFile) {
      mode ??= "mir";
      if (!["ast", "mir"].includes(mode)) throw new Error(t("Select AST or MIR interpreter to record execution."));
      // 디버거 없는 실행은 리로드하지 않는다. keepSources는 salus run이 받지 않으므로 넘겨서 CLI의 사용법 오류를 보인다.
      return startTask(task(target, t("Record Run"), target.compiler,
        ["run", "--engine", mode, "--record", options.recordFile,
          ...(options.keepSources ? ["--keep-sources", options.keepSources] : []),
          ...(options.authenticateSources ? ["--authenticate-sources"] : []), target.source]), options);
    }
    if (mode === undefined) mode = vscode.workspace.getConfiguration("salus.run", target.uri).get("engine", "ast");
    if (mode === "ast" || mode === "mir") {
      const args = ["run", ...(mode === "mir" ? ["--engine", "mir"] : []), ...scheduleArgs(options), target.source];
      return startTask(task(target, t("Run"), target.compiler, args), options);
    }
    if (mode !== "native") throw new Error(t("Select a Salus execution mode: ast, mir, or native."));
    const native = vscode.workspace.getConfiguration("salus.native", target.uri);
    const workers = native.get("jobWorkers", -1);
    if (!Number.isInteger(workers) || workers < -1 || workers > 64)
      throw new Error(t("Set salus.native.jobWorkers to an integer from -1 to 64."));
    const orders = native.get("workerPriorities", []);
    if (!Array.isArray(orders) || orders.length > 64 || orders.some(order =>
      !Array.isArray(order) || !order.length || new Set(order).size !== order.length ||
      order.some(grade => !["High", "Normal", "Low"].includes(grade))))
      throw new Error(t("List High, Normal, Low without duplicates for each worker in salus.native.workerPriorities."));
    if (orders.length && workers >= 0 && workers !== orders.length)
      throw new Error(t("Set salus.native.jobWorkers to -1 or match the length of salus.native.workerPriorities."));
    const { output, release } = await build(target, options);
    try {
      const args = scheduleArgs({scheduleInput: options?.scheduleInput});
      if (workers >= 0) args.push("--job-workers", String(workers));
      for (const order of orders) args.push("--job-worker-order", order.join(","));
      if (native.get("jobStats", false)) args.push("--job-stats");
      const job = await startTask(task(target, t("Run"), output.file, args, { compiler: false }), options);
      return { done: job.done.finally(release) };
    } catch (error) {
      release();
      throw error;
    }
  }

  // 고른 탐색 경로를 디버거 없이 MIR 실행으로 재현한다. 이 판에서는 여러 파일 탐색 목록의 ‘디버거 없이 MIR 실행으로 재현…’을
  // 명시적으로 고른 경우, 협상을 모르는 이전 판 CLI의 연결 보고서(debugger:false)에서는 고른 모든 결과가 이 경로다.
  // 진단은 작업 터미널과 문제 패널에 남는다.
  const replaySchedule = (target, options) => startProgram(target, "mir", options);

  const commands = {
    "salus.runFile": target => startProgram(target),
    "salus.runProject": target => startProgram(target),
    async "salus.verifyProject"(target) {
      if (!target.project) throw new Error(t("Open a .salproj file to verify."));
      const clang = await resolveClang(target.project);
      return startTask(task(target, t("Verify Project"), target.compiler, ["verify", target.project.fsPath], { clang }));
    },
    "salus.traceFile": target => startTask(task(target, t("Trace Requirements"), target.compiler, ["trace", target.source])),
    "salus.runFileWith": (target, mode) => startProgram(target, mode),
    "salus.startRepl": target => startTask(task(target, "REPL", target.compiler,
      target.source ? ["repl", target.source] : ["repl"], { compiler: false })),
    "salus.recordRun": (target, supplied) => recordRun(target,
      (label, args) => startTask(task(target, label, target.compiler, args)), supplied),
    "salus.replayRecording": replayRecording,
    "salus.exploreSchedules": target => exploreSchedules(target, savedSchedules, false, replaySchedule),
    "salus.saveSchedule": target => exploreSchedules(target, savedSchedules, true, replaySchedule),
    "salus.replaySavedSchedule": target => replaySaved(target, savedSchedules),
    async "salus.buildFile"(target) {
      const { output, release } = await build(target);
      release();
      vscode.window.showInformationMessage(t("Built executable: {0}", output.file));
    },
    "salus.buildAndRunFile": target => startProgram(target, "native")
  };

  for (const [name, handler] of Object.entries(commands)) {
    context.subscriptions.push(vscode.commands.registerCommand(name, async (arg, supplied) => {
      try {
        // 사용자가 엔진을 고르는 동안 호출한 편집기를 대상으로 유지한다.
        const uri = arg instanceof vscode.Uri ? arg : vscode.window.activeTextEditor?.document.uri;
        let mode;
        if (name === "salus.runFileWith") {
          const selected = await vscode.window.showQuickPick([
            { label: t("AST Interpreter"), mode: "ast" },
            { label: t("MIR Interpreter"), mode: "mir" },
            { label: t("Build Native & Run"), mode: "native" }
          ], { title: t("Salus Execution Mode"), placeHolder: t("Select execution mode for this run.") });
          if (!selected) return;
          mode = selected.mode;
        }
        const blank = name === "salus.startRepl" && !(arg instanceof vscode.Uri) &&
          vscode.window.activeTextEditor?.document.languageId !== "salus";
        // 실행 기록 재생은 원본을 옮기거나 지운 뒤에도 판별 원문 저장소로 재생하므로, 열 수 없는 시작 파일(.salproj의 entry
        // 포함)을 열지 않고 경로만으로 기록 질의까지 간다(compiler.cjs의 savedProgram pathOnly).
        const target = blank ? await emptyConsole(context)
          : await prepare(uri, context, { pathOnly: name === "salus.replayRecording" });
        if (target) await handler(target, name === "salus.runFileWith" ? mode : supplied);
      } catch (error) {
        vscode.window.showErrorMessage(error.message);
      }
    }));
  }

  // 판별 원문 저장소로 재생하는 noDebug 구성(Ctrl+F5)은 원래 시작 소스가 없거나 특수 파일·읽을 수 없는 파일이어도 처리계가
  // 저장소로 재생하므로, 그 문서를 열지 않고(prepare는 문서를 열어 저장한다) 경로 그대로 작업을 만든다. 작업 디렉터리는 있는
  // 디렉터리다(replayDirectory).
  async function storedTarget(uri) {
    const source = uri.fsPath;
    const compiler = await resolveCompiler({ uri, isUntitled: false }, context);
    return { uri, source, compiler, name: path.basename(source), cwd: replayDirectory(source),
      scope: vscode.workspace.getWorkspaceFolder(uri) || vscode.TaskScope.Global };
  }

  return async (uri, mode, options) => {
    const stored = options?.replayFile && options?.sourcesFrom;
    // 신뢰하지 않는 작업 공간에서는 문서를 여는 이전 경로(prepare의 신뢰 검사)로 끝낸다.
    const target = stored && vscode.workspace.isTrusted && !readableFile(uri.fsPath) ? await storedTarget(uri)
      : await prepare(uri, context);
    if (!target) throw new Error(t("Execution cancelled."));
    const job = await startProgram(target, mode, options);
    return job.done;
  };
}

module.exports = { activateTasks, createSalusTask, startTask };
