const path = require("node:path");
const { spawn } = require("node:child_process");
const vscode = require("vscode");
const { t } = require("./i18n.cjs");
const { resolveCompiler, savedSource, savedProgram, projectEntry, programDirectory, readableFile, replayDirectory } =
  require("./compiler.cjs");
const { SalusDebugSession, participates } = require("./debug-adapter.cjs");
const { resolveSchedule, scheduleArgs } = require("./schedules.cjs");
const { readConfigPath } = require("./replay-profiles.cjs");

const { recordArgs, replayArgs, resolveRecording } = require("./recordings.cjs");

// 판별 원문 저장소로 재생하는 구성인지 본다. 이 구성은 원래 경로가 없거나 특수 파일이어도 처리계가 저장소로 재생한다.
const storedReplay = config => Boolean(config.replayFile && config.sourcesFrom);

function sourceUri(program, folder) {
  const open = vscode.workspace.textDocuments.find(document =>
    ["file", "vscode-remote"].includes(document.uri.scheme) && document.uri.fsPath === program);
  if (open) return open.uri;
  const local = vscode.Uri.file(program);
  const host = folder?.uri || vscode.workspace.workspaceFolders?.[0]?.uri;
  return host?.scheme === "vscode-remote" ? host.with({ path: local.path }) : local;
}

// 프로그램의 stdin/stdout은 터미널에 남는다. 추가 파이프 두 개는 디버거만 사용한다.
// 재생 시에는 녹화 파일(여러 판 기록이면 판별 원문 저장소도)을 열고, 새 세션에서는 선택한 스케줄과 녹화 경로(판별 원문
// 저장소 포함)를 debug --editor에 전달한다.
function launchProgram(compiler, config) {
  const { program } = config;
  const args = config.replayFile
    ? replayArgs(config, true)
    : ["debug", "--editor", ...(config.showStrings && !config.recordFile ? ["--show-strings"] : []), ...recordArgs(config), ...scheduleArgs(config), program];
  const child = spawn(compiler, args, {
    cwd: storedReplay(config) ? replayDirectory(program) : programDirectory(program),
    stdio: ["pipe", "pipe", "pipe", "pipe", "pipe"], windowsHide: true
  });
  const writes = new vscode.EventEmitter();
  const streams = [child.stdout, child.stderr];
  let input = [];
  let opened = false;
  let ended = false;
  let status = "";
  let previousCR = false;

  function endLine() {
    child.stdin.write(input.join("") + "\n");
    input = [];
    writes.fire("\r\n");
  }

  for (const stream of streams) {
    let afterCR = false;
    stream.setEncoding("utf8").pause();
    stream.on("data", text => {
      const prefix = afterCR && text.startsWith("\n") ? "\n" : "";
      writes.fire(prefix + text.slice(prefix.length).replace(/\r?\n/g, "\r\n"));
      afterCR = text.endsWith("\r");
    });
  }
  child.stdin.on("error", () => {}); // 대기 중인 입력 쓰기 도중 프로세스가 종료될 수 있다.
  child.once("error", () => { status = t("Cannot start the Salus debugger."); });
  child.once("close", (code, signal) => {
    ended = true;
    status ||= t("Salus exited ({0})", signal || code);
    if (opened) writes.fire("\r\n[" + status + "]\r\n");
  });

  const pty = {
    onDidWrite: writes.event,
    open() {
      opened = true;
      for (const stream of streams) stream.resume();
      if (ended) writes.fire("\r\n[" + status + "]\r\n");
    },
    close() {
      opened = false;
      if (!ended) child.kill();
      writes.dispose();
    },
    handleInput(data) {
      if (config.replayFile || ended || child.stdin.destroyed || child.stdin.writableEnded) return;
      for (const c of data) {
        if (c === "\x03") { child.kill(); return; }
        if (c === "\x04") { child.stdin.end(input.join("")); input = []; return; }
        if (c === "\r" || c === "\n") {
          if (!(c === "\n" && previousCR)) endLine();
          previousCR = c === "\r";
        } else {
          previousCR = false;
          if (c === "\x7f" || c === "\b") {
            if (input.length) { input.pop(); writes.fire("\b \b"); }
          } else if (c >= " " || c === "\t") {
            input.push(c);
            writes.fire(c);
          }
        }
      }
    }
  };
  try {
    const terminal = vscode.window.createTerminal({ name: t("Salus Debug - {0}", path.basename(program)), pty, isTransient: true });
    terminal.show(true);
    return child;
  } catch (error) {
    pty.close();
    throw error;
  }
}

// 편집기의 시작 구성과 디버그 어댑터를 연결한다. 일반 프로그램 인수와 디버거 자체의 옵션을 구별한다.
function activateDebug(context, runProgram) {
  const provider = {
    async resolveDebugConfiguration(folder, config) {
      if (!vscode.workspace.isTrusted) return null;
      if (!config.type && !config.request && !config.name) {
        if (!["salus", "salus-project"].includes(vscode.window.activeTextEditor?.document.languageId)) return undefined;
        config = { ...config, type: "salus", request: "launch", name: t("Debug Salus File") };
      }
      if (!config.program || config.program === "${file}") {
        // 열 수 없는 시작 파일(.salproj의 entry 포함)은 열지 않고 경로만 넘긴다. 저장소 재생이면 다음 단계가 처리계에 맡기고,
        // 그 밖에는 다음 단계의 문서 열기·어댑터·처리계가 정의된 오류로 끝낸다.
        const uri = (await savedProgram(undefined, context, { pathOnly: true }))?.uri;
        if (!uri) return null;
        return { ...config, program: uri.fsPath };
      }
      return config;
    },
    async resolveDebugConfigurationWithSubstitutedVariables(folder, config) {
      const file = readConfigPath(config.program, folder?.uri.fsPath);
      if (typeof file !== "string" || (!path.isAbsolute(file) && !folder)) {
        throw new Error(t("Specify an absolute path to the Salus file to debug."));
      }
      const program = path.resolve(folder?.uri.fsPath || "", file);
      // 판별 원문 저장소로 재생하는 구성은 시작 소스를 저장소에서도 얻는다. 원래 경로(.salproj이면 그 entry도)가 없거나 FIFO·
      // 장치·디렉터리이거나 읽을 수 없으면 그 문서를 열지 않고(열기는 실패하거나 FIFO에서 기다린다) 경로 그대로 처리계에
      // 넘긴다. 읽을 수 있는 .salproj의 entry는 문서를 열지 않고 처리계에 물어 정한다. 처리계는 그 경로들을 기다리지 않고
      // 읽는다. 시작 소스가 읽을 수 있는 정규 파일이면 이전과 같이 저장한 문서를 쓴다.
      if (config.replayFile !== undefined && config.sourcesFrom !== undefined) {
        let start = program;
        if (path.extname(program) === ".salproj" && readableFile(program))
          start = (await projectEntry(sourceUri(program, folder), context)).entry.fsPath;
        if (!readableFile(program) || !readableFile(start)) {
          const resolved = resolveRecording({ ...config, program: start }, folder, start);
          return resolveSchedule(resolved, folder, start);
        }
      }
      const uri = (await savedProgram(sourceUri(program, folder), context))?.uri;
      if (!uri) return null;
      const resolved = resolveRecording({ ...config, program: uri.fsPath }, folder, uri.fsPath);
      if (resolved.showStrings && resolved.recordFile) {
        throw new Error(t("Cannot combine showStrings with recordFile."));
      }
      return resolveSchedule(resolved, folder, uri.fsPath);
    }
  };

  const reloads = new WeakMap();
  // 여러 파일 핫 리로드를 협상한 세션의 참여 파일이다(어댑터의 salus/sources 이벤트). 없으면 이전처럼 program만 본다.
  const participants = new Map(); // 세션 id → 참여 파일
  const resumedWithReload = new Set();
  // 저장한 문서가 세션의 소스인지 본다. 연결 세션은 시작 소스와 실제로 읽은 모듈 파일만 해당한다.
  function related(session, file) {
    const files = participants.get(session.id);
    return files ? participates(files, file) : file === session.configuration.program;
  }
  function applyBodies(session) {
    const active = reloads.get(session);
    if (active) { active.again = true; return active.done; }
    const job = {again: false};
    reloads.set(session, job);
    job.done = (async () => {
      try {
        let result;
        do {
          job.again = false;
          try {
            const latest = await session.customRequest("salus/reload");
            if (!result || latest.status === "applied") result = latest;
          }
          catch (error) { if (!job.again) throw error; }
        } while (job.again);
        return result;
      } finally { reloads.delete(session); }
    })();
    return job.done;
  }
  function liveSession() {
    const session = vscode.debug.activeDebugSession;
    return vscode.workspace.isTrusted && session?.type === "salus" && !session.configuration.noDebug &&
      (!session.configuration.replayFile || resumedWithReload.has(session.id)) && !session.configuration.schedulePath
      ? session : undefined;
  }
  const factory = {
    createDebugAdapterDescriptor(debugSession) {
      const messages = new vscode.EventEmitter();
      const adapter = new SalusDebugSession({
        send: message => messages.fire(message),
        run: (config, options) =>
          runProgram(sourceUri(config.program, debugSession.workspaceFolder), config.runMode, { ...config, ...options }),
        async launch(config) {
          if (!vscode.workspace.isTrusted) throw new Error(t("Trust the workspace to debug Salus programs."));
          const uri = sourceUri(config.program, debugSession.workspaceFolder);
          const compiler = await resolveCompiler({ uri, isUntitled: false }, context);
          return launchProgram(compiler, config);
        }
      });
      return new vscode.DebugAdapterInlineImplementation({
        onDidSendMessage: messages.event,
        handleMessage: message => adapter.handleMessage(message),
        dispose() { adapter.dispose(); messages.dispose(); }
      });
    }
  };
  context.subscriptions.push(
    vscode.debug.registerDebugConfigurationProvider("salus", provider),
    vscode.debug.registerDebugAdapterDescriptorFactory("salus", factory),
    vscode.debug.onDidReceiveDebugSessionCustomEvent(event => {
      if (event.session?.type !== "salus") return;
      if (event.event === "salus/sources" && Array.isArray(event.body?.files))
        participants.set(event.session.id, event.body.files);
      if (event.event === "salus/resumeReload") resumedWithReload.add(event.session.id);
    }),
    vscode.debug.onDidTerminateDebugSession(session => {
      participants.delete(session.id);
      resumedWithReload.delete(session.id);
    }),
    // 저장한 파일이 세션의 소스일 때만 적용한다. 무관한 파일을 저장하면 요청을 보내지 않는다. 연결 세션은 저장된 참여
    // 파일 전체를 한 판으로 적용하며, 편집 중인 다른 문서를 저장하지 않는다.
    vscode.workspace.onDidSaveTextDocument(doc => {
      const session = liveSession();
      if (!session || !related(session, doc.uri.fsPath) ||
          !vscode.workspace.getConfiguration("salus.debug", doc.uri).get("reloadOnSave", false)) return;
      applyBodies(session).catch(error => vscode.window.showErrorMessage(error.message));
    }),
    vscode.commands.registerCommand("salus.reloadFunctions", async () => {
      try {
        const session = liveSession();
        if (!session) throw new Error(t("Reload function bodies during a regular Salus F5 debug session."));
        // 연결 세션은 저장된 바이트만 묶는다. 저장하지 않은 참여 문서는 저장하지 않고 포함하지 않았다고 알린다.
        const linked = participants.has(session.id);
        const unsaved = linked ? vscode.workspace.textDocuments
          .filter(doc => doc.isDirty && related(session, doc.uri.fsPath)).map(doc => path.basename(doc.uri.fsPath)) : [];
        if (!linked) {
          const uri = await savedSource(sourceUri(session.configuration.program, session.workspaceFolder));
          if (!uri) return;
        }
        const result = await applyBodies(session);
        const note = unsaved.length ? t(" Unsaved changes were not included: {0}", unsaved.join(", ")) : "";
        if (result.status === "applied") vscode.window.showInformationMessage(t("Applied Salus function bodies. Revision {0}.{1}", result.revision, note));
        else if (note) vscode.window.showInformationMessage(t("No changed function bodies in saved files.{0}", note));
        return result;
      } catch (error) {
        vscode.window.showErrorMessage(error.message);
        return false;
      }
    }),
    vscode.commands.registerCommand("salus.debugFile", async arg => {
      try {
        const uri = (await savedProgram(arg, context))?.uri;
        if (!uri) return false;
        return await vscode.debug.startDebugging(vscode.workspace.getWorkspaceFolder(uri), {
          name: "Salus · " + path.basename(uri.fsPath), type: "salus", request: "launch", program: uri.fsPath
        });
      } catch (error) {
        vscode.window.showErrorMessage(error.message);
        return false;
      }
    })
  );
}

module.exports = { activateDebug };
