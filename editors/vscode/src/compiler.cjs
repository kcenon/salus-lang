const { constants, promises: fs } = require("node:fs");
const { execFile } = require("node:child_process");
const { promisify } = require("node:util");
const path = require("node:path");
const os = require("node:os");
const vscode = require("vscode");
const execute = promisify(execFile);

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

// 설정한 도구와 패키지에 든 도구를 정해진 순서로 찾는다. 선택된 실행 파일은 린트·실행·디버깅 경로에서 공유한다.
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

const schemes = ["file", "vscode-remote"];

async function targetDocument(arg) {
  const uri = arg instanceof vscode.Uri ? arg : undefined;
  if (!uri) {
    const document = vscode.window.activeTextEditor?.document;
    if (!document) throw new Error("실행할 Salus 파일을 여세요.");
    return document;
  }
  return vscode.workspace.textDocuments.find(d => d.uri.toString() === uri.toString()) ||
    vscode.workspace.openTextDocument(uri);
}

// 저장된 URI를 반환하며, 사용자가 제목 없는 문서의 저장을 취소하면 undefined를 반환한다.
async function save(document) {
  if (document.isUntitled) {
    if (!vscode.workspace.save) throw new Error("먼저 파일을 저장하세요.");
    return vscode.workspace.save(document.uri);
  }
  if (document.isDirty && !(await document.save())) throw new Error("파일을 저장하지 못해 중단했습니다.");
  return document.uri;
}

async function savedSource(arg, language = "salus") {
  if (!vscode.workspace.isTrusted) throw new Error("신뢰한 작업 공간에서만 Salus 프로그램을 실행할 수 있습니다.");
  const document = await targetDocument(arg);
  if (document.languageId !== language) throw new Error("실행할 Salus 파일을 여세요.");
  if (!document.isUntitled && !schemes.includes(document.uri.scheme)) {
    throw new Error("실행할 문서를 로컬 또는 원격 파일로 저장하세요.");
  }
  const uri = await save(document);
  if (!uri) return undefined;
  if (!schemes.includes(uri.scheme)) throw new Error("로컬 또는 원격 파일로 저장된 Salus 문서만 실행할 수 있습니다.");
  return uri;
}

// 디스크에 저장한 .salproj의 시작 파일 URI를 컴파일러에게 묻는다. 문서를 저장하거나 열지 않는다.
async function projectEntry(project, context) {
  const compiler = await resolveCompiler({ uri: project, isUntitled: false }, context);
  let info;
  try {
    const { stdout } = await execute(compiler, ["project", project.fsPath], { timeout: 10000, windowsHide: true });
    info = JSON.parse(stdout);
  } catch {
    throw new Error(".salproj를 읽을 수 없습니다. 문제 패널의 진단과 salus.compilerPath(0.33 이상)를 확인하세요.");
  }
  if (info?.salusProject !== 1 || typeof info.entry !== "string" || !path.isAbsolute(info.entry)) {
    throw new Error("컴파일러가 .salproj의 시작 파일 경로를 반환하지 않았습니다.");
  }
  return { compiler, entry: project.with({ path: vscode.Uri.file(info.entry).path }) };
}

// 실행할 때는 저장한 소스를 사용한다. 프로젝트를 선택했다면 선언을 읽어 시작 파일을 찾아야 디버거의 위치도 실제 소스를 가리킨다.
async function savedProgram(arg, context) {
  const doc = await targetDocument(arg);
  if (doc.languageId !== "salus-project") {
    const uri = await savedSource(doc.uri);
    return uri && { uri };
  }
  const project = await savedSource(doc.uri, "salus-project");
  if (!project) return;
  const { compiler, entry } = await projectEntry(project, context);
  const uri = await savedSource(entry);
  return uri && { uri, compiler, project };
}

// 빈 VS Code 창은 통합 터미널을 사용자 홈 디렉터리에서 실행한다.
function programDirectory(source) {
  return vscode.workspace.workspaceFolders?.length ? path.dirname(source) : os.homedir();
}

module.exports = { resolveCompiler, resolveClang, savedSource, savedProgram, projectEntry, programDirectory };
