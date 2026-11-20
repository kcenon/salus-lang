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

// salus replay --info가 보고한 기록의 재생 방식이다. 형식에 맞지 않는 메타데이터는 undefined다.
//   "debug"    v1 기록. 디버거에서 재생한다.
//   "reloaded" 핫 리로드했거나 중도 종료한 v1 세션. 결정적 재생에서 제외한다.
//   "run"      로컬 모듈을 연결한 v2 기록. 디버거 없이(noDebug) 작업 터미널에서 재생한다.
// 메타데이터에는 경로·모듈 이름·입력 원문이 없으므로 소스나 입력 파일이 없어도 판단할 수 있다.
function recordingMode(info) {
  if (!info || typeof info !== "object" || !["external", "embedded", "empty"].includes(info.input)) return undefined;
  if (info.version === 1) return info.replayable === false ? "reloaded" : "debug";
  const linked = info.version === 2 && info.debugger === false && Number.isInteger(info.sources) && info.sources >= 2 &&
    info.replayable === undefined && ["ast", "mir"].includes(info.engine) && Number.isInteger(info.events) && info.events >= 0;
  return linked ? "run" : undefined;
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

module.exports = { configPath, readConfigPath, validReportPath, recordingMode, reportFileName, makeProfile, saveRecord, removeRecord, profiles };
