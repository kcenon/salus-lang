const fsSync = require("node:fs");
const { constants, promises: fs } = fsSync;
const { execFile } = require("node:child_process");
const { promisify } = require("node:util");
const path = require("node:path");
const os = require("node:os");
const vscode = require("vscode");
const { t } = require("./i18n.cjs");
const execute = promisify(execFile);

const binary = process.platform === "win32" ? "salus.exe" : "salus";

function workspaceFolder(document) {
  const containing = document?.uri && vscode.workspace.getWorkspaceFolder(document.uri);
  if (containing) return containing;
  const folders = vscode.workspace.workspaceFolders || [];
  return (!document || document.isUntitled) && folders.length === 1 ? folders[0] : undefined;
}

async function executable(file) {
  try {
    if (!(await fs.stat(file)).isFile()) return false;
    await fs.access(file, constants.X_OK);
    return true;
  } catch (error) {
    if (error.code === "ENOENT" || error.code === "ENOTDIR") return false;
    throw new Error(t("Check execute permission for {0}.", file));
  }
}

async function configuredTool(value, folder, setting) {
  if (!path.isAbsolute(value) && !/[\\/]/.test(value)) return value;
  if (!path.isAbsolute(value) && !folder) {
    throw new Error(t("Specify an absolute path in {0} for a document without a workspace folder.", setting));
  }
  const file = path.resolve(folder ? folder.uri.fsPath : "", value);
  if (!(await executable(file))) throw new Error(t("Cannot find executable specified in {0}: {1}", setting, file));
  return file;
}

// 설정한 도구와 패키지에 든 도구를 정해진 순서로 찾는다. 선택된 실행 파일은 린트·실행·디버깅 경로에서 공유한다.
async function resolveCompiler(document, context) {
  const config = vscode.workspace.getConfiguration("salus", document?.uri);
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
    if (!document) throw new Error(t("Open a Salus file to run."));
    return document;
  }
  const open = openDocument(uri);
  if (open) return open;
  // 열려 있지 않은 문서를 열기 전에 종류를 본다(열지 않는 stat). FIFO·장치·소켓은 문서 열기가 작성자를 기다리거나 장치를
  // 읽으므로 열지 않고 정의된 오류로 끝낸다. 없는 파일·디렉터리·권한 없음은 이전처럼 문서 열기의 오류다.
  if (schemes.includes(uri.scheme) && specialFile(uri.fsPath)) throw new Error(NOT_A_FILE() + uri.fsPath);
  return vscode.workspace.openTextDocument(uri);
}

const NOT_A_FILE = () => t("Salus path is not a regular file (FIFO or device): ");
const openDocument = uri => vscode.workspace.textDocuments.find(d => d.uri.toString() === uri.toString());
function specialFile(file) {
  try {
    const stat = fsSync.statSync(file);
    return !stat.isFile() && !stat.isDirectory();
  } catch {
    return false;
  }
}

// 저장된 URI를 반환하며, 사용자가 제목 없는 문서의 저장을 취소하면 undefined를 반환한다.
async function save(document) {
  if (document.isUntitled) {
    if (!vscode.workspace.save) throw new Error(t("Save the file first."));
    return vscode.workspace.save(document.uri);
  }
  if (document.isDirty && !(await document.save())) throw new Error(t("Cancelled because the file could not be saved."));
  return document.uri;
}

async function savedSource(arg, language = "salus") {
  if (!vscode.workspace.isTrusted) throw new Error(t("Salus programs can only run in a trusted workspace."));
  const document = await targetDocument(arg);
  if (document.languageId !== language) throw new Error(t("Open a Salus file to run."));
  if (!document.isUntitled && !schemes.includes(document.uri.scheme)) {
    throw new Error(t("Save the document to a local or remote file to run."));
  }
  const uri = await save(document);
  if (!uri) return undefined;
  if (!schemes.includes(uri.scheme)) throw new Error(t("Only Salus documents saved as local or remote files can run."));
  return uri;
}

// Query resolved manifest paths and metadata from the compiler for a saved .salproj file.
async function projectInfo(project, context) {
  const compiler = await resolveCompiler({ uri: project, isUntitled: false }, context);
  let info;
  try {
    const { stdout } = await execute(compiler, ["project", project.fsPath], { timeout: 10000, windowsHide: true });
    info = JSON.parse(stdout);
  } catch {
    throw new Error(t("Cannot read .salproj. Check diagnostics in the Problems panel and salus.compilerPath (>= 0.33)."));
  }
  if (info?.salusProject !== 1 || typeof info.entry !== "string" || !path.isAbsolute(info.entry)) {
    throw new Error(t("The compiler did not return an entry file path for .salproj."));
  }
  const toUri = raw => typeof raw === "string" && path.isAbsolute(raw)
    ? project.with({ path: vscode.Uri.file(raw).path })
    : undefined;
  return {
    compiler,
    entry: toUri(info.entry),
    checks: toUri(info.checks),
    requirements: toUri(info.requirements),
    runtimeBackend: typeof info.runtimeBackend === "string" ? info.runtimeBackend : undefined,
    kcenonAdapters: typeof info.kcenonAdapters === "string" ? info.kcenonAdapters : undefined,
    report: toUri(info.report),
    reportFormat: typeof info.reportFormat === "string" ? info.reportFormat : undefined,
    raw: info
  };
}

// 디스크에 저장한 .salproj의 시작 파일 URI를 컴파일러에게 묻는다. 문서를 저장하거나 열지 않는다.
async function projectEntry(project, context) {
  const info = await projectInfo(project, context);
  return { compiler: info.compiler, entry: info.entry };
}

// 실행할 때는 저장한 소스를 사용한다. 프로젝트를 선택했다면 선언을 읽어 시작 파일을 찾아야 디버거의 위치도 실제 소스를 가리킨다.
// pathOnly이면(실행 기록 재생 명령과 F5의 ${file} 해석) 열려 있지 않은 시작 파일이 읽을 수 있는 정규 파일이 아닐 때 그 문서를
// 열지 않고 경로만 돌려준다. 판별 원문 저장소로 재생하면 처리계가 저장소의 원문을 쓰고, 그 밖의 재생·디버깅은 다음 단계(구성
// 해석·어댑터·처리계)가 정의된 오류로 끝낸다. 원본을 옮기거나 지운 뒤의 재생이 저장소의 주된 용도이기 때문이다.
async function savedProgram(arg, context, { pathOnly = false } = {}) {
  // 신뢰하지 않는 작업 공간에서는 경로만 돌려주지 않고 이전과 같은 단계(문서 열기, savedSource의 신뢰 검사)로 끝낸다.
  const unopened = uri => pathOnly && vscode.workspace.isTrusted && uri instanceof vscode.Uri &&
    schemes.includes(uri.scheme) && !openDocument(uri) && !readableFile(uri.fsPath);
  if (unopened(arg)) return { uri: arg };
  const doc = await targetDocument(arg);
  if (doc.languageId !== "salus-project") {
    const uri = await savedSource(doc.uri);
    return uri && { uri };
  }
  const project = await savedSource(doc.uri, "salus-project");
  if (!project) return;
  const { compiler, entry } = await projectEntry(project, context);
  if (unopened(entry)) return { uri: entry, compiler, project };
  const uri = await savedSource(entry);
  return uri && { uri, compiler, project };
}

// 빈 VS Code 창은 통합 터미널을 사용자 홈 디렉터리에서 실행한다.
function programDirectory(source) {
  return vscode.workspace.workspaceFolders?.length ? path.dirname(source) : os.homedir();
}

// 경로가 이 사용자가 읽을 수 있는 정규 파일인지 본다. 파일을 열지 않으므로(stat·access) FIFO에서 기다리지 않는다.
function readableFile(file) {
  try {
    if (!fsSync.statSync(file).isFile()) return false;
    fsSync.accessSync(file, fsSync.constants.R_OK);
    return true;
  } catch {
    return false;
  }
}

// 판별 원문 저장소로 재생하는 처리계의 작업 디렉터리다. 원래 시작 소스의 디렉터리가 없어졌을 수 있으므로 programDirectory가
// 고른 디렉터리에서 위로 올라가며 처음 있는 디렉터리를 쓴다(없으면 홈 디렉터리). 재생 인수(기록·소스·저장소·입력)는 모두
// 절대 경로이고 처리계는 모듈 뿌리를 시작 소스의 경로에서 정하므로, 작업 디렉터리는 결과를 바꾸지 않는다.
function replayDirectory(source) {
  for (let directory = programDirectory(source); ; directory = path.dirname(directory)) {
    if (enterableDirectory(directory)) return directory;
    if (path.dirname(directory) === directory) return os.homedir();
  }
}

// 작업 디렉터리로 쓸 수 있는 디렉터리인지 본다. 있고 디렉터리이며 이 사용자가 들어갈 수 있어야 한다(X_OK).
function enterableDirectory(directory) {
  try {
    if (typeof directory !== "string" || !fsSync.statSync(directory).isDirectory()) return false;
    fsSync.accessSync(directory, fsSync.constants.X_OK);
    return true;
  } catch {
    return false;
  }
}

module.exports = { resolveCompiler, resolveClang, savedSource, savedProgram, projectEntry, projectInfo, programDirectory, readableFile,
  replayDirectory, enterableDirectory };
