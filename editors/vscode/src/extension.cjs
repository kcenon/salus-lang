const { constants, promises: fs } = require("node:fs");
const path = require("node:path");
const vscode = require("vscode");
const { checkSource, diagnosticOffsets } = require("./lint.cjs");

function workspaceFolder(document) {
  const containing = vscode.workspace.getWorkspaceFolder(document.uri);
  if (containing) return containing;
  const folders = vscode.workspace.workspaceFolders || [];
  return document.isUntitled && folders.length === 1 ? folders[0] : undefined;
}

async function compilerFor(document, config) {
  const configured = config.get("compilerPath", "").trim();
  const folder = workspaceFolder(document);
  if (configured) {
    if (path.isAbsolute(configured) || !/[\\/]/.test(configured)) return configured;
    if (!folder) throw new Error("작업 폴더가 없는 문서에는 salus.lint.compilerPath에 절대 경로를 지정하세요.");
    return path.resolve(folder.uri.fsPath, configured);
  }
  const binary = process.platform === "win32" ? "salus.exe" : "salus";
  if (folder) {
    const local = path.join(folder.uri.fsPath, "compiler", "prototype", "build", binary);
    try {
      await fs.access(local, constants.X_OK);
      return local;
    } catch (error) {
      if (error.code !== "ENOENT" && error.code !== "ENOTDIR") {
        throw new Error("작업 폴더에 있는 Salus 검사기의 실행 권한을 확인하세요.");
      }
    }
  }
  return binary;
}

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
    if (document.languageId !== "salus" || !["file", "untitled", "vscode-remote"].includes(document.uri.scheme)) return;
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
        const executable = await compilerFor(document, config);
        if (!current()) return;
        const findings = await checkSource(executable, document.getText(), job.controller.signal);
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
      if (event.affectsConfiguration("salus.lint")) refresh();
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
  refresh();
}

module.exports = { activate };
