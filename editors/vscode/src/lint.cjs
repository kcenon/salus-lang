const { execFile } = require("node:child_process");

const diagnosticLine = /^editor\.sal(?:proj)?:(\d+):(\d+): \[(E_[A-Z0-9_]+)\] (\S.*)$/;

function parseDiagnostics(stderr) {
  const findings = [];
  for (const line of stderr.replace(/\r?\n$/, "").split(/\r?\n/)) {
    const match = diagnosticLine.exec(line);
    if (!match) return undefined;
    const row = Number(match[1]);
    const column = Number(match[2]);
    if (!Number.isSafeInteger(row) || row < 1 || !Number.isSafeInteger(column) || column < 1) {
      return undefined;
    }
    findings.push({ line: row, column, code: match[3], message: match[4] });
  }
  return findings;
}

function toolError(error, stderr, requireMain) {
  if (error?.name === "AbortError") return new Error("검사가 취소되었습니다.");
  if (error?.code === "ENOENT" || error?.code === "EACCES") {
    return new Error("Salus 검사기를 실행할 수 없습니다. salus.compilerPath와 실행 권한을 확인하세요.");
  }
  if (error?.code === "ERR_CHILD_PROCESS_STDIO_MAXBUFFER") return new Error("Salus 검사기의 출력 한도를 초과했습니다.");
  if (error?.killed) return new Error("Salus 검사가 제한 시간 10초를 초과했습니다.");
  if (error?.signal) return new Error("Salus 검사기가 비정상 종료했습니다.");
  if (error?.code === 2 && stderr.includes("usage: salus check FILE")) {
    if (!requireMain) return new Error("라이브러리 검사에는 Salus 0.11 이상이 필요합니다. salus.compilerPath를 확인하세요.");
    return new Error("표준 입력 검사를 지원하는 Salus 컴파일러가 필요합니다. 저장소에서 make -C compiler/prototype을 실행하세요.");
  }
  return new Error("Salus 검사기가 올바른 진단을 반환하지 않았습니다. salus.compilerPath를 확인하세요.");
}

// .sal은 타입 검사로, .salproj는 선언 파서로 보낸다. 파일을 저장하지 않은 상태에서도 편집 버퍼를 표준 입력에서 읽는다.
function checkSource(executable, source, signal, requireMain = true, maxErrors = 50, project = false) {
  return new Promise((resolve, reject) => {
    if (signal?.aborted) return reject(new Error("검사가 취소되었습니다."));
    if (!Number.isInteger(maxErrors) || maxErrors < 1 || maxErrors > 0xffffffff)
      return reject(new Error("salus.lint.maxErrors에 1 이상 4294967295 이하의 정수를 지정하세요."));
    const options = { encoding: "utf8", signal, timeout: 10000, killSignal: "SIGKILL",
      maxBuffer: Math.max(64, Math.min(maxErrors, 16384)) * 1024, windowsHide: true };
    const args = project ? ["project", "--check"] : ["check", ...(requireMain ? [] : ["--library"])];
    if (!project && maxErrors > 1) args.push("--max-errors", String(maxErrors));
    args.push("--stdin", project ? "editor.salproj" : "editor.sal");
    const child = execFile(executable, args, options, (error, stdout, stderr) => {
      if (!error && stdout === "" && stderr === "") return resolve([]);
      if (error?.code === 1 && stdout === "") {
        const findings = parseDiagnostics(stderr);
        if (findings) return resolve(findings);
      }
      // 설정된 이전 버전 컴파일러도 이 저장되지 않은 버퍼를 검사할 수 있다.
      if (project && error?.code === 2)
        return reject(new Error(".salproj 검사에는 Salus 0.33 이상 컴파일러가 필요합니다. salus.compilerPath를 확인하세요."));
      if (!project && maxErrors > 1 && error?.code === 2 && stdout === "" &&
          /^usage: salus check (?:\[--library\] )?FILE\r?$/m.test(stderr) &&
          /^ +salus check (?:\[--library\] )?--stdin NAME\r?$/m.test(stderr)) {
        return resolve(checkSource(executable, source, signal, requireMain, 1));
      }
      reject(toolError(error, stderr, requireMain));
    });
    // 이전 버전이거나 중단된 검사기는 stdin을 다 읽기 전에 종료될 수 있다.
    child.stdin.on("error", error => {
      if (error.code === "EPIPE" || error.code === "ERR_STREAM_DESTROYED") return;
      child.kill("SIGKILL");
      reject(new Error("편집 내용을 Salus 검사기에 전달할 수 없습니다."));
    });
    child.stdin.end(source, "utf8");
  });
}

// 컴파일러는 Unicode 코드 포인트를 센다. VS Code 범위는 UTF-16 오프셋을 쓴다.
// 파서의 문자 단위 열을 VS Code의 UTF-16 범위로 바꾼다. 줄 끝, BOM, 한 문자에 두 코드 단위를 쓰는 경우까지 고려한다.
function diagnosticOffsets(text, column, firstLine = false) {
  let start = firstLine && text.startsWith("\uFEFF") ? 1 : 0;
  for (let current = 1; current < column && start < text.length; current++) {
    start += text.codePointAt(start) > 0xffff ? 2 : 1;
  }
  if (start === text.length) return [start, start];
  return [start, start + (text.codePointAt(start) > 0xffff ? 2 : 1)];
}

module.exports = { checkSource, diagnosticOffsets };
