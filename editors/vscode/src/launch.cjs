const vscode = require("vscode");
const { configPath, profiles } = require("./replay-profiles.cjs");
const { planLaunch } = require("./launch-config.cjs");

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
    if (!await vscode.workspace.applyEdit(create)) throw new Error("launch.json을 만들 수 없습니다.");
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
  if (!await vscode.workspace.applyEdit(change)) throw new Error("launch.json이 바뀌어 구성을 추가하지 못했습니다. 다시 시도하세요.");
  // 저장되지 않은 다른 편집은 작성자의 통제 아래 둔다.
  const current = doc.getText();
  if (current !== text.slice(0, edit.offset) + edit.content + text.slice(end)) {
    if (planLaunch(current, profile, format)) throw new Error("다른 편집에서 실행 구성이 변경됐습니다. launch.json을 확인하세요.");
    return doc.isDirty ? "pending" : "exists";
  }
  if (wasDirty) return "pending";
  if (!await doc.save()) throw new Error("launch.json에 추가한 구성을 저장하지 못했습니다.");
  return "saved";
}

function registerProjectLaunch(context, directory) {
  const writes = new Map();
  context.subscriptions.push(vscode.commands.registerCommand("salus.addLaunchConfiguration", async arg => {
    try {
      if (!vscode.workspace.isTrusted) throw new Error("프로젝트 실행 구성을 추가하려면 작업 공간을 신뢰하세요.");
      const uri = arg instanceof vscode.Uri ? arg : vscode.window.activeTextEditor?.document.uri;
      const folder = uri && vscode.workspace.getWorkspaceFolder(uri);
      if (!folder || !["file", "vscode-remote"].includes(uri.scheme) || !uri.path.endsWith(".sal"))
        throw new Error("프로젝트 폴더에 저장한 .sal 파일을 여세요.");
      const program = configPath(uri.fsPath, folder.uri.fsPath);
      const display = vscode.workspace.asRelativePath(uri, false);
      const current = vscode.workspace.getConfiguration("salus.run", uri).get("engine", "ast");
      const modes = [{id: "ast", label: "AST 인터프리터"}, {id: "mir", label: "MIR 인터프리터"},
        {id: "native", label: "네이티브 빌드 후 실행"}];
      const saved = await profiles(directory, item => item === uri.toString(), folder.uri.fsPath);
      const choices = saved.map(({config}) => ({label: config.name, description: "저장한 스케줄", config}));
      for (const {id, label} of modes.sort((a, b) => Number(b.id === current) - Number(a.id === current))) {
        const name = `Salus · ${display.replace(/%/g, "%25").replace(/\$\{/g, "%24{")} · ${label}`;
        choices.push({label, description: display, config: {type: "salus", request: "launch", name, program, runMode: id}});
      }
      const choice = await vscode.window.showQuickPick(choices, {title: "프로젝트 실행 구성에 추가",
        placeHolder: folder.name + "/.vscode/launch.json에 저장할 구성을 선택하세요."});
      if (!choice) return;
      const key = folder.uri.toString();
      const previous = writes.get(key) || Promise.resolve();
      const job = previous.catch(() => {}).then(() => writeProfile(folder, choice.config));
      writes.set(key, job);
      let status;
      try { status = await job; }
      finally { if (writes.get(key) === job) writes.delete(key); }
      const name = choice.config.name;
      vscode.window.showInformationMessage(status === "pending" ? `launch.json을 저장하면 ‘${name}’ 구성을 사용할 수 있습니다.` :
        `실행 및 디버그 목록에서 ‘${name}’ 구성을 선택하세요.`);
      return {name, status};
    } catch (error) {
      vscode.window.showErrorMessage(error.message);
    }
  }));
}

module.exports = { registerProjectLaunch };
