const { execFile } = require("node:child_process");
const vscode = require("vscode");
const { LanguageClient, TransportKind } = require("vscode-languageclient/node");
const { resolveCompiler } = require("./compiler.cjs");
const { t } = require("./i18n.cjs");

const probeFrame = msg => {
  const body = JSON.stringify(msg);
  return `Content-Length: ${Buffer.byteLength(body, "utf8")}\r\n\r\n${body}`;
};
const PROBE_INPUT = [
  { jsonrpc: "2.0", id: 1, method: "initialize", params: { capabilities: {} } },
  { jsonrpc: "2.0", id: 2, method: "shutdown", params: null },
  { jsonrpc: "2.0", method: "exit", params: null }
].map(probeFrame).join("");

function probeNativeLsp(executable, signal) {
  if (signal?.aborted) return Promise.resolve(false);
  return new Promise(resolve => {
    let settled = false;
    const done = value => {
      if (settled) return;
      settled = true;
      resolve(value);
    };
    try {
      const child = execFile(
        executable,
        ["lsp"],
        { encoding: "utf8", timeout: 2000, killSignal: "SIGKILL", maxBuffer: 64 * 1024, windowsHide: true, signal },
        (error, stdout) => {
          done(!error && typeof stdout === "string" && stdout.includes("Content-Length:") && stdout.includes('"salus-lsp"'));
        }
      );
      child?.stdin?.on?.("error", () => {});
      child?.stdin?.end?.(PROBE_INPUT, "utf8");
    } catch {
      done(false);
    }
  });
}

function readClientSettings(resource) {
  const lintCfg = vscode.workspace.getConfiguration("salus.lint", resource);
  const editorCfg = vscode.workspace.getConfiguration("editor", resource);
  return {
    lint: {
      enabled: lintCfg.get("enabled", true),
      requireMain: lintCfg.get("requireMain", true),
      maxErrors: lintCfg.get("maxErrors", 50)
    },
    formatting: {
      insertSpaces: editorCfg.get("insertSpaces", true),
      tabSize: editorCfg.get("tabSize", 4)
    }
  };
}

function activateNavigation(context) {
  let client, activeExecutable, activeMode, probeAbort, stopped = false;
  let nativeActive = false;
  let epoch = 0;
  let reconciling = Promise.resolve();
  const statusListeners = new Set();
  const selector = ["file", "untitled", "vscode-remote"].map(scheme => ({ scheme, language: "salus" }));
  const insertModule = "salus.insertModuleDeclaration";

  function setNativeActive(value) {
    const next = Boolean(value);
    if (nativeActive === next) return;
    nativeActive = next;
    for (const listener of statusListeners) {
      try { listener(next); } catch {}
    }
  }
  function sampleSalusDocument() {
    const activeDoc = vscode.window?.activeTextEditor?.document;
    if (activeDoc?.languageId === "salus") return activeDoc;
    return vscode.workspace.textDocuments.find(d => d.languageId === "salus");
  }
  async function stopCurrentClient() {
    const current = client;
    client = undefined;
    activeExecutable = undefined;
    activeMode = undefined;
    setNativeActive(false);
    if (current?.isRunning()) {
      try { await current.stop(); } catch {}
    }
  }
  // 빠른 수정에 사용할 위치는 열린 문서의 버전과 함께 조회한다. 그사이 내용을 고친 버퍼에 과거 위치의 삽입을 적용하지 않기 위해서다.
  async function modulePosition(document, version, token) {
    if (!vscode.workspace.isTrusted || !client?.isRunning() || document.version !== version) return;
    const uri = document.uri.toString();
    let pos;
    try { pos = await client.sendRequest("salus/missingModule", { uri, version }, ...(token ? [token] : [])); }
    catch { return; }
    if (!pos || document.isClosed || document.version !== version || token?.isCancellationRequested) return;
    const at = new vscode.Position(pos.line, pos.character);
    if (document.validatePosition(at).isEqual(at)) return at;
  }

  function startLegacy() {
    if (stopped || !vscode.workspace.isTrusted || client) return;
    activeMode = "legacy";
    activeExecutable = undefined;
    const nextClient = new LanguageClient("salusNavigation", "Salus Language Server", {
      module: context.asAbsolutePath("src/language-server.cjs"),
      transport: TransportKind.stdio
    }, {
      documentSelector: selector,
      initializationOptions: { clientResolvesCompiler: true }
    });
    nextClient.onRequest("salus/resolveCompiler", async ({ uri, navigation }) => {
      if (!vscode.workspace.isTrusted) return null;
      const doc = vscode.workspace.textDocuments.find(d => d.uri.toString() === uri && d.languageId === "salus");
      if (!doc) return null;
      const executable = await resolveCompiler(doc, context);
      if (navigation !== true) return executable;
      if (doc.isUntitled || !["file", "vscode-remote"].includes(doc.uri.scheme)) return { executable };
      return { executable, name: doc.uri.fsPath, workspace: vscode.workspace.getWorkspaceFolder(doc.uri)?.uri.fsPath };
    });
    client = nextClient;
    return nextClient.start().catch(() => {
      if (client === nextClient) {
        client = undefined;
        activeMode = undefined;
        activeExecutable = undefined;
      }
      setNativeActive(false);
      vscode.window.showErrorMessage(t("Failed to start the Salus language server. Check the Salus Language Server output panel."));
    });
  }

  async function startNative(executable, expectedEpoch) {
    if (stopped || !vscode.workspace.isTrusted || client || expectedEpoch !== epoch) return;
    activeMode = "native";
    activeExecutable = executable;
    const nextClient = new LanguageClient(
      "salusNavigation",
      "Salus Language Server (native)",
      { command: executable, args: ["lsp"] },
      {
        documentSelector: selector,
        initializationOptions: { ...readClientSettings(), clientHandlesMissingModuleQuickFix: true }
      }
    );
    client = nextClient;
    try {
      await nextClient.start();
      if (stopped || expectedEpoch !== epoch || client !== nextClient) {
        if (client === nextClient) {
          client = undefined;
          activeMode = undefined;
          activeExecutable = undefined;
        }
        setNativeActive(false);
        if (nextClient.isRunning()) {
          try { await nextClient.stop(); } catch {}
        }
        return;
      }
      setNativeActive(true);
    } catch {
      if (client === nextClient) {
        client = undefined;
        activeMode = undefined;
        activeExecutable = undefined;
      }
      setNativeActive(false);
      if (!stopped && expectedEpoch === epoch) {
        vscode.window.showErrorMessage(t("Failed to start the native Salus language server (salus lsp)."));
      }
    }
  }

  function syncServer() {
    const myEpoch = ++epoch;
    probeAbort?.abort();
    reconciling = reconciling.then(async () => {
      if (stopped || !vscode.workspace.isTrusted || myEpoch !== epoch) return;
      const nextMode = vscode.workspace.getConfiguration("salus").get("lsp.mode", "native");
      if (nextMode !== "native") {
        if (activeMode !== "legacy" || !client?.isRunning()) {
          if (client) await stopCurrentClient();
          if (!stopped && vscode.workspace.isTrusted && myEpoch === epoch) await startLegacy();
        }
        return;
      }
      let nextExecutable;
      let compilerInvalid = false;
      try {
        nextExecutable = await resolveCompiler(sampleSalusDocument(), context);
      } catch {
        nextExecutable = undefined;
        compilerInvalid = true;
      }
      if (stopped || !vscode.workspace.isTrusted || myEpoch !== epoch) return;
      if (compilerInvalid || !nextExecutable) {
        if (client) await stopCurrentClient();
        return;
      }
      if (client?.isRunning() && activeMode === "native" && activeExecutable === nextExecutable) return;
      const ac = new AbortController();
      probeAbort = ac;
      const nativeOk = await probeNativeLsp(nextExecutable, ac.signal);
      if (probeAbort === ac) probeAbort = undefined;
      if (stopped || !vscode.workspace.isTrusted || myEpoch !== epoch) return;
      if (!nativeOk) {
        if (activeMode !== "legacy" || !client?.isRunning()) {
          if (client) await stopCurrentClient();
          if (!stopped && vscode.workspace.isTrusted && myEpoch === epoch) await startLegacy();
        }
        return;
      }
      if (client) await stopCurrentClient();
      if (!stopped && vscode.workspace.isTrusted && myEpoch === epoch) {
        await startNative(nextExecutable, myEpoch);
      }
    }).catch(() => {});
    return reconciling;
  }
  function invalidate() {
    if (client?.isRunning()) return client.sendNotification("salus/configurationChanged", readClientSettings());
  }
  context.subscriptions.push(
    vscode.languages.registerCodeActionsProvider(selector, {
      async provideCodeActions(document, range, context, token) {
        const errors = context.diagnostics.filter(d => (d.source === "Salus" || d.source === "salus") && d.code === "E_SYNTAX");
        if (!errors.length) return [];
        const version = document.version;
        const at = await modulePosition(document, version, token);
        const diagnostic = at && errors.find(d => d.range.start.isEqual(at));
        if (!diagnostic) return [];
        const action = new vscode.CodeAction(t("Add module declaration"), vscode.CodeActionKind.QuickFix);
        action.diagnostics = [diagnostic];
        action.isPreferred = true;
        action.command = { command: insertModule, title: action.title, arguments: [document.uri.toString(), version] };
        return [action];
      }
    }, { providedCodeActionKinds: [vscode.CodeActionKind.QuickFix] }),
    vscode.commands.registerCommand(insertModule, async (uri, version) => {
      const editor = vscode.window.activeTextEditor;
      if (!editor || editor.document.uri.toString() !== uri) return false;
      const doc = editor.document;
      const token = await modulePosition(doc, version);
      if (!token || vscode.window.activeTextEditor !== editor) return false;
      const line = doc.lineAt(token.line).text;
      const bom = token.line === 0 && line.startsWith("\uFEFF") ? 1 : 0;
      let at = /^[\t ]*$/.test(line.slice(bom, token.character)) ? token.with({ character: bom }) : token;
      // 도입부 문서는 그것이 설명하는 선언에 붙여 둔다.
      const header = doc.getText(new vscode.Range(new vscode.Position(0, 0), token));
      if (/^[\t \uFEFF]*\/\/\//m.test(header)) at = new vscode.Position(0, header.startsWith("\uFEFF") ? 1 : 0);
      const eol = doc.eol === vscode.EndOfLine.CRLF ? "\r\n" : "\n";
      if (!await editor.edit(edit => edit.insert(at, "module demo;" + eol))) return false;
      if (vscode.window.activeTextEditor === editor && doc.version === version + 1) {
        editor.selection = new vscode.Selection(at.translate(0, 7), at.translate(0, 11));
      }
      return true;
    }),
    vscode.workspace.onDidGrantWorkspaceTrust(() => { syncServer(); }),
    vscode.workspace.onDidChangeWorkspaceFolders(invalidate),
    vscode.workspace.onDidChangeConfiguration(event => {
      if (event.affectsConfiguration("salus.compilerPath") || event.affectsConfiguration("salus.lint.compilerPath") ||
          event.affectsConfiguration("salus.lint.enabled") || event.affectsConfiguration("salus.lint.requireMain") ||
          event.affectsConfiguration("salus.lint.maxErrors")) {
        invalidate();
      }
      if (event.affectsConfiguration("salus.lsp.mode") || event.affectsConfiguration("salus.compilerPath") ||
          event.affectsConfiguration("salus.lint.compilerPath")) {
        syncServer();
      }
    })
  );
  syncServer();
  const stop = async () => {
    stopped = true;
    ++epoch;
    probeAbort?.abort();
    setNativeActive(false);
    await reconciling;
    await stopCurrentClient();
  };
  stop.isNativeActive = () => nativeActive;
  stop.onDidChangeStatus = listener => {
    statusListeners.add(listener);
    return new vscode.Disposable(() => statusListeners.delete(listener));
  };
  stop.lintDocument = async uri => {
    if (!nativeActive || !client?.isRunning() || !uri) return false;
    try {
      return Boolean(await client.sendRequest("salus/lintDocument", { uri: uri.toString() }));
    } catch {
      return false;
    }
  };
  return stop;
}

module.exports = { activateNavigation, probeNativeLsp };
