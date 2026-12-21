// Salus MIR 디버거의 DAP 세션이다. 네이티브 `salus debug --editor FILE`과는 FD 3(명령)과
// FD 4에서 실행기의 정지·종료 이벤트를 읽는다.(한 줄에 JSON 하나인 이벤트)로만 대화하고, 프로그램의 표준 입출력은 호출자가 연결한 그대로 둔다.
// vscode 모듈 없이 Node 기본 모듈만 사용한다.
// 로컬 모듈을 연결한 프로그램이면 ready의 linkedSources를 보고 `sources 1`로 소스 목록 판을 승인한 뒤, 파일마다
// 경로·실행 가능한 줄·해시를 받는다. 디스크 바이트가 그 해시와 같으면 디스크 원문을, 아니면 컴파일러가 읽은 원문을
// `text K`로 받아 스냅숏으로 보관한다. 모든 위치는 소스 번호를 담으며 중단점은 파일마다 따로 건다.
// 이 필드가 없는 ready(단일 소스, 또는 이전 컴파일러)는 이전 프로토콜 그대로 처리한다.
// 연결 ready에 "linkedReload":1이 있으면(일반 세션) `sources 1` 뒤에 `revisions 1`을 보내 여러 파일 핫 리로드를 협상한다.
// 기록하는 세션(recordFile)은 ready의 "recordReload":1을 보고 같은 명령으로 협상한다. 그 세션의 처리계는 적용한 판마다
// 교체 지점을 v2 기록에 남긴다. 직전 판 어댑터는 이 필드를 모르므로 그 조합은 이전처럼 거부한다.
// 그때 함수 본문 적용은 현재 판의 파일마다 디스크 바이트를 한 번 읽어 결합 식별값(linkedDigest)을 보내고, 적용되면
// reloaded의 판별 소스 표(파일별 해시·크기·줄)를 읽은 바이트와 대조해 그 바이트를 새 판의 원문으로 보관한다. 이전 판의
// 프레임은 그 판의 원문으로 연다. 이 필드가 없는 컴파일러(이전 판, 재생·경로 고정 세션, 직전 판의 기록하는 세션)와는
// 이전처럼 거부한다.
// 여러 판 기록의 재생(sourcesFrom, replay --sources-from DIR --debug --editor)은 ready의 "replayReload":1을 보고 같은
// 명령으로 협상한다. 처리계는 기록한 판을 적용할 때마다 applied인 reloaded에 "recorded"(정지 위치, 첫 go 전이면 {})를
// 더해 알리고 다음 go까지 기다린다. 어댑터는 그 판별 소스 표의 해시마다 원래 경로의 디스크 바이트나 저장소의 DIR/<해시>를
// 읽어 확인한 바이트를 그 판의 원문으로 보관하고, 판마다 중단점을 다시 건 뒤 계속한다. 이 필드가 없는 처리계와는 시작하지
// 않는다. 그 재생에서도 함수 본문 적용 요청은 이전 읽기 전용 재생과 같이 보내지 않고 거부한다.
// 끝난 자리를 담은 중단 기록의 재생(replayFile, sourcesFrom 유무와 무관)은 연결 ready의 "replayEnd":1을 보고 `sources 1`
// (판을 협상하면 `revisions 1`) 뒤에 `ends 1`로 협상한다. 처리계는 끝난 정지에서 그 정지의 판을 알린 뒤 같은 site·panic·data
// 이벤트에 "recordingEnd":"stop"(입력을 기다리던 자리면 읽기 위치의 site에 "recordingEnd":"input")을 붙여 보내고, 첫 go 전에
// 끝난 기록이면 {"event":"recordingEnd","at":"start"}를 보낸 뒤 끝난다. 어댑터는 끝난 정지에서 중단점·필터와 상관없이 멈춰
// 정지 사유("기록의 끝")와 디버그 콘솔로 알리고, 그 자리의 계속·단계 실행 요청은 거부 응답으로 답해 세션을 그대로 둔다
// (go를 보내지 않는다). 이 필드가 없는 처리계(끝난 자리를 모르는 이전 판)와는 이전과 같다.
// 단일 소스 프로그램의 재생은 소스 목록이 없으므로 `sources 1` 없이 같은 필드로 협상한다. 여러 판 기록의 재생(sourcesFrom)은
// ready의 "replayReload":1을 보고 `revisions 1`을, 끝난 자리를 담은 중단 기록의 재생은 "replayEnd":1을 보고 `ends 1`을
// 시작하는 go 전에 보낸다. 판 1의 원문은 ready의 hash로 원래 경로의 디스크 바이트나 저장소의 DIR/<해시>에서 찾아 보관하고,
// 기록한 판은 applied인 reloaded의 hash(단일 소스 핫 리로드와 같이 판별 소스 표가 없다)로 같은 방식으로 찾는다. 프레임은
// 그 판의 해시가 지금 디스크 바이트와 같으면 원래 경로로, 다르면 그 판의 원문 참조(기록한 리비전 N, 읽기 전용)로 연다.
// 재생 구성의 resumeAfterEnd가 참이면 `ends 1` 바로 뒤에 `resumes 1`을 보내 끝난 자리에서 이어 가기를 협상한다. 그것을 아는
// 처리계는 끝난 자리 이벤트(정지의 "recordingEnd", 시작 전의 recordingEnd 이벤트)에 "resumable":true를 붙인다. 그 자리에서
// 계속·단계 실행을 요청하면 어댑터는 디버그 콘솔에 실제 실행으로 넘어감을 알리고 `resume`을 보내며, {"event":"resumed"}를
// 받은 뒤에 go를 보내 그 요청대로 진행한다. 첫 go 전에 끝난 기록은 시작 요청을 계속으로 보아 같은 방식으로 프로그램을 처음부터
// 실행한다. 그 뒤의 정지는 일반 디버그 세션과 같다. 구성 속성이 꺼져 있으면 이전처럼 거부하고 `resumes 1`을 보내지 않으며,
// 켜져 있어도 "resumable"을 붙이지 않는 처리계(이전 판)와는 이어 가기를 거부한다.
// 재생 구성의 resumeRecordFile(resumeAfterEnd와 함께)은 처리계 인수 --record로 이어 간 세션 전체를 새 기록으로 남긴다
// (recordings.cjs). 중지는 이어 갔는지와 상관없이 명령 채널만 닫아 처리계가 게시 여부를 정하게 한다.
// 리로드를 선택할 때는 `resumes 1` 뒤에 `resumeload 1`을 보낸다. 리로드까지 기록하려면 resumeKeepSources가 필요하며, 지원 여부는 resumed 응답의 hotReload로 확인한다.
// 디스크는 readRegular로만 읽는다. 차단하지 않고 열어 정규 파일인지와 크기를 먼저 보므로 FIFO·장치에서 이벤트 루프가 멈추지
// 않고 크기가 다른 파일을 통째로 읽지 않는다. 시작 파일이 그런 특수 파일이면 처리계를 띄우지 않고 시작을 끝낸다.
const fs = require("node:fs");
const os = require("node:os");
const { createHash, randomUUID } = require("node:crypto");
const path = require("node:path");
const { constants: bufferLimits } = require("node:buffer");
const { t } = require("./i18n.cjs");

const reloadErrors = {
  interface: "Function signature, contract, or type layout changed. Restart the debug session.",
  async: "A modified async function is running or pending. Re-apply after that call returns.",
  replay: "Sources are fixed during deterministic replay. Apply edits in a regular F5 debug session.",
  "replay-linked": "Recording replay fixes the recorded file bundle read-only, so function bodies cannot be hot-reloaded. Test edited modules in regular F5 debugging and save a new recording.",
  linked: "This Salus binary does not support hot-reloading function bodies for multi-file programs. Update Salus or restart the debug session to run edited modules.",
  "record-linked": "This Salus binary does not hot-reload multi-file programs during a recorded debug session. Update Salus or debug without recording.",
  modules: "Linked file set, module names, imports, or load order changed. Restart the debug session.",
  unreadable: "Cannot read the source file being debugged.",
  input: "Advance to the next debugger pause point to apply function bodies.",
  store: "Cannot save edited source into the verified source store.",
  stale: "The file changed again after saving. Re-apply edits.",
  compile: "Modified source failed checks."
};
// 소스 리비전은 디코딩 전 원본 바이트의 SHA-256으로 식별한다.
function sourceHash(bytes) { return createHash("sha256").update(bytes).digest("hex"); }

// 연결한 프로그램의 후보 식별값이다(mir_debug.cpp의 reload DIGEST). 읽지 못한 파일은 길이 대신 '!' 하나다.
// 모두 읽었으면 컴파일러의 modules::digest와 같다.
function linkedDigest(files) {
  const hash = createHash("sha256").update("salus-linked-sources-v1\n");
  for (const bytes of files) {
    if (bytes) hash.update(bytes.length + ":").update(bytes);
    else hash.update("!");
  }
  return hash.digest("hex");
}

// 단일 소스 세션의 원문 스냅숏이다. FIFO·장치 같은 항목에서 기다리지 않도록 readRegular로 읽는다. 정규 파일이 아니면
// 던진다(디렉터리는 EISDIR, 그 밖의 특수 파일은 ENOTREG). 정규 파일의 결과는 이전 판과 같다.
function snapshot(program) {
  const { stat, bytes } = readRegular(program);
  if (!bytes) throw Object.assign(new Error("not a regular file"), { code: stat.isDirectory() ? "EISDIR" : "ENOTREG" });
  return { hash: sourceHash(bytes), size: bytes.length, content: bytes.toString("utf8") };
}

const THREAD = 1;
const MASK = "<masked>";
const DEFER = Symbol("deferred response");
const GRACE = 2000;
const identifier = /^[A-Za-z_][A-Za-z0-9_]*$/;
const unsafeText = /[\u0000-\u001f\u007f-\u009f\u2028\u2029\u202a-\u202e\u2066-\u2069]/;
const foldCase = process.platform === "win32";
// 각 브리지 이벤트를 받을 수 있는 채널 상태. source와 text는 연결한 프로그램의 시작 전에만 온다.
const expects = { ready: "starting", site: "running", panic: "running", data: "running", taskEnd: "running", stack: "stacking",
  matches: "matching", source: "sourcing", text: "texting", recordingEnd: "running", resumed: "resuming" };
// 컴파일러의 소스 목록 판 1(mir_debug.cpp)이다. ready의 linkedSources를 본 뒤에만 `sources 1`로 승인한다.
const MAX_SOURCES = 1024;
// 소스 크기에는 임의의 상한을 두지 않는다. 컴파일러가 읽은 파일이면 받되, 원문을 한 Buffer로 모으고 UTF-8 문자열로
// 보관해야 하므로 이 Node의 실제 한계만 적용한다. 두 한계는 단위가 다르다. MAX_LENGTH는 Buffer 하나의 바이트 수이고
// MAX_STRING_LENGTH는 문자열의 UTF-16 코드 단위 수다. 문자열 한계는 해시를 확인한 바이트를 디코딩한 결과로 판정한다.
const units = " UTF-16 code units";
// 브리지의 원문 청크 하나는 3072바이트, base64로 4096자다(mir_debug.cpp의 text_chunk). base64 검사 전에 길이부터 본다.
const TEXT_EVENT = 4096;
const moduleName = /^[A-Za-z_][A-Za-z0-9_]*(?:\.[A-Za-z_][A-Za-z0-9_]*)*$/;
const base64 = /^(?:[A-Za-z0-9+/]{4})*(?:[A-Za-z0-9+/]{2}==|[A-Za-z0-9+/]{3}=)?$/;
const SNAPSHOT_BREAKPOINT = "Snapshot source loaded when debugging began. Set breakpoints on the saved original file.";
// 런타임 패닉은 종류별 고정 설명만 보여 준다. 실행기의 메시지나 값은 클라이언트로 내보내지 않는다.
const panicKinds = {
  assert: "assertion failed.",
  pre: "function precondition (pre) failed.",
  post: "function postcondition (post) failed.",
  division: "division by zero.",
  overflow: "arithmetic overflow.",
  bounds: "index out of bounds.",
  recursion: "recursion depth limit exceeded.",
  input: "failed to read input or invalid input format.",
  clock: "timer duration must be >= 0.",
  channel: "channel capacity must be positive.",
  deadlock: "deadlock: no runnable tasks.",
  runtime: "runtime error occurred."
};
const PANIC_UPGRADE = "Update Salus to a version that supports runtime panic breakpoints.";
const NOT_REGULAR = "Program in launch configuration is not a regular file (FIFO or device). Specify a Salus source file or .salproj.";
const RECORDED_BREAKPOINT = "Recorded revision source. Set breakpoints on the saved original file.";
const REPLAY_UPGRADE = "This Salus binary does not support editor replay of multi-revision recordings. Update Salus or run `salus replay --sources-from DIR --debug` in a terminal.";
// 중단 기록의 끝난 자리에서 진행 요청(계속·단계 실행)에 답하는 거부 문구다. 세션은 그 자리에 멈춘 채 남는다.
const END_REFUSED = "The recorded session ended at this point. Continuing or stepping would leave the recording; inspect variables/call stack and stop the debug session.";
const END_START = "The recorded session ended before the program started. Stopping replay without starting the program.";
// 재생 구성의 resumeAfterEnd를 켰을 때 끝난 자리에서 실제 실행으로 넘어가는 순간의 알림이다(디버그 콘솔).
const RESUMED = "Resuming live execution from the end of the recording. Output, input, and scheduling from this point are not checked against the recording.";
const RESUMED_START = "The recorded session ended before the program started; resuming from the beginning live per resumeAfterEnd. Output, input, and scheduling are not checked against the recording.";
// resumeRecordFile을 준 재생의 알림이다. 처리계는 이어 간 세션만 게시하고, 이어 가지 않았으면 아무것도 쓰지 않는다. 끝난 뒤
// 처리계의 종료 코드(게시하지 못하면 2)로 고른다. 이어 가기를 요청한 뒤 신호로 끝나면 저장 결과를 알 수 없다(exited).
const RESUMED_SAVED = "Saved the resumed session as a new recording (resumeRecordFile).";
const RESUMED_NOT_RECORDED = "Did not save a new recording (resumeRecordFile) because execution did not resume past the recording end.";
const RESUMED_UNSAVED = "Could not save resumeRecordFile. Check the debug terminal for salus diagnostics or whether a file already exists.";
const RESUMED_UNCONFIRMED = "Salus exited on signal, so saving resumeRecordFile could not be confirmed.";
const RESUME_RECORD_EARLY = "Cannot start recording replay. Check terminal diagnostics for resumeRecordFile permissions, Salus support, source/input, and encryption key.";
// resumeAfterEnd를 켰지만 처리계가 이어 가기를 알리지 않았다(이전 판 Salus).
const RESUME_UPGRADE = "This Salus binary does not support resuming past the end of a recording. Update Salus or stop the debug session.";
// 끝난 자리의 정지 사유 표시(VS Code 호출 스택의 "PAUSED ON")다.
const endLabels = {
  site: "End of recording",
  panic: "End of recording - Runtime panic",
  data: "End of recording - AtomicI32 changed",
  input: "End of recording - Waiting for input"
};

function panicText({ kind, unwinding }) {
  return unwinding ? t("{0} Encountered while unwinding an earlier panic.", t(panicKinds[kind])) : t(panicKinds[kind]);
}
const ruleProblems = {
  scope: "Cannot find name used in condition within this line scope.",
  scalar: "Only local variables of type bool, i32, and f64 can be read in conditions.",
  unsupported: "Conditions support scalar literals and locals, arithmetic/comparison/logical ops, numeric casts, and side-effect-free scalar match/if-let expressions.",
  syntax: "Check Salus condition expression syntax.",
  unit: "Condition units must match; explicitly convert to the required unit.",
  type: "Check operand types in condition expression; result must be bool.",
  hit: "Hit count must be positive 32-bit integer N, >=N, or %N.",
  limit: "Breakpoint condition or hit count is too long.",
  line: "No executable statement on this line."
};

const STALE = "Frame or variable is no longer from the current stop.";
const CANCELLED = "Program launch cancelled.";
const NOT_STOPPED = "Request is only available while the program is paused.";
const UNKNOWN_THREAD = "Unknown thread.";

class RequestError extends Error {}

function fail(message) {
  throw new RequestError(message);
}

const positive = value => Number.isSafeInteger(value) && value > 0 && value < 2 ** 31;
const i32 = value => Number.isInteger(value) && value >= -(2 ** 31) && value < 2 ** 31;

function ruleFields({ condition = "", hitCondition = "" } = {}) {
  const fields = [condition, hitCondition];
  if (fields.some(text => typeof text !== "string" || /[\u0000-\u0008\u000a-\u001f\u007f]/u.test(text))) {
    return { problem: t("Breakpoint conditions must be on a single line.") };
  }
  if (Buffer.byteLength(condition) > 1024 || Buffer.byteLength(hitCondition) > 32) return { problem: t(ruleProblems.limit) };
  return { condition: condition.trim().replace(/\t/g, " "), hit: hitCondition.trim().replace(/\t/g, " ") };
}

function validEvent(message) {
  switch (message.event) {
    case "ready": return Array.isArray(message.lines) && message.lines.every(positive);
    case "site": return ["task", "frame", "depth", "line", "column"].every(key => positive(message[key])) &&
      (message.lineEntry === undefined || typeof message.lineEntry === "boolean");
    case "panic": return ["task", "frame", "depth", "line", "column"].every(key => positive(message[key])) &&
      typeof message.kind === "string" && Object.hasOwn(panicKinds, message.kind) && typeof message.unwinding === "boolean";
    case "data": return ["task", "frame", "depth", "line", "column", "cell"].every(key => positive(message[key])) &&
      i32(message.previous) && i32(message.value) && message.previous !== message.value;
    case "matches": return [message.ids, message.errors].every(ids => Array.isArray(ids) && ids.every(positive));
    case "taskEnd": return positive(message.task);
    case "recordingEnd": return message.at === "start" && (Object.keys(message).length === 2 ||
      (Object.keys(message).length === 3 && message.resumable === true));
    // 이전 CLI가 resumeRecordFile 재생에서 보낸 "inputEnded":true도 받는다(validEnd가 구성을 본다).
    case "resumed": return Object.keys(message).length === 1 ||
      (Object.keys(message).length === 2 && (message.inputEnded === true || message.hotReload === true));
    case "source": return Number.isSafeInteger(message.id) && typeof message.path === "string" &&
      (message.pathEncoding === undefined || (message.pathEncoding === "hex" && /^(?:[0-9a-f]{2})+$/.test(message.path))) &&
      typeof message.module === "string" && (message.id === 0 ? message.module === "" : moduleName.test(message.module)) &&
      typeof message.hash === "string" && /^[0-9a-f]{64}$/.test(message.hash) &&
      Number.isSafeInteger(message.size) && message.size >= 0 &&
      Array.isArray(message.lines) && message.lines.every(positive);
    case "text": return Number.isSafeInteger(message.id) && Number.isSafeInteger(message.offset) &&
      typeof message.data === "string" && message.data.length <= TEXT_EVENT && base64.test(message.data);
    case "stack": return Array.isArray(message.frames) && message.frames.length > 0 && message.frames.every(frame =>
      positive(frame?.id) && typeof frame.name === "string" && positive(frame.line) && positive(frame.column) &&
      Array.isArray(frame.locals) && frame.locals.every(local => validLocal(local)));
    default: return false;
  }
}

function validLocal(local, depth = 0) {
  if (depth > 8 || !["name", "type", "value"].every(key => typeof local?.[key] === "string")) return false;
  if (local.children === undefined) return true;
  return Array.isArray(local.children) && local.children.every(child => validLocal(child, depth + 1));
}

// 브리지가 이미 가렸더라도 제어 문자나 문자열/PHI 타입의 값은 DAP로 내보내기 전에 한 번 더 가린다.
function clean(text, limit = 256) {
  return typeof text === "string" && text.length > 0 && text.length <= limit && !unsafeText.test(text) ? text : MASK;
}

const phiType = /^(?:.*::)?Phi(?:<|$)|^PatientId$/;
const stringType = /^(?:str|String)$/;
const opaqueType = /^(?:AtomicI32|Channel<|TaskScope)/;

function maskLocal(local, showStrings = false) {
  const name = clean(local.name, 128);
  const type = clean(local.type);
  if (type === MASK || phiType.test(type) || local.value === MASK) {
    return { name, type, value: MASK, children: [] };
  }
  if (stringType.test(type) && !showStrings) {
    return { name, type, value: MASK, children: [] };
  }
  if (opaqueType.test(type) || local.value === "<opaque>") {
    const masked = { name, type, value: "<opaque>", children: [] };
    if (type === "AtomicI32" && positive(local.atomic)) masked.atomic = local.atomic;
    return masked;
  }
  const value = clean(local.value, 512);
  const children = Array.isArray(local.children)
    ? local.children.map(child => maskLocal(child, showStrings))
    : [];
  return { name, type, value, children };
}

// 받기 전에 알린 크기로 확실히 담을 수 없는 경우만 거른다. 알린 크기만큼 미리 할당하지는 않는다.
// UTF-8 글자 하나(잘못된 바이트의 대체 문자 포함)는 4바이트 이하이므로 N바이트는 적어도 ⌈N/4⌉ 코드 단위가 된다.
function sizeProblem(name, size) {
  const { MAX_LENGTH, MAX_STRING_LENGTH } = bufferLimits;
  if (size > MAX_LENGTH) {
    return t("Linked source {0} ({1} bytes) exceeds Node Buffer maximum size ({2} bytes) and cannot be debugged.", name, size, MAX_LENGTH);
  }
  const least = Math.ceil(size / 4);
  if (least > MAX_STRING_LENGTH) {
    return t("Linked source {0} ({1} bytes) decodes to at least {2}{3}, exceeding Node maximum string length ({4}{5}).",
      name, size, least, t(units), MAX_STRING_LENGTH, t(units));
  }
  return undefined;
}

// 해시를 확인한 원본 바이트를 문자열로 바꾼다. 실제 한계는 디코딩 결과의 UTF-16 길이이므로(Node의 UTF-8 디코딩도
// 바이트 수가 아니라 이 길이를 V8의 최대 길이와 비교한다) 변환 결과나 변환 오류로 판정한다. 실패하면 이유를 돌려준다.
function decodeSource(name, bytes) {
  const limit = bufferLimits.MAX_STRING_LENGTH;
  const unitLabel = t(units);
  const tooLong = count => t("Linked source {0} ({1} bytes) decoded length {2} exceeds Node maximum string length ({3}{4}).",
    name, bytes.length, count, limit, unitLabel);
  let text;
  try {
    text = bytes.toString("utf8");
  } catch (error) {
    return { problem: error?.code === "ERR_STRING_TOO_LONG" ? tooLong("")
      : t("Cannot decode source text of linked file {0} ({1} bytes).", name, bytes.length) };
  }
  return text.length > limit ? { problem: tooLong(`(${text.length}${unitLabel})`) } : { text };
}

// 기록한 판을 적용한 정지다(reloaded의 recorded). 첫 go 전이면 빈 객체이고, 정지이면 태스크·소스 번호·행·열이다.
function recordedStop(stop, count) {
  if (!stop || typeof stop !== "object" || Array.isArray(stop)) return false;
  const keys = Object.keys(stop);
  return !keys.length || (keys.length === 4 && positive(stop.task) && Number.isSafeInteger(stop.source) &&
    stop.source >= 0 && stop.source < count && positive(stop.line) && positive(stop.column));
}

// 어댑터의 모든 디스크 읽기가 쓴다. 차단하지 않고 열어(FIFO도 작성자를 기다리지 않는다) fstat으로 연 항목의 종류를 먼저
// 본다. 정규 파일이고 size가 없거나 크기가 size와 같을 때만 읽는다. 그래서 FIFO·장치에서 이벤트 루프가 멈추지 않고, 크기가
// 다른(해시가 같을 수 없는) 큰 파일을 통째로 읽지 않는다. {stat, bytes}이며 읽지 않았으면 bytes가 없다. 열 수 없으면 던진다.
function readRegular(file, size) {
  const fd = fs.openSync(file, fs.constants.O_RDONLY | (fs.constants.O_NONBLOCK || 0));
  try {
    const stat = fs.fstatSync(fd);
    return { stat, bytes: stat.isFile() && (size === undefined || stat.size === size) ? fs.readFileSync(fd) : undefined };
  } finally {
    fs.closeSync(fd);
  }
}

// readRegular의 바이트다. 열 수 없거나 정규 파일이 아니거나 크기가 다르면 undefined다.
function regularBytes(file, size) {
  try {
    return readRegular(file, size).bytes;
  } catch {
    return undefined;
  }
}

// 시작 전에 컴파일러가 저장소를 인증한다. 화면에 표시할 원문은 해시를 대조해 확인한다.
const sourceEnvelope = Buffer.from("SALSB001");
const sourceEnvelopeSize = sourceEnvelope.length + 32;
function storedBytes(file, hash, size, authenticated) {
  const bytes = regularBytes(file, size === undefined ? undefined : size + (authenticated ? sourceEnvelopeSize : 0));
  if (!bytes) return undefined;
  if (!authenticated) return sourceHash(bytes) === hash ? bytes : undefined;
  if (bytes.length < sourceEnvelopeSize || !bytes.subarray(0, sourceEnvelope.length).equals(sourceEnvelope)) return undefined;
  const source = bytes.subarray(sourceEnvelopeSize);
  return sourceHash(source) === hash ? source : undefined;
}

// 디버그 콘솔의 한 줄 알림에 넣는 파일 이름이다. 이름의 LF·CR은 공백으로 바꾼다(처리계의 끝난 자리 진단과 같다).
const oneLine = text => text.replace(/[\r\n]/g, " ");

const foldKey = file => foldCase ? file.toLowerCase() : file;
const lexicalKey = file => foldKey(path.resolve(file));

// 연결한 소스 표의 경로 색인이다. 로더가 알린 경로(어휘 정규화)가 각 소스의 고유 식별이고, 소스 표를 받을 때 본 실제
// 경로는 보조 별칭이다. 별칭은 표의 어느 소스의 정확한 경로와도 겹치지 않고 한 소스만 가리킬 때만 쓴다. 같은 이름을
// 둘 이상이 주장하면 null(모호)로 두어 다른 소스를 고르지 않는다. 표 전체를 본 뒤에 만들므로 소스 순서와 무관하다.
function sourceIndex(sources) {
  const exact = new Map();
  const alias = new Map();
  const claim = (map, name, source) => map.set(name, map.has(name) && map.get(name) !== source ? null : source);
  for (const source of sources) if (source.lexical) claim(exact, source.lexical, source);
  for (const source of sources) if (source.real && !exact.has(source.real)) claim(alias, source.real, source);
  return { exact, alias, resolved: new Map() };
}

// 저장한 문서가 협상한 연결 세션의 소스인지 본다(debug.cjs의 reloadOnSave). 로더가 읽는 경로(소스 표의 어휘 경로)
// 그대로이거나, 그 문서의 실제 경로가 그 어휘 경로가 지금 가리키는 실제 파일이면 같은 파일이다. 심볼릭 링크가 다른
// 파일로 바뀌었으면 새 대상의 저장만 해당하고 이전 대상의 저장은 해당하지 않는다. 어휘 경로를 지금 따라갈 수 없으면
// (링크를 지웠거나 대상이 없는 링크) 로더도 그 경로로 어느 파일도 읽지 못하므로, 그 항목은 다른 저장 경로의 별칭 판정에서
// 뺀다. 마지막으로 알린 실제 경로(entry.real)는 지금 로더가 읽을 파일이라는 근거가 아니어서 대신 쓰지 않는다.
function participates(files, file) {
  if (!Array.isArray(files) || typeof file !== "string" || !path.isAbsolute(file)) return false;
  const named = files.filter(entry => typeof entry?.path === "string" && path.isAbsolute(entry.path));
  const lexical = lexicalKey(file);
  if (named.some(entry => lexicalKey(entry.path) === lexical)) return true;
  const real = pathKey(file);
  return named.some(entry => {
    try { return foldKey(fs.realpathSync.native(path.resolve(entry.path))) === real; }
    catch { return false; } // 현재 실제 경로를 확인할 수 없는 항목은 어떤 별칭과도 같은 파일로 보지 않는다.
  });
}

function pathKey(file) {
  let resolved = path.resolve(file);
  try {
    resolved = fs.realpathSync.native(resolved);
  } catch {
    // 아직 없는 파일도 같은 규칙으로 비교한다.
  }
  return foldKey(resolved);
}

function launchFailure(error) {
  if (error?.code === "ENOENT") return t("Cannot find Salus executable. Check salus.compilerPath setting.");
  if (error?.code === "EACCES") return t("No permission to execute the Salus compiler.");
  // 시스템 오류가 아닌 호출자의 한 줄 안내만 그대로 보여 준다.
  const text = error instanceof Error && !error.code ? error.message : "";
  return text && clean(text, 300) === text ? text : t("Cannot start the Salus debugger.");
}

function earlyExit(code, signal, fingerprint, replayFile, recordFile, sourcesFrom, keepSources) {
  if (code === 1) return t("Salus reported errors before starting the program. Check Problems panel or terminal diagnostics.");
  if (code === 2) {
    // 여러 판 기록의 재생은 모든 판의 원문과 재구성을 확인한 뒤에야 ready를 쓴다. 이 기능 이전의 CLI도 ready 전에 거부한다.
    if (sourcesFrom) return t("Cannot start multi-revision recording replay. Check terminal diagnostics for source store completeness, source/input, encryption key, and editor replay support.");
    if (replayFile) return t("Cannot start recording replay. Check terminal diagnostics for source, input, or encryption key.");
    // 기록 파일·키를 준비하지 못하면 프로그램을 시작하지 않고 끝나며 아무것도 저장하지 않는다.
    // 판별 원문 저장소(keepSources)를 준 구성만 그 디렉터리를 함께 안내한다. 주지 않은 구성은 0.33.0과 같은 문구다.
    // 로컬 모듈이 없는 프로그램의 저장소는 0.36.0과 함께 나온 CLI부터 받는다(그 이전 CLI는 사용법 오류로 거부한다).
    if (recordFile && keepSources) return t("Cannot start recorded debug session. Check debug terminal diagnostics for existing output file, encryption key/keepSources permissions, readable input, or source store support.");
    if (recordFile) return t("Cannot start recorded debug session. Check debug terminal diagnostics for existing output file, encryption key permissions, or readable input.");
    if (fingerprint) return t("Cannot start schedule replay. Check terminal diagnostics for modified source/input or Salus version.");
    return t("This Salus executable does not support `salus debug --editor` or could not read the source file.");
  }
  return t("Salus debugger exited before becoming ready ({0}).",
    signal ? t("signal {0}", signal) : t("exit code {0}", code));
}

// 디버거로 연 v2(여러 파일) 실행 기록 재생이 끝난 뒤의 종료 코드다(salus replay --debug). v1 세션의 알림은 이전과 같다.
// 종료 코드 0은 기록 대조를 통과한 완주이기도 하고, 명령 채널(FD 3)이 닫혀 대조 없이 멈춘 세션이기도 하다. 1도 기록한
// 패닉과 같은 결과 외에 다른 실행 오류일 수 있다. 어댑터는 둘을 구별할 근거가 없으므로 일치했다고 알리지 않고 0은 따로
// 알리지 않으며, 1은 일반 종료 알림을 쓴다. 프로그램이 시작된 뒤의 2는 재생을 검증하지 못했다는 뜻이므로 그것만 알린다.
function replayExit(code) {
  if (code === 2) return [t("Could not verify recording replay (exit code 2). Schedule, input, or outcome may differ from recording; check terminal diagnostics."), "important"];
  return undefined;
}

// 기록하는 디버그 세션(recordFile)이 시작된 뒤의 종료 코드 2는 게시하지 못했다는 뜻이다(같은 이름이 먼저 생겼거나
// 디렉터리·키에 쓸 수 없음). 처리계는 기존 파일을 바꾸지 않는다. 0·1은 저장했을 수도 있지만 어댑터가 저장을 확인하지
// 않으므로 저장했다고 알리지 않는다.
const UNSAVED = "Could not save recording (exit code 2). Output file may already exist or directory/key is not writable; existing files were untouched. Check terminal diagnostics.";

function exitCode(code, signal) {
  return Number.isInteger(code) ? code : 128 + (os.constants.signals[signal] || 0);
}

class SalusDebugSession {
  constructor({ send, launch, run }) {
    this.output = send;
    this.spawn = launch;
    this.run = run;
    this.runController = null;      // 일반 실행의 빌드와 프로그램은 같은 취소 신호를 받는다.
    this.seq = 0;
    this.held = null;               // 요청을 처리하는 동안 생긴 이벤트는 응답 뒤로 미룬다.
    this.client = null;             // lines1과 columns1은 클라이언트의 줄·열 번호가 1에서 시작하는지 나타낸다.
    this.configured = false;
    this.launchRequest = null;      // ready 또는 시작 실패까지 응답을 미룬 launch 요청
    this.program = null;
    this.programKey = null;
    this.noDebug = false;
    this.child = null;
    this.commands = null;           // FD 3으로 실행기에 디버그 명령을 보낸다.
    this.events = null;             // FD 4에서 중단 위치와 명령 처리 결과 등 실행기가 보낸 이벤트를 읽는다.
    this.buffer = "";
    this.bridge = "starting";       // 실행 중에는 지점마다 멈추고, 선택적으로 규칙을 대조하며 스택을 가져온다.
    this.revision = 1;
    this.snapshots = new Map();
    this.publishedSources = new Set();
    this.reload = null;
    this.reloadSupport = false;
    this.diskChanged = false;
    this.lines = null;              // ready가 알려 준 실행 가능한 줄(연결한 프로그램에서는 시작 소스의 줄)
    this.linkedReload = false;      // 연결한 프로그램의 리비전별 소스 표를 협상했다(revisions 1).
    this.endSupport = false;        // 중단 기록의 끝난 자리를 협상했다(ends 1).
    this.resumeAfterEnd = false;    // 재생 구성의 resumeAfterEnd다. 참이면 ends 1 뒤에 resumes 1을 보낸다.
    this.resumeAsked = false;       // resumes 1을 보냈다(끝난 자리 이벤트의 "resumable"을 받는다).
    this.resumeRecordFile = undefined; // 재생 구성의 resumeRecordFile이다(처리계 인수 --record).
    this.resumedRun = false;        // 처리계가 끝난 자리에서 이어 갔다고 답했다(resumed, 중지한 뒤에 받은 것 포함).
    this.singleRevisions = false;   // 단일 소스의 여러 판 기록을 재생한다(revisions 1). 판마다 원문을 snapshots에 둔다.
    this.singleKept = false;        // 단일 소스 재생이 판 1(과 기록한 판)의 원문을 snapshots에 보관한다.
    this.tables = new Map();        // 연결한 프로그램의 리비전 → 그 판의 소스 표(파일별 해시·줄·원문)
    this.hashes = new Map();        // 연결한 프로그램의 리비전 → 결합 식별값(modules::digest)
    this.linked = null;             // 연결한 프로그램의 ready와 아직 원문을 받지 않은 소스 번호
    this.sources = [];              // 연결 순서의 소스 표(0번이 시작 소스). 단일 소스 세션에서는 비어 있다.
    this.index = null;              // 소스 표를 모두 받은 뒤의 경로 색인(sourceIndex)
    this.observed = new Map();      // 요청 키(정규화한 어휘 경로) → 그 경로를 처음 요청한 때의 실제 경로
    this.ruleSupport = false;
    this.panicFilter = false;       // 클라이언트가 켠 런타임 패닉 필터
    this.stopOnPanic = false;       // 발견된 실패를 재현하면 그 원인에서 한 번 멈춘다.
    this.panicSupport = false;      // ready가 panicBreakpoints를 알렸다.
    this.panicId = 0;
    this.panicWarned = false;
    this.dataSupport = false;
    this.dataSession = randomUUID();
    this.issuedData = new Map();    // dataId → 이 세션에서 선택된 셀이다.
    this.dataWatches = new Map();   // 런타임 셀 → 활성 DAP 중단점 id이다.
    this.probe = null;              // 현재 프레임의 조건 판정을 기다리는 위치
    this.ending = null;             // match 응답을 기다리는 끝난 정지(resumeAfterEnd)
    // 목적지(destination) → [{ id, line, clientLine, problem }]. 한 파일에는 어떤 경로로 요청해도 목록이 하나뿐이다.
    this.breakpoints = new Map();
    this.early = new Map();         // 준비 전 요청 키 → 마지막 목록(빈 목록 포함). Map 순서가 마지막 요청 순서다.
    this.breakpointIds = 0;
    this.tasks = new Map();         // 작업 → 깊이별 마지막 { frame, line, column }
    this.plan = null;               // 다음 site에서 멈출 조건
    this.pending = null;            // stack 응답을 기다리는 중단
    this.stop = null;               // 현재 중단과 이번 중단에서만 유효한 참조
    this.handles = 0;
    this.requested = false;         // 클라이언트가 종료를 요청했거나 세션을 버렸다.
    this.problem = null;
    this.channelGone = false;
    this.exit = false;
    this.ended = false;
    this.disposed = false;
    this.killTimer = undefined;
    this.exitTimer = undefined;
  }

  handleMessage(message) {
    if (this.disposed || !message || message.type !== "request") return;
    const outer = this.held;
    const held = this.held = [];
    let body;
    let error;
    try {
      body = this.dispatch(message);
    } catch (caught) {
      error = caught;
    }
    this.held = outer;
    if (body !== DEFER) this.respond(message, error, body);
    for (const event of held) this.post(event);
  }

  dispose() {
    if (this.disposed) return;
    this.disposed = true;
    this.requested = true;
    this.stop = this.pending = null;
    clearTimeout(this.exitTimer);
    this.runController?.abort();
    this.stopChild(false);
  }

  dispatch(message) {
    const { command } = message;
    const handler = typeof command === "string" && Object.hasOwn(requests, command) ? requests[command] : undefined;
    if (!handler) fail(t("Unsupported request in Salus debugger."));
    if (!this.client && command !== "initialize" && command !== "disconnect") fail(t("Send initialize request first."));
    const args = message.arguments && typeof message.arguments === "object" ? message.arguments : {};
    return handler.call(this, args, message);
  }

  respond(request, error, body) {
    const response = { type: "response", request_seq: request.seq, command: String(request.command), success: !error };
    if (error) response.message = error instanceof RequestError ? error.message : t("Salus debugger failed to handle request.");
    else if (body !== undefined) response.body = body;
    this.post(response);
  }

  post(message) {
    if (this.disposed) return;
    message.seq = ++this.seq;
    try {
      this.output(message);
    } catch {
      // 클라이언트가 이미 떠났다.
    }
  }

  event(event, body) {
    const message = body === undefined ? { type: "event", event } : { type: "event", event, body };
    if (this.held) this.held.push(message);
    else this.post(message);
  }

  notify(text, category = "important") {
    this.event("output", { category, output: text + "\n" });
  }

  settleLaunch(error) {
    const request = this.launchRequest;
    if (!request) return;
    this.launchRequest = null;
    this.respond(request, error && new RequestError(error));
  }

  // 보류 중이던 실행 요청에 실패 이유를 보내고 세션을 정리한다. 편집기가 응답을 기다린 채 남지 않게 한다.
  abortLaunch(message) {
    this.settleLaunch(message);
    this.finish();
  }

  // 일반 실행은 VS Code 작업 터미널에서 끝까지 수행한다. MIR 디버그 훅은 열지 않는다.
  async startRun(args) {
    const controller = this.runController = new AbortController();
    let code = 1;
    let problem;
    try {
      code = await this.run(args, {
        signal: controller.signal,
        onStart: () => { if (!this.requested) this.settleLaunch(); }
      });
    } catch (error) {
      problem = launchFailure(error);
      if (Number.isInteger(error?.exitCode)) code = error.exitCode;
    }
    this.runController = null;
    this.exit = true;
    if (this.launchRequest) this.settleLaunch(this.requested ? t(CANCELLED) : problem);
    else {
      if (problem && !this.requested) this.notify(problem);
      this.event("exited", { exitCode: controller.signal.aborted ? 130 : code });
    }
    this.finish();
  }

  async start(args) {
    this.stderrTail = "";
    if (this.requested) return this.abortLaunch(t(CANCELLED));
    // 시작 파일이 FIFO·장치 같은 특수 파일이면 처리계도 그 경로에서 기다리거나 다른 바이트를 읽으므로 처리계를 띄우지 않고
    // 끝낸다. 종류는 파일을 열지 않는 stat(링크를 따른다)으로 보므로 읽기 권한이 없는 FIFO나 열 수 없는 장치(제어 터미널 없는
    // /dev/tty)도 같다. 그 뒤의 스냅숏도 차단하지 않고 열어 종류를 다시 본다(그 사이 바뀐 경우). 디렉터리·없는 경로·읽을 수
    // 없는 정규 파일 같은 그 밖의 소스 I/O 실패는 이전처럼 컴파일러가 보고한다.
    // 판별 원문 저장소로 재생하는 구성(replayFile·sourcesFrom)은 시작 소스를 저장소에서도 얻으므로 이 검사를 하지 않고 처리계에
    // 맡긴다(처리계는 그 경로를 기다리지 않고 읽는다). 판 1의 원문은 ready에서 그 해시로 찾는다(readySingle).
    const stored = Boolean(args.replayFile && args.sourcesFrom);
    let kind;
    if (!stored) {
      try { kind = fs.statSync(args.program); } catch { /* 컴파일러가 보고한다. */ }
      if (kind && !kind.isFile() && !kind.isDirectory()) return this.abortLaunch(t(NOT_REGULAR));
      // 사용자가 원본 파일을 덮어써 저장해도 이전 프레임의 정확한 소스를 유지한다.
      try { this.snapshots.set(1, snapshot(args.program)); } catch (error) {
        if (error?.code === "ENOTREG") return this.abortLaunch(t(NOT_REGULAR));
      }
    }
    let child;
    try {
      child = await this.spawn(args);
      if (typeof child?.once !== "function" || typeof child.kill !== "function") throw new TypeError();
    } catch (error) {
      return this.abortLaunch(this.requested ? t(CANCELLED) : launchFailure(error));
    }
    this.attach(child);
    if (this.requested) this.stopChild(this.disposed);
  }

  attach(child) {
    this.child = child;
    if (typeof child.stderr?.on === "function") {
      const paused = typeof child.stderr.isPaused === "function" ? child.stderr.isPaused() : false;
      child.stderr.on("data", chunk => {
        this.stderrTail = ((this.stderrTail || "") + String(chunk)).slice(-8192);
      });
      if (paused && typeof child.stderr.pause === "function") child.stderr.pause();
    }
    child.once("close", (code, signal) => this.exited(code, signal));
    // pid가 없으면 실행 자체가 실패했다. 종료 시 kill 실패 같은 다른 오류는 강제 종료 타이머가 처리한다.
    child.on("error", error => {
      if (child.pid === undefined) this.exited(null, null, launchFailure(error));
    });
    if (child.pid === undefined) {
      setImmediate(() => this.exited(null, null, t("Cannot start the Salus debugger.")));
      return;
    }
    const commands = child.stdio?.[3];
    const events = child.stdio?.[4];
    if (typeof commands?.write !== "function" || typeof events?.on !== "function" || typeof events.setEncoding !== "function") {
      this.problem = t("Failed to open Salus debug channels (FD 3, FD 4).");
      return this.stopChild(true);
    }
    this.commands = commands;
    this.events = events;
    commands.on("error", () => {}); // EPIPE 뒤에는 곧 종료 이벤트가 온다.
    events.setEncoding("utf8");
    events.on("data", chunk => this.receive(chunk));
    for (const name of ["end", "close", "error"]) events.on(name, () => this.channelClosed());
    if (typeof child.exitCode === "number" || typeof child.signalCode === "string") {
      this.exited(child.exitCode, child.signalCode);
    }
  }

  receive(chunk) {
    this.buffer += chunk;
    let end;
    while ((end = this.buffer.indexOf("\n")) >= 0) {
      const line = this.buffer.slice(0, end);
      this.buffer = this.buffer.slice(end + 1);
      if (this.exit) return;
      if (this.requested) {
        if (!this.resumeRecordFile) return;
        // 중지 뒤에도 한 청크의 나머지 줄을 읽어 뒤에 도착한 resumed를 놓치지 않는다.
        if (this.bridge === "resuming" && /^\{"event":"resumed"[,}]/.test(line)) this.resumedRun = true;
        continue;
      }
      if (this.problem) return;
      let message;
      try {
        message = JSON.parse(line);
      } catch {
        message = undefined;
      }
      this.bridgeEvent(message);
    }
  }

  bridgeEvent(message) {
    const kind = message?.event;
    if (kind === "reloaded") return message.recorded !== undefined ? this.onRecordedReload(message) : this.onReloaded(message);
    if (kind === "bound") {
      if (!this.ruleSupport || !positive(message.id) || typeof message.problem !== "string" ||
          (message.problem !== "" && !Object.hasOwn(ruleProblems, message.problem))) return this.broken();
      for (const [target, list] of this.breakpoints) {
        const bp = list.find(b => b.id === message.id);
        if (!bp) continue;
        bp.bound = message.problem;
        this.event("breakpoint", { reason: "changed", breakpoint: this.describe(bp, target) });
        break;
      }
      return;
    }
    if (typeof kind !== "string" || !Object.hasOwn(expects, kind) || this.bridge !== expects[kind] || !validEvent(message) ||
        !this.validSources(kind, message) || !this.validEnd(kind, message)) {
      return this.broken();
    }
    if (kind === "ready") this.onReady(message);
    else if (kind === "source") this.onSource(message);
    else if (kind === "text") this.onText(message);
    else if (kind === "site") this.onSite(message);
    else if (kind === "panic") this.onPanic(message);
    else if (kind === "data") this.onData(message);
    else if (kind === "matches") this.onMatches(message);
    else if (kind === "taskEnd") this.onTaskEnd(message.task);
    else if (kind === "recordingEnd") this.onStartEnd(message);
    else if (kind === "resumed") {
      this.resumedRun = true;
      if (message.hotReload) {
        this.resumedRevision = this.revision;
        if (this.linked) {
          if (!this.linkedReload) {
            this.linkedReload = true;
            this.tables.set(1, this.sources);
            this.hashes.set(1, this.linked.ready.hash);
          }
          this.announceSources();
        } else {
          this.reloadSupport = true;
        }
        this.event("salus/resumeReload");
      }
      this.command("go");
    }
    else this.onStack(message.frames);
  }

  // 첫 go 전에 끝난 기록이다. resumeAfterEnd를 켰고 처리계가 이어 갈 수 있다고 알렸으면 시작 요청을 계속으로 보아 실제 실행으로
  // 넘어가고(resumed 뒤에 go), 아니면 이전처럼 알리고 처리계가 끝내기를 기다린다.
  onStartEnd(message) {
    if (message.resumable !== true) return this.notify(t(END_START), "console");
    this.notify(t(RESUMED_START), "console");
    this.bridge = "resuming";
    this.write("resume");
  }

  // 끝난 자리의 표시("recordingEnd")는 협상한 세션(ends 1)에서만 온다. 정지는 "stop", 입력을 기다리던 자리는 site의 "input",
  // 첫 go 전의 끝은 recordingEnd 이벤트다.
  validEnd(kind, message) {
    if (kind === "recordingEnd") return this.endSupport && (message.resumable === undefined || this.resumeAsked);
    if (kind === "resumed") return this.resumeAsked &&
      (message.inputEnded === undefined || Boolean(this.resumeRecordFile)) &&
      (!message.hotReload || ((!this.resumeRecordFile || this.resumeKeepSources) &&
        (this.linked ? /^[0-9a-f]{64}$/.test(this.linked.ready.hash) : this.singleKept)));
    if (message.recordingEnd === undefined) return message.resumable === undefined;
    if (!this.endSupport || !["site", "panic", "data"].includes(kind)) return false;
    if (message.resumable !== undefined && (!this.resumeAsked || message.resumable !== true)) return false;
    return message.recordingEnd === "stop" || (kind === "site" && message.recordingEnd === "input");
  }

  // 연결한 프로그램이면 소스 표와 원문을 모두 받은 뒤에 준비를 마친다. 그 전에는 프로그램이 시작되지 않는다.
  onReady(message) {
    // 여러 판 기록의 재생은 기록한 판을 알리는 처리계(replayReload)와만 연다. 판을 알리지 않는 처리계와는 판 1의 원문으로
    // 이후 판의 위치를 보이게 되므로 시작하지 않는다.
    this.authenticatedSources = Boolean(this.sourcesFrom) && message.authenticatedSources === 1;
    if (this.requireSourceAuth && !this.authenticatedSources)
      return this.broken(t("Salus did not authenticate the source store. Check sourcesFrom path and Salus version."));
    if (this.sourcesFrom && message.replayReload !== 1 && !this.authenticatedSources) return this.broken(t(REPLAY_UPGRADE));
    if (message.linkedSources === undefined) return this.readySingle(message);
    const count = message.linkedSources;
    if (!Number.isSafeInteger(count) || count < 2 || count > MAX_SOURCES || message.hotReload !== false) return this.broken();
    // 처리계가 판을 제안하면 소스 표를 승인한 바로 뒤에 협상한다. 다른 값은 모르는 판이므로 쓰지 않는다.
    // 기록하는 세션의 제안(recordReload)은 이 어댑터가 기록을 요청한 세션에서만, 기록한 판의 제안(replayReload)은 원문
    // 저장소로 재생하는 세션에서만 받는다.
    const reload = message.linkedReload === 1 || (Boolean(this.recordFile) && message.recordReload === 1) ||
      (Boolean(this.sourcesFrom) && message.replayReload === 1);
    if (reload && (typeof message.hash !== "string" || !/^[0-9a-f]{64}$/.test(message.hash))) return this.broken();
    // 끝난 자리를 담은 중단 기록의 재생이면 끝난 자리를 협상한다. 판과 같이 소스 목록을 승인한 뒤에 보낸다.
    const end = Boolean(this.replayFile) && message.replayEnd === 1;
    this.linked = { ready: message, count, pending: new Set(), reload, end };
    this.bridge = "sourcing";
    this.write("sources 1");
    if (reload) this.write("revisions 1");
    if (end) this.write("ends 1");
    if (end && this.resumeAfterEnd) this.askResume();
  }

  // 끝난 자리에서 이어 가기를 협상한다(ends 1 바로 뒤). 처리계는 응답하지 않고 끝난 자리 이벤트에 "resumable"을 붙인다.
  askResume() {
    this.resumeAsked = true;
    this.write("resumes 1");
    if (!this.resumeRecordFile || this.resumeKeepSources) this.write("resumeload 1");
  }

  // 단일 소스 세션의 ready다. 재생이면 소스 목록 없이 판과 끝난 자리를 협상한다(시작하는 go보다 먼저 보낸다). 여러 판 기록의
  // 재생은 판 1의 원문을 찾아 보관한 뒤에만 시작하고, 찾지 못하면 다른 판의 원문을 그 판으로 보이지 않도록 시작하지 않는다.
  // 재생(replayFile)은 저장소 유무와 상관없이 ready의 hash와 같은 판 1의 원문을 보관한다. 재생 중 디스크 파일이 바뀌면 그 판의
  // 프레임을 바뀐 파일이 아니라 보관한 원문의 읽기 전용 참조로 연다. 저장소 없는 재생은 디스크 바이트만 쓴다(처리계가 그
  // 해시를 확인했다). 그 사이 디스크가 바뀌었으면 다른 원문을 보이지 않도록 시작하지 않는다.
  // ready에 hash가 없는 이전 처리계(0.13의 실행 기록 도입부터 핫 리로드 도입 전까지)는 판 1의 해시를 알리지 않으므로 보관을
  // 요구하지 않고 b699fef 어댑터와 같이 그대로 연다(그 처리계는 여러 판·중단 기록을 재생하지 않는다).
  readySingle(message) {
    let kept;
    if (this.replayFile && (message.hash !== undefined || this.sourcesFrom)) {
      if (message.hotReload !== false || typeof message.hash !== "string" || !/^[0-9a-f]{64}$/.test(message.hash))
        return this.broken();
      kept = this.recordedText(message.hash, 1);
      if (!kept) return;
      this.singleKept = true;
    }
    if (this.sourcesFrom && message.replayReload === 1) {
      this.singleRevisions = true;
      this.linkedReload = true;
      this.write("revisions 1");
    }
    if (this.replayFile && message.replayEnd === 1) {
      this.endSupport = true;
      this.write("ends 1");
      if (this.resumeAfterEnd) this.askResume();
    }
    this.ready(message);
    if (kept) this.snapshots.set(1, kept);
  }

  // 단일 소스의 판 revision 원문이다. 원래 경로의 디스크 바이트가 그 해시이면 그것을, 아니면 저장소의 DIR/<해시>를 읽어
  // 해시를 확인한 바이트를 {hash, size, content}로 돌려준다. 어느 쪽도 아니면 세션을 끝내고 undefined다.
  recordedText(hash, revision) {
    const name = oneLine(path.basename(this.program));
    const disk = regularBytes(this.program);
    const bytes = disk && sourceHash(disk) === hash ? disk : this.sourcesFrom
      ? storedBytes(path.join(this.sourcesFrom, hash), hash, undefined, this.authenticatedSources) : undefined;
    if (!bytes) {
      this.broken(this.sourcesFrom
        ? t("Original source of recorded revision {0} ({1}) is missing on disk and in the source store; stopping debugging.", revision, name)
        : t("Source changed while starting the debugger. Restart debugging."));
      return undefined;
    }
    const decoded = decodeSource(name, bytes);
    if (decoded.problem) {
      this.broken(decoded.problem);
      return undefined;
    }
    return { hash, size: bytes.length, content: decoded.text };
  }

  // 위치를 사용자에게 보일 파일 이름이다. 단일 소스는 program의 이름이다.
  placeName(source) {
    return oneLine(this.sources.length ? this.sourceLabel(this.sources[source]) : path.basename(this.program));
  }

  // DAP 요청 경로의 키는 정규화한 어휘 경로다. 같은 경로의 목록 교체·비우기는 같은 목록을 다루며(id와 적중 횟수 유지),
  // 처음 요청한 때의 실제 경로(심볼릭 링크를 따라간 경로)는 보조로 기억한다. 링크가 나중에 지워지거나 다른 파일을
  // 가리켜도 기억한 값은 바뀌지 않는다.
  requestKey(file) {
    const key = lexicalKey(file);
    if (!this.observed.has(key)) this.observed.set(key, pathKey(file));
    return key;
  }

  // 단일 소스 세션에서 요청 키가 program을 가리키는지 본다. 같은 경로이거나 처음 본 실제 경로가 같으면 같은 파일이다.
  isProgram(key) {
    return key !== undefined && this.programKey !== null &&
      (key === this.programKey || this.observed.get(key) === this.observed.get(this.programKey));
  }

  // 연결한 프로그램에서 요청 키가 가리키는 소스 표 항목이다. 정확한 소스 경로(요청 경로, 그다음 처음 본 실제 경로)가
  // 별칭보다 앞서며, 모호한 이름에서 멈춘다. 표에 없는 파일이나 표를 모두 받기 전에는 undefined다.
  sourceFor(key) {
    const index = this.index;
    if (!index || key === undefined) return undefined;
    if (!index.resolved.has(key)) {
      const names = [key, this.observed.get(key)];
      const map = [index.exact, index.alias].find(candidate => names.some(name => candidate.has(name)));
      index.resolved.set(key, map ? map.get(names.find(name => map.has(name))) : null);
    }
    return index.resolved.get(key) ?? undefined;
  }

  // 준비를 마친 뒤 요청 키가 가리키는 중단점 목록의 목적지다. 단일 소스는 program, 연결한 프로그램은 소스 번호이고,
  // 이 세션이 실행하지 않는 경로는 그 경로 자체(file:)다. 같은 파일의 두 경로는 같은 목적지가 되어 한 목록을 바꾼다.
  destination(key) {
    if (!this.sources.length) return this.isProgram(key) ? "program" : "file:" + key;
    const source = this.sourceFor(key);
    return source ? "source:" + source.id : "file:" + key;
  }

  // 연결 판을 승인한 뒤에는 위치마다 소스 번호가 있어야 하고, 단일 소스 세션에는 없어야 한다.
  // 연결 판에서는 위치의 리비전도 이 어댑터가 받은 판이어야 한다(협상하지 않았으면 판 1뿐이다).
  validSources(kind, message) {
    const known = value => this.sources.length ? Number.isSafeInteger(value) && value >= 0 && value < this.sources.length
      : value === undefined;
    const revision = value => !this.sources.length || value === undefined ||
      (this.linkedReload ? this.tables.has(value) : value === 1);
    if (kind === "site" || kind === "panic" || kind === "data") return known(message.source) && revision(message.revision);
    if (kind === "stack") return message.frames.every(frame => known(frame.source) && revision(frame.revision));
    return true;
  }

  onSource(message) {
    const { id, module, hash, size } = message;
    if (id !== this.sources.length) return this.broken();
    const hex = message.pathEncoding === "hex";
    const bytes = hex ? Buffer.from(message.path, "hex") : undefined;
    // UTF-8이 아닌 경로는 DAP 경로 문자열로 옮길 수 없으므로 원문 참조로만 연다. 다른 파일로 대응시키지 않는다.
    const file = !hex && path.isAbsolute(message.path) ? message.path : undefined;
    const display = hex ? bytes.toString("utf8") : message.path;
    const name = clean(path.basename(display), 256);
    // 확실히 담을 수 없으면 받기 전에 이유를 알리고 끝낸다. 원문은 받은 청크만 모은다.
    const problem = sizeProblem(name, size);
    if (problem) return this.broken(problem);
    // lexical은 이 소스의 고유 식별, real은 지금 본 실제 경로(보조 별칭)다. 경로 문자열이 없는 소스는 원문 참조로만 연다.
    const source = { id, module, hash, size, file, read: bytes || file, lexical: file && lexicalKey(file), real: file && pathKey(file),
      name, lines: new Set(message.lines), content: undefined, chunks: [], received: 0 };
    this.sources.push(source);
    if (this.sources.length < this.linked.count) return;
    this.index = sourceIndex(this.sources);
    this.loadTexts();
  }

  // 확인한 바이트를 원문으로 보관한다. 이 런타임의 문자열로 바꿀 수 없으면 이유와 함께 세션을 끝내고 false를 돌려준다.
  keepText(source, bytes) {
    const { text, problem } = decodeSource(source.name, bytes);
    if (problem) {
      this.broken(problem);
      return false;
    }
    source.content = text;
    return true;
  }

  // 디스크의 바이트가 컴파일러가 읽은 해시와 같으면 그대로 쓰고, 다르거나 읽을 수 없으면 컴파일러의 원문을 받는다.
  loadTexts() {
    for (const source of this.sources) {
      // 크기가 다르면 해시도 다르므로 읽지 않는다. 바뀐 큰 파일을 통째로 메모리에 올리지 않고, 특수 파일에서 기다리지 않는다.
      // 읽지 못하면 컴파일러의 원문으로 대신한다.
      const bytes = source.read !== undefined ? regularBytes(source.read, source.size) : undefined;
      // 같은 바이트는 컴파일러에게 받아도 같은 결과이므로, 확인한 바이트를 디코딩하지 못하면 그대로 끝낸다.
      if (bytes && sourceHash(bytes) === source.hash) {
        if (!this.keepText(source, bytes)) return;
      } else this.linked.pending.add(source.id);
    }
    if (!this.linked.pending.size) return this.linkedReady();
    this.bridge = "texting";
    for (const id of this.linked.pending) this.write("text " + id);
  }

  // 요청한 소스의 다음 바이트 위치만 받고, 크기와 전체 해시를 확인한 뒤에만 공개한다.
  // 모든 소스가 준비될 때까지 연결된 소스의 준비 단계를 완료하지 않는다.
  onText({ id, offset, data }) {
    const source = this.sources[id];
    if (!source || !this.linked.pending.has(id) || offset !== source.received) return this.broken();
    const chunk = Buffer.from(data, "base64");
    if (source.received + chunk.length > source.size || (!chunk.length && source.size)) return this.broken();
    source.chunks.push(chunk);
    source.received += chunk.length;
    if (source.received < source.size) return;
    let bytes;
    try {
      bytes = Buffer.concat(source.chunks, source.received);
    } catch {
      return this.broken(t("Could not buffer linked source {0} ({1} bytes) for debugging.", source.name, source.size));
    } finally {
      source.chunks = [];
    }
    if (sourceHash(bytes) !== source.hash) return this.broken(t("Source text received from Salus does not match the debugged file hash."));
    if (!this.keepText(source, bytes)) return;
    this.linked.pending.delete(id);
    if (!this.linked.pending.size) this.linkedReady();
  }

  // .salproj로 시작해도 위치와 중단점은 소스 표(0번이 컴파일러가 연 시작 소스)의 경로를 기준으로 한다.
  linkedReady() {
    this.endSupport = this.linked.end;
    if (this.linked.reload) {
      this.linkedReload = true;
      this.tables.set(1, this.sources);
      this.hashes.set(1, this.linked.ready.hash);
      // 재생 세션은 함수 본문을 적용하지 않으므로 저장 시 적용(reloadOnSave)의 참여 파일을 알리지 않는다.
      if (!this.replayFile) this.announceSources();
    }
    this.ready(this.linked.ready);
  }

  // 확장이 참여 파일의 저장만 reloadOnSave로 보내도록 로더의 경로와 지금 본 실제 경로를 알린다. 무관한 파일의 저장은
  // 요청을 만들지 않는다. 판을 적용하거나 같은 바이트를 확인할 때마다 다시 알린다.
  announceSources() {
    this.event("salus/sources", { files: this.sources.filter(source => source.file)
      .map(source => ({ path: source.file, real: source.real })) });
  }

  // 적용한 판이나 같은 바이트를 확인한 뒤 각 소스의 현재 실제 경로를 다시 본다. 로더의 어휘 경로가 우선이고 모호한 별칭은
  // 쓰지 않는다(sourceIndex). 이미 소스로 정한 요청 키는 그 소스 번호를 그대로 쓰므로 규칙·삭제·재전송과 발행한 참조가
  // 다른 파일로 옮겨 가지 않는다. 세션 파일이 아니라고 정했던 키와 처음 보는 키만 새 색인에서 다시 찾고, 그렇게 이 세션의
  // 소스가 된 경로의 중단점 목록은 그 소스로 옮겨 다시 확인한다(그 소스에 이미 목록이 있으면 옮기지 않는다).
  refreshSources(table) {
    for (const source of table) if (source.file) source.real = pathKey(source.file);
    const previous = this.index;
    this.index = sourceIndex(table);
    for (const [key, source] of previous?.resolved || []) if (source) this.index.resolved.set(key, table[source.id]);
    for (const [target, list] of [...this.breakpoints]) {
      if (!target.startsWith("file:")) continue;
      const source = this.sourceFor(target.slice(5));
      if (!source || this.breakpoints.has("source:" + source.id)) continue;
      this.breakpoints.delete(target);
      this.breakpoints.set("source:" + source.id, list);
      for (const b of list) delete b.bound;
      this.syncRules("source:" + source.id, [], list);
      for (const b of list) this.event("breakpoint", { reason: "changed", breakpoint: this.describe(b, "source:" + source.id) });
    }
    this.announceSources();
  }

  // 사용자에게 보여 줄 연결 소스 이름이다. 같은 파일 이름이 둘 이상이면 검증한 논리 모듈 이름(시작 소스는 "시작 소스")을
  // 붙여 어느 파일인지 구별한다. 이름이 유일하면 이전 표시 그대로다.
  sourceLabel(source) {
    if (this.sources.filter(other => other.name === source.name).length < 2) return source.name;
    return source.name + " (" + (source.id === 0 ? t("entry source") : source.module) + ")";
  }

  ready({ lines, breakpointRules, panicBreakpoints, dataBreakpoints, hotReload, hash }) {
    this.reloadSupport = hotReload === true;
    // 단일 소스의 여러 판 재생은 판 1의 원문을 readySingle이 다시 넣는다.
    if (!this.reloadSupport) this.snapshots.clear();
    if (this.reloadSupport && this.snapshots.get(1)?.hash !== hash) {
      try { this.snapshots.set(1, snapshot(this.program)); } catch { /* 아래에서 비교한다. */ }
      if (this.snapshots.get(1)?.hash !== hash)
        return this.broken(t("Source changed while starting the debugger. Restart debugging."));
    }
    this.lines = new Set(lines);
    this.ruleSupport = breakpointRules === true;
    this.panicSupport = panicBreakpoints === true;
    this.dataSupport = dataBreakpoints === true;
    this.bridge = "ready";
    // 준비 전 요청을 마지막 요청 순서대로 목적지에 옮긴다. 같은 파일의 다른 경로이면 나중 요청(비우기 포함)이 이긴다.
    for (const [key, list] of this.early) {
      const target = this.destination(key);
      if (list.length) this.breakpoints.set(target, list);
      else this.breakpoints.delete(target);
    }
    this.early.clear();
    for (const [target, list] of this.breakpoints) {
      this.syncRules(target, [], list);
      for (const breakpoint of list) this.event("breakpoint", { reason: "changed", breakpoint: this.describe(breakpoint, target) });
    }
    // 첫 go 전에 구독한다. I/O 명령이 차단된 동안 UI 필터가 바뀔 수 있으며,
    // 패닉 전에 중간 지점이 없을 수 있다.
    if (this.panicSupport) this.write("panic on");
    else if (this.stopOnPanic && !this.panicFilter) this.notify(t(PANIC_UPGRADE));
    if (this.panicFilter) this.event("breakpoint", { reason: "changed", breakpoint: this.panicState() });
    this.settleLaunch();
    this.maybeGo();
  }

  beginReload(after) {
    if (!this.reload || this.reload.sent) return false;
    this.reload.sent = true;
    this.reload.after = after;
    this.write("reload " + this.reload.source.hash);
    return true;
  }

  onReloaded(message) {
    const job = this.reload;
    if (!job?.sent || !Array.isArray(message.lines) || !message.lines.every(positive)) return this.broken();
    const applied = message.status === "applied";
    const current = job.files ? this.hashes.get(this.revision) : this.snapshots.get(this.revision)?.hash;
    if (message.revision !== this.revision + (applied ? 1 : 0) ||
        message.hash !== (applied ? job.source.hash : current) ||
        (!applied && message.status !== "unchanged" && !Object.hasOwn(reloadErrors, message.status))) return this.broken();
    if (job.files) return this.onLinkedReloaded(job, message, applied);
    this.reload = null;
    this.diskChanged = message.status === "stale" || job.source.hash !== message.hash;
    if (applied) {
      this.revision = message.revision;
      this.snapshots.set(this.revision, job.source);
      this.lines = new Set(message.lines);
      const list = this.breakpoints.get("program") || [];
      for (const b of list) delete b.bound;
      this.syncRules("program", [], list);
      for (const b of list) this.event("breakpoint", {reason: "changed", breakpoint: this.describe(b, "program")});
    }
    let error = reloadErrors[message.status] ? t(reloadErrors[message.status]) : undefined;
    if (message.status === "compile" && positive(message.line) && positive(message.column) && /^E_[A-Z0-9_]+$/.test(message.code))
      error += t(" [{0}] line {1} column {2}", message.code, message.line, message.column);
    this.respond(job.request, error && new RequestError(error), {status: message.status, revision: this.revision});
    if (this.stop && this.client.invalidated) this.event("invalidated", {areas: ["stacks"]});
    job.after?.();
  }

  // 연결한 프로그램의 적용 결과다. 새 판의 소스 표가 이 어댑터가 읽은 바이트와 파일마다 같을 때만 그 바이트를 새 판의
  // 원문으로 보관하고 판을 올린다. 표가 없거나 다르면 적용했다고 알리지 않고 세션을 끝낸다.
  onLinkedReloaded(job, message, applied) {
    // 같은 바이트라는 답은 이 어댑터가 읽은 후보의 지문도 현재 판과 같을 때만 믿는다.
    if (message.status === "unchanged" && job.source.hash !== this.hashes.get(this.revision)) return this.broken();
    let table;
    if (applied) {
      const list = message.sources;
      if (!Array.isArray(list) || list.length !== this.sources.length) return this.broken();
      table = [];
      for (const [id, entry] of list.entries()) {
        const bytes = job.files[id];
        const previous = this.sources[id];
        if (entry?.id !== id || !bytes || entry.hash !== sourceHash(bytes) || entry.size !== bytes.length ||
            !Array.isArray(entry.lines) || !entry.lines.every(positive)) return this.broken();
        const { text, problem } = previous.hash === entry.hash ? { text: previous.content } : decodeSource(previous.name, bytes);
        if (problem) return this.broken(problem);
        table.push({ ...previous, hash: entry.hash, size: entry.size, lines: new Set(entry.lines), content: text,
          chunks: [], received: entry.size });
      }
    } else if (message.status === "compile" && message.source !== undefined &&
               !(Number.isSafeInteger(message.source) && message.source >= 0 && message.source < this.sources.length)) {
      return this.broken();
    }
    this.reload = null;
    if (applied) {
      this.revision = message.revision;
      this.tables.set(this.revision, table);
      this.hashes.set(this.revision, message.hash);
      this.sources = table;
      this.lines = new Set(message.lines);
      // 새 판의 규칙은 비어 있다. 파일마다 남은 목록을 새 판의 줄로 다시 확인하고 조건 규칙을 다시 건다.
      for (const [target, list] of this.breakpoints) {
        if (!target.startsWith("source:")) continue;
        for (const b of list) delete b.bound;
        this.syncRules(target, [], list);
        for (const b of list) this.event("breakpoint", { reason: "changed", breakpoint: this.describe(b, target) });
      }
    }
    if (applied || message.status === "unchanged") this.refreshSources(this.sources);
    let error = reloadErrors[message.status] ? t(reloadErrors[message.status]) : undefined;
    if (message.status === "compile" && positive(message.line) && positive(message.column) && /^E_[A-Z0-9_]+$/.test(message.code)) {
      const where = message.source !== undefined ? this.sourceLabel(this.sources[message.source]) + " " : "";
      error += t(" [{0}] {1}line {2} column {3}", message.code, where, message.line, message.column);
    }
    this.respond(job.request, error && new RequestError(error), { status: message.status, revision: this.revision });
    if (this.stop && this.client.invalidated) this.event("invalidated", { areas: ["stacks"] });
    job.after?.();
  }

  // 여러 판 기록의 재생(sourcesFrom)에서 처리계가 기록한 판 하나를 적용했다. 판별 소스 표의 파일마다 바로 앞 판과 해시가
  // 같으면 그 원문을 그대로 쓰고, 다르면 원래 경로의 디스크 바이트(그 해시일 때)나 원문 저장소의 DIR/<해시>를 읽어 해시·
  // 크기를 확인한 바이트를 그 판의 원문으로 보관한다. 어느 쪽도 그 판의 바이트가 아니면 다른 판의 원문을 그 판으로 보이지
  // 않도록 세션을 끝낸다. 판마다 중단점을 그 판의 줄로 다시 확인하고 조건 규칙을 다시 건 뒤 go로 계속한다(처리계는 다음
  // 판을 설치하기 전에 이 명령들을 처리한다). 적용은 디버그 콘솔에 알린다.
  onRecordedReload(message) {
    if (this.singleRevisions) return this.onSingleRecordedReload(message);
    const { recorded, sources: list } = message;
    if (!this.sourcesFrom || !this.linkedReload || this.bridge !== "running" || message.status !== "applied" ||
        message.revision !== this.revision + 1 || typeof message.hash !== "string" || !/^[0-9a-f]{64}$/.test(message.hash) ||
        !Array.isArray(message.lines) || !message.lines.every(positive) || !recordedStop(recorded, this.sources.length) ||
        !Array.isArray(list) || list.length !== this.sources.length) return this.broken();
    const table = [];
    for (const [id, entry] of list.entries()) {
      const previous = this.sources[id];
      if (entry?.id !== id || typeof entry.hash !== "string" || !/^[0-9a-f]{64}$/.test(entry.hash) ||
          !Number.isSafeInteger(entry.size) || entry.size < 0 || !Array.isArray(entry.lines) || !entry.lines.every(positive))
        return this.broken();
      let text = previous.content;
      if (entry.hash !== previous.hash) {
        const problem = sizeProblem(previous.name, entry.size);
        if (problem) return this.broken(problem);
        const disk = previous.read === undefined ? undefined : regularBytes(previous.read, entry.size);
        const bytes = disk && sourceHash(disk) === entry.hash ? disk
          : storedBytes(path.join(this.sourcesFrom, entry.hash), entry.hash, entry.size, this.authenticatedSources);
        if (!bytes) {
          return this.broken(t("Original source of recorded revision {0} ({1}) is missing on disk and in the source store; stopping debugging.",
            message.revision, this.sourceLabel(previous)));
        }
        const decoded = decodeSource(previous.name, bytes);
        if (decoded.problem) return this.broken(decoded.problem);
        text = decoded.text;
      }
      table.push({ ...previous, hash: entry.hash, size: entry.size, lines: new Set(entry.lines), content: text,
        chunks: [], received: entry.size });
    }
    this.revision = message.revision;
    this.tables.set(this.revision, table);
    this.hashes.set(this.revision, message.hash);
    this.sources = table;
    this.lines = new Set(message.lines);
    // 새 판의 규칙은 비어 있다. 파일마다 남은 목록을 새 판의 줄로 다시 확인하고 조건 규칙을 다시 건다.
    for (const [target, list] of this.breakpoints) {
      if (!target.startsWith("source:")) continue;
      for (const b of list) delete b.bound;
      this.syncRules(target, [], list);
      for (const b of list) this.event("breakpoint", { reason: "changed", breakpoint: this.describe(b, target) });
    }
    const at = recorded.task === undefined ? t("before program start")
      : t("{0} line {1} column {2} (task {3})", oneLine(this.sourceLabel(table[recorded.source])), recorded.line, recorded.column, recorded.task);
    this.notify(t("Applied recorded function bodies {0}. Revision {1}", at, this.revision), "console");
    this.command("go");
  }

  // 단일 소스 여러 판 재생에서 처리계가 기록한 판 하나를 적용했다. 판별 소스 표 대신 판의 hash로 원래 경로의 디스크 바이트나
  // 저장소의 DIR/<해시>를 찾아 그 판의 원문으로 보관하고, 중단점을 그 판의 줄로 다시 확인한 뒤 디버그 콘솔에 알리고 go로
  // 계속한다. recorded는 첫 go 전이면 {}, 정지이면 태스크·행·열이다(소스 번호 없음).
  onSingleRecordedReload(message) {
    const { recorded } = message;
    const keys = recorded && typeof recorded === "object" && !Array.isArray(recorded) ? Object.keys(recorded) : undefined;
    if (!this.linkedReload || this.bridge !== "running" || message.status !== "applied" || message.sources !== undefined ||
        message.revision !== this.revision + 1 || typeof message.hash !== "string" || !/^[0-9a-f]{64}$/.test(message.hash) ||
        !Array.isArray(message.lines) || !message.lines.every(positive) || !keys ||
        (keys.length && (keys.length !== 3 || !positive(recorded.task) || !positive(recorded.line) ||
          !positive(recorded.column)))) return this.broken();
    const text = this.recordedText(message.hash, message.revision);
    if (!text) return;
    this.revision = message.revision;
    this.snapshots.set(this.revision, text);
    this.lines = new Set(message.lines);
    const list = this.breakpoints.get("program") || [];
    for (const b of list) delete b.bound;
    this.syncRules("program", [], list);
    for (const b of list) this.event("breakpoint", { reason: "changed", breakpoint: this.describe(b, "program") });
    const at = recorded.task === undefined ? t("before program start")
      : t("{0} line {1} column {2} (task {3})", this.placeName(0), recorded.line, recorded.column, recorded.task);
    this.notify(t("Applied recorded function bodies {0}. Revision {1}", at, this.revision), "console");
    this.command("go");
  }

  onSite(message) {
    if (this.beginReload(() => this.onSite(message))) return;
    const {task, frame, depth, line, column, lineEntry, revision = 1, source = 0} = message;
    this.bridge = "paused";
    const site = { task, frame, depth, line, column, revision, source };
    if (message.recordingEnd) {
      const pending = { site, resumable: message.resumable === true };
      if (message.recordingEnd === "input") return this.reachEnd(pending, "input");
      // 이어 갈 수 있는 끝난 정지도 일반 정지와 같이 이 방문을 센다(처리계의 조건·적중 횟수 규칙은 match로 센다). 그래야 이어
      // 간 뒤의 적중이 같은 자리까지 일반 디버그로 온 세션과 같다. 이어 가기를 켜지 않은 세션은 이전처럼 match를 보내지 않는다.
      if (this.resumeAfterEnd && pending.resumable) {
        const fresh = lineEntry ?? this.track(site);
        if (revision === this.revision && fresh && this.candidates(site).some(b => b.bound === "pending" || b.bound === "")) {
          this.probe = site;
          this.ending = pending;
          this.bridge = "matching";
          return this.write("match");
        }
      }
      return this.reachEnd(pending, "site");
    }
    const fresh = lineEntry ?? this.track(site);
    if (revision === this.revision && fresh && this.candidates(site).some(b => b.bound === "pending" || b.bound === "")) {
      this.probe = site;
      this.bridge = "matching";
      return this.write("match");
    }
    this.finishSite(site, fresh, []);
  }

  // 정리하기 전의 프레임은 stack 또는 go를 기다리는 동안만 유효하다.
  onPanic(message) {
    if (this.beginReload(() => this.onPanic(message))) return;
    const {task, frame, depth, line, column, kind, unwinding, source = 0} = message;
    if (!this.panicSupport) return this.broken();
    if (message.recordingEnd)
      return this.reachEnd({ site: { task, frame, depth, line, column, source }, exception: { kind, unwinding },
        resumable: message.resumable === true }, "panic");
    if (!this.panicFilter && !this.stopOnPanic) return this.command("go");
    this.pending = { reason: "exception", site: { task, frame, depth, line, column, source }, exception: { kind, unwinding } };
    this.command("stack");
  }

  onMatches({ ids, errors }) {
    const site = this.probe;
    this.probe = null;
    // 끝난 정지의 방문이다. 조건 오류의 알림은 이어 갈 때 쓴다(이어 가지 않으면 보이지 않는다).
    if (this.ending) {
      const pending = this.ending;
      this.ending = null;
      pending.errors = this.candidates(site).some(b => errors.includes(b.id));
      return this.reachEnd(pending, "site");
    }
    if (this.candidates(site).some(b => errors.includes(b.id))) {
      const where = this.sources.length ? t("{0}line {1}", `${this.sourceLabel(this.sources[site.source])} `, site.line) : t("line {0}", site.line);
      this.notify(t("Could not evaluate breakpoint condition at {0}; skipped this hit.", where));
    }
    this.finishSite(site, true, ids);
  }

  // 감시 중인 원자 셀의 쓰기만 중단 사유로 삼는다. 핫 리로드가 진행 중이면 재개 명령은 그 처리가 끝날 때까지 미룬다.
  onData(change) {
    if (!this.dataSupport) return this.broken();
    if (this.beginReload(() => this.onData(change))) return;
    if (change.recordingEnd) return this.reachEnd({ site: change, change, resumable: change.resumable === true }, "data");
    const id = this.dataWatches.get(change.cell);
    if (!id) return this.command("go");
    this.pending = { reason: "data breakpoint", site: change, change, hits: [id] };
    this.command("stack");
  }

  finishSite(site, fresh, matches) {
    this.bridge = "paused";
    const stop = this.decide(site, fresh, matches);
    if (!stop) return this.command("go");
    this.pending = { ...stop, site };
    this.command("stack");
  }

  onTaskEnd(task) {
    this.tasks.delete(task);
    // 스텝하던 작업이 끝나면 살아 있는 다음 작업의 첫 site에서 멈춘다.
    if (this.plan?.task === task) this.plan = { kind: "any" };
  }

  // 중단 기록의 끝난 자리다. 중단점·필터·단계 계획과 상관없이 멈춘다(처리계는 이 정지에서 프로그램을 더 실행하지 않는다).
  reachEnd(pending, end) {
    this.bridge = "paused";
    this.plan = null;
    this.pending = { ...pending, reason: pending.exception ? "exception" : "end", end };
    this.command("stack");
  }

  onStack(frames) {
    const { reason, hits, site, exception, change, end, resumable, errors } = this.pending;
    this.pending = null;
    if (!end && exception && !this.panicFilter && !this.stopOnPanic) return this.command("go");
    if (!end && change && this.dataWatches.get(change.cell) !== hits[0]) return this.command("go");
    if (exception) this.stopOnPanic = false;
    this.bridge = "paused";
    this.plan = null;
    const variables = new Map();
    const makeVarList = list => list.map(item => {
      const variable = {
        name: item.name,
        type: item.type,
        value: item.value,
        variablesReference: item.children.length ? ++this.handles : 0
      };
      if (variable.variablesReference) {
        const childVars = makeVarList(item.children);
        if (item.children.every(c => /^\[\d+\]$/.test(c.name))) variable.indexedVariables = childVars.length;
        else variable.namedVariables = childVars.length;
        variables.set(variable.variablesReference, childVars);
      }
      return variable;
    });
    // 참조 번호는 중단할 때마다 새로 발급하므로 이전 중단의 번호로는 아무것도 찾을 수 없다.
    this.stop = {
      site,
      exception,
      end,
      resumable,
      errors,
      variables,
      frames: frames.map(frame => {
        const masked = frame.locals.map(local => maskLocal(local, this.showStrings));
        return {
          // 연결한 프로그램의 이름에는 논리 모듈 이름(`ward.left::twice`)이 붙으므로 더 긴 이름을 받는다.
          id: ++this.handles, ref: ++this.handles, nativeId: frame.id, name: clean(frame.name, this.sources.length ? 512 : 128),
          line: frame.line, column: frame.column, revision: frame.revision || 1, source: frame.source ?? 0,
          locals: masked,
          variables: makeVarList(masked)
        };
      })
    };
    const body = { reason, threadId: THREAD, allThreadsStopped: true };
    if (hits) body.hitBreakpointIds = hits;
    if (change) body.description = t("AtomicI32 value changed ({0} -> {1})", change.previous, change.value);
    if (exception) {
      body.description = exception.unwinding ? t("Runtime panic encountered while unwinding earlier panic") : t("Runtime panic");
      body.text = panicText(exception);
    }
    if (end) {
      body.description = t(endLabels[end]);
      const where = t("{0} at line {1}, column {2} (task {3})", this.placeName(site.source), site.line, site.column, site.task);
      const what = {
        site: t("this location"),
        panic: t("this runtime panic stop"),
        data: t("this AtomicI32 change"),
        input: t("this input wait")
      }[end];
      this.notify(t("The recorded session ended at {0} ({1}). {2}", what, where,
        this.resumeAfterEnd && resumable
          ? t("Continue or step to resume live execution from this point (resumeAfterEnd).")
          : t("Continuing or stepping is not allowed because execution would leave the recording; inspect variables/call stack and stop debugging.")),
      "console");
    }
    this.event("stopped", body);
    this.beginReload();
  }

  // 작업마다 호출 깊이별 마지막 site를 기억한다. 같은 호출이 같은 줄을 앞으로 계속 실행하면
  // 같은 줄의 연속 실행이고, 새 호출·다른 줄·같거나 앞선 열(반복)이면 새로 그 줄에 들어온 것이다.
  track(site) {
    let stack = this.tasks.get(site.task);
    if (!stack) this.tasks.set(site.task, stack = []);
    if (stack.length > site.depth) stack.length = site.depth;
    const previous = stack[site.depth - 1];
    stack[site.depth - 1] = { frame: site.frame, line: site.line, column: site.column };
    return !(previous?.frame === site.frame && previous.line === site.line && site.column > previous.column);
  }

  decide(site, fresh, matches) {
    const plan = this.plan;
    if (plan && !plan.task) return { reason: plan.kind === "any" ? "step" : plan.kind };
    const hits = fresh && site.revision === this.revision ? this.candidates(site)
      .filter(b => (!b.condition && !b.hit) || matches.includes(b.id)).map(b => b.id) : [];
    if (hits.length) return { reason: "breakpoint", hits };
    if (!plan) return undefined;
    if (site.task !== plan.task) return undefined;
    return plan.kind === "in" || plan.frames.has(site.frame) ? { reason: "step" } : undefined;
  }

  // 위치가 속한 파일의 중단점만 후보다. 연결한 두 모듈의 같은 줄 번호는 서로 다른 자리다.
  candidates(site) {
    const target = this.sources.length ? "source:" + site.source : "program";
    if (!this.linesFor(target)?.has(site.line)) return [];
    return (this.breakpoints.get(target) || []).filter(b => b.line === site.line && !b.problem);
  }

  // 목적지의 실행 가능한 줄이다. 준비 전이거나 이 세션이 실행하지 않는 파일(file:)이면 undefined다.
  linesFor(target) {
    if (!this.lines || typeof target !== "string") return undefined;
    if (target === "program") return this.sources.length ? undefined : this.lines;
    return target.startsWith("source:") ? this.sources[Number(target.slice(7))]?.lines : undefined;
  }

  syncRules(target, previous, list) {
    const lines = this.linesFor(target);
    if (!this.ruleSupport || !lines || this.exit || this.requested) return;
    // 단일 소스는 이전 명령 형식을 그대로 쓰고, 연결한 프로그램은 소스 번호를 붙인다.
    const at = this.sources.length ? target.slice(7) + ":" : "";
    const current = new Set(list.map(b => b.id));
    for (const b of previous) {
      if (b.bound !== undefined && !current.has(b.id)) this.write("delbp " + b.id);
    }
    for (const b of list) {
      if ((b.condition || b.hit) && b.bound === undefined && !b.problem && lines.has(b.line)) {
        b.bound = "pending";
        this.write(`bp ${b.id} ${at}${b.line}\th${b.hit}\tc${b.condition}`);
      }
    }
  }

  panicState() {
    const result = { id: this.panicId ||= ++this.breakpointIds, verified: false };
    if (this.noDebug) result.message = t("Running without debugging.");
    else if (!this.lines) result.message = t("Preparing program...");
    else if (!this.panicSupport) {
      result.message = t(PANIC_UPGRADE);
      if (!this.panicWarned) {
        this.panicWarned = true;
        this.notify(t(PANIC_UPGRADE));
      }
    }
    else result.verified = true;
    return result;
  }

  command(word) {
    this.bridge = word === "go" ? "running" : "stacking";
    this.write(word);
  }

  write(word) {
    if (this.commands?.writable) this.commands.write(word + "\n");
    else this.broken(t("Salus debug channel closed unexpectedly."));
  }

  // 컴파일러 브리지의 준비와 편집기의 중단점 설정 완료를 모두 기다린다. 어느 쪽이 먼저 끝나도 첫 명령이 중단점을 앞질러 실행되지 않는다.
  maybeGo() {
    if (this.bridge === "ready" && this.configured) this.command("go");
  }

  resume(args, kind) {
    if (this.reload?.sent) fail(t("Applying function bodies..."));
    const { site, frames, end, resumable, errors } = this.stopped(args.threadId);
    // 끝난 자리에서는 go를 보내지 않는다. 멈춘 상태와 참조를 그대로 둔다. resumeAfterEnd를 켰고 처리계가 이어 갈 수 있다고
    // 알렸으면 실제 실행으로 넘어감을 알리고 resume을 보낸 뒤, resumed를 받으면 이 요청대로 go를 보낸다.
    if (end && !this.resumeAfterEnd) fail(t(END_REFUSED));
    if (end && !resumable) fail(t(RESUME_UPGRADE));
    this.stop = null;
    // 같은 식의 두 번째 호출은 첫 호출이 반환된 뒤 같은 깊이를 재사용할 수 있다.
    // 원래 호출과 그 실제 호출자만 step-over 목적지가 된다.
    const targets = kind === "out" ? frames.slice(1) : frames;
    this.plan = kind && { kind, task: site.task, frames: new Set(targets.map(frame => frame.nativeId)) };
    if (!end) return this.command("go");
    this.notify(t(RESUMED), "console");
    if (errors) {
      const where = this.sources.length ? t("{0}line {1}", `${this.sourceLabel(this.sources[site.source])} `, site.line) : t("line {0}", site.line);
      this.notify(t("Could not evaluate breakpoint condition at {0}; skipped this hit.", where));
    }
    this.bridge = "resuming";
    this.write("resume");
  }

  stopped(threadId) {
    if (threadId !== THREAD) fail(t(UNKNOWN_THREAD));
    if (!this.stop) fail(t(NOT_STOPPED));
    return this.stop;
  }

  frameById(id) {
    const frame = this.stop?.frames.find(candidate => candidate.id === id);
    if (!frame) fail(t(STALE));
    return frame;
  }

  describe(breakpoint, target) {
    const result = { id: breakpoint.id, verified: false };
    if (Number.isSafeInteger(breakpoint.clientLine)) result.line = breakpoint.clientLine;
    if (this.noDebug) result.message = t("Running without debugging.");
    else if (breakpoint.problem) result.message = breakpoint.problem;
    // ready 전에는 가져올 모듈을 아직 모르므로 시작 소스가 아닌 파일도 준비 중으로 답하고 ready에서 다시 알린다.
    else if (!this.lines) result.message = t("Preparing program...");
    else if (!this.linesFor(target)) result.message = t("File is not part of this debug session.");
    else if (!this.linesFor(target).has(breakpoint.line)) result.message = t(ruleProblems.line);
    else if ((breakpoint.condition || breakpoint.hit) && !this.ruleSupport) result.message = t("Update Salus to a version that supports conditional breakpoints.");
    else if ((breakpoint.condition || breakpoint.hit) && breakpoint.bound !== "") {
      result.message = ruleProblems[breakpoint.bound] ? t(ruleProblems[breakpoint.bound]) : t("Checking condition in runtime...");
    } else result.verified = true;
    return result;
  }

  // 연결한 소스는 디스크가 그 프레임의 판과 같으면 원본 경로로, 바뀌었거나 없어졌거나 경로를 문자열로 옮길 수 없으면
  // 그 판의 원문 참조로 연다. 판 1의 참조 번호는 이전처럼 소스 번호 + 1이고, 판 R은 (R - 1) × 소스 수 + 번호 + 1이다.
  linkedSource(source, fresh, revision) {
    if (source.file && fresh.get(revision + ":" + source.id)) return { name: source.name, path: source.file };
    const reference = (revision - 1) * this.sources.length + source.id + 1;
    this.publishedSources.add(reference);
    // 원문 저장소로 재생하는 세션의 원문은 디스크가 아니라 기록한 그 판의 바이트다.
    const label = this.sourcesFrom && revision <= (this.resumedRevision ?? Infinity) ? t(" (recorded revision {0})", revision)
      : revision === 1 ? t(" (at debug start)") : t(" (revision {0})", revision);
    const result = { name: source.name + label, sourceReference: reference };
    if (source.file) result.path = source.file;
    return result;
  }

  // 참조 번호가 가리키는 (판, 소스)다. 스택 응답에서 공개한 번호만 받는다.
  referenced(reference) {
    if (!this.publishedSources.has(reference)) return undefined;
    if (!this.sources.length) return this.snapshots.get(reference);
    const count = this.sources.length;
    const table = this.tables.get(Math.floor((reference - 1) / count) + 1) || (reference <= count ? this.sources : undefined);
    return table?.[(reference - 1) % count];
  }

  // 프레임이 실행 중인 판이다. 협상하지 않은 연결 세션은 판 1뿐이다.
  frameRevision(frame) {
    return this.tables.has(frame.revision) ? frame.revision : 1;
  }

  frameSource(frame, fresh) {
    if (this.sources.length) {
      const revision = this.frameRevision(frame);
      return this.linkedSource((this.tables.get(revision) || this.sources)[frame.source], fresh, revision);
    }
    const name = path.basename(this.program);
    // 단일 소스 재생은 그 프레임의 판 해시가 지금 디스크 바이트와 같으면 원래 경로를, 다르면 보관한 그 판의 원문 참조를 쓴다.
    // 저장소에서 읽은 판, 디버그 시작 판, 이어 간 뒤 편집한 판을 구별한다.
    if (this.singleKept) {
      const kept = this.snapshots.get(frame.revision);
      if (!kept || fresh.get("program:" + kept.size) === kept.hash) return { name, path: this.program };
      this.publishedSources.add(frame.revision);
      const label = this.sourcesFrom && frame.revision <= (this.resumedRevision ?? Infinity)
        ? t(" (recorded revision {0})", frame.revision)
        : frame.revision === 1 ? t(" (at debug start)") : t(" (revision {0})", frame.revision);
      return { name: name + label, path: this.program, sourceReference: frame.revision };
    }
    if (this.snapshots.has(frame.revision) && (frame.revision !== this.revision || this.diskChanged)) {
      this.publishedSources.add(frame.revision);
      return { name: t("{0} (revision {1})", name, frame.revision), path: this.program, sourceReference: frame.revision };
    }
    return { name, path: this.program };
  }

  nativeLine(line) {
    const native = Number.isSafeInteger(line) ? line + (this.client.lines1 ? 0 : 1) : 0;
    return positive(native) ? native : 0;
  }

  clientLine(line) {
    return this.client.lines1 ? line : line - 1;
  }

  clientColumn(column) {
    return this.client.columns1 ? column : column - 1;
  }

  shutdown() {
    this.requested = true;
    this.stop = this.pending = null;
    if (this.runController) this.runController.abort();
    else if (this.child) this.stopChild(false);
    else {
      this.settleLaunch(t(CANCELLED));
      this.finish(); // 나중에 완료되는 실행도 start()에서 자식을 소유하고 중지한다.
    }
  }

  // SIGTERM 이후에도 프로세스가 살아 있으면 SIGKILL로 끝내고 실제 종료를 기다린다. 기록하는 세션(recordFile)은 먼저
  // 명령 채널(FD 3)만 닫는다. 처리계는 이 EOF를 사용자의 중지로 보고 관찰한 앞부분의 중단 기록을 게시한 뒤 끝난다.
  // 강제 종료(SIGKILL)된 처리계는 게시를 약속하지 않는다. 이어 간 세션을 새 기록으로 남기는 재생(resumeRecordFile)도 어댑터가
  // 이어 갔는지 알기 전일 수 있으므로 늘 같다. 처리계가 게시 여부를 정하고(이어 가지 않았으면 게시하지 않는다), 기다림은
  // GRACE까지이며 넘으면 강제 종료한다.
  stopChild(force) {
    if (!this.child || this.exit || (this.killTimer && !force)) return;
    const graceful = !force && (this.recordFile || this.resumeRecordFile) && this.commands?.writable;
    try {
      if (graceful) this.commands.end();
      else {
        this.commands?.destroy();
        this.child.kill(force ? "SIGKILL" : "SIGTERM");
      }
    } catch {
      // 이미 끝난 프로세스다.
    }
    clearTimeout(this.killTimer);
    if (!force) {
      this.killTimer = setTimeout(() => this.stopChild(true), GRACE);
      this.killTimer.unref?.();
    }
  }

  channelClosed() {
    if (this.channelGone || this.exit || this.requested) return;
    this.channelGone = true;
    // 실행 중에 닫혔다면 정상 종료일 수 있으니 잠시 기다린다. 대기 중인 자식은 스스로 닫을 수 없다.
    if (this.bridge === "running" || this.bridge === "starting") {
      this.exitTimer = setTimeout(() => this.broken(t("Salus debug channel closed, but process did not exit; terminated.")), GRACE);
      this.exitTimer.unref?.();
    } else {
      this.broken(t("Salus debug channel closed unexpectedly."));
    }
  }

  broken(message = t("Received invalid message on Salus debug channel; aborted debugging.")) {
    if (this.problem || this.exit) return;
    this.problem = message;
    this.stopChild(true);
  }

  exited(code, signal, failure) {
    if (this.exit) return;
    const resumePending = this.bridge === "resuming";
    this.exit = true;
    clearTimeout(this.killTimer);
    clearTimeout(this.exitTimer);
    this.commands?.destroy();
    this.events?.destroy();
    this.stop = this.pending = this.plan = null;
    this.buffer = "";
    this.bridge = "closed";
    if (this.disposed) return;
    const problem = failure || this.problem;
    const launching = Boolean(this.launchRequest);
    if (launching) {
      const liveIoBlocked = Boolean(this.stderrTail && (this.stderrTail.includes("binary I/O is unavailable in debugging") ||
        (this.stderrTail.includes('extern "C"') && this.stderrTail.includes("requires native compilation"))));
      this.settleLaunch(this.requested ? t(CANCELLED)
        : problem || (liveIoBlocked
          ? t('This program uses native live I/O or extern "C" FFI, which cannot run under the MIR debugger. Run it without debugging ("noDebug": true with "runMode": "native") or launch via Salus tasks.')
          : (this.resumeRecordFile && code === 2 && !signal ? t(RESUME_RECORD_EARLY)
            : earlyExit(code, signal, this.fingerprint, this.replayFile, this.recordFile, this.sourcesFrom,
              this.keepSources))));
    } else if (!this.requested) {
      // 이어 간 뒤의 종료 코드 2는 재생의 불일치가 아니라 새 기록을 게시하지 못한 것이다(이어 간 뒤에는 대조하지 않는다).
      const unsaved = this.resumeRecordFile && this.resumedRun && code === 2 && !problem && !signal;
      const resumeFailed = resumePending && this.resumeKeepSources && code === 2 && !problem && !signal;
      const replayed = this.replayFile && this.sources.length && !problem && !signal && !unsaved && !resumeFailed
        ? replayExit(code)
        : undefined;
      if (problem) this.notify(problem);
      else if (signal) this.notify(t("Salus program exited on signal {0}.", signal));
      else if (unsaved) { /* 아래에서 저장 결과로 알린다. */ }
      else if (resumeFailed) this.notify(t("Failed to resume live execution past recording end. Check terminal diagnostics."), "important");
      else if (replayed) this.notify(...replayed);
      else if (this.recordFile && code === 2) this.notify(t(UNSAVED));
      else if (code) this.notify(t("Salus program exited (code {0}).", code), "console");
    }
    if (!launching && this.resumeRecordFile) {
      // 게시 여부는 처리계의 실제 결과로 정한다. 이어 간 처리계는 게시하면 0(완주·중단)이나 1(기록한 패닉)로, 게시하지 못하면
      // 표준 오류에 이유를 쓰고 2로 끝난다. 신호가 응답보다 먼저 와도 resume을 보냈으면 게시했을 수 있다.
      let notice = t(RESUMED_NOT_RECORDED);
      if (signal && (resumePending || this.resumedRun)) notice = t(RESUMED_UNCONFIRMED);
      else if (this.resumedRun) notice = code === 0 || code === 1 ? t(RESUMED_SAVED) : t(RESUMED_UNSAVED);
      this.notify(notice, "console");
    }
    if (this.lines && !this.ended) this.event("exited", { exitCode: exitCode(code, signal) });
    this.finish();
  }

  finish() {
    if (this.ended) return;
    this.ended = true;
    if (this.reload) this.respond(this.reload.request, new RequestError(t("Debug session ended before apply completed.")));
    this.reload = null;
    this.event("terminated");
  }
}

// 각 처리기는 응답 본문을 돌려주거나 RequestError를 던진다. launch만 응답을 미룬다.
const requests = {
  initialize(args) {
    if (this.client) fail(t("Session already initialized."));
    this.client = { lines1: args.linesStartAt1 !== false, columns1: args.columnsStartAt1 !== false, invalidated: args.supportsInvalidatedEvent === true };
    this.event("initialized");
    return { supportsConfigurationDoneRequest: true, supportsEvaluateForHovers: true, supportsTerminateRequest: true,
      supportsConditionalBreakpoints: true, supportsHitConditionalBreakpoints: true, supportsExceptionInfoRequest: true,
      supportsDataBreakpoints: true,
      exceptionBreakpointFilters: [{ filter: "panic", label: t("Runtime Panic"), default: false }] };
  },

  launch(args, request) {
    if (this.program !== null) fail(t("Session already launched a program."));
    if (this.requested || this.ended) fail(t("Debug session already ended."));
    if (typeof args.program !== "string" || !path.isAbsolute(args.program)) {
      fail(t("Specify an absolute path to the Salus source file in launch `program`."));
    }
    // 여러 판 기록을 재생할 판별 원문 저장소의 절대 경로다(replay --sources-from). replayFile과 함께만 쓴다.
    if (args.sourcesFrom !== undefined && (typeof args.sourcesFrom !== "string" || !path.isAbsolute(args.sourcesFrom) ||
        typeof args.replayFile !== "string")) {
      fail(t("Specify an absolute directory path in sourcesFrom when using replayFile."));
    }
    // 이어 간 세션을 남길 새 기록의 절대 경로다(replay --debug --record). replayFile·resumeAfterEnd(true)와 함께만 쓴다.
    if (args.resumeRecordFile !== undefined && (typeof args.resumeRecordFile !== "string" ||
        !path.isAbsolute(args.resumeRecordFile) || typeof args.replayFile !== "string" || args.resumeAfterEnd !== true)) {
      fail(t("Specify an absolute file path in resumeRecordFile with replayFile and resumeAfterEnd(true)."));
    }
    if (args.resumeKeepSources !== undefined && (typeof args.resumeKeepSources !== "string" ||
        !path.isAbsolute(args.resumeKeepSources) || !args.resumeRecordFile))
      fail(t("Specify an absolute directory path in resumeKeepSources with resumeRecordFile."));
    const showStrings = args.showStrings === true;
    if (showStrings && args.recordFile) fail(t("Cannot combine showStrings with recordFile."));
    this.program = args.program;
    this.fingerprint = args.scheduleFingerprint;
    this.schedulePath = args.schedulePath;
    this.replayFile = args.replayFile;
    this.recordFile = args.recordFile;
    this.sourcesFrom = args.sourcesFrom;
    this.requireSourceAuth = args.requireSourceAuth === true;
    this.keepSources = args.keepSources;
    // 중단 기록의 끝난 자리에서 계속·단계 실행을 실제 실행으로 이어 간다(replayFile과 함께만 뜻이 있다).
    this.resumeAfterEnd = args.resumeAfterEnd === true && typeof args.replayFile === "string";
    this.resumeRecordFile = args.resumeRecordFile;
    this.resumeKeepSources = args.resumeKeepSources;
    this.programKey = this.requestKey(args.program);
    this.showStrings = showStrings;
    this.noDebug = args.noDebug === true;
    this.stopOnPanic = args.stopOnPanic === true && !this.noDebug;
    if (!this.noDebug && !args.replayFile && ["ast", "native"].includes(args.runMode)) {
      this.notify(t('runMode \'{0}\' only applies when "noDebug": true; starting MIR debugger instead.', args.runMode), "console");
    }
    if (args.stopOnEntry === true && !this.noDebug && !this.plan) this.plan = { kind: "entry" };
    this.launchRequest = request;
    if (this.noDebug) this.startRun(args);
    else this.start(args);
    return DEFER;
  },

  // 파일마다 목록을 통째로 바꾼다. 준비를 마친 뒤에는 요청 경로를 목적지로 바꿔 그 파일의 한 목록과 비교하므로, 같은
  // 파일의 다른 경로로 보내도 바뀌지 않은 규칙의 id와 적중 횟수가 남는다. ready 전에는 경로별 마지막 요청을 순서와 함께
  // 보관해 미확인으로 답하고, ready에서 목적지로 옮긴 뒤 breakpoint 이벤트로 갱신한다.
  setBreakpoints(args) {
    const file = args.source?.path;
    const key = typeof file === "string" && path.isAbsolute(file) ? this.requestKey(file) : undefined;
    const specs = Array.isArray(args.breakpoints) ? args.breakpoints
      : Array.isArray(args.lines) ? args.lines.map(line => ({ line })) : [];
    if (positive(args.source?.sourceReference)) {
      // 원문 저장소로 재생하는 세션에서 판 2 이후의 참조는 기록한 리비전의 원문이다. 판 1과 그 밖의 세션은 이전 문구 그대로다.
      // 판 1의 참조는 디버그를 시작할 때 읽은(보관한) 원문, 판 2 이후는 기록한 리비전의 원문이다(단일·연결 같다).
      const revision = this.sources.length ? Math.floor((args.source.sourceReference - 1) / this.sources.length) + 1
        : args.source.sourceReference;
      const recorded = this.sourcesFrom && revision > 1 && revision <= (this.resumedRevision ?? Infinity);
      return {breakpoints: specs.map(spec => ({verified: false, line: spec?.line,
        message: recorded ? t(RECORDED_BREAKPOINT) : this.sources.length || this.singleKept ? t(SNAPSHOT_BREAKPOINT)
          : t("You can step through earlier revisions, but new breakpoints must be placed on the current source.")}))};
    }
    const target = key !== undefined && this.lines ? this.destination(key) : undefined;
    const previous = (target !== undefined ? this.breakpoints.get(target) : this.early.get(key)) || [];
    const unused = [...previous];
    const list = specs.map(spec => {
      const line = this.nativeLine(spec?.line);
      const fields = ruleFields(spec || {});
      const problem = !key ? t("Cannot set breakpoints on a source without a file path.")
        : !line ? t("Invalid line number.")
        : spec?.logMessage !== undefined ? t("Logpoints are not supported.")
        : fields.problem;
      const { condition, hit } = fields;
      const index = unused.findIndex(b => b.clientLine === spec?.line &&
        b.condition === condition && b.hit === hit && b.problem === problem);
      if (index >= 0) return unused.splice(index, 1)[0];
      return { id: ++this.breakpointIds, line, clientLine: spec?.line, condition, hit, problem };
    });
    if (target !== undefined) {
      if (list.length) this.breakpoints.set(target, list);
      else this.breakpoints.delete(target);
    } else if (key !== undefined) {
      // 빈 목록(비우기)도 남겨 ready에서 같은 파일의 앞선 요청을 지우게 한다. 다시 넣어 마지막 요청 순서로 옮긴다.
      this.early.delete(key);
      this.early.set(key, list);
    }
    this.syncRules(target, previous, list);
    return { breakpoints: list.map(breakpoint => this.describe(breakpoint, target)) };
  },

  // filters 순서대로 확인 상태를 돌려준다. ready 전이면 ready에서 breakpoint 이벤트로 갱신한다.
  setExceptionBreakpoints(args) {
    const filters = Array.isArray(args.filters) ? args.filters : [];
    this.panicFilter = filters.includes("panic");
    const breakpoints = filters.map(filter => filter === "panic" ? this.panicState()
      : { verified: false, message: t("Unsupported exception filter.") });
    return { breakpoints };
  },

  dataBreakpointInfo(args) {
    if (!this.dataSupport || !this.stop)
      return {dataId: null, description: t("Pause execution in a Salus binary that supports data breakpoints.")};
    const frame = args.variablesReference !== undefined && args.variablesReference !== 0
      ? this.stop.frames.find(f => f.ref === args.variablesReference)
      : args.frameId === undefined ? this.stop.frames[0] : this.stop.frames.find(f => f.id === args.frameId);
    const local = frame?.locals.find(candidate => candidate.name === args.name);
    if (!local?.atomic || args.asAddress || args.bytes !== undefined)
      return {dataId: null, description: t("Select an AtomicI32 variable available in this frame.")};
    const dataId = this.dataSession + ":" + local.atomic;
    // 작성자가 멈춘 동안 구독한다. 이전에 선택한 셀을 다시 활성화해도
    // 프로그램이 입력을 기다리는 중이면 다음 쓰기를 여전히 잡는다.
    if (!this.issuedData.has(dataId)) this.write("watch " + local.atomic);
    this.issuedData.set(dataId, local.atomic);
    return {dataId, description: local.name + " (AtomicI32)", accessTypes: ["write"], canPersist: false};
  },

  setDataBreakpoints(args) {
    const next = new Map();
    const breakpoints = (args.breakpoints || []).map(spec => {
      const cell = this.issuedData.get(spec?.dataId);
      if (!cell || !this.dataSupport || this.exit || this.requested)
        return {verified: false, message: t("Re-select the AtomicI32 variable from this session.")};
      if ((spec.accessType !== undefined && spec.accessType !== "write") || spec.condition || spec.hitCondition)
        return {verified: false, message: t("AtomicI32 data breakpoints trigger on value-changing writes; use line breakpoints for conditions or hit counts.")};
      const id = next.get(cell) || this.dataWatches.get(cell) || ++this.breakpointIds;
      next.set(cell, id);
      return {id, verified: true};
    });
    this.dataWatches = next;
    return {breakpoints};
  },

  exceptionInfo(args) {
    const { exception } = this.stopped(args.threadId);
    if (!exception) fail(t("Current stop is not a runtime panic."));
    return { exceptionId: "E_RUNTIME", description: panicText(exception), breakMode: "always" };
  },

  configurationDone() {
    if (this.configured) fail(t("Configuration already completed."));
    this.configured = true;
    this.maybeGo();
  },

  // DAP의 실행 스레드와 협력 스케줄러의 태스크는 다른 단위다. 멈춘 태스크 번호를 스레드 이름에 표시해 현재 문맥을 알린다.
  threads() {
    return { threads: [{ id: THREAD, name: this.stop ? t("Salus Task {0}", this.stop.site.task) : "Salus" }] };
  },

  "salus/reload"(args, request) {
    if (this.sources.length && !this.ended && !this.requested && !this.noDebug) {
      // 원문 저장소로 재생하는 세션은 판을 협상했어도 기록한 판만 적용하므로 이전 읽기 전용 재생과 같이 보내지 않고 거부한다.
      if (!this.linkedReload || (this.replayFile && this.resumedRevision === undefined)) {
        fail(t(this.replayFile ? reloadErrors["replay-linked"] : this.recordFile ? reloadErrors["record-linked"]
          : this.fingerprint || this.schedulePath ? reloadErrors.replay : reloadErrors.linked));
      }
      if (this.reload) fail(t("Already waiting for function body reload."));
      // 현재 판의 파일마다 저장된 바이트를 한 번 읽는다. 컴파일러가 읽은 후보가 이 바이트와 다르면 stale이다.
      const files = this.sources.map(source => {
        return source.read !== undefined ? regularBytes(source.read) : undefined;
      });
      this.reload = { request, source: { hash: linkedDigest(files) }, files, sent: false };
      if (this.stop || this.bridge === "ready") this.beginReload();
      return DEFER;
    }
    if (!this.reloadSupport || this.ended || this.requested || this.noDebug)
      fail(t("Requires a regular Salus MIR debug session and a compiler with hot reload support."));
    if (this.reload) fail(t("Already waiting for function body reload."));
    let source;
    try { source = snapshot(this.program); } catch { fail(t(reloadErrors.unreadable)); }
    this.reload = { request, source, sent: false };
    if (this.stop || this.bridge === "ready") this.beginReload();
    return DEFER;
  },

  // 스택에서 알린 참조만 연다. 내용은 실행한 원문(디버그 시작 때 확인한 바이트)뿐이며 경로를 받아 읽지 않는다.
  source(args) {
    const reference = args.sourceReference;
    const source = this.referenced(reference);
    if (!source) fail(t("Cannot find source revision in this session."));
    return {content: source.content, mimeType: "text/x-salus"};
  },

  stackTrace(args) {
    const { frames } = this.stopped(args.threadId);
    // 저장은 다시 불러오기와 경합하거나, 저장 시 다시 불러오기가 꺼진 상태에서 일어날 수 있다.
    if (this.reloadSupport) {
      try {
        const current = this.snapshots.get(this.revision);
        const bytes = regularBytes(this.program, current.size);
        this.diskChanged = !bytes || sourceHash(bytes) !== current.hash;
      } catch { this.diskChanged = true; }
    }
    // 연결한 소스는 이 응답의 프레임이 가리키는 파일만 한 번씩 읽어, 각 프레임의 판이 가진 해시와 비교한다.
    const fresh = new Map();
    const disk = new Map();
    // 단일 소스 재생은 이 응답의 프레임이 가리키는 판의 크기마다 원래 경로를 한 번 읽어 그 해시를 둔다. 크기가 다른 파일은
    // 읽지 않는다(다르다고 본다). 읽지 못하면 없음이다.
    if (this.singleKept) {
      for (const frame of frames) {
        const kept = this.snapshots.get(frame.revision);
        if (!kept || fresh.has("program:" + kept.size)) continue;
        const bytes = regularBytes(this.program, kept.size);
        fresh.set("program:" + kept.size, bytes && sourceHash(bytes));
      }
    }
    for (const frame of frames) {
      const revision = this.frameRevision(frame);
      const source = (this.tables.get(revision) || this.sources)[frame.source];
      const key = revision + ":" + frame.source;
      if (!source || fresh.has(key)) continue;
      // 그 판의 크기와 같은 정규 파일만 읽어 해시를 본다. 다른 크기·특수 파일·읽을 수 없는 경로는 그 판과 다르므로 그 판의
      // 원문 참조로 연다. 판의 원문은 이미 메모리에 있다. 같은 파일·크기는 이 응답에서 한 번만 읽는다.
      const probe = source.id + ":" + source.size;
      if (!disk.has(probe)) {
        const bytes = source.file ? regularBytes(source.file, source.size) : undefined;
        disk.set(probe, bytes && sourceHash(bytes));
      }
      fresh.set(key, !!source.file && disk.get(probe) === source.hash);
    }
    const start = Number.isSafeInteger(args.startFrame) && args.startFrame > 0 ? args.startFrame : 0;
    const end = Number.isSafeInteger(args.levels) && args.levels > 0 ? start + args.levels : frames.length;
    return {
      totalFrames: frames.length,
      stackFrames: frames.slice(start, end).map(frame => ({
        id: frame.id, name: frame.name,
        source: this.frameSource(frame, fresh),
        line: this.clientLine(frame.line), column: this.clientColumn(frame.column)
      }))
    };
  },

  scopes(args) {
    const frame = this.frameById(args.frameId);
    return { scopes: [{ name: t("Locals"), presentationHint: "locals", variablesReference: frame.ref, expensive: false }] };
  },

  variables(args) {
    const frame = this.stop?.frames.find(candidate => candidate.ref === args.variablesReference);
    const vars = frame ? frame.variables : this.stop?.variables?.get(args.variablesReference);
    if (!vars) fail(t(STALE));
    return { variables: vars.map(({ atomic: _atomic, ...rest }) => rest) };
  },

  // 마우스 올리기와 조사식은 현재 프레임에 보이는 지역 변수 이름만 받는다. 식은 평가하지 않는다.
  evaluate(args) {
    if (!this.stop) fail(t(NOT_STOPPED));
    const name = typeof args.expression === "string" ? args.expression.trim() : "";
    if (!identifier.test(name)) fail(t("Expressions are not evaluated; enter only a local variable name in the current frame."));
    const frame = args.frameId === undefined ? this.stop.frames[0] : this.frameById(args.frameId);
    const local = frame.variables.find(candidate => candidate.name === name);
    if (!local) fail(t("Local variable not found in current frame."));
    return { result: local.value, type: local.type, variablesReference: local.variablesReference || 0 };
  },

  continue(args) {
    this.resume(args, null);
    return { allThreadsContinued: true };
  },

  next(args) {
    this.resume(args, "next");
  },

  stepIn(args) {
    this.resume(args, "in");
  },

  stepOut(args) {
    this.resume(args, "out");
  },

  pause(args) {
    if (args.threadId !== THREAD) fail(t(UNKNOWN_THREAD));
    if (this.noDebug) fail(t("Cannot pause while running without debugging."));
    if (!this.stop && !this.pending && !this.exit) this.plan = { kind: "pause" };
  },

  terminate() {
    this.shutdown();
  },

  disconnect() {
    this.shutdown();
  }
};

module.exports = { SalusDebugSession, participates };
