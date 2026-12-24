const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { before, test } = require("node:test");
const onig = require("vscode-oniguruma");
const tm = require("vscode-textmate");

const root = path.resolve(__dirname, "..");
const manifest = require("../package.json");
const [registration] = manifest.contributes.grammars;
let grammar, projectGrammar;

before(async () => {
  await onig.loadWASM(fs.readFileSync(require.resolve("vscode-oniguruma/release/onig.wasm")));
  const registry = new tm.Registry({
    onigLib: Promise.resolve({
      createOnigScanner: patterns => new onig.OnigScanner(patterns),
      createOnigString: text => new onig.OnigString(text)
    }),
    loadGrammar: async scope => {
      const match = manifest.contributes.grammars.find(g => g.scopeName === scope);
      if (!match) return null;
      const file = path.join(root, match.path);
      return tm.parseRawGrammar(fs.readFileSync(file, "utf8"), file);
    }
  });
  grammar = await registry.loadGrammar("source.salus");
  projectGrammar = await registry.loadGrammar("source.salproj");
  assert.ok(grammar);
});

test("highlights project directives, source paths and Salus comments", () => {
  assert.equal(manifest.contributes.languages.find(l => l.extensions.includes(".salproj")).id, "salus-project");
  const sample = 'checks "한 글"; runtime_backend "standalone"; report_format "all"; kcenon_adapters "common"; /* entry */';
  const tokens = projectGrammar.tokenizeLine(sample).tokens;
  const at = index => tokens.find(t => t.startIndex <= index && index < t.endIndex).scopes.join(" ");
  assert.match(at(0), /keyword\.control\.directive/);
  assert.match(at(sample.indexOf("runtime_backend")), /keyword\.control\.directive/);
  assert.match(at(sample.indexOf("report_format")), /keyword\.control\.directive/);
  assert.match(at(sample.indexOf("kcenon_adapters")), /keyword\.control\.directive/);
  assert.match(at(sample.indexOf(";")), /punctuation\.terminator\.statement\.salproj/);
  assert.match(at(sample.indexOf("한")), /string\.quoted/);
  assert.match(at(sample.indexOf("standalone")), /string\.quoted/);
  assert.match(at(sample.indexOf("entry")), /comment\.block/);
});

// 직전 줄에서 이어지는 토크나이저 상태를 전달해 여러 줄 주석·문자열 안의 토큰도 실제 편집기와 같은 조건에서 검사한다.
function scopesAt(line, fragment, offset = 0, state = tm.INITIAL) {
  const start = line.indexOf(fragment);
  assert.notEqual(start, -1, fragment);
  const position = start + offset;
  const { tokens } = grammar.tokenizeLine(line, state);
  return tokens.find(t => t.startIndex <= position && position < t.endIndex).scopes.join(" ");
}

test("registers .sal, its grammar, editor settings and snippets under one language", () => {
  const [language] = manifest.contributes.languages;
  assert.equal(language.id, "salus");
  assert.deepEqual(language.extensions, [".sal"]);
  assert.equal(registration.language, language.id);
  const config = require(path.join(root, language.configuration));
  assert.deepEqual(config.comments, { lineComment: "//", blockComment: ["/*", "*/"] });
  assert.ok(new RegExp(config.indentationRules.increaseIndentPattern).test("fn main() {"));
  assert.ok(!new RegExp(config.indentationRules.increaseIndentPattern).test("// {"));
  assert.ok(new RegExp(config.indentationRules.decreaseIndentPattern).test("  }"));
  const [snippets, projectSnippets] = manifest.contributes.snippets;
  assert.equal(snippets.language, language.id);
  const salSnippets = require(path.join(root, snippets.path));
  const prefixes = Object.values(salSnippets).map(s => s.prefix);
  assert.deepEqual(prefixes.sort(), ["sal-allow-plaintext", "sal-enum", "sal-fn", "sal-for", "sal-for-range",
    "sal-if-let", "sal-job", "sal-let-else", "sal-main", "sal-match", "sal-match-str", "sal-rc", "sal-req",
    "sal-safety-class", "sal-test", "sal-test-id", "sal-unsafe", "sal-var", "sal-while", "sal-while-let"]);
  const unsafeBody = Object.values(salSnippets).find(s => s.prefix === "sal-unsafe").body.join("\n");
  assert.match(unsafeBody, /#\[safety\("/);
  const allowBody = Object.values(salSnippets).find(s => s.prefix === "sal-allow-plaintext").body.join("\n");
  assert.match(allowBody, /risk\s*=/);
  assert.match(allowBody, /phi\s*=/);
  assert.match(allowBody, /reason\s*=/);
  assert.equal(projectSnippets.language, "salus-project");
  const projPrefixes = Object.values(require(path.join(root, projectSnippets.path))).map(s => s.prefix);
  assert.deepEqual(projPrefixes.sort(), ["salproj-basic", "salproj-full"]);
});

test("recognizes declarations, Unicode identifiers, attributes and range boundaries", () => {
  assert.match(scopesAt("#![safety_class(C)]", "safety_class"), /meta\.attribute/);
  assert.match(scopesAt("#[derive(Debug)]", "derive"), /meta\.attribute/);
  assert.match(scopesAt("module demo.core;", "demo"), /entity\.name\.namespace/);
  assert.match(scopesAt("export fn 계산(n: i32) {}", "계산"), /entity\.name\.function/);
  assert.match(scopesAt("fn cafe\u0301() {}", "\u0301"), /entity\.name\.function/);
  assert.match(scopesAt("if true { 1..=3 }", "..="), /keyword\.operator\.range/);
  assert.match(scopesAt("for i in 0..jobs {", ".."), /keyword\.operator\.range/);
  assert.match(scopesAt("fn sum(rows: Range<i32>) {}", "Range"), /entity\.name\.type/);
  assert.match(scopesAt("0x1f + 0b10", "0b10"), /constant\.numeric\.binary/);
  assert.match(scopesAt("1_000e-3", "e-3"), /constant\.numeric\.float/);
  assert.match(scopesAt("fn take<'a>(x: &'a str) {}", "'a", 1), /lifetime/);
  assert.match(scopesAt("let c = '한';", "한"), /string\.quoted\.single/);
});

test("highlights units on numbers and numeric types without treating indexing as a unit", () => {
  const line = "let p: f64[mm[Hg]] = 2.5e-3[mg/mL];";
  for (const unit of ["Hg", "mg", "mL"]) assert.match(scopesAt(line, unit), /support\.type\.unit/);
  assert.match(scopesAt("1[1] + 2[%] + 5[mm]", "%"), /support\.type\.unit/);
  assert.match(scopesAt("let v: f64[[degF]];", "degF"), /meta\.unit-annotation/);
  assert.doesNotMatch(scopesAt(line, "="), /unit-annotation/);
  for (const code of ["xs[i]", "value2[i]", "pair.0[i]"]) {
    assert.doesNotMatch(scopesAt(code, "[i]", 1), /unit-annotation|support\.type\.unit/);
  }
});

test("handles escaped braces, nested strings and expressions in formatted strings", () => {
  const line = 'f"{{literal}} {fmt("x", { 2[mg] })} tail {n:.1}"';
  assert.match(scopesAt(line, "{{"), /escape\.brace/);
  assert.doesNotMatch(scopesAt(line, "literal"), /meta\.interpolation/);
  assert.match(scopesAt(line, "fmt"), /meta\.interpolation.*entity\.name\.function/);
  assert.match(scopesAt(line, "mg"), /meta\.interpolation.*support\.type\.unit/);
  assert.doesNotMatch(scopesAt(line, "tail"), /meta\.interpolation/);
  assert.match(scopesAt(line, ".1"), /format-spec/);
  assert.doesNotMatch(scopesAt('"// {plain}"', "//"), /comment\.line|interpolation/);
});

test("preserves nested multiline comment state and recovers on the same line", () => {
  const state = grammar.tokenizeLine("/* outer /* inner", tm.INITIAL).ruleStack;
  const line = "*/ still a comment */ fn ready() {}";
  assert.match(scopesAt(line, "still", 0, state), /comment\.block/);
  assert.match(scopesAt(line, "ready", 0, state), /entity\.name\.function/);
  assert.match(scopesAt("/// documented", "documented"), /comment\.line\.documentation/);
});

// 모든 예제를 끝까지 읽어 닫혀야 할 주석·문자열 상태가 다음 줄로 잘못 새는 회귀를 찾는다.
test("tokenizes the repository examples through their final line", () => {
  const examples = path.resolve(root, "../../examples");
  for (const name of fs.readdirSync(examples).filter(n => n.endsWith(".sal"))) {
    let state = tm.INITIAL;
    for (const line of fs.readFileSync(path.join(examples, name), "utf8").split(/\r?\n/)) {
      const result = grammar.tokenizeLine(line, state, 500);
      assert.equal(result.stoppedEarly, false, name);
      state = result.ruleStack;
    }
    assert.equal(state.depth, 1, name);
  }
});
