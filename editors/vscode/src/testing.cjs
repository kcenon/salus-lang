const vscode = require("vscode");
const path = require("node:path");
const { setTimeout: delay } = require("node:timers/promises");
const { resolveCompiler, resolveClang, savedSource } = require("./compiler.cjs");
const { inspectSource } = require("./inspect.cjs");
const { diagnosticOffsets, findProject } = require("./lint.cjs");
const { runSuite } = require("./test-process.cjs");
const { t } = require("./i18n.cjs");

function activateTesting(context) {
  const controller = vscode.tests.createTestController("salus-tests", "Salus");
  const jobs = new Map(), runs = new Set(), manifests = new Map();
  const verifiesByTest = new WeakMap(), testIdByTest = new WeakMap();
  const supported = uri => ["file", "vscode-remote"].includes(uri.scheme) && uri.path.endsWith(".sal");
  const opened = uri => vscode.workspace.textDocuments.find(d => d.uri.toString() === uri.toString());

  function forget(uri) {
    const key = uri.toString();
    jobs.get(key)?.abort();
    jobs.delete(key);
    controller.items.delete(key);
  }
  function fileItem(uri) {
    const key = uri.toString();
    let item = controller.items.get(key);
    if (!item) {
      item = controller.createTestItem(key, path.basename(uri.path), uri);
      item.description = vscode.workspace.asRelativePath(uri, true);
      controller.items.add(item);
    }
    return item;
  }

  // 파일별 테스트 목록 요청을 지연·갱신해 이전 탐색 결과가 새 트리를 덮어쓰지 않게 한다.
  async function discover(uri, debounce = 0) {
    if (!vscode.workspace.isTrusted || !supported(uri)) return;
    const key = uri.toString();
    jobs.get(key)?.abort();
    const job = new AbortController();
    let finished;
    job.done = new Promise(resolve => { finished = resolve; });
    jobs.set(key, job);
    try {
      if (debounce) await delay(debounce, undefined, {signal: job.signal});
      const document = opened(uri);
      const text = document ? document.getText() : Buffer.from(await vscode.workspace.fs.readFile(uri)).toString("utf8");
      if (job.signal.aborted) return;
      // 사전 필터일 뿐이다. 속성과 문자열 및 중첩 주석의 구별은 컴파일러가 한다.
      let symbols = [];
      if (text.includes("#") && text.includes("test")) {
        const compiler = await resolveCompiler(document || {uri}, context);
        if (job.signal.aborted) return;
        const metadata = await inspectSource(compiler, text, job.signal);
        if (metadata.testDiscovery !== 1) throw new Error("unsupported test discovery");
        symbols = metadata.symbols;
      }
      if (job.signal.aborted) return;
      const tests = symbols.filter(s => s.test === true && s.kind === 12 && /^[A-Za-z_][A-Za-z_0-9]*$/.test(s.name));
      if (!tests.length) { controller.items.delete(key); return; }
      const file = fileItem(uri), names = new Set();
      file.error = undefined;
      for (const test of tests) {
        const range = test.range;
        const testId = typeof test.test_id === "string" && /^[A-Za-z0-9][A-Za-z0-9_.-]*$/.test(test.test_id)
          ? test.test_id : undefined;
        const label = testId ? `[${testId}] ${test.name}` : test.name;
        let item = file.children.get(test.name);
        if (item) {
          item.label = label;
        } else {
          item = controller.createTestItem(test.name, label, uri);
        }
        item.range = new vscode.Range(range.start.line, range.start.character, range.end.line, range.end.character);
        const ids = Array.isArray(test.verifies) ? test.verifies.filter(id =>
          typeof id === "string" && /^[A-Za-z0-9][A-Za-z0-9_.-]*$/.test(id)) : [];
        verifiesByTest.set(item, ids);
        if (testId) testIdByTest.set(item, testId);
        else testIdByTest.delete(item);
        const tags = testId && !ids.includes(testId) ? [testId, ...ids] : ids;
        item.tags = tags.map(id => new vscode.TestTag(id));
        item.description = ids.length ? ids.join(", ") : undefined;
        file.children.add(item);
        names.add(item.id);
      }
      file.children.forEach(item => { if (!names.has(item.id)) file.children.delete(item.id); });
      return file;
    } catch (error) {
      if (job.signal.aborted) return;
      if (error.code === "FileNotFound" || error.code === "ENOENT") { controller.items.delete(key); return; }
      const file = fileItem(uri);
      file.children.replace([]);
      file.error = t("Cannot discover tests. Verify salus.compilerPath and Salus toolchain.");
      return file;
    } finally {
      if (jobs.get(key) === job) jobs.delete(key);
      finished();
    }
  }

  // 저장이나 파일 시스템 이벤트가 명시적 탐색 요청을 대체할 수 있다.
  async function currentFile(uri) {
    await discover(uri);
    const key = uri.toString();
    while (jobs.has(key)) await jobs.get(key).done;
    return controller.items.get(key);
  }

  let scan;
  function discoverAll() {
    if (!vscode.workspace.isTrusted) return Promise.resolve();
    if (!scan) scan = (async () => {
      const uris = new Map();
      for (const uri of await vscode.workspace.findFiles("**/*.sal", "**/{.git,.salus-build,node_modules}/**"))
        uris.set(uri.toString(), uri);
      for (const d of vscode.workspace.textDocuments) if (supported(d.uri)) uris.set(d.uri.toString(), d.uri);
      controller.items.forEach(item => { if (!uris.has(item.id)) forget(item.uri); });
      for (const uri of uris.values()) await currentFile(uri);
    })().finally(() => { scan = undefined; });
    return scan;
  }

  // 가져온 모듈에서 난 실패와 오류는 그 파일의 위치를 문구로 알린다. 시험 문서의 같은 행 번호에 표시하지 않는다.
  function failureMessage(issue, document, version) {
    const other = issue.origin || (issue.file && path.resolve(issue.file) !== path.resolve(document.uri.fsPath) ? issue : undefined);
    const where = other ? ` (${other.file}:${other.line}:${other.column})` : "";
    const message = new vscode.TestMessage(issue.code === "E_TEST_TOOL" ? t("Check Salus compiler and native linker.") :
      "[" + issue.code + "] " + issue.message + where);
    if (document.version !== version || (other && !issue.origin)) return message;
    const row = Math.min(issue.line - 1, document.lineCount - 1);
    const [start, end] = diagnosticOffsets(document.lineAt(row).text, issue.column, row === 0);
    message.location = new vscode.Location(document.uri, new vscode.Range(row, start, row, end));
    return message;
  }

  // 선택한 트리 항목을 파일별로 묶고 사례별 결과를 원래 테스트 항목에 돌려준다. 한 파일의 실패를 다른 테스트의 실패로 표시하지 않는다.
  async function runTests(request, token, engines, verifies, testId) {
    const run = controller.createTestRun(request);
    const abort = new AbortController();
    runs.add(abort);
    const cancelled = token.onCancellationRequested(() => abort.abort());
    const stopped = run.token.onCancellationRequested(() => abort.abort());
    let passed = 0, failed = 0;
    try {
      if (token.isCancellationRequested || run.token.isCancellationRequested) abort.abort();
      if (!vscode.workspace.isTrusted || abort.signal.aborted) return;
      if (!request.include) await discoverAll();
      const exclude = new Set(request.exclude), selected = new Map();
      function collect(item) {
        if (exclude.has(item) || exclude.has(item.parent)) return;
        if (!item.parent) {
          if (item.error) { run.errored(item, new vscode.TestMessage(String(item.error))); ++failed; }
          else item.children.forEach(collect);
          return;
        }
        const key = item.uri.toString();
        if (!selected.has(key)) selected.set(key, new Set());
        selected.get(key).add(item);
      }
      if (request.include) request.include.forEach(collect);
      else controller.items.forEach(collect);
      for (const items of selected.values()) for (const item of items) run.enqueued(item);
      for (const items of selected.values()) {
        const tests = [...items], uri = tests[0].uri;
        if (abort.signal.aborted) { tests.forEach(t => run.skipped(t)); continue; }
        try {
          if (!await savedSource(uri)) { tests.forEach(t => run.skipped(t)); continue; }
          const doc = await vscode.workspace.openTextDocument(uri);
          const version = doc.version;
          const compiler = await resolveCompiler(doc, context);
          const clang = engines === "both" || engines === "native" ? await resolveClang(uri) : undefined;
          const input = vscode.workspace.getConfiguration("salus.test", uri).get("inputFile", "");
          const folder = vscode.workspace.getWorkspaceFolder(uri)?.uri.fsPath;
          const base = folder || path.dirname(uri.fsPath);
          // 파일 검사(lint)와 같은 규칙으로 이 파일이 속한 .salproj를 찾는다. 그 프로젝트의 entry 디렉터리를
          // 모듈 뿌리로 넘길 뿐, 실행하는 파일과 테스트 이름은 사용자가 고른 그대로다.
          const owner = await findProject(compiler, uri.fsPath, folder, abort.signal, manifests);
          tests.forEach(t => run.started(t));
          const report = await runSuite(compiler, uri.fsPath, tests.map(t => t.id), engines, clang, abort.signal,
            input && path.resolve(base, input), verifies, owner?.manifest, testId);
          const cases = new Map(report.cases.map(c => [c.name, c]));
          for (const test of tests) {
            const result = cases.get(test.id);
            if (result?.status === "passed") { run.passed(test); ++passed; }
            else if (result?.status === "unsupported") { run.skipped(test); }
            else {
              const issue = result?.failure || report.errors[0];
              const message = failureMessage(issue, doc, version);
              if (result) run.failed(test, message); else run.errored(test, message);
              ++failed;
            }
          }
        } catch (e) {
          for (const test of tests) {
            if (abort.signal.aborted) run.skipped(test);
            else { run.errored(test, new vscode.TestMessage(e.message)); ++failed; }
          }
        }
      }
      return {passed, failed};
    } finally {
      cancelled.dispose(); stopped.dispose(); runs.delete(abort); run.end();
    }
  }

  const profiles = new Map();
  for (const [engine, name] of [["ast", t("AST Interpreter")], ["both", t("Compare AST, MIR & Native")],
    ["mir", t("MIR Interpreter")], ["native", t("Native")]]) {
    profiles.set(engine, controller.createRunProfile(name, vscode.TestRunProfileKind.Run,
      (request, token) => runTests(request, token, engine), engine === "ast"));
  }
  async function testFile(arg, mode) {
    const uri = await savedSource(arg);
    if (!uri) return;
    const file = await currentFile(uri);
    if (!file) { vscode.window.showInformationMessage(t("No #[test] functions found in this file.")); return; }
    let include = [file], verifies, testId;
    if ((mode === true || mode === "verifies") && !file.error) {
      const byId = new Map();
      file.children.forEach(item => {
        for (const id of verifiesByTest.get(item) || []) {
          if (!byId.has(id)) byId.set(id, []);
          byId.get(id).push(item);
        }
      });
      if (!byId.size) { vscode.window.showInformationMessage(t("No #[verifies] tests found in this file.")); return; }
      verifies = await vscode.window.showQuickPick([...byId.keys()].sort(), {title: t("Requirement or Risk Control ID to Test")});
      if (!verifies) return;
      include = byId.get(verifies);
    } else if (mode === "test-id" && !file.error) {
      const byTestId = new Map();
      file.children.forEach(item => {
        const id = testIdByTest.get(item);
        if (id) {
          if (!byTestId.has(id)) byTestId.set(id, []);
          byTestId.get(id).push(item);
        }
      });
      if (!byTestId.size) { vscode.window.showInformationMessage(t("No #[test(\"ID\")] functions found in this file.")); return; }
      testId = await vscode.window.showQuickPick([...byTestId.keys()].sort(), {title: t("Test ID to Run")});
      if (!testId) return;
      include = byTestId.get(testId);
    }
    const configured = vscode.workspace.getConfiguration("salus.test", uri).get("engines", "ast");
    const engine = profiles.has(configured) ? configured : "ast";
    const request = new vscode.TestRunRequest(include, undefined, profiles.get(engine));
    const token = new vscode.CancellationTokenSource();
    try { return await runTests(request, token.token, engine, verifies, testId); }
    finally { token.dispose(); }
  }
  controller.resolveHandler = item => item ? discover(item.uri) : discoverAll();
  controller.refreshHandler = discoverAll;
  const watcher = vscode.workspace.createFileSystemWatcher("**/*.sal");
  context.subscriptions.push(controller, watcher,
    watcher.onDidCreate(uri => discover(uri)), watcher.onDidChange(uri => discover(uri, 100)), watcher.onDidDelete(forget),
    vscode.workspace.onDidOpenTextDocument(d => discover(d.uri)),
    vscode.workspace.onDidChangeTextDocument(e => { if (e.contentChanges.length) discover(e.document.uri, 250); }),
    vscode.workspace.onDidCloseTextDocument(d => {
      if (!supported(d.uri)) return;
      if (vscode.workspace.getWorkspaceFolder(d.uri)) discover(d.uri); else forget(d.uri);
    }),
    vscode.workspace.onDidChangeWorkspaceFolders(discoverAll), vscode.workspace.onDidGrantWorkspaceTrust(discoverAll),
    vscode.workspace.onDidChangeConfiguration(e => {
      if (e.affectsConfiguration("salus.compilerPath") || e.affectsConfiguration("salus.lint.compilerPath")) discoverAll();
    }),
    vscode.commands.registerCommand("salus.testFile", arg => testFile(arg, false)),
    vscode.commands.registerCommand("salus.testById", arg => testFile(arg, true)),
    vscode.commands.registerCommand("salus.testByTestId", arg => testFile(arg, "test-id")),
    new vscode.Disposable(() => { for (const j of jobs.values()) j.abort(); for (const j of runs) j.abort(); }));
  for (const doc of vscode.workspace.textDocuments) discover(doc.uri);

  return {
    async runTestCase(targetUri, testName, engineName = "ast") {
      const uri = await savedSource(targetUri);
      if (!uri) return;
      const file = await currentFile(uri);
      if (!file) return;
      const item = file.children.get(testName);
      if (!item) return;
      const engine = profiles.has(engineName) ? engineName : "ast";
      const request = new vscode.TestRunRequest([item], undefined, profiles.get(engine));
      const token = new vscode.CancellationTokenSource();
      try { return await runTests(request, token.token, engine); }
      finally { token.dispose(); }
    }
  };
}

module.exports = { activateTesting };
