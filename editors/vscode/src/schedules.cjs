const { execFile } = require("node:child_process");
const path = require("node:path");
const vscode = require("vscode");

// Task ids are serialized in decimal by the runtime. Keep them as text so
// identifiers larger than a JavaScript safe integer survive a round trip.
function validPath(value) {
  if (typeof value !== "string" || /\s/.test(value)) return false;
  return /^v1(?:\.(?:0|[1-9][0-9]*)\/(?:[2-9]|[1-9][0-9]+))*$/.test(value);
}

function scheduleArgs({schedulePath, scheduleInput} = {}) {
  return [...(schedulePath ? ["--schedule-path", schedulePath] : []), ...(scheduleInput ? ["--input", scheduleInput] : [])];
}

function resolveSchedule(config, folder, program) {
  if (config.schedulePath !== undefined && !validPath(config.schedulePath)) {
    throw new Error("schedulePath에 스케줄 탐색 결과의 v1 경로를 입력하세요.");
  }
  if (config.scheduleInput === undefined) return config;
  if (!config.schedulePath || typeof config.scheduleInput !== "string" || !config.scheduleInput) {
    throw new Error("scheduleInput에는 schedulePath와 함께 사용할 입력 파일의 경로를 지정하세요.");
  }
  return { ...config, scheduleInput: path.resolve(folder?.uri.fsPath || path.dirname(program), config.scheduleInput) };
}

function search(target, args, signal) {
  return new Promise((resolve, reject) => {
    execFile(target.compiler, args, {cwd: target.cwd, signal, maxBuffer: 8 * 1024 * 1024, windowsHide: true},
      (error, stdout, stderr) => {
        if (signal.aborted) return resolve(undefined);
        const status = {0: "complete", 1: "panic", 3: "limited"}[error?.code ?? 0];
        try {
          const report = JSON.parse(stdout);
          if (!status || report.status !== status || !Number.isSafeInteger(report.runs) || report.runs < 1 ||
              !Array.isArray(report.outcomes) || !report.outcomes.every(o => o && validPath(o.schedulePath) &&
                (o.result === null || Number.isInteger(o.result)) && Number.isSafeInteger(o.runs) && o.runs > 0) ||
              (status === "panic" && (!validPath(report.failure?.schedulePath) || !Number.isSafeInteger(report.failure.line)))) {
            throw new Error();
          }
          resolve(report);
        } catch {
          let message = "스케줄 탐색을 완료하지 못했습니다. 문제 패널의 소스 진단과 Salus 실행 파일 버전을 확인하세요.";
          if (stderr.includes("cannot read program input file")) message = "스케줄 탐색용 입력 파일을 읽을 수 없습니다.";
          if (error?.code === "ERR_CHILD_PROCESS_STDIO_MAXBUFFER") message = "탐색 보고서가 너무 큽니다. CLI에서 실행하거나 탐색 범위를 줄이세요.";
          reject(new Error(message));
        }
      });
  });
}

async function exploreSchedules(target) {
  const folder = vscode.workspace.getWorkspaceFolder(target.uri);
  const config = vscode.workspace.getConfiguration("salus.explore", target.uri);
  const fixture = config.get("inputFile", "");
  const input = fixture ? path.resolve(folder?.uri.fsPath || path.dirname(target.source), fixture) : undefined;
  const args = ["run", "--engine", "mir", "--explore-schedules", "--max-schedules", String(config.get("maxSchedules", 256)),
    "--schedule-depth", String(config.get("depth", 8)), ...scheduleArgs({scheduleInput: input}), target.source];
  const report = await vscode.window.withProgress({
    location: vscode.ProgressLocation.Notification, title: "Salus 태스크 스케줄 탐색", cancellable: true
  }, async (_, token) => {
    const controller = new AbortController();
    const listener = token.onCancellationRequested(() => controller.abort());
    try { return token.isCancellationRequested ? undefined : await search(target, args, controller.signal); }
    finally { listener.dispose(); }
  });
  if (!report) return;
  const items = report.outcomes.map(o => ({
    label: "반환값 " + (o.result ?? "()"), description: o.runs + "회", detail: o.schedulePath, panic: false
  }));
  const failed = report.status === "panic";
  if (failed) items.unshift({
    label: `런타임 패닉 · ${report.failure.line}행`, detail: report.failure.schedulePath, panic: true
  });
  const limits = [report.runLimit && "실행 횟수 상한", report.depthLimit && "깊이 상한"].filter(Boolean);
  const status = failed ? "패닉 발견" : limits.length ? limits.join(" · ") : "모든 경로 완료";
  const chosen = await vscode.window.showQuickPick(items, {
    title: `Salus 스케줄 탐색 · ${report.runs}회 · ${status}`, placeHolder: "다시 디버그할 실행 결과를 선택하세요."
  });
  if (!chosen) return;
  return vscode.debug.startDebugging(folder, {
    type: "salus", request: "launch", name: "Salus 스케줄 재현", program: target.source,
    schedulePath: chosen.detail, scheduleInput: input, stopOnEntry: !chosen.panic, stopOnPanic: chosen.panic
  });
}

module.exports = { exploreSchedules, resolveSchedule, scheduleArgs };
