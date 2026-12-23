const { execFile } = require("node:child_process");
const fs = require("node:fs");
const path = require("node:path");
const { isStdlibPath } = require("./clinical-lint.cjs");

function groupTraceRows(traceJson) {
  if (!traceJson || traceJson.salusTrace !== 1 || !Array.isArray(traceJson.rows)) {
    return { summary: { total: 0, traced: 0, untested: 0, unimplemented: 0, errorCount: 0 }, rows: [], errors: [] };
  }
  const rows = [];
  let traced = 0, untested = 0, unimplemented = 0;
  for (const row of traceJson.rows) {
    const impls = Array.isArray(row.implementations) ? row.implementations : [];
    const tests = Array.isArray(row.tests) ? row.tests : [];
    const evidence = Array.isArray(row.evidence) ? row.evidence : [];
    const hasImpl = Boolean(row.external) || impls.length > 0;
    const hasVer = tests.length > 0 || evidence.some(e => e && e.status === "passed");
    let status = "traced";
    if (!hasImpl) {
      status = "unimplemented";
      unimplemented++;
    } else if (!hasVer) {
      status = "untested";
      untested++;
    } else {
      traced++;
    }
    rows.push({
      id: row.id,
      kind: row.kind || "requirement",
      hazard: row.hazard,
      external: Boolean(row.external),
      parent: row.parent,
      groups: Array.isArray(row.groups) ? row.groups : [],
      inventory: row.inventory,
      implementations: impls,
      tests,
      evidence,
      status
    });
  }
  const errors = Array.isArray(traceJson.errors) ? traceJson.errors : [];
  return {
    summary: {
      total: rows.length,
      traced,
      untested,
      unimplemented,
      errorCount: errors.length
    },
    rows,
    errors
  };
}

function emptyAuditBuckets() {
  return { plaintext_allows: [], unsafe_blocks: [], extern_functions: [], live_io_capabilities: [] };
}

function splitAuditByScope(auditJson) {
  const project = emptyAuditBuckets();
  const stdlib = emptyAuditBuckets();
  for (const key of Object.keys(project)) {
    const items = Array.isArray(auditJson?.[key]) ? auditJson[key] : [];
    for (const item of items) {
      if (isStdlibPath(item?.file)) stdlib[key].push(item);
      else project[key].push(item);
    }
  }
  const countScope = s => s.plaintext_allows.length + s.unsafe_blocks.length +
    s.extern_functions.length + s.live_io_capabilities.length;
  return {
    runtimeBackend: auditJson?.runtime_backend || "standalone",
    project,
    stdlib,
    counts: {
      projectTotal: countScope(project),
      stdlibTotal: countScope(stdlib),
      projectUnsafe: project.unsafe_blocks.length,
      projectPlaintext: project.plaintext_allows.length,
      projectExtern: project.extern_functions.length,
      projectBlockingIo: project.live_io_capabilities.filter(i => i?.may_block).length
    }
  };
}

// Identify `unsafe {` and `#[allow(plaintext...)]` lines while ignoring comments and string literals.
function findSafetyBoundaryLines(text) {
  if (typeof text !== "string" || !text) return [];
  const masked = text.split("");
  let state = "code";
  let blockDepth = 0;
  for (let i = 0; i < masked.length; i++) {
    const c = masked[i];
    const next = masked[i + 1] || "";
    if (state === "line") {
      if (c === "\n") state = "code";
      else masked[i] = " ";
    } else if (state === "block") {
      if (c === "/" && next === "*") {
        masked[i] = " "; masked[i + 1] = " "; i++; blockDepth++;
      } else if (c === "*" && next === "/") {
        masked[i] = " "; masked[i + 1] = " "; i++; blockDepth--;
        if (blockDepth === 0) state = "code";
      } else if (c !== "\n") {
        masked[i] = " ";
      }
    } else if (state === "string") {
      if (c === "\\" && i + 1 < masked.length) {
        if (c !== "\n") masked[i] = " ";
        if (masked[i + 1] !== "\n") masked[i + 1] = " ";
        i++;
      } else if (c === '"') {
        masked[i] = " ";
        state = "code";
      } else if (c !== "\n") {
        masked[i] = " ";
      }
    } else {
      if (c === "/" && next === "/") {
        masked[i] = " "; masked[i + 1] = " "; i++; state = "line";
      } else if (c === "/" && next === "*") {
        masked[i] = " "; masked[i + 1] = " "; i++; state = "block"; blockDepth = 1;
      } else if (c === '"') {
        masked[i] = " "; state = "string";
      }
    }
  }
  const cleanLines = masked.join("").split(/\r?\n/);
  const hits = [];
  for (let line = 0; line < cleanLines.length; line++) {
    const row = cleanLines[line];
    const unsafeMatch = /\bunsafe\s*\{/.exec(row);
    if (unsafeMatch) {
      hits.push({ line, kind: "unsafe", startCol: unsafeMatch.index, endCol: unsafeMatch.index + "unsafe".length });
    }
    const plainMatch = /#\[\s*allow\s*\(\s*plaintext\b[^)]*\)\s*\]/.exec(row);
    if (plainMatch) {
      hits.push({ line, kind: "plaintext", startCol: plainMatch.index, endCol: plainMatch.index + plainMatch[0].length });
    }
  }
  return hits;
}

function runCli(executable, args, cwd) {
  return new Promise(resolve => {
    execFile(
      executable,
      args,
      { encoding: "utf8", cwd, timeout: 15000, maxBuffer: 16 * 1024 * 1024, windowsHide: true },
      (error, stdout, stderr) => resolve({ code: error ? (typeof error.code === "number" ? error.code : 1) : 0, stdout, stderr })
    );
  });
}

function openLocationCommand(vscode, file, line, column, title) {
  if (!file || typeof line !== "number" || line < 1) return undefined;
  const col = Math.max(0, (column || 1) - 1);
  const pos = new vscode.Position(line - 1, col);
  return {
    command: "vscode.open",
    title: title || "Open Source Location",
    arguments: [vscode.Uri.file(file), { selection: new vscode.Range(pos, pos) }]
  };
}

function activateSafetyViews(context) {
  const vscode = require("vscode");
  const { resolveCompiler, savedSource, projectInfo } = require("./compiler.cjs");
  const { findProject } = require("./lint.cjs");
  const { t } = require("./i18n.cjs");

  const output = vscode.window.createOutputChannel(t("Salus Safety"));
  let cachedTrace = groupTraceRows(null);
  let cachedAudit;

  const traceEmitter = new vscode.EventEmitter();
  const auditEmitter = new vscode.EventEmitter();

  const statusBar = vscode.window.createStatusBarItem(vscode.StatusBarAlignment.Left, 50);
  statusBar.command = "workbench.view.extension.salus-safety";
  statusBar.tooltip = t("Open Salus Safety & Traceability Views");

  function updateStatusBar() {
    const active = vscode.window.activeTextEditor?.document;
    const isSalusDoc = active && ["salus", "salus-project"].includes(active.languageId);
    const hasFolders = Boolean(vscode.workspace.workspaceFolders?.length);
    if (!isSalusDoc && !hasFolders) {
      statusBar.hide();
      return;
    }
    const parts = ["$(shield) Salus"];
    if (cachedTrace.rows.length || cachedTrace.errors.length) {
      parts.push(`${cachedTrace.summary.traced}/${cachedTrace.summary.total} traced`);
      if (cachedTrace.summary.errorCount) parts.push(`${cachedTrace.summary.errorCount} err`);
    }
    if (cachedAudit) {
      parts.push(`${cachedAudit.counts.projectUnsafe} proj unsafe`);
    }
    statusBar.text = parts.join(" | ");
    statusBar.show();
  }

  async function resolveProjectOrFile() {
    if (!vscode.workspace.isTrusted) return {};
    const active = vscode.window.activeTextEditor?.document.uri;
    if (active && ["file", "vscode-remote"].includes(active.scheme)) {
      if (active.path.endsWith(".salproj")) return { manifest: active, source: active };
      if (active.path.endsWith(".sal")) {
        const compiler = await resolveCompiler({ uri: active, isUntitled: false }, context);
        const folder = vscode.workspace.getWorkspaceFolder(active)?.uri.fsPath;
        const owned = await findProject(compiler, active.fsPath, folder);
        return {
          manifest: owned?.manifest ? active.with({ path: vscode.Uri.file(owned.manifest).path }) : undefined,
          source: active
        };
      }
    }
    const found = await vscode.workspace.findFiles("**/*.salproj", "**/{.git,.salus-build,node_modules}/**");
    if (found.length) return { manifest: found[0], source: found[0] };
    return {};
  }

  async function refreshViews() {
    if (!vscode.workspace.isTrusted) return;
    const { manifest, source } = await resolveProjectOrFile();
    if (!manifest && !source) {
      cachedTrace = groupTraceRows(null);
      cachedAudit = undefined;
      traceEmitter.fire();
      auditEmitter.fire();
      updateStatusBar();
      return;
    }
    try {
      const targetUri = manifest || source;
      const compiler = await resolveCompiler({ uri: targetUri, isUntitled: false }, context);
      const cwd = vscode.workspace.getWorkspaceFolder(targetUri)?.uri.fsPath || path.dirname(targetUri.fsPath);
      if (manifest) {
        const evidence = vscode.workspace.getConfiguration("salus.trace", manifest).get("evidenceFiles", []);
        const evArgs = [];
        for (const item of Array.isArray(evidence) ? evidence : []) {
          if (typeof item === "string" && item.trim()) {
            evArgs.push("--evidence", path.isAbsolute(item) ? item : path.resolve(path.dirname(manifest.fsPath), item));
          }
        }
        const traceRes = await runCli(compiler, ["trace", "--json", ...evArgs, manifest.fsPath], cwd);
        if (traceRes.stdout.trim()) {
          try { cachedTrace = groupTraceRows(JSON.parse(traceRes.stdout)); } catch {}
        }
      } else {
        const traceRes = await runCli(compiler, ["trace", "--json", source.fsPath], cwd);
        if (traceRes.stdout.trim()) {
          try { cachedTrace = groupTraceRows(JSON.parse(traceRes.stdout)); } catch {}
        }
      }
      const auditTarget = manifest || source;
      let auditRes = await runCli(compiler, ["audit", "--json", auditTarget.fsPath], cwd);
      if (auditRes.code !== 0 && !auditRes.stdout.trim() && auditTarget.path.endsWith(".sal")) {
        auditRes = await runCli(compiler, ["audit", "--json", "--library", auditTarget.fsPath], cwd);
      }
      if (auditRes.stdout.trim()) {
        try { cachedAudit = splitAuditByScope(JSON.parse(auditRes.stdout)); } catch {}
      }
    } catch {}
    traceEmitter.fire();
    auditEmitter.fire();
    updateStatusBar();
  }

  let traceInitialized = false;
  let auditInitialized = false;

  const traceProvider = {
    onDidChangeTreeData: traceEmitter.event,
    getTreeItem(element) { return element; },
    async getChildren(element) {
      if (!vscode.workspace.isTrusted) return [];
      if (!element) {
        if (!traceInitialized) {
          traceInitialized = true;
          await refreshViews();
        }
        const items = [];
        for (const err of cachedTrace.errors) {
          const item = new vscode.TreeItem(
            `[${err.code}] ${err.id || path.basename(err.file || "")}: ${err.message}`,
            vscode.TreeItemCollapsibleState.None
          );
          item.iconPath = new vscode.ThemeIcon("error");
          item.description = err.file ? `${path.basename(err.file)}:${err.line}` : "";
          item.command = openLocationCommand(vscode, err.file, err.line, err.column);
          items.push(item);
        }
        for (const row of cachedTrace.rows) {
          const hasKids = row.implementations.length || row.tests.length || row.evidence.length || row.inventory;
          const item = new vscode.TreeItem(
            row.id,
            hasKids ? vscode.TreeItemCollapsibleState.Collapsed : vscode.TreeItemCollapsibleState.None
          );
          item.iconPath = new vscode.ThemeIcon(
            row.status === "traced" ? "pass" : row.status === "untested" ? "warning" : "error"
          );
          item.description = `${row.implementations.length} impl, ${row.tests.length} tests` +
            (row.hazard ? ` | ${row.hazard}` : "");
          item.rowData = row;
          items.push(item);
        }
        return items;
      }
      if (element.rowData) {
        const row = element.rowData;
        const children = [];
        if (row.inventory) {
          const inv = new vscode.TreeItem(t("Requirement Definition"), vscode.TreeItemCollapsibleState.None);
          inv.iconPath = new vscode.ThemeIcon("file-text");
          inv.description = `${path.basename(row.inventory.file || "")}:${row.inventory.line}`;
          inv.command = openLocationCommand(vscode, row.inventory.file, row.inventory.line, row.inventory.column);
          children.push(inv);
        }
        for (const impl of row.implementations) {
          const leaf = new vscode.TreeItem(`fn ${impl.name}`, vscode.TreeItemCollapsibleState.None);
          leaf.iconPath = new vscode.ThemeIcon("symbol-function");
          leaf.description = `${path.basename(impl.file || "")}:${impl.line}`;
          leaf.command = openLocationCommand(vscode, impl.file, impl.line, impl.column);
          children.push(leaf);
        }
        for (const testCase of row.tests) {
          const badge = testCase.test_id ? `[${testCase.test_id}] ` : "";
          const leaf = new vscode.TreeItem(`${badge}${testCase.name}`, vscode.TreeItemCollapsibleState.None);
          leaf.iconPath = new vscode.ThemeIcon("beaker");
          leaf.description = `${path.basename(testCase.file || "")}:${testCase.line}`;
          leaf.command = openLocationCommand(vscode, testCase.file, testCase.line, testCase.column);
          children.push(leaf);
        }
        for (const ev of row.evidence) {
          const leaf = new vscode.TreeItem(
            `${ev.id || ev.suite || "evidence"}: ${ev.status || "unknown"}`,
            vscode.TreeItemCollapsibleState.None
          );
          leaf.iconPath = new vscode.ThemeIcon(ev.status === "passed" ? "pass" : "warning");
          leaf.description = ev.file ? path.basename(ev.file) : "";
          if (ev.file) leaf.command = openLocationCommand(vscode, ev.file, ev.line || 1, 1);
          children.push(leaf);
        }
        return children;
      }
      return [];
    }
  };

  const auditProvider = {
    onDidChangeTreeData: auditEmitter.event,
    getTreeItem(element) { return element; },
    async getChildren(element) {
      if (!vscode.workspace.isTrusted) return [];
      if (!element) {
        if (!auditInitialized) {
          auditInitialized = true;
          if (!traceInitialized) await refreshViews();
        }
        if (!cachedAudit) return [];
        const proj = new vscode.TreeItem(
          t("Project Scope ({0})", cachedAudit.counts.projectTotal),
          vscode.TreeItemCollapsibleState.Expanded
        );
        proj.scopeKey = "project";
        proj.iconPath = new vscode.ThemeIcon("shield");

        const std = new vscode.TreeItem(
          t("Stdlib Scope ({0})", cachedAudit.counts.stdlibTotal),
          vscode.TreeItemCollapsibleState.Collapsed
        );
        std.scopeKey = "stdlib";
        std.iconPath = new vscode.ThemeIcon("library");
        return [proj, std];
      }
      if (element.scopeKey && cachedAudit) {
        const bucket = cachedAudit[element.scopeKey];
        const defs = [
          ["unsafe_blocks", t("Unsafe Blocks ({0})", bucket.unsafe_blocks.length), "warning"],
          ["plaintext_allows", t("Plaintext Allows ({0})", bucket.plaintext_allows.length), "eye"],
          ["extern_functions", t("Extern Functions ({0})", bucket.extern_functions.length), "plug"],
          ["live_io_capabilities", t("Live I/O Capabilities ({0})", bucket.live_io_capabilities.length), "radio-tower"]
        ];
        return defs
          .filter(([k]) => bucket[k].length > 0)
          .map(([k, title, icon]) => {
            const cat = new vscode.TreeItem(title, vscode.TreeItemCollapsibleState.Collapsed);
            cat.categoryKey = k;
            cat.scopeKey = element.scopeKey;
            cat.iconPath = new vscode.ThemeIcon(icon);
            return cat;
          });
      }
      if (element.categoryKey && element.scopeKey && cachedAudit) {
        const items = cachedAudit[element.scopeKey][element.categoryKey] || [];
        return items.map(entry => {
          const name = entry.function || entry.name || entry.call || element.categoryKey;
          const leaf = new vscode.TreeItem(name, vscode.TreeItemCollapsibleState.None);
          leaf.description = `${path.basename(entry.file || "")}:${entry.line}` +
            (entry.may_block ? " [blocking]" : entry.rationale ? ` | ${entry.rationale}` : entry.reason ? ` | ${entry.reason}` : "");
          leaf.command = openLocationCommand(vscode, entry.file, entry.line, entry.column);
          leaf.iconPath = new vscode.ThemeIcon(entry.may_block ? "alert" : "circle-small-filled");
          return leaf;
        });
      }
      return [];
    }
  };

  const unsafeDeco = vscode.window.createTextEditorDecorationType({
    isWholeLine: true,
    borderWidth: "0 0 0 3px",
    borderStyle: "solid",
    borderColor: "rgba(245, 158, 11, 0.75)",
    overviewRulerColor: "rgba(245, 158, 11, 0.75)",
    overviewRulerLane: vscode.OverviewRulerLane.Right
  });
  const plaintextDeco = vscode.window.createTextEditorDecorationType({
    isWholeLine: true,
    borderWidth: "0 0 0 3px",
    borderStyle: "solid",
    borderColor: "rgba(56, 189, 248, 0.75)",
    overviewRulerColor: "rgba(56, 189, 248, 0.75)",
    overviewRulerLane: vscode.OverviewRulerLane.Right
  });

  function applyDecorations(editor) {
    if (!editor || typeof editor.setDecorations !== "function" || editor.document?.languageId !== "salus") return;
    const enabled = vscode.workspace.getConfiguration("salus.safetyDecorations", editor.document.uri).get("enabled", true);
    if (!enabled) {
      editor.setDecorations(unsafeDeco, []);
      editor.setDecorations(plaintextDeco, []);
      return;
    }
    const hits = findSafetyBoundaryLines(editor.document.getText());
    const unsafeRanges = [];
    const plainRanges = [];
    for (const hit of hits) {
      const range = new vscode.Range(hit.line, hit.startCol, hit.line, hit.endCol);
      const hoverMessage = hit.kind === "unsafe"
        ? t("Safety boundary: unsafe block requires documented safety review.")
        : t("Safety boundary: #[allow(plaintext)] suppresses PHI masking.");
      if (hit.kind === "unsafe") unsafeRanges.push({ range, hoverMessage });
      else plainRanges.push({ range, hoverMessage });
    }
    editor.setDecorations(unsafeDeco, unsafeRanges);
    editor.setDecorations(plaintextDeco, plainRanges);
  }

  async function requireTrustedTarget(arg) {
    if (!vscode.workspace.isTrusted) throw new Error(t("Salus programs can only run in a trusted workspace."));
    const uri = arg instanceof vscode.Uri ? arg : vscode.window.activeTextEditor?.document.uri;
    if (uri && (uri.path.endsWith(".salproj") || uri.path.endsWith(".sal"))) {
      return savedSource(uri, uri.path.endsWith(".salproj") ? "salus-project" : "salus");
    }
    const found = await vscode.workspace.findFiles("**/*.salproj", "**/{.git,.salus-build,node_modules}/**");
    if (found.length === 1) return savedSource(found[0], "salus-project");
    if (found.length > 1) {
      const pick = await vscode.window.showQuickPick(
        found.map(u => ({ label: vscode.workspace.asRelativePath(u, false), uri: u })),
        { title: t("Select Salus Project Manifest") }
      );
      return pick ? savedSource(pick.uri, "salus-project") : undefined;
    }
    throw new Error(t("Open a Salus source or .salproj file first."));
  }

  async function showJsonOutput(content) {
    const doc = await vscode.workspace.openTextDocument({ content, language: "json" });
    return vscode.window.showTextDocument(doc, vscode.ViewColumn.Beside);
  }

  context.subscriptions.push(
    output,
    statusBar,
    unsafeDeco,
    plaintextDeco,
    traceEmitter,
    auditEmitter,
    vscode.window.registerTreeDataProvider("salus.traceabilityView", traceProvider),
    vscode.window.registerTreeDataProvider("salus.auditView", auditProvider),
    vscode.window.onDidChangeActiveTextEditor(editor => {
      updateStatusBar();
      applyDecorations(editor);
    }),
    vscode.workspace.onDidChangeTextDocument(event => {
      const active = vscode.window.activeTextEditor;
      if (active && active.document === event.document) applyDecorations(active);
    }),
    vscode.workspace.onDidChangeConfiguration(e => {
      if (e.affectsConfiguration("salus.safetyDecorations")) {
        for (const editor of vscode.window.visibleTextEditors || []) applyDecorations(editor);
      }
    }),
    vscode.commands.registerCommand("salus.refreshSafetyViews", async () => {
      traceInitialized = true;
      auditInitialized = true;
      await refreshViews();
    }),
    vscode.commands.registerCommand("salus.generateSbom", async arg => {
      try {
        const targetUri = await requireTrustedTarget(arg);
        if (!targetUri) return;
        const fmt = await vscode.window.showQuickPick(
          [{ label: "cyclonedx", description: "CycloneDX JSON" }, { label: "spdx", description: "SPDX JSON" }],
          { title: t("Select SBOM Format") }
        );
        if (!fmt) return;
        const compiler = await resolveCompiler({ uri: targetUri, isUntitled: false }, context);
        const res = await runCli(compiler, ["sbom", "--json", "--format", fmt.label, targetUri.fsPath], path.dirname(targetUri.fsPath));
        if (res.code !== 0) throw new Error(res.stderr.trim() || t("Failed to generate SBOM."));
        return showJsonOutput(res.stdout);
      } catch (e) { vscode.window.showErrorMessage(e.message); }
    }),
    vscode.commands.registerCommand("salus.generateProvenance", async arg => {
      try {
        const targetUri = await requireTrustedTarget(arg);
        if (!targetUri) return;
        let defaultUri;
        if (targetUri.path.endsWith(".salproj")) {
          try {
            const info = await projectInfo(targetUri, context);
            const guess = path.join(path.dirname(targetUri.fsPath), ".salus-build", path.basename(targetUri.fsPath, ".salproj"));
            if (fs.existsSync(guess)) defaultUri = vscode.Uri.file(guess);
            else if (info.entry) {
              const eGuess = path.join(path.dirname(info.entry.fsPath), ".salus-build", path.basename(info.entry.fsPath, ".sal"));
              if (fs.existsSync(eGuess)) defaultUri = vscode.Uri.file(eGuess);
            }
          } catch {}
        }
        const picked = await vscode.window.showOpenDialog({
          canSelectFiles: true,
          canSelectFolders: false,
          canSelectMany: false,
          defaultUri,
          title: t("Select Built Salus Binary for Provenance")
        });
        if (!picked?.length) return;
        const compiler = await resolveCompiler({ uri: targetUri, isUntitled: false }, context);
        const res = await runCli(
          compiler,
          ["provenance", "-b", picked[0].fsPath, "--json", targetUri.fsPath],
          path.dirname(targetUri.fsPath)
        );
        if (res.code !== 0) throw new Error(res.stderr.trim() || t("Failed to generate provenance attestation."));
        return showJsonOutput(res.stdout);
      } catch (e) { vscode.window.showErrorMessage(e.message); }
    }),
    vscode.commands.registerCommand("salus.verifyBinary", async () => {
      try {
        if (!vscode.workspace.isTrusted) throw new Error(t("Salus programs can only run in a trusted workspace."));
        const binPick = await vscode.window.showOpenDialog({
          canSelectFiles: true, canSelectFolders: false, canSelectMany: false,
          title: t("Select Binary to Verify")
        });
        if (!binPick?.length) return;
        const provPick = await vscode.window.showOpenDialog({
          canSelectFiles: true, canSelectFolders: false, canSelectMany: false,
          filters: { JSON: ["json"] },
          title: t("Select Provenance JSON File")
        });
        if (!provPick?.length) return;
        const policy = await vscode.window.showQuickPick(
          [{ label: "fail-closed", description: "Strict verification" }, { label: "degraded", description: "Report mismatches as degraded" }],
          { title: t("Select Binary Verification Policy") }
        );
        if (!policy) return;
        const compiler = await resolveCompiler({ uri: binPick[0], isUntitled: false }, context);
        const res = await runCli(
          compiler,
          ["verify-binary", "--provenance", provPick[0].fsPath, "--policy", policy.label, binPick[0].fsPath],
          path.dirname(binPick[0].fsPath)
        );
        output.appendLine(`verify-binary (${policy.label}): ${binPick[0].fsPath}`);
        if (res.stdout) output.appendLine(res.stdout.trimEnd());
        if (res.stderr) output.appendLine(res.stderr.trimEnd());
        output.show(true);
        if (res.code === 0) vscode.window.showInformationMessage(t("Binary provenance verification passed."));
        else vscode.window.showErrorMessage(t("Binary provenance verification failed. Check Salus Safety output."));
      } catch (e) { vscode.window.showErrorMessage(e.message); }
    }),
    vscode.commands.registerCommand("salus.sealDiagnostics", async () => {
      try {
        if (!vscode.workspace.isTrusted) throw new Error(t("Salus programs can only run in a trusted workspace."));
        const inputPick = await vscode.window.showOpenDialog({
          canSelectFiles: true, canSelectFolders: false, canSelectMany: false,
          title: t("Select Diagnostic Input File to Seal")
        });
        if (!inputPick?.length) return;
        const consent = await vscode.window.showInputBox({
          title: t("Consent ID"), prompt: t("Enter consent ID required for sealed diagnostics")
        });
        if (!consent) return;
        const retention = await vscode.window.showInputBox({
          title: t("Retention Days (1-90)"), value: "30",
          validateInput: v => /^[1-9]\d?$/.test(v.trim()) && Number(v.trim()) <= 90 ? undefined : t("Enter an integer from 1 to 90.")
        });
        if (!retention) return;
        const channel = await vscode.window.showQuickPick(["diag", "ops", "audit", "security"], { title: t("Select Diagnostic Channel") });
        if (!channel) return;
        const keyPick = await vscode.window.showOpenDialog({
          canSelectFiles: true, canSelectFolders: false, canSelectMany: false,
          title: t("Select Key File (Cancel to use SALUS_SEAL_KEY env)")
        });
        const outPick = await vscode.window.showSaveDialog({
          defaultUri: vscode.Uri.file(inputPick[0].fsPath + ".seal"),
          title: t("Save Sealed Diagnostic Bundle")
        });
        if (!outPick) return;
        const args = ["seal", "--consent", consent.trim(), "--retention", retention.trim(), "--channel", channel];
        if (keyPick?.length) args.push("--key-file", keyPick[0].fsPath);
        args.push("-o", outPick.fsPath, inputPick[0].fsPath);
        const compiler = await resolveCompiler({ uri: inputPick[0], isUntitled: false }, context);
        const res = await runCli(compiler, args, path.dirname(inputPick[0].fsPath));
        if (res.code !== 0) throw new Error(res.stderr.trim() || t("Failed to seal diagnostic bundle."));
        vscode.window.showInformationMessage(t("Sealed diagnostic bundle saved: {0}", outPick.fsPath));
      } catch (e) { vscode.window.showErrorMessage(e.message); }
    }),
    vscode.commands.registerCommand("salus.unsealDiagnostics", async arg => {
      try {
        if (!vscode.workspace.isTrusted) throw new Error(t("Salus programs can only run in a trusted workspace."));
        const bundleUri = arg instanceof vscode.Uri ? arg : (await vscode.window.showOpenDialog({
          canSelectFiles: true, canSelectFolders: false, canSelectMany: false,
          title: t("Select Sealed Diagnostic Bundle to Unseal")
        }))?.[0];
        if (!bundleUri) return;
        const mode = await vscode.window.showQuickPick(
          [{ label: "full", description: "Unseal payload" }, { label: "meta-only", description: "Inspect sealed metadata only (--meta-only)" }],
          { title: t("Select Unseal Mode") }
        );
        if (!mode) return;
        const keyPick = await vscode.window.showOpenDialog({
          canSelectFiles: true, canSelectFolders: false, canSelectMany: false,
          title: t("Select Key File (Cancel to use SALUS_SEAL_KEY env)")
        });
        const args = ["unseal"];
        if (keyPick?.length) args.push("--key-file", keyPick[0].fsPath);
        if (mode.label === "meta-only") args.push("--meta-only");
        args.push(bundleUri.fsPath);
        const compiler = await resolveCompiler({ uri: bundleUri, isUntitled: false }, context);
        const res = await runCli(compiler, args, path.dirname(bundleUri.fsPath));
        if (res.code !== 0) throw new Error(res.stderr.trim() || t("Failed to unseal diagnostic bundle."));
        output.appendLine(`unseal (${mode.label}): ${bundleUri.fsPath}`);
        output.appendLine(res.stdout.trimEnd());
        output.show(true);
      } catch (e) { vscode.window.showErrorMessage(e.message); }
    })
  );

  for (const editor of vscode.window.visibleTextEditors || []) applyDecorations(editor);
  updateStatusBar();

  return {
    getTraceRow: id => cachedTrace.rows.find(r => r.id === id),
    refresh: refreshViews
  };
}

module.exports = {
  groupTraceRows,
  splitAuditByScope,
  findSafetyBoundaryLines,
  activateSafetyViews
};
