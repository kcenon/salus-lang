const { execFile } = require("node:child_process");
const path = require("node:path");
const vscode = require("vscode");
const { readConfigPath, validReportPath, reportFileName, makeProfile, saveRecord, removeRecord, profiles } =
  require("./replay-profiles.cjs");

const validFingerprint = value => typeof value === "string" && value.length === 132 && /^v1\.[0-9a-f]{64}\.[0-9a-f]{64}$/.test(value);

// 런타임은 작업 id를 10진수로 직렬화한다. JavaScript 안전 정수보다 큰
// 식별자도 왕복 변환에서 보존되도록 텍스트로 유지한다.
function validPath(value) {
  if (typeof value !== "string" || /\s/.test(value)) return false;
  return /^v1(?:\.(?:0|[1-9][0-9]*)\/(?:[2-9]|[1-9][0-9]+))*$/.test(value);
}

// 경로 토큰과 입력 지문을 한 인수 묶음으로 복원한다. 입력을 명시적으로 비운 경우도 기본값과 구별한다.
function scheduleArgs({schedulePath, scheduleInput, scheduleFingerprint} = {}) {
  return [...(schedulePath ? ["--schedule-path", schedulePath] : []),
    ...(scheduleFingerprint ? ["--expect-replay", scheduleFingerprint] : []), ...(scheduleInput ? ["--input", scheduleInput] : [])];
}

function resolveSchedule(config, folder, program) {
  if (config.schedulePath !== undefined && !validPath(config.schedulePath)) {
    throw new Error("schedulePath에 스케줄 탐색 결과의 v1 경로를 입력하세요.");
  }
  if (config.scheduleFingerprint !== undefined && (!config.schedulePath || !validFingerprint(config.scheduleFingerprint))) {
    throw new Error("scheduleFingerprint에는 해당 스케줄 탐색에서 받은 원본·입력 식별값이 필요합니다.");
  }
  if (config.scheduleInput === undefined) return config;
  if (!config.schedulePath || typeof config.scheduleInput !== "string" || !config.scheduleInput) {
    throw new Error("scheduleInput에는 schedulePath와 함께 사용할 입력 파일의 경로를 지정하세요.");
  }
  const base = folder?.uri.fsPath || path.dirname(program);
  return { ...config, scheduleInput: path.resolve(base, readConfigPath(config.scheduleInput, base)) };
}

const upgrade = "재현 구성을 저장하려면 Salus 실행 파일을 0.9.0 이상으로 갱신하세요.";

// 로컬 모듈을 연결한 프로그램의 보고서는 linked를 담는다. 단일 소스 보고서에는 이 필드가 없다.
// UTF-8이 아닌 경로가 있을 때만 hexSources가 그 sources 항목의 번호를 오름차순으로 담는다.
function validLinked(linked) {
  if (linked === undefined) return true;
  const hex = linked?.hexSources;
  return linked.debugger === false && Array.isArray(linked.sources) && linked.sources.length > 1 &&
    (hex === undefined || (Array.isArray(hex) && hex.length > 0 &&
      hex.every((n, i) => Number.isSafeInteger(n) && n >= 0 && n < linked.sources.length && (i === 0 || n > hex[i - 1])))) &&
    linked.sources.every((file, i) => validReportPath(file, hex?.includes(i) ? "hex" : undefined));
}

function validFailureFile(failure, linked) {
  if (failure.file === undefined) return !linked && failure.fileEncoding === undefined;
  return validReportPath(failure.file, failure.fileEncoding);
}

function search(target, args, signal, fingerprint, saving) {
  return new Promise((resolve, reject) => {
    execFile(target.compiler, [...args, ...(fingerprint ? ["--fingerprint"] : []), target.source],
      {cwd: target.cwd, signal, maxBuffer: 8 * 1024 * 1024, windowsHide: true},
      (error, stdout, stderr) => {
        if (signal.aborted) return resolve(undefined);
        if (fingerprint && error?.code === 2 && stderr.includes("option '--fingerprint'")) {
          if (saving) return reject(new Error(upgrade));
          return resolve(search(target, args, signal, false, false));
        }
        const status = {0: "complete", 1: "panic", 3: "limited"}[error?.code ?? 0];
        try {
          const report = JSON.parse(stdout);
          if (!status || report.status !== status || !Number.isSafeInteger(report.runs) || report.runs < 1 ||
              (fingerprint && !validFingerprint(report.fingerprint)) ||
              !Array.isArray(report.outcomes) || !report.outcomes.every(o => o && validPath(o.schedulePath) &&
                (o.result === null || Number.isInteger(o.result)) && Number.isSafeInteger(o.runs) && o.runs > 0) ||
              !validLinked(report.linked) ||
              (status === "panic" && (!validPath(report.failure?.schedulePath) || !Number.isSafeInteger(report.failure.line) ||
                !validFailureFile(report.failure, report.linked !== undefined)))) {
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

// 탐색 결과에서 실패한 경로와 재현 조건을 함께 읽는다. 그 조합을 곧바로 재생하거나 나중에 쓸 프로필에 저장할 수 있다.
// 로컬 모듈을 연결한 프로그램은 디버거와 저장 프로필이 시작 소스 하나만 다루므로, 선택한 경로를 replay로
// MIR 인터프리터에서 다시 실행한다(salus run --engine mir --schedule-path PATH --expect-replay ID).
async function exploreSchedules(target, directory, save = false, replay = undefined) {
  const folder = vscode.workspace.getWorkspaceFolder(target.uri);
  const config = vscode.workspace.getConfiguration("salus.explore", target.uri);
  const fixture = config.get("inputFile", "");
  const input = fixture ? path.resolve(folder?.uri.fsPath || path.dirname(target.source), fixture) : undefined;
  const args = ["run", "--engine", "mir", "--explore-schedules", "--max-schedules", String(config.get("maxSchedules", 256)),
    "--schedule-depth", String(config.get("depth", 8)), ...scheduleArgs({scheduleInput: input})];
  const report = await vscode.window.withProgress({
    location: vscode.ProgressLocation.Notification, title: "Salus 태스크 스케줄 탐색", cancellable: true
  }, async (_, token) => {
    const controller = new AbortController();
    const listener = token.onCancellationRequested(() => controller.abort());
    try { return token.isCancellationRequested ? undefined : await search(target, args, controller.signal, true, save); }
    finally { listener.dispose(); }
  });
  if (!report) return;
  const items = report.outcomes.map(o => ({
    label: "반환값 " + (o.result ?? "()"), description: o.runs + "회", detail: o.schedulePath, panic: false, result: o.result
  }));
  const failed = report.status === "panic";
  const linked = report.linked !== undefined;
  // 연결한 프로그램의 패닉은 실패한 파일 이름을 함께 보여 준다. 행 번호가 어느 파일의 것인지 분명해야 한다.
  // UTF-8이 아닌 경로 바이트("fileEncoding":"hex")는 16진 문자열 대신 원래 이름에 \xNN을 섞어 보여 준다.
  const where = report.failure?.file ? reportFileName(report.failure.file, report.failure.fileEncoding) + " " : "";
  if (failed) items.unshift({
    label: `런타임 패닉 · ${where}${report.failure.line}행`, detail: report.failure.schedulePath, panic: true, line: report.failure.line
  });
  const limits = [report.runLimit && "실행 횟수 상한", report.depthLimit && "깊이 상한"].filter(Boolean);
  const status = failed ? "패닉 발견" : limits.length ? limits.join(" · ") : "모든 경로 완료";
  if (linked) return replayLinked(target, report, items, input, status, save, replay);
  const choices = !save && report.fingerprint ? [...items, {label: "$(save) 이 목록에서 재현 구성 저장…", store: true}] : items;
  let chosen = await vscode.window.showQuickPick(choices, {
    title: `Salus 스케줄 탐색 · ${report.runs}회 · ${status}`, placeHolder: save ? "저장할 실행 결과를 선택하세요." : "다시 디버그할 실행 결과를 선택하세요."
  });
  if (chosen?.store) {
    save = true;
    chosen = await vscode.window.showQuickPick(items, {title: "저장할 Salus 탐색 결과 선택"});
  }
  if (!chosen) return;
  const record = {uri: target.uri.toString(), program: target.source, input, pathToken: chosen.detail,
    fingerprint: report.fingerprint, panic: chosen.panic, line: chosen.line, result: chosen.result};
  if (save) {
    await saveRecord(directory, record);
    vscode.window.showInformationMessage("실행 구성을 저장했습니다. ‘저장한 스케줄 재현’에서 다시 열 수 있습니다.");
    return;
  }
  if (!report.fingerprint) vscode.window.showInformationMessage("이 Salus 실행 파일은 소스·입력 식별값 검사를 지원하지 않아 태스크 경로만 재현합니다.");
  return vscode.debug.startDebugging(folder, makeProfile(record));
}

// 여러 파일 프로그램에는 디버그·저장 항목을 내지 않는다. 고른 경로는 같은 소스·입력 지문을 확인하며 MIR로 다시 실행한다.
async function replayLinked(target, report, items, input, status, save, replay) {
  const files = report.linked.sources.length;
  if (save) vscode.window.showInformationMessage(
    `로컬 모듈을 가져온 프로그램(파일 ${files}개)의 스케줄은 디버그 재현 구성으로 저장할 수 없습니다. 선택한 경로는 MIR 실행으로 재현합니다.`);
  const chosen = await vscode.window.showQuickPick(items, {
    title: `Salus 스케줄 탐색 · ${report.runs}회 · ${status} · 파일 ${files}개`,
    placeHolder: "여러 파일 프로그램은 디버거로 재현할 수 없습니다. 선택한 경로를 MIR 인터프리터로 다시 실행합니다."
  });
  if (!chosen) return;
  const options = {schedulePath: chosen.detail, scheduleFingerprint: report.fingerprint, scheduleInput: input};
  if (!replay) {
    const command = ["salus", "run", "--engine", "mir", ...scheduleArgs(options), target.source].join(" ");
    return vscode.window.showInformationMessage("이 경로는 CLI에서 재현하세요: " + command);
  }
  return replay(target, options);
}

async function replaySaved(target, directory) {
  const folder = vscode.workspace.getWorkspaceFolder(target.uri);
  const entries = await profiles(directory, uri => uri === target.uri.toString(), folder?.uri.fsPath);
  if (!entries.length) {
    vscode.window.showInformationMessage("이 파일의 저장된 스케줄이 없습니다. ‘스케줄 재현 구성 저장’에서 결과를 선택하세요.");
    return;
  }
  const items = entries.map(entry => ({label: entry.config.name, detail: entry.config.schedulePath, entry}));
  const choice = await vscode.window.showQuickPick([...items, {label: "$(trash) 저장 항목 삭제…"}], {title: "저장한 Salus 스케줄 재현"});
  if (!choice) return;
  if (choice.entry) return vscode.debug.startDebugging(folder, choice.entry.config);
  const remove = await vscode.window.showQuickPick(items, {title: "삭제할 Salus 스케줄 선택"});
  if (remove) await removeRecord(directory, remove.entry.key);
}

function registerProfiles(context, directory) {
  context.subscriptions.push(vscode.debug.registerDebugConfigurationProvider("salus", {
    async provideDebugConfigurations(folder) {
      if (!vscode.workspace.isTrusted) return [];
      const active = vscode.window.activeTextEditor?.document.uri;
      if (!folder && (!active || vscode.workspace.getWorkspaceFolder(active))) return [];
      const entries = await profiles(directory, uri => folder ?
        vscode.workspace.getWorkspaceFolder(vscode.Uri.parse(uri))?.uri.toString() === folder.uri.toString() : uri === active.toString(),
      folder?.uri.fsPath);
      return entries.map(entry => entry.config);
    }
  }, vscode.DebugConfigurationProviderTriggerKind.Dynamic));
}

module.exports = { exploreSchedules, replaySaved, registerProfiles, resolveSchedule, scheduleArgs };
