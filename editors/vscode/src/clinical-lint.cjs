const { execFile } = require("node:child_process");
const path = require("node:path");

function isStdlibPath(filePath) {
  if (typeof filePath !== "string" || !filePath) return false;
  const norm = filePath.replace(/\\/g, "/");
  return /(?:^|\/)(?:stdlib\/salus|share\/salus\/stdlib\/salus)(?:\/|$)/.test(norm);
}

function buildClinicalLintArgs({ filePath, isProject = false, requireMain = true, includeStdlib = false, libraryFallback = false }) {
  const useLibrary = !isProject && (libraryFallback || !requireMain);
  return [
    "lint",
    "--json",
    ...(useLibrary ? ["--library"] : []),
    ...(includeStdlib ? ["--include-stdlib"] : []),
    filePath
  ];
}

// Parse `salus lint --json` output and filter out stdlib/foreign noise unless explicitly enabled.
function parseClinicalLintOutput(stdout, targetFile, includeStdlib = false) {
  if (typeof stdout !== "string" || !stdout.trim()) return [];
  let parsed;
  try {
    parsed = JSON.parse(stdout);
  } catch {
    return [];
  }
  const warnings = Array.isArray(parsed?.warnings) ? parsed.warnings : [];
  const targetAbs = targetFile ? path.resolve(targetFile) : undefined;
  const targetIsProject = Boolean(targetFile && targetFile.endsWith(".salproj"));
  const targetIsStdlib = targetFile ? isStdlibPath(targetFile) : false;

  const out = [];
  for (const w of warnings) {
    if (!w || typeof w.code !== "string" || !Number.isSafeInteger(w.line) || w.line < 1) continue;
    const file = typeof w.file === "string" && w.file ? w.file : targetFile;
    if (!includeStdlib && isStdlibPath(file) && !(targetIsStdlib && targetAbs && path.resolve(file) === targetAbs)) {
      continue;
    }
    if (!targetIsProject && targetAbs && file && path.resolve(file) !== targetAbs) {
      continue;
    }
    out.push({
      file,
      line: w.line,
      column: Number.isSafeInteger(w.column) && w.column >= 1 ? w.column : 1,
      fn: typeof w.function === "string" ? w.function : "",
      code: w.code,
      message: typeof w.message === "string" && w.message ? w.message : w.code,
      fix: typeof w.fix === "string" ? w.fix : ""
    });
  }
  return out;
}

// Compute a single-line replacement adding `reason = "..."` to `#[allow(plaintext)]`.
function buildPlaintextReasonEdit(lineText) {
  if (typeof lineText !== "string") return null;
  const bare = /#\[\s*allow\s*\(\s*(plaintext)\s*\)\s*\]/.exec(lineText);
  if (bare) {
    const start = bare[0].indexOf(bare[1]) + bare.index;
    return {
      start,
      end: start + bare[1].length,
      newText: 'plaintext, reason = "clinical rationale"'
    };
  }
  const withArgs = /#\[\s*allow\s*\(([^)]*)\)\s*\]/.exec(lineText);
  if (withArgs && /\bplaintext\b/.test(withArgs[1]) && !/\breason\s*=/.test(withArgs[1])) {
    const closeRel = withArgs[0].lastIndexOf(")");
    const pos = withArgs.index + closeRel;
    return {
      start: pos,
      end: pos,
      newText: ', reason = "clinical rationale"'
    };
  }
  return null;
}

function execJsonCommand(executable, args, cwd, signal) {
  return new Promise(resolve => {
    execFile(
      executable,
      args,
      { encoding: "utf8", cwd, timeout: 10000, maxBuffer: 8 * 1024 * 1024, windowsHide: true, signal },
      (error, stdout, stderr) => resolve({ code: error ? (typeof error.code === "number" ? error.code : 1) : 0, stdout, stderr })
    );
  });
}

function activateClinicalLint(context) {
  const vscode = require("vscode");
  const { resolveCompiler, savedSource } = require("./compiler.cjs");
  const { diagnosticOffsets } = require("./lint.cjs");
  const { t } = require("./i18n.cjs");

  const collection = vscode.languages.createDiagnosticCollection("salus-clinical-lint");
  const inFlight = new Map();

  async function runOnUri(uri, { explicit = false } = {}) {
    if (!uri || !["file", "vscode-remote"].includes(uri.scheme)) return [];
    if (!vscode.workspace.isTrusted) {
      collection.delete(uri);
      return [];
    }
    const cfg = vscode.workspace.getConfiguration("salus.clinicalLint", uri);
    if (!explicit && !cfg.get("enabled", true)) {
      collection.delete(uri);
      return [];
    }
    const isProject = uri.path.endsWith(".salproj");
    const isSal = uri.path.endsWith(".sal");
    if (!isProject && !isSal) return [];

    const key = uri.toString();
    inFlight.get(key)?.abort();
    const controller = new AbortController();
    inFlight.set(key, controller);

    try {
      const targetDoc = vscode.workspace.textDocuments.find(d => d.uri.toString() === key);
      const compiler = await resolveCompiler(targetDoc || { uri, isUntitled: false }, context);
      if (controller.signal.aborted) return [];

      const cwd = vscode.workspace.getWorkspaceFolder(uri)?.uri.fsPath || path.dirname(uri.fsPath);
      const lintCfg = vscode.workspace.getConfiguration("salus.lint", uri);
      const requireMain = lintCfg.get("requireMain", true);
      const includeStdlib = cfg.get("includeStdlib", false);
      const baseArgs = buildClinicalLintArgs({
        filePath: uri.fsPath,
        isProject,
        requireMain,
        includeStdlib,
        libraryFallback: false
      });
      let res = await execJsonCommand(compiler, baseArgs, cwd, controller.signal);
      if (!controller.signal.aborted && res.code !== 0 && !res.stdout.trim() && isSal && requireMain) {
        res = await execJsonCommand(
          compiler,
          buildClinicalLintArgs({
            filePath: uri.fsPath,
            isProject,
            requireMain,
            includeStdlib,
            libraryFallback: true
          }),
          cwd,
          controller.signal
        );
      }
      if (controller.signal.aborted) return [];

      const findings = parseClinicalLintOutput(res.stdout, uri.fsPath, includeStdlib);
      if (isProject) {
        collection.clear();
        const byUri = new Map();
        for (const item of findings) {
          const itemUri = uri.with({ path: vscode.Uri.file(item.file).path });
          const itemKey = itemUri.toString();
          if (!byUri.has(itemKey)) byUri.set(itemKey, { uri: itemUri, list: [] });
          const msg = item.fix ? `${item.message} (${item.fix})` : item.message;
          const diag = new vscode.Diagnostic(
            new vscode.Range(item.line - 1, Math.max(0, item.column - 1), item.line - 1, Math.max(0, item.column)),
            msg,
            vscode.DiagnosticSeverity.Warning
          );
          diag.source = "Salus Lint";
          diag.code = item.code;
          byUri.get(itemKey).list.push(diag);
        }
        for (const entry of byUri.values()) collection.set(entry.uri, entry.list);
        return findings;
      }

      const list = findings.map(item => {
        let range;
        if (targetDoc && item.line <= targetDoc.lineCount) {
          const lineText = targetDoc.lineAt(item.line - 1).text;
          const [start, end] = diagnosticOffsets(lineText, item.column, item.line === 1);
          range = new vscode.Range(item.line - 1, start, item.line - 1, end);
        } else {
          const c = Math.max(0, item.column - 1);
          range = new vscode.Range(item.line - 1, c, item.line - 1, c + 1);
        }
        const msg = item.fix ? `${item.message} (${item.fix})` : item.message;
        const diag = new vscode.Diagnostic(range, msg, vscode.DiagnosticSeverity.Warning);
        diag.source = "Salus Lint";
        diag.code = item.code;
        return diag;
      });
      if (list.length) collection.set(uri, list);
      else collection.delete(uri);
      return findings;
    } catch {
      return [];
    } finally {
      if (inFlight.get(key) === controller) inFlight.delete(key);
    }
  }

  const codeActionProvider = vscode.languages.registerCodeActionsProvider(
    { language: "salus" },
    {
      provideCodeActions(document, _range, actionContext) {
        const actions = [];
        for (const diag of actionContext.diagnostics || []) {
          if (diag.source !== "Salus Lint" || diag.code !== "W_MED_PLAINTEXT_NO_REASON") continue;
          const line = diag.range.start.line;
          if (line < 0 || line >= document.lineCount) continue;
          const editSpec = buildPlaintextReasonEdit(document.lineAt(line).text);
          if (!editSpec) continue;
          const fix = new vscode.CodeAction(
            t("Add clinical reason to #[allow(plaintext)]"),
            vscode.CodeActionKind.QuickFix
          );
          fix.diagnostics = [diag];
          fix.isPreferred = true;
          fix.edit = new vscode.WorkspaceEdit();
          fix.edit.replace(
            document.uri,
            new vscode.Range(line, editSpec.start, line, editSpec.end),
            editSpec.newText
          );
          actions.push(fix);
        }
        return actions;
      }
    },
    { providedCodeActionKinds: [vscode.CodeActionKind.QuickFix] }
  );

  context.subscriptions.push(
    collection,
    codeActionProvider,
    vscode.workspace.onDidSaveTextDocument(doc => {
      if (doc.languageId === "salus") runOnUri(doc.uri);
    }),
    vscode.workspace.onDidCloseTextDocument(doc => {
      const key = doc.uri.toString();
      inFlight.get(key)?.abort();
      inFlight.delete(key);
      collection.delete(doc.uri);
    }),
    vscode.workspace.onDidGrantWorkspaceTrust(() => {
      for (const doc of vscode.workspace.textDocuments) {
        if (doc.languageId === "salus") runOnUri(doc.uri);
      }
    }),
    vscode.workspace.onDidChangeConfiguration(e => {
      if (e.affectsConfiguration("salus.clinicalLint") || e.affectsConfiguration("salus.compilerPath")) {
        const enabled = vscode.workspace.getConfiguration("salus.clinicalLint").get("enabled", true);
        if (!enabled) {
          collection.clear();
          return;
        }
        for (const doc of vscode.workspace.textDocuments) {
          if (doc.languageId === "salus") runOnUri(doc.uri);
        }
      }
    }),
    vscode.commands.registerCommand("salus.runClinicalLint", async arg => {
      try {
        if (!vscode.workspace.isTrusted) {
          throw new Error(t("Salus programs can only run in a trusted workspace."));
        }
        const uri = arg instanceof vscode.Uri ? arg : vscode.window.activeTextEditor?.document.uri;
        if (!uri) throw new Error(t("Open a Salus file or .salproj manifest to run clinical lint."));
        const lang = uri.path.endsWith(".salproj") ? "salus-project" : "salus";
        const saved = await savedSource(uri, lang);
        if (!saved) return [];
        const findings = await runOnUri(saved, { explicit: true });
        vscode.window.showInformationMessage(
          t("Salus Clinical Lint finished: {0} warning(s).", findings.length)
        );
        return findings;
      } catch (error) {
        vscode.window.showErrorMessage(error.message);
        return [];
      }
    }),
    new vscode.Disposable(() => {
      for (const job of inFlight.values()) job.abort();
      inFlight.clear();
    })
  );
}

module.exports = {
  isStdlibPath,
  buildClinicalLintArgs,
  parseClinicalLintOutput,
  buildPlaintextReasonEdit,
  activateClinicalLint
};
