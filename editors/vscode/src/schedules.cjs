const { execFile } = require("node:child_process");
const path = require("node:path");
const vscode = require("vscode");
const { projectEntry } = require("./compiler.cjs");
const { readConfigPath, validFingerprint, validPath, reportFileName, exploreReport, makeProfile, saveRecord, removeRecord,
  profiles, resultLabel } = require("./replay-profiles.cjs");
const { t } = require("./i18n.cjs");

// 경로 토큰과 입력 지문을 한 인수 묶음으로 복원한다. 입력을 명시적으로 비운 경우도 기본값과 구별한다.
function scheduleArgs({schedulePath, scheduleInput, scheduleFingerprint} = {}) {
  return [...(schedulePath ? ["--schedule-path", schedulePath] : []),
    ...(scheduleFingerprint ? ["--expect-replay", scheduleFingerprint] : []), ...(scheduleInput ? ["--input", scheduleInput] : [])];
}

function resolveSchedule(config, folder, program) {
  if (config.schedulePath !== undefined && !validPath(config.schedulePath)) {
    throw new Error(t("Enter a v1 schedule path from schedule exploration in schedulePath."));
  }
  if (config.scheduleFingerprint !== undefined && (!config.schedulePath || !validFingerprint(config.scheduleFingerprint))) {
    throw new Error(t("scheduleFingerprint requires the source/input digest from matching schedule exploration."));
  }
  if (config.scheduleInput === undefined) return config;
  if (!config.schedulePath || typeof config.scheduleInput !== "string" || !config.scheduleInput) {
    throw new Error(t("Specify an input file path in scheduleInput for use with schedulePath."));
  }
  const base = folder?.uri.fsPath || path.dirname(program);
  return { ...config, scheduleInput: path.resolve(base, readConfigPath(config.scheduleInput, base)) };
}

// 탐색 한 단계를 실행한다. 응답은 거부하지 않고 {error, stdout, stderr}로 돌려주며, 취소하면 undefined다.
function explorer(target, signal) {
  return args => new Promise(resolve => {
    execFile(target.compiler, args, {cwd: target.cwd, signal, maxBuffer: 8 * 1024 * 1024, windowsHide: true},
      (error, stdout, stderr) => resolve(signal.aborted ? undefined : {error, stdout, stderr}));
  });
}

// 탐색 결과에서 실패한 경로와 재현 조건을 함께 읽는다. 그 조합을 곧바로 디버그하거나 나중에 쓸 프로필에 저장할 수 있다.
// 로컬 모듈을 연결한 프로그램은 CLI가 협상한 탐색에 linked.debugger:true로 답할 때만 같은 방식으로 디버그·저장한다.
// 협상을 모르는 이전 CLI의 보고서(debugger:false)는 이전처럼 선택한 경로를 MIR 인터프리터에서 다시 실행한다
// (salus run --engine mir --schedule-path PATH --expect-replay ID).
async function exploreSchedules(target, directory, save = false, replay = undefined) {
  const folder = vscode.workspace.getWorkspaceFolder(target.uri);
  const config = vscode.workspace.getConfiguration("salus.explore", target.uri);
  const fixture = config.get("inputFile", "");
  const input = fixture ? path.resolve(folder?.uri.fsPath || path.dirname(target.source), fixture) : undefined;
  const args = ["run", "--engine", "mir", "--explore-schedules", "--max-schedules", String(config.get("maxSchedules", 256)),
    "--schedule-depth", String(config.get("depth", 8)), ...scheduleArgs({scheduleInput: input})];
  const explored = await vscode.window.withProgress({
    location: vscode.ProgressLocation.Notification, title: t("Salus Schedule Exploration"), cancellable: true
  }, async (_, token) => {
    const controller = new AbortController();
    const listener = token.onCancellationRequested(() => controller.abort());
    try {
      return token.isCancellationRequested ? undefined : await exploreReport(explorer(target, controller.signal), args, target.source, save);
    }
    finally { listener.dispose(); }
  });
  if (!explored) return;
  const {report} = explored;
  const items = report.outcomes.map(o => ({
    label: t("Return {0}", resultLabel(o)), description: t("{0} runs", o.runs), detail: o.schedulePath, panic: false, result: o.result,
    ...(o.resultKind !== undefined ? {resultKind: o.resultKind} : {})
  }));
  const failed = report.status === "panic";
  const linked = report.linked !== undefined;
  // 연결한 프로그램의 패닉은 실패한 파일 이름을 함께 보여 준다. 행 번호가 어느 파일의 것인지 분명해야 한다.
  // UTF-8이 아닌 경로 바이트("fileEncoding":"hex")는 16진 문자열 대신 원래 이름에 \xNN을 섞어 보여 준다.
  const where = report.failure?.file ? reportFileName(report.failure.file, report.failure.fileEncoding) + " " : "";
  if (failed) items.unshift({
    label: t("Runtime Panic - {0}line {1}", where, report.failure.line), detail: report.failure.schedulePath, panic: true, line: report.failure.line,
    ...(linked ? {file: report.failure.file, fileEncoding: report.failure.fileEncoding} : {})
  });
  const limits = [report.runLimit && t("Run limit"), report.depthLimit && t("Depth limit")].filter(Boolean);
  const status = failed ? t("Panic found") : limits.length ? limits.join(" · ") : t("All paths explored");
  // 협상하지 않은 연결 보고서(debugger:false)는 이전 판의 디버거 없는 재현만 연다. 디버그·저장 항목은 내지 않는다.
  if (linked && !report.linked.debugger) return replayLinked(target, report, items, input, status, save, replay);
  const files = linked ? t(" - {0} files", report.linked.sources.length) : "";
  const extras = save ? [] : [
    ...(report.fingerprint ? [{label: t("$(save) Save replay profile from list..."), store: true}] : []),
    // 연결한 프로그램은 이전 판의 지문 고정 MIR 실행도 계속 고를 수 있다. 디버거·저장과 따로 결과를 다시 고른다.
    ...(linked ? [{label: t("$(terminal) Replay with MIR interpreter without debugger..."), run: true}] : [])];
  let chosen = await vscode.window.showQuickPick([...items, ...extras], {
    title: t("Salus Schedule Exploration - {0} runs - {1}{2}", report.runs, status, files),
    placeHolder: save ? t("Select an execution outcome to save.") : t("Select an execution outcome to debug.")
  });
  if (chosen?.run) {
    const picked = await vscode.window.showQuickPick(items, {title: t("Select Exploration Outcome for MIR Replay")});
    if (picked) return runLinked(target, picked, report, input, replay);
    return;
  }
  if (chosen?.store) {
    save = true;
    chosen = await vscode.window.showQuickPick(items, {title: t("Select Exploration Outcome to Save")});
  }
  if (!chosen) return;
  // 연결한 프로그램의 패닉 기록은 실패한 모듈 파일을 이름에 보여 주려고 보고서의 표기 그대로 담는다.
  const record = {uri: target.uri.toString(), program: target.source, input, pathToken: chosen.detail,
    fingerprint: report.fingerprint, panic: chosen.panic, line: chosen.line, result: chosen.result,
    ...(chosen.resultKind !== undefined ? {resultKind: chosen.resultKind} : {}),
    ...(chosen.file !== undefined ? {file: chosen.file} : {}), ...(chosen.fileEncoding ? {fileEncoding: chosen.fileEncoding} : {})};
  if (save) {
    await saveRecord(directory, record);
    vscode.window.showInformationMessage(t("Saved replay profile. Open it from 'Replay Saved Schedule'."));
    return;
  }
  if (!report.fingerprint) vscode.window.showInformationMessage(t("This Salus binary does not support source/input fingerprint checks; replaying task path only."));
  return vscode.debug.startDebugging(folder, makeProfile(record));
}

// 협상하지 않은(이전 CLI의) 여러 파일 보고서에는 이전 판과 같이 디버그·저장 항목을 내지 않는다. 고른 경로는 같은
// 소스·입력 지문을 확인하며 MIR로 다시 실행한다.
async function replayLinked(target, report, items, input, status, save, replay) {
  const files = report.linked.sources.length;
  if (save) vscode.window.showInformationMessage(
    t("Linked programs ({0} files) cannot save debug replay profiles with this Salus; running selected path via MIR.", files));
  const chosen = await vscode.window.showQuickPick(items, {
    title: t("Salus Schedule Exploration - {0} runs - {1}{2}", report.runs, status, t(" - {0} files", files)),
    placeHolder: t("Linked programs cannot be debugged directly here; replaying selected path via MIR.")
  });
  if (!chosen) return;
  return runLinked(target, chosen, report, input, replay);
}

// 고른 경로를 같은 소스·입력 지문을 확인하며 MIR 인터프리터에서 다시 실행한다. 디버그 세션이나 저장 기록을 만들지 않는다.
function runLinked(target, chosen, report, input, replay) {
  const options = {schedulePath: chosen.detail, scheduleFingerprint: report.fingerprint, scheduleInput: input};
  if (!replay) {
    const command = ["salus", "run", "--engine", "mir", ...scheduleArgs(options), target.source].join(" ");
    return vscode.window.showInformationMessage(t("Replay this path in CLI: {0}", command));
  }
  return replay(target, options);
}

async function replaySaved(target, directory) {
  const folder = vscode.workspace.getWorkspaceFolder(target.uri);
  const entries = await profiles(directory, uri => uri === target.uri.toString(), folder?.uri.fsPath);
  if (!entries.length) {
    vscode.window.showInformationMessage(t("No saved schedules for this file. Save one via 'Save Schedule Replay Profile'."));
    return;
  }
  const items = entries.map(entry => ({label: entry.config.name, detail: entry.config.schedulePath, entry}));
  const choice = await vscode.window.showQuickPick([...items, {label: t("$(trash) Delete saved item..."), }], {title: t("Replay Saved Salus Schedule")});
  if (!choice) return;
  if (choice.entry) return vscode.debug.startDebugging(folder, choice.entry.config);
  const remove = await vscode.window.showQuickPick(items, {title: t("Select Salus Schedule to Delete")});
  if (remove) await removeRecord(directory, remove.entry.key);
}

// 폴더 없는 창의 동적 구성은 활성 문서의 저장 항목이다. 활성 문서가 .salproj이면 저장 항목은 그 entry의 URI로
// 저장되므로(명령은 매니페스트에서 시작 파일로 옮겨 간다) 디스크의 매니페스트가 가리키는 entry도 함께 찾는다.
async function folderlessScope(context) {
  const document = vscode.window.activeTextEditor.document;
  const scope = [document.uri.toString()];
  if (document.languageId === "salus-project" && !document.isUntitled) {
    try { scope.push((await projectEntry(document.uri, context)).entry.toString()); }
    catch { /* 읽을 수 없는 매니페스트는 활성 문서의 항목만 보여 준다. */ }
  }
  return scope;
}

function registerProfiles(context, directory) {
  context.subscriptions.push(vscode.debug.registerDebugConfigurationProvider("salus", {
    async provideDebugConfigurations(folder) {
      if (!vscode.workspace.isTrusted) return [];
      const active = vscode.window.activeTextEditor?.document.uri;
      if (!folder && (!active || vscode.workspace.getWorkspaceFolder(active))) return [];
      const scope = folder ? undefined : await folderlessScope(context);
      const entries = await profiles(directory, uri => folder ?
        vscode.workspace.getWorkspaceFolder(vscode.Uri.parse(uri))?.uri.toString() === folder.uri.toString() : scope.includes(uri),
      folder?.uri.fsPath);
      return entries.map(entry => entry.config);
    }
  }, vscode.DebugConfigurationProviderTriggerKind.Dynamic));
}

module.exports = { exploreSchedules, replaySaved, registerProfiles, resolveSchedule, scheduleArgs };
