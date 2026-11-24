const { spawn } = require("node:child_process");
const path = require("node:path");
const outputLimit = 64 * 1024 * 1024;

// 두 커밋의 영향 분석을 컴파일러에 맡기고 JSON 결과만 읽는다. 취소한 요청은 그 결과로 목록을 갱신하지 않도록 신호를 넘긴다.
function queryImpact(compiler, args, cwd, signal) {
  return new Promise((resolve, reject) => {
    const group = process.platform !== "win32";
    const child = spawn(compiler, args, {cwd, detached: group, windowsHide: true, stdio: ["ignore", "pipe", "pipe"]});
    let stopping = false;
    const stop = () => {
      if (stopping || !child.pid) return;
      stopping = true;
      try { group ? process.kill(-child.pid, "SIGKILL") : child.kill(); }
      catch (error) { if (error.code !== "ESRCH") reject(error); }
    };
    signal.addEventListener("abort", stop, {once: true});
    if (signal.aborted) stop();
    const chunks = [];
    let size = 0;
    function append(text) {
      size += Buffer.byteLength(text);
      if (size <= outputLimit) chunks.push(text);
      else stop();
    }
    child.stdout.setEncoding("utf8").on("data", append);
    child.stderr.setEncoding("utf8").on("data", append);
    child.on("error", () => reject(new Error("Salus 처리계를 시작하지 못했습니다.")));
    child.on("close", code => {
      signal.removeEventListener("abort", stop);
      if (signal.aborted) return resolve();
      if (size > outputLimit) return reject(new Error("변경 보고서가 너무 큽니다. 검사할 폴더나 커밋 범위를 줄이세요."));
      if (![0, 1, 2].includes(code)) return reject(new Error("Git 변경 영향 분석이 중단되었습니다."));
      resolve({code, text: chunks.join("")});
    });
  });
}

function activateImpact(context) {
  const vscode = require("vscode");
  const { resolveCompiler } = require("./compiler.cjs");
  const output = vscode.window.createOutputChannel("Salus 변경 영향");
  const running = new Set();
  context.subscriptions.push(output, new vscode.Disposable(() => { for (const job of running) job.abort(); }),
    vscode.commands.registerCommand("salus.traceImpact", async arg => {
      try {
        if (!vscode.workspace.isTrusted) throw new Error("Git 변경 영향을 분석하려면 작업 공간을 신뢰하세요.");
        const uri = arg instanceof vscode.Uri ? arg : vscode.window.activeTextEditor?.document.uri;
        if (!uri || !["file", "vscode-remote"].includes(uri.scheme))
          throw new Error("Git 작업 폴더의 Salus 파일이나 폴더를 선택하세요.");
        if (!uri.path.endsWith(".sal") && !((await vscode.workspace.fs.stat(uri)).type & vscode.FileType.Directory))
          throw new Error("변경 영향을 확인할 Salus 파일이나 폴더를 선택하세요.");
        const range = await vscode.window.showInputBox({
          title: "Salus 변경 영향을 비교할 Git 커밋", value: "HEAD",
          prompt: "커밋 하나, BASE..TIP 또는 BASE...TIP를 입력하세요.",
          validateInput: text => !text.trim() || text.trim().startsWith("-") ? "Git 커밋 또는 비교 범위를 입력하세요." : undefined
        });
        if (!range) return;
        const compiler = await resolveCompiler({uri}, context);
        const cwd = vscode.workspace.getWorkspaceFolder(uri)?.uri.fsPath || path.dirname(uri.fsPath);
        // VS Code 작업을 실행하면 task.saveBeforeRun이 동작한다. 기록은 Git 객체만 읽는다.
        const report = await vscode.window.withProgress({
          location: vscode.ProgressLocation.Notification, title: "Salus Git 변경 영향 분석", cancellable: true
        }, async (_, token) => {
          const job = new AbortController();
          running.add(job);
          const cancelled = token.onCancellationRequested(() => job.abort());
          if (token.isCancellationRequested) job.abort();
          try { return await queryImpact(compiler, ["trace", "--impact", range.trim(), uri.fsPath], cwd, job.signal); }
          finally { cancelled.dispose(); running.delete(job); }
        });
        if (report) {
          // 여러 폴더를 비교할 때는 완성된 각 결과를 한꺼번에 덧붙인다.
          output.appendLine(JSON.stringify(uri.fsPath) + "  " + range.trim());
          output.appendLine(report.text.trimEnd());
          output.appendLine("");
          output.show(true);
        }
        return report;
      } catch (error) { vscode.window.showErrorMessage(error.message); }
    }));
}

module.exports = { activateImpact, queryImpact };
