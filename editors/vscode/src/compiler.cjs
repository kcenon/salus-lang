const { constants, promises: fs } = require("node:fs");
const path = require("node:path");
const vscode = require("vscode");

const binary = process.platform === "win32" ? "salus.exe" : "salus";

function workspaceFolder(document) {
  const containing = vscode.workspace.getWorkspaceFolder(document.uri);
  if (containing) return containing;
  const folders = vscode.workspace.workspaceFolders || [];
  return document.isUntitled && folders.length === 1 ? folders[0] : undefined;
}

async function executable(file) {
  try {
    if (!(await fs.stat(file)).isFile()) return false;
    await fs.access(file, constants.X_OK);
    return true;
  } catch (error) {
    if (error.code === "ENOENT" || error.code === "ENOTDIR") return false;
    throw new Error(`${file}의 실행 권한을 확인하세요.`);
  }
}

async function configuredTool(value, folder, setting) {
  if (!path.isAbsolute(value) && !/[\\/]/.test(value)) return value;
  if (!path.isAbsolute(value) && !folder) {
    throw new Error(`작업 폴더가 없는 문서에는 ${setting}에 절대 경로를 지정하세요.`);
  }
  const file = path.resolve(folder ? folder.uri.fsPath : "", value);
  if (!(await executable(file))) throw new Error(`${setting}에 지정한 실행 파일을 찾을 수 없습니다. ${file}`);
  return file;
}

async function resolveCompiler(document, context) {
  const config = vscode.workspace.getConfiguration("salus", document.uri);
  const key = config.get("compilerPath", "").trim() ? "compilerPath" : "lint.compilerPath";
  const configured = config.get(key, "").trim();
  const folder = workspaceFolder(document);
  if (configured) return configuredTool(configured, folder, "salus." + key);
  const candidates = [];
  if (folder) candidates.push(path.join(folder.uri.fsPath, "compiler", "prototype", "build", binary));
  candidates.push(context.asAbsolutePath(path.join("bin", binary)));
  for (const file of candidates) if (await executable(file)) return file;
  return binary;
}

async function resolveClang(uri) {
  const value = vscode.workspace.getConfiguration("salus.native", uri).get("clangPath", "").trim();
  return value && configuredTool(value, vscode.workspace.getWorkspaceFolder(uri), "salus.native.clangPath");
}

module.exports = { resolveCompiler, resolveClang };
