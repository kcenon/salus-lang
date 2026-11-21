const path = require("node:path");
const { spawn } = require("node:child_process");
const vscode = require("vscode");
const { readRecordingInfo } = require("./replay-profiles.cjs");

const recordFilter = { "Salus 실행 기록": ["salrec"] };

function sessionPath(uri) {
  if (!(uri instanceof vscode.Uri) || !["file", "vscode-remote"].includes(uri.scheme)) {
    throw new Error("확장 호스트에서 열 수 있는 파일을 선택하세요.");
  }
  return uri.fsPath;
}

// 디버그 구성이 가리키는 기록 파일과 입력의 경로를 해석한다. 지금 여는 소스와 같은 실행을 재생할 수 있도록 경로 기준을 유지한다.
function resolveRecording(config, folder, program) {
  if (config.recordFile !== undefined) {
    if (typeof config.recordFile !== "string" || !config.recordFile.trim() || config.replayFile !== undefined ||
        config.schedulePath !== undefined || config.replayInput !== undefined)
      throw new Error("recordFile에 새 기록 파일 경로를 지정하고 재생 설정을 제거하세요.");
    return { ...config, recordFile: path.resolve(folder?.uri.fsPath || path.dirname(program), config.recordFile) };
  }
  if (config.replayFile === undefined && config.replayInput === undefined) return config;
  if (typeof config.replayFile !== "string" || !config.replayFile.trim())
    throw new Error("replayFile에 .salrec 파일 경로를 지정하세요.");
  if ([config.schedulePath, config.scheduleFingerprint, config.scheduleInput].some(value => value !== undefined))
    throw new Error("실행 기록은 자체 스케줄을 사용합니다. 스케줄 탐색 설정을 제거하세요.");
  if (config.replayInput !== undefined && (typeof config.replayInput !== "string" || !config.replayInput.trim()))
    throw new Error("replayInput에 기록한 프로그램의 입력 파일을 지정하세요.");
  const base = folder?.uri.fsPath || path.dirname(program);
  return { ...config, replayFile: path.resolve(base, config.replayFile),
    ...(config.replayInput !== undefined ? { replayInput: path.resolve(base, config.replayInput) } : {}) };
}

function replayArgs(config, debug) {
  const args = ["replay", config.replayFile, "--source", config.program];
  if (config.replayInput) args.push("--input", config.replayInput);
  if (debug) args.push("--debug", "--editor");
  else if (config.runMode) {
    if (!["ast", "mir"].includes(config.runMode)) throw new Error("실행 기록 재생에는 AST 또는 MIR 인터프리터를 선택하세요.");
    args.push("--engine", config.runMode);
  }
  return args;
}

async function chooseInput(uri, title) {
  const files = await vscode.window.showOpenDialog({ title, defaultUri: uri, canSelectMany: false });
  return files?.[0];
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
// 기록은 입력 파일을 묻거나 세션을 열기 전에 그 이유를 알리고 끝낸다.
async function replayRecording(target, supplied) {
  let { file, input } = supplied || {};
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
    ({ info, mode } = await readRecordingInfo(spawn, target.compiler, replayFile, {
      cwd: target.cwd, timeout: 10000, windowsHide: true }));
    if (!mode) throw new Error();
  } catch {
    throw new Error("기록을 열 수 없습니다. Salus 0.13 이상의 도구와 기록을 만든 사용자의 키, 파일 상태를 확인하세요.");
  }
  if (mode === "reloaded") throw new Error("핫 리로드 또는 중도 종료한 세션입니다. CLI의 replay --info에서 기록 지점을 확인하세요.");
  if (mode === "interrupted") throw new Error("프로그램이 끝나기 전에 멈춘 디버그 세션의 기록입니다. 멈출 때까지 관찰한 " +
    "앞부분만 담겨 있어 재생할 수 없습니다. 핫 리로드를 적용하지 않고 끝까지 실행한 세션을 새 기록으로 저장하세요" +
    "(CLI: replay --info).");
  if (info.input === "external" && !input) {
    input = await chooseInput(target.uri, "기록할 때 사용한 입력 파일 선택");
    if (!input) return;
  }
  const config = {
    name: "Salus 기록 재생 · " + path.basename(replayFile), type: "salus", request: "launch",
    program: target.source, replayFile, ...(input ? { replayInput: sessionPath(input) } : {})
  };
  const folder = vscode.workspace.getWorkspaceFolder(target.uri);
  if (mode === "run") return vscode.debug.startDebugging(folder, config, { noDebug: true });
  return vscode.debug.startDebugging(folder, { ...config, stopOnEntry: true, stopOnPanic: true });
}

module.exports = { recordRun, replayRecording, replayArgs, resolveRecording };
