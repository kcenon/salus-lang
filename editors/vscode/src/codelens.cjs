const fs = require("node:fs");
const path = require("node:path");

// Scan Salus source for #[req], #[risk_control], #[verifies], #[test("ID")] attributes and test functions.
function findTraceAttributeMatches(text) {
  if (typeof text !== "string" || !text) return [];
  const matches = [];
  const lines = text.split(/\r?\n/);

  const scanQuotedArgs = (line, lineText, attrKind, openParenIdx) => {
    const closeIdx = lineText.indexOf(")", openParenIdx);
    const segmentEnd = closeIdx === -1 ? lineText.length : closeIdx;
    const regex = /"([A-Za-z0-9][A-Za-z0-9_.-]*)"/g;
    regex.lastIndex = openParenIdx;
    let m;
    while ((m = regex.exec(lineText)) && m.index < segmentEnd) {
      // Stop before named arguments such as `hazard = "..."` on #[risk_control(...)].
      if (attrKind === "risk_control") {
        const before = lineText.slice(openParenIdx + 1, m.index);
        if (before.includes("=")) break;
      }
      const idStartCol = m.index + 1;
      const idEndCol = idStartCol + m[1].length;
      matches.push({ kind: attrKind, id: m[1], line, idStartCol, idEndCol });
      if (attrKind === "req" || attrKind === "risk_control" || attrKind === "test_id") break;
    }
  };

  for (let line = 0; line < lines.length; line++) {
    const raw = lines[line];
    const trimmed = raw.trimStart();
    if (trimmed.startsWith("//") || trimmed.startsWith("/*")) continue;
    let idx = 0;
    while ((idx = raw.indexOf("#[", idx)) !== -1) {
      const rest = raw.slice(idx + 2);
      const reqM = /^\s*req\s*\(/.exec(rest);
      const rcM = /^\s*risk_control\s*\(/.exec(rest);
      const verM = /^\s*verifies\s*\(/.exec(rest);
      const testM = /^\s*test\s*\(/.exec(rest);
      if (reqM) scanQuotedArgs(line, raw, "req", idx + 2 + reqM[0].length - 1);
      else if (rcM) scanQuotedArgs(line, raw, "risk_control", idx + 2 + rcM[0].length - 1);
      else if (verM) scanQuotedArgs(line, raw, "verifies", idx + 2 + verM[0].length - 1);
      else if (testM) scanQuotedArgs(line, raw, "test_id", idx + 2 + testM[0].length - 1);
      idx += 2;
    }
  }
  return matches;
}

function findTestsInSource(text) {
  if (typeof text !== "string" || !text) return [];
  const lines = text.split(/\r?\n/);
  const tests = [];
  let hasMain = false;

  for (let i = 0; i < lines.length; i++) {
    if (/^\s*(?:export\s+)?(?:async\s+)?fn\s+main\s*\(/.test(lines[i])) hasMain = true;
    const trimmed = lines[i].trimStart();
    if (trimmed.startsWith("//")) continue;
    const testAttr = /#\[\s*test(?:\s*\(\s*"([A-Za-z0-9][A-Za-z0-9_.-]*)"\s*\))?\s*\]/.exec(lines[i]);
    if (!testAttr) continue;
    const testId = testAttr[1];
    // Walk forward through adjacent attribute/comment lines to find `fn <name>`.
    for (let j = i; j < Math.min(lines.length, i + 10); j++) {
      const fnM = /^\s*(?:export\s+)?(?:async\s+)?fn\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(/.exec(lines[j]);
      if (fnM) {
        tests.push({ name: fnM[1], testId, attrLine: i, fnLine: j, hasMain });
        break;
      }
      if (j > i && !/^\s*(?:#\[|\/\/|$)/.test(lines[j])) break;
    }
  }
  return tests.map(t => ({ ...t, hasMain }));
}

// Locate a requirement/risk-control ID declaration line in requirements text.
function findRequirementLine(reqText, id) {
  if (typeof reqText !== "string" || !id) return undefined;
  const escaped = id.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
  const exactToken = new RegExp(`(^|[^A-Za-z0-9_.-])(${escaped})(?=$|[^A-Za-z0-9_.-])`);
  const lines = reqText.split(/\r?\n/);
  for (let line = 0; line < lines.length; line++) {
    const raw = lines[line];
    const trimmed = raw.trimStart();
    if (!trimmed || trimmed.startsWith("#")) continue;
    const m = exactToken.exec(raw);
    if (m) {
      const startCol = m.index + m[1].length;
      return { line, startCol, endCol: startCol + id.length };
    }
  }
  return undefined;
}

function buildCodeLenses(text, traceLookup) {
  const lenses = [];
  for (const testCase of findTestsInSource(text)) {
    lenses.push({ line: testCase.attrLine, kind: "run-test", testName: testCase.name, engine: "ast", title: "Run Test" });
    lenses.push({ line: testCase.attrLine, kind: "run-test", testName: testCase.name, engine: "both", title: "3-Engine Compare" });
    lenses.push({ line: testCase.attrLine, kind: "debug-test", testName: testCase.name, hasMain: testCase.hasMain, title: testCase.hasMain ? "Debug main()" : "Run MIR" });
  }
  for (const attr of findTraceAttributeMatches(text)) {
    if (attr.kind !== "req" && attr.kind !== "risk_control") continue;
    const row = typeof traceLookup === "function" ? traceLookup(attr.id) : undefined;
    const testCount = row ? (row.tests?.length || 0) : undefined;
    const title = testCount === undefined
      ? `Trace ${attr.id}`
      : testCount > 0 ? `Traced: ${testCount} test(s)` : `Untested: ${attr.id}`;
    lenses.push({ line: attr.line, kind: "trace-id", id: attr.id, title });
  }
  return lenses;
}

function activateCodeLens(context, testingApi, safetyApi) {
  const vscode = require("vscode");
  const { resolveCompiler, projectInfo } = require("./compiler.cjs");
  const { findProject } = require("./lint.cjs");
  const { t } = require("./i18n.cjs");

  async function resolveRequirementsUri(salUri) {
    if (!salUri || !["file", "vscode-remote"].includes(salUri.scheme)) return undefined;
    try {
      const compiler = await resolveCompiler({ uri: salUri, isUntitled: false }, context);
      const top = vscode.workspace.getWorkspaceFolder(salUri)?.uri.fsPath;
      const owned = await findProject(compiler, salUri.fsPath, top);
      if (owned?.manifest) {
        const info = await projectInfo(salUri.with({ path: vscode.Uri.file(owned.manifest).path }), context);
        if (info?.requirements) return info.requirements;
      }
    } catch {}
    return undefined;
  }

  function matchAtPosition(document, position) {
    const all = findTraceAttributeMatches(document.getText());
    return all.find(m => m.line === position.line && position.character >= m.idStartCol && position.character <= m.idEndCol);
  }

  const codeLensProvider = vscode.languages.registerCodeLensProvider(
    { language: "salus" },
    {
      provideCodeLenses(document) {
        if (!vscode.workspace.isTrusted) return [];
        if (!vscode.workspace.getConfiguration("salus.codeLens", document.uri).get("enabled", true)) return [];
        return buildCodeLenses(document.getText(), id => safetyApi?.getTraceRow?.(id)).map(spec => {
          const range = new vscode.Range(spec.line, 0, spec.line, 0);
          if (spec.kind === "run-test") {
            const label = spec.engine === "both" ? t("3-Engine Compare") : t("Run Test");
            return new vscode.CodeLens(range, {
              title: label,
              command: "salus.runSingleTest",
              arguments: [{ uri: document.uri, name: spec.testName, engine: spec.engine }]
            });
          }
          if (spec.kind === "debug-test") {
            return new vscode.CodeLens(range, {
              title: spec.hasMain ? t("Debug main()") : t("Run MIR"),
              command: spec.hasMain ? "salus.debugTest" : "salus.runSingleTest",
              arguments: [{ uri: document.uri, name: spec.testName, engine: "mir" }]
            });
          }
          return new vscode.CodeLens(range, {
            title: spec.title,
            command: "salus.refreshSafetyViews",
            arguments: [spec.id]
          });
        });
      }
    }
  );

  const definitionProvider = vscode.languages.registerDefinitionProvider(
    { language: "salus" },
    {
      async provideDefinition(document, position) {
        if (!vscode.workspace.isTrusted) return undefined;
        const match = matchAtPosition(document, position);
        if (!match) return undefined;

        const locations = [];
        const reqUri = await resolveRequirementsUri(document.uri);
        if (reqUri && fs.existsSync(reqUri.fsPath)) {
          const reqLoc = findRequirementLine(fs.readFileSync(reqUri.fsPath, "utf8"), match.id);
          if (reqLoc) {
            locations.push(new vscode.Location(reqUri, new vscode.Range(reqLoc.line, reqLoc.startCol, reqLoc.line, reqLoc.endCol)));
          }
        }
        // When clicking from #[verifies("ID")], also jump to implementing #[req]/#[risk_control] sites across workspace .sal files.
        if (match.kind === "verifies") {
          const salFiles = await vscode.workspace.findFiles("**/*.sal", "**/{.git,.salus-build,node_modules}/**");
          for (const uri of salFiles) {
            try {
              const text = fs.readFileSync(uri.fsPath, "utf8");
              for (const m of findTraceAttributeMatches(text)) {
                if ((m.kind === "req" || m.kind === "risk_control") && m.id === match.id) {
                  locations.push(new vscode.Location(uri, new vscode.Range(m.line, m.idStartCol, m.line, m.idEndCol)));
                }
              }
            } catch {}
          }
        }
        return locations.length ? locations : undefined;
      }
    }
  );

  const referenceProvider = vscode.languages.registerReferenceProvider(
    { language: "salus" },
    {
      async provideReferences(document, position) {
        if (!vscode.workspace.isTrusted) return [];
        const match = matchAtPosition(document, position);
        if (!match) return [];

        const refs = [];
        const salFiles = await vscode.workspace.findFiles("**/*.sal", "**/{.git,.salus-build,node_modules}/**");
        for (const uri of salFiles) {
          try {
            const text = fs.readFileSync(uri.fsPath, "utf8");
            for (const m of findTraceAttributeMatches(text)) {
              if (m.id === match.id) {
                refs.push(new vscode.Location(uri, new vscode.Range(m.line, m.idStartCol, m.line, m.idEndCol)));
              }
            }
          } catch {}
        }
        const reqUri = await resolveRequirementsUri(document.uri);
        if (reqUri && fs.existsSync(reqUri.fsPath)) {
          const reqLoc = findRequirementLine(fs.readFileSync(reqUri.fsPath, "utf8"), match.id);
          if (reqLoc) {
            refs.push(new vscode.Location(reqUri, new vscode.Range(reqLoc.line, reqLoc.startCol, reqLoc.line, reqLoc.endCol)));
          }
        }
        return refs;
      }
    }
  );

  context.subscriptions.push(
    codeLensProvider,
    definitionProvider,
    referenceProvider,
    vscode.commands.registerCommand("salus.runSingleTest", async opts => {
      if (!opts?.uri || !opts?.name || !testingApi?.runTestCase) return;
      return testingApi.runTestCase(opts.uri, opts.name, opts.engine || "ast");
    }),
    vscode.commands.registerCommand("salus.debugTest", async opts => {
      if (!opts?.uri) return;
      return vscode.commands.executeCommand("salus.debugFile", opts.uri);
    })
  );
}

module.exports = {
  findTraceAttributeMatches,
  findTestsInSource,
  findRequirementLine,
  buildCodeLenses,
  activateCodeLens
};
