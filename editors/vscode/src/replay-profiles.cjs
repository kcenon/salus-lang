const { createHash, randomUUID } = require("node:crypto");
const { StringDecoder } = require("node:string_decoder");
const fs = require("node:fs/promises");
const path = require("node:path");
const { fileURLToPath, pathToFileURL } = require("node:url");
const { t } = require("./i18n.cjs");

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

const EXPLORE_UPGRADE = () => t("Update the Salus compiler to 0.9.0 or newer to save replay profiles.");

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
          (o.result === null || Number.isInteger(o.result)) && validResultKind(o) &&
          Number.isSafeInteger(o.runs) && o.runs > 0) ||
        !validLinked(report.linked, level === "negotiated") ||
        (status === "panic" && (!validPath(report.failure?.schedulePath) || !Number.isSafeInteger(report.failure.line) ||
          !validFailureFile(report.failure, report.linked)))) {
      throw new Error();
    }
    return report;
  } catch {
    let message = t("Schedule exploration did not finish. Check Problems panel diagnostics and Salus version.");
    if (String(stderr).includes("cannot read program input file")) message = t("Cannot read input file for schedule exploration.");
    if (error?.code === "ERR_CHILD_PROCESS_STDIO_MAXBUFFER") message = t("Exploration report is too large. Run from the CLI or reduce exploration bounds.");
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
//   "debug"    v1 기록, 또는 소스 목록 판 1을 협상한 질의(요약 질의 포함)가 "debugger":true로 알린 v2 기록.
//              replay --debug --editor로 첫 문장에서 멈춘 디버거를 연다.
//   "reloaded" 핫 리로드했거나 중도 종료한 v1 세션, 또는 함수 본문을 바꾼 v2 MIR 디버그 세션(debug --record의 여러 판
//              기록, 중도 종료 포함). 결정적 재생에서 제외한다. v2는 세 질의 모두 "debugger":false, "replayable":false와
//              교체 지점 하나 이상이다. 상세 질의는 교체 지점마다 정지 지점의 "source"와 바꾼 파일의 "changed"를 담은
//              "reloads", 요약 질의는 그 수 "reloadCount"다.
//   "run"      협상하지 않은 --info(이전 CLI)가 "debugger":false로 알린, 적용한 리로드 없이 완주한 v2 기록(replayable·중단·
//              교체 필드 없음). 디버거 없이(noDebug) 작업 터미널에서 재생한다.
//   "interrupted" 끝난 자리("end")를 담지 않은 v2 중단 기록이다. 이전 판 CLI(8efb95b까지)가 쓴 중단 기록으로, 이 판의
//              CLI도 그 자리를 모르므로 재생하지 않는다. 세 질의 모두 "debugger":false, "replayable":false, "interrupted":true
//              이고 "end"가 없다. 교체 지점이 있어도 같다(이전 판의 여러 판 중단 기록, "sourcesFrom":false이거나 없음).
//              끝난 자리를 담지 않은 단일 소스(v1) 중단 기록(0.36.0과 함께 나온 CLI 이전의 판이 썼다)도 같다.
//   "unnumbered" 교체 지점마다 순번을 담지 않은 단일 소스(v1) 여러 판 기록(0.36.0과 함께 나온 CLI 이전의 판이 썼다)이다.
//              이 판의 CLI도 재생하지 않으므로 다시 기록하라고 알린다. 연결한 프로그램의 순번 없는 기록은 이전처럼 "reloaded"다.
//   "ended"    끝난 자리를 담은 v2 중단 기록(0.35.0과 함께 나온 CLI부터)이나 v1 중단 기록(0.36.0과 함께 나온 CLI부터)이다.
//              교체 지점이 없고 "sourcesFrom"이 없다.
//              replay --debug --editor로 그 자리까지 재생한다(처리계가 끝난 자리를 알린다, ready의 replayEnd).
//   "endedSources" 끝난 자리를 담은 여러 판 중단 기록(v2, 또는 0.36.0과 함께 나온 CLI부터의 v1)이다. 교체 지점마다 순번을
//              담고 "sourcesFrom":true다. 판별 원문
//              저장소를 골라 replay --sources-from DIR --debug --editor로 그 자리까지 재생한다.
//   "sources"  교체 지점마다 실행 순번을 담고 끝까지 실행한 여러 판 v2 기록(3363f6b부터의 CLI)이나 v1 기록(0.36.0과 함께
//              나온 CLI부터)이다. "reloaded"의 모양에
//              "interrupted":false와 끝의 "sourcesFrom":true가 붙는다. 판별 원문 저장소를 골라
//              replay --sources-from DIR --debug --editor로 연다. 같은 모양의 중단 기록은 "sourcesFrom":false이고
//              "reloaded"다. 중단 기록이나 교체 지점 없는 응답의 "sourcesFrom":true와 불리언이 아닌 값은 형식 밖이다.
// negotiated는 협상 질의의 응답인지다. 적용한 리로드 없이 완주한 v2에서 각 질의는 자기 값만 받는다. 이전 질의의 true나
// 협상 질의의 false는 다른 의미일 수 있으므로 열지 않는다(리로드 뒤 완주했거나 중단한 v2는 어느 질의든 false다).
// 메타데이터에는 경로·모듈 이름·입력 원문이 없으므로 소스나 입력 파일이 없어도 판단한다.
// 중단한 v2를 모르는 이전 확장은 중단 기록을, 여러 판 v2를 모르는 이전 확장은 여러 판 기록을 형식 밖(undefined)으로
// 보고 열지 않는다. "sources"를 모르는 이전 확장(0.33.0)은 그 기록을 "reloaded"로 알리고 열지 않는다.
// "engine":"native"는 빌드한 실행 파일이 --record로 남긴 기록이다. 핫 리로드 없이 늘 끝까지 실행한 기록이므로 중단·교체
// 필드가 붙으면 모순이다. 그 밖에는 AST·MIR 기록과 같다. v1은 디버거로 열고(이전 확장도 v1의 모양만 보고 연다), v2는
// 리로드 없이 완주한 다른 v2와 같이 질의가 받은 debugger 값을 따른다(협상 질의의 true는 디버거, 협상하지 않은 질의의
// false는 noDebug 실행). 처리계는 같은 MIR을 해석하는 MIR 인터프리터·디버거로 재생한다. 엔진 필드가 없는 v1 응답(이전
// 호출자)은 이전처럼 받는다.
// v2의 수는 CLI 판독기가 받는 범위만 받는다. 파일 수는 2–1,024(modules.hpp의 max_files), 사건 수는 1,000,000 이하
// (schedule_tape.hpp의 kMaxEvents), 교체 지점 수는 40 MiB 기록(recording.hpp의 max_record_file)에 들어가는 v2 교체
// 지점(24 + 64 × (파일 수 + 1)바이트)의 수 이하다. v1은 이전 확장과 같이 입력 방식과 replayable만 본다.
const MAX_RECORD_FILE = 40 * 1024 * 1024;
const MAX_SOURCES = 1024;
const MAX_EVENTS = 1000000;
const linkedReloads = sources => Math.floor(MAX_RECORD_FILE / (24 + 64 * (sources + 1)));
// 순번을 담은 v1 교체 지점은 태스크 8, 리비전 4, 행 4, 열 4, 순번 8과 판의 SHA-256 64바이트, 92바이트다(recording.cpp).
const SINGLE_SEQUENCED_RELOADS = Math.floor(MAX_RECORD_FILE / 92);
const INT_MAX = 2147483647;
const UINT64_MAX = 18446744073709551615n;
const decimal = value => typeof value === "string" && /^(?:0|[1-9][0-9]*)$/.test(value) && BigInt(value) <= UINT64_MAX;
const END_KINDS = ["start", "site", "panic", "data", "input"];

// 중단 기록의 끝난 자리("end")가 CLI 판독기(recording.cpp의 check_end)가 받는 모양인지 본다. 종류, 태스크·순번(u64 10진
// 문자열), 프레임 리비전과 파일 번호·행·열이다. 첫 go 전("start")은 나머지가 0이고 사건·소비한 입력이 없다. CLI는 소비한
// 입력이 0바이트이면 "empty"를, --embed-input으로 기록했으면 바이트 수와 상관없이 저장 방식 "embedded"를 알리므로 둘 다
// 받고, 소비한 바이트가 있다는 "external"만 거부한다. 그 밖에는 순번·태스크·
// 리비전·행·열이 1 이상(행·열은 INT_MAX 이하)이고 파일 번호가 파일 수 미만이며, 프레임 리비전은 기록한 판 수(교체 지점 + 1)
// 이하다. 교체 지점과의 관계(순서·같은 정지의 위치)는 상세 응답에만 있으므로 CLI 판독기가 이미 본 것으로 둔다.
function validEnd(end, info, count) {
  if (!end || typeof end !== "object" || Array.isArray(end)) return false;
  const keys = ["kind", "task", "revision", "source", "line", "column", "sequence"];
  const coordinate = value => Number.isSafeInteger(value) && value >= 0 && value <= INT_MAX;
  if (Object.keys(end).length !== keys.length || !keys.every(key => Object.hasOwn(end, key)) ||
      !END_KINDS.includes(end.kind) || !decimal(end.task) || !decimal(end.sequence) ||
      !Number.isSafeInteger(end.revision) || !Number.isSafeInteger(end.source) || !coordinate(end.line) ||
      !coordinate(end.column)) return false;
  if (end.kind === "start") return end.task === "0" && end.sequence === "0" && end.revision === 0 && end.source === 0 &&
    end.line === 0 && end.column === 0 && info.events === 0 && info.input !== "external";
  // v1(단일 소스)의 파일 번호는 늘 0이다.
  const files = info.version === 1 ? 1 : info.sources;
  return end.task !== "0" && end.sequence !== "0" && end.revision >= 1 && end.revision <= count + 1 && end.source >= 0 &&
    end.source < files && end.line >= 1 && end.column >= 1;
}

// 여러 판 v2 기록의 교체 지점을 하나씩 검사한다. CLI 판독기(recording.cpp의 check_revisions)와 같은 범위만 받는다. 교체
// 지점 i는 판 i + 2를 게시한 리로드다. 태스크는 UINT64_MAX 이하의 10진 문자열이고 행·열은 INT_MAX 이하다. 첫 go 전의
// 리로드(태스크 "0")는 목록의 앞부분에만 오고 파일·행·열이 0이며, 프레임 리비전은 교체 직전의 현재 판 i + 1이다. 그 뒤의
// 정지 지점은 행·열이 1 이상이고, 프레임은 실행을 시작한 판(앞부분의 "0" 개수 + 1) 이후에 만들어졌으므로 프레임 리비전이
// 그 판 이상 i + 1 이하다. changed는 그 판이 바꾼 파일 번호의 오름차순 목록이며 비어 있지 않다. 목록을 보관하지 않으므로
// 스트리밍 판독(detailedReader)에서도 쓴다. 파일 번호가 파일 수 미만인지는 가장 큰 번호를 기억했다가 끝에서 본다.
// v1(단일 소스)의 교체 지점에는 파일 번호("source")와 바꾼 파일("changed")이 없다. 그 밖의 범위는 같다. 응답의 판을 목록보다
// 늦게 알 수 있으므로 두 모양을 따로 세고(single은 v1 모양으로 검사한 결과다), 판별할 때 판에 맞는 결과를 쓴다. 순번을
// 담은 기록이면 교체 지점마다 "sequence"(u64 10진 문자열)가 있다(sequenced).
function revisionChecker() {
  const coordinate = value => Number.isSafeInteger(value) && value >= 0 && value <= INT_MAX;
  let count = 0, started = 0, top = -1, valid = true; // started는 첫 go 전에 적용한 리로드 수다.
  let single = true, singleStarted = 0, sequenced = true;
  const file = value => Number.isSafeInteger(value) && value >= 0 && ((top = Math.max(top, value)), true);
  const checkSingle = (point, i) => {
    if (!point || typeof point !== "object" || typeof point.task !== "string" || !/^(?:0|[1-9][0-9]*)$/.test(point.task) ||
        BigInt(point.task) > UINT64_MAX || !Number.isSafeInteger(point.revision) || point.source !== undefined ||
        point.changed !== undefined || !coordinate(point.line) || !coordinate(point.column)) return false;
    if (point.task === "0") {
      if (singleStarted !== i || point.revision !== i + 1 || point.line !== 0 || point.column !== 0) return false;
      singleStarted += 1;
      return true;
    }
    return point.revision > singleStarted && point.revision <= i + 1 && point.line !== 0 && point.column !== 0;
  };
  const check = (point, i) => {
    if (!point || typeof point !== "object" || typeof point.task !== "string" || !/^(?:0|[1-9][0-9]*)$/.test(point.task) ||
        BigInt(point.task) > UINT64_MAX || !Number.isSafeInteger(point.revision) || !file(point.source) ||
        !coordinate(point.line) || !coordinate(point.column) ||
        !Array.isArray(point.changed) || !point.changed.length || !point.changed.every(value => file(value)) ||
        !point.changed.every((value, k) => k === 0 || point.changed[k - 1] < value)) return false;
    if (point.task === "0") {
      if (started !== i || point.revision !== i + 1 || point.source !== 0 || point.line !== 0 || point.column !== 0) return false;
      started += 1;
      return true;
    }
    return point.revision > started && point.revision <= i + 1 && point.line !== 0 && point.column !== 0;
  };
  return {
    add(point) {
      valid = valid && check(point, count);
      single = single && checkSingle(point, count);
      sequenced = sequenced && decimal(point?.sequence);
      count += 1;
    },
    points: sources => ({ count, valid: valid && top < sources, single, sequenced })
  };
}

// 상세 응답의 reloads다. 배열이면 {count, valid}, 배열이 아니면 null, 없으면 undefined다.
function listedPoints(reloads, sources) {
  if (reloads === undefined) return undefined;
  if (!Array.isArray(reloads)) return null;
  const checker = revisionChecker();
  for (const point of reloads) checker.add(point);
  return checker.points(sources);
}

// 세 질의에 공통인 판별이다. points는 교체 지점의 {count, valid}이고 필드가 없으면 undefined, 모양이 틀리면 null이다.
function classify(info, negotiated, points) {
  if (info?.mainResult !== undefined &&
      (!["ok", "err"].includes(info.mainResult) || info.interrupted === true)) return undefined;
  const mode = classifyLegacy(info, negotiated, points);
  if (info?.authenticatedSources === undefined) return mode;
  if (info.authenticatedSources !== true || info.engine !== "mir") return undefined;
  if (mode === "debug" || mode === "run") return "sources";
  if (mode === "ended") return "endedSources";
  return mode === "sources" || mode === "endedSources" ? mode : undefined;
}

function classifyLegacy(info, negotiated, points) {
  if (!info || typeof info !== "object" || !["external", "embedded", "empty"].includes(info.input)) return undefined;
  if (info.engine === "native" &&
      (info.replayable !== undefined || info.interrupted !== undefined || points !== undefined)) return undefined;
  // v1은 이전 확장과 같이 입력 방식과 replayable만 보고 재생할 수 있으면 디버거로 연다. 재생할 수 없는 v1은 v2와 같은 규칙으로
  // 나눈다(끝난 자리를 담은 중단 기록, 순번을 담은 여러 판 기록, 이전 판이 쓴 중단 기록). v1의 교체 지점은 파일 번호가 없는
  // 모양(points.single)이고 순번을 담은 기록의 수는 40 MiB에 들어가는 92바이트 교체 지점의 수 이하다.
  if (info.version === 1) {
    if (info.replayable !== false) return "debug";
    return classifySingle(info, points);
  }
  const linked = info.version === 2 && Number.isInteger(info.sources) && info.sources >= 2 && info.sources <= MAX_SOURCES &&
    ["ast", "mir", "native"].includes(info.engine) && Number.isInteger(info.events) && info.events >= 0 &&
    info.events <= MAX_EVENTS;
  if (!linked) return undefined;
  if (info.replayable === false) {
    if (info.engine !== "mir" || info.debugger !== false || typeof info.interrupted !== "boolean" || !points) return undefined;
    const sourced = info.sourcesFrom;
    if (sourced !== undefined && typeof sourced !== "boolean") return undefined;
    // 끝난 자리를 담은 중단 기록은 그 자리까지 재생한다. 교체 지점이 있으면 순번과 저장소("sourcesFrom":true)가 함께다.
    if (info.end !== undefined) {
      if (!info.interrupted || !validEnd(info.end, info, points.count)) return undefined;
      if (!points.count) return sourced === undefined ? "ended" : undefined;
      if (!points.valid || points.count > linkedReloads(info.sources)) return undefined;
      return sourced === true ? "endedSources" : undefined;
    }
    // 끝난 자리가 없는 중단 기록은 이전 판 CLI가 썼다. 교체 지점과 상관없이 다시 기록해야 그 자리까지 재생할 수 있다.
    if (info.interrupted) {
      if (points.count && (!points.valid || points.count > linkedReloads(info.sources))) return undefined;
      return sourced ? undefined : "interrupted";
    }
    if (!points.count) return undefined;
    if (!points.valid || points.count > linkedReloads(info.sources)) return undefined;
    return sourced ? "sources" : "reloaded";
  }
  // 재생할 수 있는 v2(적용한 리로드 없이 완주한 기록)의 응답에는 중단·교체 필드가 없다(모든 판의 실제 CLI). 리로드 뒤
  // 완주한 v2는 위의 replayable:false다. 하나라도 있으면 replayable 없이 모순된 응답이므로 다른 질의로 다시 묻지 않고
  // 열지 않는다. 그 밖의 모르는 필드는 앞으로의 확장을 위해 무시한다.
  if (info.replayable !== undefined || info.interrupted !== undefined || points !== undefined ||
      info.sourcesFrom !== undefined || info.end !== undefined || info.debugger !== negotiated) return undefined;
  return negotiated ? "debug" : "run";
}

// 재생할 수 없다고 알린 v1(단일 소스) 응답이다. 이전 확장은 교체 지점 수만 보고 "stopped"(교체 지점 없는 중단 기록) 또는
// "reloaded"로 알렸다. 이 판은 끝난 자리("end")와 "sourcesFrom"이 붙은 응답을 v2와 같은 방식으로 열고, 그 필드가 없는 이전
// 판의 중단 기록은 "interrupted", 순번 없는 여러 판 기록은 "unnumbered"로 알린다. 끝난 자리·순번 필드의 모양이 틀리거나
// 그 밖에 모순되면 형식 밖이다. 교체 지점 목록이 없고 수도 모르는 응답은 이전 확장과 같이 "reloaded"다.
function classifySingle(info, points) {
  const sourced = info.sourcesFrom;
  if (sourced !== undefined && typeof sourced !== "boolean") return undefined;
  const count = points?.count;
  if (info.end !== undefined || sourced !== undefined) {
    if (info.engine !== "mir" || typeof info.interrupted !== "boolean" || !points ||
        (points.single === false || (count && points.sequenced === false))) return undefined;
    if (count > SINGLE_SEQUENCED_RELOADS) return undefined;
    if (info.end !== undefined) {
      if (!info.interrupted || !validEnd(info.end, info, count)) return undefined;
      if (!count) return sourced === undefined ? "ended" : undefined;
      return sourced === true ? "endedSources" : undefined;
    }
    // 순번을 담은 기록은 늘 끝난 자리도 담으므로(중단 기록), 끝난 자리 없는 sourcesFrom은 끝까지 실행한 여러 판 기록뿐이다.
    return !info.interrupted && count && sourced === true ? "sources" : undefined;
  }
  if (info.interrupted === true) return "interrupted";
  if (points?.sequenced === true && count) return undefined; // 순번이 있으면 sourcesFrom도 있다.
  return count ? "unnumbered" : "reloaded";
}

// 상세 질의(--info, --info --debug-sources 1)의 응답 객체가 정한 재생 방식이다. 상세 응답에는 요약의 reloadCount가 없으므로
// (모든 판의 실제 CLI) 그 필드가 붙은 응답은 형식 밖이다. 요약 질의에 목록(reloads)이 붙은 응답을 받지 않는 것과 짝이다.
function recordingMode(info, negotiated = false) {
  if (!info || typeof info !== "object" || Object.hasOwn(info, "reloadCount")) return undefined;
  return classify(info, negotiated, listedPoints(info.reloads, info.sources));
}

// 요약 질의(--info --debug-sources 1 --summary)의 응답이 정한 재생 방식이다. 응답은 협상 질의와 같되 교체 지점 목록
// 대신 그 수(reloadCount)를 담는다. CLI 판독기가 교체 지점을 모두 검사한 뒤의 수이므로 수의 범위만 본다. 목록(reloads)이
// 붙은 응답은 모순이다.
function summaryMode(info) {
  if (!info || typeof info !== "object" || info.reloads !== undefined) return undefined;
  const count = info.reloadCount;
  return classify(info, true, count === undefined ? undefined
    : Number.isSafeInteger(count) && count >= 0 ? { count, valid: true } : null);
}

// 요약 응답의 최대 바이트 수다. 필드마다 가장 긴 표기(판 2, "native", "embedded", 사건 1,000,000건, 파일 1,024개,
// false, 40 MiB 기록을 v1 교체 지점(20바이트)으로만 채운 수)로 쓴 CLI 출력(공백 없는 JSON과 줄바꿈)의 길이, 161바이트다.
// 교체 지점마다 실행 순번을 담은 여러 판 기록(그 판 이후 CLI)의 요약은 끝에 "sourcesFrom"이 붙는다. 그 기록은 엔진이 늘
// "mir"이고 교체 지점이 32 + 64 × (파일 수 + 1)바이트이므로(파일 2개면 40 MiB에 187,245개) 같은 방법으로 잰 177바이트다.
// 응답의 모양은 이 확장이 그 기록을 판별 원문 저장소로 여는 판("sources")에서도 같다. 끝난 자리를 담은 중단 기록(그 뒤
// 판의 CLI)의 요약은 끝에 "end"가 붙는다. 엔진 "mir", "interrupted":true, 교체 지점이 있으면 "sourcesFrom":true이고, 끝난
// 자리는 가장 긴 종류("input" 등 5글자), 태스크·순번 UINT64_MAX, 프레임 리비전은 교체 지점 수 + 1, 파일 번호 1,023, 행·열
// INT_MAX로 쓴 332바이트다. 입력 경계가 있으면 "inputBoundaries"(최대 65,535)가 붙어 356바이트이고 인증 원문 표식이 붙으면 384바이트다. 0.36.0과 함께 나온 CLI부터 단일 소스(v1)의 요약에도
// "sourcesFrom"·"end"가 붙지만 "sources"·"debugger"가 없고 교체 지점이 92바이트이므로 가장 긴 v1 요약도 이보다 짧다. 표준 오류도 이만큼만 남긴다. 이전 CLI의 거부 첫 줄과 CLI
// 진단 한 줄을 보기에 충분하다.
const SEQUENCED_RELOADS = Math.floor(MAX_RECORD_FILE / (32 + 64 * 3));
const SUMMARY_MAX_BYTES = Math.max(
  JSON.stringify({ version: 2, engine: "native", input: "embedded", events: MAX_EVENTS, sources: MAX_SOURCES,
    debugger: false, replayable: false, interrupted: false, reloadCount: MAX_RECORD_FILE / 20 }).length + 1,
  JSON.stringify({ version: 2, engine: "mir", input: "embedded", events: MAX_EVENTS, sources: MAX_SOURCES,
    debugger: false, replayable: false, interrupted: false, reloadCount: SEQUENCED_RELOADS, sourcesFrom: false }).length + 1,
  JSON.stringify({ version: 2, engine: "mir", input: "embedded", events: MAX_EVENTS, sources: MAX_SOURCES,
    debugger: false, replayable: false, interrupted: true, reloadCount: SEQUENCED_RELOADS, sourcesFrom: true,
    end: { kind: "input", task: String(UINT64_MAX), revision: SEQUENCED_RELOADS + 1, source: MAX_SOURCES - 1, line: INT_MAX,
      column: INT_MAX, sequence: String(UINT64_MAX) }, inputBoundaries: 65535, authenticatedSources: true }).length + 1);

// 상세 --info 응답이 기록 형식상 가질 수 있는 최대 바이트 수다. 길이가 정해지지 않은 부분은 교체 지점 목록(reloads)뿐이고,
// 나머지 필드(판·엔진·입력·사건 수 1,000,000 이하·파일 수 1,024 이하·debugger·replayable·interrupted와 괄호)는 256바이트
// 안이다. 기록 파일은 40 MiB 이하(recording.hpp의 max_record_file)이므로 평문의 v1 교체 지점(20바이트)은 40 MiB / 20개
// 미만이고, 그 JSON 항목은 수마다 최대 자릿수(태스크 20, 리비전·행·열 10)에 고정 글자와 구분 쉼표를 더해 92바이트 이하다.
// v2 교체 지점은 평문이 24 + 64 × (파일 수 + 1) ≥ 216바이트이고 JSON 항목(파일 번호·changed 포함)은 그보다 작으므로 v1이
// 상한을 정한다. 이전 CLI의 상세 응답은 이 한도 안에서 모두 판별하고(모으지 않고 조각마다 읽는다), 넘는 출력은 이 형식의
// CLI 응답이 아니다.
const INFO_MAX_BYTES = 256 + (MAX_RECORD_FILE / 20) * 92; // 184 MiB + 256

// 상세 --info 응답(이전 CLI)을 조각마다 해석하는 판독기다. 응답 전체나 교체 지점 목록을 보관하지 않는다. 최상위 객체에서
// "reloads"가 아닌 멤버는 문자열 그대로 모았다가(32개, 멤버마다 UTF-16 코드 단위 16,384개 이하) 끝에서 한 번에 JSON.parse하고,
// "reloads" 배열은 조각마다 끝난 원소들만 JSON.parse해 revisionChecker에 넘긴 뒤 버린다. 그래서 보관하는 것은 조각 하나와 짧은
// 멤버들이고, 조각마다의 일은 조각 길이에 비례한다. 길이 한도는 구분 기호 사이의 원문을 UTF-8로 디코딩한 문자열의 길이, 곧
// UTF-16 코드 단위 수(MEMBER_MAX_UNITS)에 적용한다. 바이트 수가 아니다. 판독기가 보관하고 해석하는 것이 그 문자열이므로 한도가
// 곧 보관하는 양이고, 디코더가 조각 끝에서 잘린 다중 바이트 문자를 다음 조각과 이어 붙인 뒤에 세므로 조각 크기와 무관하다.
// 실제 CLI의 메타데이터는 ASCII라 두 수가 같다(한글 "가"는 1단위·3바이트, "😀"는 2단위·4바이트다). 응답 전체의 바이트 수는
// INFO_MAX_BYTES로 따로 막는다. 멤버 하나, reloads의 원소 하나, reloads 멤버의 이름 부분('[' 앞)과 닫은 ']' 뒤의 공백이 각각
// 그 단위다. 끝난 단위마다 그 길이를 보고, 조각 끝에서 이어지는 단위의 앞부분도 같은 한도로 본다(앞부분이 넘으면 전체도
// 넘는다). 그래서 판정은 조각 경계와 무관하다.
// result()는 응답에서 reloads를 뺀 객체(교체 지점 목록이 있으면 그 수 reloadCount를 더한다)와 교체 지점의 검사 결과다.
// JSON이 아니거나, 위 한도를 넘거나, reloads가 겹치거나, 상세 응답에 없는 reloadCount가 붙으면 undefined다. 그 밖에는
// 같은 응답을 JSON.parse해 recordingMode에 준 판별과 같다.
const MEMBER_MAX_UNITS = 16384, MEMBERS_MAX = 32;
const SPACE = /^[ \t\n\r]*$/;
const KEY = /^[ \t\n\r]*("(?:[^"\\\u0000-\u001f]|\\.)*")[ \t\n\r]*:[ \t\n\r]*$/;
function detailedReader() {
  const decoder = new StringDecoder("utf8");
  const members = [];
  let checker, depth = 0, string = false, escape = false, done = false, bad = false;
  let carry = "";       // 앞 조각에서 이어지는 현재 멤버(reloads 안에서는 끝나지 않은 원소)의 앞부분
  let list = false;     // reloads 배열 안이다
  let closed = false;   // 현재 멤버의 reloads 배열을 닫았다(멤버가 끝날 때까지 공백만 온다)
  let pending = false;  // reloads 안에서 쉼표 뒤의 원소를 기다린다
  const keyOf = text => {
    const match = KEY.exec(text);
    try { return match ? JSON.parse(match[1]) : undefined; } catch { return undefined; }
  };
  // 쉼표로 이은 완전한 reloads 원소들이다. last는 배열을 닫는 ']' 앞인지다.
  const elements = (text, last) => {
    if (SPACE.test(text)) return last && !pending;
    let parsed;
    try { parsed = JSON.parse("[" + text + "]"); } catch { return false; }
    for (const point of parsed) checker.add(point);
    pending = !last;
    return true;
  };
  // 최상위 멤버 하나다. last는 객체를 닫는 '}' 앞인지다. 빈 객체 말고는 빈 멤버(앞뒤 쉼표)가 없다.
  const member = (text, last) => {
    if (closed) { closed = false; return text.length <= MEMBER_MAX_UNITS && SPACE.test(text); }
    if (SPACE.test(text)) return last && !members.length && !checker;
    if (text.length > MEMBER_MAX_UNITS || members.length >= MEMBERS_MAX) return false;
    members.push(text);
    return true;
  };
  const write = buffer => {
    if (bad) return;
    const text = decoder.write(buffer);
    // from은 reloads 안에서 지금 원소가 이 조각에서 시작한 위치다. 앞 조각에서 이어지는 원소이면 start와 같고 그 앞부분이
    // carry에 있다. piece(i)는 i 앞에서 끝나는 그 원소의 원문 길이(UTF-16 코드 단위)다. 위치와 길이는 모두 디코딩한 문자열의
    // 코드 단위로 센다.
    let start = 0, cut = -1, from = 0;
    const piece = i => i - from + (from === start ? carry.length : 0);
    for (let i = 0; i < text.length; i++) {
      const c = text.charCodeAt(i);
      if (string) {
        if (escape) escape = false;
        else if (c === 92) escape = true; // 역슬래시
        else if (c === 34) string = false;
        continue;
      }
      if (depth === 0) {
        if (c === 123 && !done) { depth = 1; start = i + 1; continue; }
        if (c === 32 || c === 9 || c === 10 || c === 13) continue;
        bad = true;
        return;
      }
      if (c === 34) string = true;
      else if (c === 123 || c === 91) {
        if (c === 91 && depth === 1 && !list && !closed) {
          const head = carry + text.slice(start, i);
          if (keyOf(head) === "reloads") {
            if (checker || head.length > MEMBER_MAX_UNITS) { bad = true; return; } // reloads가 겹치거나 이름 부분이 길다
            checker = revisionChecker();
            list = true;
            carry = "";
            start = from = i + 1;
            cut = -1;
          }
        }
        depth += 1;
      } else if (c === 125 || c === 93) {
        depth -= 1;
        if (list && depth === 1) {
          if (c !== 93 || piece(i) > MEMBER_MAX_UNITS || !elements(carry + text.slice(start, i), true)) { bad = true; return; }
          list = false;
          closed = true;
          carry = "";
          start = i + 1;
          cut = -1;
        } else if (depth === 0) {
          if (c !== 125 || !member(carry + text.slice(start, i), true)) { bad = true; return; }
          done = true;
          carry = "";
        }
      } else if (c === 44) {
        if (depth === 1) {
          if (!member(carry + text.slice(start, i), false)) { bad = true; return; }
          carry = "";
          start = i + 1;
        } else if (list && depth === 2) {
          if (piece(i) > MEMBER_MAX_UNITS) { bad = true; return; }
          cut = i;
          from = i + 1;
        }
      }
    }
    if (depth === 0) return;
    if (list && cut >= 0) {
      if (!elements(carry + text.slice(start, cut), false)) { bad = true; return; }
      carry = "";
      start = cut + 1;
    }
    carry += text.slice(start);
    if (carry.length > MEMBER_MAX_UNITS) bad = true;
  };
  const result = () => {
    if (bad || !done || !SPACE.test(decoder.end())) return undefined;
    let info;
    try { info = JSON.parse("{" + members.join(",") + "}"); } catch { return undefined; }
    // 요약 모양으로 바꾸기 전에 본다. 입력의 reloadCount를 받으면 목록이 없는 응답은 그 수로, 목록이 있는 응답은 목록의 수로
    // 덮어써 요약 경로(summaryMode)와 다른 판별이 된다.
    if (Object.hasOwn(info, "reloadCount")) return undefined;
    if (!checker) return { info, points: listedPoints(info.reloads, info.sources) };
    if (Object.hasOwn(info, "reloads")) return undefined;
    const points = checker.points(info.sources);
    return { info: { ...info, reloadCount: points.count }, points };
  };
  return { write, result };
}

// 질의를 실패로 확정한 뒤 자식이 SIGTERM에도 끝나지 않으면 이만큼 기다렸다가 SIGKILL을 보낸다.
const KILL_GRACE_MS = 2000;

// 자식 프로세스를 실행해 promisify(execFile)와 같은 모양({stdout, stderr}, 실패하면 code·killed·signal·stdout·stderr를
// 단 오류)으로 끝낸다. 다른 점은 출력을 다루는 방식과 끝내는 방식이다. onStdout이 있으면 표준 출력을 모으지 않고
// 조각(Buffer)마다 넘긴다. 표준 오류는 앞 keep 바이트만 남기고 나머지는 읽어서 버린다. 이전 CLI의 문법 거부는 사용법
// 전체(수 KiB)를 쓰므로, 그 출력 때문에 자식을 끝내지 않고 종료 코드를 그대로 보기 위해서다. stdoutBytes는 받은 표준
// 출력의 바이트 수다.
// 표준 출력이 limit 바이트를 넘으면 ERR_CHILD_PROCESS_STDIO_MAXBUFFER로, onStdout이 던지면 그 오류로, timeout이 지나면
// code null, timedOut 참인 오류로 그 순간에 실패를 확정한다. 셋은 신호를 보냈는지와 무관하게 code·timedOut·오류 자체로
// 알아본다. killed와 signal은 이 실행이 실제로 보낸 신호만 나타낸다. 아직 끝나지 않은 자식에 SIGTERM을 보냈으면 killed 참,
// signal "SIGTERM"이다. 자식이 이미 끝났는데 출력 파이프가 열려 있으면(후손이 파이프를 물려받아 'close'가 오지 않는 경우)
// 신호를 보내지 않으므로 killed 거짓, signal null이다. 그 뒤 자식이 무엇을 쓰고 어떻게 끝나든(SIGTERM을 받고 0으로 끝나거나
// 신호를 무시하더라도) 결과는 바뀌지 않는다. execFile은 시간 초과 뒤에도 자식의 종료를 기다려 그 종료 코드로 끝내므로 이 점이
// 다르다. 자식 정리는 결과와 따로 한다. 표준 출력·오류를 놓아 주고, 끝나지 않은 자식에는 SIGTERM을 보내며 KILL_GRACE_MS 안에
// 끝나지 않으면 SIGKILL을 보낸다. 끝난 자식에는 어느 신호도 보내지 않는다.
function runBounded(spawn, file, args, { cwd, env, timeout, windowsHide, limit, keep, onStdout }) {
  return new Promise((resolve, reject) => {
    const out = [], err = [];
    let stdoutBytes = 0, stderrBytes = 0, killed = false, settled = false, aborting = false, exited = false, timer, grace, child;
    const finish = (error, code = null, signal = null) => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      const fields = { stdout: Buffer.concat(out).toString("utf8"), stderr: Buffer.concat(err).toString("utf8"), stdoutBytes };
      if (error) return reject(Object.assign(error, { killed, signal, ...fields }));
      if (code === 0 && !signal) return resolve(fields);
      reject(Object.assign(new Error("Command failed: " + [file, ...args].join(" ")), { code, killed, signal, ...fields }));
    };
    try { child = spawn(file, args, { cwd, env, windowsHide, stdio: ["ignore", "pipe", "pipe"] }); }
    catch (error) { finish(error); return; }
    // 신호를 보내고, 실제로 보냈는지(ChildProcess.kill의 결과)를 돌려준다. 끝난 자식이나 보낼 수 없는 신호는 거짓이다.
    const send = name => { try { return child.kill(name) === true; } catch { return false; } };
    // 실패를 확정하고 자식을 끝낸다. 이후의 출력은 읽지 않는다. 보낸 신호를 오류에 담으려고 보낸 뒤에 확정하므로, 그 사이에
    // kill이 동기로 내는 'error'(EPERM 등)가 이 실패를 대신하지 않게 aborting 동안은 'error'로 확정하지 않는다.
    const abort = error => {
      if (settled || aborting) return;
      aborting = true;
      child.stdout.destroy();
      child.stderr.destroy();
      if (!exited) {
        killed = send("SIGTERM");
        grace = setTimeout(() => { if (!exited) send("SIGKILL"); }, KILL_GRACE_MS);
      }
      finish(error, null, killed ? "SIGTERM" : null);
    };
    const gone = () => { exited = true; clearTimeout(grace); };
    if (timeout > 0) timer = setTimeout(() => abort(Object.assign(new Error("Command timed out: " + [file, ...args].join(" ")),
      { code: null, timedOut: true })), timeout);
    child.stdout.on("data", chunk => {
      if (settled) return;
      stdoutBytes += chunk.length;
      if (stdoutBytes > limit)
        return abort(Object.assign(new RangeError("stdout maxBuffer length exceeded"), { code: "ERR_CHILD_PROCESS_STDIO_MAXBUFFER" }));
      if (!onStdout) return out.push(chunk);
      try { onStdout(chunk); } catch (error) { return abort(error); }
      // 조각 하나를 해석한 뒤 이벤트 루프에 양보한다. libuv는 읽을 것이 있으면 한 차례에 조각을 여러 개(수 MiB) 읽으므로,
      // 그대로 두면 그 조각들을 한 번에 해석하는 동안 다른 일을 막는다.
      child.stdout.pause();
      setImmediate(() => child.stdout.resume());
    });
    child.stderr.on("data", chunk => {
      if (stderrBytes < keep) err.push(chunk.subarray(0, keep - stderrBytes));
      stderrBytes += chunk.length;
    });
    child.on("error", error => { if (!aborting) finish(error); });
    child.on("exit", gone);
    child.on("close", (code, signal) => { gone(); finish(undefined, code, signal); });
  });
}

// 요약 질의를 모르는 이전 CLI의 거부다. 그 CLI는 기록을 열기 전에 옵션 문법만으로(모르는 옵션의 위치와 상관없이) 종료
// 코드 2, 빈 표준 출력과 이 첫 줄 뒤의 사용법으로 끝난다. 인증·읽기 실패, 다른 키, 시간 초과와 신호는 이 모양이 아니므로
// 대체하지 않는다.
const OLD_REPLAY_SYNTAX = "salus: invalid or repeated replay option\nusage: ";
const oldReplaySyntax = error => error?.code === 2 && !error.killed && !error.signal && error.stdoutBytes === 0 &&
  typeof error.stderr === "string" && error.stderr.startsWith(OLD_REPLAY_SYNTAX);

// 기록 메타데이터를 묻는 세 단계다. 앞 단계는 뒤 단계의 옵션을 모두 포함한다.
//   "summary"    --info --debug-sources 1 --summary. 이 판의 CLI가 크기가 유계인 요약으로 답한다.
//   "negotiated" --info --debug-sources 1. --summary를 모르는 직전 판 CLI. 교체 지점 목록을 담은 상세 응답이다.
//   "legacy"     --info. --debug-sources도 모르는 그 이전 CLI. v2는 "debugger":false다.
const INFO_LEVELS = [
  { level: "summary", extra: ["--debug-sources", "1", "--summary"] },
  { level: "negotiated", extra: ["--debug-sources", "1"] },
  { level: "legacy", extra: [] }];

// 기록을 인증해 판별에 필요한 메타데이터만 읽는다(프로그램·소스·입력 파일 없음). 실제 이전 CLI가 앞 단계의 문법을 거부한
// 경우에만 다음 단계로 다시 묻는다. 인증·읽기·형식 오류, 시간 초과, 신호와 출력 한도 초과는 다시 묻지 않고 그대로 던진다.
// 요약의 표준 출력 한도는 SUMMARY_MAX_BYTES이고, 상세 응답(최대 INFO_MAX_BYTES)은 모으지 않고 detailedReader로 조각마다
// 해석하므로 교체 지점이 많은 정상 기록도 판별하면서 확장 호스트가 응답 전체를 메모리에 두거나 한 번에 해석하지 않는다.
// 표준 오류는 어느 단계에서나 앞 SUMMARY_MAX_BYTES 바이트만 남긴다. spawn은 child_process.spawn과 같은 모양이고 options는
// cwd·env·timeout(단계마다)·windowsHide만 쓴다. {info, level, mode}를 돌려준다. info는 요약 모양이다(상세 응답이면 reloads
// 대신 그 수 reloadCount). mode가 undefined이면 열 수 없는 기록이다.
async function readRecordingInfo(spawn, compiler, file, options = {}) {
  const { cwd, env, timeout, windowsHide } = options;
  const base = { cwd, env, timeout, windowsHide, keep: SUMMARY_MAX_BYTES };
  for (const [index, { level, extra }] of INFO_LEVELS.entries()) {
    const reader = level === "summary" ? undefined : detailedReader();
    let reply;
    try {
      reply = await runBounded(spawn, compiler, ["replay", file, "--info", ...extra], reader
        ? { ...base, limit: INFO_MAX_BYTES, onStdout: reader.write } : { ...base, limit: SUMMARY_MAX_BYTES });
    } catch (error) {
      if (index + 1 < INFO_LEVELS.length && oldReplaySyntax(error)) continue;
      throw error;
    }
    if (reader) {
      const read = reader.result();
      return { info: read?.info, level, mode: read && classify(read.info, level === "negotiated", read.points) };
    }
    let info;
    try { info = JSON.parse(reply.stdout); } catch { return { info: undefined, level, mode: undefined }; }
    return { info, level, mode: summaryMode(info) };
  }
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

const validResultKind = outcome => outcome.resultKind === undefined ||
  (outcome.resultKind === "Result<void>" && !outcome.panic && (outcome.result === 0 || outcome.result === 1));
const resultLabel = outcome => outcome.resultKind === "Result<void>"
  ? (outcome.result === 0 ? "Ok()" : "Err") : outcome.result ?? "()";

// 로컬 모듈을 연결한 프로그램의 패닉 기록은 탐색 보고서의 failure.file(과 "hex"이면 fileEncoding)을 그대로 담는다.
// 행 번호가 어느 파일의 것인지 이름에 보여 주기 위한 값이며, 실행 인수에는 쓰지 않는다. 단일 소스 기록에는 없다.
const validRecordFile = record => record.file === undefined ? record.fileEncoding === undefined
  : record.panic === true && validReportPath(record.file, record.fileEncoding);

// 선택한 스케줄과 그 입력·지문을 한 프로필에 둔다. 경로 문자열만 복사해 다른 소스나 입력으로 실행하는 실수를 줄인다.
function makeProfile(record, folder) {
  const where = record.panic && record.file !== undefined ? literalName(reportFileName(record.file, record.fileEncoding)) + " " : "";
  const outcome = record.panic ? t("panic {0}line {1}", where, record.line) : t("return {0}", resultLabel(record));
  return {
    type: "salus", request: "launch", name: t("Salus Replay - {0} - {1}", literalName(path.basename(record.program)), outcome),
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
  if (record.resultKind !== undefined) fields.push(record.resultKind);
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
  if (!/^[a-f0-9]{64}$/.test(key)) throw new Error(t("Invalid replay profile identifier."));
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
        !validResultKind(record) ||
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

module.exports = { configPath, readConfigPath, validReportPath, validFingerprint, validPath, recordingMode, summaryMode, resultLabel,
  readRecordingInfo, INFO_MAX_BYTES, SUMMARY_MAX_BYTES, KILL_GRACE_MS, reportFileName, exploreReport, makeProfile, saveRecord, removeRecord, profiles };
