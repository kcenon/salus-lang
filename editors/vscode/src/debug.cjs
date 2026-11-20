const path = require("node:path");
const { spawn } = require("node:child_process");
const vscode = require("vscode");
const { resolveCompiler, savedSource, savedProgram, programDirectory } = require("./compiler.cjs");
const { SalusDebugSession } = require("./debug-adapter.cjs");
const { resolveSchedule, scheduleArgs } = require("./schedules.cjs");
const { readConfigPath } = require("./replay-profiles.cjs");

const { replayArgs, resolveRecording } = require("./recordings.cjs");

function sourceUri(program, folder) {
  const open = vscode.workspace.textDocuments.find(document =>
    ["file", "vscode-remote"].includes(document.uri.scheme) && document.uri.fsPath === program);
  if (open) return open.uri;
  const local = vscode.Uri.file(program);
  const host = folder?.uri || vscode.workspace.workspaceFolders?.[0]?.uri;
  return host?.scheme === "vscode-remote" ? host.with({ path: local.path }) : local;
}

// 프로그램의 stdin/stdout은 터미널에 남는다. 추가 파이프 두 개는 디버거만 사용한다.
// 재생 시에는 녹화 파일을 열고, 새 세션에서는 선택한 스케줄과 녹화 경로를 debug --editor에 전달한다.
function launchProgram(compiler, config) {
  const { program } = config;
  const args = config.replayFile ? replayArgs(config, true) : ["debug", "--editor", ...(config.recordFile ? ["--record", config.recordFile] : []), ...scheduleArgs(config), program];
  const child = spawn(compiler, args, {
    cwd: programDirectory(program), stdio: ["pipe", "pipe", "pipe", "pipe", "pipe"], windowsHide: true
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
  child.once("error", () => { status = "Salus 디버거를 시작하지 못했습니다."; });
  child.once("close", (code, signal) => {
    ended = true;
    status ||= "Salus 종료 (" + (signal || code) + ")";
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
    const terminal = vscode.window.createTerminal({ name: "Salus 디버그 · " + path.basename(program), pty, isTransient: true });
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
        config = { ...config, type: "salus", request: "launch", name: "Salus 파일 디버그" };
      }
      if (!config.program || config.program === "${file}") {
        const uri = (await savedProgram(undefined, context))?.uri;
        if (!uri) return null;
        return { ...config, program: uri.fsPath };
      }
      return config;
    },
    async resolveDebugConfigurationWithSubstitutedVariables(folder, config) {
      const file = readConfigPath(config.program, folder?.uri.fsPath);
      if (typeof file !== "string" || (!path.isAbsolute(file) && !folder)) {
        throw new Error("디버그할 Salus 파일의 절대 경로를 지정하세요.");
      }
      const program = path.resolve(folder?.uri.fsPath || "", file);
      const uri = (await savedProgram(sourceUri(program, folder), context))?.uri;
      if (!uri) return null;
      const resolved = resolveRecording({ ...config, program: uri.fsPath }, folder, uri.fsPath);
      return resolveSchedule(resolved, folder, uri.fsPath);
    }
  };

  const reloads = new WeakMap();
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
      !session.configuration.replayFile && !session.configuration.schedulePath ? session : undefined;
  }
  const factory = {
    createDebugAdapterDescriptor(debugSession) {
      const messages = new vscode.EventEmitter();
      const adapter = new SalusDebugSession({
        send: message => messages.fire(message),
        run: (config, options) =>
          runProgram(sourceUri(config.program, debugSession.workspaceFolder), config.runMode, { ...config, ...options }),
        async launch(config) {
          if (!vscode.workspace.isTrusted) throw new Error("디버깅하려면 작업 공간을 신뢰하세요.");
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
    vscode.workspace.onDidSaveTextDocument(doc => {
      const session = liveSession();
      if (!session || doc.uri.fsPath !== session.configuration.program ||
          !vscode.workspace.getConfiguration("salus.debug", doc.uri).get("reloadOnSave", false)) return;
      applyBodies(session).catch(error => vscode.window.showErrorMessage(error.message));
    }),
    vscode.commands.registerCommand("salus.reloadFunctions", async () => {
      try {
        const session = liveSession();
        if (!session) throw new Error("일반 Salus F5 디버그 세션에서 함수 본문을 적용하세요.");
        const uri = await savedSource(sourceUri(session.configuration.program, session.workspaceFolder));
        if (!uri) return;
        const result = await applyBodies(session);
        if (result.status === "applied") vscode.window.showInformationMessage("Salus 함수 본문을 적용했습니다. 리비전 " + result.revision);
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
