const vscode = require("vscode");
const { LanguageClient, TransportKind } = require("vscode-languageclient/node");
const { resolveCompiler } = require("./compiler.cjs");

function activateNavigation(context) {
  let client, starting, stopped = false;
  const selector = ["file", "untitled", "vscode-remote"].map(scheme => ({ scheme, language: "salus" }));
  const insertModule = "salus.insertModuleDeclaration";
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
    const command = { module: context.asAbsolutePath("src/language-server.cjs"), transport: TransportKind.stdio };
    client = new LanguageClient("salusNavigation", "Salus Language Server", command, {
      documentSelector: selector,
      initializationOptions: { clientResolvesCompiler: true }
    });
    client.onRequest("salus/resolveCompiler", async ({ uri, navigation }) => {
      if (!vscode.workspace.isTrusted) return null;
      const doc = vscode.workspace.textDocuments.find(d => d.uri.toString() === uri && d.languageId === "salus");
      if (!doc) return null;
      const executable = await resolveCompiler(doc, context);
      if (navigation !== true) return executable;
      if (doc.isUntitled || !["file", "vscode-remote"].includes(doc.uri.scheme)) return { executable };
      return { executable, name: doc.uri.fsPath, workspace: vscode.workspace.getWorkspaceFolder(doc.uri)?.uri.fsPath };
    });
    return client.start().catch(() => {
      vscode.window.showErrorMessage("Salus 언어 서버를 시작하지 못했습니다. 출력 패널의 Salus Language Server를 확인하세요.");
    });
  }

  function start() {
    if (stopped || !vscode.workspace.isTrusted || client || starting) return;
    const lspMode = vscode.workspace.getConfiguration("salus").get("lsp.mode", "native");
    const run = lspMode === "native" ? async () => {
      let executable;
      try {
        const sampleDoc = vscode.workspace.textDocuments.find(d => d.languageId === "salus");
        executable = await resolveCompiler(sampleDoc, context);
      } catch {
        executable = undefined;
      }
      if (stopped || !vscode.workspace.isTrusted || client) return;
      if (executable) {
        client = new LanguageClient(
          "salusNavigation",
          "Salus Language Server (native)",
          { command: executable, args: ["lsp"] },
          { documentSelector: selector }
        );
        await client.start().catch(() => {
          vscode.window.showErrorMessage("Salus 네이티브 언어 서버(salus lsp)를 시작하지 못했습니다.");
        });
        return;
      }
      await startLegacy();
    } : () => startLegacy();
    starting = Promise.resolve(run()).finally(() => {
      if (!client) starting = undefined;
    });
  }
  function invalidate() {
    if (client?.isRunning()) return client.sendNotification("salus/configurationChanged");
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
        const action = new vscode.CodeAction("모듈 선언 추가", vscode.CodeActionKind.QuickFix);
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
    vscode.workspace.onDidGrantWorkspaceTrust(start),
    vscode.workspace.onDidChangeWorkspaceFolders(invalidate),
    vscode.workspace.onDidChangeConfiguration(event => {
      if (event.affectsConfiguration("salus.compilerPath") || event.affectsConfiguration("salus.lint.compilerPath"))
        return invalidate();
    })
  );
  start();
  return async () => {
    stopped = true;
    await starting;
    if (client?.isRunning()) await client.stop();
  };
}

module.exports = { activateNavigation };
