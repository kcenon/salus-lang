const vscode = require("vscode");
const { configPath, profiles } = require("./replay-profiles.cjs");
const { planLaunch } = require("./launch-config.cjs");
const { t } = require("./i18n.cjs");

async function launchDocument(folder) {
  const directory = vscode.Uri.joinPath(folder.uri, ".vscode");
  const uri = vscode.Uri.joinPath(directory, "launch.json");
  const open = vscode.workspace.textDocuments.find(doc => doc.uri.toString() === uri.toString());
  if (open) return open;
  try { await vscode.workspace.fs.stat(uri); }
  catch (error) {
    if (error.code !== "FileNotFound") throw error;
    await vscode.workspace.fs.createDirectory(directory);
    const create = new vscode.WorkspaceEdit();
    create.createFile(uri, {ignoreIfExists: true});
    if (!await vscode.workspace.applyEdit(create)) throw new Error(t("Cannot create launch.json."));
  }
  return vscode.workspace.openTextDocument(uri);
}

// 현재 launch.json에 필요한 부분만 반영한다. 폴더와 소스 위치를 구분해 팀 구성이 다른 작업 디렉터리에서도 같은 프로그램을 열게 한다.
async function writeProfile(folder, profile) {
  const doc = await launchDocument(folder);
  const editor = vscode.window.visibleTextEditors.find(e => e.document === doc);
  const settings = vscode.workspace.getConfiguration("editor", {uri: doc.uri, languageId: doc.languageId});
  const text = doc.getText(), wasDirty = doc.isDirty;
  const format = {
    insertSpaces: (editor?.options.insertSpaces ?? settings.get("insertSpaces", true)) !== false,
    tabSize: Number(editor?.options.tabSize ?? settings.get("tabSize", 4)) || 4,
    eol: doc.eol === vscode.EndOfLine.CRLF ? "\r\n" : "\n"
  };
  const edit = planLaunch(text, profile, format);
  if (!edit) return wasDirty ? "pending" : "exists";
  const change = new vscode.WorkspaceEdit();
  const end = edit.offset + edit.length;
  change.replace(doc.uri, new vscode.Range(doc.positionAt(edit.offset), doc.positionAt(end)), edit.content);
  if (!await vscode.workspace.applyEdit(change)) throw new Error(t("Could not add configuration because launch.json changed. Try again."));
  // 저장되지 않은 다른 편집은 작성자의 통제 아래 둔다.
  const current = doc.getText();
  if (current !== text.slice(0, edit.offset) + edit.content + text.slice(end)) {
    if (planLaunch(current, profile, format)) throw new Error(t("Launch configuration changed during another edit. Check launch.json."));
    return doc.isDirty ? "pending" : "exists";
  }
  if (wasDirty) return "pending";
  if (!await doc.save()) throw new Error(t("Failed to save updated launch.json."));
  return "saved";
}

function registerProjectLaunch(context, directory) {
  const writes = new Map();
  context.subscriptions.push(vscode.commands.registerCommand("salus.addLaunchConfiguration", async arg => {
    try {
      if (!vscode.workspace.isTrusted) throw new Error(t("Trust the workspace to add a project launch configuration."));
      const uri = arg instanceof vscode.Uri ? arg : vscode.window.activeTextEditor?.document.uri;
      const folder = uri && vscode.workspace.getWorkspaceFolder(uri);
      if (!folder || !["file", "vscode-remote"].includes(uri.scheme) || !uri.path.endsWith(".sal"))
        throw new Error(t("Open a .sal file saved inside a project folder."));
      const program = configPath(uri.fsPath, folder.uri.fsPath);
      const display = vscode.workspace.asRelativePath(uri, false);
      const current = vscode.workspace.getConfiguration("salus.run", uri).get("engine", "ast");
      const modes = [{id: "ast", label: t("AST Interpreter")}, {id: "mir", label: t("MIR Interpreter")},
        {id: "native", label: t("Build Native & Run")}];
      const saved = await profiles(directory, item => item === uri.toString(), folder.uri.fsPath);
      const choices = saved.map(({config}) => ({label: config.name, description: t("Saved Schedule"), config}));
      for (const {id, label} of modes.sort((a, b) => Number(b.id === current) - Number(a.id === current))) {
        const name = `Salus · ${display.replace(/%/g, "%25").replace(/\$\{/g, "%24{")} · ${label}`;
        choices.push({label, description: display, config: {type: "salus", request: "launch", name, program, runMode: id, ...(id !== "mir" ? {noDebug: true} : {})}});
      }
      const choice = await vscode.window.showQuickPick(choices, {title: t("Add Project Launch Configuration"),
        placeHolder: t("Select a configuration to save to {0}/.vscode/launch.json.", folder.name)});
      if (!choice) return;
      const key = folder.uri.toString();
      const previous = writes.get(key) || Promise.resolve();
      const job = previous.catch(() => {}).then(() => writeProfile(folder, choice.config));
      writes.set(key, job);
      let status;
      try { status = await job; }
      finally { if (writes.get(key) === job) writes.delete(key); }
      const name = choice.config.name;
      vscode.window.showInformationMessage(status === "pending" ? t("Save launch.json to use configuration '{0}'.", name) :
        t("Select configuration '{0}' in Run and Debug.", name));
      return {name, status};
    } catch (error) {
      vscode.window.showErrorMessage(error.message);
    }
  }));
}

module.exports = { registerProjectLaunch };
