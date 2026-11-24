'use strict';
const { createConnection, CancellationTokenSource, TextDocuments, TextDocumentSyncKind } = require('vscode-languageserver/node');
const { TextDocument } = require('vscode-languageserver-textdocument');
const { createHash } = require('node:crypto');
const { access, stat } = require('node:fs/promises');
const { constants } = require('node:fs');
const path = require('node:path');
const { fileURLToPath, pathToFileURL } = require('node:url');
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

const isInt = (n) => Number.isSafeInteger(n) && n >= 0;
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
  const imports = localImports(source.replace(/\r\n?/g, '\n'));
  const controller = new AbortController();
  const entry = { version: doc.version, controller, stamp: same ? hit.stamp : controller };
  const lookup = new CancellationTokenSource();
  const invalidated = new Promise(resolve => {
    controller.signal.addEventListener('abort', () => { lookup.cancel(); resolve(null); }, { once: true });
  });
  const inspecting = (async () => {
    const { executable, name, workspace } = await compilerContext(doc.uri, lookup.token, imports.length > 0);
    if (controller.signal.aborted) throw new Error('aborted');
    if (!imports.length || typeof name !== 'string' || !path.isAbsolute(name))
      return inspectSource(executable, source, controller.signal);
    entry.refresh = true;
    const tool = await toolCache(executable, controller.signal);
    if (controller.signal.aborted) throw new Error('aborted');
    if (tool.legacy) return inspectSource(executable, source, controller.signal);
    const top = typeof workspace === 'string' && path.isAbsolute(workspace) ? workspace : undefined;
    const project = await findProject(executable, name, top, controller.signal, tool.projects);
    if (controller.signal.aborted) throw new Error('aborted');
    entry.definitionContext = { name, root: project?.root || path.dirname(name),
      paths: new Set(imports.map(part => part.name.replaceAll('.', '/') + '.sal')) };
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
  return { data, entry };
}

const sym = (data, id) => {
  const s = Number.isInteger(id) ? data.symbols[id] : undefined;
  return s && typeof s === 'object' && isRange(s.selectionRange) ? s : undefined;
};

connection.onRequest('salus/missingModule', safe(async ({ uri, version }, token) => {
  if (documents.get(uri)?.version !== version) return null;
  const data = (await analyze(uri, token))?.data;
  return documents.get(uri)?.version === version && isPos(data?.missingModule) ? data.missingModule : null;
}, null));
const at = (data, pos) => data.occurrences.filter((o) => o && isRange(o.range)
  && cmp(o.range.start, o.range.end) < 0 && cmp(o.range.start, pos) <= 0 && cmp(pos, o.range.end) < 0);
const targets = (data, pos) => [...new Set(at(data, pos).map((o) => o.symbol).filter((id) => sym(data, id)))];
const unique = (locations) => {
  const seen = new Set();
  return locations.filter(({uri, range}) => {
    const location = `${uri}:${key(range)}`;
    if (seen.has(location)) return false;
    seen.add(location);
    return true;
  })
    .sort((a, b) => cmp(a.range.start, b.range.start));
};

function documentAddress(uri) {
  try {
    if (uri.startsWith('file:')) {
      const url = new URL(uri);
      if (url.username || url.password || url.search || url.hash) return undefined;
      const file = localPath(uri);
      return file && !file.includes('\0') ? { file: path.normalize(file) } : undefined;
    }
    // vscode-remote의 권한은 SSH 사용자 이름과 호스트를 포함할 수 있는 불투명한 식별자다.
    const remote = /^vscode-remote:\/\/([^/?#]+)(\/[^?#]*)$/.exec(uri);
    if (!remote || /%2f/i.test(remote[2]) || /[\u0000-\u0020\u007f]/.test(uri)) return undefined;
    const authority = decodeURIComponent(remote[1]), displayPath = decodeURIComponent(remote[2]);
    if (/[\u0000-\u001f\u007f/?#\\]/.test(authority) || displayPath.includes('\0')) return undefined;
    return { authority, encodedAuthority: remote[1], displayPath };
  } catch { /* 해석할 수 없는 URI는 정의의 대상으로 쓰지 않는다. */ }
}

function definitionUri(origin, name, target) {
  const address = documentAddress(origin);
  if (!address) return undefined;
  if (address.file) return pathToFileURL(target).href;
  // URI의 원격 권한과 편집기 쪽 경로를 유지한 채 확장 호스트 경로의 상대 이동만 옮긴다.
  const relative = path.relative(path.dirname(name), target);
  if (path.isAbsolute(relative)) return undefined;
  const displayPath = path.posix.resolve(path.posix.dirname(address.displayPath), ...relative.split(path.sep));
  return 'vscode-remote://' + address.encodedAuthority + displayPath.split('/').map(encodeURIComponent).join('/');
}

async function fileIdentity(file) {
  try {
    const entry = await stat(file, { bigint: true });
    if (entry.isFile()) return `${entry.dev}:${entry.ino}`;
  } catch { /* 읽을 수 있는 편집기 파일만 비교한다. */ }
}

async function openDefinitionDocument(uri) {
  const open = documents.get(uri);
  if (open) return open;
  const target = documentAddress(uri);
  if (!target) return undefined;
  const caseAliases = [];
  for (const doc of documents.all()) {
    const current = documentAddress(doc.uri);
    if (!current) continue;
    if (!target.file && current.authority === target.authority && current.displayPath === target.displayPath) return doc;
    if (!target.file || !current.file) continue;
    if (current.file === target.file) return doc;
    if (current.file.toLowerCase() === target.file.toLowerCase()) caseAliases.push({ doc, file: current.file });
  }
  // 대소문자만 다른 경로는 파일 시스템에서 같은 파일일 때만 같은 열린 버퍼로 본다.
  if (caseAliases.length) {
    const identity = await fileIdentity(target.file);
    for (const { doc, file } of caseAliases) if (identity && await fileIdentity(file) === identity) return documents.get(doc.uri);
  }
}

// 처리계가 가리킨 파일을 직접 import 경로의 허용 목록에 대조한다. 열린 탭의
// 정규화한 원문도 검사 때의 해시와 일치해야 그때 계산한 UTF-16 범위로 이동할 수 있다.
async function externalDefinition(data, context, origin, occurrence) {
  const link = occurrence.definition;
  if (!context || !Number.isSafeInteger(link?.source) || link.source <= 0 || !isRange(link.range) ||
      link.range.start.line !== link.range.end.line || cmp(link.range.start, link.range.end) >= 0) return undefined;
  const source = data.definitionSources?.[link.source];
  if (!source || typeof source.path !== 'string' || typeof source.sha256 !== 'string' ||
      !/^(?:[A-Za-z_][A-Za-z_0-9]*\/)*[A-Za-z_][A-Za-z_0-9]*\.sal$/.test(source.path) ||
      !context.paths.has(source.path) || !/^[a-f0-9]{64}$/.test(source.sha256)) return undefined;
  const uri = definitionUri(origin, context.name, path.join(context.root, source.path));
  if (!uri) return undefined;
  const open = await openDefinitionDocument(uri);
  if (!open) return { uri, range: link.range };
  // 가져온 모듈은 저장된 바이트로 검사한다. 탭이 다른 내용을 보여 줄 때에는 그 범위로 이동하지 않는다.
  const buffer = open.getText();
  const bom = buffer.startsWith('\uFEFF');
  const normalized = (bom ? buffer.slice(1) : buffer).replace(/\r\n?/g, '\n');
  if (createHash('sha256').update(normalized).digest('hex') !== source.sha256) return undefined;
  const { start, end } = link.range;
  const shift = bom && start.line === 0 ? 1 : 0;
  if (end.character > (normalized.split('\n')[end.line]?.length ?? -1)) return undefined;
  return { uri: open.uri, range: { start: { line: start.line, character: start.character + shift },
    end: { line: end.line, character: end.character + shift } } };
}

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
  const data = isPos(position) && (await analyze(textDocument && textDocument.uri, token))?.data;
  if (!data) return null;
  const rank = (o) => ((sym(data, o.symbol) || {}).kind === 8 ? 1 : 0); // 로컬 우선, 필드는 나중
  for (const o of at(data, position).sort((a, b) => rank(a) - rank(b))) {
    const value = text(o.detail) || text((sym(data, o.symbol) || {}).detail);
    if (value) return { contents: { kind: 'plaintext', value }, range: o.range };
  }
  return null;
}, null));

connection.onDefinition(safe(async ({ textDocument, position }, token) => {
  const result = isPos(position) && await analyze(textDocument && textDocument.uri, token);
  if (!result) return null;
  const { data, entry } = result;
  const uri = textDocument.uri;
  const local = targets(data, position).map((id) => ({ uri, range: sym(data, id).selectionRange }));
  const external = await Promise.all(at(data, position).map(o => externalDefinition(data, entry.definitionContext, uri, o)));
  if (token.isCancellationRequested || cache.get(uri)?.stamp !== entry.stamp || documents.get(uri)?.version !== entry.version)
    return null;
  return unique([...local, ...external.filter(Boolean)]);
}, null));

connection.onReferences(safe(async ({ textDocument, position, context }, token) => {
  const data = isPos(position) && (await analyze(textDocument && textDocument.uri, token))?.data;
  if (!data) return [];
  const ids = new Set(targets(data, position));
  const withDecl = !!context && context.includeDeclaration === true;
  const uri = textDocument.uri;
  return unique(data.occurrences
    .filter((o) => o && ids.has(o.symbol) && isRange(o.range) && (withDecl || o.declaration !== true))
    .map((o) => ({ uri, range: o.range })));
}, []));

connection.onDocumentSymbol(safe(async ({ textDocument }, token) => {
  const data = (await analyze(textDocument && textDocument.uri, token))?.data;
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
