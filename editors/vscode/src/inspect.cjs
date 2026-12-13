const { execFile } = require("node:child_process");

// 컴파일러는 저장되지 않은 버퍼를 stdin으로 받아 메타데이터만 반환한다.
// 호환되지 않거나 사용자가 설정한 실행 파일의 stdout/stderr를 UI에 절대 전달하지 않는다.
// 편집 버퍼를 표준 입력으로 넘겨 심볼과 사용 위치를 얻는다. 컴파일러는 같은 내용의 디스크 파일이 없어도 검사할 수 있다.
function inspectSource(executable, source, signal, { name, manifest, onLegacy } = {}) {
  return new Promise((resolve, reject) => {
    const options = { encoding: "utf8", signal, timeout: 15000, killSignal: "SIGKILL",
      maxBuffer: 64 * 1024 * 1024, windowsHide: true };
    const args = ["inspect", ...(name && manifest ? ["--project", manifest] : []), "--stdin", ...(name ? [name] : [])];
    const child = execFile(executable, args, options, (error, stdout, stderr) => {
      if (!error) {
        try {
          const data = JSON.parse(stdout);
          if (data.version === 1 && Array.isArray(data.symbols) && Array.isArray(data.occurrences))
            return resolve(data);
        } catch { /* 아래에서 고정된 오류를 보고한다. */ }
      }
      // 이름 붙은 표준 입력을 모르는 이전 CLI의 정확한 인수 오류만 익명 검사로 다시 묻는다.
      if (name && error?.code === 2 && !error.signal && !signal?.aborted && stdout === "" &&
          /^salus: expected inspect FILE or inspect --stdin\r?\nusage: salus check /.test(stderr)) {
        onLegacy?.();
        return resolve(inspectSource(executable, source, signal));
      }
      reject(new Error("Salus document inspection failed"));
    });
    child.stdin.on("error", error => {
      if (error.code !== "EPIPE" && error.code !== "ERR_STREAM_DESTROYED") child.kill("SIGKILL");
    });
    child.stdin.end(source, "utf8");
  });
}

module.exports = { inspectSource };
