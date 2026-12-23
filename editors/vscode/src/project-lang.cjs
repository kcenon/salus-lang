const fsSync = require("node:fs");
const path = require("node:path");

const PROJECT_DIRECTIVES = [
  "entry",
  "checks",
  "requirements",
  "runtime_backend",
  "kcenon_adapters",
  "report",
  "report_format"
];

const PROJECT_ENUM_VALUES = {
  runtime_backend: ["standalone", "kcenon"],
  report_format: ["json", "markdown", "html", "both", "all"]
};

const PATH_DIRECTIVES = new Set(["entry", "checks", "requirements", "report"]);

// Parse `key "value";` directives in .salproj source while skipping comments accurately.
function parseProjectDirectives(text) {
  const results = [];
  let i = text.startsWith("\uFEFF") ? 1 : 0;

  const skipTrivia = () => {
    while (i < text.length) {
      const ch = text[i];
      if (ch === " " || ch === "\t" || ch === "\r" || ch === "\n") {
        i++;
      } else if (ch === "/" && text[i + 1] === "/") {
        while (i < text.length && text[i] !== "\n") i++;
      } else if (ch === "/" && text[i + 1] === "*") {
        i += 2;
        for (let depth = 1; depth > 0 && i < text.length;) {
          if (text[i] === "/" && text[i + 1] === "*") { i += 2; depth++; }
          else if (text[i] === "*" && text[i + 1] === "/") { i += 2; depth--; }
          else i++;
        }
      } else {
        break;
      }
    }
  };

  while (i < text.length) {
    skipTrivia();
    if (i >= text.length) break;
    if (!/[A-Za-z_]/.test(text[i])) {
      i++;
      continue;
    }
    const keyStart = i;
    while (i < text.length && /[A-Za-z0-9_]/.test(text[i])) i++;
    const keyEnd = i;
    const key = text.slice(keyStart, keyEnd);

    skipTrivia();
    if (i >= text.length || text[i] !== '"') continue;
    const quoteStart = i;
    i++;
    const valueStart = i;
    let value = "";
    let closed = false;
    while (i < text.length) {
      const ch = text[i];
      if (ch === "\\" && i + 1 < text.length) {
        value += text[i + 1];
        i += 2;
        continue;
      }
      if (ch === '"') {
        closed = true;
        break;
      }
      if (ch === "\n" || ch === "\r") break;
      value += ch;
      i++;
    }
    const valueEnd = i;
    if (closed) i++;
    results.push({ key, value, keyStart, keyEnd, quoteStart, valueStart, valueEnd });
  }
  return results;
}

// Compute context-aware completions for a .salproj line prefix up to the cursor.
function projectCompletions(linePrefix, dirEntries = []) {
  const stringMatch = /\b([A-Za-z_][A-Za-z0-9_]*)\s+"([^"]*)$/.exec(linePrefix);
  if (stringMatch) {
    const [, key, typed] = stringMatch;
    if (Object.prototype.hasOwnProperty.call(PROJECT_ENUM_VALUES, key)) {
      return PROJECT_ENUM_VALUES[key]
        .filter(v => v.startsWith(typed))
        .map(v => ({ label: v, kind: "enum", detail: `${key} "${v}";` }));
    }
    if (PATH_DIRECTIVES.has(key)) {
      return dirEntries
        .map(entry => typeof entry === "string" ? { name: entry, isDirectory: false } : entry)
        .filter(entry => entry && typeof entry.name === "string" && !entry.name.startsWith("."))
        .map(entry => ({
          label: entry.isDirectory ? `${entry.name}/` : entry.name,
          kind: entry.isDirectory ? "folder" : "file",
          detail: `${key} path`
        }));
    }
    return [];
  }

  const keyMatch = /^\s*([A-Za-z0-9_]*)$/.exec(linePrefix);
  if (keyMatch) {
    const typed = keyMatch[1];
    return PROJECT_DIRECTIVES
      .filter(k => k.startsWith(typed))
      .map(k => ({ label: k, kind: "keyword", detail: "Salus project directive" }));
  }
  return [];
}

// Resolve navigable file/directory links declared by path directives in a .salproj file.
function projectLinks(text, baseDir) {
  if (!baseDir) return [];
  const links = [];
  for (const item of parseProjectDirectives(text)) {
    if (!PATH_DIRECTIVES.has(item.key) || !item.value) continue;
    links.push({
      key: item.key,
      value: item.value,
      targetPath: path.resolve(baseDir, item.value),
      start: item.valueStart,
      end: item.valueEnd
    });
  }
  return links;
}

function existingFileTarget(key, targetPath) {
  try {
    const stat = fsSync.statSync(targetPath);
    if (stat.isFile()) return targetPath;
    if (stat.isDirectory()) {
      if (key === "report") {
        for (const name of ["build-report.html", "verification-report.html", "build-report.json", "verification-report.json"]) {
          const candidate = path.join(targetPath, name);
          if (fsSync.existsSync(candidate) && fsSync.statSync(candidate).isFile()) return candidate;
        }
      }
    }
  } catch {}
  return undefined;
}

function activateProjectLanguage(context) {
  const vscode = require("vscode");
  const selector = { language: "salus-project" };

  const completionProvider = vscode.languages.registerCompletionItemProvider(selector, {
    provideCompletionItems(document, position) {
      const linePrefix = document.lineAt(position.line).text.slice(0, position.character);
      const stringMatch = /\b([A-Za-z_][A-Za-z0-9_]*)\s+"([^"]*)$/.exec(linePrefix);
      let dirEntries = [];
      if (stringMatch && PATH_DIRECTIVES.has(stringMatch[1]) && !document.isUntitled && document.uri.scheme === "file") {
        const baseDir = path.dirname(document.uri.fsPath);
        const sub = stringMatch[2].includes("/") ? stringMatch[2].slice(0, stringMatch[2].lastIndexOf("/") + 1) : "";
        const searchDir = path.resolve(baseDir, sub);
        try {
          dirEntries = fsSync.readdirSync(searchDir, { withFileTypes: true }).map(d => ({
            name: sub ? `${sub}${d.name}` : d.name,
            isDirectory: d.isDirectory()
          }));
        } catch {}
      }
      return projectCompletions(linePrefix, dirEntries).map(spec => {
        const kind = spec.kind === "enum" ? vscode.CompletionItemKind.EnumMember
          : spec.kind === "folder" ? vscode.CompletionItemKind.Folder
          : spec.kind === "file" ? vscode.CompletionItemKind.File
          : vscode.CompletionItemKind.Keyword;
        const item = new vscode.CompletionItem(spec.label, kind);
        item.detail = spec.detail;
        if (spec.kind === "keyword") {
          if (spec.label === "runtime_backend") {
            item.insertText = new vscode.SnippetString('runtime_backend "${1|standalone,kcenon|}";$0');
          } else if (spec.label === "report_format") {
            item.insertText = new vscode.SnippetString('report_format "${1|all,both,html,json,markdown|}";$0');
          } else {
            item.insertText = new vscode.SnippetString(`${spec.label} "$1";$0`);
          }
        }
        return item;
      });
    }
  }, '"', "/", "_");

  const linkProvider = vscode.languages.registerDocumentLinkProvider(selector, {
    provideDocumentLinks(document) {
      if (document.isUntitled || !["file", "vscode-remote"].includes(document.uri.scheme)) return [];
      const baseDir = path.dirname(document.uri.fsPath);
      return projectLinks(document.getText(), baseDir).map(link => {
        const range = new vscode.Range(document.positionAt(link.start), document.positionAt(link.end));
        const resolved = existingFileTarget(link.key, link.targetPath) || link.targetPath;
        const uri = document.uri.with({ path: vscode.Uri.file(resolved).path });
        const docLink = new vscode.DocumentLink(range, uri);
        docLink.tooltip = resolved;
        return docLink;
      });
    }
  });

  const definitionProvider = vscode.languages.registerDefinitionProvider(selector, {
    provideDefinition(document, position) {
      if (document.isUntitled || !["file", "vscode-remote"].includes(document.uri.scheme)) return undefined;
      const baseDir = path.dirname(document.uri.fsPath);
      const offset = document.offsetAt(position);
      for (const link of projectLinks(document.getText(), baseDir)) {
        if (offset < link.start || offset > link.end) continue;
        const fileTarget = existingFileTarget(link.key, link.targetPath);
        if (!fileTarget) return undefined;
        const uri = document.uri.with({ path: vscode.Uri.file(fileTarget).path });
        return new vscode.Location(uri, new vscode.Position(0, 0));
      }
      return undefined;
    }
  });

  context.subscriptions.push(completionProvider, linkProvider, definitionProvider);
}

module.exports = {
  PROJECT_DIRECTIVES,
  PROJECT_ENUM_VALUES,
  parseProjectDirectives,
  projectCompletions,
  projectLinks,
  activateProjectLanguage
};
