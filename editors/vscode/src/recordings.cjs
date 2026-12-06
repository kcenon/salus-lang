const path = require("node:path");
const { execFile, spawn } = require("node:child_process");
const { promisify } = require("node:util");
const vscode = require("vscode");
const { readRecordingInfo } = require("./replay-profiles.cjs");
const { resolveCompiler, replayDirectory, enterableDirectory } = require("./compiler.cjs");

const recordFilter = { "Salus 실행 기록": ["salrec"] };
const execute = promisify(execFile);

function sessionPath(uri) {
  if (!(uri instanceof vscode.Uri) || !["file", "vscode-remote"].includes(uri.scheme)) {
    throw new Error("확장 호스트에서 열 수 있는 파일을 선택하세요.");
  }
  return uri.fsPath;
}

const blank = value => typeof value !== "string" || !value.trim();

// 디버그 구성이 가리키는 기록 파일과 입력의 경로를 해석한다. 지금 여는 소스와 같은 실행을 재생할 수 있도록 경로 기준을 유지한다.
// keepSources는 기록하는 세션(recordFile)의 판별 원문 저장소(debug --keep-sources), sourcesFrom은 여러 판 기록을 재생할
// 저장소(replay --sources-from)이며 둘 다 작업 폴더 기준의 디렉터리다. 짝 없이 주면 다른 구성 오류와 같이 거부한다.
// resumeRecordFile은 재생 구성(replayFile + resumeAfterEnd)에서 끝난 자리부터 이어 간 세션 전체를 남길 새 기록의 경로다
// (replay --debug --record). 기록 구성의 recordFile은 재생 설정과 함께 쓸 수 없고 어댑터가 기록하는 세션으로 다루므로 따로
// 이름을 둔다. resumeAfterEnd가 참이 아닌 구성이나 기록 구성에 주면 구성 오류다.
function resolveRecording(config, folder, program) {
  const base = folder?.uri.fsPath || path.dirname(program);
  if (config.authenticateSources !== undefined && (typeof config.authenticateSources !== "boolean" ||
      (config.authenticateSources && config.keepSources === undefined && config.resumeKeepSources === undefined)))
    throw new Error("authenticateSources는 keepSources 또는 resumeKeepSources와 함께 쓰는 불리언입니다.");
  if (config.requireSourceAuth !== undefined && (typeof config.requireSourceAuth !== "boolean" ||
      (config.requireSourceAuth && config.sourcesFrom === undefined)))
    throw new Error("requireSourceAuth는 sourcesFrom과 함께 쓰는 불리언입니다.");
  if (config.resumeRecordFile !== undefined && (blank(config.resumeRecordFile) || typeof config.replayFile !== "string" ||
      config.resumeAfterEnd !== true))
    throw new Error("resumeRecordFile에는 replayFile·resumeAfterEnd(true)와 함께 이어 간 세션을 저장할 새 기록 파일 경로를 " +
      "지정하세요.");
  if (config.resumeKeepSources !== undefined && (blank(config.resumeKeepSources) || config.resumeRecordFile === undefined))
    throw new Error("resumeKeepSources에는 resumeRecordFile과 함께 판별 원문 저장소 디렉터리 경로를 지정하세요.");
  if (config.recordFile !== undefined) {
    if (blank(config.recordFile) || config.replayFile !== undefined || config.schedulePath !== undefined ||
        config.replayInput !== undefined || config.sourcesFrom !== undefined)
      throw new Error("recordFile에 새 기록 파일 경로를 지정하고 재생 설정을 제거하세요.");
    if (config.keepSources !== undefined && blank(config.keepSources))
      throw new Error("keepSources에 판별 원문을 저장할 디렉터리 경로를 지정하세요.");
    return { ...config, recordFile: path.resolve(base, config.recordFile),
      ...(config.keepSources !== undefined ? { keepSources: path.resolve(base, config.keepSources) } : {}) };
  }
  if (config.keepSources !== undefined) throw new Error("keepSources는 recordFile과 함께 지정하세요.");
  if (config.replayFile === undefined && config.replayInput === undefined && config.sourcesFrom === undefined) return config;
  if (typeof config.replayFile !== "string" || !config.replayFile.trim())
    throw new Error("replayFile에 .salrec 파일 경로를 지정하세요.");
  if ([config.schedulePath, config.scheduleFingerprint, config.scheduleInput].some(value => value !== undefined))
    throw new Error("실행 기록은 자체 스케줄을 사용합니다. 스케줄 탐색 설정을 제거하세요.");
  if (config.replayInput !== undefined && (typeof config.replayInput !== "string" || !config.replayInput.trim()))
    throw new Error("replayInput에 기록한 프로그램의 입력 파일을 지정하세요.");
  if (config.sourcesFrom !== undefined && blank(config.sourcesFrom))
    throw new Error("sourcesFrom에 기록한 판별 원문 저장소 디렉터리를 지정하세요.");
  return { ...config, replayFile: path.resolve(base, config.replayFile),
    ...(config.replayInput !== undefined ? { replayInput: path.resolve(base, config.replayInput) } : {}),
    ...(config.sourcesFrom !== undefined ? { sourcesFrom: path.resolve(base, config.sourcesFrom) } : {}),
    ...(config.resumeRecordFile !== undefined ? { resumeRecordFile: path.resolve(base, config.resumeRecordFile) } : {}),
    ...(config.resumeKeepSources !== undefined ? { resumeKeepSources: path.resolve(base, config.resumeKeepSources) } : {}) };
}

// 디버그 세션(debug --editor)의 기록 인수다. 판별 원문 저장소는 기록과 함께만 넘긴다.
function recordArgs(config) {
  if (!config.recordFile) return [];
  return ["--record", config.recordFile, ...(config.keepSources ? ["--keep-sources", config.keepSources] : []),
    ...(config.authenticateSources ? ["--authenticate-sources"] : [])];
}

function replayArgs(config, debug) {
  const args = ["replay", config.replayFile, "--source", config.program];
  if (config.replayInput) args.push("--input", config.replayInput);
  if (config.sourcesFrom) args.push("--sources-from", config.sourcesFrom);
  if (config.requireSourceAuth) args.push("--require-source-auth");
  // 이어 간 세션의 새 기록은 디버거 재생에서만 뜻이 있다. 디버깅 없는 재생(Ctrl+F5)에도 그대로 넘겨 Salus의 사용법 오류를 보인다
  // (keepSources와 같다).
  if (debug) args.push("--debug", "--editor");
  else if (config.runMode) {
    if (!["ast", "mir"].includes(config.runMode)) throw new Error("실행 기록 재생에는 AST 또는 MIR 인터프리터를 선택하세요.");
    args.push("--engine", config.runMode);
  }
  if (config.resumeRecordFile) args.push("--record", config.resumeRecordFile);
  if (config.resumeKeepSources) args.push("--keep-sources", config.resumeKeepSources);
  if (config.authenticateSources) args.push("--authenticate-sources");
  return args;
}

async function chooseInput(uri, title) {
  const files = await vscode.window.showOpenDialog({ title, defaultUri: uri, canSelectMany: false });
  return files?.[0];
}

// 입력 파일을 고르는 것과 같은 열기 대화 상자로 폴더 하나를 고른다. 취소하면 undefined다.
async function chooseFolder(uri, title) {
  const folders = await vscode.window.showOpenDialog({ title, defaultUri: uri, canSelectFiles: false,
    canSelectFolders: true, canSelectMany: false });
  return folders?.[0];
}

async function chooseKeptRecordings(store) {
  const kept = new Set();
  let defaultUri = vscode.Uri.joinPath(store, "..");
  const preview = "미리 보기", add = "다른 폴더에서 기록 더 선택…";
  for (;;) {
    const files = await vscode.window.showOpenDialog({ title: "이 저장소를 사용하는 기록 중 남길 모든 기록 선택",
      defaultUri, filters: recordFilter, canSelectMany: true });
    if (!files?.length) return;
    files.forEach(file => kept.add(sessionPath(file)));
    const action = await vscode.window.showQuickPick([preview, add], { title: `남길 Salus 기록 ${kept.size}개 선택됨` });
    if (action === preview) return [...kept];
    if (action !== add) return;
    defaultUri = vscode.Uri.joinPath(files[files.length - 1], "..");
  }
}

async function recordRun(target, runTask, supplied) {
  const { uri, source } = target;
  let { file, input, embedInput = false } = supplied || {};
  if (!file) {
    file = await vscode.window.showSaveDialog({ title: "Salus 실행 기록 저장", filters: recordFilter,
      defaultUri: uri.with({ path: uri.path.replace(/\.sal$/i, "") + ".salrec" }) });
    if (!file) return;
    const mode = await vscode.window.showQuickPick([
      { label: "터미널 입력", description: "소비한 입력의 해시만 저장", file: false },
      { label: "입력 파일 사용", description: "소비한 입력의 해시만 저장", file: true },
      { label: "합성 테스트 입력 포함", description: "소비한 원문을 암호화해 기록에 포함", file: true, embed: true }
    ], { title: "기록할 프로그램의 입력" });
    if (!mode) return;
    if (mode.file) {
      input = await chooseInput(uri, "Salus 프로그램 입력 파일 선택");
      if (!input) return;
    }
    embedInput = mode.embed === true;
  }
  if (embedInput && !input) throw new Error("포함할 합성 테스트 입력 파일을 선택하세요.");
  const mode = vscode.workspace.getConfiguration("salus.run", uri).get("engine", "ast") === "ast" ? "ast" : "mir";
  return runTask(mode.toUpperCase() + " 실행 기록", ["run", "--engine", mode, "--record", sessionPath(file),
    ...(input ? ["--input", sessionPath(input)] : []), ...(embedInput ? ["--embed-input"] : []), source]);
}

// 저장한 기록에 필요한 소스·입력 옵션을 같은 재생 요청으로 전달한다. 재현의 일치 여부는 기록을 생성한 도구가 검사한다.
// v1 기록과, 소스 목록 판 1을 협상한 CLI가 디버거로 열 수 있다고 알린 v2 기록은 첫 문장과 패닉에서 멈추는 디버거로
// 연다(replay --debug --editor). 협상 질의를 모르는 이전 CLI의 v2 기록은 같은 시작 구성을 noDebug로 시작해 작업
// 터미널에서 salus replay를 실행한다. 프로그램 출력·진단과 종료 코드는 그 터미널에 남는다. 핫 리로드·중도 종료한
// 기록은 입력 파일을 묻거나 세션을 열기 전에 그 이유를 알리고 끝낸다. 판별 원문 저장소로 재생할 수 있는 여러 판 기록
// ("sources")은 그 저장소 폴더를 고르게 한 뒤(입력 파일보다 먼저, 취소하면 아무것도 시작하지 않는다) 같은 디버거로
// 연다(replay --sources-from DIR --debug --editor). 끝난 자리를 담은 중단 기록("ended", 여러 판이면 "endedSources")도 같은
// 디버거로 그 자리까지 연다(여러 판이면 같은 저장소 폴더 선택). 끝난 자리는 어댑터가 처리계와 협상해 알린다. 단일 소스
// 프로그램(v1)의 여러 판 기록과 중단 기록도 연결한 프로그램의 것과 같은 방식으로 연다. 끝난 자리를 담지 않은 이전 판의
// 중단 기록("interrupted", 단일 소스 포함)과 순번을 담지 않은 이전 판의 단일 소스 여러 판 기록("unnumbered")은 서로 다른
// 문구로 알리고 열지 않는다.
async function replayRecording(target, supplied) {
  let { file, input, sourcesFrom } = supplied || {};
  if (!file) {
    const files = await vscode.window.showOpenDialog({ title: "재생할 Salus 실행 기록 선택",
      filters: recordFilter, defaultUri: target.uri, canSelectMany: false });
    if (!files?.length) return;
    file = files[0];
  }
  const replayFile = sessionPath(file);
  let info, mode;
  try {
    // 먼저 크기가 유계인 요약을 묻고, 요약을 모르는 이전 CLI의 상세 응답은 모으지 않고 조각마다 판별한다. 출력 한도는
    // readRecordingInfo가 질의마다 정한다(교체 지점이 많은 기록도 판별한다). 시간 제한은 질의마다다.
    // 질의 인수는 절대 경로다. 시작 소스의 디렉터리가 없어졌거나 들어갈 수 없으면 그 위의 들어갈 수 있는 디렉터리에서 묻는다
    // (저장소 재생과 같은 규칙).
    ({ info, mode } = await readRecordingInfo(spawn, target.compiler, replayFile, {
      cwd: enterableDirectory(target.cwd) || !target.source ? target.cwd : replayDirectory(target.source), timeout: 10000,
      windowsHide: true }));
    if (!mode) throw new Error();
  } catch {
    throw new Error("기록을 열 수 없습니다. Salus 0.13 이상의 도구와 기록을 만든 사용자의 키, 파일 상태를 확인하세요.");
  }
  if (mode === "reloaded") throw new Error("핫 리로드 또는 중도 종료한 세션입니다. CLI의 replay --info에서 기록 지점을 확인하세요.");
  if (mode === "unnumbered") throw new Error("이전 판 Salus가 저장한 여러 판 기록이라 함수 본문을 적용한 정지의 순번을 담고 " +
    "있지 않아 재생할 수 없습니다. Salus를 갱신한 뒤 keepSources를 지정해 같은 세션을 다시 기록하면 판별 원문 저장소로 " +
    "재생할 수 있습니다(CLI: replay --info).");
  if (mode === "interrupted") throw new Error("이전 판 Salus가 저장한 중단 기록이라 세션이 멈춘 자리를 담고 있지 않아 재생할 " +
    "수 없습니다. Salus를 갱신한 뒤 같은 세션을 다시 기록하면 멈춘 자리까지 재생할 수 있습니다(CLI: replay --info).");
  const stored = mode === "sources" || mode === "endedSources";
  if (stored && !sourcesFrom) {
    // 저장소는 보통 기록 파일 곁에 둔다. 기록 파일의 디렉터리에서 시작한다.
    sourcesFrom = await chooseFolder(vscode.Uri.joinPath(file, ".."), "기록한 세션의 판별 원문 저장소(keepSources) 폴더 선택");
    if (!sourcesFrom) return;
  }
  if (info.input === "external" && !input) {
    input = await chooseInput(target.uri, "기록할 때 사용한 입력 파일 선택");
    if (!input) return;
  }
  const config = {
    name: "Salus 기록 재생 · " + path.basename(replayFile) +
      (info.mainResult === undefined ? "" : info.mainResult === "ok" ? " · Ok()" : " · Err"),
    type: "salus", request: "launch",
    program: target.source, replayFile, ...(input ? { replayInput: sessionPath(input) } : {}),
    ...(stored ? { sourcesFrom: sessionPath(sourcesFrom) } : {}),
    ...(info.authenticatedSources ? { requireSourceAuth: true } : {})
  };
  const folder = vscode.workspace.getWorkspaceFolder(target.uri);
  if (mode === "run") return vscode.debug.startDebugging(folder, config, { noDebug: true });
  return vscode.debug.startDebugging(folder, { ...config, stopOnEntry: true, stopOnPanic: true });
}

// 미리 보기는 읽기만 하므로 취소할 수 있다. 정리는 종료할 때까지 보고와 진단을 출력 패널에 보낸다.
function previewSources(compiler, args, cwd) {
  return vscode.window.withProgress({ location: vscode.ProgressLocation.Notification,
    title: "Salus 원문 저장소 검사", cancellable: true }, async (_, token) => {
    if (token.isCancellationRequested) return;
    const controller = new AbortController();
    const cancelled = token.onCancellationRequested(() => controller.abort());
    try {
      const result = await execute(compiler, args, { cwd, windowsHide: true, maxBuffer: 64 * 1024 * 1024,
        signal: controller.signal });
      if (!controller.signal.aborted) return result;
    } catch (error) {
      if (!controller.signal.aborted) throw error;
    } finally {
      cancelled.dispose();
    }
  });
}

// 미리 보기의 삭제 목록을 그대로 적용하지 않는다. 같은 보존 기록을 처리계에 다시
// 넘겨 정리 시점의 저장소와 원문 참조를 확인하게 한다.
function pruneSources(compiler, args, cwd, output) {
  return new Promise((resolve, reject) => {
    const child = spawn(compiler, [...args, "--prune"], { cwd, windowsHide: true, stdio: ["ignore", "pipe", "pipe"] });
    const diagnostics = [];
    child.stdout.setEncoding("utf8").on("data", text => output.append(text));
    child.stderr.setEncoding("utf8").on("data", text => diagnostics.push(text));
    child.once("error", reject);
    child.once("close", code => {
      if (diagnostics.length) output.append("\n" + diagnostics.join(""));
      resolve(code);
    });
  });
}

function activateSourceStore(context) {
  const output = vscode.window.createOutputChannel("Salus 원문 저장소 정리");
  let running = false;
  context.subscriptions.push(output, vscode.commands.registerCommand("salus.cleanSourceStore", async () => {
    if (running) return;
    running = true;
    try {
      if (!vscode.workspace.isTrusted) throw new Error("원문 저장소를 정리하려면 작업 공간을 신뢰하세요.");
      const active = vscode.window.activeTextEditor?.document.uri;
      const folders = vscode.workspace.workspaceFolders || [];
      const current = (active && vscode.workspace.getWorkspaceFolder(active)) || (folders.length === 1 ? folders[0] : undefined);
      const store = await chooseFolder(current?.uri, "정리할 Salus 판별 원문 저장소 폴더 선택");
      if (!store) return;
      const directory = sessionPath(store);
      const kept = await chooseKeptRecordings(store);
      if (!kept) return;
      const folder = vscode.workspace.getWorkspaceFolder(store) || current;
      const compiler = await resolveCompiler({ uri: folder?.uri || store, isUntitled: false }, context);
      const cwd = enterableDirectory(folder?.uri.fsPath) ? folder.uri.fsPath : replayDirectory(directory);
      const args = ["sources", directory, ...kept.flatMap(file => ["--keep", file])];
      if (vscode.workspace.getConfiguration("salus", store).get("sources.requireAuthentication", false))
        args.push("--require-source-auth");
      output.clear();
      output.appendLine(`저장소 ${JSON.stringify(directory)}`);
      kept.forEach((file, index) => output.appendLine(`남길 기록 ${index + 1}  ${JSON.stringify(file)}`));
      output.appendLine("\n미리 보기");
      output.show(true);
      let report;
      try {
        const result = await previewSources(compiler, args, cwd);
        if (!result) return;
        if (result.stderr) output.append(result.stderr);
        try { report = JSON.parse(result.stdout); }
        catch (error) { output.append(result.stdout); throw error; }
        output.appendLine(JSON.stringify(report, null, 2));
        if (!Array.isArray(report?.unneeded) || !Array.isArray(report.ignored) || !Number.isSafeInteger(report.stored) ||
          !Array.isArray(report.recordings) || report.recordings.length !== kept.length)
          throw new Error("Salus 원문 저장소 보고서의 형식이 올바르지 않습니다.");
      } catch (error) {
        if (error.stdout) output.append(error.stdout);
        if (error.stderr) output.append(error.stderr);
        else output.appendLine(error.message);
        throw new Error("Salus 원문 저장소를 검사하지 못했습니다. 출력 패널의 보고서와 처리계 설정을 확인하세요.");
      }
      if (!report.unneeded.length) {
        vscode.window.showInformationMessage("Salus 원문 저장소에 지울 후보가 없습니다. 출력 패널에서 보고서를 확인하세요.");
        return;
      }
      const review = "정리 계속…";
      if (await vscode.window.showInformationMessage(`Salus 원문 ${report.unneeded.length}개가 지울 후보입니다. ` +
          "출력 패널에서 보고서를 확인하세요.", review) !== review) return;
      const confirm = "원문 삭제";
      const choice = await vscode.window.showWarningMessage("Salus 판별 원문 저장소를 정리할까요?", { modal: true,
        detail: "최신 Salus는 기록 중인 저장소의 정리를 거부합니다. 이전 Salus로 기록하는 세션은 모두 끝내고, " +
          "저장소를 사용하는 기록 중 남길 모든 기록을 선택했는지 확인하세요. " +
          "Salus는 저장소를 다시 검사해 선택한 기록에 필요하지 않은 원문을 지웁니다. 정리한 원문은 휴지통에 남지 않습니다." }, confirm);
      if (choice !== confirm) return;
      output.appendLine("\n정리 결과");
      output.show(true);
      if (report.authenticated === true && !args.includes("--require-source-auth")) args.push("--require-source-auth");
      const code = await vscode.window.withProgress({ location: vscode.ProgressLocation.Notification,
        title: "Salus 원문 저장소 정리" }, () => pruneSources(compiler, args, cwd, output));
      if (code !== 0) throw new Error("Salus 원문 저장소 정리를 완료하지 못했습니다. 출력 패널에서 정리 결과와 진단을 확인하세요.");
      vscode.window.showInformationMessage("Salus 원문 저장소 정리를 마쳤습니다. 출력 패널에서 정리 결과를 확인하세요.");
    } catch (error) {
      vscode.window.showErrorMessage(error.message);
    } finally {
      running = false;
    }
  }));
}

module.exports = { recordRun, replayRecording, recordArgs, replayArgs, resolveRecording, activateSourceStore };
