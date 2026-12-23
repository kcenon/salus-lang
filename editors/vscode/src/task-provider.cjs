const path = require("node:path");

const SAFETY_CLASSES = new Set(["A", "B", "C"]);
const BACKENDS = new Set(["standalone", "kcenon"]);
const REPORT_FORMATS = new Set(["json", "markdown", "html", "both", "all"]);
const TEST_ENGINES = new Set(["ast", "mir", "native", "both"]);
const SUPPORTED_COMMANDS = new Set([
  "build",
  "verify",
  "test",
  "trace",
  "lint",
  "audit",
  "sbom",
  "provenance",
  "verify-binary"
]);

function readConfigValue(config, key, fallback) {
  if (!config) return fallback;
  if (typeof config.get === "function") return config.get(key, fallback);
  return Object.prototype.hasOwnProperty.call(config, key) ? config[key] : fallback;
}

function resolveRelativePath(raw, baseDir) {
  if (typeof raw !== "string") return "";
  const trimmed = raw.trim();
  if (!trimmed) return "";
  if (path.isAbsolute(trimmed)) return trimmed;
  return baseDir ? path.resolve(baseDir, trimmed) : trimmed;
}

// Convert salus.build.* settings or task definition fields into CLI flags.
// Default values intentionally emit zero extra flags so baseline task invocations remain unchanged.
function buildProfileArgs(config, baseDir = "") {
  const args = [];
  if (readConfigValue(config, "profile", "debug") === "release") {
    args.push("--release");
  }
  const safetyClass = readConfigValue(config, "safetyClass", "");
  if (typeof safetyClass === "string" && SAFETY_CLASSES.has(safetyClass)) {
    args.push("--safety-class", safetyClass);
  }
  const backend = readConfigValue(config, "backend", "");
  if (typeof backend === "string" && BACKENDS.has(backend)) {
    args.push("--backend", backend);
  }
  const reportDir = resolveRelativePath(readConfigValue(config, "reportDir", ""), baseDir);
  if (reportDir) {
    args.push("--report", reportDir);
  }
  const reportFormat = readConfigValue(config, "reportFormat", "");
  if (typeof reportFormat === "string" && REPORT_FORMATS.has(reportFormat)) {
    args.push("--report-format", reportFormat);
  }
  if (readConfigValue(config, "verifyReproducible", false) === true) {
    args.push("--verify-reproducible");
  }
  if (readConfigValue(config, "strictReport", false) === true) {
    args.push("--strict-report");
  }
  return args;
}

// Convert a declarative `tasks.json` ("type": "salus") task definition into CLI arguments.
function buildTaskArgs(definition, workspaceDir = "") {
  if (!definition || typeof definition.command !== "string" || !SUPPORTED_COMMANDS.has(definition.command)) {
    throw new Error(`Unsupported Salus task command: ${definition?.command || ""}`);
  }
  const cmd = definition.command;
  const args = [cmd];

  if (cmd === "build") {
    const outPath = resolveRelativePath(definition.output, workspaceDir);
    if (outPath) args.push("-o", outPath);
    args.push(...buildProfileArgs(definition, workspaceDir));
  } else if (cmd === "verify") {
    const reportDir = resolveRelativePath(definition.reportDir, workspaceDir);
    if (reportDir) args.push("--report", reportDir);
    if (typeof definition.reportFormat === "string" && REPORT_FORMATS.has(definition.reportFormat)) {
      args.push("--report-format", definition.reportFormat);
    }
    if (definition.verifyReproducible === true) args.push("--verify-reproducible");
  } else if (cmd === "test") {
    if (typeof definition.engines === "string" && TEST_ENGINES.has(definition.engines)) {
      args.push("--engines", definition.engines);
    }
  } else if (cmd === "audit") {
    if (typeof definition.backend === "string" && BACKENDS.has(definition.backend)) {
      args.push("--backend", definition.backend);
    }
    if (typeof definition.safetyClass === "string" && SAFETY_CLASSES.has(definition.safetyClass)) {
      args.push("--safety-class", definition.safetyClass);
    }
  } else if (cmd === "sbom" || cmd === "provenance") {
    if (typeof definition.backend === "string" && BACKENDS.has(definition.backend)) {
      args.push("--backend", definition.backend);
    }
  }

  if (Array.isArray(definition.args)) {
    for (const extra of definition.args) {
      if (typeof extra === "string" && extra.length) args.push(extra);
    }
  }

  const target = resolveRelativePath(definition.target, workspaceDir);
  if (target) args.push(target);
  return args;
}

function activateTaskProvider(context) {
  const vscode = require("vscode");
  const { resolveCompiler, resolveClang } = require("./compiler.cjs");
  const { taskProcess } = require("./task-process.cjs");
  const { t } = require("./i18n.cjs");

  function makeTask(definition, scope, label, cwd, compiler, clang, args) {
    const proc = taskProcess(compiler, args, cwd, clang);
    const task = new vscode.Task(
      definition,
      scope,
      label,
      "salus",
      new vscode.ProcessExecution(proc.command, proc.args, proc.options),
      ["$salus-compiler"]
    );
    if (definition.command === "build") {
      task.group = vscode.TaskGroup.Build;
    } else if (definition.command === "test" || definition.command === "verify") {
      task.group = vscode.TaskGroup.Test;
    }
    task.presentationOptions = {
      reveal: vscode.TaskRevealKind.Always,
      focus: false,
      panel: vscode.TaskPanelKind.Shared,
      clear: true
    };
    return task;
  }

  const provider = vscode.tasks.registerTaskProvider("salus", {
    async provideTasks() {
      if (!vscode.workspace.isTrusted) return [];
      const manifests = await vscode.workspace.findFiles(
        "**/*.salproj",
        "**/{.git,.salus-build,node_modules}/**"
      );
      const tasks = [];
      for (const uri of manifests) {
        if (!["file", "vscode-remote"].includes(uri.scheme)) continue;
        const folder = vscode.workspace.getWorkspaceFolder(uri);
        if (!folder) continue;
        const cwd = folder.uri?.fsPath || path.dirname(uri.fsPath);
        const rel = vscode.workspace.asRelativePath(uri, false);
        let compiler;
        try {
          compiler = await resolveCompiler({ uri, isUntitled: false }, context);
        } catch {
          continue;
        }
        const clang = await resolveClang(uri);
        const specs = [
          {
            label: t("Build Release ({0})", rel),
            def: { type: "salus", command: "build", target: rel, profile: "release", reportFormat: "all" }
          },
          {
            label: t("Verify Project ({0})", rel),
            def: { type: "salus", command: "verify", target: rel, reportFormat: "all" }
          },
          {
            label: t("Clinical Lint ({0})", rel),
            def: { type: "salus", command: "lint", target: rel }
          },
          {
            label: t("Safety Audit ({0})", rel),
            def: { type: "salus", command: "audit", target: rel }
          },
          {
            label: t("Generate SBOM ({0})", rel),
            def: { type: "salus", command: "sbom", target: rel }
          }
        ];
        for (const spec of specs) {
          tasks.push(makeTask(
            spec.def,
            folder,
            spec.label,
            cwd,
            compiler,
            ["build", "verify"].includes(spec.def.command) ? clang : undefined,
            buildTaskArgs(spec.def, cwd)
          ));
        }
      }
      return tasks;
    },

    async resolveTask(task) {
      if (!vscode.workspace.isTrusted) return undefined;
      const definition = task?.definition;
      if (!definition || definition.type !== "salus" || definition.id) return undefined;
      if (typeof definition.command !== "string" || !SUPPORTED_COMMANDS.has(definition.command)) {
        return undefined;
      }
      const scope = task.scope || vscode.workspace.workspaceFolders?.[0] || vscode.TaskScope.Workspace;
      const baseUri = scope?.uri || vscode.window.activeTextEditor?.document.uri || context.globalStorageUri;
      const cwd = scope?.uri?.fsPath
        || (vscode.window.activeTextEditor ? path.dirname(vscode.window.activeTextEditor.document.uri.fsPath) : process.cwd());
      const compiler = await resolveCompiler({ uri: baseUri, isUntitled: false }, context);
      const clang = ["build", "verify", "test"].includes(definition.command)
        ? await resolveClang(baseUri)
        : undefined;
      const args = buildTaskArgs(definition, cwd);
      const label = task.name || t("Salus: {0}", definition.command);
      return makeTask(definition, scope, label, cwd, compiler, clang, args);
    }
  });

  context.subscriptions.push(provider);
  return provider;
}

module.exports = {
  SAFETY_CLASSES,
  BACKENDS,
  REPORT_FORMATS,
  TEST_ENGINES,
  SUPPORTED_COMMANDS,
  buildProfileArgs,
  buildTaskArgs,
  activateTaskProvider
};
