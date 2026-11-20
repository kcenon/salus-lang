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

const validFingerprint = value => typeof value === "string" && value.length === 132 && /^v1\.[0-9a-f]{64}\.[0-9a-f]{64}$/.test(value);

// 런타임은 작업 id를 10진수로 직렬화한다. JavaScript 안전 정수보다 큰
// 식별자도 왕복 변환에서 보존되도록 텍스트로 유지한다.
function validPath(value) {
  if (typeof value !== "string" || /\s/.test(value)) return false;
  return /^v1(?:\.(?:0|[1-9][0-9]*)\/(?:[2-9]|[1-9][0-9]+))*$/.test(value);
}

// 로컬 모듈을 연결한 프로그램의 보고서는 linked를 담는다. 단일 소스 보고서에는 이 필드가 없다.
// UTF-8이 아닌 경로가 있을 때만 hexSources가 그 sources 항목의 번호를 오름차순으로 담는다.
// debugger는 질의마다 자기 값만 받는다. 협상한 탐색은 true, 협상하지 않은 탐색(이전 CLI의 응답 포함)은 false다.
// 기본 질의의 true나 협상 질의의 false는 다른 의미일 수 있으므로 형식 밖으로 본다.
function validLinked(linked, negotiated = false) {
  if (linked === undefined) return true;
  const hex = linked?.hexSources;
  return linked.debugger === negotiated && Array.isArray(linked.sources) && linked.sources.length > 1 &&
    (hex === undefined || (Array.isArray(hex) && hex.length > 0 &&
      hex.every((n, i) => Number.isSafeInteger(n) && n >= 0 && n < linked.sources.length && (i === 0 || n > hex[i - 1])))) &&
    linked.sources.every((file, i) => validReportPath(file, hex?.includes(i) ? "hex" : undefined));
}

// 단일 소스 보고서의 실패에는 file이 없다. 연결한 보고서의 실패 파일은 linked.sources 항목 하나와 문자열이 같고,
// 그 항목의 표기(hexSources에 있으면 "hex", 없으면 UTF-8)가 fileEncoding과 같아야 한다. 디코딩하거나 경로를 풀지 않고
// 보고서의 문자열과 번호별 표기를 그대로 비교하므로 같은 문자열 "abff"의 일반·16진 표기도 구별한다.
function validFailureFile(failure, linked) {
  if (failure.file === undefined) return linked === undefined && failure.fileEncoding === undefined;
  if (linked === undefined || !validReportPath(failure.file, failure.fileEncoding)) return false;
  return linked.sources.some((file, i) => file === failure.file &&
    (linked.hexSources?.includes(i) ? "hex" : undefined) === failure.fileEncoding);
}

const EXPLORE_UPGRADE = "재현 구성을 저장하려면 Salus 실행 파일을 0.9.0 이상으로 갱신하세요.";

// 스케줄 탐색의 세 질의 단계다. 앞 단계는 뒤 단계의 옵션을 모두 포함한다.
//   "negotiated"  --debug-sources 1 --fingerprint. 이 판의 CLI가 연결한 프로그램에 linked.debugger:true로 답한다.
//   "fingerprint" --fingerprint. 협상을 모르는 이전 CLI(0.9 이상). 연결한 프로그램은 debugger:false다.
//   "plain"       옵션 없음. --fingerprint도 모르는 CLI이며 지문이 없으므로 저장하지 않는다.
// 이전 CLI는 옵션을 앞에서부터 읽으므로 --debug-sources를 --fingerprint 앞에 둔다. 그러면 --fingerprint를 모르는
// 더 오래된 CLI도 먼저 --debug-sources를 같은 문구로 거부하고, 다음 단계에서 이전과 같이 --fingerprint를 거부한다.
const EXPLORE_LEVELS = [
  {level: "negotiated", extra: ["--debug-sources", "1", "--fingerprint"]},
  {level: "fingerprint", extra: ["--fingerprint"]},
  {level: "plain", extra: []}];

// 옵션 option을 모르는 이전 CLI의 거부다. 그 CLI는 소스를 읽기 전에 옵션 문법만으로 종료 코드 2, 빈 표준 출력과
// 정확히 이 첫 줄, 그 뒤의 사용법("usage: salus check ")으로 끝난다(--debug-sources는 부모 판, --fingerprint는 0.9 이전 판).
// 시간 초과·신호·출력 한계·부분 출력·소스와 입력의 오류·다른 사용법 오류, 문구를 중간에 담기만 한 출력은 이 모양이 아니다.
const oldExploreSyntax = ({error, stdout, stderr}, option) => error?.code === 2 && !error.killed && !error.signal &&
  stdout === "" && typeof stderr === "string" &&
  stderr.startsWith(`salus: unknown, incomplete or repeated option '${option}'\nusage: salus check `);

// 한 단계의 응답을 검사한다. 종료 코드 0·1·3과 보고서의 status가 맞고, 단계가 약속한 지문·linked.debugger를 담아야 한다.
function parseExploreReport({error, stdout, stderr}, level) {
  const code = error ? error.code : 0;
  const status = Number.isInteger(code) && !error?.signal ? {0: "complete", 1: "panic", 3: "limited"}[code] : undefined;
  try {
    const report = JSON.parse(stdout);
    if (!status || report?.status !== status || !Number.isSafeInteger(report.runs) || report.runs < 1 ||
        (level !== "plain" && !validFingerprint(report.fingerprint)) ||
        !Array.isArray(report.outcomes) || !report.outcomes.every(o => o && validPath(o.schedulePath) &&
          (o.result === null || Number.isInteger(o.result)) && Number.isSafeInteger(o.runs) && o.runs > 0) ||
        !validLinked(report.linked, level === "negotiated") ||
        (status === "panic" && (!validPath(report.failure?.schedulePath) || !Number.isSafeInteger(report.failure.line) ||
          !validFailureFile(report.failure, report.linked)))) {
      throw new Error();
    }
    return report;
  } catch {
    let message = "스케줄 탐색을 완료하지 못했습니다. 문제 패널의 소스 진단과 Salus 실행 파일 버전을 확인하세요.";
    if (String(stderr).includes("cannot read program input file")) message = "스케줄 탐색용 입력 파일을 읽을 수 없습니다.";
    if (error?.code === "ERR_CHILD_PROCESS_STDIO_MAXBUFFER") message = "탐색 보고서가 너무 큽니다. CLI에서 실행하거나 탐색 범위를 줄이세요.";
    throw new Error(message);
  }
}

// 스케줄을 탐색해 {report, level}을 돌려준다. run(args)은 {error, stdout, stderr}로 끝나며(거부하지 않는다), 취소하면
// undefined다. 실제 이전 CLI가 새 문법을 거부한 경우에만 다음 단계로 다시 묻는다. 그 밖의 실패(부분 출력·시간 초과·신호·
// 큰 보고서·소스와 입력의 오류·형식 밖의 결과)는 다시 실행하지 않고 알린다. 저장할 때 --fingerprint를 모르는 CLI는
// 갱신을 안내한다.
async function exploreReport(run, args, source, saving = false) {
  for (const {level, extra} of EXPLORE_LEVELS) {
    const result = await run([...args, ...extra, source]);
    if (!result) return undefined;
    if (level === "negotiated" && oldExploreSyntax(result, "--debug-sources")) continue;
    if (level === "fingerprint" && oldExploreSyntax(result, "--fingerprint")) {
      if (saving) throw new Error(EXPLORE_UPGRADE);
      continue;
    }
    return {report: parseExploreReport(result, level), level};
  }
}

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
// "engine":"native"는 빌드한 실행 파일이 --record로 남긴 기록이다. 늘 끝까지 실행한 기록이므로 중단·교체 필드가 붙으면
// 모순이다. 그 밖에는 AST·MIR 기록과 같다. v1은 디버거로 열고(이전 확장도 v1의 모양만 보고 연다), 완주한 v2는 질의가
// 받은 debugger 값을 따른다(협상 질의의 true는 디버거, 협상하지 않은 질의의 false는 noDebug 실행). 처리계는 같은 MIR을
// 해석하는 MIR 인터프리터·디버거로 재생한다. 엔진 필드가 없는 v1 응답(이전 호출자)은 이전처럼 받는다.
function recordingMode(info, negotiated = false) {
  if (!info || typeof info !== "object" || !["external", "embedded", "empty"].includes(info.input)) return undefined;
  if (info.engine === "native" &&
      (info.replayable !== undefined || info.interrupted !== undefined || info.reloads !== undefined)) return undefined;
  if (info.version === 1) return info.replayable === false ? "reloaded" : "debug";
  const linked = info.version === 2 && Number.isInteger(info.sources) && info.sources >= 2 &&
    ["ast", "mir", "native"].includes(info.engine) && Number.isInteger(info.events) && info.events >= 0;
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

// 이름에 넣는 파일 이름이 VS Code의 변수 치환 단계를 거치지 않게 한다(프로그램 이름과 같은 규칙).
const literalName = name => name.replace(/\$\{/g, "%24{");

// 로컬 모듈을 연결한 프로그램의 패닉 기록은 탐색 보고서의 failure.file(과 "hex"이면 fileEncoding)을 그대로 담는다.
// 행 번호가 어느 파일의 것인지 이름에 보여 주기 위한 값이며, 실행 인수에는 쓰지 않는다. 단일 소스 기록에는 없다.
const validRecordFile = record => record.file === undefined ? record.fileEncoding === undefined
  : record.panic === true && validReportPath(record.file, record.fileEncoding);

// 선택한 스케줄과 그 입력·지문을 한 프로필에 둔다. 경로 문자열만 복사해 다른 소스나 입력으로 실행하는 실수를 줄인다.
function makeProfile(record, folder) {
  const where = record.panic && record.file !== undefined ? literalName(reportFileName(record.file, record.fileEncoding)) + " " : "";
  const outcome = record.panic ? `패닉 ${where}${record.line}행` : `반환 ${record.result ?? "()"}`;
  return {
    type: "salus", request: "launch", name: `Salus 재현 · ${literalName(path.basename(record.program))} · ${outcome}`,
    program: configPath(record.program, folder),
    ...(record.input ? {scheduleInput: configPath(record.input, folder)} : {}),
    schedulePath: record.pathToken, scheduleFingerprint: record.fingerprint,
    ...(record.panic ? {stopOnPanic: true} : {stopOnEntry: true})
  };
}

// 이전 판이 저장한 단일 소스 기록의 키는 그대로다. 패닉 파일을 담은 연결 기록만 그 파일과 표기를 키에 더한다.
// 그래서 같은 행 번호라도 다른 모듈의 패닉은 다른 항목이고, 이 필드를 모르는 이전 확장은 그 기록을 목록에 넣지 않는다.
function recordKey(record) {
  const fields = [record.uri, record.input ?? null, record.pathToken, record.fingerprint,
    record.panic, record.panic ? record.line : record.result];
  if (record.file !== undefined) fields.push(record.file, record.fileEncoding ?? null);
  return digest(JSON.stringify(fields));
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
    if (!record || typeof record.uri !== "string" || typeof record.program !== "string" || !validRecordFile(record) ||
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

module.exports = { configPath, readConfigPath, validReportPath, validFingerprint, validPath, recordingMode, readRecordingInfo,
  reportFileName, exploreReport, makeProfile, saveRecord, removeRecord, profiles };
