const { createHash, randomUUID } = require("node:crypto");
const fs = require("node:fs/promises");
const path = require("node:path");
const { fileURLToPath, pathToFileURL } = require("node:url");

const digest = text => createHash("sha256").update(text).digest("hex");

function configPath(file, folder) {
  if (folder) {
    const relative = path.relative(folder, file);
    if (relative && relative !== ".." && !relative.startsWith(".." + path.sep) && !path.isAbsolute(relative)) {
      const parts = relative.split(path.sep);
      const local = parts.join("/");
      // 리터럴 파일 이름이 VS Code의 변수 치환 단계를 거치지 않게 한다.
      if (local.includes("${") || local.startsWith("file:./")) return "file:./" + parts.map(encodeURIComponent).join("/");
      return local;
    }
  }
  return file.includes("${") ? pathToFileURL(file).href : file;
}

function readConfigPath(value, folder) {
  if (typeof value !== "string") return value;
  if (value.startsWith("file:///")) return fileURLToPath(value);
  if (value.startsWith("file:./") && folder)
    return fileURLToPath(new URL(value, pathToFileURL(folder + path.sep)));
  return value;
}

// 탐색 보고서의 경로("hex"이면 바이트의 소문자 16진 표기)가 바른 형식인지 본다.
const validReportPath = (value, encoding) => typeof value === "string" && value.length > 0 &&
  (encoding === undefined || (encoding === "hex" && /^(?:[0-9a-f]{2})+$/.test(value)));

// salus replay의 기록 메타데이터가 정한 재생 방식이다. 형식에 맞지 않는 메타데이터는 undefined다.
//   "debug"    v1 기록, 또는 소스 목록 판 1을 협상한 질의(--info --debug-sources 1)가 "debugger":true로 알린 v2 기록.
//              replay --debug --editor로 첫 문장에서 멈춘 디버거를 연다.
//   "reloaded" 핫 리로드했거나 중도 종료한 v1 세션. 결정적 재생에서 제외한다.
//   "run"      협상하지 않은 --info(이전 CLI)가 "debugger":false로 알린 v2 기록. 디버거 없이(noDebug) 작업 터미널에서 재생한다.
//   "interrupted" 프로그램이 끝나기 전에 멈춘 v2 MIR 디버그 세션(debug --record). 관찰한 앞부분만 담겨 재생하지 않는다.
//              두 질의 모두 "debugger":false, "replayable":false, "interrupted":true, "reloads":[]다.
// negotiated는 협상 질의의 응답인지다. 완주한 v2에서 각 질의는 자기 값만 받는다. 이전 질의의 true나 협상 질의의 false는
// 다른 의미일 수 있으므로 열지 않는다. 메타데이터에는 경로·모듈 이름·입력 원문이 없으므로 소스나 입력 파일이 없어도 판단한다.
// 이 판보다 이전의 확장은 중단한 v2를 형식 밖(undefined)으로 보고 열지 않는다.
function recordingMode(info, negotiated = false) {
  if (!info || typeof info !== "object" || !["external", "embedded", "empty"].includes(info.input)) return undefined;
  if (info.version === 1) return info.replayable === false ? "reloaded" : "debug";
  const linked = info.version === 2 && Number.isInteger(info.sources) && info.sources >= 2 &&
    ["ast", "mir"].includes(info.engine) && Number.isInteger(info.events) && info.events >= 0;
  if (!linked) return undefined;
  if (info.replayable === false) {
    const stopped = info.engine === "mir" && info.debugger === false && info.interrupted === true &&
      Array.isArray(info.reloads) && info.reloads.length === 0;
    return stopped ? "interrupted" : undefined;
  }
  // 완주한 v2의 응답에는 중단·교체 필드가 없다(세 판의 실제 CLI 모두). 하나라도 있으면 replayable 없이 모순된 응답이므로
  // 다른 질의로 다시 묻지 않고 열지 않는다. 그 밖의 모르는 필드는 앞으로의 확장을 위해 무시한다.
  if (info.replayable !== undefined || info.interrupted !== undefined || info.reloads !== undefined ||
      info.debugger !== negotiated) return undefined;
  return negotiated ? "debug" : "run";
}

// 협상 질의를 모르는 이전 CLI의 거부다. 그 CLI는 기록을 열기 전에 옵션 문법만으로 종료 코드 2, 빈 표준 출력과
// 이 첫 줄 뒤의 사용법으로 끝난다. 인증·읽기 실패, 다른 키, 시간 초과와 신호는 이 모양이 아니므로 대체하지 않는다.
const OLD_REPLAY_SYNTAX = "salus: invalid or repeated replay option\nusage: ";
const oldReplaySyntax = error => error?.code === 2 && !error.killed && !error.signal && error.stdout === "" &&
  typeof error.stderr === "string" && error.stderr.startsWith(OLD_REPLAY_SYNTAX);

// 기록을 인증해 메타데이터만 읽는다(프로그램·소스·입력 파일 없음). 먼저 소스 목록 판 1을 협상하고, 실제 이전 CLI가
// 그 문법을 거부한 경우에만 이전 --info로 다시 묻는다. exec는 promisify(execFile)와 같은 모양이다.
// 돌려주는 mode가 undefined이면 열 수 없는 기록이다. 그 밖의 실패는 그대로 던진다.
async function readRecordingInfo(exec, compiler, file, options) {
  const query = async extra => JSON.parse((await exec(compiler, ["replay", file, "--info", ...extra], options)).stdout);
  let info, negotiated = true;
  try {
    info = await query(["--debug-sources", "1"]);
  } catch (error) {
    if (!oldReplaySyntax(error)) throw error;
    negotiated = false;
    info = await query([]);
  }
  return { info, negotiated, mode: recordingMode(info, negotiated) };
}

// 문자마다 따로 디코딩하므로 ignoreBOM이 없으면 이름 어디에 있든 U+FEFF가 BOM으로 여겨져 사라진다.
const strictUtf8 = new TextDecoder("utf-8", {fatal: true, ignoreBOM: true});
const utf8Size = lead => lead < 0x80 ? 1 : lead >= 0xc2 && lead <= 0xdf ? 2 : lead >= 0xe0 && lead <= 0xef ? 3
  : lead >= 0xf0 && lead <= 0xf4 ? 4 : 0;

// 탐색 보고서가 가리킨 파일의 이름을 보여 줄 문자열로 바꾼다. "fileEncoding":"hex"인 경로는 원래 바이트로 되돌려
// 마지막 '/' 뒤의 이름에서 유효한 UTF-8 문자는 그대로, 나머지 바이트는 \xNN으로 쓴다.
function reportFileName(value, encoding) {
  if (encoding !== "hex") return path.basename(value);
  const bytes = Buffer.from(value, "hex");
  const name = bytes.subarray(bytes.lastIndexOf(0x2f) + 1);
  let label = "";
  for (let i = 0; i < name.length;) {
    const size = utf8Size(name[i]);
    let text;
    try { text = size && i + size <= name.length ? strictUtf8.decode(name.subarray(i, i + size)) : undefined; }
    catch { text = undefined; }
    if (text === undefined) {
      label += "\\x" + name[i].toString(16).padStart(2, "0");
      i += 1;
    } else {
      label += text;
      i += size;
    }
  }
  return label;
}

// 선택한 스케줄과 그 입력·지문을 한 프로필에 둔다. 경로 문자열만 복사해 다른 소스나 입력으로 실행하는 실수를 줄인다.
function makeProfile(record, folder) {
  const outcome = record.panic ? `패닉 ${record.line}행` : `반환 ${record.result ?? "()"}`;
  return {
    type: "salus", request: "launch", name: `Salus 재현 · ${path.basename(record.program).replace(/\$\{/g, "%24{")} · ${outcome}`,
    program: configPath(record.program, folder),
    ...(record.input ? {scheduleInput: configPath(record.input, folder)} : {}),
    schedulePath: record.pathToken, scheduleFingerprint: record.fingerprint,
    ...(record.panic ? {stopOnPanic: true} : {stopOnEntry: true})
  };
}

function recordKey(record) {
  return digest(JSON.stringify([record.uri, record.input ?? null, record.pathToken, record.fingerprint,
    record.panic, record.panic ? record.line : record.result]));
}

// 서로 다른 기록을 저장할 때 기존 항목과 합친다. 한 요청의 갱신으로 다른 재현 경로가 사라지지 않게 한다.
async function saveRecord(directory, record) {
  await fs.mkdir(directory, {recursive: true, mode: 0o700});
  const tmp = path.join(directory, randomUUID() + ".tmp");
  const file = await fs.open(tmp, "wx", 0o600);
  try {
    try {
      await file.writeFile(JSON.stringify(record));
      await file.sync();
    } finally { await file.close(); }
    // 완전한 레코드를 한 번의 이름 변경으로 게시한다. 다른 증인의 동시 저장은 다른 파일을 건드린다.
    await fs.rename(tmp, path.join(directory, recordKey(record) + ".json"));
  } finally {
    await fs.rm(tmp, {force: true});
  }
}

async function removeRecord(directory, key) {
  if (!/^[a-f0-9]{64}$/.test(key)) throw new Error("잘못된 재현 구성 식별값입니다.");
  await fs.rm(path.join(directory, key + ".json"), {force: true});
}

async function profiles(directory, include, folder) {
  const entries = [];
  const shortNames = new Map();
  let names;
  try { names = await fs.readdir(directory); }
  catch (error) { if (error.code === "ENOENT") return []; throw error; }
  for (const name of names.filter(n => /^[0-9a-f]{64}\.json$/.test(n)).sort()) {
    const key = name.slice(0, -5);
    let record;
    try { record = JSON.parse(await fs.readFile(path.join(directory, name), "utf8")); }
    catch (error) { if (error.code === "ENOENT" || error instanceof SyntaxError) continue; throw error; }
    if (!record || typeof record.uri !== "string" || typeof record.program !== "string" ||
        recordKey(record) !== key || !include(record.uri)) continue;
    const config = makeProfile(record, folder);
    const shortName = config.name + " · " + key.slice(-12);
    shortNames.set(shortName, (shortNames.get(shortName) || 0) + 1);
    entries.push({key, config, shortName});
  }
  // VS Code는 동적 구성을 이름으로 기억한다. 다른 증인을 저장해도
  // F5가 "(2)" 같은 순번의 이전 점유자를 선택하게 되어서는 절대 안 된다.
  for (const {key, config, shortName} of entries) {
    config.name = shortNames.get(shortName) === 1 ? shortName : config.name + " · " + key;
  }
  return entries;
}

module.exports = { configPath, readConfigPath, validReportPath, recordingMode, readRecordingInfo, reportFileName, makeProfile, saveRecord, removeRecord, profiles };
