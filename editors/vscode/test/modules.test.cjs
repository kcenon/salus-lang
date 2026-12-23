// 직접 단위 시험이 없던 확장 모듈(formatting·compiler·recordings·tasks·launch·testing·debug·language-client·extension)의
// 순수 함수와 등록 내용을 입력 → 기대값 표로 고정한다. vscode와 vscode-languageclient/node는 Module._load로 대역을
// 끼워 읽고, 대역이 받은 호출(명령 등록, 작업 실행, 빠른 선택 항목 등)을 기록해 리터럴과 비교한다.
// 컴파일러가 필요한 사례는 SALUS_TEST_COMPILER 또는 저장소의 compiler/prototype/build/salus를 쓴다.
// 실행: node --test editors/vscode/test/modules.test.cjs
const test = require("node:test");
const assert = require("node:assert/strict");
const fs = require("node:fs");
const os = require("node:os");
const path = require("node:path");
const Module = require("node:module");
const { execFile: realExecFile, execFileSync, spawnSync } = require("node:child_process");

const SRC = path.resolve(__dirname, "../src");
const REPO = path.resolve(__dirname, "../../..");
// 경로 구분자가 든 상대 SALUS_TEST_COMPILER는 시작한 디렉터리 기준 절대 경로로 바꾼다. 사례는 이 값을 salus.compilerPath로
// 주고 확장은 상대 경로를 작업 폴더 기준으로 해석하므로(RESOLVE_CASES configured-relative), 그대로 두면 다른 파일을 가리킨다.
// 구분자가 없는 이름은 PATH에서 찾는 이름으로 그대로 둔다(RESOLVE_CASES configured-name). 확장이 돌려주는 경로와
// 비교하므로 확장과 같이 path.resolve로 정규화한다.
const configuredCompiler = process.env.SALUS_TEST_COMPILER;
const compiler = !configuredCompiler ? path.join(REPO, "compiler/prototype/build/salus")
  : !/[\\/]/.test(configuredCompiler) ? configuredCompiler : path.resolve(configuredCompiler);
const manifest = require("../package.json");

// ----- 대역 적재기 ----------------------------------------------------------------------------------
// 각 시험은 fresh()로 src/의 캐시를 비우고 새 대역으로 모듈을 다시 읽는다. impact.cjs처럼 활성화할 때
// require("vscode")를 부르는 모듈도 있으므로 가로채기는 이 파일의 프로세스가 끝날 때까지 유지한다.
let fakes = {};
const originalLoad = Module._load;
Module._load = function (request, ...rest) {
  return Object.prototype.hasOwnProperty.call(fakes, request) ? fakes[request] : originalLoad.call(this, request, ...rest);
};
test.after(() => { Module._load = originalLoad; });

function fresh(name, replacements) {
  fakes = replacements;
  for (const key of Object.keys(require.cache)) if (key.startsWith(SRC + path.sep)) delete require.cache[key];
  return require(path.join(SRC, name));
}

// ----- 실행 계수: 사례 표는 tableTest로 정의한 시험 안에서 each(표, 행 함수)로만 돈다 --------------------------------
// each는 표마다 행 함수가 예외 없이 끝난 행을 센다. tableTest(이름, { 표, … }, 본문)는 그 시험이 도는 표를 등록하고,
// 본문이 예외 없이 끝나면 이 시험 안에서 센 행 수가 표마다 표 길이와 같은지 본다(본문을 지우거나 each 앞에서 return하면
// 0이다). 본문이 실패하면(행 하나가 틀려 뒤의 표에 들어가지 못한 경우 포함) 그 실패 하나만 보고된다. 검사가 그 시험 안에
// 있으므로 --test-name-pattern으로 일부 시험만 골라도 고르지 않은 시험의 표 때문에 실패하지 않는다. 파일 끝의 "사례 표"
// 시험은 정의한 표가 모두 정확히 한 번 등록되었는지만 본다.
const RAN = new Map(); // 표 → each로 끝까지 돈(행 함수가 예외 없이 끝난) 행 수
const REGISTERED = []; // tableTest에 적은 표 이름(등록한 횟수만큼)
async function each(table, body) {
  for (const c of table) {
    await body(c);
    RAN.set(table, (RAN.get(table) ?? 0) + 1);
  }
}
function tableTest(name, tables, body) {
  REGISTERED.push(...Object.keys(tables));
  test(name, async t => {
    const before = Object.values(tables).map(rows => RAN.get(rows) ?? 0);
    await body(t);
    Object.entries(tables).forEach(([label, rows], i) =>
      assert.equal((RAN.get(rows) ?? 0) - before[i], rows.length, `${label}: 이 시험에서 each로 끝까지 돈 행 수`));
  });
}

function scratch(t) {
  const dir = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), "salus modules ")));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  return dir;
}

test("the verification preflight rejects a resolvable module with a missing dependency", t => {
  const holder = scratch(t);
  fs.symlinkSync(path.resolve(__dirname, "../node_modules"), path.join(holder, "node_modules"));
  const probe = path.join(holder, "scripts/check-test-deps.cjs");
  fs.mkdirSync(path.dirname(probe));
  fs.copyFileSync(path.resolve(__dirname, "../scripts/check-test-deps.cjs"), probe);
  execFileSync(process.execPath, [probe], { stdio: "pipe" });
  const broken = path.join(holder, "scripts/node_modules/jsonc-parser");
  fs.mkdirSync(broken, { recursive: true });
  fs.writeFileSync(path.join(broken, "index.js"), 'require("./missing.cjs");\n');
  const result = spawnSync(process.execPath, [probe], { encoding: "utf8" });
  assert.equal(result.status, 2);
  assert.match(result.stderr, /jsonc-parser/);
  assert.match(result.stderr, /npm --prefix editors\/vscode ci/);
});

// 셸 작은따옴표 문자열이다. 안의 작은따옴표는 '\\''로 끊어 넣는다.
const shellQuote = text => "'" + text.replaceAll("'", "'\\''") + "'";

function writeExecutable(file, text, mode = 0o755) {
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, text, { mode });
  fs.chmodSync(file, mode);
  return file;
}

// ----- vscode 대역 ----------------------------------------------------------------------------------
class Uri {
  constructor(scheme, p) { this.scheme = scheme; this.path = p; }
  static file(p) { return new Uri("file", path.resolve(p)); }
  static parse(text) { const u = new URL(text); return new Uri(u.protocol.slice(0, -1), decodeURIComponent(u.pathname)); }
  static joinPath(base, ...parts) { return base.with({ path: path.posix.join(base.path, ...parts) }); }
  get fsPath() { return this.path; }
  with(change) { return new Uri(change.scheme ?? this.scheme, change.path ?? this.path); }
  toString() { return this.scheme + "://" + this.path; }
}
class Position {
  constructor(line, character) { this.line = line; this.character = character; }
  isEqual(other) { return other.line === this.line && other.character === this.character; }
  translate(lines, characters) { return new Position(this.line + lines, this.character + characters); }
  with(change) { return new Position(change.line ?? this.line, change.character ?? this.character); }
}
class Range {
  constructor(a, b, c, d) {
    if (a instanceof Position) { this.start = a; this.end = b; }
    else { this.start = new Position(a, b); this.end = new Position(c, d); }
  }
}
class Selection extends Range {}
class Disposable { constructor(fn) { this.fn = fn; } dispose() { this.fn?.(); } }
class EventEmitter {
  constructor() { this.listeners = []; this.event = listener => { this.listeners.push(listener); return new Disposable(); }; }
  fire(value) { for (const listener of this.listeners) listener(value); }
  dispose() {}
}

// 이름이 on으로 시작하는 속성은 모두 구독 함수다. 구독한 함수는 listeners[이름]에 모인다.
function events(base, listeners) {
  return new Proxy(base, {
    get(target, key) {
      if (key in target || typeof key !== "string" || !key.startsWith("on")) return target[key];
      return listener => { (listeners[key] ||= []).push(listener); return new Disposable(); };
    }
  });
}

// 줄 끝을 보존하는 문서 대역이다. positionAt·offsetAt은 UTF-16 오프셋과 행·열을 서로 바꾼다.
// setText는 적용한 편집을 반영하고 version을 1 올린다.
function textDocument(uri, initial, extra = {}) {
  let text = initial;
  const starts = () => {
    const list = [0];
    for (let i = 0; i < text.length; ++i) if (text[i] === "\n") list.push(i + 1);
    return list;
  };
  const offsetAt = p => Math.min(starts()[p.line] + p.character, text.length);
  const doc = {
    uri, languageId: "salus", isUntitled: false, isDirty: false, isClosed: false, version: 1,
    eol: text.includes("\r\n") ? 2 : 1,
    get lineCount() { return starts().length; },
    getText: range => range ? text.slice(offsetAt(range.start), offsetAt(range.end)) : text,
    lineAt(n) { const s = starts(); return { text: text.slice(s[n], (s[n + 1] ?? text.length + 1) - 1).replace(/\r$/, "") }; },
    offsetAt,
    positionAt(offset) {
      const s = starts();
      let line = 0;
      while (line + 1 < s.length && s[line + 1] <= offset) ++line;
      return new Position(line, offset - s[line]);
    },
    setText(next) { text = next; doc.version += 1; },
    validatePosition: p => p,
    async save() { doc.isDirty = false; doc.saved = (doc.saved || 0) + 1; return true; },
    ...extra
  };
  return doc;
}

// state의 값(설정, 신뢰, 폴더, 문서, 대화 상자 응답)을 시험마다 바꿔 끼운다. log는 대역이 받은 호출이다.
function fakeVscode(state = {}) {
  const log = { commands: new Map(), errors: [], infos: [], picks: [], tasks: [], executed: [], debugProviders: [],
    debugFactories: [], started: [], diagnostics: new Map(), collections: [], codeActions: [], controllers: [],
    watchers: [], terminals: [], outputs: [], dialogs: [], edits: [] };
  const listeners = {};
  state.settings ||= {};
  state.documents ||= [];
  state.trusted ??= true;
  const folderOf = uri => (state.folders || []).find(f => uri && (uri.path === f.uri.path || uri.path.startsWith(f.uri.path + "/")));
  const vscode = {
    Uri, Position, Range, Selection, Disposable, EventEmitter,
    EndOfLine: { LF: 1, CRLF: 2 }, FileType: { File: 1, Directory: 2 },
    DiagnosticSeverity: { Error: 0, Warning: 1 }, ProgressLocation: { Notification: 15 },
    DebugConfigurationProviderTriggerKind: { Initial: 1, Dynamic: 2 },
    TaskGroup: { Build: "build-group", Test: "test-group" }, TaskRevealKind: { Always: 1 }, TaskPanelKind: { Shared: 2 },
    TaskScope: { Global: "global-scope", Workspace: "workspace-scope" }, TestRunProfileKind: { Run: 1, Debug: 2 },
    CodeActionKind: { QuickFix: "quickfix" },
    StatusBarAlignment: { Left: 1, Right: 2 }, OverviewRulerLane: { Left: 1, Center: 2, Right: 4, Full: 7 },
    TreeItemCollapsibleState: { None: 0, Collapsed: 1, Expanded: 2 },
    ThemeIcon: class { constructor(id) { this.id = id; } },
    TreeItem: class { constructor(label, collapsibleState) { Object.assign(this, { label, collapsibleState }); } },
    CodeLens: class { constructor(range, command) { Object.assign(this, { range, command }); } },
    Diagnostic: class { constructor(range, message, severity) { Object.assign(this, { range, message, severity }); } },
    DiagnosticRelatedInformation: class { constructor(location, message) { Object.assign(this, { location, message }); } },
    Location: class { constructor(uri, range) { Object.assign(this, { uri, range }); } },
    CodeAction: class { constructor(title, kind) { Object.assign(this, { title, kind }); } },
    Task: class { constructor(definition, scope, name, source, execution, matchers) {
      Object.assign(this, { definition, scope, name, source, execution, matchers }); } },
    ProcessExecution: class { constructor(command, args, options) { Object.assign(this, { command, args, options }); } },
    TestTag: class { constructor(id) { this.id = id; } },
    TestMessage: class { constructor(message) { this.message = message; } },
    TestRunRequest: class { constructor(include, exclude, profile) { Object.assign(this, { include, exclude, profile }); } },
    CancellationTokenSource: class { constructor() { this.token = { isCancellationRequested: false,
      onCancellationRequested: () => new Disposable() }; } dispose() {} },
    DebugAdapterInlineImplementation: class { constructor(impl) { this.impl = impl; } },
    WorkspaceEdit: class {
      constructor() { this.changes = []; }
      createFile(uri, options) { this.changes.push({ create: uri, options }); }
      replace(uri, range, text) { this.changes.push({ uri, range, text }); }
    },
    workspace: events({
      get isTrusted() { return state.trusted; },
      get workspaceFolders() { return state.folders; },
      get textDocuments() { return state.documents; },
      getWorkspaceFolder: folderOf,
      getConfiguration: (section, scope) => ({
        get: (key, fallback) => {
          const value = state.settings[section ? section + "." + key : key];
          return value === undefined ? fallback : value;
        }
      }),
      asRelativePath(uri, includeFolder) {
        const target = typeof uri === "string" ? uri : uri.path;
        const folder = folderOf(typeof uri === "string" ? Uri.file(uri) : uri);
        if (!folder) return target;
        const relative = path.posix.relative(folder.uri.path, target);
        return includeFolder && (state.folders || []).length > 1 ? folder.name + "/" + relative : relative;
      },
      async openTextDocument(uri) {
        return state.documents.find(d => d.uri.toString() === uri.toString()) ||
          (state.open ? state.open(uri) : textDocument(uri, fs.readFileSync(uri.fsPath, "utf8")));
      },
      save: state.save,
      async applyEdit(edit) { log.edits.push(edit); return state.applyEdit ? state.applyEdit(edit) : true; },
      createFileSystemWatcher(glob) {
        const watcher = events({ glob, dispose() {} }, {});
        log.watchers.push(glob);
        return watcher;
      },
      registerTextDocumentContentProvider: () => new Disposable(),
      findFiles: async () => state.files || [],
      fs: {
        stat: async uri => { if (!fs.existsSync(uri.fsPath)) { const e = new Error("missing"); e.code = "FileNotFound"; throw e; }
          return { type: fs.statSync(uri.fsPath).isDirectory() ? 2 : 1 }; },
        readFile: async uri => fs.readFileSync(uri.fsPath),
        createDirectory: async uri => fs.mkdirSync(uri.fsPath, { recursive: true })
      }
    }, listeners),
    window: events({
      get activeTextEditor() { return state.editor; },
      get visibleTextEditors() { return state.editor ? [state.editor] : []; },
      showErrorMessage: async message => { log.errors.push(message); },
      showInformationMessage: async message => { log.infos.push(message); },
      showQuickPick: async (items, options) => {
        log.picks.push({ items, options });
        return (state.picks || []).shift()?.(items);
      },
      showSaveDialog: async options => { log.dialogs.push(["save", options]); return state.saveDialog; },
      showOpenDialog: async options => { log.dialogs.push(["open", options]); return state.openDialog; },
      showInputBox: async options => { log.dialogs.push(["input", options]); return state.input; },
      showWorkspaceFolderPick: async () => state.folders?.[0],
      createOutputChannel: name => { log.outputs.push(name); return { appendLine() {}, show() {}, dispose() {} }; },
      createTerminal: options => { log.terminals.push(options); return { show() {} }; },
      createWebviewPanel: (viewType, title) => ({ viewType, title, webview: { html: "" }, reveal() {}, onDidDispose: () => new Disposable(), dispose() {} }),
      createStatusBarItem: (alignment, priority) => ({ alignment, priority, text: "", tooltip: "", command: undefined, show() {}, hide() {}, dispose() {} }),
      createTextEditorDecorationType: () => ({ dispose() {} }),
      registerTreeDataProvider: id => { (log.treeViews ||= []).push(id); return new Disposable(); },
      withProgress: (options, task) => task({}, { isCancellationRequested: false, onCancellationRequested: () => new Disposable() })
    }, listeners),
    commands: {
      registerCommand(name, handler) {
        assert.ok(!log.commands.has(name), "명령은 한 번만 등록한다: " + name);
        log.commands.set(name, handler);
        return new Disposable();
      },
      executeCommand: async (name, ...args) => log.commands.get(name)?.(...args)
    },
    languages: {
      createDiagnosticCollection(name) {
        log.collections.push(name);
        const uris = new Map();
        const store = name === "salus" ? log.diagnostics : (log.extraDiagnostics ||= new Map());
        return {
          set: (uri, list) => { uris.set(uri.toString(), uri); store.set(uri.toString(), list); },
          delete: uri => { uris.delete(uri.toString()); store.delete(uri.toString()); },
          clear: () => { uris.clear(); store.clear(); },
          *[Symbol.iterator]() { for (const [key, list] of store) yield [uris.get(key) || Uri.parse(key), list]; },
          dispose() {}
        };
      },
      registerCodeActionsProvider(selector, provider, metadata) {
        log.codeActions.push({ selector, provider, metadata });
        return new Disposable();
      },
      registerCompletionItemProvider: () => new Disposable(),
      registerDocumentLinkProvider: () => new Disposable(),
      registerDefinitionProvider: () => new Disposable(),
      registerReferenceProvider: () => new Disposable(),
      registerCodeLensProvider: () => new Disposable()
    },
    debug: events({
      get activeDebugSession() { return state.session; },
      registerDebugConfigurationProvider(type, provider, trigger) {
        log.debugProviders.push({ type, provider, trigger });
        return new Disposable();
      },
      registerDebugAdapterDescriptorFactory(type, factory) { log.debugFactories.push({ type, factory }); return new Disposable(); },
      startDebugging: async (folder, config, options) => { log.started.push({ folder, config, options }); return true; }
    }, listeners),
    tasks: events({
      registerTaskProvider(type, provider) {
        (log.taskProviders ||= []).push({ type, provider });
        return new Disposable();
      },
      // 실행한 작업마다 시작·종료 사건을 차례로 보낸다. 종료 코드는 state.exits에서 하나씩 꺼낸다(없으면 0).
      async executeTask(task) {
        log.executed.push(task);
        const execution = { task, terminate() { execution.terminated = true; } };
        const exitCode = (state.exits || []).length ? state.exits.shift() : 0;
        setImmediate(() => {
          for (const l of listeners.onDidStartTaskProcess || []) l({ execution });
          for (const l of listeners.onDidEndTaskProcess || []) l({ execution, exitCode });
          for (const l of listeners.onDidEndTask || []) l({ execution });
        });
        return execution;
      }
    }, listeners),
    tests: {
      createTestController(id, label) {
        const controller = fakeController(id, label);
        log.controllers.push(controller);
        return controller;
      }
    }
  };
  return { vscode, log, listeners, state };
}

function collection() {
  const items = new Map();
  return {
    get: id => items.get(id), add: item => items.set(item.id, item), delete: id => items.delete(id),
    forEach: fn => [...items.values()].forEach(fn), replace: list => { items.clear(); list.forEach(i => items.set(i.id, i)); },
    get size() { return items.size; }, ids: () => [...items.keys()]
  };
}

function fakeController(id, label) {
  const controller = {
    id, label, items: collection(), profiles: [],
    createTestItem: (itemId, itemLabel, uri) => ({ id: itemId, label: itemLabel, uri, children: collection(), tags: [] }),
    createRunProfile(name, kind, handler, isDefault) {
      const profile = { name, kind, handler, isDefault };
      controller.profiles.push(profile);
      return profile;
    },
    runs: [],
    // 실행마다 항목에 남긴 상태를 차례로 적는다. 테스트 탐색기에 보이는 결과는 이 상태들이다. end 뒤의 상태는
    // 표시되지 않으므로 "after-end"로 따로 적어 대조에서 드러나게 한다. 메시지는 문구와 위치(0 기준 행:열-열)만 남긴다.
    createTestRun(request) {
      const run = { request, events: [], ended: false,
        token: { isCancellationRequested: false, onCancellationRequested: () => new Disposable() } };
      const note = (state, item, message) => {
        const event = [run.ended ? "after-end" : state, item.id];
        if (message) {
          const at = message.location?.range;
          event.push(message.message + (at ? ` @${at.start.line}:${at.start.character}-${at.end.character}` : ""));
        }
        run.events.push(event);
      };
      for (const state of ["enqueued", "started", "skipped"]) run[state] = item => note(state, item);
      run.passed = item => note("passed", item); // 두 번째 인수(걸린 시간)는 표시 상태가 아니다.
      run.failed = (item, message) => note("failed", item, message);
      run.errored = (item, message) => note("errored", item, message);
      run.end = () => { run.events.push([run.ended ? "end-again" : "end"]); run.ended = true; };
      controller.runs.push(run);
      return run;
    },
    dispose() {}
  };
  // createTestItem이 만든 항목의 children.add는 부모를 기록해야 한다.
  const make = controller.createTestItem;
  controller.createTestItem = (...args) => {
    const item = make(...args);
    const add = item.children.add;
    item.children.add = child => { child.parent = item; add(child); };
    return item;
  };
  return controller;
}

function context(dir, extensionRoot = path.join(dir, "extension")) {
  return { subscriptions: [], asAbsolutePath: p => path.join(extensionRoot, p),
    globalStorageUri: Uri.file(path.join(dir, "global storage")) };
}

// 편집 결과의 Position 인스턴스를 평범한 객체로 바꿔 리터럴과 비교한다.
const plain = value => JSON.parse(JSON.stringify(value));

// ----- formatting.cjs: formatEdits --------------------------------------------------------------------
const { formatEdits } = require("../src/formatting.cjs"); // vscode를 쓰지 않는 모듈이다.

// 응답을 마음대로 고르는 포매터 대역이다. 받은 인수와 표준 입력을 seen.json에 남긴다.
function fakeFormatter(dir) {
  const file = writeExecutable(path.join(dir, "fake-salus"), `#!${process.execPath}
const fs = require("node:fs");
const chunks = [];
process.stdin.on("data", c => chunks.push(c)).on("end", () => {
  fs.writeFileSync(${JSON.stringify(dir)} + "/seen.json",
    JSON.stringify({ args: process.argv.slice(2), stdin: Buffer.concat(chunks).toString("utf8") }));
  const reply = JSON.parse(fs.readFileSync(${JSON.stringify(dir)} + "/reply.json", "utf8"));
  process.stdout.write(Buffer.from(reply.hex, "hex"));
  process.exitCode = reply.code;
});
`);
  return {
    file,
    reply(stdout, code = 0) {
      const bytes = Buffer.isBuffer(stdout) ? stdout : Buffer.from(stdout, "utf8");
      fs.writeFileSync(path.join(dir, "reply.json"), JSON.stringify({ hex: bytes.toString("hex"), code }));
      fs.rmSync(path.join(dir, "seen.json"), { force: true });
    },
    seen: () => fs.existsSync(path.join(dir, "seen.json")) ? JSON.parse(fs.readFileSync(path.join(dir, "seen.json"))) : null
  };
}

const reply = text => JSON.stringify({ salusFormat: 1, text });
const edit = (sl, sc, el, ec, newText) => ({ range: { start: { line: sl, character: sc }, end: { line: el, character: ec } }, newText });
const DEFAULT_ARGS = ["fmt", "--editor", "--indent-width", "4", "--stdin"];

// 각 행: 입력(source, 편집기 options, 포매터의 stdout·종료 코드) → 넘긴 인수와 기대 편집(또는 예외).
const FORMAT_CASES = [
  { id: "default-indent", pins: "options가 없으면 공백 4칸으로 요청하고 바뀐 부분만 한 편집으로 돌려준다",
    source: "a\nb\n", stdout: reply("a\n\nb\n"), args: DEFAULT_ARGS, edits: [edit(1, 0, 1, 0, "\n")] },
  { id: "tab-size-2", pins: "편집기의 tabSize를 --indent-width로 넘긴다", source: "a\n", options: { tabSize: 2, insertSpaces: true },
    stdout: reply("a\n"), args: ["fmt", "--editor", "--indent-width", "2", "--stdin"], edits: [] },
  { id: "tab-size-16", pins: "16은 허용 범위의 위쪽 끝이다", source: "a\n", options: { tabSize: 16 },
    stdout: reply("a\n"), args: ["fmt", "--editor", "--indent-width", "16", "--stdin"], edits: [] },
  { id: "tab-size-17", pins: "범위 밖 tabSize는 기본 4로 바꾼다", source: "a\n", options: { tabSize: 17 },
    stdout: reply("a\n"), args: DEFAULT_ARGS, edits: [] },
  { id: "tab-size-0", pins: "0은 범위 밖이라 기본 4다", source: "a\n", options: { tabSize: 0 },
    stdout: reply("a\n"), args: DEFAULT_ARGS, edits: [] },
  { id: "use-tabs", pins: "insertSpaces가 false면 tabSize와 상관없이 --use-tabs다", source: "a\n",
    options: { insertSpaces: false, tabSize: 8 }, stdout: reply("a\n"), args: ["fmt", "--editor", "--use-tabs", "--stdin"], edits: [] },
  { id: "utf8-stdin", pins: "버퍼를 UTF-8 그대로 표준 입력에 보낸다", source: "// 한글 😀\n", stdout: reply("// 한글 😀\n"),
    args: DEFAULT_ARGS, stdin: "// 한글 😀\n", edits: [] },
  { id: "syntax-error", pins: "종료 코드 1(불완전한 구문)은 편집 없음이다", source: "fn (\n", stdout: "", code: 1,
    args: DEFAULT_ARGS, edits: [] },
  { id: "tool-failure", pins: "종료 코드 2는 오류로 거부한다", source: "a\n", stdout: "", code: 2, rejects: { code: 2 } },
  { id: "other-protocol", pins: "salusFormat이 1이 아닌 응답은 받지 않는다", source: "a\n",
    stdout: JSON.stringify({ salusFormat: 2, text: "b\n" }), rejects: { message: "Invalid Salus formatter response" } },
  { id: "empty-text", pins: "빈 text는 파일을 지우므로 거부한다", source: "a\n", stdout: reply(""),
    rejects: { message: "Invalid Salus formatter response" } },
  { id: "unpaired-reply", pins: "짝 없는 서로게이트가 든 응답은 거부한다", source: "a\n", stdout: '{"salusFormat":1,"text":"\\ud800"}',
    rejects: { message: "Invalid Salus formatter response" } },
  { id: "not-json", pins: "JSON이 아닌 출력은 구문 오류로 거부한다", source: "a\n", stdout: "formatted\n", rejects: { name: "SyntaxError" } },
  { id: "invalid-utf8", pins: "UTF-8이 아닌 출력은 디코더가 거부한다", source: "a\n", stdout: Buffer.from([0xff, 0xfe]),
    rejects: { name: "TypeError" } },
  { id: "crlf-boundary", pins: "공통 접두사가 CRLF 가운데서 끝나면 한 글자 앞에서 편집을 시작한다", source: "a\r\nb",
    stdout: reply("a\rb"), args: DEFAULT_ARGS, edits: [edit(0, 1, 1, 0, "\r")] },
  { id: "surrogate-prefix", pins: "공통 접두사가 서로게이트 쌍 가운데서 끝나면 쌍 전체를 바꾼다", source: "😀a",
    stdout: reply("😁a"), args: DEFAULT_ARGS, edits: [edit(0, 0, 0, 2, "😁")] },
  { id: "surrogate-suffix", pins: "공통 접미사가 서로게이트 쌍 가운데서 시작하면 쌍 전체를 바꾼다", source: "x😀",
    stdout: reply("x🈀"), args: DEFAULT_ARGS, edits: [edit(0, 1, 0, 3, "🈀")] }
];

tableTest("formatEdits: 포매터 응답 → 최소 편집 표", { FORMAT_CASES }, async t => {
  const formatter = fakeFormatter(scratch(t));
  await each(FORMAT_CASES, async c => {
    formatter.reply(c.stdout, c.code ?? 0);
    const document = textDocument(Uri.file("/w/case.sal"), c.source);
    const run = formatEdits(formatter.file, document, c.source, c.options, new AbortController().signal);
    if (c.rejects) { await assert.rejects(run, c.rejects, c.id); return; }
    assert.deepEqual(plain(await run), c.edits, c.id);
    assert.deepEqual(formatter.seen(), { args: c.args, stdin: c.stdin ?? c.source }, c.id);
  });
});

test("formatEdits: 짝 없는 서로게이트가 든 버퍼는 포매터를 부르지 않고 편집 없음이다", async () => {
  const missing = path.join(os.tmpdir(), "salus-no-such-formatter");
  assert.deepEqual(await formatEdits(missing, textDocument(Uri.file("/w/a.sal"), "a\uD800"), "a\uD800", {},
    new AbortController().signal), []);
});

// 실제 컴파일러의 fmt --editor와 연결한 결과다. 입력과 기대 편집은 docs/usage.md#소스-서식-지정하기의 규칙을 따른다.
const REAL_FORMAT_CASES = [
  { id: "expand-body", pins: "한 줄 본문을 펼치고 모듈 선언 뒤에 빈 줄을 넣는 편집 하나다",
    source: "module m;\nfn main() { io::println(1); }\n", options: undefined,
    edits: [edit(1, 0, 1, 28, "\nfn main() {\n    io::println(1);\n")] },
  { id: "crlf-two-spaces", pins: "CRLF를 유지하고 tabSize 2로 들여 쓴다",
    source: "module m;\r\nfn main() { io::println(1); }\r\n", options: { tabSize: 2, insertSpaces: true },
    edits: [edit(1, 0, 1, 28, "\r\nfn main() {\r\n  io::println(1);\r\n")] },
  { id: "tabs", pins: "탭 들여쓰기", source: "module m;\nfn main() { io::println(1); }\n", options: { insertSpaces: false },
    edits: [edit(1, 0, 1, 28, "\nfn main() {\n\tio::println(1);\n")] },
  { id: "incomplete", pins: "편집 중의 불완전한 구문은 편집 없음이다", source: "module m;\nfn main() { 1 + ; }\n", edits: [] },
  { id: "canonical-example", pins: "정식 서식의 예제는 편집 없음이다",
    source: fs.readFileSync(path.join(REPO, "examples/hello.sal"), "utf8"), edits: [] }
];

tableTest("formatEdits: 실제 컴파일러의 fmt --editor 결과 표", { REAL_FORMAT_CASES }, async () => {
  await each(REAL_FORMAT_CASES, async c => {
    const document = textDocument(Uri.file("/w/case.sal"), c.source);
    assert.deepEqual(plain(await formatEdits(compiler, document, c.source, c.options, new AbortController().signal)),
      c.edits, c.id);
  });
});

// ----- compiler.cjs ----------------------------------------------------------------------------------
// 작업 폴더(ws)와 확장 폴더(extension)를 만들고, 실행 파일이 있는 위치를 사례마다 고른다.
function compilerLayout(dir, files) {
  const ws = path.join(dir, "ws"), ext = path.join(dir, "extension");
  fs.mkdirSync(path.join(ws, "tools"), { recursive: true });
  fs.mkdirSync(ext, { recursive: true });
  const places = { build: path.join(ws, "compiler/prototype/build/salus"), packaged: path.join(ext, "bin/salus"),
    tool: path.join(ws, "tools/salus"), plain: path.join(ws, "tools/plain") };
  for (const name of files) writeExecutable(places[name], "#!/bin/sh\n", name === "plain" ? 0o644 : 0o755);
  return { ws, ext, places };
}

// 각 행: 설정·실행 파일 배치·문서 → resolveCompiler의 결과(경로) 또는 예외 메시지. $WS는 작업 폴더 경로다.
const RESOLVE_CASES = [
  { id: "workspace-build", pins: "설정이 없으면 작업 폴더의 compiler/prototype/build/salus를 먼저 쓴다",
    files: ["build", "packaged"], settings: {}, expect: "$WS/compiler/prototype/build/salus" },
  { id: "packaged", pins: "작업 폴더에 빌드가 없으면 확장에 든 bin/salus다", files: ["packaged"], settings: {},
    expect: "$EXT/bin/salus" },
  { id: "bare-fallback", pins: "둘 다 없으면 PATH에서 찾을 이름 salus다", files: [], settings: {}, expect: "salus" },
  { id: "configured-name", pins: "경로 구분자가 없는 설정은 그대로 PATH 이름으로 쓴다", files: [],
    settings: { "salus.compilerPath": " salus-nightly " }, expect: "salus-nightly" },
  { id: "configured-relative", pins: "상대 경로 설정은 작업 폴더 기준이다", files: ["tool", "build"],
    settings: { "salus.compilerPath": "tools/salus" }, expect: "$WS/tools/salus" },
  { id: "configured-missing", pins: "없는 파일은 설정 이름과 해석한 경로로 알린다", files: ["build"],
    settings: { "salus.compilerPath": "tools/missing" },
    throws: "Cannot find executable specified in salus.compilerPath: $WS/tools/missing" },
  { id: "configured-directory", pins: "디렉터리는 실행 파일이 아니다", files: [], settings: { "salus.compilerPath": "./tools" },
    throws: "Cannot find executable specified in salus.compilerPath: $WS/tools" },
  { id: "not-executable", pins: "실행 권한이 없는 파일은 권한 확인을 안내한다", files: ["plain"],
    settings: { "salus.compilerPath": "tools/plain" }, throws: "Check execute permission for $WS/tools/plain." },
  { id: "lint-key", pins: "compilerPath가 비면 lint.compilerPath를 쓰고 그 이름으로 알린다", files: [],
    settings: { "salus.compilerPath": "  ", "salus.lint.compilerPath": "tools/missing" },
    throws: "Cannot find executable specified in salus.lint.compilerPath: $WS/tools/missing" },
  { id: "relative-outside-folder", pins: "작업 폴더 밖 문서에는 상대 경로를 쓸 수 없다", files: ["tool"], outside: true,
    settings: { "salus.compilerPath": "tools/salus" }, throws: "Specify an absolute path in salus.compilerPath for a document without a workspace folder." },
  { id: "untitled-single-folder", pins: "제목 없는 문서는 폴더가 하나일 때 그 폴더를 쓴다", files: ["build"], untitled: true,
    settings: {}, expect: "$WS/compiler/prototype/build/salus" }
];

tableTest("resolveCompiler: 설정과 배치 → 선택한 컴파일러 표", { RESOLVE_CASES }, async t => {
  await each(RESOLVE_CASES, async c => {
    const { ws, ext } = compilerLayout(path.join(scratch(t), c.id), c.files);
    const { vscode } = fakeVscode({ settings: c.settings, folders: [{ uri: Uri.file(ws), name: "ws" }] });
    const { resolveCompiler } = fresh("compiler.cjs", { vscode });
    const uri = c.untitled ? new Uri("untitled", "Untitled-1") : Uri.file(c.outside ? "/elsewhere/a.sal" : path.join(ws, "a.sal"));
    const run = resolveCompiler({ uri, isUntitled: !!c.untitled }, context(ws, ext));
    const names = { $WS: ws, $EXT: ext };
    if (c.throws) await assert.rejects(run, { message: substitute(c.throws, names) }, c.id);
    else assert.equal(await run, substitute(c.expect, names), c.id);
  });
});

test("resolveClang와 programDirectory: 설정 → 값 표", async t => {
  const dir = scratch(t);
  for (const [value, expect] of [["", ""], [" clang++-18 ", "clang++-18"],
    [path.join(dir, "none"), new Error(`Cannot find executable specified in salus.native.clangPath: ${path.join(dir, "none")}`)]]) {
    const { vscode } = fakeVscode({ settings: { "salus.native.clangPath": value } });
    const { resolveClang } = fresh("compiler.cjs", { vscode });
    if (expect instanceof Error) await assert.rejects(resolveClang(Uri.file("/w/a.sal")), { message: expect.message });
    else assert.equal(await resolveClang(Uri.file("/w/a.sal")), expect, value);
  }
  // 작업 폴더가 있으면 소스의 디렉터리, 빈 창(폴더 없음·빈 목록)이면 사용자 홈 디렉터리다.
  for (const [folders, expect] of [[[{ uri: Uri.file("/w") }], "/w/src"], [undefined, os.homedir()], [[], os.homedir()]]) {
    const { vscode } = fakeVscode({ folders });
    assert.equal(fresh("compiler.cjs", { vscode }).programDirectory("/w/src/app.sal"), expect);
  }
});

// 각 행: 신뢰·문서 상태 → savedSource의 반환 URI(문자열), undefined 또는 예외 메시지.
const SAVED_SOURCE_CASES = [
  { id: "untrusted", pins: "신뢰하지 않은 창에서는 실행하지 않는다", trusted: false, doc: {},
    throws: "Salus programs can only run in a trusted workspace." },
  { id: "no-editor", pins: "인수도 활성 편집기도 없으면 파일을 열라고 한다", doc: null, throws: "Open a Salus file to run." },
  { id: "other-language", pins: "Salus가 아닌 문서는 거부한다", doc: { languageId: "plaintext" }, throws: "Open a Salus file to run." },
  { id: "virtual-scheme", pins: "file·vscode-remote가 아닌 저장 문서는 거부한다", doc: { scheme: "git" },
    throws: "Save the document to a local or remote file to run." },
  { id: "clean", pins: "저장된 문서는 다시 저장하지 않고 그 URI다", doc: {}, expect: "file:///w/app.sal", saved: 0 },
  { id: "dirty", pins: "편집 중인 문서는 저장한 뒤 그 URI다", doc: { isDirty: true }, expect: "file:///w/app.sal", saved: 1 },
  { id: "save-failed", pins: "저장이 실패하면 중단한다", doc: { isDirty: true, save: async () => false },
    throws: "Cancelled because the file could not be saved." },
  { id: "untitled-saved", pins: "제목 없는 문서는 workspace.save가 고른 URI다", doc: { untitled: true },
    save: async () => Uri.file("/w/new.sal"), expect: "file:///w/new.sal" },
  { id: "untitled-cancelled", pins: "저장을 취소하면 undefined다", doc: { untitled: true }, save: async () => undefined, expect: undefined },
  { id: "untitled-no-save-api", pins: "workspace.save가 없는 VS Code에서는 먼저 저장하라고 한다", doc: { untitled: true },
    throws: "Save the file first." },
  { id: "untitled-virtual", pins: "가상 파일 시스템에 저장하면 거부한다", doc: { untitled: true },
    save: async () => new Uri("vscode-vfs", "/w/new.sal"), throws: "Only Salus documents saved as local or remote files can run." }
];

tableTest("savedSource: 문서 상태 → 실행할 URI 표", { SAVED_SOURCE_CASES }, async () => {
  await each(SAVED_SOURCE_CASES, async c => {
    let document;
    if (c.doc) {
      const uri = c.doc.untitled ? new Uri("untitled", "Untitled-1") : new Uri(c.doc.scheme || "file", "/w/app.sal");
      document = textDocument(uri, "module app;\n", { languageId: c.doc.languageId || "salus", isUntitled: !!c.doc.untitled,
        isDirty: !!c.doc.isDirty, ...(c.doc.save ? { save: c.doc.save } : {}) });
    }
    const { vscode } = fakeVscode({ trusted: c.trusted ?? true, editor: document && { document }, save: c.save,
      documents: document ? [document] : [] });
    const { savedSource } = fresh("compiler.cjs", { vscode });
    const run = savedSource(undefined);
    if (c.throws) { await assert.rejects(run, { message: c.throws }, c.id); return; }
    assert.equal((await run)?.toString(), c.expect, c.id);
    if (c.saved !== undefined) assert.equal(document.saved || 0, c.saved, c.id);
  });
});

test("projectEntry·savedProgram: .salproj → 시작 파일 표(실제 컴파일러와 대역 컴파일러)", async t => {
  const dir = scratch(t);
  const project = Uri.file(path.join(REPO, "examples/traceability.salproj"));
  const { vscode } = fakeVscode({ settings: { "salus.compilerPath": compiler } });
  const { projectEntry } = fresh("compiler.cjs", { vscode });
  const found = await projectEntry(project, context(dir));
  assert.deepEqual({ compiler: found.compiler, entry: found.entry.toString() },
    { compiler, entry: "file://" + path.join(REPO, "examples/traceability.sal") });
  // 프로젝트 문서를 고르면 시작 파일을 열어 저장 여부를 확인하고 세 값을 돌려준다. .sal 문서는 그 URI만이다.
  const projectDoc = textDocument(project, fs.readFileSync(project.fsPath, "utf8"), { languageId: "salus-project" });
  const { vscode: withDoc } = fakeVscode({ settings: { "salus.compilerPath": compiler }, documents: [projectDoc] });
  const loaded = fresh("compiler.cjs", { vscode: withDoc });
  const chosen = await loaded.savedProgram(projectDoc.uri, context(dir));
  assert.deepEqual({ uri: chosen.uri.toString(), compiler: chosen.compiler, project: chosen.project.toString() },
    { uri: "file://" + path.join(REPO, "examples/traceability.sal"), compiler, project: project.toString() });
  const single = await loaded.savedProgram(Uri.file(path.join(REPO, "examples/hello.sal")), context(dir));
  assert.deepEqual(Object.keys(single), ["uri"]);
  assert.equal(single.uri.toString(), "file://" + path.join(REPO, "examples/hello.sal"));
  // 컴파일러가 실패하거나 프로토콜에 맞지 않는 JSON을 돌려주면 각각 다른 안내로 거부한다.
  for (const [script, message] of [
    ["exit 1", "Cannot read .salproj. Check diagnostics in the Problems panel and salus.compilerPath (>= 0.33)."],
    ["echo 'not json'", "Cannot read .salproj. Check diagnostics in the Problems panel and salus.compilerPath (>= 0.33)."],
    [`echo '{"salusProject":1,"entry":"relative.sal"}'`, "The compiler did not return an entry file path for .salproj."],
    [`echo '{"salusProject":2,"entry":"/w/app.sal"}'`, "The compiler did not return an entry file path for .salproj."]]) {
    const fake = writeExecutable(path.join(dir, "fake-project"), "#!/bin/sh\n" + script + "\n");
    const { vscode: other } = fakeVscode({ settings: { "salus.compilerPath": fake } });
    await assert.rejects(fresh("compiler.cjs", { vscode: other }).projectEntry(project, context(dir)), { message }, script);
  }
});

// ----- recordings.cjs ---------------------------------------------------------------------------------
// 각 행: 디버그 구성 → replay 명령의 인수 또는 예외.
const REPLAY_ARGS_CASES = [
  { id: "plain", pins: "기록과 시작 소스만 준다", config: { replayFile: "/r/a.salrec", program: "/w/app.sal" }, debug: false,
    expect: ["replay", "/r/a.salrec", "--source", "/w/app.sal"] },
  { id: "input", pins: "외부 입력 기록은 --input을 붙인다",
    config: { replayFile: "/r/a.salrec", program: "/w/app.sal", replayInput: "/r/in.txt" }, debug: false,
    expect: ["replay", "/r/a.salrec", "--source", "/w/app.sal", "--input", "/r/in.txt"] },
  { id: "debug", pins: "디버거 재생은 --debug --editor이고 runMode를 보지 않는다",
    config: { replayFile: "/r/a.salrec", program: "/w/app.sal", runMode: "native" }, debug: true,
    expect: ["replay", "/r/a.salrec", "--source", "/w/app.sal", "--debug", "--editor"] },
  { id: "engine", pins: "디버거 없는 재생은 runMode를 --engine으로 넘긴다",
    config: { replayFile: "/r/a.salrec", program: "/w/app.sal", runMode: "mir" }, debug: false,
    expect: ["replay", "/r/a.salrec", "--source", "/w/app.sal", "--engine", "mir"] },
  { id: "native", pins: "네이티브 재생은 없다", config: { replayFile: "/r/a.salrec", program: "/w/app.sal", runMode: "native" },
    debug: false, throws: "Select AST or MIR interpreter to replay recordings." },
  { id: "sources-debug", pins: "판별 원문 저장소는 --sources-from으로 넘기고 디버거 재생은 --debug --editor다",
    config: { replayFile: "/r/a.salrec", program: "/w/app.sal", replayInput: "/r/in.txt", sourcesFrom: "/r/kept" }, debug: true,
    expect: ["replay", "/r/a.salrec", "--source", "/w/app.sal", "--input", "/r/in.txt", "--sources-from", "/r/kept", "--debug", "--editor"] },
  { id: "sources-run", pins: "디버거 없는 재생도 저장소를 넘기고 runMode를 --engine으로 넘긴다(AST는 CLI가 거부한다)",
    config: { replayFile: "/r/a.salrec", program: "/w/app.sal", sourcesFrom: "/r/kept", runMode: "ast" }, debug: false,
    expect: ["replay", "/r/a.salrec", "--source", "/w/app.sal", "--sources-from", "/r/kept", "--engine", "ast"] },
  { id: "resume-record-debug", pins: "이어 간 세션의 새 기록은 디버거 재생의 --debug --editor 뒤에 --record로 넘긴다",
    config: { replayFile: "/r/a.salrec", program: "/w/app.sal", replayInput: "/r/in.txt", sourcesFrom: "/r/kept",
      resumeAfterEnd: true, resumeRecordFile: "/r/next.salrec" }, debug: true,
    expect: ["replay", "/r/a.salrec", "--source", "/w/app.sal", "--input", "/r/in.txt", "--sources-from", "/r/kept", "--debug",
      "--editor", "--record", "/r/next.salrec"] },
  { id: "resume-keep-debug", pins: "재생할 저장소와 새 판을 쓸 저장소를 별도 인수로 넘긴다",
    config: { replayFile: "/r/a.salrec", program: "/w/app.sal", sourcesFrom: "/r/kept",
      resumeAfterEnd: true, resumeRecordFile: "/r/next.salrec", resumeKeepSources: "/r/next kept" }, debug: true,
    expect: ["replay", "/r/a.salrec", "--source", "/w/app.sal", "--sources-from", "/r/kept", "--debug", "--editor",
      "--record", "/r/next.salrec", "--keep-sources", "/r/next kept"] },
  { id: "resume-auth", pins: "입력 인증 요구와 출력 저장소 초기화 옵션을 별도로 넘긴다",
    config: { replayFile: "/r/a.salrec", program: "/w/app.sal", sourcesFrom: "/r/kept", requireSourceAuth: true,
      resumeAfterEnd: true, resumeRecordFile: "/r/next.salrec", resumeKeepSources: "/r/new", authenticateSources: true }, debug: true,
    expect: ["replay", "/r/a.salrec", "--source", "/w/app.sal", "--sources-from", "/r/kept", "--require-source-auth",
      "--debug", "--editor", "--record", "/r/next.salrec", "--keep-sources", "/r/new", "--authenticate-sources"] },
  { id: "resume-record-run", pins: "디버거 없는 재생에도 그대로 넘겨 CLI의 사용법 오류를 보인다",
    config: { replayFile: "/r/a.salrec", program: "/w/app.sal", resumeAfterEnd: true, resumeRecordFile: "/r/next.salrec" },
    debug: false, expect: ["replay", "/r/a.salrec", "--source", "/w/app.sal", "--record", "/r/next.salrec"] }
];

// 각 행: 디버그 구성 → debug --editor의 기록 인수.
const RECORD_ARGS_CASES = [
  { id: "none", pins: "기록하지 않으면 인수가 없다", config: { program: "/w/app.sal" }, expect: [] },
  { id: "record", pins: "기록 파일만 준다", config: { recordFile: "/r/a.salrec" }, expect: ["--record", "/r/a.salrec"] },
  { id: "keep", pins: "판별 원문 저장소는 기록 뒤에 --keep-sources로 넘긴다", config: { recordFile: "/r/a.salrec", keepSources: "/r/kept" },
    expect: ["--record", "/r/a.salrec", "--keep-sources", "/r/kept"] },
  { id: "authenticate", pins: "기록에서 인증 저장소를 요청한다",
    config: { recordFile: "/r/a.salrec", keepSources: "/r/kept", authenticateSources: true },
    expect: ["--record", "/r/a.salrec", "--keep-sources", "/r/kept", "--authenticate-sources"] },
  { id: "keep-alone", pins: "기록 없이 저장소만 있으면 넘기지 않는다(구성 해석이 먼저 거부한다)", config: { keepSources: "/r/kept" },
    expect: [] }
];

// 각 행: 디버그 구성·작업 폴더·프로그램 → 경로를 해석한 구성 또는 예외. same은 받은 객체를 그대로 돌려준다는 뜻이다.
const RESOLVE_RECORDING_CASES = [
  { id: "untouched", pins: "기록·재생 설정이 없으면 같은 객체다", config: { program: "/w/app.sal" }, same: true },
  { id: "authenticate-without-store", pins: "출력 저장소가 없는 인증 설정은 거부한다", config: { authenticateSources: true },
    throws: "authenticateSources must be a boolean used with keepSources or resumeKeepSources." },
  { id: "require-auth-without-store", pins: "입력 저장소가 없는 인증 요구는 거부한다", config: { requireSourceAuth: true },
    throws: "requireSourceAuth must be a boolean used with sourcesFrom." },
  { id: "record-folder", pins: "recordFile은 작업 폴더 기준이다", config: { recordFile: "out/a.salrec" }, folder: "/w",
    expect: { recordFile: "/w/out/a.salrec" } },
  { id: "record-no-folder", pins: "폴더가 없으면 프로그램의 디렉터리 기준이다", config: { recordFile: "a.salrec" },
    expect: { recordFile: "/p/src/a.salrec" } },
  { id: "record-blank", pins: "빈 recordFile은 거부한다", config: { recordFile: " " },
    throws: "Specify a new recording path in recordFile and remove replay settings." },
  { id: "record-and-replay", pins: "기록과 재생을 함께 쓸 수 없다", config: { recordFile: "a.salrec", replayFile: "b.salrec" },
    throws: "Specify a new recording path in recordFile and remove replay settings." },
  { id: "replay-folder", pins: "replayFile과 replayInput은 작업 폴더 기준이다",
    config: { replayFile: "r/a.salrec", replayInput: "r/in.txt" }, folder: "/w",
    expect: { replayFile: "/w/r/a.salrec", replayInput: "/w/r/in.txt" } },
  { id: "replay-absolute", pins: "절대 경로는 그대로다", config: { replayFile: "/abs/a.salrec" }, expect: { replayFile: "/abs/a.salrec" } },
  { id: "input-only", pins: "replayInput만 있으면 기록 파일을 요구한다", config: { replayInput: "in.txt" },
    throws: "Specify a .salrec file path in replayFile." },
  { id: "replay-schedule", pins: "기록은 자체 스케줄을 쓰므로 스케줄 설정과 함께 쓸 수 없다",
    config: { replayFile: "a.salrec", scheduleFingerprint: "v1" }, throws: "Recordings use their own schedule; remove schedule exploration settings." },
  { id: "replay-blank-input", pins: "빈 replayInput은 거부한다", config: { replayFile: "a.salrec", replayInput: "" },
    throws: "Specify the recorded program's input file in replayInput." },
  { id: "keep-folder", pins: "keepSources는 recordFile과 같이 작업 폴더 기준이다", config: { recordFile: "a.salrec", keepSources: "kept" },
    folder: "/w", expect: { recordFile: "/w/a.salrec", keepSources: "/w/kept" } },
  { id: "keep-without-record", pins: "recordFile 없는 keepSources는 거부한다", config: { keepSources: "kept" },
    throws: "keepSources must be paired with recordFile." },
  { id: "keep-with-replay", pins: "재생 구성의 keepSources도 거부한다", config: { replayFile: "a.salrec", keepSources: "kept" },
    throws: "keepSources must be paired with recordFile." },
  { id: "keep-blank", pins: "빈 keepSources는 거부한다", config: { recordFile: "a.salrec", keepSources: " " },
    throws: "Specify a directory path in keepSources for the source store." },
  { id: "sources-folder", pins: "sourcesFrom은 replayFile과 같이 작업 폴더 기준이다", config: { replayFile: "r/a.salrec", sourcesFrom: "r/kept" },
    folder: "/w", expect: { replayFile: "/w/r/a.salrec", sourcesFrom: "/w/r/kept" } },
  { id: "sources-without-replay", pins: "replayFile 없는 sourcesFrom은 기록 파일을 요구한다", config: { sourcesFrom: "kept" },
    throws: "Specify a .salrec file path in replayFile." },
  { id: "sources-with-record", pins: "기록하는 구성에는 sourcesFrom을 쓸 수 없다", config: { recordFile: "a.salrec", sourcesFrom: "kept" },
    throws: "Specify a new recording path in recordFile and remove replay settings." },
  { id: "sources-blank", pins: "빈 sourcesFrom은 거부한다", config: { replayFile: "a.salrec", sourcesFrom: "" },
    throws: "Specify the source store directory in sourcesFrom." },
  { id: "resume-record-folder", pins: "resumeRecordFile은 replayFile과 같이 작업 폴더 기준이다",
    config: { replayFile: "r/a.salrec", resumeAfterEnd: true, resumeRecordFile: "r/next.salrec", resumeKeepSources: "r/kept" },
    folder: "/w", expect: { replayFile: "/w/r/a.salrec", resumeRecordFile: "/w/r/next.salrec", resumeKeepSources: "/w/r/kept" } },
  { id: "resume-keep-without-record", pins: "resumeKeepSources는 새 기록과 함께 쓴다",
    config: { replayFile: "r/a.salrec", resumeAfterEnd: true, resumeKeepSources: "r/kept" },
    throws: "resumeKeepSources requires resumeRecordFile and a source store directory." },
  { id: "resume-record-no-folder", pins: "폴더가 없으면 프로그램의 디렉터리 기준이다",
    config: { replayFile: "/abs/a.salrec", resumeAfterEnd: true, resumeRecordFile: "next.salrec" },
    expect: { resumeRecordFile: "/p/src/next.salrec" } },
  { id: "resume-record-without-resume", pins: "resumeAfterEnd 없는 resumeRecordFile은 구성 오류다",
    config: { replayFile: "a.salrec", resumeRecordFile: "next.salrec" }, throws: "resumeRecordFile requires replayFile, resumeAfterEnd(true), and a destination path." },
  { id: "resume-record-not-true", pins: "resumeAfterEnd가 true가 아니면(문자열 포함) 구성 오류다",
    config: { replayFile: "a.salrec", resumeAfterEnd: "yes", resumeRecordFile: "next.salrec" }, throws: "resumeRecordFile requires replayFile, resumeAfterEnd(true), and a destination path." },
  { id: "resume-record-without-replay", pins: "replayFile 없는 resumeRecordFile은 구성 오류다",
    config: { resumeAfterEnd: true, resumeRecordFile: "next.salrec" }, throws: "resumeRecordFile requires replayFile, resumeAfterEnd(true), and a destination path." },
  { id: "resume-record-with-record", pins: "기록하는 구성(recordFile)에는 resumeRecordFile을 쓸 수 없다",
    config: { recordFile: "a.salrec", resumeAfterEnd: true, resumeRecordFile: "next.salrec" }, throws: "resumeRecordFile requires replayFile, resumeAfterEnd(true), and a destination path." },
  { id: "resume-record-blank", pins: "빈 resumeRecordFile은 거부한다",
    config: { replayFile: "a.salrec", resumeAfterEnd: true, resumeRecordFile: " " }, throws: "resumeRecordFile requires replayFile, resumeAfterEnd(true), and a destination path." }
];

tableTest("replayArgs·recordArgs·resolveRecording: 구성 → 인수와 경로 표",
  { REPLAY_ARGS_CASES, RECORD_ARGS_CASES, RESOLVE_RECORDING_CASES }, async () => {
  const { vscode } = fakeVscode();
  const { replayArgs, recordArgs, resolveRecording } = fresh("recordings.cjs", { vscode });
  await each(REPLAY_ARGS_CASES, async c => {
    if (c.throws) assert.throws(() => replayArgs(c.config, c.debug), { message: c.throws }, c.id);
    else assert.deepEqual(replayArgs(c.config, c.debug), c.expect, c.id);
  });
  await each(RECORD_ARGS_CASES, async c => assert.deepEqual(recordArgs(c.config), c.expect, c.id));
  await each(RESOLVE_RECORDING_CASES, async c => {
    const folder = c.folder && { uri: Uri.file(c.folder) };
    const run = () => resolveRecording(c.config, folder, "/p/src/app.sal");
    if (c.throws) assert.throws(run, { message: c.throws }, c.id);
    else if (c.same) assert.equal(run(), c.config, c.id);
    else assert.deepEqual(run(), { ...c.config, ...c.expect }, c.id);
  });
});

// 각 행: 실행 기록 저장의 입력(설정 엔진, 넘긴 파일 또는 대화 상자 응답) → runTask가 받은 이름과 인수 또는 예외.
const RECORD_RUN_CASES = [
  { id: "supplied-embedded", pins: "합성 입력을 포함한 기록은 --input과 --embed-input을 함께 넘긴다", engine: "ast",
    supplied: { file: "/r/a.salrec", input: "/r/in.txt", embedInput: true },
    expect: ["AST Recording Run", ["run", "--engine", "ast", "--record", "/r/a.salrec", "--input", "/r/in.txt", "--embed-input", "/w/app.sal"]] },
  { id: "native-setting", pins: "설정이 ast가 아니면(native 포함) MIR로 기록한다", engine: "native", supplied: { file: "/r/a.salrec" },
    expect: ["MIR Recording Run", ["run", "--engine", "mir", "--record", "/r/a.salrec", "/w/app.sal"]] },
  { id: "embed-without-input", pins: "포함할 입력 없이 --embed-input을 요구하면 거부한다", supplied: { file: "/r/a.salrec", embedInput: true },
    throws: "Select a synthetic test input file to embed." },
  { id: "not-a-uri", pins: "URI가 아닌 기록 경로는 거부한다", supplied: { file: "/r/a.salrec", raw: true },
    throws: "Select a file accessible from the extension host." },
  { id: "dialog-terminal", pins: "대화 상자로 고르면 .sal을 .salrec으로 바꾼 기본 경로를 제안하고 터미널 입력은 --input이 없다",
    saveDialog: "/r/picked.salrec", pick: "Terminal input",
    expect: ["AST Recording Run", ["run", "--engine", "ast", "--record", "/r/picked.salrec", "/w/app.sal"]],
    defaultUri: "file:///w/app.salrec", choices: ["Terminal input", "Use input file", "Include synthetic test input"] },
  { id: "dialog-cancelled", pins: "저장 대화 상자를 취소하면 실행하지 않는다", saveDialog: undefined, expect: undefined }
];

tableTest("recordRun: 입력 → 실행 기록 작업 표", { RECORD_RUN_CASES }, async () => {
  await each(RECORD_RUN_CASES, async c => {
    const picks = c.pick ? [items => items.find(i => i.label === c.pick)] : [];
    const { vscode, log } = fakeVscode({ settings: { "salus.run.engine": c.engine }, picks,
      saveDialog: c.saveDialog && Uri.file(c.saveDialog) });
    const { recordRun } = fresh("recordings.cjs", { vscode });
    let supplied;
    if (c.supplied) {
      const { file, input, embedInput, raw } = c.supplied;
      supplied = { file: raw ? file : Uri.file(file), ...(input ? { input: Uri.file(input) } : {}), embedInput };
    }
    const calls = [];
    const run = recordRun({ uri: Uri.file("/w/app.sal"), source: "/w/app.sal" }, (label, args) => { calls.push([label, args]); },
      supplied);
    if (c.throws) { await assert.rejects(run, { message: c.throws }, c.id); assert.deepEqual(calls, [], c.id); return; }
    await run;
    assert.deepEqual(calls, c.expect ? [c.expect] : [], c.id);
    if (c.defaultUri) {
      assert.equal(log.dialogs[0][1].defaultUri.toString(), c.defaultUri, c.id);
      assert.deepEqual(log.picks[0].items.map(i => i.label), c.choices, c.id);
    }
  });
});

// 판별 원문 저장소로 재생할 수 있는 여러 판 기록("sources")은 입력 파일을 고르는 것과 같은 열기 대화 상자로 저장소 폴더를
// 고른 뒤(외부 입력 기록이면 그다음에 입력 파일) 첫 문장과 패닉에서 멈추는 디버거로 연다. 취소하면 아무것도 시작하지
// 않는다. 대역 CLI는 요약 질의에 실제 CLI가 쓰는 모양(replay --info --debug-sources 1 --summary)으로 답한다. 실제 CLI와
// 어댑터의 재생은 debug.test.cjs가 확인한다.
test("replayRecording: a finished revision recording asks for its source store folder before it starts the debugger", async t => {
  const dir = scratch(t);
  const record = Uri.file(path.join(dir, "revised.salrec"));
  const reply = fields => JSON.stringify({ version: 2, engine: "mir", input: "empty", events: 0, sources: 3, debugger: false,
    replayable: false, interrupted: false, reloadCount: 2, sourcesFrom: true, ...fields });
  let serial = 0;
  const tool = fields => writeExecutable(path.join(dir, `salus-${++serial}`), `#!/bin/sh\nprintf '%s\\n' '${reply(fields)}'\n`);
  const run = async ({ fields = {}, openDialog, supplied = {} }) => {
    const { vscode, log } = fakeVscode({ openDialog });
    const { replayRecording } = fresh("recordings.cjs", { vscode });
    const target = { uri: Uri.file("/w/app.sal"), source: "/w/app.sal", compiler: tool(fields), cwd: dir };
    const result = replayRecording(target, { file: record, ...supplied });
    return { log, result };
  };
  const folder = Uri.file("/r/kept");
  const base = { name: "Salus Recording Replay - revised.salrec", type: "salus", request: "launch", program: "/w/app.sal",
    replayFile: record.fsPath };
  // 폴더 선택을 취소하면 디버거를 시작하지 않는다.
  const cancelled = await run({ openDialog: undefined });
  await cancelled.result;
  assert.deepEqual(cancelled.log.started, []);
  assert.deepEqual(cancelled.log.dialogs.map(([kind, options]) => [kind, options.title, options.canSelectFiles,
    options.canSelectFolders, options.canSelectMany, options.defaultUri.fsPath]),
    [["open", "Select Source Store Directory (keepSources) for Recording", false, true, false, dir]]);
  // 고르면 sourcesFrom을 실은 디버거 재생이다.
  const picked = await run({ openDialog: [folder] });
  await picked.result;
  assert.deepEqual(picked.log.started.map(s => [s.config, s.options]),
    [[{ ...base, sourcesFrom: "/r/kept", stopOnEntry: true, stopOnPanic: true }, undefined]]);
  // 외부 입력을 읽은 기록은 저장소 폴더를 고른 뒤 입력 파일을 고른다.
  const external = await run({ fields: { input: "external" }, openDialog: [folder] });
  await external.result;
  assert.deepEqual(external.log.dialogs.map(([, options]) => options.title),
    ["Select Source Store Directory (keepSources) for Recording", "Select Input File Used During Recording"]);
  assert.deepEqual(external.log.started[0].config, { ...base, replayInput: "/r/kept", sourcesFrom: "/r/kept",
    stopOnEntry: true, stopOnPanic: true });
  // 넘겨받은 저장소는 다시 묻지 않는다.
  const supplied = await run({ supplied: { sourcesFrom: folder } });
  await supplied.result;
  assert.deepEqual([supplied.log.dialogs, supplied.log.started[0].config.sourcesFrom], [[], "/r/kept"]);
  // 끝난 자리를 담지 않은 이전 판의 여러 판 중단 기록은 열지 않고, 폴더도 묻지 않는다(다시 기록하라고 알린다).
  const interrupted = await run({ fields: { interrupted: true, sourcesFrom: false }, openDialog: [folder] });
  await assert.rejects(interrupted.result, { message: "Interrupted recording from an older Salus lacks end location metadata. Re-record after updating Salus." });
  assert.deepEqual([interrupted.log.dialogs, interrupted.log.started], [[], []]);
});

// 끝난 자리를 담은 중단 기록("ended")은 입력 파일만 물은 뒤 첫 문장과 패닉에서 멈추는 디버거로 그 자리까지 연다. 여러 판이면
// ("endedSources") 끝까지 실행한 여러 판 기록과 같이 저장소 폴더를 먼저 고른다(취소하면 시작하지 않는다). 단일 소스(v1)의
// 같은 기록도 같은 방식으로 연다. 끝난 자리가 없는 이전 판의 중단 기록(단일 소스 포함)과 순번 없는 이전 판의 단일 소스 여러 판
// 기록은 서로 다른 문구로 알리고 아무것도 묻거나 시작하지 않는다.
test("replayRecording: an interrupted recording opens up to where it ended; the other interrupted kinds are refused apart", async t => {
  const dir = scratch(t);
  const record = Uri.file(path.join(dir, "stopped.salrec"));
  const end = { kind: "site", task: "1", revision: 1, source: 1, line: 5, column: 5, sequence: "9" };
  const shapes = {
    ended: { version: 2, engine: "mir", input: "external", events: 0, sources: 3, debugger: false, replayable: false,
      interrupted: true, reloadCount: 0, end },
    endedSources: { version: 2, engine: "mir", input: "empty", events: 0, sources: 3, debugger: false, replayable: false,
      interrupted: true, reloadCount: 1, sourcesFrom: true, end: { ...end, revision: 2 } },
    old: { version: 2, engine: "mir", input: "empty", events: 0, sources: 3, debugger: false, replayable: false,
      interrupted: true, reloadCount: 0 },
    single: { version: 1, engine: "mir", input: "empty", events: 0, replayable: false, interrupted: true, reloadCount: 0 },
    singleEnded: { version: 1, engine: "mir", input: "external", events: 0, replayable: false, interrupted: true,
      reloadCount: 0, end: { ...end, source: 0 } },
    singleSources: { version: 1, engine: "mir", input: "empty", events: 0, replayable: false, interrupted: true,
      reloadCount: 1, sourcesFrom: true, end: { ...end, source: 0, revision: 2 } },
    singleRevised: { version: 1, engine: "mir", input: "empty", events: 0, replayable: false, interrupted: false,
      reloadCount: 2, sourcesFrom: true },
    unnumbered: { version: 1, engine: "mir", input: "empty", events: 0, replayable: false, interrupted: false, reloadCount: 1 }
  };
  let serial = 0;
  const tool = reply => writeExecutable(path.join(dir, `salus-${++serial}`), `#!/bin/sh\nprintf '%s\\n' '${JSON.stringify(reply)}'\n`);
  const run = async (shape, openDialog) => {
    const { vscode, log } = fakeVscode({ openDialog });
    const { replayRecording } = fresh("recordings.cjs", { vscode });
    const target = { uri: Uri.file("/w/app.sal"), source: "/w/app.sal", compiler: tool(shapes[shape]), cwd: dir };
    return { log, result: replayRecording(target, { file: record }) };
  };
  const base = { name: "Salus Recording Replay - stopped.salrec", type: "salus", request: "launch", program: "/w/app.sal",
    replayFile: record.fsPath, stopOnEntry: true, stopOnPanic: true };
  const ended = await run("ended", [Uri.file("/r/input.txt")]);
  await ended.result;
  assert.deepEqual(ended.log.dialogs.map(([, options]) => options.title), ["Select Input File Used During Recording"]);
  assert.deepEqual(ended.log.started.map(s => [s.config, s.options]), [[{ ...base, replayInput: "/r/input.txt" }, undefined]]);
  const cancelled = await run("endedSources", undefined);
  await cancelled.result;
  assert.deepEqual([cancelled.log.dialogs.map(([, options]) => options.title), cancelled.log.started],
    [["Select Source Store Directory (keepSources) for Recording"], []]);
  const stored = await run("endedSources", [Uri.file("/r/kept")]);
  await stored.result;
  assert.deepEqual(stored.log.started.map(s => s.config), [{ ...base, sourcesFrom: "/r/kept" }]);
  // 단일 소스 프로그램의 끝난 자리를 담은 중단 기록·여러 판 기록도 연결한 프로그램의 것과 같이 연다.
  const single = await run("singleEnded", [Uri.file("/r/input.txt")]);
  await single.result;
  assert.deepEqual(single.log.started.map(s => s.config), [{ ...base, replayInput: "/r/input.txt" }]);
  for (const shape of ["singleSources", "singleRevised"]) {
    const opened = await run(shape, [Uri.file("/r/kept")]);
    await opened.result;
    assert.deepEqual([opened.log.dialogs.map(([, options]) => options.title), opened.log.started.map(s => s.config)],
      [["Select Source Store Directory (keepSources) for Recording"], [{ ...base, sourcesFrom: "/r/kept" }]], shape);
  }
  const interrupted = "Interrupted recording from an older Salus lacks end location metadata. Re-record after updating Salus.";
  for (const [shape, message] of [
    ["old", interrupted], ["single", interrupted],
    ["unnumbered", "Recording came from an older Salus without reload stop sequence numbers. Re-record with keepSources after updating Salus."]]) {
    const refused = await run(shape, [Uri.file("/r/kept")]);
    await assert.rejects(refused.result, { message }, shape);
    assert.deepEqual([refused.log.dialogs, refused.log.started], [[], []], shape);
  }
});

// ----- tasks.cjs: activateTasks -----------------------------------------------------------------------
// 원본 문자열의 자리표시자(names의 키)만 한 번에 바꾼다. 넣은 경로 안의 `$WS`·`$SALUS` 같은 글자는 다시 바꾸지 않는다.
// 이름이 겹치면 긴 이름을 먼저 맞춘다.
function substitute(text, names) {
  const keys = Object.keys(names).sort((a, b) => b.length - a.length).map(k => k.replace(/[.*+?^${}()|[\]\\]/g, "\\$&"));
  return keys.length ? text.replace(new RegExp(keys.join("|"), "g"), key => names[key]) : text;
}

// $WS(작업 폴더)와 $SALUS(대역 컴파일러)는 사례를 실행할 때 실제 경로로 바뀐다.
function fill(value, names) {
  if (typeof value === "string") return substitute(value, names);
  if (Array.isArray(value)) return value.map(v => fill(v, names));
  if (value && typeof value === "object") return Object.fromEntries(Object.entries(value).map(([k, v]) => [k, fill(v, names)]));
  return value;
}

// 작업 폴더 ws, 시작 소스 ws/src/app.sal, .salproj와 대역 컴파일러를 만든다. 대역은 project 질의에만 응답한다.
function taskWorkspace(dir) {
  const ws = path.join(dir, "ws");
  fs.mkdirSync(path.join(ws, "src"), { recursive: true });
  fs.writeFileSync(path.join(ws, "src/app.sal"), "module app;\nfn main() {}\n");
  fs.writeFileSync(path.join(ws, "app.salproj"), 'entry "src/app.sal";\n');
  // 응답 JSON은 JSON.stringify로 만들고 셸 작은따옴표로 감싸 넣는다. 경로의 $·따옴표·역슬래시를 셸과 JSON이 바꾸지 않는다.
  const reply = JSON.stringify({ salusProject: 1, entry: path.join(ws, "src/app.sal") });
  const salus = writeExecutable(path.join(dir, "bin/salus"),
    `#!/bin/sh\n[ "$1" = project ] && printf '%s\\n' ${shellQuote(reply)}\n`);
  return { ws, salus };
}

const taskView = task => ({
  name: task.name, source: task.source, definition: task.definition.type, scope: task.scope?.name ?? task.scope,
  command: task.execution.command, args: task.execution.args, options: task.execution.options,
  matchers: task.matchers, group: task.group, presentation: task.presentationOptions
});
const RUN_VIEW = { source: "salus", definition: "salus", scope: "ws", options: { cwd: "$WS/src" },
  matchers: ["$salus-compiler"], group: undefined, presentation: { reveal: 1, focus: true, panel: 2, clear: true } };
const BUILD_VIEW = { ...RUN_VIEW, name: "Build: app.sal", command: "$SALUS", args: ["build", "-o", "$WS/src/.salus-build/app", "$WS/src/app.sal"],
  group: "build-group", presentation: { reveal: 1, focus: false, panel: 2, clear: true } };
const SRC_URI = names => Uri.file(names.$WS + "/src/app.sal");

// 각 행: 설정·대화 상자 응답·종료 코드와 동작 → 실행한 작업(이름·명령·인수·옵션·문제 일치자·표시 방식), 오류·안내 메시지, 반환값.
const TASK_CASES = [
  { id: "run-default-ast", pins: "설정이 없으면 AST 인터프리터로 실행하고 소스 디렉터리에서 연다",
    act: ({ commands, names }) => commands.get("salus.runFile")(SRC_URI(names)),
    tasks: [{ ...RUN_VIEW, name: "Run: app.sal", command: "$SALUS", args: ["run", "$WS/src/app.sal"] }] },
  { id: "run-mir-setting", pins: "salus.run.engine이 mir이면 --engine mir다", settings: { "salus.run.engine": "mir" },
    act: ({ commands, names }) => commands.get("salus.runFile")(SRC_URI(names)),
    tasks: [{ ...RUN_VIEW, name: "Run: app.sal", command: "$SALUS", args: ["run", "--engine", "mir", "$WS/src/app.sal"] }] },
  { id: "run-with-pick", pins: "실행 방식 선택은 세 방식을 보여 주고 고른 방식으로 실행한다",
    picks: [items => items.find(i => i.mode === "mir")],
    act: ({ commands, names }) => commands.get("salus.runFileWith")(SRC_URI(names)),
    tasks: [{ ...RUN_VIEW, name: "Run: app.sal", command: "$SALUS", args: ["run", "--engine", "mir", "$WS/src/app.sal"] }],
    pick: { labels: ["AST Interpreter", "MIR Interpreter", "Build Native & Run"],
      options: { title: "Salus Execution Mode", placeHolder: "Select execution mode for this run." } } },
  { id: "run-with-cancel", pins: "실행 방식 선택을 취소하면 작업이 없다", picks: [() => undefined],
    act: ({ commands, names }) => commands.get("salus.runFileWith")(SRC_URI(names)), tasks: [] },
  { id: "trace", pins: "요구사항 추적은 trace FILE이다", act: ({ commands, names }) => commands.get("salus.traceFile")(SRC_URI(names)),
    tasks: [{ ...RUN_VIEW, name: "Trace Requirements: app.sal", command: "$SALUS", args: ["trace", "$WS/src/app.sal"] }] },
  { id: "verify-needs-project", pins: ".sal에서 프로젝트 검증을 부르면 .salproj를 열라고 한다",
    act: ({ commands, names }) => commands.get("salus.verifyProject")(SRC_URI(names)), tasks: [],
    errors: ["Open a .salproj file to verify."] },
  { id: "verify-project", pins: ".salproj의 시작 파일을 컴파일러에 물어 verify PROJECT를 그 디렉터리에서 실행한다", projectDoc: true,
    act: ({ commands, names }) => commands.get("salus.verifyProject")(Uri.file(names.$WS + "/app.salproj")),
    tasks: [{ ...RUN_VIEW, name: "Verify Project: app.sal", command: "$SALUS", args: ["verify", "$WS/app.salproj"] }] },
  { id: "repl", pins: "REPL은 문제 일치자 없이 repl FILE이다", act: ({ commands, names }) => commands.get("salus.startRepl")(SRC_URI(names)),
    tasks: [{ ...RUN_VIEW, name: "REPL: app.sal", command: "$SALUS", args: ["repl", "$WS/src/app.sal"], matchers: [] }] },
  { id: "build", pins: "네이티브 빌드는 소스 옆 .salus-build/<이름>에 만들고 경로를 알린다",
    act: ({ commands, names }) => commands.get("salus.buildFile")(SRC_URI(names)), tasks: [BUILD_VIEW],
    infos: ["Built executable: $WS/src/.salus-build/app"] },
  { id: "build-clang", pins: "salus.native.clangPath는 SALUS_CLANGXX 환경 변수로 넘긴다",
    settings: { "salus.native.clangPath": "clang++-18" },
    act: ({ commands, names }) => commands.get("salus.buildFile")(SRC_URI(names)),
    tasks: [{ ...BUILD_VIEW, options: { cwd: "$WS/src", env: { SALUS_CLANGXX: "clang++-18" } } }],
    infos: ["Built executable: $WS/src/.salus-build/app"] },
  { id: "build-profile", pins: "salus.build.* 설정은 네이티브 빌드 인수로 전달되고 기본값에서는 빈 목록이다",
    settings: { "salus.build.profile": "release", "salus.build.safetyClass": "C" },
    act: ({ commands, names }) => commands.get("salus.buildFile")(SRC_URI(names)),
    tasks: [{ ...BUILD_VIEW, args: ["build", "-o", "$WS/src/.salus-build/app", "--release", "--safety-class", "C", "$WS/src/app.sal"] }],
    infos: ["Built executable: $WS/src/.salus-build/app"] },
  { id: "build-and-run-workers", pins: "빌드가 성공하면 산출물을 워커 설정과 함께 문제 일치자 없이 실행한다",
    settings: { "salus.native.jobWorkers": 2, "salus.native.workerPriorities": [["High", "Normal"], ["Low", "Normal"]],
      "salus.native.jobStats": true },
    act: ({ commands, names }) => commands.get("salus.buildAndRunFile")(SRC_URI(names)),
    tasks: [BUILD_VIEW, { ...RUN_VIEW, name: "Run: app.sal", command: "$WS/src/.salus-build/app", matchers: [],
      args: ["--job-workers", "2", "--job-worker-order", "High,Normal", "--job-worker-order", "Low,Normal", "--job-stats"] }] },
  { id: "build-failed", pins: "빌드가 0이 아닌 코드로 끝나면 실행하지 않고 알린다", exits: [3],
    act: ({ commands, names }) => commands.get("salus.buildAndRunFile")(SRC_URI(names)), tasks: [BUILD_VIEW],
    errors: ["Build failed for app.sal. Check the task terminal."] },
  { id: "bad-workers", pins: "jobWorkers는 -1~64 정수다", settings: { "salus.native.jobWorkers": 65 },
    act: ({ commands, names }) => commands.get("salus.buildAndRunFile")(SRC_URI(names)), tasks: [],
    errors: ["Set salus.native.jobWorkers to an integer from -1 to 64."] },
  { id: "bad-priorities", pins: "한 워커의 등급 목록에 중복이 있으면 거부한다", settings: { "salus.native.workerPriorities": [["High", "High"]] },
    act: ({ commands, names }) => commands.get("salus.buildAndRunFile")(SRC_URI(names)), tasks: [],
    errors: ["List High, Normal, Low without duplicates for each worker in salus.native.workerPriorities."] },
  { id: "workers-mismatch", pins: "워커 수와 목록 수가 다르면 거부한다",
    settings: { "salus.native.jobWorkers": 1, "salus.native.workerPriorities": [["High"], ["Low"]] },
    act: ({ commands, names }) => commands.get("salus.buildAndRunFile")(SRC_URI(names)), tasks: [],
    errors: ["Set salus.native.jobWorkers to -1 or match the length of salus.native.workerPriorities."] },
  { id: "untrusted", pins: "신뢰하지 않은 창에서는 작업을 만들지 않는다", trusted: false,
    act: ({ commands, names }) => commands.get("salus.runFile")(SRC_URI(names)), tasks: [],
    errors: ["Salus programs can only run in a trusted workspace."] },
  { id: "program-exit-code", pins: "디버거용 runProgram은 작업의 종료 코드로 끝난다", exits: [7],
    act: ({ runProgram, names }) => runProgram(SRC_URI(names), "ast"), result: 7,
    tasks: [{ ...RUN_VIEW, name: "Run: app.sal", command: "$SALUS", args: ["run", "$WS/src/app.sal"] }] },
  { id: "program-unknown-mode", pins: "모르는 실행 방식은 거부한다", act: ({ runProgram, names }) => runProgram(SRC_URI(names), "wasm"),
    rejects: "Select a Salus execution mode: ast, mir, or native.", tasks: [] },
  { id: "program-record", pins: "기록 실행은 실행 방식을 고르지 않았으면 MIR이다",
    act: ({ runProgram, names }) => runProgram(SRC_URI(names), undefined, { recordFile: "/r/a.salrec" }), result: 0,
    tasks: [{ ...RUN_VIEW, name: "Record Run: app.sal", command: "$SALUS",
      args: ["run", "--engine", "mir", "--record", "/r/a.salrec", "$WS/src/app.sal"] }] },
  { id: "program-record-keep", pins: "디버거 없는 기록도 keepSources를 넘겨 salus run의 사용법 오류를 그대로 보인다",
    act: ({ runProgram, names }) => runProgram(SRC_URI(names), undefined, { recordFile: "/r/a.salrec", keepSources: "/r/kept" }),
    result: 0, tasks: [{ ...RUN_VIEW, name: "Record Run: app.sal", command: "$SALUS",
      args: ["run", "--engine", "mir", "--record", "/r/a.salrec", "--keep-sources", "/r/kept", "$WS/src/app.sal"] }] },
  { id: "program-replay-sources", pins: "디버거 없는 여러 판 재생은 --sources-from을 넘긴다",
    act: ({ runProgram, names }) => runProgram(SRC_URI(names), "mir", { replayFile: "/r/a.salrec", sourcesFrom: "/r/kept" }),
    result: 0, tasks: [{ ...RUN_VIEW, name: "Replay Recording: app.sal", command: "$SALUS",
      args: ["replay", "/r/a.salrec", "--source", "$WS/src/app.sal", "--sources-from", "/r/kept", "--engine", "mir"] }] },
  { id: "program-record-native", pins: "네이티브로는 기록하지 않는다",
    act: ({ runProgram, names }) => runProgram(SRC_URI(names), "native", { recordFile: "/r/a.salrec" }),
    rejects: "Select AST or MIR interpreter to record execution.", tasks: [] },
  { id: "program-replay", pins: "기록 재생은 replay 인수에 고른 엔진을 붙인다",
    act: ({ runProgram, names }) => runProgram(SRC_URI(names), "ast", { replayFile: "/r/a.salrec", replayInput: "/r/in.txt" }),
    result: 0, tasks: [{ ...RUN_VIEW, name: "Replay Recording: app.sal", command: "$SALUS",
      args: ["replay", "/r/a.salrec", "--source", "$WS/src/app.sal", "--input", "/r/in.txt", "--engine", "ast"] }] },
  { id: "program-schedule", pins: "저장한 스케줄 경로와 입력은 소스 앞에 둔다",
    act: ({ runProgram, names }) => runProgram(SRC_URI(names), "mir", { schedulePath: "v1.0/2", scheduleInput: "/r/in.txt" }),
    result: 0, tasks: [{ ...RUN_VIEW, name: "Run: app.sal", command: "$SALUS",
      args: ["run", "--engine", "mir", "--schedule-path", "v1.0/2", "--input", "/r/in.txt", "$WS/src/app.sal"] }] }
];

test("activateTasks: 등록하는 명령·디버그 구성 제공자·출력 채널", t => {
  const dir = scratch(t);
  const { vscode, log } = fakeVscode();
  fresh("tasks.cjs", { vscode }).activateTasks(context(dir));
  assert.deepEqual([...log.commands.keys()].sort(), ["salus.addLaunchConfiguration", "salus.buildAndRunFile", "salus.buildFile", "salus.cleanSourceStore",
    "salus.exploreSchedules", "salus.recordRun", "salus.replayRecording", "salus.replaySavedSchedule", "salus.runFile",
    "salus.runFileWith", "salus.runProject", "salus.saveSchedule", "salus.startRepl", "salus.traceFile", "salus.traceImpact",
    "salus.verifyProject"]);
  assert.deepEqual(log.debugProviders.map(p => [p.type, p.trigger]), [["salus", 2]]);
  assert.deepEqual(log.outputs, ["Salus Change Impact", "Salus Source Store Cleanup"]);
});

function sourceStoreCommand(dir, store, batches, { folders = [], active, trusted = true, cancel, settings, marker } = {}) {
  const { vscode, log } = fakeVscode({ folders, trusted, editor: active && { document: { uri: active } } });
  if (settings) vscode.workspace.getConfiguration = (_section, uri) => ({ get: (key, fallback) => settings(uri, key) ?? fallback });
  const calls = { dialogs: [], info: [], warnings: [], errors: [], output: "", shown: 0 };
  let batch = 0;
  vscode.window.showOpenDialog = async options => {
    calls.dialogs.push(options);
    if (options.canSelectFolders) return cancel === "store" ? undefined : [Uri.file(store)];
    if (cancel === "records" || (cancel === "more records" && batch === 1)) return;
    return batches[batch++].map(Uri.file);
  };
  vscode.window.showQuickPick = async choices => cancel === "selection" ? undefined : choices[batch < batches.length ? 1 : 0];
  vscode.window.createOutputChannel = () => ({ clear() { calls.output = ""; }, append: text => { calls.output += text; },
    appendLine: text => { calls.output += text + "\n"; }, show: () => { calls.shown++; }, dispose() {} });
  vscode.window.showInformationMessage = async (message, action) => {
    calls.info.push(message);
    assert.ok(calls.shown);
    return cancel === "review" ? undefined : action;
  };
  vscode.window.showWarningMessage = async (message, options, action) => {
    calls.warnings.push({ message, options, action });
    assert.ok(calls.output.includes("Preview"));
    return cancel === "confirm" ? undefined : action;
  };
  vscode.window.showErrorMessage = async message => { calls.errors.push(message); };
  if (cancel === "preview") vscode.window.withProgress = (options, task) => {
    assert.equal(options.cancellable, true);
    return task({}, { isCancellationRequested: true });
  };
  if (marker) vscode.window.withProgress = (options, task) => {
    assert.equal(options.cancellable, true);
    return task({}, { isCancellationRequested: false, onCancellationRequested: callback => {
      const poll = setInterval(() => { if (fs.existsSync(marker)) callback(); }, 10);
      const deadline = setTimeout(callback, 3000);
      return { dispose() { clearInterval(poll); clearTimeout(deadline); } };
    } });
  };
  fresh("recordings.cjs", { vscode }).activateSourceStore(context(dir));
  return { calls, run: () => log.commands.get("salus.cleanSourceStore")() };
}

test("source store clean-up selects the store's workspace, previews before confirmation and retains partial results", async t => {
  const dir = scratch(t);
  const first = path.join(dir, "active workspace");
  const second = path.join(dir, "store workspace");
  const store = path.join(second, "source store");
  const kept = [path.join(second, "one.salrec"), path.join(dir, "two.salrec")];
  fs.mkdirSync(store, { recursive: true });
  fs.mkdirSync(first);
  const invoked = path.join(dir, "invoked");
  const hash = "a".repeat(64), other = "b".repeat(64);
  const report = { recordings: [{ needed: 1, missing: [] }, { needed: 1, missing: [] }], stored: 3,
    unneeded: [hash, other], ignored: [] };
  const partial = { ...report, removed: [hash], failed: other, isolated: ".salus-prune-test" };
  const script = (preview, failure) => `#!/bin/sh\nprintf '%s\n' "$PWD" "$@" >>${shellQuote(invoked)}\n` +
    (failure ? "printf '%s\\n' 'cannot determine the sources' >&2\nexit 2\n"
      : `if [ "$7" = --prune ] || [ "$8" = --prune ]; then\nprintf '%s\n' ${shellQuote(JSON.stringify(partial))}\n` +
        "printf '%s\\n' 'cannot remove a source' >&2\nexit 2\nfi\n" +
        `printf '%s\n' ${shellQuote(JSON.stringify(preview))}\n`);
  const tool = opts => writeExecutable(path.join(second, "bin", "salus"), script(opts?.preview ?? report, opts?.failure));
  const args = [second, "sources", store, "--keep", kept[0], "--keep", kept[1]];
  const flow = options => sourceStoreCommand(dir, store, [[kept[0]], [kept[1]]], {
    folders: [{ uri: Uri.file(first) }, { uri: Uri.file(second) }], active: Uri.file(path.join(first, "app.sal")),
    settings: (uri, key) => key === "compilerPath" && uri.fsPath === second ? "bin/salus" : undefined, ...options
  });
  const invocations = () => fs.existsSync(invoked) ? fs.readFileSync(invoked, "utf8").trimEnd().split("\n") : [];
  tool();
  for (const exit of ["store", "records", "more records", "selection", "preview", "review", "confirm"]) {
    const command = flow({ cancel: exit });
    await command.run();
    assert.deepEqual(invocations(), ["review", "confirm"].includes(exit) ? args : [], exit);
    assert.deepEqual(command.calls.errors, [], exit);
    assert.equal(command.calls.warnings.length, exit === "confirm" ? 1 : 0, exit);
    fs.rmSync(invoked, { force: true });
  }
  const untrusted = flow({ trusted: false });
  await untrusted.run();
  assert.deepEqual([invocations(), untrusted.calls.dialogs.length, untrusted.calls.errors.length], [[], 0, 1]);

  const command = flow();
  await command.run();
  assert.deepEqual(invocations(), [...args, ...args, "--prune"]);
  assert.deepEqual(command.calls.dialogs.map(item => [item.canSelectMany, item.defaultUri.fsPath]),
    [[false, first], [true, second], [true, second]]);
  assert.equal(command.calls.warnings.length, 1);
  assert.equal(command.calls.warnings[0].options.modal, true);
  assert.match(command.calls.warnings[0].options.detail, /older recording sessions have ended.*all kept recordings/);
  assert.match(command.calls.warnings[0].options.detail, /refuses pruning an actively written store/);
  assert.ok(command.calls.output.includes(JSON.stringify(partial)));
  assert.match(command.calls.output, /cannot remove a source/);
  assert.match(command.calls.errors[0], /Failed to prune/);

  for (const preview of [{ failure: true }, { preview: { ...report, unneeded: [] } }, { preview: {} }]) {
    fs.rmSync(invoked);
    tool(preview);
    const command = flow();
    await command.run();
    assert.deepEqual(invocations(), args);
    assert.equal(command.calls.warnings.length, 0);
    if (preview.failure) assert.match(command.calls.output, /cannot determine the sources/);
    else if (preview.preview.unneeded) assert.match(command.calls.info[0], /No unneeded sources/);
    else assert.match(command.calls.errors[0], /Failed to inspect Salus source store/);
  }
  for (const strict of [false, true]) {
    fs.rmSync(invoked);
    tool({ preview: { ...report, authenticated: true } });
    const command = flow({ settings: (uri, key) => {
      if (key === "compilerPath" && uri.fsPath === second) return "bin/salus";
      if (key === "sources.requireAuthentication") {
        assert.equal(uri.fsPath, store);
        return strict;
      }
    } });
    await command.run();
    assert.deepEqual(invocations(), [...args, ...(strict ? ["--require-source-auth"] : []), ...args,
      "--require-source-auth", "--prune"]);
    assert.match(command.calls.errors[0], /Failed to prune/);
  }
  const absent = flow({ settings: (_, key) => key === "compilerPath" ? "salus-test-absent-compiler" : undefined });
  await absent.run();
  assert.match(absent.calls.output, /ENOENT/);
  assert.equal(absent.calls.warnings.length, 0);

  const marker = path.join(dir, "preview started");
  writeExecutable(path.join(second, "bin", "salus"), `#!/bin/sh\n: >${shellQuote(marker)}\nexec sleep 30\n`);
  const cancelled = flow({ marker });
  await cancelled.run();
  assert.ok(fs.existsSync(marker));
  assert.deepEqual([cancelled.calls.warnings, cancelled.calls.errors, cancelled.calls.info], [[], [], []]);
});

test("source store clean-up uses the bundled CLI and inherited recording key without an open program", async t => {
  const dir = scratch(t);
  const state = path.join(dir, "key home");
  const previousState = process.env.XDG_STATE_HOME;
  process.env.XDG_STATE_HOME = state;
  t.after(() => { if (previousState === undefined) delete process.env.XDG_STATE_HOME; else process.env.XDG_STATE_HOME = previousState; });
  const store = path.join(dir, "source store");
  const kept = [path.join(dir, "keep one.salrec"), path.join(dir, "keep two.salrec")];
  const dropped = path.join(dir, "drop.salrec");
  const digests = [...kept, dropped].map((record, i) => {
    const source = path.join(dir, `source ${i}.sal`);
    const contents = `module store;\nfn main() { io::println(${i}); }\n`;
    fs.writeFileSync(source, contents);
    execFileSync(compiler, ["debug", "--record", record, "--keep-sources", store, source], { input: "c\n", stdio: "pipe" });
    return require("node:crypto").createHash("sha256").update(contents).digest("hex");
  });
  writeExecutable(path.join(dir, "extension", "bin", "salus"), `#!/bin/sh\nexec ${shellQuote(compiler)} "$@"\n`);
  const cancelled = sourceStoreCommand(dir, store, [kept], { cancel: "confirm" });
  await cancelled.run();
  assert.deepEqual(cancelled.calls.errors, []);
  assert.deepEqual(fs.readdirSync(store), [...digests].sort());
  const run = sourceStoreCommand(dir, store, [kept]);
  await run.run();
  assert.deepEqual(run.calls.errors, []);
  assert.deepEqual(fs.readdirSync(store), digests.slice(0, 2).sort());
  assert.match(run.calls.output, new RegExp(`"removed":\\["${digests[2]}"\\]`));
  assert.match(run.calls.info.at(-1), /Finished cleaning Salus source store/);
  assert.ok(kept.every(file => fs.existsSync(file)));
});

tableTest("activateTasks: 명령 → 실행한 작업 표", { TASK_CASES }, async t => {
  await each(TASK_CASES, async c => {
    const dir = path.join(scratch(t), c.id);
    const { ws, salus } = taskWorkspace(dir);
    const names = { $WS: ws, $SALUS: salus };
    const documents = [textDocument(SRC_URI(names), "module app;\nfn main() {}\n")];
    if (c.projectDoc) documents.push(textDocument(Uri.file(ws + "/app.salproj"), 'entry "src/app.sal";\n', { languageId: "salus-project" }));
    const { vscode, log } = fakeVscode({ settings: { "salus.compilerPath": salus, ...c.settings }, trusted: c.trusted ?? true,
      folders: [{ uri: Uri.file(ws), name: "ws" }], documents, picks: c.picks, exits: c.exits });
    const runProgram = fresh("tasks.cjs", { vscode }).activateTasks(context(dir));
    const run = c.act({ commands: log.commands, runProgram, names });
    if (c.rejects) await assert.rejects(run, { message: c.rejects }, c.id);
    else assert.equal(await run, c.result, c.id);
    assert.deepEqual(log.executed.map(taskView), fill(c.tasks, names), c.id);
    assert.deepEqual(log.executed.map(task => task.definition.id),
      log.executed.map((_, i) => `${process.pid}-${i + 1}`), c.id); // 작업 id는 프로세스 번호와 순번이다.
    assert.deepEqual(log.errors, fill(c.errors || [], names), c.id);
    assert.deepEqual(log.infos, fill(c.infos || [], names), c.id);
    if (c.pick) assert.deepEqual({ labels: log.picks[0].items.map(i => i.label), options: log.picks[0].options }, c.pick, c.id);
  });
});

// ----- launch.cjs: salus.addLaunchConfiguration --------------------------------------------------------
// 각 행: 신뢰·대상 문서·고른 항목·launch.json 상태 → 오류, 빠른 선택 항목, 저장한 launch.json, 안내 메시지, 반환값.
const LAUNCH_JSON_AST = '{\n    "version": "0.2.0",\n    "configurations": [\n        {\n            "type": "salus",\n' +
  '            "request": "launch",\n            "name": "Salus · src/app.sal · AST Interpreter",\n' +
  '            "program": "src/app.sal",\n            "runMode": "ast",\n            "noDebug": true\n        }\n    ]\n}\n';
const LAUNCH_CASES = [
  { id: "untrusted", pins: "신뢰하지 않은 창에서는 구성을 추가하지 않는다", trusted: false, file: "src/app.sal",
    errors: ["Trust the workspace to add a project launch configuration."] },
  { id: "outside-folder", pins: "작업 폴더 밖 파일은 거부한다", file: "/elsewhere/app.sal",
    errors: ["Open a .sal file saved inside a project folder."] },
  { id: "project-file", pins: ".salproj는 대상이 아니다", file: "app.salproj", errors: ["Open a .sal file saved inside a project folder."] },
  { id: "choices", pins: "현재 실행 방식(mir)을 맨 앞에 두고 폴더 기준 상대 경로로 세 구성을 제안한다", file: "src/app.sal",
    settings: { "salus.run.engine": "mir" }, choose: () => undefined,
    choices: [
      { label: "MIR Interpreter", description: "src/app.sal", config: { type: "salus", request: "launch",
        name: "Salus · src/app.sal · MIR Interpreter", program: "src/app.sal", runMode: "mir" } },
      { label: "AST Interpreter", description: "src/app.sal", config: { type: "salus", request: "launch",
        name: "Salus · src/app.sal · AST Interpreter", program: "src/app.sal", runMode: "ast", noDebug: true } },
      { label: "Build Native & Run", description: "src/app.sal", config: { type: "salus", request: "launch",
        name: "Salus · src/app.sal · Build Native & Run", program: "src/app.sal", runMode: "native", noDebug: true } }],
    options: { title: "Add Project Launch Configuration", placeHolder: "Select a configuration to save to ws/.vscode/launch.json." } },
  { id: "write-empty", pins: "비어 있는 launch.json에 공백 4칸 서식으로 구성을 쓰고 저장한다", file: "src/app.sal", launch: "",
    choose: items => items.find(i => i.config.runMode === "ast"), text: LAUNCH_JSON_AST, saved: 1,
    infos: ["Select configuration 'Salus · src/app.sal · AST Interpreter' in Run and Debug."],
    result: { name: "Salus · src/app.sal · AST Interpreter", status: "saved" } },
  { id: "write-dirty", pins: "저장하지 않은 launch.json에는 편집만 넣고 저장은 작성자에게 맡긴다", file: "src/app.sal", launch: "",
    dirty: true, choose: items => items.find(i => i.config.runMode === "ast"), text: LAUNCH_JSON_AST, saved: 0,
    infos: ["Save launch.json to use configuration 'Salus · src/app.sal · AST Interpreter'."],
    result: { name: "Salus · src/app.sal · AST Interpreter", status: "pending" } },
  { id: "already-present", pins: "같은 구성이 이미 있으면 편집하지 않는다", file: "src/app.sal", launch: LAUNCH_JSON_AST,
    choose: items => items.find(i => i.config.runMode === "ast"), text: LAUNCH_JSON_AST, saved: 0,
    infos: ["Select configuration 'Salus · src/app.sal · AST Interpreter' in Run and Debug."],
    result: { name: "Salus · src/app.sal · AST Interpreter", status: "exists" } },
  { id: "literal-name", pins: "파일 이름의 %와 ${는 이름에서 %25·%24{로, program에서는 file:./ URL로 적는다", file: "src/a%b ${x}.sal",
    choose: () => undefined, first: {
      label: "AST Interpreter", description: "src/a%b ${x}.sal", config: { type: "salus", request: "launch",
        name: "Salus · src/a%25b %24{x}.sal · AST Interpreter", program: "file:./src/a%25b%20%24%7Bx%7D.sal", runMode: "ast", noDebug: true } } }
];

tableTest("addLaunchConfiguration: 대상과 선택 → launch.json 편집 표", { LAUNCH_CASES }, async t => {
  await each(LAUNCH_CASES, async c => {
    const dir = path.join(scratch(t), c.id);
    const ws = path.join(dir, "ws");
    fs.mkdirSync(path.join(ws, ".vscode"), { recursive: true });
    const target = path.isAbsolute(c.file) ? Uri.file(c.file) : Uri.file(path.join(ws, c.file));
    const launchDoc = c.launch !== undefined && textDocument(Uri.file(path.join(ws, ".vscode/launch.json")), c.launch,
      { languageId: "jsonc", isDirty: !!c.dirty });
    const state = { trusted: c.trusted ?? true, settings: c.settings || {}, folders: [{ uri: Uri.file(ws), name: "ws" }],
      documents: launchDoc ? [launchDoc] : [], picks: c.choose ? [c.choose] : [],
      applyEdit(edit) {
        for (const change of edit.changes) {
          const text = launchDoc.getText();
          launchDoc.setText(text.slice(0, launchDoc.offsetAt(change.range.start)) + change.text + text.slice(launchDoc.offsetAt(change.range.end)));
        }
        return true;
      } };
    const { vscode, log } = fakeVscode(state);
    fresh("launch.cjs", { vscode }).registerProjectLaunch(context(dir), path.join(dir, "schedules-v1"));
    const result = await log.commands.get("salus.addLaunchConfiguration")(target);
    assert.deepEqual(log.errors, c.errors || [], c.id);
    if (c.choices) assert.deepEqual(log.picks[0].items, c.choices, c.id);
    if (c.options) assert.deepEqual(log.picks[0].options, c.options, c.id);
    if (c.first) assert.deepEqual(log.picks[0].items[0], c.first, c.id);
    if (c.text !== undefined) assert.equal(launchDoc.getText(), c.text, c.id);
    if (c.saved !== undefined) assert.equal(launchDoc.saved || 0, c.saved, c.id);
    assert.deepEqual(log.infos, c.infos || [], c.id);
    assert.deepEqual(result, c.result, c.id);
  });
});

// ----- testing.cjs: activateTesting -------------------------------------------------------------------
const TRACE_EXAMPLE = path.join(REPO, "examples/traceability.sal");

function testingSetup(t, extra = {}) {
  const dir = scratch(t);
  const uri = Uri.file(TRACE_EXAMPLE);
  const doc = textDocument(uri, fs.readFileSync(TRACE_EXAMPLE, "utf8"));
  const harness = fakeVscode({ settings: { "salus.compilerPath": compiler }, folders: [{ uri: Uri.file(REPO), name: "salus-lang" }],
    documents: [doc], ...extra });
  fresh("testing.cjs", { vscode: harness.vscode }).activateTesting(context(dir));
  return { ...harness, uri, controller: harness.log.controllers[0] };
}

const itemView = item => ({ id: item.id, label: item.label, description: item.description, tags: item.tags.map(tag => tag.id),
  range: item.range && plain(item.range), children: item.children.ids().map(id => itemView(item.children.get(id))) });

test("activateTesting: 테스트 컨트롤러·실행 프로필·명령·감시 대상을 등록한다", t => {
  const { log, controller } = testingSetup(t, { trusted: false });
  assert.deepEqual([controller.id, controller.label], ["salus-tests", "Salus"]);
  // [이름, 종류(Run=1), 기본 프로필] 순서다. AST가 기본이다.
  assert.deepEqual(controller.profiles.map(p => [p.name, p.kind, p.isDefault]), [["AST Interpreter", 1, true],
    ["Compare AST, MIR & Native", 1, false], ["MIR Interpreter", 1, false], ["Native", 1, false]]);
  assert.deepEqual([...log.commands.keys()], ["salus.testFile", "salus.testById", "salus.testByTestId"]);
  assert.deepEqual(log.watchers, ["**/*.sal"]);
  assert.equal(controller.items.size, 0); // 신뢰하지 않은 창에서는 탐색하지 않는다.
});

test("activateTesting: 예제의 #[test]와 #[verifies]를 컴파일러로 찾아 트리를 만들고 실행한다", async t => {
  const { log, controller, uri, state } = testingSetup(t);
  await controller.resolveHandler(undefined);
  assert.deepEqual(controller.items.ids(), [uri.toString()]);
  assert.deepEqual(itemView(controller.items.get(uri.toString())), {
    id: uri.toString(), label: "traceability.sal", description: "examples/traceability.sal", tags: [], range: undefined,
    children: [
      { id: "accepts_endpoints", label: "accepts_endpoints", description: "RC-CAPACITY, REQ-BATCH-SIZE",
        tags: ["RC-CAPACITY", "REQ-BATCH-SIZE"], children: [],
        range: { start: { line: 12, character: 0 }, end: { line: 17, character: 1 } } },
      { id: "rejects_outside_range", label: "rejects_outside_range", description: "RC-CAPACITY", tags: ["RC-CAPACITY"],
        children: [], range: { start: { line: 19, character: 0 }, end: { line: 26, character: 1 } } }]
  });
  // 파일의 테스트 전체(AST)와 ID 하나로 고른 테스트를 실제 컴파일러로 실행한다. 명령이 돌려준 집계와 함께, 탐색기의
  // 항목마다 대기→시작→통과가 표시되고 실행이 한 번 끝나는지(end) 대조한다.
  assert.deepEqual(await log.commands.get("salus.testFile")(uri), { passed: 2, failed: 0 });
  state.picks = [ids => ids.find(id => id === "REQ-BATCH-SIZE")];
  assert.deepEqual(await log.commands.get("salus.testById")(uri), { passed: 1, failed: 0 });
  assert.deepEqual({ items: log.picks[0].items, options: log.picks[0].options },
    { items: ["RC-CAPACITY", "REQ-BATCH-SIZE"], options: { title: "Requirement or Risk Control ID to Test" } });
  assert.deepEqual(controller.runs.map(run => run.events), [
    [["enqueued", "accepts_endpoints"], ["enqueued", "rejects_outside_range"], ["started", "accepts_endpoints"],
      ["started", "rejects_outside_range"], ["passed", "accepts_endpoints"], ["passed", "rejects_outside_range"], ["end"]],
    [["enqueued", "accepts_endpoints"], ["started", "accepts_endpoints"], ["passed", "accepts_endpoints"], ["end"]]]);
});

test("activateTesting: 실패한 테스트는 탐색기에 failed와 실패 위치를 표시하고 통과한 테스트와 섞지 않는다", async t => {
  // 통과(4행의 passes)와 단언 실패(9행의 fails, 단언은 10:5)가 하나씩인 파일이다. 위치는 0 기준 행·열로 적힌다.
  const file = path.join(scratch(t), "mixed.sal");
  fs.writeFileSync(file, "module mixed;\n\n#[test]\nfn passes() {\n    assert(true);\n}\n\n#[test]\nfn fails() {\n" +
    "    assert(1 == 2);\n}\n");
  const { log, controller } = testingSetup(t, { documents: [] });
  assert.deepEqual(await log.commands.get("salus.testFile")(Uri.file(file)), { passed: 1, failed: 1 });
  assert.deepEqual(controller.runs.map(run => run.events), [[
    ["enqueued", "passes"], ["enqueued", "fails"], ["started", "passes"], ["started", "fails"], ["passed", "passes"],
    ["failed", "fails", "[E_RUNTIME] assertion failed @9:4-5"], ["end"]]]);
});

test("activateTesting: 테스트가 없거나 ID 연결이 없는 파일은 안내만 한다", async t => {
  for (const [file, command, info] of [
    ["examples/hello.sal", "salus.testFile", "No #[test] functions found in this file."],
    ["examples/arrays.sal", "salus.testById", "No #[verifies] tests found in this file."]]) {
    const { log, controller } = testingSetup(t);
    assert.equal(await log.commands.get(command)(Uri.file(path.join(REPO, file))), undefined, file);
    assert.deepEqual(log.infos, [info], file);
    assert.deepEqual(controller.runs, [], file); // 안내로 끝나면 탐색기에 실행을 만들지 않는다.
  }
});

// ----- debug.cjs: activateDebug -----------------------------------------------------------------------
function debugSetup(t, extra = {}) {
  const dir = scratch(t);
  const ws = path.join(dir, "ws");
  fs.mkdirSync(path.join(ws, "src"), { recursive: true });
  fs.writeFileSync(path.join(ws, "src/app.sal"), "module app;\nfn main() {}\n");
  const doc = textDocument(Uri.file(path.join(ws, "src/app.sal")), "module app;\nfn main() {}\n");
  const folder = { uri: Uri.file(ws), name: "ws" };
  const harness = fakeVscode({ settings: { "salus.compilerPath": "salus" }, folders: [folder], documents: [doc], ...extra(doc) });
  const ran = [];
  fresh("debug.cjs", { vscode: harness.vscode }).activateDebug(context(dir), async (...args) => { ran.push(args); return 0; });
  const provider = harness.log.debugProviders[0].provider;
  return { ...harness, ws, doc, folder, provider, ran, names: { $WS: ws } };
}

// 각 행: 신뢰·활성 편집기·시작 구성 → resolveDebugConfiguration의 결과(same은 받은 객체 그대로) 또는 예외.
const DEBUG_RESOLVE_CASES = [
  { id: "untrusted", pins: "신뢰하지 않은 창은 디버깅을 시작하지 않는다(null)", state: () => ({ trusted: false }), config: {}, expect: null },
  { id: "other-editor", pins: "빈 구성에 Salus가 아닌 편집기면 VS Code의 기본 처리에 맡긴다(undefined)",
    state: doc => ({ editor: { document: { ...doc, languageId: "plaintext" } } }), config: {}, expect: undefined },
  { id: "empty-config", pins: "빈 구성(F5)은 활성 Salus 문서를 program으로 하는 launch 구성이 된다",
    state: doc => ({ editor: { document: doc } }), config: {},
    expect: { type: "salus", request: "launch", name: "Debug Salus File", program: "$WS/src/app.sal" } },
  { id: "file-variable", pins: "${file}은 활성 문서의 경로로 바꾼다", state: doc => ({ editor: { document: doc } }),
    config: { type: "salus", request: "launch", name: "x", program: "${file}" },
    expect: { type: "salus", request: "launch", name: "x", program: "$WS/src/app.sal" } },
  { id: "explicit", pins: "program을 적은 구성은 그대로 둔다", state: () => ({}),
    config: { type: "salus", request: "launch", name: "x", program: "/abs/a.sal" }, same: true },
  { id: "file-without-editor", pins: "${file}인데 열린 문서가 없으면 파일을 열라고 한다", state: () => ({}),
    config: { type: "salus", request: "launch", name: "x", program: "${file}" }, throws: "Open a Salus file to run." }
];

// 각 행: 변수를 치환한 구성과 작업 폴더 → 경로를 해석한 구성 또는 예외.
const DEBUG_SUBSTITUTED_CASES = [
  { id: "relative-no-folder", pins: "작업 폴더 없이 상대 경로 program은 거부한다", folder: false, config: { program: "src/app.sal" },
    throws: "Specify an absolute path to the Salus file to debug." },
  { id: "not-a-string", pins: "문자열이 아닌 program은 거부한다", folder: true, config: { program: 3 },
    throws: "Specify an absolute path to the Salus file to debug." },
  { id: "record", pins: "program과 recordFile을 작업 폴더 기준 절대 경로로 바꾼다", folder: true,
    config: { program: "src/app.sal", recordFile: "out.salrec" },
    expect: { program: "$WS/src/app.sal", recordFile: "$WS/out.salrec" } },
  { id: "record-keep", pins: "keepSources도 작업 폴더 기준 절대 경로로 바꾼다", folder: true,
    config: { program: "src/app.sal", recordFile: "out.salrec", keepSources: "kept" },
    expect: { program: "$WS/src/app.sal", recordFile: "$WS/out.salrec", keepSources: "$WS/kept" } },
  { id: "replay-sources", pins: "sourcesFrom도 작업 폴더 기준 절대 경로로 바꾼다", folder: true,
    config: { program: "src/app.sal", replayFile: "a.salrec", sourcesFrom: "kept" },
    expect: { program: "$WS/src/app.sal", replayFile: "$WS/a.salrec", sourcesFrom: "$WS/kept" } },
  { id: "file-url", pins: "file:./ 형식의 program은 작업 폴더 기준으로 읽는다", folder: true, config: { program: "file:./src/app.sal" },
    expect: { program: "$WS/src/app.sal" } },
  { id: "schedule-input", pins: "scheduleInput은 작업 폴더 기준이다", folder: true,
    config: { program: "src/app.sal", schedulePath: "v1.0/2", scheduleInput: "in.txt" },
    expect: { program: "$WS/src/app.sal", schedulePath: "v1.0/2", scheduleInput: "$WS/in.txt" } },
  { id: "bad-schedule-path", pins: "v1 경로 형식이 아니면 거부한다", folder: true, config: { program: "src/app.sal", schedulePath: "v2" },
    throws: "Enter a v1 schedule path from schedule exploration in schedulePath." },
  { id: "replay-with-schedule", pins: "재생과 스케줄 경로를 함께 쓰지 않는다", folder: true,
    config: { program: "src/app.sal", replayFile: "a.salrec", schedulePath: "v1" },
    throws: "Recordings use their own schedule; remove schedule exploration settings." }
];

tableTest("activateDebug: 시작 구성 해석 표", { DEBUG_RESOLVE_CASES, DEBUG_SUBSTITUTED_CASES }, async t => {
  await each(DEBUG_RESOLVE_CASES, async c => {
    const { provider, names } = debugSetup(t, c.state);
    const run = provider.resolveDebugConfiguration(undefined, c.config);
    if (c.throws) await assert.rejects(run, { message: c.throws }, c.id);
    else if (c.same) assert.equal(await run, c.config, c.id);
    else assert.deepEqual(await run, fill(c.expect, names), c.id);
  });
  await each(DEBUG_SUBSTITUTED_CASES, async c => {
    const { provider, folder, names } = debugSetup(t, () => ({}));
    const run = provider.resolveDebugConfigurationWithSubstitutedVariables(c.folder ? folder : undefined, c.config);
    if (c.throws) await assert.rejects(run, { message: c.throws }, c.id);
    else assert.deepEqual(await run, fill(c.expect, names), c.id);
  });
});

// 판별 원문 저장소로 재생하는 구성은 원래 경로가 없거나 FIFO·디렉터리·읽을 수 없는 파일이면 그 문서를 열지 않고(열기는
// 실패하거나 FIFO에서 기다린다) 경로 그대로 넘긴다. 처리계가 저장소의 원문을 쓴다. 읽을 수 있는 정규 파일이면 이전처럼 저장한
// 문서를 쓰고, 저장소 없는 재생과 일반 디버깅은 이전처럼 문서를 연다(없는 파일은 열기 실패).
test("activateDebug: a replay from a source store resolves a missing or special start path without opening it", async t => {
  const { provider, folder, ws } = debugSetup(t, () => ({}));
  const fifo = path.join(ws, "src/fifo.sal"), gone = path.join(ws, "src/gone.sal"), locked = path.join(ws, "src/locked.sal");
  execFileSync("mkfifo", [fifo]);
  fs.writeFileSync(locked, "module locked;\n");
  fs.chmodSync(locked, 0);
  const programs = [fifo, gone, path.join(ws, "src"), locked];
  for (const program of programs) {
    const asked = Date.now();
    const resolved = await provider.resolveDebugConfigurationWithSubstitutedVariables(folder,
      { program, replayFile: "a.salrec", sourcesFrom: "kept" });
    assert.ok(Date.now() - asked < 1000, program);
    assert.deepEqual(resolved, { program, replayFile: path.join(ws, "a.salrec"), sourcesFrom: path.join(ws, "kept") }, program);
  }
  const regular = await provider.resolveDebugConfigurationWithSubstitutedVariables(folder,
    { program: "src/app.sal", replayFile: "a.salrec", sourcesFrom: "kept" });
  assert.equal(regular.program, path.join(ws, "src/app.sal"));
  await assert.rejects(provider.resolveDebugConfigurationWithSubstitutedVariables(folder, { program: gone, replayFile: "a.salrec" }));
  await assert.rejects(provider.resolveDebugConfigurationWithSubstitutedVariables(folder, { program: gone }));
});

// 판별 원문 저장소로 재생하는 구성에서 .salproj의 entry가 없거나 FIFO·디렉터리·읽을 수 없는 파일이면, entry 문서를 열지
// 않고 처리계에 물은 entry 경로를 그대로 넘긴다. 읽을 수 있는 entry면 이전처럼 저장한 문서다. 매니페스트 자체가 특수 파일이면
// 매니페스트 경로 그대로다(처리계가 기다리지 않고 E_PROJECT_IO로 끝낸다).
test("activateDebug: a replay from a source store resolves the entry of a project whose entry file is gone or special", async t => {
  const binary = process.env.SALUS_TEST_COMPILER || path.resolve(__dirname, "../../../compiler/prototype/build/salus");
  const { provider, folder, ws } = debugSetup(t, () => ({ settings: { "salus.compilerPath": binary } }));
  const manifest = path.join(ws, "app.salproj"), entry = path.join(ws, "src/entry.sal");
  fs.writeFileSync(manifest, 'entry "src/entry.sal";\n');
  const config = { program: manifest, replayFile: "a.salrec", sourcesFrom: "kept" };
  const expected = program => ({ program, replayFile: path.join(ws, "a.salrec"), sourcesFrom: path.join(ws, "kept") });
  const kinds = {
    missing: () => {}, fifo: () => execFileSync("mkfifo", [entry]), directory: () => fs.mkdirSync(entry),
    unreadable: () => { fs.writeFileSync(entry, "module entry;\n"); fs.chmodSync(entry, 0); }
  };
  for (const [kind, make] of Object.entries(kinds)) {
    fs.rmSync(entry, { recursive: true, force: true });
    make();
    const asked = Date.now();
    assert.deepEqual(await provider.resolveDebugConfigurationWithSubstitutedVariables(folder, config), expected(entry), kind);
    assert.ok(Date.now() - asked < 3000, kind);
  }
  fs.rmSync(entry, { recursive: true, force: true });
  fs.rmSync(manifest);
  execFileSync("mkfifo", [manifest]);
  assert.deepEqual(await provider.resolveDebugConfigurationWithSubstitutedVariables(folder, config), expected(manifest));
});

// 저장소 재생의 처리계는 원래 시작 소스의 디렉터리가 없어졌으면 그 위의 있는 디렉터리에서 시작한다(인수는 모두 절대 경로다).
// 일반 디버깅과 저장소 없는 재생의 작업 디렉터리는 이전과 같은 시작 소스의 디렉터리다. Ctrl+F5(noDebug)의 저장소 재생도
// 문서를 열지 않고 있는 디렉터리에서 작업을 만든다.
test("activateDebug and activateTasks: a replay from a source store runs in an existing directory when the source directory is gone", async t => {
  const real = require("node:child_process");
  const calls = [];
  const spawn = (file, args, options) => { calls.push({ args, cwd: options.cwd }); throw Object.assign(new Error("stub"), { code: "EACCES" }); };
  const dir = scratch(t);
  const ws = path.join(dir, "ws");
  fs.mkdirSync(path.join(ws, "src"), { recursive: true });
  const folder = { uri: Uri.file(ws), name: "ws" };
  const harness = fakeVscode({ settings: { "salus.compilerPath": "salus" }, folders: [folder] });
  fresh("debug.cjs", { vscode: harness.vscode, "node:child_process": { ...real, spawn } })
    .activateDebug(context(dir), async () => 0);
  const factory = harness.log.debugFactories[0].factory;
  const launch = config => new Promise(resolve => {
    const descriptor = factory.createDebugAdapterDescriptor({ workspaceFolder: folder });
    descriptor.impl.onDidSendMessage(message => {
      if (message.type === "response" && message.command === "launch") { descriptor.impl.dispose(); resolve(message); }
    });
    descriptor.impl.handleMessage({ seq: 1, type: "request", command: "initialize", arguments: { adapterID: "salus" } });
    descriptor.impl.handleMessage({ seq: 2, type: "request", command: "launch", arguments: config });
    descriptor.impl.handleMessage({ seq: 3, type: "request", command: "configurationDone", arguments: {} });
  });
  const gone = path.join(ws, "src/gone/deeper/app.sal");
  const kept = { replayFile: path.join(ws, "a.salrec"), sourcesFrom: path.join(ws, "kept") };
  for (const [config, cwd] of [[{ program: gone, ...kept }, path.join(ws, "src")],
    [{ program: path.join(ws, "src/app.sal"), ...kept }, path.join(ws, "src")],
    [{ program: gone }, path.dirname(gone)], [{ program: gone, replayFile: kept.replayFile }, path.dirname(gone)]]) {
    calls.length = 0;
    const answer = await launch(config);
    assert.equal(answer.success, false, JSON.stringify(config));
    assert.deepEqual(calls.map(call => call.cwd), [cwd], JSON.stringify(config));
  }
  // Ctrl+F5: 저장소 재생의 작업은 문서를 열지 않고 있는 디렉터리에서 실행한다.
  const tasks = fakeVscode({ settings: { "salus.compilerPath": "salus" }, folders: [folder] });
  const runProgram = fresh("tasks.cjs", { vscode: tasks.vscode }).activateTasks(context(dir));
  await runProgram(Uri.file(gone), undefined, kept);
  assert.deepEqual(tasks.log.executed.map(task => [task.execution.options.cwd, task.execution.args]),
    [[path.join(ws, "src"), ["replay", kept.replayFile, "--source", gone, "--sources-from", kept.sourcesFrom]]]);
});

test("activateDebug: 등록 내용과 디버그 명령", async t => {
  const { log, doc, names } = debugSetup(t, () => ({}));
  assert.deepEqual(log.debugProviders.map(p => [p.type, p.trigger]), [["salus", undefined]]);
  assert.deepEqual(log.debugFactories.map(f => f.type), ["salus"]);
  assert.deepEqual([...log.commands.keys()], ["salus.reloadFunctions", "salus.debugFile"]);
  // 현재 파일 디버그는 파일 이름을 붙인 launch 구성으로 시작한다.
  assert.equal(await log.commands.get("salus.debugFile")(doc.uri), true);
  assert.deepEqual(log.started.map(s => ({ folder: s.folder.name, config: s.config, options: s.options })), [{ folder: "ws",
    config: fill({ name: "Salus · app.sal", type: "salus", request: "launch", program: "$WS/src/app.sal" }, names), options: undefined }]);
  // 디버그 세션이 없으면 함수 본문 적용은 안내 후 false다.
  assert.equal(await log.commands.get("salus.reloadFunctions")(), false);
  assert.deepEqual(log.errors, ["Reload function bodies during a regular Salus F5 debug session."]);
  const descriptor = log.debugFactories[0].factory.createDebugAdapterDescriptor({ workspaceFolder: undefined });
  assert.deepEqual(Object.keys(descriptor.impl), ["onDidSendMessage", "handleMessage", "dispose"]);
  descriptor.impl.dispose();
});

test("activateDebug enables manual and on-save replay reload only for the resumed session", async t => {
  const { state, doc, log, listeners, ws } = debugSetup(t, () => ({ settings: { "salus.debug.reloadOnSave": true } }));
  const requests = [];
  const session = state.session = { id: "replay", type: "salus",
    configuration: { program: doc.uri.fsPath, replayFile: path.join(ws, "first.salrec") },
    async customRequest(command) { requests.push(command); return { status: "applied", revision: 2 }; } };
  const mod = { uri: Uri.file(path.join(ws, "src/step.sal")) };
  const reload = log.commands.get("salus.reloadFunctions");
  const [receive] = listeners.onDidReceiveDebugSessionCustomEvent;
  const [save] = listeners.onDidSaveTextDocument;
  const [terminate] = listeners.onDidTerminateDebugSession;
  receive({ session, event: "salus/sources", body: { files: [{ path: mod.uri.fsPath }] } });
  save(mod);
  assert.equal(await reload(), false);
  assert.deepEqual(requests, []);
  receive({ session, event: "salus/resumeReload" });
  save(doc);
  assert.deepEqual(await reload(), { status: "applied", revision: 2 });
  save(mod);
  await new Promise(resolve => setImmediate(resolve));
  assert.deepEqual(requests, ["salus/reload", "salus/reload"]);
  terminate(session);
  save(mod);
  assert.equal(await reload(), false);
  assert.deepEqual(requests, ["salus/reload", "salus/reload"]);
});

// ----- language-client.cjs: activateNavigation --------------------------------------------------------
function fakeLanguageClient() {
  const clients = [];
  class LanguageClient {
    constructor(id, name, server, options) {
      Object.assign(this, { id, name, server, options, requests: new Map(), notifications: [], running: false, stops: 0 });
      clients.push(this);
    }
    onRequest(method, handler) { this.requests.set(method, handler); }
    start() { this.running = true; return Promise.resolve(); }
    isRunning() { return this.running; }
    sendRequest(method, params) { this.asked = [method, params]; return Promise.resolve(this.answer); }
    sendNotification(method) { this.notifications.push(method); }
    stop() { this.running = false; this.stops++; return Promise.resolve(); }
  }
  return { module: { LanguageClient, TransportKind: { stdio: 0, ipc: 1 } }, clients };
}

function navigationSetup(t, extra = {}) {
  const dir = scratch(t);
  const client = fakeLanguageClient();
  const harness = fakeVscode(extra);
  const childProcessMock = extra.realProbe ? {} : {
    "node:child_process": {
      ...require("node:child_process"),
      execFile(file, args, options, callback) {
        if (Array.isArray(args) && args[0] === "lsp" && typeof callback === "function") {
          const body = JSON.stringify({ jsonrpc: "2.0", id: 1, result: { serverInfo: { name: "salus-lsp" } } });
          const frame = `Content-Length: ${Buffer.byteLength(body, "utf8")}\r\n\r\n${body}`;
          Promise.resolve().then(() => callback(null, frame, ""));
          return { stdin: { on() {}, end() {} } };
        }
        return realExecFile(file, args, options, callback);
      }
    }
  };
  const stop = fresh("language-client.cjs", {
    vscode: harness.vscode,
    "vscode-languageclient/node": client.module,
    ...childProcessMock
  }).activateNavigation(context(dir, "/ext"));
  return { ...harness, clients: client.clients, stop };
}

async function waitForClient(clients) {
  const deadline = Date.now() + 2000;
  while (clients.length === 0 && Date.now() < deadline) {
    await new Promise(resolve => setTimeout(resolve, 5));
  }
  assert.ok(clients.length > 0, "expected language client");
  return clients[0];
}

const SELECTOR = [{ scheme: "file", language: "salus" }, { scheme: "untitled", language: "salus" },
  { scheme: "vscode-remote", language: "salus" }];

test("activateNavigation: 기본 native 모드와 legacy 모드 전환, 신뢰 및 설정 변화", async t => {
  // 1. Default mode is native and tolerates empty textDocuments (document === undefined).
  {
    const { clients, listeners, state, stop } = navigationSetup(t, { trusted: false, settings: { "salus.compilerPath": "salus-dev" } });
    assert.equal(clients.length, 0);
    state.trusted = true;
    listeners.onDidGrantWorkspaceTrust.forEach(l => l());
    const client = await waitForClient(clients);
    assert.deepEqual({ id: client.id, name: client.name, server: client.server, options: client.options, running: client.running }, {
      id: "salusNavigation", name: "Salus Language Server (native)", server: { command: "salus-dev", args: ["lsp"] },
      options: {
        documentSelector: SELECTOR,
        initializationOptions: {
          lint: { enabled: true, requireMain: true, maxErrors: 50 },
          formatting: { insertSpaces: true, tabSize: 4 },
          clientHandlesMissingModuleQuickFix: true
        }
      }, running: true });
    for (const key of ["editor.tabSize", "salus.compilerPath", "salus.lint.compilerPath"])
      listeners.onDidChangeConfiguration.forEach(l => l({ affectsConfiguration: name => name === key }));
    listeners.onDidChangeWorkspaceFolders.forEach(l => l());
    assert.deepEqual(client.notifications, ["salus/configurationChanged", "salus/configurationChanged", "salus/configurationChanged"]);
    await stop();
    assert.deepEqual([client.running, client.stops], [false, 1]);
  }

  // 2. Explicit salus.lsp.mode=legacy keeps the JS language server fallback and salus/resolveCompiler handler.
  const { clients, log, listeners, state, stop } = navigationSetup(t, {
    trusted: false,
    settings: { "salus.compilerPath": "salus-dev", "salus.lsp.mode": "legacy" }
  });
  assert.equal(clients.length, 0); // 신뢰하기 전에는 언어 서버를 시작하지 않는다.
  assert.deepEqual(log.codeActions.map(a => [a.selector, a.metadata]), [[SELECTOR, { providedCodeActionKinds: ["quickfix"] }]]);
  assert.deepEqual([...log.commands.keys()], ["salus.insertModuleDeclaration"]);
  state.trusted = true;
  listeners.onDidGrantWorkspaceTrust.forEach(l => l());
  const client = await waitForClient(clients);
  assert.deepEqual({ id: client.id, name: client.name, server: client.server, options: client.options, running: client.running,
    requests: [...client.requests.keys()] }, {
    id: "salusNavigation", name: "Salus Language Server", server: { module: "/ext/src/language-server.cjs", transport: 0 },
    options: { documentSelector: SELECTOR, initializationOptions: { clientResolvesCompiler: true } }, running: true,
    requests: ["salus/resolveCompiler"] });
  // 서버가 묻는 컴파일러: 열린 Salus 문서면 설정에 따른 경로, 아니면 null이다.
  const doc = textDocument(Uri.file("/w/a.sal"), "module a;\n");
  const remote = textDocument(new Uri("vscode-remote", "/remote/src/a.sal"), "module a;\n");
  const untitled = textDocument(new Uri("untitled", "/remote/scratch.sal"), "module a;\n", { isUntitled: true });
  state.folders = [{ uri: new Uri("vscode-remote", "/remote"), name: "remote" }];
  state.documents = [doc, remote, untitled, textDocument(Uri.file("/w/b.txt"), "", { languageId: "plaintext" })];
  const ask = (uri, navigation) => client.requests.get("salus/resolveCompiler")({ uri, navigation });
  assert.deepEqual([await ask("file:///w/a.sal"), await ask("file:///w/b.txt"), await ask("file:///w/c.sal")], ["salus-dev", null, null]);
  assert.deepEqual(await ask(remote.uri.toString(), true), { executable: "salus-dev", name: "/remote/src/a.sal", workspace: "/remote" });
  assert.deepEqual(await ask(untitled.uri.toString(), true), { executable: "salus-dev" });
  // 컴파일러 설정과 작업 폴더가 바뀌면 서버에 알리고, 관련 없는 설정은 알리지 않는다.
  for (const key of ["editor.tabSize", "salus.compilerPath", "salus.lint.compilerPath"])
    listeners.onDidChangeConfiguration.forEach(l => l({ affectsConfiguration: name => name === key }));
  listeners.onDidChangeWorkspaceFolders.forEach(l => l());
  assert.deepEqual(client.notifications, ["salus/configurationChanged", "salus/configurationChanged", "salus/configurationChanged"]);
  await stop();
  assert.deepEqual([client.running, client.stops], [false, 1]);
});

test("native mode keeps missingModule quickfix and reconciles invalid compilerPath", async t => {
  const dir = scratch(t);
  const validBin = writeExecutable(path.join(dir, "salus-ok"), "#!/bin/sh\nexit 0\n");
  const missingBin = path.join(dir, "missing-salus");

  // 1. Default native mode serves provideCodeActions and salus.insertModuleDeclaration.
  {
    const doc = textDocument(Uri.file("/w/a.sal"), "fn main() {}\n");
    const inserts = [];
    const editor = { document: doc, async edit(build) {
      build({ insert: (at, text) => inserts.push([[at.line, at.character], text]) });
      const offset = doc.offsetAt(new Position(...inserts[0][0]));
      doc.setText(doc.getText().slice(0, offset) + inserts[0][1] + doc.getText().slice(offset));
      return true;
    } };
    const { log, clients, stop } = navigationSetup(t, { editor, settings: { "salus.compilerPath": validBin } });
    const client = await waitForClient(clients);
    client.answer = { line: 0, character: 0 };
    const at = new Range(0, 0, 0, 2);
    const syntax = { source: "Salus", code: "E_SYNTAX", range: at };
    const actions = await log.codeActions[0].provider.provideCodeActions(doc, at, { diagnostics: [syntax] }, undefined);
    assert.deepEqual(plain(actions), plain([{
      title: "Add module declaration", kind: "quickfix", diagnostics: [syntax], isPreferred: true,
      command: { command: "salus.insertModuleDeclaration", title: "Add module declaration", arguments: ["file:///w/a.sal", 1] }
    }]));
    assert.equal(await log.commands.get("salus.insertModuleDeclaration")("file:///w/a.sal", 1), true);
    assert.equal(doc.getText(), "module demo;\nfn main() {}\n");
    await stop();
  }

  // 2. Switching salus.lint.compilerPath to a missing path stops native LSP; restoring restarts it.
  {
    const statuses = [];
    const { clients, listeners, state, stop } = navigationSetup(t, { settings: { "salus.lint.compilerPath": validBin } });
    stop.onDidChangeStatus(active => statuses.push(active));
    await waitForClient(clients);
    assert.equal(stop.isNativeActive(), true);

    state.settings["salus.lint.compilerPath"] = missingBin;
    listeners.onDidChangeConfiguration.forEach(l => l({ affectsConfiguration: k => k === "salus.lint.compilerPath" }));
    const deadline1 = Date.now() + 2000;
    while (stop.isNativeActive() && Date.now() < deadline1) await new Promise(r => setTimeout(r, 10));
    assert.equal(stop.isNativeActive(), false);
    assert.equal(clients[0].stops, 1);

    state.settings["salus.lint.compilerPath"] = validBin;
    listeners.onDidChangeConfiguration.forEach(l => l({ affectsConfiguration: k => k === "salus.lint.compilerPath" }));
    const deadline2 = Date.now() + 2000;
    while (!stop.isNativeActive() && Date.now() < deadline2) await new Promise(r => setTimeout(r, 10));
    assert.equal(stop.isNativeActive(), true);
    assert.equal(clients.length, 2);
    assert.ok(statuses.includes(false) && statuses.includes(true));
    await stop();
  }
});

test("probeNativeLsp rejects cat >/dev/null stubs and activateNavigation recovers native -> legacy -> native", async t => {
  const dir = scratch(t);
  const legacyStub = writeExecutable(
    path.join(dir, "compiler-without-lsp"),
    "#!/bin/sh\ncat >/dev/null\necho '{\"version\":1,\"symbols\":[],\"occurrences\":[]}'\n"
  );
  const nativeStub = writeExecutable(
    path.join(dir, "native-lsp-mock"),
    `#!${process.execPath}\nconst body = JSON.stringify({ jsonrpc: "2.0", id: 1, result: { capabilities: {}, serverInfo: { name: "salus-lsp" } } });\nprocess.stdout.write("Content-Length: " + Buffer.byteLength(body, "utf8") + "\\r\\n\\r\\n" + body);\n`
  );
  const { vscode: hv } = fakeVscode({});
  const { probeNativeLsp } = fresh("language-client.cjs", {
    vscode: hv,
    "vscode-languageclient/node": fakeLanguageClient().module
  });
  assert.equal(await probeNativeLsp(legacyStub), false);
  assert.equal(await probeNativeLsp(nativeStub), true);
  if (fs.existsSync(compiler)) {
    assert.equal(await probeNativeLsp(compiler), true);
  }

  const untilCond = async (fn, msg) => {
    const deadline = Date.now() + 3000;
    while (!fn() && Date.now() < deadline) await new Promise(r => setTimeout(r, 10));
    assert.ok(fn(), msg);
  };
  const { clients, listeners, state, stop } = navigationSetup(t, {
    realProbe: true,
    settings: { "salus.compilerPath": nativeStub }
  });
  await untilCond(() => clients.length === 1 && stop.isNativeActive() === true, "initial native start");
  assert.equal(clients[0].name, "Salus Language Server (native)");

  state.settings["salus.compilerPath"] = legacyStub;
  listeners.onDidChangeConfiguration.forEach(l => l({ affectsConfiguration: k => k === "salus.compilerPath" }));
  await untilCond(() => clients.length === 2 && stop.isNativeActive() === false, "fallback to legacy on stub");
  assert.equal(clients[1].name, "Salus Language Server");
  assert.equal(clients[0].stops, 1);

  state.settings["salus.compilerPath"] = nativeStub;
  listeners.onDidChangeConfiguration.forEach(l => l({ affectsConfiguration: k => k === "salus.compilerPath" }));
  await untilCond(() => clients.length === 3 && stop.isNativeActive() === true, "recover native when restored");
  assert.equal(clients[2].name, "Salus Language Server (native)");
  assert.equal(clients[1].stops, 1);
  await stop();
});

// 각 행: 문서 내용·서버가 알려 준 위치(0 기준 행·열)·명령 인수의 판 → 결과, 삽입 위치와 문자열, 이름 선택 범위.
const INSERT_CASES = [
  { id: "top", pins: "첫 줄 맨 앞에 module demo;를 넣고 demo를 선택한다", text: "fn main() {}\n", at: [0, 0],
    expect: { result: true, inserts: [[[0, 0], "module demo;\n"]], selection: [[0, 7], [0, 11]] } },
  { id: "indented", pins: "앞에 공백만 있으면 줄 맨 앞에 넣는다", text: "  fn main() {}\n", at: [0, 2],
    expect: { result: true, inserts: [[[0, 0], "module demo;\n"]], selection: [[0, 7], [0, 11]] } },
  { id: "bom", pins: "BOM 뒤에 넣는다", text: "﻿fn main() {}\n", at: [0, 1],
    expect: { result: true, inserts: [[[0, 1], "module demo;\n"]], selection: [[0, 8], [0, 12]] } },
  { id: "doc-comment", pins: "///  도입부 문서가 있으면 문서 위(파일 맨 앞)에 넣는다", text: "/// 설명\nfn main() {}\n", at: [1, 0],
    expect: { result: true, inserts: [[[0, 0], "module demo;\n"]], selection: [[0, 7], [0, 11]] } },
  { id: "bom-doc-comment", pins: "BOM과 도입부 문서가 함께 있으면 BOM 뒤다", text: "﻿/// 설명\nfn main() {}\n", at: [1, 0],
    expect: { result: true, inserts: [[[0, 1], "module demo;\n"]], selection: [[0, 8], [0, 12]] } },
  { id: "crlf", pins: "CRLF 문서에는 CRLF로 넣는다", text: "fn main() {}\r\n", at: [0, 0],
    expect: { result: true, inserts: [[[0, 0], "module demo;\r\n"]], selection: [[0, 7], [0, 11]] } },
  { id: "mid-line", pins: "앞에 다른 토큰이 있으면 알려 준 위치 그대로다", text: "x; fn main() {}\n", at: [0, 3],
    expect: { result: true, inserts: [[[0, 3], "module demo;\n"]], selection: [[0, 10], [0, 14]] } },
  { id: "no-position", pins: "서버가 위치를 주지 않으면 편집하지 않는다", text: "fn main() {}\n", at: null,
    expect: { result: false, inserts: [] } },
  { id: "stale-version", pins: "명령을 만든 판과 문서 판이 다르면 편집하지 않는다", text: "fn main() {}\n", at: [0, 0], version: 0,
    expect: { result: false, inserts: [] } },
  { id: "other-editor", pins: "활성 편집기의 문서가 다르면 편집하지 않는다", text: "fn main() {}\n", at: [0, 0], uri: "file:///w/other.sal",
    expect: { result: false, inserts: [] } }
];

tableTest("salus.insertModuleDeclaration: 문서와 서버 위치 → 삽입 표", { INSERT_CASES }, async t => {
  await each(INSERT_CASES, async c => {
    const doc = textDocument(Uri.file("/w/a.sal"), c.text, { eol: c.text.includes("\r\n") ? 2 : 1 });
    const inserts = [];
    const editor = { document: doc, async edit(build) {
      build({ insert: (at, text) => inserts.push([[at.line, at.character], text]) });
      const offset = doc.offsetAt(new Position(...inserts[0][0]));
      doc.setText(doc.getText().slice(0, offset) + inserts[0][1] + doc.getText().slice(offset));
      return true;
    } };
    const { log, clients } = navigationSetup(t, { editor, settings: { "salus.lsp.mode": "legacy" } });
    const client = await waitForClient(clients);
    client.answer = c.at && { line: c.at[0], character: c.at[1] };
    const result = await log.commands.get("salus.insertModuleDeclaration")(c.uri ?? doc.uri.toString(), c.version ?? 1);
    const selection = editor.selection && [[editor.selection.start.line, editor.selection.start.character],
      [editor.selection.end.line, editor.selection.end.character]];
    assert.deepEqual({ result, inserts, ...(selection ? { selection } : {}) }, c.expect, c.id);
    if (c.at && c.expect.result) assert.deepEqual(client.asked, ["salus/missingModule", { uri: doc.uri.toString(), version: 1 }], c.id);
  });
});

test("모듈 선언 빠른 수정: 진단 → 코드 동작 표", async t => {
  const doc = textDocument(Uri.file("/w/a.sal"), "fn main() {}\n");
  const at = new Range(0, 0, 0, 2);
  const syntax = { source: "Salus", code: "E_SYNTAX", range: at };
  for (const [id, diagnostics, expected] of [
    ["syntax-at-position", [syntax], [{ title: "Add module declaration", kind: "quickfix", diagnostics: [syntax], isPreferred: true,
      command: { command: "salus.insertModuleDeclaration", title: "Add module declaration", arguments: ["file:///w/a.sal", 1] } }]],
    ["other-code", [{ ...syntax, code: "E_TYPE" }], []],
    ["other-source", [{ ...syntax, source: "other" }], []],
    ["other-position", [{ ...syntax, range: new Range(0, 3, 0, 4) }], []]]) {
    const { log, clients } = navigationSetup(t, { settings: { "salus.lsp.mode": "legacy" } });
    const client = await waitForClient(clients);
    client.answer = { line: 0, character: 0 };
    const actions = await log.codeActions[0].provider.provideCodeActions(doc, at, { diagnostics }, undefined);
    assert.deepEqual(plain(actions), plain(expected), id);
  }
});

test("resolveCompiler: document가 undefined여도 작업 폴더와 설정을 안전하게 해석한다", async t => {
  const { ws, ext } = compilerLayout(path.join(scratch(t), "undef-doc"), ["build"]);
  const { vscode } = fakeVscode({ folders: [{ uri: Uri.file(ws), name: "ws" }] });
  const { resolveCompiler } = fresh("compiler.cjs", { vscode });
  assert.equal(await resolveCompiler(undefined, context(ws, ext)), path.join(ws, "compiler/prototype/build/salus"));
});

test("package.json은 한글 원문 없이 %key% NLS 키만 두고 package.nls*.json으로 완결된다", () => {
  const extRoot = path.resolve(__dirname, "..");
  const rawPkg = fs.readFileSync(path.join(extRoot, "package.json"), "utf8");
  assert.doesNotMatch(rawPkg, /[\uAC00-\uD7A3]/);
  assert.equal(manifest.contributes.configuration.properties["salus.lsp.mode"].default, "native");
  for (const entry of ["package.nls.json", "package.nls.ko.json", "share/"]) {
    assert.ok(manifest.files.includes(entry), `manifest.files missing ${entry}`);
  }
  const pkgScript = fs.readFileSync(path.join(extRoot, "scripts", "package.cjs"), "utf8");
  for (const token of ["SALUS_PREBUILT_BUILD_DIR", "SALUS_VSIX_OUT_DIR", "share/salus/stdlib/salus", "share/salus/runtime/abi"]) {
    assert.ok(pkgScript.includes(token), `package.cjs missing ${token}`);
  }
  const en = JSON.parse(fs.readFileSync(path.join(extRoot, "package.nls.json"), "utf8"));
  const ko = JSON.parse(fs.readFileSync(path.join(extRoot, "package.nls.ko.json"), "utf8"));
  const keys = new Set();
  const walk = v => {
    if (typeof v === "string") {
      const m = v.match(/^%([^%]+)%$/);
      if (m) keys.add(m[1]);
    } else if (Array.isArray(v)) {
      v.forEach(walk);
    } else if (v && typeof v === "object") {
      Object.values(v).forEach(walk);
    }
  };
  walk(manifest);
  assert.ok(keys.size >= 50);
  for (const k of keys) {
    assert.equal(typeof en[k], "string", `missing English NLS key: ${k}`);
    assert.ok(en[k].length > 0, `empty English NLS key: ${k}`);
    assert.equal(typeof ko[k], "string", `missing Korean NLS key: ${k}`);
    assert.ok(ko[k].length > 0, `empty Korean NLS key: ${k}`);
  }
  assert.deepEqual(Object.keys(en).sort(), Object.keys(ko).sort());
});

// ----- extension.cjs: activate ------------------------------------------------------------------------
function extensionSetup(t, documents = d => [], settings = {}) {
  const dir = scratch(t);
  const ws = path.join(dir, "ws");
  fs.mkdirSync(path.join(ws, "dose"), { recursive: true });
  const client = fakeLanguageClient();
  const docs = documents(ws);
  const harness = fakeVscode({ settings: { "salus.compilerPath": compiler, ...settings }, folders: [{ uri: Uri.file(ws), name: "ws" }],
    documents: docs });
  const extension = fresh("extension.cjs", { vscode: harness.vscode, "vscode-languageclient/node": client.module });
  extension.activate(context(dir));
  return { ...harness, ws, clients: client.clients, extension };
}

test("activate: package.json이 내보낸 명령을 모두 등록하고 각 기능을 한 번씩 연다", async t => {
  const { log, clients, extension } = extensionSetup(t);
  const registered = [...log.commands.keys()].sort();
  assert.deepEqual(registered, ["salus.addLaunchConfiguration", "salus.buildAndRunFile", "salus.buildFile", "salus.buildProject",
    "salus.checkUnits", "salus.cleanSourceStore", "salus.debugFile", "salus.debugTest", "salus.exploreSchedules",
    "salus.generateProvenance", "salus.generateSbom", "salus.insertModuleDeclaration", "salus.lintDocument",
    "salus.newProject", "salus.openReport", "salus.pkgCommand", "salus.previewDocs", "salus.recordRun",
    "salus.refreshSafetyViews", "salus.reloadFunctions", "salus.replayRecording", "salus.replaySavedSchedule",
    "salus.runClinicalLint", "salus.runFile", "salus.runFileWith", "salus.runProject", "salus.runSingleTest",
    "salus.saveSchedule", "salus.sealDiagnostics", "salus.startRepl", "salus.testById", "salus.testByTestId",
    "salus.testFile", "salus.traceFile", "salus.traceImpact", "salus.unsealDiagnostics", "salus.verifyBinary",
    "salus.verifyProject", "salus.verifyProjectWithReport"]);
  // 팔레트에 내보낸 명령과 등록한 명령이 일치한다. 내부 빠른 수정·CodeLens 명령만 package.json에 없다.
  assert.deepEqual(manifest.contributes.commands.map(c => c.command).concat(
    "salus.insertModuleDeclaration", "salus.runSingleTest", "salus.debugTest").sort(), registered);
  assert.deepEqual(log.collections, ["salus", "salus-clinical-lint"]);
  assert.deepEqual(log.debugProviders.map(p => [p.type, p.trigger]), [["salus", 2], ["salus", undefined]]);
  assert.deepEqual(log.debugFactories.map(f => f.type), ["salus"]);
  assert.deepEqual((log.taskProviders || []).map(p => p.type), ["salus"]);
  assert.deepEqual(log.controllers.map(c => [c.id, c.label]), [["salus-tests", "Salus"]]);
  assert.deepEqual(log.outputs, ["Salus Change Impact", "Salus Source Store Cleanup", "Salus Safety", "Salus DX"]);
  assert.deepEqual(log.treeViews, ["salus.traceabilityView", "salus.auditView"]);
  assert.deepEqual(log.watchers, ["**/*.sal"]);
  await waitForClient(clients);
  assert.deepEqual(clients.map(c => [c.id, c.running]), [["salusNavigation", true]]);
  await extension.deactivate();
  assert.deepEqual(clients.map(c => [c.running, c.stops]), [[false, 1]]);
});

const diagnosticView = list => list.map(d => ({ range: plain(d.range), message: d.message, severity: d.severity, source: d.source,
  code: d.code, related: d.relatedInformation?.map(r => ({ uri: r.location.uri.toString(), range: plain(r.location.range),
    message: r.message })) }));

// 각 행: 열린 문서(작업 폴더 ws 기준)와 디스크의 모듈 → 문서별 진단(범위는 0 기준 행·열).
const LINT_CASES = [
  { id: "main-parameters", pins: "시작 소스의 오류는 보고한 행·열의 한 글자(main의 m)에 오류 진단 하나다",
    files: { "case.sal": "module m;\nfn main(x: i32) {}\n" }, lint: "case.sal",
    expect: { "case.sal": [{ range: { start: { line: 1, character: 3 }, end: { line: 1, character: 4 } },
      message: "`main` must take no parameters but declares 1 argument; declare it as `fn main()`", severity: 0, source: "Salus",
      code: "E_TYPE", related: undefined }] } },
  { id: "imported-module", pins: "가져온 모듈의 오류는 모듈 파일에 표시하고 시작 문서의 import 이름에 요약을 단다",
    files: { "app.sal": "module app;\nimport dose.rate;\nfn main() { rate::f(); }\n",
      "dose/rate.sal": "module dose.rate;\nexport fn f() { let x: i32 = true; }\n" }, lint: "app.sal",
    expect: {
      "app.sal": [{ range: { start: { line: 1, character: 7 }, end: { line: 1, character: 16 } },
        message: "Error in imported module dose/rate.sal:2:30: let x expects i32 but receives bool", severity: 0, source: "Salus",
        code: "E_TYPE", related: [{ uri: "file://$WS/dose/rate.sal",
          range: { start: { line: 1, character: 29 }, end: { line: 1, character: 30 } }, message: "let x expects i32 but receives bool" }] }],
      "dose/rate.sal": [{ range: { start: { line: 1, character: 29 }, end: { line: 1, character: 30 } },
        message: "let x expects i32 but receives bool", severity: 0, source: "Salus", code: "E_TYPE", related: undefined }] } },
  { id: "disabled", pins: "salus.lint.enabled가 false면 진단을 지운다", settings: { "salus.lint.enabled": false },
    files: { "case.sal": "module m;\nfn main(x: i32) {}\n" }, lint: "case.sal", expect: {} }
];

tableTest("activate: 편집 버퍼 검사 → 문제 패널 진단 표", { LINT_CASES }, async t => {
  await each(LINT_CASES, async c => {
    let ws;
    const { log, state } = extensionSetup(t, root => {
      ws = root;
      for (const [name, text] of Object.entries(c.files)) fs.writeFileSync(path.join(root, name), text);
      return [];
    }, { "salus.lsp.mode": "legacy", ...c.settings });
    const doc = textDocument(Uri.file(path.join(ws, c.lint)), c.files[c.lint]);
    state.documents = [doc];
    state.editor = { document: doc };
    await log.commands.get("salus.lintDocument")();
    const got = Object.fromEntries([...log.diagnostics].map(([uri, list]) =>
      [path.relative(ws, Uri.parse(uri).fsPath), diagnosticView(list)]));
    assert.deepEqual(plain(got), plain(fill(c.expect, { $WS: ws })), c.id);
  });
});

test("extension.cjs deduplicates .sal diagnostics when native LSP is active and keeps .salproj + fallback linting", async t => {
  const dir = scratch(t);
  const ws = path.join(dir, "ws");
  fs.mkdirSync(ws, { recursive: true });
  const salPath = path.join(ws, "app.sal");
  const projPath = path.join(ws, "app.salproj");
  fs.writeFileSync(salPath, "module app;\nfn main() {}\n");
  fs.writeFileSync(projPath, 'entry "app.sal";\n');
  const salDoc = textDocument(Uri.file(salPath), "module app;\nfn main() {}\n");
  const projDoc = textDocument(Uri.file(projPath), 'entry "app.sal";\n', { languageId: "salus-project" });
  const harness = fakeVscode({
    settings: { "salus.compilerPath": compiler },
    folders: [{ uri: Uri.file(ws), name: "ws" }],
    documents: [salDoc, projDoc],
    editor: { document: salDoc }
  });
  const realLint = fresh("lint.cjs", { vscode: harness.vscode });
  const lintCalls = [];
  const stubLint = {
    ...realLint,
    async checkSource(_executable, _text, _signal, _requireMain, _maxErrors, isProject, where) {
      lintCalls.push({ name: where.name, isProject });
      return [{ line: 1, column: 1, code: isProject ? "E_PROJECT" : "E_TYPE", message: isProject ? "proj issue" : "sal issue" }];
    }
  };
  let nativeActive = false;
  const statusListeners = new Set();
  const navLintCalls = [];
  const stubNav = Object.assign(async () => {}, {
    isNativeActive: () => nativeActive,
    onDidChangeStatus: listener => {
      statusListeners.add(listener);
      return new Disposable(() => statusListeners.delete(listener));
    },
    lintDocument: async uri => {
      navLintCalls.push(uri.toString());
      return true;
    }
  });
  const extension = fresh("extension.cjs", {
    vscode: harness.vscode,
    "./language-client.cjs": { activateNavigation: () => stubNav },
    "./lint.cjs": stubLint
  });
  extension.activate(context(dir));
  await new Promise(resolve => setTimeout(resolve, 40));

  // 1. Before native LSP becomes active, both .sal and .salproj get lint.cjs diagnostics.
  assert.ok(lintCalls.some(c => !c.isProject));
  assert.ok(lintCalls.some(c => c.isProject));
  assert.equal(harness.log.diagnostics.has(salDoc.uri.toString()), true);
  assert.equal(harness.log.diagnostics.has(projDoc.uri.toString()), true);

  // 2. When native LSP activates, .sal diagnostics are cleared, .salproj stays, edits/saves skip lint.cjs,
  // and salus.lintDocument forwards .sal to nav.lintDocument.
  const callsBeforeNative = lintCalls.length;
  nativeActive = true;
  for (const listener of statusListeners) listener(true);
  assert.equal(harness.log.diagnostics.has(salDoc.uri.toString()), false);
  assert.equal(harness.log.diagnostics.has(projDoc.uri.toString()), true);
  harness.listeners.onDidChangeTextDocument.forEach(l => l({ document: salDoc, contentChanges: [{ text: "x" }] }));
  harness.listeners.onDidSaveTextDocument.forEach(l => l(salDoc));
  await new Promise(resolve => setTimeout(resolve, 300));
  assert.equal(lintCalls.length, callsBeforeNative);
  await harness.log.commands.get("salus.lintDocument")();
  assert.deepEqual(navLintCalls, [salDoc.uri.toString()]);
  assert.equal(lintCalls.length, callsBeforeNative);

  // 3. When native LSP deactivates, fallback .sal linting resumes via lint.cjs.
  nativeActive = false;
  for (const listener of statusListeners) listener(false);
  await new Promise(resolve => setTimeout(resolve, 40));
  assert.ok(lintCalls.length > callsBeforeNative);
  assert.equal(harness.log.diagnostics.has(salDoc.uri.toString()), true);
  assert.equal(harness.log.diagnostics.has(projDoc.uri.toString()), true);

  await extension.deactivate();
});

// ----- 사례 표 점검 -----------------------------------------------------------------------------------
// 정의만 하고 돌지 않는 사례 표가 없다. 정적 검사: 최상위 `const 이름_CASES =`는 모두 정확히 한 번 tableTest에 등록되어
// 있고, 행이 `{ id:`로 시작하는 최상위 배열은 이름이 _CASES로 끝난다(주석 속 글자는 보지 않는다. 줄바꿈·공백 위치와
// 무관하다). 등록은 파일을 읽어 들일 때 끝나므로 이 시험은 실행 순서·이름 필터와 무관하다. 등록한 표를 끝까지 한 번
// 돌았는지는 그 표를 등록한 시험이 스스로 본다(tableTest).
// 보장하지 않는 것: let·var로 선언한 표와 시험 본문 안의 이름 없는 배열(행 반복이 있어도 등록 밖이다), 행 함수 안에서
// 대조 전에 return한 행(그 행도 끝난 행으로 센다).
test("사례 표: 정의한 표는 모두 그 표를 끝까지 한 번 도는 시험에 등록되어 있다", () => {
  const literal = /"(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])*'|`(?:\\.|[^`\\])*`|\/\/[^\n]*|\/\*[\s\S]*?\*\//g;
  const code = fs.readFileSync(__filename, "utf8").replace(literal, m => m.startsWith("//") || m.startsWith("/*") ? " " : m);
  const rowTables = [...code.matchAll(/^const\s+([A-Z][A-Z0-9_]*)\s*=\s*\[\s*\{\s*id\s*:/gm)].map(m => m[1]);
  const tables = [...code.matchAll(/^const\s+([A-Z][A-Z0-9_]*_CASES)\s*=/gm)].map(m => m[1]);
  assert.deepEqual(rowTables.filter(name => !name.endsWith("_CASES")), [], "행 표의 이름은 _CASES로 끝낸다");
  assert.deepEqual([...REGISTERED].sort(), tables.sort(), "정의한 _CASES 표를 그 표를 도는 tableTest에 한 번 적는다");
});

// 실행 기록 재생 명령의 기록 질의는 시작 소스의 디렉터리가 없어졌으면 그 위의 있는 디렉터리에서 묻는다(인수는 절대 경로).
test("replayRecording: the recording query runs in an existing directory when the source directory is gone", async t => {
  const dir = scratch(t);
  const reply = { version: 1, engine: "mir", input: "empty", events: 0, replayable: false, interrupted: false, reloadCount: 1,
    sourcesFrom: true };
  const tool = writeExecutable(path.join(dir, "salus"), `#!/bin/sh\nprintf '%s\\n' '${JSON.stringify(reply)}'\n`);
  const gone = path.join(dir, "gone/deeper");
  const { vscode, log } = fakeVscode({ openDialog: [Uri.file(path.join(dir, "kept"))], folders: [{ uri: Uri.file(dir), name: "w" }] });
  const { replayRecording } = fresh("recordings.cjs", { vscode });
  const target = { uri: Uri.file(path.join(gone, "app.sal")), source: path.join(gone, "app.sal"), compiler: tool, cwd: gone };
  await replayRecording(target, { file: Uri.file(path.join(dir, "r.salrec")) });
  assert.deepEqual(log.started.map(s => s.config.sourcesFrom), [path.join(dir, "kept")]);
});

// 활성 문서가 .salproj이고 그 entry가 없거나 FIFO·디렉터리·권한 없음이면, 등록된 실행 기록 재생 명령과 F5의 ${file} 해석은
// entry 문서를 열지 않고 경로만으로 진행한다. 저장소 재생이면 처리계에 맡기고, 저장소 없는 재생·일반 디버깅은 다음 단계가
// 정의된 오류로 끝낸다(멈추지 않는다). 활성 .sal 문서가 디스크에서 지워진 경우도 같다.
const ENTRY_KINDS = {
  missing: () => {}, fifo: file => execFileSync("mkfifo", [file]), directory: file => fs.mkdirSync(file),
  unreadable: file => { fs.writeFileSync(file, "module entry;\n"); fs.chmodSync(file, 0); }
};
function storedWorkspace(t, kind) {
  const dir = scratch(t);
  const ws = path.join(dir, "ws");
  fs.mkdirSync(path.join(ws, "src"), { recursive: true });
  const manifest = path.join(ws, "app.salproj"), entry = path.join(ws, "src/entry.sal");
  fs.writeFileSync(manifest, 'entry "src/entry.sal";\n');
  ENTRY_KINDS[kind](entry);
  const summary = { version: 1, engine: "mir", input: "empty", events: 0, replayable: false, interrupted: false,
    reloadCount: 1, sourcesFrom: true };
  const salus = writeExecutable(path.join(dir, "salus"), "#!/bin/sh\n" +
    `[ "$1" = project ] && printf '%s\\n' ${shellQuote(JSON.stringify({ salusProject: 1, entry }))} && exit 0\n` +
    `[ "$1" = replay ] && printf '%s\\n' ${shellQuote(JSON.stringify(summary))} && exit 0\nexit 9\n`);
  const doc = textDocument(Uri.file(manifest), 'entry "src/entry.sal";\n', { languageId: "salus-project" });
  return { dir, ws, manifest, entry, salus, doc, folder: { uri: Uri.file(ws), name: "ws" } };
}

test("the registered replay command opens a project whose entry file is gone or special from its source store", async t => {
  for (const kind of Object.keys(ENTRY_KINDS)) {
    const w = storedWorkspace(t, kind);
    const kept = Uri.file(path.join(w.dir, "kept"));
    const { vscode, log } = fakeVscode({ settings: { "salus.compilerPath": w.salus }, folders: [w.folder], documents: [w.doc],
      editor: { document: w.doc }, openDialog: [kept] });
    fresh("tasks.cjs", { vscode }).activateTasks(context(w.dir));
    const asked = Date.now();
    await log.commands.get("salus.replayRecording")(undefined, { file: Uri.file(path.join(w.dir, "r.salrec")) });
    assert.ok(Date.now() - asked < 3000, kind);
    assert.deepEqual(log.errors, [], kind);
    assert.deepEqual(log.started.map(s => [s.config.program, s.config.sourcesFrom]), [[w.entry, kept.fsPath]], kind);
  }
  // 활성 .sal 문서가 디스크에서 지워져도 같다(열린 문서는 다시 열지 않는다).
  const w = storedWorkspace(t, "missing");
  const doc = textDocument(Uri.file(w.entry), "module entry;\n");
  const { vscode, log } = fakeVscode({ settings: { "salus.compilerPath": w.salus }, folders: [w.folder], documents: [doc],
    editor: { document: doc }, openDialog: [Uri.file(path.join(w.dir, "kept"))] });
  fresh("tasks.cjs", { vscode }).activateTasks(context(w.dir));
  await log.commands.get("salus.replayRecording")(undefined, { file: Uri.file(path.join(w.dir, "r.salrec")) });
  assert.deepEqual([log.errors, log.started.map(s => s.config.program)], [[], [w.entry]]);
});

test("activateDebug: ${file} on a project whose entry file is gone or special resolves without opening the entry", async t => {
  for (const kind of Object.keys(ENTRY_KINDS)) {
    const w = storedWorkspace(t, kind);
    const harness = fakeVscode({ settings: { "salus.compilerPath": w.salus }, folders: [w.folder], documents: [w.doc],
      editor: { document: w.doc } });
    fresh("debug.cjs", { vscode: harness.vscode }).activateDebug(context(w.dir), async () => 0);
    const provider = harness.log.debugProviders[0].provider;
    const base = { type: "salus", request: "launch", name: "x", program: "${file}" };
    const asked = Date.now();
    const first = await provider.resolveDebugConfiguration(w.folder, base);
    assert.equal(first.program, w.entry, kind);
    // 저장소 재생: 처리계에 맡긴다.
    const stored = await provider.resolveDebugConfigurationWithSubstitutedVariables(w.folder,
      { ...first, replayFile: "r.salrec", sourcesFrom: "kept" });
    assert.equal(stored.program, w.entry, kind);
    // 저장소 없는 재생과 일반 디버깅: 멈추지 않고 정의된 오류로 끝난다.
    for (const extra of [{ replayFile: "r.salrec" }, {}])
      await assert.rejects(provider.resolveDebugConfigurationWithSubstitutedVariables(w.folder, { ...first, ...extra }),
        `${kind} ${JSON.stringify(extra)}`);
    assert.ok(Date.now() - asked < 3000, kind);
  }
});

// 작업 디렉터리로 들어갈 수 없는 디렉터리(권한 000)는 고르지 않고 그 위의 들어갈 수 있는 디렉터리를 쓴다. 권한 비트를
// 우회하는 계정에서는 전제가 성립하지 않으므로 건너뛴다.
test("a replay from a source store does not pick a directory it cannot enter as the working directory", async t => {
  const dir = scratch(t);
  const locked = path.join(dir, "ws/src/locked");
  fs.mkdirSync(locked, { recursive: true });
  fs.chmodSync(locked, 0);
  try { fs.accessSync(locked, fs.constants.X_OK); fs.chmodSync(locked, 0o700);
    return t.skip("this account enters directories regardless of permissions"); }
  catch { /* 아래로 진행한다. */ }
  try { await enterLocked(dir, locked); } finally { fs.chmodSync(locked, 0o700); }
});
async function enterLocked(dir, locked) {
  const { vscode } = fakeVscode({ folders: [{ uri: Uri.file(path.join(dir, "ws")), name: "ws" }] });
  const { replayDirectory, enterableDirectory } = fresh("compiler.cjs", { vscode });
  assert.equal(enterableDirectory(locked), false);
  assert.equal(replayDirectory(path.join(locked, "app.sal")), path.join(dir, "ws/src"));
  // 실행 기록 재생 명령의 기록 질의도 같은 규칙이다(대상의 cwd가 들어갈 수 없는 디렉터리).
  const reply = { version: 1, engine: "mir", input: "empty", events: 0, replayable: false, interrupted: false, reloadCount: 1,
    sourcesFrom: true };
  const tool = writeExecutable(path.join(dir, "salus"), `#!/bin/sh\nprintf '%s\\n' '${JSON.stringify(reply)}'\n`);
  const harness = fakeVscode({ openDialog: [Uri.file(path.join(dir, "kept"))], folders: [{ uri: Uri.file(dir), name: "w" }] });
  const { replayRecording } = fresh("recordings.cjs", { vscode: harness.vscode });
  await replayRecording({ uri: Uri.file(path.join(locked, "app.sal")), source: path.join(locked, "app.sal"), compiler: tool,
    cwd: locked }, { file: Uri.file(path.join(dir, "r.salrec")) });
  assert.equal(harness.log.started.length, 1);
}

// 신뢰하지 않는 작업 공간에서 등록된 실행 기록 재생 명령을 직접 부르면, 열 수 없는 시작 파일이어도 경로만으로 진행하지 않고
// b699fef와 같은 단계(지워진 URI는 문서 열기, 활성 .salproj는 신뢰 검사)의 같은 오류로 끝나며 컴파일러를 실행하지 않는다.
// 신뢰하는 작업 공간에서는 경로만으로 기록 질의까지 간다.
test("the replay command in an untrusted workspace stops like b699fef before running any compiler", async t => {
  const repo = path.resolve(__dirname, "../../..");
  const holder = scratch(t);
  const parent = path.join(holder, "parent src");
  fs.mkdirSync(parent);
  fs.symlinkSync(path.resolve(__dirname, "../node_modules"), path.join(holder, "node_modules")); // 의존 모듈(jsonc-parser 등)
  for (const name of fs.readdirSync(SRC)) {
    const shown = require("node:child_process").spawnSync("git", ["-C", repo, "show", "b699fef:editors/vscode/src/" + name]);
    if (shown.status === 0) fs.writeFileSync(path.join(parent, name), shown.stdout);
  }
  if (!fs.existsSync(path.join(parent, "tasks.cjs"))) return t.skip("the parent extension needs the repository history");
  const load = (directory, vscode) => {
    fakes = { vscode };
    for (const key of Object.keys(require.cache)) if (key.startsWith(directory + path.sep)) delete require.cache[key];
    return require(path.join(directory, "tasks.cjs"));
  };
  const outcome = async (directory, trusted, kind) => {
    const w = storedWorkspace(t, "missing");
    const marker = path.join(w.dir, "ran");
    const salus = writeExecutable(path.join(w.dir, "salus marked"), `#!/bin/sh\n: > ${shellQuote(marker)}\nexec ${shellQuote(w.salus)} "$@"\n`);
    const gone = Uri.file(path.join(w.ws, "src/gone.sal"));
    const state = { trusted, settings: { "salus.compilerPath": salus }, folders: [w.folder],
      openDialog: [Uri.file(path.join(w.dir, "kept"))], ...(kind === "project" ? { documents: [w.doc], editor: { document: w.doc } } : {}) };
    const { vscode, log } = fakeVscode(state);
    load(directory, vscode).activateTasks(context(w.dir));
    await log.commands.get("salus.replayRecording")(kind === "project" ? undefined : gone,
      { file: Uri.file(path.join(w.dir, "r.salrec")) });
    return { errors: log.errors.map(e => e.replace(w.dir, "$DIR")), ran: fs.existsSync(marker), started: log.started.length };
  };
  const prevLocale = process.env.SALUS_LOCALE;
  process.env.SALUS_LOCALE = "ko";
  try {
    for (const kind of ["uri", "project"]) {
      const now = await outcome(SRC, false, kind);
      assert.deepEqual([now.ran, now.started, now.errors.length], [false, 0, 1], kind);
      assert.deepEqual(now, await outcome(parent, false, kind), kind);
      const trusted = await outcome(SRC, true, kind);
      assert.deepEqual([trusted.errors, trusted.ran, trusted.started], [[], true, 1], kind);
    }
  } finally {
    if (prevLocale === undefined) delete process.env.SALUS_LOCALE;
    else process.env.SALUS_LOCALE = prevLocale;
  }
});

test("i18n: bundle.l10n keys match en/ko, follow SALUS_LOCALE, and src/*.cjs contain zero non-comment Hangul", () => {
  const root = path.resolve(__dirname, "..");
  const en = JSON.parse(fs.readFileSync(path.join(root, "l10n/bundle.l10n.json"), "utf8"));
  const ko = JSON.parse(fs.readFileSync(path.join(root, "l10n/bundle.l10n.ko.json"), "utf8"));
  assert.deepEqual(Object.keys(en).sort(), Object.keys(ko).sort());
  for (const [k, v] of Object.entries(en)) {
    assert.equal(k, v);
    assert.match(v, /^[\x00-\x7f]*$/);
  }
  for (const name of fs.readdirSync(SRC)) {
    if (!name.endsWith(".cjs")) continue;
    for (const line of fs.readFileSync(path.join(SRC, name), "utf8").split(/\r?\n/)) {
      if (line.trimStart().startsWith("//") || line.trimStart().startsWith("*")) continue;
      const code = line.replace(/\/\*[\s\S]*?\*\//g, "").replace(/\s\/\/.*$/, "");
      assert.doesNotMatch(code, /[\uac00-\ud7af]/, `${name}: ${line}`);
    }
  }
  const prev = process.env.SALUS_LOCALE;
  try {
    delete process.env.SALUS_LOCALE;
    const { t } = require(path.join(SRC, "i18n.cjs"));
    assert.equal(t("Debug Salus File"), "Debug Salus File");
    process.env.SALUS_LOCALE = "ko";
    assert.equal(t("Debug Salus File"), "Salus 파일 디버그");
  } finally {
    if (prev === undefined) delete process.env.SALUS_LOCALE;
    else process.env.SALUS_LOCALE = prev;
  }
});

test("launch templates set noDebug: true for AST/native modes and run Hospital Gateway natively", () => {
  for (const rel of [".vscode/launch.json", "tools/vscode-templates/launch.json"]) {
    const parsed = JSON.parse(fs.readFileSync(path.join(REPO, rel), "utf8"));
    assert.equal(parsed.version, "0.2.0", rel);
    for (const cfg of parsed.configurations) {
      if (cfg.runMode === "ast" || cfg.runMode === "native") {
        assert.equal(cfg.noDebug, true, `${rel}: ${cfg.name}`);
      }
    }
  }
  const wsLaunch = JSON.parse(fs.readFileSync(path.join(REPO, ".vscode/launch.json"), "utf8"));
  const gw = wsLaunch.configurations.find(c => String(c.program).includes("hospital_gateway"));
  assert.ok(gw);
  assert.equal(gw.runMode, "native");
  assert.equal(gw.noDebug, true);
  assert.match(gw.program, /examples\/hospital_gateway\/main\.sal$/);
});

test("activateTaskProvider discovers .salproj tasks and resolves declarative tasks.json salus tasks", async t => {
  const dir = scratch(t);
  const { ws, salus } = taskWorkspace(dir);
  const projUri = Uri.file(path.join(ws, "app.salproj"));
  const { vscode, log } = fakeVscode({
    settings: { "salus.compilerPath": salus },
    folders: [{ uri: Uri.file(ws), name: "ws" }],
    files: [projUri]
  });
  fresh("task-provider.cjs", { vscode }).activateTaskProvider(context(dir));
  assert.equal(log.taskProviders.length, 1);
  const provider = log.taskProviders[0].provider;

  const provided = await provider.provideTasks();
  assert.deepEqual(provided.map(item => item.definition.command), ["build", "verify", "lint", "audit", "sbom"]);
  assert.deepEqual(provided[0].execution.args, ["build", "--release", "--report-format", "all", path.join(ws, "app.salproj")]);

  const resolved = await provider.resolveTask({
    name: "Audit C",
    definition: { type: "salus", command: "audit", safetyClass: "C", target: "src/app.sal" }
  });
  assert.equal(resolved.name, "Audit C");
  assert.equal(resolved.execution.command, salus);
  assert.deepEqual(resolved.execution.args, ["audit", "--safety-class", "C", path.join(ws, "src/app.sal")]);

  // Programmatic tasks created by createSalusTask carry `definition.id` and must be ignored by resolveTask.
  assert.equal(await provider.resolveTask({
    name: "Internal",
    definition: { type: "salus", command: "run", id: "123-1" }
  }), undefined);

  // Two consecutive createSalusTask invocations produce distinct ids and satisfy package.json taskDefinitions.
  const { createSalusTask } = fresh("tasks.cjs", { vscode });
  const target = { name: "app.sal", cwd: ws, scope: vscode.TaskScope.Workspace };
  const t1 = createSalusTask(target, "Record Run", salus, ["run", "--engine", "ast", "a.sal"]);
  const t2 = createSalusTask(target, "Record Run", salus, ["run", "--engine", "mir", "b.sal"]);
  assert.equal(t1.definition.type, "salus");
  assert.equal(t1.definition.command, "run");
  assert.equal(t2.definition.type, "salus");
  assert.equal(t2.definition.command, "run");
  assert.notEqual(t1.definition.id, t2.definition.id);
  const schema = manifest.contributes.taskDefinitions.find(d => d.type === "salus");
  assert.ok(schema);
  assert.ok(schema.properties.id, "taskDefinitions.properties must include id to preserve unique task keys");
  for (const reqKey of schema.required || []) {
    assert.ok(t1.definition[reqKey], `createSalusTask definition missing required field: ${reqKey}`);
    assert.ok(t2.definition[reqKey], `createSalusTask definition missing required field: ${reqKey}`);
  }
});
