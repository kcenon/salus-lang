const vscode = require("vscode");
const { LanguageClient, TransportKind } = require("vscode-languageclient/node");
const { resolveCompiler } = require("./compiler.cjs");

function activateNavigation(context) {
  let client, starting;
  function start() {
    if (!vscode.workspace.isTrusted || client) return;
    const command = { module: context.asAbsolutePath("src/language-server.cjs"), transport: TransportKind.stdio };
    client = new LanguageClient("salusNavigation", "Salus Language Server", command, {
      documentSelector: ["file", "untitled", "vscode-remote"].map(scheme => ({ scheme, language: "salus" })),
      initializationOptions: { clientResolvesCompiler: true }
    });
    client.onRequest("salus/resolveCompiler", async ({ uri }) => {
      if (!vscode.workspace.isTrusted) return null;
      const doc = vscode.workspace.textDocuments.find(d => d.uri.toString() === uri && d.languageId === "salus");
      return doc ? resolveCompiler(doc, context) : null;
    });
    starting = client.start().catch(() => {
      vscode.window.showErrorMessage("Salus 언어 서버를 시작하지 못했습니다. 출력 패널의 Salus Language Server를 확인하세요.");
    });
  }
  function invalidate() {
    if (client?.isRunning()) return client.sendNotification("salus/configurationChanged");
  }
  context.subscriptions.push(
    vscode.workspace.onDidGrantWorkspaceTrust(start),
    vscode.workspace.onDidChangeWorkspaceFolders(invalidate),
    vscode.workspace.onDidChangeConfiguration(event => {
      if (event.affectsConfiguration("salus.compilerPath") || event.affectsConfiguration("salus.lint.compilerPath"))
        return invalidate();
    })
  );
  start();
  return async () => {
    await starting;
    if (client?.isRunning()) await client.stop();
  };
}

module.exports = { activateNavigation };
