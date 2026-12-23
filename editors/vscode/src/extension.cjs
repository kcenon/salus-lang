const vscode = require("vscode");
const { activateDebug } = require("./debug.cjs");
const { resolveCompiler } = require("./compiler.cjs");
const path = require("node:path");
const { checkSource, diagnosticOffsets, findProject, localImports } = require("./lint.cjs");
const { activateTasks } = require("./tasks.cjs");
const { activateNavigation } = require("./language-client.cjs");
const { t } = require("./i18n.cjs");
const { activateTesting } = require("./testing.cjs");
const { activateProjectLanguage } = require("./project-lang.cjs");
const { activateReports } = require("./reports.cjs");
const { activateClinicalLint } = require("./clinical-lint.cjs");
const { activateSafetyViews } = require("./safety-views.cjs");
const { activateCodeLens } = require("./codelens.cjs");
const { activateDxTools } = require("./dx-tools.cjs");
const { activateTaskProvider } = require("./task-provider.cjs");
let stopNavigation;

// 컴파일러가 알려준 위치를 그 위치가 속한 소스의 범위로 바꿔 문제 패널과 밑줄이 같은 토큰을 가리키게 한다.
function findingRange(count, line, finding) {
  const row = Math.min(finding.line - 1, count - 1);
  const [start, end] = diagnosticOffsets(line(row), finding.column, row === 0);
  return new vscode.Range(row, start, row, end);
}

function makeDiagnostic(range, finding, message = finding.message) {
  const diagnostic = new vscode.Diagnostic(range, message, vscode.DiagnosticSeverity.Error);
  diagnostic.source = "Salus";
  diagnostic.code = finding.code;
  return diagnostic;
}

function toDiagnostic(document, finding) {
  return makeDiagnostic(findingRange(document.lineCount, row => document.lineAt(row).text, finding), finding);
}

// 가져온 모듈의 진단을 시작 문서에서 알릴 위치다. 그 모듈을 직접 가져온 import가 있으면 그 이름을, 없으면
// (간접으로 가져온 모듈) 첫 로컬 import를 가리킨다. 모듈의 행·열은 시작 문서에 쓰지 않는다.
// import 위치는 컴파일러와 같은 규칙으로 읽은 소스 머리의 선언에서만 얻는다. 주석·문자열 속 철자는 쓰지 않는다.
function importRange(document, root, file) {
  const relative = path.relative(root, file);
  const wanted = relative.endsWith(".sal") && !relative.startsWith("..") && !path.isAbsolute(relative)
    ? relative.slice(0, -4).split(path.sep).join(".") : undefined;
  const imports = localImports(document.getText());
  const found = imports.find(entry => entry.name === wanted) ?? imports[0];
  return found ? new vscode.Range(document.positionAt(found.start), document.positionAt(found.end))
    : new vscode.Range(0, 0, 0, 0);
}

const identity = d => [d.code, d.range.start.line, d.range.start.character, d.range.end.line, d.range.end.character,
  d.message].join("\0");

function toolWarning(error) {
  const diagnostic = new vscode.Diagnostic(new vscode.Range(0, 0, 0, 0), error.message,
    vscode.DiagnosticSeverity.Warning);
  diagnostic.source = "Salus";
  diagnostic.code = "lint.compiler";
  return diagnostic;
}

// 문서 변경·닫기와 린트 설정을 함께 구독한다. 느린 이전 검사가 끝나도 새 버퍼의 결과를 덮지 않도록 요청 수명을 관리한다.
// 저장한 .sal 문서는 저장 경로로 검사하므로, 컴파일러는 이 편집 버퍼를 시작 소스로 삼고 로컬 import는 디스크에서
// 읽는다. 가져온 모듈의 진단은 그 모듈 파일에 표시하고, 시작 문서에는 import 위치에 요약만 남긴다.
function activate(context) {
  const diagnostics = vscode.languages.createDiagnosticCollection("salus");
  const jobs = new Map();
  const own = new Map();      // 문서 URI → 그 문서를 시작 소스로 검사한 진단
  const foreign = new Map();  // 시작 문서 URI → (가져온 모듈 URI → {uri, diagnostics})
  const projects = new Map(); // .salproj 경로 → 컴파일러가 해석한 entry·checks
  const opened = key => vscode.workspace.textDocuments.find(d => d.uri.toString() === key);
  const nav = activateNavigation(context);
  stopNavigation = nav;
  const isNativeSalus = doc => doc && doc.languageId === "salus" && Boolean(nav?.isNativeActive?.());

  function clearNativeManagedSalDiagnostics() {
    for (const [uri] of [...diagnostics]) {
      const doc = opened(uri.toString());
      const isSal = doc ? doc.languageId === "salus" : uri.path.endsWith(".sal");
      if (isSal) diagnostics.delete(uri);
    }
    for (const [key] of [...own]) {
      if (key.endsWith(".sal")) own.delete(key);
    }
    for (const [key] of [...foreign]) {
      if (key.endsWith(".sal")) foreign.delete(key);
    }
    for (const d of vscode.workspace.textDocuments) {
      if (d.languageId === "salus-project") render(d.uri);
    }
  }

  // 한 파일의 진단은 그 파일 자신의 검사 결과와, 그 파일을 가져온 모든 시작 문서가 보고한 진단의 합이다.
  // 여러 시작 문서가 같은 모듈의 같은 오류를 보고하면 한 번만 보인다. 저장하지 않은 편집이 있는 모듈에는
  // 디스크 내용의 위치를 가리키는 다른 문서의 진단을 붙이지 않는다.
  function render(uri) {
    const key = uri.toString();
    const result = [...(own.get(key) || [])];
    if (!opened(key)?.isDirty) {
      const seen = new Set(result.map(identity));
      for (const modules of foreign.values()) {
        for (const d of modules.get(key)?.diagnostics || []) {
          if (!seen.has(identity(d))) { seen.add(identity(d)); result.push(d); }
        }
      }
    }
    if (result.length) diagnostics.set(uri, result);
    else diagnostics.delete(uri);
  }

  function publish(document, local, modules = new Map()) {
    const key = document.uri.toString();
    if (local) own.set(key, local);
    else own.delete(key);
    const previous = foreign.get(key);
    if (modules.size) foreign.set(key, modules);
    else foreign.delete(key);
    render(document.uri);
    const touched = new Map([...(previous || []), ...modules]);
    for (const [other, entry] of touched) if (other !== key) render(entry.uri);
  }

  // 저장한 파일은 그 경로로, 프로젝트의 entry나 checks에 속하면 그 프로젝트의 모듈 뿌리로 검사한다.
  // 제목 없는 문서처럼 경로가 없으면 이름 없이 검사하며, 로컬 import는 지원하지 않는다고 보고된다.
  async function lintContext(document, executable, signal) {
    if (document.isUntitled || document.languageId !== "salus" ||
        !["file", "vscode-remote"].includes(document.uri.scheme)) return {};
    const name = document.uri.fsPath;
    const top = vscode.workspace.getWorkspaceFolder(document.uri)?.uri.fsPath;
    const project = await findProject(executable, name, top, signal, projects);
    // 프로젝트의 checks 소스는 `salus test`처럼 main 없이도 검사한다. main은 entry에만 필요하다.
    return project ? { name, manifest: project.manifest, root: project.root, library: !project.entry }
      : { name, root: path.dirname(name) };
  }

  // 다른 파일의 진단은 컴파일러가 읽은 디스크 내용으로 범위를 정한다.
  async function moduleDiagnostics(document, where, findings) {
    const local = [], modules = new Map();
    for (const finding of findings) {
      if (finding.file === undefined) { local.push(toDiagnostic(document, finding)); continue; }
      const uri = document.uri.with({ path: vscode.Uri.file(finding.file).path });
      let entry = modules.get(uri.toString());
      if (!entry) {
        let lines;
        try { lines = Buffer.from(await vscode.workspace.fs.readFile(uri)).toString("utf8").split(/\r?\n/); }
        catch { lines = undefined; }
        entry = { uri, lines, diagnostics: [] };
        modules.set(uri.toString(), entry);
      }
      const range = entry.lines ? findingRange(entry.lines.length, row => entry.lines[row], finding)
        : new vscode.Range(finding.line - 1, finding.column - 1, finding.line - 1, finding.column - 1);
      entry.diagnostics.push(makeDiagnostic(range, finding));
      const label = vscode.workspace.asRelativePath(uri, false);
      const summary = makeDiagnostic(importRange(document, where.root || path.dirname(finding.file), finding.file), finding,
        t("Error in imported module {0}:{1}:{2}: {3}", label, finding.line, finding.column, finding.message));
      summary.relatedInformation = [new vscode.DiagnosticRelatedInformation(new vscode.Location(uri, range), finding.message)];
      local.push(summary);
    }
    for (const entry of modules.values()) delete entry.lines;
    return { local, modules };
  }

  function cancel(document) {
    const key = document.uri.toString();
    const job = jobs.get(key);
    if (job) {
      jobs.delete(key);
      clearTimeout(job.timer);
      job.controller.abort();
    }
  }

  function schedule(document, delay = 0) {
    if (!["salus", "salus-project"].includes(document.languageId) || !["file", "untitled", "vscode-remote"].includes(document.uri.scheme)) return;
    if (isNativeSalus(document)) {
      cancel(document);
      publish(document, undefined);
      return;
    }
    cancel(document);
    const config = vscode.workspace.getConfiguration("salus.lint", document.uri);
    if (!vscode.workspace.isTrusted || !config.get("enabled", true)) {
      publish(document, undefined);
      return;
    }
    const key = document.uri.toString();
    const version = document.version;
    const job = { controller: new AbortController(), timer: undefined };
    jobs.set(key, job);
    const current = () => jobs.get(key) === job && !document.isClosed &&
      document.version === version && vscode.workspace.isTrusted;

    async function check() {
      try {
        const executable = await resolveCompiler(document, context);
        if (!current()) return;
        const text = document.getText();
        const where = await lintContext(document, executable, job.controller.signal);
        if (!current()) return;
        const findings = await checkSource(executable, text, job.controller.signal,
          config.get("requireMain", true) && !where.library, config.get("maxErrors", 50),
          document.languageId === "salus-project", where);
        if (!current()) return;
        const { local, modules } = await moduleDiagnostics(document, where, findings);
        if (current()) publish(document, local, modules);
      } catch (error) {
        if (current()) publish(document, [toolWarning(error)]);
      } finally {
        if (jobs.get(key) === job) jobs.delete(key);
      }
    }

    if (delay) job.timer = setTimeout(check, delay);
    else return check();
  }

  function refresh() {
    for (const document of vscode.workspace.textDocuments) schedule(document);
  }

  nav?.onDidChangeStatus?.(active => {
    if (active) {
      for (const document of vscode.workspace.textDocuments) {
        if (document.languageId === "salus") cancel(document);
      }
      clearNativeManagedSalDiagnostics();
    } else {
      refresh();
    }
  });
  context.subscriptions.push(
    diagnostics,
    vscode.workspace.onDidOpenTextDocument(document => schedule(document)),
    vscode.workspace.onDidSaveTextDocument(document => {
      schedule(document);
      if (isNativeSalus(document)) return;
      render(document.uri);
      // 저장한 파일을 가져오는 다른 열린 문서도 새 디스크 내용으로 다시 검사한다.
      if (document.languageId !== "salus") return;
      for (const other of vscode.workspace.textDocuments) {
        if (other !== document && other.languageId === "salus" && localImports(other.getText()).length) schedule(other, 250);
      }
    }),
    vscode.workspace.onDidChangeTextDocument(event => {
      if (!event.contentChanges.length) return;
      if (isNativeSalus(event.document)) return;
      schedule(event.document, 250);
      render(event.document.uri); // 편집을 시작한 모듈에서 디스크 기준의 다른 문서 진단을 거둔다.
    }),
    vscode.workspace.onDidCloseTextDocument(document => {
      cancel(document);
      publish(document, undefined);
    }),
    vscode.workspace.onDidChangeWorkspaceFolders(refresh),
    vscode.workspace.onDidGrantWorkspaceTrust(refresh),
    vscode.workspace.onDidChangeConfiguration(event => {
      if (event.affectsConfiguration("salus.lint") || event.affectsConfiguration("salus.compilerPath")) refresh();
    }),
    vscode.commands.registerCommand("salus.lintDocument", async () => {
      const editor = vscode.window.activeTextEditor;
      if (!editor) return;
      if (isNativeSalus(editor.document)) return nav.lintDocument(editor.document.uri);
      return schedule(editor.document);
    }),
    new vscode.Disposable(() => {
      for (const job of jobs.values()) {
        clearTimeout(job.timer);
        job.controller.abort();
      }
      jobs.clear();
    })
  );
  const runProgram = activateTasks(context);
  activateDebug(context, runProgram);
  const testingApi = activateTesting(context);
  activateProjectLanguage(context);
  activateReports(context);
  activateClinicalLint(context);
  const safetyApi = activateSafetyViews(context);
  activateCodeLens(context, testingApi, safetyApi);
  activateDxTools(context);
  activateTaskProvider(context);
  refresh();
}

module.exports = { activate, deactivate: () => stopNavigation?.() };
