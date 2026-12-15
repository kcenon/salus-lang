// Fail before the compiler build when the Node test suites cannot load.
if (Number(process.versions.node.split(".")[0]) < 22) {
  console.error("VS Code tests require Node.js 22 or later.");
  process.exitCode = 2;
} else {
  const dependencies = [
    "jsonc-parser", "vscode-jsonrpc/node", "vscode-languageserver/node",
    "vscode-languageserver-textdocument", "vscode-textmate",
    "vscode-oniguruma", "vscode-oniguruma/release/onig.wasm",
  ];
  const missing = dependencies.filter((name) => {
    try {
      // Loading JavaScript also checks transitive dependencies used at startup.
      if (name.endsWith(".wasm")) require.resolve(name);
      else require(name);
      return false;
    } catch {
      return true;
    }
  });
  if (missing.length) {
    console.error("Unavailable VS Code test dependencies", missing.join(", "));
    console.error("Run npm --prefix editors/vscode ci --ignore-scripts from the repository root.");
    process.exitCode = 2;
  }
}
