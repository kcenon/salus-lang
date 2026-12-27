const { spawn } = require("node:child_process");
const fs = require("node:fs/promises");
const os = require("node:os");
const path = require("node:path");
const { t } = require("./i18n.cjs");

const badReport = () => t("Failed to read Salus test report. Check the configured compiler and extension version.");
const identifier = /^[A-Za-z_][A-Za-z_0-9]*$/;
function position(d) {
  return d && Number.isSafeInteger(d.line) && d.line > 0 && Number.isSafeInteger(d.column) && d.column > 0;
}
function issue(d) {
  return position(d) && /^E_[A-Z0-9_]+$/.test(d.code) && typeof d.message === "string" && d.message.length < 16384 &&
    (d.origin === undefined || (position(d.origin) && typeof d.origin.file === "string" && path.isAbsolute(d.origin.file)));
}
// 시험 파일이 가져온 로컬 모듈의 오류는 그 모듈의 절대 경로로 온다.
function reportedFile(d, file) {
  return d.file === file || (typeof d.file === "string" && path.isAbsolute(d.file));
}

const ENGINE_NAMES = new Set(["ast", "mir", "native"]);
function allowedEngines(requested) {
  return requested === "both" ? ENGINE_NAMES : new Set([requested]);
}
function validEnginesLabel(label, allowed) {
  if (typeof label !== "string") return false;
  if (label === "none") return true;
  if (label === "both") return allowed.size === 3;
  return label.split(";").every(group => group.length > 0 && group.split(",").every(e => allowed.has(e)));
}

// 프로세스 종료 코드와 보고서의 사례·오류를 함께 검사한다. 형식이 깨진 JSON이나 중단된 실행을 테스트 통과로 표시하지 않게 한다.
function readReport(bytes, status, file, names, engines, verifies, testId) {
  try {
    const report = JSON.parse(bytes);
    const allowed = allowedEngines(engines);
    if (report.salusTests !== 1 || !validEnginesLabel(report.engines, allowed) || !Array.isArray(report.cases) ||
        !Array.isArray(report.errors) || !report.errors.every(d => reportedFile(d, file) && issue(d))) throw new Error();
    if (report.engine_sets !== undefined && (!Array.isArray(report.engine_sets) ||
        !report.engine_sets.every(s => typeof s === "string"))) throw new Error();
    if (report.without_ast !== undefined && (!Number.isSafeInteger(report.without_ast) || report.without_ast < 0))
      throw new Error();
    const seen = new Set();
    for (const t of report.cases) {
      const validCaseEngines = t.engines === undefined || (Array.isArray(t.engines) &&
        t.engines.every(e => allowed.has(e)) && (t.status !== "unsupported" || t.engines.length === 0));
      const validStatus = (t.status === "passed" && !t.failure) ||
        (t.status === "failed" && issue(t.failure)) ||
        (t.status === "unsupported" && !t.failure && (t.reason === undefined || typeof t.reason === "string"));
      if (t.file !== file || !identifier.test(t.name) || !names.has(t.name) || seen.has(t.name) ||
          (verifies && (!Array.isArray(t.verifies) || !t.verifies.includes(verifies))) ||
          (testId && t.test_id !== testId) || !validCaseEngines || !validStatus) throw new Error();
      seen.add(t.name);
    }
    const hasPassed = report.cases.some(t => t.status === "passed");
    const hasFailed = report.cases.some(t => t.status === "failed");
    const hasUnsupported = report.cases.some(t => t.status === "unsupported");
    const exit = report.errors.some(d => d.code === "E_TEST_TOOL" || d.code === "E_TEST_INPUT") ? 2 :
      report.errors.length || hasFailed || (!hasPassed && hasUnsupported) ? 1 : 0;
    if (status !== exit || (!report.errors.length && seen.size !== names.size)) throw new Error();
    return report;
  } catch { throw new Error(badReport()); }
}

// 이전 컴파일러가 모르는 옵션을 거부할 때의 문구다. 이때만 --project 없이 다시 실행한다.
const unknownOption = /^salus test: invalid test option or extra path/m;

// 선택한 테스트와 입력을 컴파일러에 전달한다. 취소 시 네이티브 빌드를 포함한 자식 작업의 수명을 함께 관리한다.
// project(.salproj)를 주면 file이 속한 프로젝트의 entry 디렉터리를 모듈 뿌리로 쓴다. 실행 범위는 file과
// names 그대로이며 프로젝트의 다른 checks 소스는 실행하지 않는다.
async function runSuite(executable, file, names, engines, clang, signal, inputFile, verifies, project, testId) {
  const dir = await fs.mkdtemp(path.join(os.tmpdir(), "salus-test-"));
  try {
    if (signal.aborted) throw new Error(t("Test run cancelled."));
    const args = ["test", "--json", "--engines=" + engines];
    if (inputFile) args.push("--input", inputFile);
    if (verifies) args.push("--verifies", verifies);
    if (testId) args.push("--test-id", testId);
    for (const name of names) args.push("--filter", name);
    if (project) args.push("--project", project);
    args.push(file);
    const env = { ...process.env, TMPDIR: dir, TMP: dir, TEMP: dir };
    if (clang) env.SALUS_CLANGXX = clang;
    return await new Promise((resolve, reject) => {
      const group = process.platform !== "win32";
      const child = spawn(executable, args, { env, cwd: path.dirname(file), detached: group,
        windowsHide: true, stdio: ["ignore", "pipe", "pipe"] });
      const stop = () => {
        if (!child.pid) return;
        try { group ? process.kill(-child.pid, "SIGKILL") : child.kill("SIGKILL"); }
        catch (e) { if (e.code !== "ESRCH") reject(e); }
      };
      signal.addEventListener("abort", stop, { once: true });
      const chunks = [];
      let size = 0;
      child.stdout.on("data", chunk => {
        size += chunk.length;
        if (size > 32 * 1024 * 1024) stop();
        else chunks.push(chunk);
      });
      // stderr는 옵션 거부를 알아보는 데만 쓰며 앞부분만 보관한다. 프로그램 출력은 보고서에 옮기지 않는다.
      let stderr = "";
      child.stderr.on("data", chunk => { if (stderr.length < 4096) stderr += chunk.toString("utf8"); });
      child.on("error", () => reject(new Error(t("Cannot launch Salus test runner."))));
      child.on("close", status => {
        signal.removeEventListener("abort", stop);
        try {
          if (signal.aborted) throw new Error(t("Test run cancelled."));
          if (size > 32 * 1024 * 1024) throw new Error(badReport());
          // --project를 모르는 이전 컴파일러는 보고서 없이 사용법 오류로 끝난다. 그 컴파일러는 로컬 모듈도 모르므로
          // 프로젝트 문맥 없이 같은 파일·이름만 다시 실행한다. 새 컴파일러의 소속 거부 등은 그대로 오류다.
          if (project && status === 2 && size === 0 && unknownOption.test(stderr)) {
            return resolve(runSuite(executable, file, names, engines, clang, signal, inputFile, verifies, undefined, testId));
          }
          resolve(readReport(Buffer.concat(chunks).toString("utf8"), status, file, new Set(names), engines, verifies, testId));
        } catch (error) { reject(error); }
      });
    });
  } finally {
    await fs.rm(dir, { recursive: true, force: true });
  }
}

module.exports = { runSuite };
