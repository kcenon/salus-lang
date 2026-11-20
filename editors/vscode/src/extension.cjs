const vscode = require("vscode");
const { activateDebug } = require("./debug.cjs");
const { resolveCompiler } = require("./compiler.cjs");
const { checkSource, diagnosticOffsets } = require("./lint.cjs");
const { activateTasks } = require("./tasks.cjs");
const { activateNavigation } = require("./language-client.cjs");
const { activateTesting } = require("./testing.cjs");
let stopNavigation;

// 컴파일러가 알려준 위치를 현재 문서의 범위로 바꿔 문제 패널과 밑줄이 같은 토큰을 가리키게 한다.
function toDiagnostic(document, finding) {
  const row = Math.min(finding.line - 1, document.lineCount - 1);
  const [start, end] = diagnosticOffsets(document.lineAt(row).text, finding.column, row === 0);
  const range = new vscode.Range(row, start, row, end);
  const diagnostic = new vscode.Diagnostic(range, finding.message, vscode.DiagnosticSeverity.Error);
  diagnostic.source = "Salus";
  diagnostic.code = finding.code;
  return diagnostic;
}

function toolWarning(error) {
  const diagnostic = new vscode.Diagnostic(new vscode.Range(0, 0, 0, 0), error.message,
    vscode.DiagnosticSeverity.Warning);
  diagnostic.source = "Salus";
  diagnostic.code = "lint.compiler";
  return diagnostic;
}

// 문서 변경·닫기와 린트 설정을 함께 구독한다. 느린 이전 검사가 끝나도 새 버퍼의 결과를 덮지 않도록 요청 수명을 관리한다.
function activate(context) {
  const diagnostics = vscode.languages.createDiagnosticCollection("salus");
  const jobs = new Map();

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
    cancel(document);
    const config = vscode.workspace.getConfiguration("salus.lint", document.uri);
    if (!vscode.workspace.isTrusted || !config.get("enabled", true)) {
      diagnostics.delete(document.uri);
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
        const findings = await checkSource(executable, document.getText(), job.controller.signal,
          config.get("requireMain", true), config.get("maxErrors", 50), document.languageId === "salus-project");
        if (current()) diagnostics.set(document.uri, findings.map(f => toDiagnostic(document, f)));
      } catch (error) {
        if (current()) diagnostics.set(document.uri, [toolWarning(error)]);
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

  context.subscriptions.push(
    diagnostics,
    vscode.workspace.onDidOpenTextDocument(document => schedule(document)),
    vscode.workspace.onDidSaveTextDocument(document => schedule(document)),
    vscode.workspace.onDidChangeTextDocument(event => {
      if (event.contentChanges.length) schedule(event.document, 250);
    }),
    vscode.workspace.onDidCloseTextDocument(document => {
      cancel(document);
      diagnostics.delete(document.uri);
    }),
    vscode.workspace.onDidChangeWorkspaceFolders(refresh),
    vscode.workspace.onDidGrantWorkspaceTrust(refresh),
    vscode.workspace.onDidChangeConfiguration(event => {
      if (event.affectsConfiguration("salus.lint") || event.affectsConfiguration("salus.compilerPath")) refresh();
    }),
    vscode.commands.registerCommand("salus.lintDocument", () => {
      const editor = vscode.window.activeTextEditor;
      if (editor) return schedule(editor.document);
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
  activateTesting(context);
  refresh();
  stopNavigation = activateNavigation(context);
}

module.exports = { activate, deactivate: () => stopNavigation?.() };
