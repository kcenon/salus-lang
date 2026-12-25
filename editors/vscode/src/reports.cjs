const fsSync = require("node:fs");
const fs = require("node:fs/promises");
const path = require("node:path");

const exe = process.platform === "win32" ? ".exe" : "";

const REPORT_CANDIDATES = [
  { file: "build-report.html", label: "Build Report (HTML)", kind: "html" },
  { file: "verification-report.html", label: "Verification Report (HTML)", kind: "html" },
  { file: "build-report.md", label: "Build Report (Markdown)", kind: "markdown" },
  { file: "verification-report.md", label: "Verification Report (Markdown)", kind: "markdown" },
  { file: "build-report.json", label: "Build Report (JSON)", kind: "json" },
  { file: "verification-report.json", label: "Verification Report (JSON)", kind: "json" },
  { file: "sbom.cdx.json", label: "CycloneDX SBOM (JSON)", kind: "json" },
  { file: "audit.json", label: "Safety Audit (JSON)", kind: "json" },
  { file: "trace.json", label: "Requirement Traceability (JSON)", kind: "json" },
  { file: "provenance.json", label: "Supply Chain Provenance (JSON)", kind: "json" },
  { file: "tests.json", label: "Test Results (JSON)", kind: "json" },
  { file: "coverage-matrix.json", label: "Coverage Matrix (JSON)", kind: "json" },
  { file: "coverage.json", label: "Coverage Summary (JSON)", kind: "json" }
];

// Enforce strict offline CSP and strip any script tags before rendering in VS Code Webview.
function sanitizeReportHtml(html) {
  if (typeof html !== "string") return "";
  const stripped = html
    .replace(/<script\b[^>]*>[\s\S]*?<\/script>/gi, "")
    .replace(/<script\b[^>]*\/?>/gi, "")
    .replace(/<meta\b[^>]*http-equiv\s*=\s*["']?Content-Security-Policy["']?[^>]*>/gi, "");
  const csp = '<meta http-equiv="Content-Security-Policy" content="default-src \'none\'; style-src \'unsafe-inline\'; img-src data:;">';
  if (/<head\b[^>]*>/i.test(stripped)) {
    return stripped.replace(/<head\b[^>]*>/i, match => `${match}\n${csp}`);
  }
  return `<!DOCTYPE html><html><head>${csp}</head><body>${stripped}</body></html>`;
}

function findReportsInDir(dir) {
  if (!dir) return [];
  const items = [];
  for (const spec of REPORT_CANDIDATES) {
    const full = path.join(dir, spec.file);
    try {
      if (fsSync.existsSync(full) && fsSync.statSync(full).isFile()) {
        items.push({ ...spec, path: full, dir });
      }
    } catch {}
  }
  return items;
}

function discoverProjectReports(projectDir, configuredReportDir) {
  const dirs = [];
  const pushDir = candidate => {
    if (!candidate) return;
    const resolved = path.resolve(candidate);
    if (!dirs.includes(resolved)) dirs.push(resolved);
  };
  pushDir(configuredReportDir);
  if (projectDir) {
    pushDir(path.join(projectDir, "dist", "report"));
    pushDir(path.join(projectDir, "dist", "verify-report"));
    pushDir(path.join(projectDir, "report"));
    pushDir(projectDir);
  }
  const seenFiles = new Set();
  const discovered = [];
  for (const dir of dirs) {
    for (const item of findReportsInDir(dir)) {
      if (!seenFiles.has(item.path)) {
        seenFiles.add(item.path);
        discovered.push(item);
      }
    }
  }
  return discovered;
}

function activateReports(context) {
  const vscode = require("vscode");
  const { resolveClang, savedSource, projectInfo } = require("./compiler.cjs");
  const { findProject } = require("./lint.cjs");
  const { createSalusTask, startTask } = require("./tasks.cjs");
  const { buildProfileArgs } = require("./task-provider.cjs");
  const { t } = require("./i18n.cjs");
  const { resolveCompiler } = require("./compiler.cjs");

  const panels = new Map();

  function openHtmlPanel(filePath) {
    const existing = panels.get(filePath);
    if (existing) {
      existing.webview.html = sanitizeReportHtml(fsSync.readFileSync(filePath, "utf8"));
      existing.reveal(vscode.ViewColumn.Beside);
      return existing;
    }
    const panel = vscode.window.createWebviewPanel(
      "salusReport",
      path.basename(filePath),
      vscode.ViewColumn.Beside,
      { enableScripts: false, localResourceRoots: [] }
    );
    panels.set(filePath, panel);
    panel.onDidDispose(() => panels.delete(filePath));
    panel.webview.html = sanitizeReportHtml(fsSync.readFileSync(filePath, "utf8"));
    return panel;
  }

  async function resolveManifestUri(arg) {
    if (!vscode.workspace.isTrusted) {
      throw new Error(t("Salus programs can only run in a trusted workspace."));
    }
    const candidate = arg instanceof vscode.Uri ? arg : vscode.window.activeTextEditor?.document.uri;
    if (candidate && candidate.path.endsWith(".salproj")) {
      return savedSource(candidate, "salus-project");
    }
    if (candidate && candidate.path.endsWith(".sal") && ["file", "vscode-remote"].includes(candidate.scheme)) {
      const saved = await savedSource(candidate, "salus");
      if (!saved) return undefined;
      const compiler = await resolveCompiler({ uri: saved, isUntitled: false }, context);
      const top = vscode.workspace.getWorkspaceFolder(saved)?.uri.fsPath;
      const owned = await findProject(compiler, saved.fsPath, top);
      if (owned?.manifest) return saved.with({ path: vscode.Uri.file(owned.manifest).path });
    }
    const found = await vscode.workspace.findFiles("**/*.salproj", "**/{.git,.salus-build,node_modules}/**");
    if (!found.length) throw new Error(t("Open or create a .salproj file to run project commands."));
    if (found.length === 1) return savedSource(found[0], "salus-project");
    const pick = await vscode.window.showQuickPick(
      found.map(u => ({ label: vscode.workspace.asRelativePath(u, false), uri: u })),
      { title: t("Select Salus Project Manifest") }
    );
    return pick ? savedSource(pick.uri, "salus-project") : undefined;
  }

  async function buildOrVerifyProject(arg, mode) {
    const projectUri = await resolveManifestUri(arg);
    if (!projectUri) return;
    const info = await projectInfo(projectUri, context);
    const projectDir = path.dirname(projectUri.fsPath);
    const stem = path.basename(projectUri.fsPath, ".salproj") || "project";
    const defaultReportDir = info.report?.fsPath || path.join(projectDir, "dist", mode === "build" ? "report" : "verify-report");
    const clang = await resolveClang(projectUri);
    const target = {
      uri: projectUri,
      source: projectUri.fsPath,
      compiler: info.compiler,
      name: path.basename(projectUri.fsPath),
      cwd: projectDir,
      scope: vscode.workspace.getWorkspaceFolder(projectUri) || vscode.TaskScope.Global
    };

    let args, label, targetHtml;
    if (mode === "build") {
      const buildDir = path.join(projectDir, ".salus-build");
      await fs.mkdir(buildDir, { recursive: true });
      const outBin = path.join(buildDir, stem + exe);
      const buildCfg = vscode.workspace.getConfiguration("salus.build", projectUri);
      const configuredReportDir = buildCfg.get("reportDir", "");
      const effectiveReportDir = configuredReportDir
        ? (path.isAbsolute(configuredReportDir) ? configuredReportDir : path.resolve(projectDir, configuredReportDir))
        : defaultReportDir;
      const effectiveFormat = buildCfg.get("reportFormat", "") || "all";
      const configuredProfile = buildCfg.get("profile", "debug");
      const extraArgs = buildProfileArgs({
        profile: configuredProfile,
        safetyClass: buildCfg.get("safetyClass", ""),
        backend: buildCfg.get("backend", ""),
        verifyReproducible: buildCfg.get("verifyReproducible", false),
        strictReport: buildCfg.get("strictReport", false)
      }, projectDir);
      args = [
        "build",
        "-o",
        outBin,
        ...extraArgs,
        ...(configuredReportDir ? ["--report", effectiveReportDir] : (info.report ? [] : ["--report", defaultReportDir])),
        "--report-format",
        effectiveFormat,
        projectUri.fsPath
      ];
      label = t("Build Project");
      targetHtml = path.join(effectiveReportDir, "build-report.html");
    } else {
      args = ["verify", ...(info.report ? [] : ["--report", defaultReportDir]),
        "--report-format", "all", projectUri.fsPath];
      label = t("Verify Project");
      targetHtml = path.join(defaultReportDir, "verification-report.html");
    }

    const job = await startTask(createSalusTask(target, label, info.compiler, args, { build: mode === "build", clang }));
    const code = await job.done;
    const reportExists = fsSync.existsSync(targetHtml);
    if (code === 0) {
      if (reportExists) {
        const choice = await vscode.window.showInformationMessage(
          t("{0} succeeded. Offline report generated.", label),
          t("Open Report")
        );
        if (choice === t("Open Report")) openHtmlPanel(targetHtml);
      } else {
        vscode.window.showInformationMessage(t("{0} succeeded.", label));
      }
      return;
    }
    if (reportExists) {
      const choice = await vscode.window.showErrorMessage(
        t("{0} failed (exit code {1}). Check the report and terminal.", label, code),
        t("Open Report")
      );
      if (choice === t("Open Report")) openHtmlPanel(targetHtml);
    } else {
      vscode.window.showErrorMessage(t("{0} failed (exit code {1}). Check the task terminal.", label, code));
    }
  }

  async function openReport(arg) {
    if (arg instanceof vscode.Uri && ["file", "vscode-remote"].includes(arg.scheme)) {
      if (arg.path.endsWith(".html")) return openHtmlPanel(arg.fsPath);
      if (arg.path.endsWith(".json") || arg.path.endsWith(".md")) {
        const doc = await vscode.workspace.openTextDocument(arg);
        return vscode.window.showTextDocument(doc, vscode.ViewColumn.Beside);
      }
    }
    let projectDir, configuredReportDir;
    const candidate = arg instanceof vscode.Uri ? arg : vscode.window.activeTextEditor?.document.uri;
    if (candidate?.path.endsWith(".salproj") && ["file", "vscode-remote"].includes(candidate.scheme)) {
      projectDir = path.dirname(candidate.fsPath);
      try { configuredReportDir = (await projectInfo(candidate, context)).report?.fsPath; } catch {}
    } else if (vscode.workspace.workspaceFolders?.length) {
      projectDir = vscode.workspace.workspaceFolders[0].uri.fsPath;
      const manifests = await vscode.workspace.findFiles("**/*.salproj", "**/{.git,.salus-build,node_modules}/**");
      if (manifests.length === 1) {
        projectDir = path.dirname(manifests[0].fsPath);
        try { configuredReportDir = (await projectInfo(manifests[0], context)).report?.fsPath; } catch {}
      }
    } else if (candidate && ["file", "vscode-remote"].includes(candidate.scheme)) {
      projectDir = path.dirname(candidate.fsPath);
    }
    const reports = discoverProjectReports(projectDir, configuredReportDir);
    if (!reports.length) {
      vscode.window.showInformationMessage(t("No generated Salus reports found. Run Build Project or Verify Project first."));
      return;
    }
    const picked = await vscode.window.showQuickPick(
      reports.map(r => ({
        label: r.label,
        description: projectDir ? path.relative(projectDir, r.path) : r.path,
        report: r
      })),
      { title: t("Open Salus Report") }
    );
    if (!picked) return;
    if (picked.report.kind === "html") return openHtmlPanel(picked.report.path);
    const doc = await vscode.workspace.openTextDocument(vscode.Uri.file(picked.report.path));
    return vscode.window.showTextDocument(doc, vscode.ViewColumn.Beside);
  }

  context.subscriptions.push(
    vscode.commands.registerCommand("salus.buildProject", arg => buildOrVerifyProject(arg, "build")
      .catch(err => vscode.window.showErrorMessage(err.message))),
    vscode.commands.registerCommand("salus.verifyProjectWithReport", arg => buildOrVerifyProject(arg, "verify")
      .catch(err => vscode.window.showErrorMessage(err.message))),
    vscode.commands.registerCommand("salus.openReport", arg => openReport(arg)
      .catch(err => vscode.window.showErrorMessage(err.message)))
  );
}

module.exports = {
  REPORT_CANDIDATES,
  sanitizeReportHtml,
  findReportsInDir,
  discoverProjectReports,
  activateReports
};
