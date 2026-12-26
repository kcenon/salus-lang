const { execFile } = require("node:child_process");
const fs = require("node:fs/promises");
const path = require("node:path");
const { t } = require("./i18n.cjs");

const diagnosticTail = /^:(\d+):(\d+): \[(E_[A-Z0-9_]+)\] (\S.*)$/;
// 경로에 공백·콜론이 있어도 첫 `:행:열: [코드] ` 앞까지를 파일로 읽는다.
const foreignLine = /^(.+?)(:\d+:\d+: \[E_[A-Z0-9_]+\] \S.*)$/;

// 진단은 검사한 버퍼의 이름(name)이나, 그 버퍼가 가져온 로컬 모듈의 경로로 시작한다. 다른 파일의 진단은
// file에 그 경로를 담아 돌려준다. 이름을 절대 경로로 주었다면 컴파일러가 보고하는 모듈 경로도 절대 경로여야 한다.
function parseDiagnostics(stderr, name) {
  const findings = [];
  for (const line of stderr.replace(/\r?\n$/, "").split(/\r?\n/)) {
    let file, rest;
    if (line.startsWith(name + ":") && diagnosticTail.test(line.slice(name.length))) rest = line.slice(name.length);
    else {
      const split = foreignLine.exec(line);
      if (!split || (path.isAbsolute(name) && !path.isAbsolute(split[1]))) return undefined;
      [, file, rest] = split;
    }
    const match = diagnosticTail.exec(rest);
    if (!match) return undefined;
    const row = Number(match[1]);
    const column = Number(match[2]);
    if (!Number.isSafeInteger(row) || row < 1 || !Number.isSafeInteger(column) || column < 1) {
      return undefined;
    }
    const finding = { line: row, column, code: match[3], message: match[4] };
    if (file !== undefined) finding.file = file;
    findings.push(finding);
  }
  return findings;
}

function toolError(error, stderr, requireMain) {
  if (error?.name === "AbortError") return new Error(t("Check was cancelled."));
  if (error?.code === "ENOENT" || error?.code === "EACCES") {
    return new Error(t("Cannot run Salus checker. Check salus.compilerPath and execute permissions."));
  }
  if (error?.code === "ERR_CHILD_PROCESS_STDIO_MAXBUFFER") return new Error(t("Salus checker output exceeded buffer limit."));
  if (error?.killed) return new Error(t("Salus check timed out after 10 seconds."));
  if (error?.signal) return new Error(t("Salus checker terminated abnormally."));
  if (error?.code === 2 && stderr.includes("usage: salus check FILE")) {
    if (!requireMain) return new Error(t("Library checks require a compatible Salus compiler. Check salus.compilerPath."));
    return new Error(t("A Salus compiler with stdin check support is required. Update salus.compilerPath or install a newer Salus CLI."));
  }
  return new Error(t("Salus checker did not return valid diagnostics. Check salus.compilerPath."));
}

// .sal은 타입 검사로, .salproj는 선언 파서로 보낸다. 파일을 저장하지 않은 상태에서도 편집 버퍼를 표준 입력에서 읽는다.
// where.name은 버퍼의 저장 경로다. 디렉터리가 있는 이름이면 컴파일러가 그 디렉터리에서 로컬 import를 읽고,
// where.manifest(.salproj)를 주면 그 프로젝트의 모듈 뿌리에서 읽는다. 시작 소스는 항상 이 버퍼다.
// 이름이 없으면(제목 없는 문서) editor.sal로 검사하며, 이때 로컬 import는 E_MODULE_UNSUPPORTED가 된다.
function checkSource(executable, source, signal, requireMain = true, maxErrors = 50, project = false, where = {}) {
  return new Promise((resolve, reject) => {
    if (signal?.aborted) return reject(new Error(t("Check was cancelled.")));
    if (!Number.isInteger(maxErrors) || maxErrors < 1 || maxErrors > 0xffffffff)
      return reject(new Error(t("Set salus.lint.maxErrors to an integer between 1 and 4294967295.")));
    const options = { encoding: "utf8", signal, timeout: 10000, killSignal: "SIGKILL",
      maxBuffer: Math.max(64, Math.min(maxErrors, 16384)) * 1024, windowsHide: true };
    const name = project ? "editor.salproj" : where.name || "editor.sal";
    const args = project ? ["project", "--check"] : ["check", ...(requireMain ? [] : ["--library"])];
    if (!project && maxErrors > 1) args.push("--max-errors", String(maxErrors));
    if (!project && where.manifest) args.push("--project", where.manifest);
    args.push("--stdin", name);
    const child = execFile(executable, args, options, (error, stdout, stderr) => {
      if (!error && stdout === "" && stderr === "") return resolve([]);
      if (error?.code === 1 && stdout === "") {
        const findings = parseDiagnostics(stderr, name);
        if (findings) return resolve(findings);
      }
      // --project를 모르는 이전 컴파일러는 프로젝트 문맥 없이 이 버퍼의 디렉터리를 뿌리로 검사한다.
      if (where.manifest && error?.code === 2 && stdout === "" && /^usage: salus check /m.test(stderr) &&
          !/--project FILE\.salproj/.test(stderr)) {
        return resolve(checkSource(executable, source, signal, requireMain, maxErrors, project, { name: where.name }));
      }
      // 설정된 이전 버전 컴파일러도 이 저장되지 않은 버퍼를 검사할 수 있다.
      if (project && error?.code === 2)
        return reject(new Error(t("Checking .salproj requires Salus 0.33 or newer. Check salus.compilerPath.")));
      if (!project && maxErrors > 1 && error?.code === 2 && stdout === "" &&
          /^usage: salus check (?:\[--library\] )?FILE\r?$/m.test(stderr) &&
          /^ +salus check (?:\[--library\] )?--stdin NAME\r?$/m.test(stderr)) {
        return resolve(checkSource(executable, source, signal, requireMain, 1, project, where));
      }
      reject(toolError(error, stderr, requireMain));
    });
    // 이전 버전이거나 중단된 검사기는 stdin을 다 읽기 전에 종료될 수 있다.
    child.stdin.on("error", error => {
      if (error.code === "EPIPE" || error.code === "ERR_STREAM_DESTROYED") return;
      child.kill("SIGKILL");
      reject(new Error(t("Failed to send document content to Salus checker.")));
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

// 컴파일러의 is_reserved와 같은 목록이다. 예약어는 import 이름의 구성 요소가 될 수 없다.
const reserved = new Set(["module", "import", "fn", "export", "let", "var", "return", "as", "if", "else", "while", "for",
  "loop", "match", "mut", "true", "false", "struct", "enum", "impl", "pub", "use", "const", "static", "break",
  "continue", "self", "Self", "type", "where", "in", "trait", "unsafe", "async", "await", "move", "ref", "dyn",
  "crate", "super", "extern"]);

// 소스 머리의 로컬 import 선언을 컴파일러 렉서·파서와 같은 규칙으로 읽는다. 맨 앞 BOM, 공백, `//` 주석,
// 중첩된 `/* */` 주석을 건너뛰고 `module 이름;` 뒤의 `import 이름 [as 별칭];`을 차례로 본다. 문법에 맞지 않는 토큰
// (문자열, 첫 선언 등)에서 멈추므로 주석·문자열·뒤따르는 항목 안의 같은 철자는 import로 보지 않는다.
// 반환값의 start·end는 첫 구성 요소의 시작과 마지막 구성 요소의 끝을 가리키는 UTF-16 오프셋이다.
function localImports(text) {
  let at = text.startsWith("﻿") ? 1 : 0;
  const found = [];
  // 토큰 앞의 공백과 주석을 건너뛴다. 닫히지 않은 블록 주석은 컴파일러에서도 치명적이므로 false로 멈춘다.
  const trivia = () => {
    while (at < text.length) {
      const c = text[at];
      if (" \t\n\r\f\v".includes(c)) at++;
      else if (c === "/" && text[at + 1] === "/") { while (at < text.length && text[at] !== "\n") at++; }
      else if (c === "/" && text[at + 1] === "*") {
        at += 2;
        for (let depth = 1; depth > 0;) {
          if (at >= text.length) return false;
          if (text[at] === "/" && text[at + 1] === "*") { at += 2; depth++; }
          else if (text[at] === "*" && text[at + 1] === "/") { at += 2; depth--; }
          else at++;
        }
      } else break;
    }
    return true;
  };
  const identifier = /[A-Za-z_][A-Za-z0-9_]*/y;
  const word = () => { identifier.lastIndex = at; return identifier.exec(text)?.[0]; };
  const keyword = name => word() === name && ((at += name.length), true);
  // `a.b.c`를 읽는다. 구성 요소 사이에 주석이 와도 된다. `..`는 별도 토큰이므로 구분점이 아니다.
  const dotted = (exported = false) => {
    const start = at, parts = [];
    let end;
    for (;;) {
      const part = word();
      if (!part || reserved.has(part)) return undefined;
      parts.push(part);
      at += part.length;
      end = at;
      if (!trivia() || text[at] !== "." || text[at + 1] === ".") return { name: parts.join("."), start, end };
      at++;
      if (!trivia()) return undefined;
      if (exported && text[at] === "{") return { name: parts.join("."), start, end };
    }
  };
  const nameToken = () => {
    const name = trivia() && word();
    if (!name || reserved.has(name)) return false;
    at += name.length;
    return trivia();
  };
  const reexports = () => {
    if (text[at] !== "{") return false;
    at++;
    do {
      if (!nameToken() || (keyword("as") && !nameToken())) return false;
      if (text[at] !== ",") break;
      at++;
      if (!trivia()) return false;
    } while (text[at] !== "}");
    return text[at] === "}" && ++at > 0;
  };
  const end = () => trivia() && text[at] === ";" && ++at > 0;
  if (!trivia() || (keyword("module") && !(trivia() && dotted() && end()))) return found;
  while (trivia()) {
    const exported = keyword("export");
    if ((exported && !trivia()) || !keyword("import")) break;
    const name = trivia() && dotted(exported);
    if (!name) break;
    if (exported ? !reexports() : keyword("as") && !nameToken()) break;
    // `;`가 빠지면 컴파일러처럼 그 import까지 읽고 멈춘다.
    if (!/^(?:std|med)(?:\.|$)/.test(name.name)) found.push(name);
    if (!end()) break;
  }
  return found;
}

function inside(directory, file) {
  const relative = path.relative(directory, file);
  return relative !== "" && relative !== ".." && !relative.startsWith(".." + path.sep) && !path.isAbsolute(relative);
}

async function fileStamp(file) {
  try {
    const stat = await fs.stat(file, { bigint: true });
    if (stat.isFile()) return `${stat.dev}:${stat.ino}:${stat.size}:${stat.mtimeNs}:${stat.ctimeNs}`;
  } catch { /* 열 수 없는 파일은 캐시하지 않는다. */ }
}

// 저장된 .salproj의 entry·checks를 컴파일러에게 묻는다. 같은 파일과 처리계의 정상 결과를 재사용한다.
async function projectInfo(executable, manifest, signal, cache) {
  const stamp = await fileStamp(manifest);
  if (!stamp) return undefined;
  const known = cache.get(manifest);
  if (known?.stamp === stamp && known.executable === executable) return known.info;
  const result = await new Promise(resolve => execFile(executable, ["project", manifest],
    { encoding: "utf8", signal, timeout: 10000, killSignal: "SIGKILL", maxBuffer: 64 * 1024, windowsHide: true },
    (error, stdout, stderr) => {
      if (error) {
        if (error.code === 1 && !error.signal && stdout === "" && /:\d+:\d+: \[E_PROJECT\]/.test(stderr))
          return resolve({ info: undefined });
        return resolve(undefined);
      }
      try {
        const value = JSON.parse(stdout);
        resolve(value?.salusProject === 1 && typeof value.entry === "string" && path.isAbsolute(value.entry) &&
          typeof value.checks === "string" && path.isAbsolute(value.checks) ? { info: value } : undefined);
      } catch { resolve(undefined); }
    }));
  if (signal?.aborted) throw new Error(t("Check was cancelled."));
  if (result) cache.set(manifest, { stamp, executable, info: result.info });
  return result?.info;
}

// 저장된 소스 file이 속한 프로젝트를 찾는다. file의 디렉터리부터 상위로 top(작업 폴더)까지 올라가며, 각
// 디렉터리의 .salproj를 이름 순서로 보고 file이 그 프로젝트의 entry이거나 checks 범위 안에 있으면 고른다.
// top이 없으면(작업 폴더 밖의 파일) file의 디렉터리만 본다. 프로젝트가 아니면 undefined다.
// 반환값의 root는 `salus test`·`verify`와 같은 모듈 뿌리, 곧 entry의 디렉터리이고, entry는 file이 시작 소스인지다.
async function findProject(executable, file, top, signal, cache = new Map()) {
  let directory = path.dirname(file);
  for (;;) {
    let names = [];
    try { names = (await fs.readdir(directory)).filter(name => name.endsWith(".salproj")).sort(); }
    catch { names = []; }
    if (signal?.aborted) throw new Error(t("Check was cancelled."));
    for (const name of names) {
      const manifest = path.join(directory, name);
      const info = await projectInfo(executable, manifest, signal, cache);
      if (info && (path.resolve(info.entry) === file || path.resolve(info.checks) === file || inside(info.checks, file)))
        return { manifest, root: path.dirname(info.entry), entry: path.resolve(info.entry) === file };
    }
    const parent = path.dirname(directory);
    if (!top || parent === directory || !inside(top, directory)) return undefined;
    directory = parent;
  }
}

module.exports = { checkSource, diagnosticOffsets, fileStamp, findProject, localImports };
