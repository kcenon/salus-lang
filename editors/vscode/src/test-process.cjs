const { spawn } = require("node:child_process");
const fs = require("node:fs/promises");
const os = require("node:os");
const path = require("node:path");

const badReport = "Salus 테스트 결과를 읽지 못했습니다. 설정된 컴파일러와 확장 버전을 확인하세요.";
const identifier = /^[A-Za-z_][A-Za-z_0-9]*$/;
function issue(d) {
  return d && Number.isSafeInteger(d.line) && d.line > 0 && Number.isSafeInteger(d.column) && d.column > 0 &&
    /^E_[A-Z0-9_]+$/.test(d.code) && typeof d.message === "string" && d.message.length < 16384;
}

// 프로세스 종료 코드와 보고서의 사례·오류를 함께 검사한다. 형식이 깨진 JSON이나 중단된 실행을 테스트 통과로 표시하지 않게 한다.
function readReport(bytes, status, file, names, engines, verifies) {
  try {
    const report = JSON.parse(bytes);
    if (report.salusTests !== 1 || report.engines !== engines || !Array.isArray(report.cases) || !Array.isArray(report.errors) ||
        !report.errors.every(d => d.file === file && issue(d))) throw new Error();
    const seen = new Set();
    for (const t of report.cases) {
      if (t.file !== file || !identifier.test(t.name) || !names.has(t.name) || seen.has(t.name) ||
          (verifies && (!Array.isArray(t.verifies) || !t.verifies.includes(verifies))) ||
          !(t.status === "passed" && !t.failure || t.status === "failed" && issue(t.failure))) throw new Error();
      seen.add(t.name);
    }
    const exit = report.errors.some(d => d.code === "E_TEST_TOOL" || d.code === "E_TEST_INPUT") ? 2 :
      report.errors.length || report.cases.some(t => t.status === "failed") ? 1 : 0;
    if (status !== exit || (!report.errors.length && seen.size !== names.size)) throw new Error();
    return report;
  } catch { throw new Error(badReport); }
}

// 선택한 테스트와 입력을 컴파일러에 전달한다. 취소 시 네이티브 빌드를 포함한 자식 작업의 수명을 함께 관리한다.
async function runSuite(executable, file, names, engines, clang, signal, inputFile, verifies) {
  const dir = await fs.mkdtemp(path.join(os.tmpdir(), "salus-test-"));
  try {
    if (signal.aborted) throw new Error("테스트를 취소했습니다.");
    const args = ["test", "--json", "--engines=" + engines];
    if (inputFile) args.push("--input", inputFile);
    if (verifies) args.push("--verifies", verifies);
    for (const name of names) args.push("--filter", name);
    args.push(file);
    const env = { ...process.env, TMPDIR: dir, TMP: dir, TEMP: dir };
    if (clang) env.SALUS_CLANGXX = clang;
    return await new Promise((resolve, reject) => {
      const group = process.platform !== "win32";
      const child = spawn(executable, args, { env, cwd: path.dirname(file), detached: group,
        windowsHide: true, stdio: ["ignore", "pipe", "ignore"] });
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
      child.on("error", () => reject(new Error("Salus 테스트 실행 파일을 시작할 수 없습니다.")));
      child.on("close", status => {
        signal.removeEventListener("abort", stop);
        try {
          if (signal.aborted) throw new Error("테스트를 취소했습니다.");
          if (size > 32 * 1024 * 1024) throw new Error(badReport);
          resolve(readReport(Buffer.concat(chunks).toString("utf8"), status, file, new Set(names), engines, verifies));
        } catch (error) { reject(error); }
      });
    });
  } finally {
    await fs.rm(dir, { recursive: true, force: true });
  }
}

module.exports = { runSuite };
