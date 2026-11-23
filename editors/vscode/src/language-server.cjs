'use strict';
const { createConnection, CancellationTokenSource, TextDocuments, TextDocumentSyncKind } = require('vscode-languageserver/node');
const { TextDocument } = require('vscode-languageserver-textdocument');
const { access } = require('node:fs/promises');
const { constants } = require('node:fs');
const path = require('node:path');
const { fileURLToPath } = require('node:url');
const { inspectSource } = require('./inspect.cjs');
const { formatEdits } = require('./formatting.cjs');
const { fileStamp, findProject, localImports } = require('./lint.cjs');

const connection = createConnection();
const documents = new TextDocuments(TextDocument);
const cache = new Map(); // 문서 URI별로 버전과 취소 핸들, 진행 중인 분석을 보관한다.
const toolCaches = new Map(); // 같은 처리계 파일의 프로젝트 질의와 이름 붙은 표준 입력 지원 여부를 보관한다.
const formatRequests = new Set();
const OUTLINE = new Set([12, 23, 6, 8, 10, 22]); // 개요에 표시할 함수, 구조체, 메서드, 필드, 열거형, 열거형 멤버의 LSP 종류 값이다.
let options = {};
let hierarchical = false;
let reportedFailure = false;
let reportedFormatFailure = false;

const isInt = (n) => Number.isInteger(n) && n >= 0;
const isPos = (p) => !!p && isInt(p.line) && isInt(p.character);
const cmp = (a, b) => a.line - b.line || a.character - b.character;
const isRange = (r) => !!r && isPos(r.start) && isPos(r.end) && cmp(r.start, r.end) <= 0;
const within = (outer, inner) => cmp(outer.start, inner.start) <= 0 && cmp(inner.end, outer.end) <= 0;
const key = (r) => `${r.start.line}:${r.start.character}:${r.end.line}:${r.end.character}`;
const text = (s) => (typeof s === 'string' && s ? s : undefined);
const safe = (fn, fallback) => async (params, token) => {
  try { return await fn(params || {}, token); } catch { return fallback; }
};

// 한 문서의 판이 바뀌면 그 소스에서 얻은 심볼을 무효화한다. 취소된 분석의 결과를 다음 정의 이동에 재사용하지 않게 한다.
function invalidate(uri) {
  const entry = cache.get(uri);
  if (entry) { entry.controller.abort(); cache.delete(uri); }
  for (const request of formatRequests) if (request.uri === uri) request.abort();
}

function invalidateAll() {
  for (const uri of cache.keys()) invalidate(uri);
  for (const request of formatRequests) request.abort();
  toolCaches.clear();
}

async function compilerContext(uri, token, navigation = false) {
  if (options.clientResolvesCompiler === true) {
    const resolved = await connection.sendRequest('salus/resolveCompiler', navigation ? { uri, navigation: true } : { uri }, token);
    if (navigation && text(resolved?.executable)) return resolved;
    if (!text(resolved)) throw new Error('compiler unavailable');
    return { executable: resolved, name: navigation ? localPath(uri) : undefined };
  }
  return { executable: text(options.compilerPath) || 'salus', name: navigation ? localPath(uri) : undefined };
}

function localPath(uri) {
  try { return fileURLToPath(uri); } catch { return undefined; }
}

async function toolCache(executable, signal) {
  // 명시한 경로나 POSIX PATH에서 찾은 실행 파일을 확인한다. 검색 결과를 알 수 없으면 응답을 재사용하지 않는다.
  const explicit = path.isAbsolute(executable) || executable.includes(path.sep) ||
    (process.platform === 'win32' && executable.includes('/'));
  const candidates = explicit ? [path.resolve(executable)] : process.platform !== 'win32' && process.env.PATH !== undefined
    ? process.env.PATH.split(path.delimiter).map(directory => path.resolve(directory, executable)) : [];
  for (const candidate of candidates) {
    if (signal.aborted) throw new Error('aborted');
    try { await access(candidate, constants.X_OK); } catch { continue; }
    const stamp = await fileStamp(candidate);
    if (!stamp) continue;
    if (signal.aborted) throw new Error('aborted');
    const known = toolCaches.get(executable);
    if (known?.candidate === candidate && known.stamp === stamp) return known;
    const current = { candidate, stamp, projects: new Map() };
    toolCaches.set(executable, current);
    return current;
  }
  return { projects: new Map() };
}

// URI/버전당 지연·공유 컴파일. 저장된 의존성을 읽는 결과는 같은 버전이어도 다음 요청에서 갱신한다.
function compile(doc) {
  const hit = cache.get(doc.uri);
  const same = hit?.version === doc.version;
  if (same && !(hit.refresh && hit.settled)) return hit;
  if (hit && !same) invalidate(doc.uri);
  const source = doc.getText();
  const imports = localImports(source.replace(/\r\n?/g, '\n')).length > 0;
  const controller = new AbortController();
  const entry = { version: doc.version, controller, stamp: same ? hit.stamp : controller };
  const lookup = new CancellationTokenSource();
  const invalidated = new Promise(resolve => {
    controller.signal.addEventListener('abort', () => { lookup.cancel(); resolve(null); }, { once: true });
  });
  const inspecting = (async () => {
    const { executable, name, workspace } = await compilerContext(doc.uri, lookup.token, imports);
    if (controller.signal.aborted) throw new Error('aborted');
    if (!imports || typeof name !== 'string' || !path.isAbsolute(name))
      return inspectSource(executable, source, controller.signal);
    entry.refresh = true;
    const tool = await toolCache(executable, controller.signal);
    if (controller.signal.aborted) throw new Error('aborted');
    if (tool.legacy) return inspectSource(executable, source, controller.signal);
    const top = typeof workspace === 'string' && path.isAbsolute(workspace) ? workspace : undefined;
    const project = await findProject(executable, name, top, controller.signal, tool.projects);
    if (controller.signal.aborted) throw new Error('aborted');
    return inspectSource(executable, source, controller.signal, { name, manifest: project?.manifest,
      onLegacy: () => { tool.legacy = true; } });
  })().finally(() => lookup.dispose());
  // 클라이언트가 도구 경로를 아직 확인하는 동안 편집기가 버퍼를 닫거나 바꿀 수 있다.
  entry.promise = Promise.race([inspecting, invalidated]).catch(() => {
    if (cache.get(doc.uri) === entry) {
      cache.delete(doc.uri);
      if (!reportedFailure) {
        reportedFailure = true;
        connection.console.warn('Salus navigation needs a working Salus 0.11 or newer compiler.');
      }
    }
    return null;
  }).finally(() => { entry.settled = true; });
  cache.set(doc.uri, entry);
  return entry;
}

// 요청 취소는 대기만 끊고 공유 컴파일은 중단하지 않는다.
// 요청이 가리킨 문서와 버전을 기준으로 분석을 공유하고 응답 직전까지 유효한지 확인한다.
async function analyze(uri, token) {
  const doc = typeof uri === 'string' ? documents.get(uri) : undefined;
  if (!doc || doc.languageId !== 'salus' || token.isCancellationRequested) return null;
  const entry = compile(doc);
  const data = await new Promise((resolve) => {
    const sub = token.onCancellationRequested(() => { sub.dispose(); resolve(null); });
    entry.promise.then((v) => { sub.dispose(); resolve(v); });
  });
  const current = documents.get(uri);
  if (!data || token.isCancellationRequested || cache.get(uri)?.stamp !== entry.stamp || current?.version !== entry.version) return null;
  return data;
}

const sym = (data, id) => {
  const s = Number.isInteger(id) ? data.symbols[id] : undefined;
  return s && typeof s === 'object' && isRange(s.selectionRange) ? s : undefined;
};

connection.onRequest('salus/missingModule', safe(async ({ uri, version }, token) => {
  if (documents.get(uri)?.version !== version) return null;
  const data = await analyze(uri, token);
  return documents.get(uri)?.version === version && isPos(data?.missingModule) ? data.missingModule : null;
}, null));
const at = (data, pos) => data.occurrences.filter((o) => o && isRange(o.range)
  && cmp(o.range.start, o.range.end) < 0 && cmp(o.range.start, pos) <= 0 && cmp(pos, o.range.end) < 0);
const targets = (data, pos) => [...new Set(at(data, pos).map((o) => o.symbol).filter((id) => sym(data, id)))];
const unique = (locations) => {
  const seen = new Set();
  return locations.filter(({range}) => {
    const location = key(range);
    if (seen.has(location)) return false;
    seen.add(location);
    return true;
  })
    .sort((a, b) => cmp(a.range.start, b.range.start));
};

connection.onInitialize(({ initializationOptions, capabilities }) => {
  options = initializationOptions && typeof initializationOptions === 'object' ? initializationOptions : {};
  hierarchical = capabilities?.textDocument?.documentSymbol?.hierarchicalDocumentSymbolSupport === true;
  return {
    capabilities: {
      positionEncoding: 'utf-16',
      textDocumentSync: { openClose: true, change: TextDocumentSyncKind.Incremental },
      hoverProvider: true, definitionProvider: true, referencesProvider: true, documentSymbolProvider: true,
      documentFormattingProvider: true,
    },
  };
});

connection.onDocumentFormatting(safe(async ({ textDocument, options }, token) => {
  const doc = documents.get(textDocument.uri);
  if (!doc || doc.languageId !== 'salus' || token.isCancellationRequested) return [];
  const source = doc.getText(), version = doc.version;
  const controller = new AbortController();
  const lookup = new CancellationTokenSource();
  let finish;
  const cancelled = new Promise(resolve => { finish = resolve; });
  const abort = () => { if (!controller.signal.aborted) { controller.abort(); lookup.cancel(); finish([]); } };
  const req = { uri: doc.uri, abort };
  formatRequests.add(req);
  const subscription = token.onCancellationRequested(abort);
  try {
    const work = async () => {
      const { executable } = await compilerContext(doc.uri, lookup.token);
      if (controller.signal.aborted) return [];
      const edits = await formatEdits(executable, doc, source, options, controller.signal);
      return !controller.signal.aborted && documents.get(doc.uri) === doc && doc.version === version ? edits : [];
    };
    return await Promise.race([work(), cancelled]);
  } catch {
    if (!reportedFormatFailure && !controller.signal.aborted) {
      reportedFormatFailure = true;
      connection.console.warn('Salus formatting requires a working Salus 0.12 or newer compiler.');
    }
    return [];
  } finally {
    formatRequests.delete(req);
    subscription.dispose();
    lookup.dispose();
  }
}, []));

connection.onHover(safe(async ({ textDocument, position }, token) => {
  const data = isPos(position) && await analyze(textDocument && textDocument.uri, token);
  if (!data) return null;
  const rank = (o) => ((sym(data, o.symbol) || {}).kind === 8 ? 1 : 0); // 로컬 우선, 필드는 나중
  for (const o of at(data, position).sort((a, b) => rank(a) - rank(b))) {
    const value = text(o.detail) || text((sym(data, o.symbol) || {}).detail);
    if (value) return { contents: { kind: 'plaintext', value }, range: o.range };
  }
  return null;
}, null));

connection.onDefinition(safe(async ({ textDocument, position }, token) => {
  const data = isPos(position) && await analyze(textDocument && textDocument.uri, token);
  if (!data) return null;
  const uri = textDocument.uri;
  return unique(targets(data, position).map((id) => ({ uri, range: sym(data, id).selectionRange })));
}, null));

connection.onReferences(safe(async ({ textDocument, position, context }, token) => {
  const data = isPos(position) && await analyze(textDocument && textDocument.uri, token);
  if (!data) return [];
  const ids = new Set(targets(data, position));
  const withDecl = !!context && context.includeDeclaration === true;
  const uri = textDocument.uri;
  return unique(data.occurrences
    .filter((o) => o && ids.has(o.symbol) && isRange(o.range) && (withDecl || o.declaration !== true))
    .map((o) => ({ uri, range: o.range })));
}, []));

connection.onDocumentSymbol(safe(async ({ textDocument }, token) => {
  const data = await analyze(textDocument && textDocument.uri, token);
  if (!data) return [];
  const nodes = new Map();
  data.symbols.forEach((s, id) => {
    if (s && OUTLINE.has(s.kind) && text(s.name) && isRange(s.range) && isRange(s.selectionRange) && within(s.range, s.selectionRange)) {
      nodes.set(id, { name: s.name, kind: s.kind, detail: text(s.detail), range: s.range, selectionRange: s.selectionRange, children: [] });
    }
  });
  const roots = [];
  for (const [id, node] of nodes) {
    const p = data.symbols[id].parent;
    const parent = nodes.get(p);
    const nested = parent && p !== id && within(parent.range, node.range) && key(parent.range) !== key(node.range);
    if (!hierarchical) {
      const flat = { name: node.name, kind: node.kind, location: { uri: textDocument.uri, range: node.range } };
      if (nested) flat.containerName = parent.name;
      roots.push(flat);
    } else {
      (nested ? parent.children : roots).push(node);
    }
  }
  if (!hierarchical) return roots.sort((a, b) => cmp(a.location.range.start, b.location.range.start));
  function order(list) {
    list.sort((a, b) => cmp(a.range.start, b.range.start));
    for (const node of list) order(node.children);
  }
  order(roots);
  return roots;
}, []));

documents.onDidChangeContent((e) => invalidate(e.document.uri));
documents.onDidClose((e) => invalidate(e.document.uri));
connection.onNotification('salus/configurationChanged', () => {
  reportedFailure = false;
  reportedFormatFailure = false;
  invalidateAll();
});
connection.onShutdown(invalidateAll);

documents.listen(connection);
connection.listen();
