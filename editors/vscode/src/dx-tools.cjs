const { execFile } = require("node:child_process");
const fs = require("node:fs");
const path = require("node:path");

const NEW_TEMPLATES = ["basic", "minimal", "service", "gateway"];
const NEW_BACKENDS = ["standalone", "kcenon"];
const PKG_SUBCOMMANDS = ["tree", "list", "verify", "lock", "add", "remove", "update", "install", "vendor"];

function buildNewProjectArgs({ template = "basic", backend = "standalone", targetDir }) {
  if (!NEW_TEMPLATES.includes(template)) {
    throw new Error(`Invalid project template: ${template}`);
  }
  if (!NEW_BACKENDS.includes(backend)) {
    throw new Error(`Invalid runtime backend: ${backend}`);
  }
  if (!targetDir || typeof targetDir !== "string") {
    throw new Error("Target directory is required.");
  }
  return ["new", "--template", template, "--backend", backend, targetDir];
}

function resolvePkgTargetPath(folderPath) {
  if (!folderPath || typeof folderPath !== "string") return "";
  try {
    const entries = fs.readdirSync(folderPath, { withFileTypes: true });
    const projs = entries.filter(e => e.isFile() && e.name.endsWith(".salproj")).map(e => e.name).sort();
    if (projs.length > 0) return path.join(folderPath, projs[0]);
  } catch {}
  return path.join(folderPath, "salus.lock");
}

function buildPkgArgs(subcommand, targetPath, pkgArg) {
  if (!PKG_SUBCOMMANDS.includes(subcommand)) {
    throw new Error(`Unsupported salus pkg subcommand: ${subcommand}`);
  }
  const target = typeof targetPath === "string" ? targetPath.trim() : "";
  const extra = typeof pkgArg === "string" ? pkgArg.trim() : "";
  if (subcommand === "lock") {
    if (!extra) {
      throw new Error("Package spec is required for salus pkg lock.");
    }
    return ["pkg", "lock", "-o", target || "salus.lock", ...extra.split(/\s+/)];
  }
  if (!target) {
    throw new Error(`Project or lockfile path is required for salus pkg ${subcommand}.`);
  }
  if (subcommand === "add" || subcommand === "remove") {
    if (!extra) {
      throw new Error(`Package argument is required for salus pkg ${subcommand}.`);
    }
    return ["pkg", subcommand, target, extra];
  }
  if (subcommand === "update") {
    return extra ? ["pkg", "update", target, extra] : ["pkg", "update", target];
  }
  return ["pkg", subcommand, target];
}

function buildUnitsArgs({ mode, kind, value, unit, entry, allowAlias }) {
  if (mode === "format") {
    if (!value || !unit) throw new Error("Value and unit are required.");
    const args = ["units", "format"];
    if (kind === "dose" || kind === "measurement") args.push("--kind", kind);
    args.push(String(value).trim(), String(unit).trim());
    return args;
  }
  if (mode === "parse-entry") {
    if (!entry || !String(entry).trim()) throw new Error("Clinical unit entry is required.");
    const args = ["units", "parse-entry"];
    if (typeof allowAlias === "string" && allowAlias.trim()) args.push("--allow-alias", allowAlias.trim());
    args.push(String(entry).trim());
    return args;
  }
  throw new Error(`Unsupported units mode: ${mode}`);
}

function execCli(executable, args, cwd) {
  return new Promise(resolve => {
    execFile(
      executable,
      args,
      { encoding: "utf8", cwd, timeout: 15000, maxBuffer: 8 * 1024 * 1024, windowsHide: true },
      (error, stdout, stderr) => resolve({ code: error ? (typeof error.code === "number" ? error.code : 1) : 0, stdout, stderr })
    );
  });
}

function activateDxTools(context) {
  const vscode = require("vscode");
  const { resolveCompiler, savedSource } = require("./compiler.cjs");
  const { t } = require("./i18n.cjs");

  const output = vscode.window.createOutputChannel(t("Salus DX"));

  const docProvider = vscode.workspace.registerTextDocumentContentProvider("salus-doc", {
    async provideTextDocumentContent(uri) {
      const target = uri.query ? decodeURIComponent(uri.query) : uri.fsPath;
      const compiler = await resolveCompiler({ uri: vscode.Uri.file(target), isUntitled: false }, context);
      const res = await execCli(compiler, ["doc", "--markdown", target], path.dirname(target));
      if (res.code !== 0) {
        return `# Documentation Error\n\n\`\`\`\n${res.stderr || res.stdout}\n\`\`\`\n`;
      }
      return res.stdout || `# ${path.basename(target)}\n\n_(No exported documentation comments found.)_\n`;
    }
  });

  context.subscriptions.push(
    output,
    docProvider,
    vscode.commands.registerCommand("salus.newProject", async () => {
      try {
        if (!vscode.workspace.isTrusted) throw new Error(t("Salus programs can only run in a trusted workspace."));
        const template = await vscode.window.showQuickPick(NEW_TEMPLATES, { title: t("Select Project Template") });
        if (!template) return;
        const backend = await vscode.window.showQuickPick(NEW_BACKENDS, { title: t("Select Runtime Backend") });
        if (!backend) return;
        const parentPick = await vscode.window.showOpenDialog({
          canSelectFiles: false, canSelectFolders: true, canSelectMany: false,
          title: t("Select Parent Folder for New Salus Project")
        });
        if (!parentPick?.length) return;
        const name = await vscode.window.showInputBox({
          title: t("New Salus Project Name"),
          prompt: t("Enter folder name to create"),
          validateInput: v => !v.trim() || /[\\/]/.test(v) ? t("Enter a valid folder name.") : undefined
        });
        if (!name) return;
        const targetDir = path.join(parentPick[0].fsPath, name.trim());
        const compiler = await resolveCompiler(undefined, context);
        const args = buildNewProjectArgs({ template, backend, targetDir });
        const res = await execCli(compiler, args, parentPick[0].fsPath);
        if (res.code !== 0) throw new Error(res.stderr.trim() || t("Failed to create Salus project."));
        const choice = await vscode.window.showInformationMessage(
          t("Created Salus project at {0}", targetDir),
          t("Open Folder")
        );
        if (choice === t("Open Folder")) {
          await vscode.commands.executeCommand("vscode.openFolder", vscode.Uri.file(targetDir));
        }
      } catch (e) { vscode.window.showErrorMessage(e.message); }
    }),
    vscode.commands.registerCommand("salus.pkgCommand", async () => {
      try {
        if (!vscode.workspace.isTrusted) throw new Error(t("Salus programs can only run in a trusted workspace."));
        const folders = vscode.workspace.workspaceFolders || [];
        if (!folders.length) throw new Error(t("Open a workspace folder to manage packages."));
        const folder = folders.length > 1
          ? await vscode.window.showWorkspaceFolderPick({ placeHolder: t("Open a workspace folder to manage packages.") })
          : folders[0];
        if (!folder) return;
        const sub = await vscode.window.showQuickPick(PKG_SUBCOMMANDS, { title: t("Select Salus Package Subcommand") });
        if (!sub) return;
        const targetPath = sub === "lock"
          ? path.join(folder.uri.fsPath, "salus.lock")
          : resolvePkgTargetPath(folder.uri.fsPath);
        let extra;
        if (sub === "add" || sub === "lock" || sub === "remove") {
          extra = await vscode.window.showInputBox({
            title: t("Package Name or Local Path"),
            prompt: t("Enter package name or path for salus pkg {0}", sub)
          });
          if (!extra || !extra.trim()) return;
        } else if (sub === "update") {
          extra = await vscode.window.showInputBox({
            title: t("Package Name or Local Path"),
            prompt: t("Enter package name or path for salus pkg {0}", sub)
          });
          if (extra === undefined) return;
        }
        const compiler = await resolveCompiler({ uri: folder.uri, isUntitled: false }, context);
        const args = buildPkgArgs(sub, targetPath, extra);
        const res = await execCli(compiler, args, folder.uri.fsPath);
        output.appendLine(`$ salus ${args.join(" ")}`);
        if (res.stdout) output.appendLine(res.stdout.trimEnd());
        if (res.stderr) output.appendLine(res.stderr.trimEnd());
        output.show(true);
        if (res.code !== 0) vscode.window.showErrorMessage(t("salus pkg {0} failed. Check Salus DX output.", sub));
        else vscode.window.showInformationMessage(t("salus pkg {0} completed.", sub));
      } catch (e) { vscode.window.showErrorMessage(e.message); }
    }),
    vscode.commands.registerCommand("salus.previewDocs", async arg => {
      try {
        if (!vscode.workspace.isTrusted) throw new Error(t("Salus programs can only run in a trusted workspace."));
        const target = arg instanceof vscode.Uri ? arg : vscode.window.activeTextEditor?.document.uri;
        if (!target || !["file", "vscode-remote"].includes(target.scheme)) {
          throw new Error(t("Open a Salus file to preview generated docs."));
        }
        if (target.path.endsWith(".sal")) await savedSource(target, "salus");
        const docUri = vscode.Uri.parse(
          `salus-doc:/${path.basename(target.fsPath)}.md?${encodeURIComponent(target.fsPath)}`
        );
        await vscode.commands.executeCommand("markdown.showPreviewToSide", docUri);
      } catch (e) { vscode.window.showErrorMessage(e.message); }
    }),
    vscode.commands.registerCommand("salus.checkUnits", async () => {
      try {
        const mode = await vscode.window.showQuickPick(
          [
            { label: "format", description: "Format a numeric value + unit (salus units format)" },
            { label: "parse-entry", description: "Parse a clinical unit entry string (salus units parse-entry)" }
          ],
          { title: t("Select Salus Units Operation") }
        );
        if (!mode) return;
        let args;
        if (mode.label === "format") {
          const kind = await vscode.window.showQuickPick(["default", "dose", "measurement"], { title: t("Unit Kind (Optional)") });
          if (!kind) return;
          const value = await vscode.window.showInputBox({
            title: t("Numeric Value"), prompt: t("Enter numeric value (e.g. 500)")
          });
          if (!value) return;
          const unit = await vscode.window.showInputBox({
            title: t("Unit Symbol"), prompt: t("Enter unit symbol (e.g. mg, mm[Hg])")
          });
          if (!unit) return;
          args = buildUnitsArgs({ mode: "format", kind: kind === "default" ? undefined : kind, value, unit });
        } else {
          const entry = await vscode.window.showInputBox({
            title: t("Clinical Unit Entry"), prompt: t("Enter value and unit (e.g. 500 mg)")
          });
          if (!entry) return;
          args = buildUnitsArgs({ mode: "parse-entry", entry });
        }
        const compiler = await resolveCompiler(vscode.window.activeTextEditor?.document, context);
        const res = await execCli(compiler, args, vscode.workspace.workspaceFolders?.[0]?.uri.fsPath || process.cwd());
        output.appendLine(`$ salus ${args.join(" ")}`);
        if (res.stdout) output.appendLine(res.stdout.trimEnd());
        if (res.stderr) output.appendLine(res.stderr.trimEnd());
        output.show(true);
        if (res.code !== 0) {
          vscode.window.showErrorMessage(res.stderr.trim() || t("Unit check failed."));
        } else if (res.stdout.trim()) {
          vscode.window.showInformationMessage(res.stdout.trim());
        }
      } catch (e) { vscode.window.showErrorMessage(e.message); }
    })
  );
}

module.exports = {
  NEW_TEMPLATES,
  NEW_BACKENDS,
  PKG_SUBCOMMANDS,
  resolvePkgTargetPath,
  buildNewProjectArgs,
  buildPkgArgs,
  buildUnitsArgs,
  activateDxTools
};
