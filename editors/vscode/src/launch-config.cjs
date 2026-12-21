const { isDeepStrictEqual } = require("node:util");
const { parseTree, getNodeValue, createScanner, SyntaxKind } = require("jsonc-parser");
const { t } = require("./i18n.cjs");

// 오프셋은 VS Code의 TextDocument와 같이 UTF-16 기준이다. 새 쉼표를 줄 주석 앞에 두기 위해
// 마지막 항목 뒤의 간격만 바꿔야 할 수 있다.
// launch.json의 주석과 뒤따르는 쉼표를 보존하기 위해 필요한 UTF-16 범위만 편집한다. 이미 같은 구성이 있으면 중복 삽입하지 않는다.
function planLaunch(text, profile, {insertSpaces, tabSize, eol}) {
  const bom = text.startsWith("\uFEFF") ? 1 : 0;
  const source = text.slice(bom), errors = [];
  const root = parseTree(source, errors, {allowTrailingComma: true, allowEmptyContent: true});
  if (errors.length) {
    const line = source.slice(0, errors[0].offset).split(/\r\n|\r|\n/).length;
    throw new Error(t("Check JSON syntax on line {0} of launch.json.", line));
  }
  const unit = insertSpaces ? " ".repeat(Math.min(10, Math.max(1, tabSize))) : "\t";
  const render = (value, indent) => JSON.stringify(value, null, unit).replace(/\n/g, () => eol + indent);
  if (!root) {
    const before = source && !/[\r\n]$/.test(source) ? eol : "";
    return {offset: text.length, length: 0, content: before + render({version: "0.2.0", configurations: [profile]}, "") + eol};
  }
  if (root.type !== "object") throw new Error(t("The top-level value of launch.json must be an object."));
  function array(name) {
    const entries = root.children.filter(p => p.children[0].value === name);
    if (entries.length > 1) throw new Error(t("Duplicate property '{0}' in launch.json.", name));
    const value = entries[0]?.children[1];
    if (value && value.type !== "array") throw new Error(t("Property '{0}' in launch.json must be an array.", name));
    return value;
  }
  const configs = array("configurations"), compounds = array("compounds");
  const named = list => (list?.children || []).filter(n => n.type === "object").map(getNodeValue)
    .filter(value => value.name === profile.name);
  const existing = named(configs);
  if (named(compounds).length || existing.length > 1) throw new Error(t("Duplicate launch configuration name '{0}'.", profile.name));
  if (existing.length) {
    // getNodeValue는 프로토타입 없는 객체를 만든다. 일반 JSON 값으로 비교한다.
    if (isDeepStrictEqual(JSON.parse(JSON.stringify(existing[0])), profile)) return;
    throw new Error(t("Another launch configuration already uses the name '{0}'.", profile.name));
  }

  const target = configs || root;
  const last = target.children[target.children.length - 1];
  const close = target.offset + target.length - 1;
  const lineStart = pos => Math.max(source.lastIndexOf("\n", pos - 1), source.lastIndexOf("\r", pos - 1)) + 1;
  const prefix = pos => source.slice(lineStart(pos), pos);
  const base = /^[ \t]*/.exec(prefix(target.offset))[0];
  const indent = last && /^[ \t]*$/.test(prefix(last.offset)) ? prefix(last.offset) : base + unit;
  const child = configs ? render(profile, indent) : '"configurations": ' + render([profile], indent);
  const separateLine = /^[ \t]*$/.test(prefix(close));
  const at = separateLine ? lineStart(close) : close;
  const lastEnd = last ? last.offset + last.length : at;
  const scanner = createScanner(source, true);
  scanner.setPosition(lastEnd);
  const trailingComma = !!last && scanner.scan() === SyntaxKind.CommaToken;
  const from = last && !trailingComma ? lastEnd : at;
  const gap = (last && !trailingComma ? "," : "") + source.slice(from, at);
  const content = gap + (separateLine ? "" : eol) + indent + child + (trailingComma ? "," : "") +
    eol + (separateLine ? "" : base);
  return {offset: bom + from, length: at - from, content};
}

module.exports = { planLaunch };
