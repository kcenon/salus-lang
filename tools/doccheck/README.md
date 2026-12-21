# Checking Documentation Claims and Salus Examples

> **Language**: **English** | [한국어](README.ko.md)

The documentation checker cross-checks guarantee tags against the claim registry in both directions and verifies example markers and source lines annotated with expected diagnostics. It treats Salus code blocks in the root `README.md` and Markdown files under `docs/` and `examples/`, as well as standalone `.sal` files under `examples/`, as examples. Claim tags are checked in the root `README.md`, Markdown files under `docs/`, and comments in standalone `.sal` examples. Run it from the repository root with Python 3.9 or later; it uses only the standard library. [Claim Registry](../../spec/claims.md) · [Diagnostic ID List](../../spec/diagnostics.md)

## Checking Modified Documentation

```sh
python3 -B tools/doccheck/check.py --syntax
```

The `design syntax` line reports the number of examples that passed the design grammar out of the total checked. If the final line is `OK: no findings`, all grammar, claim, and marker checks passed. Exit code 0 means pass, 1 means findings in the documentation or grammar, and 2 means invalid CLI arguments or an unrecoverable file read error.

| Task | Command to run from repository root |
|---|---|
| List candidate guarantee sentences and locations for senior review | `python3 -B tools/doccheck/check.py --candidates` |
| View per-example syntax results, markers, and expected diagnostic lines as JSON | `python3 -B tools/doccheck/check.py --syntax --json` |
| Check grammar and examples in another checkout | `python3 -B tools/doccheck/check.py --syntax --root /path/to/salus-lang` |
| Quickly verify claims and markers only | `python3 -B tools/doccheck/check.py` |

`--candidates` extracts sentences in the README and design documents 01–07 that read like guarantees. Having candidates does not fail the structural check. Reviewers read each sentence and decide whether it declares an actual guarantee and what conditions or exceptions should be recorded in the registry.

In JSON output, check `path`, `line`, `code`, and `message` under `errors` first. Original text and locations of guarantee candidates are in `claims.candidates`. Each example's path, starting line, and markers are in `examples.items`, and its `expectations` list holds `line` and `code` for each expected diagnostic.

## Finding Grammar Errors

On each run, the syntax check generates a parser from the target repository's EBNF. Standalone `.sal` files require a `module` declaration. In Markdown, blocks that declare `module` are parsed as files, and blocks containing only declarations are wrapped with a `module` header. If statements are present, top-level `import`s are hoisted into the module and the rest is placed inside an `async fn` body, with a trailing expression wrapped in `Ok(expr)` and a value-less body ending with `Ok(())`. [Design Grammar](../../spec/grammar.ebnf) · [Rules for Reading Doc Examples](../../docs/08-roadmap.md#executable-documentation)

In Markdown, an entire function, control-flow, or struct body may be omitted with `{ ... }`. Examples that depend on fields of an omitted struct must be marked `fragment` by the author. Code annotated with `fragment`, `roadmap`, `requires`, or `expect-error` is still checked against the grammar. For example, if the right-hand side of an assignment is missing, it fails on that line even if `// expect-error: E_TYPE` is present.

`design-syntax` errors report the original `path:line:col`. Lines and columns are 1-based, and columns are Unicode character positions including Markdown blockquote and list prefixes. In JSON, `syntax.items` records a `status` for each example; passing examples include `wrapper` (`file`, `module`, `async-body`), `value_tail` indicating whether a trailing expression was wrapped, and `hoisted_imports` giving the count of hoisted imports.

## Adding or Moving Guarantee Statements

1. Look up the guarantee in the claim registry. If it is new, fill in its ID, category, claim statement, conditions and limits, verification means, testable phase, status, and declaration location. The initial status is `Design only`.
2. At **each declaration location** listed in the registry, append a tag in `[CL-32]` format to the end of the sentence stating the guarantee. For example, the claim about lossy numeric conversions is declared at `02 2.3`. Other sections may also cite this ID. When explaining the tag notation itself, wrap it in inline code. [Actual Declaration Sentence](../../docs/02-syntax.md#23-bindings-and-primitive-types) · [Registry](../../spec/claims.md)
3. Re-run the checker. For example, removing the declaration tag in section 2.3 reports the **registry line** as follows (line numbers may vary after edits):

```text
spec/claims.md:50: missing-declaration: CL-32 declared in docs/02-syntax.md 2.3 but no [CL-32] tag found there
```

In this case, follow `02 2.3` from the registry row and verify the guarantee sentence and tag in that section or its subsections. If the guarantee sentence itself was moved to another section, update its declaration location in the registry as well.

## Adding Markers and Expected Diagnostics to Examples

In Markdown, set the code block language to `salus`; save standalone examples as `.sal` files under `examples/`. Ordinary examples contain only code. In the cases below, attach one marker per block or file either as a comment on the first non-empty line or as an end-of-line comment on an actual code line.

| Marker Format | When to Use |
|---|---|
| `// doc: requires borrowck-2` | Example requiring the phase-2 borrow checker. Annotate borrow sites rejected in phase 1 with `// expect-error: E_BORROW`. This phase-specific expectation is not applied in phase 2. |
| `// doc: fragment(reason, reviewer)` | Example treated as a fragment because necessary context is omitted. Up to 20% of all Markdown Salus blocks may be fragments; standalone files are excluded from the denominator. |
| `// doc: roadmap(task, reason, reviewer)` | Example that actually uses a long-term roadmap feature. Use one of the task identifiers checked in code: `import cpp`, `3D 렌더링`, or `Class C 제품 적용`. <!-- doccheck-allow: hangul --> |

Leave code that is supposed to fail as executable statements and put the registered diagnostic ID at the end of that line. Unlike `// doc:`, which classifies the block, `// expect-error:` is placed on every line expected to produce an error. [Roadmap Marker Example](../../examples/viewer_4panel.sal) · [Example with Expected Diagnostic](../../docs/07-regulatory.md)

```salus
// Right operand must be converted to mg first, so expect diagnostic at +.
let total = 250.0[mg] + 0.75[g]; // expect-error: E_UNIT
```

## When CI Fails

Before pushing, run the same checker (`--json`) and the unit tests below locally to inspect the same output. Checking the error count in the GitHub Actions `design-docs` job summary and opening the `Show design-docs report` step log to view the full JSON applies only to pull requests targeting `main`, because that job runs only on those pull requests. [Workflow Definition](../../.github/workflows/design-docs.yml)

| Error Code | What to Check and Fix |
|---|---|
| `unknown-claim` | Check the ID spelling on the reported line against the registry. If it is a new guarantee, add both the declaration and the registry row. |
| `roadmap-required` / `roadmap-evidence` | Match the roadmap feature used in code with the task name in the marker. Mentions inside comments or strings do not count as feature usage. |
| `missing-expectation` / `invalid-expectation` | Attach a registered `// expect-error: E_…` at the end of the executable statement describing an error. Also check lines marked only with `❌` or where the entire statement is commented out. |
| `fragment-limit` | Supply missing context to convert fragment blocks into runnable ordinary examples, remove their fragment markers, and re-check. |
| `design-syntax` | Check for missing operands/delimiters, reserved keywords, or unit annotations at the reported source line and column. |
| `design-grammar` | Fix unclosed rules or undefined symbols at the reported line in `spec/grammar.ebnf`. |
| `awkward-terminology` / `glossary-out-of-sync` / `invalid-terminology-glossary` | Replace literal Korean phrasing listed in the [Korean Terminology Guide](../../docs/korean-terminology.ko.md), synchronize `KT-*` rule IDs, or fix JSON schema/regex errors in [spec/korean-terminology.json](../../spec/korean-terminology.json). |

```sh
python3 -IB -m unittest discover -s tests/doc -p 'test_*.py'
```

## Type-Checking Against the Prototype

```sh
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

`--compiler` is an optional flag specifying the executable. It sends the full source to `salus check --library`. Module/body layout and imports for Markdown blocks reuse the classification from the design grammar. Standalone examples use actual project entry points and check paths, while two doc modules referencing projects use explicitly configured roots. Only `roadmap` and `fragment` blocks are deferred from type checking. `requires borrowck-2` blocks are checked with the current prototype and matched against their phase-1 diagnostic markers. [Project Mapping](../../tests/doc/prelude/projects.json)

`check --library --doc-omissions --stdin NAME` is used only for Markdown blocks. When the sole token of a function body is `...`, the compiler checks the function's parameter/return types, default expressions, contracts, and call sites at their original source locations. `Result<_>` cannot be inferred from an omitted body and requires an explicit type. Because effects and ownership of an omitted function cannot be verified, calling it from effect-restricted contexts such as contracts, `assert`, or CPU jobs produces `E_TYPE`. Standalone examples and linked files are checked with standard program syntax.

`struct Name { ... }` is checked as a nominal struct with no fields in its declaration scope. Reading or initializing fields requires an actual declaration. If a missing field belongs to an omitted struct, `E_DOC_FRAGMENT` is reported at the field's original source location and `fragment_required` is recorded in JSON. The author either declares the actual fields or attaches a `fragment` marker with a reason and reviewer. Until marked, the block is counted as blocked; unrelated type errors and other structs with the same name retain their normal diagnostics.

In standalone block expressions, `if`/`else`, each `match` arm, `while`/`for`/`for await`, the failure block of `let … else`, and the scope body of `task::scope`/`task::timeout_at`, `{ ... }` is checked like `{}`. Header expressions, patterns, and statements outside nested blocks are checked as usual. An empty branch yields `void`, and a `let … else` failure block that must diverge still requires a diverging statement such as `return`. `loop` support remains in the prototype. Omitting an entire `match` arm list or the body of a destructor or move closure is rejected.

For bodies that need external values or not-yet-implemented modules, a test context is bound by file path, starting line, and body SHA-256. For §3.5, the checker adds a `sensor: Sensor` parameter to the wrapper and links a synthetic sensor declaration via `check --library --project … --doc-prelude med.units=…`. `sensor.read_f64()` is checked as a normal function signature only when both the receiver's nominal type and the selected function belong to the specified module, and the function's synthetic body is also type-checked. This option is allowed only in library checks. If the original block's location or content changes, or the specified context file is missing, the checker reports an error. [Section Contexts](../../tests/doc/prelude/sections.json) · [Synthetic Sensor Declaration](../../tests/doc/prelude/med/units.sal)

§3.2 prepares the mutable owner used by the snippet via `var series = initial_series;` declared in `body_prelude`. The synthetic input and this statement are classified as `wrapper` locations. [Section Contexts](../../tests/doc/prelude/sections.json)

For bodies that need only input values without external functions or modules (like §3.6), only `parameters` needs to be registered. The original text is pinned by hash, and parameters are added only to the existing doc wrapper. The report exposes `parameters`, the original `snippet_sha256`, and the synthetic input's `source_sha256`. [Section Contexts](../../tests/doc/prelude/sections.json) · [KCD Source Cross-Check](../../docs/prereg/p1a-doc-typecheck.md#kcd-edition-distinction-and-original-type-checking)

For blocks showing standalone methods (like §3.4), `receiver` specifies the struct `name`, field names and types in `fields`, a `module` registered in `doc_modules`, and `members` to import. The original method snippet is kept untouched and wrapped only with the struct and imports. In JSON, `snippet_sha256` is the hash of the original snippet and `source_sha256` is the hash of the synthesized check input. Diagnostics are tagged with location kind `wrapper` for synthetic declarations, `linked` for linked files, and `source` for the original snippet. [Section Contexts](../../tests/doc/prelude/sections.json) · [Pump Contract Cross-Check](../../docs/prereg/p1a-doc-typecheck.md#document-type-checking-of-pump-contracts)

When a complete struct needs external declarations and omitted shared methods (like §2.5), use `extend_structure`. Specify the target struct `name`, registered external `module` and `members` to select, and `shared_void_methods` names to omit. In a single-struct block, the checker finds the syntactically matching closing brace and inserts only shared `&self` `void` method signatures before it. Selective imports and synthesized methods map to `wrapper`, while the original text keeps its original lines and columns. [Doc Section Registry](../../tests/doc/prelude/sections.json) · [Source Cross-Check](../../docs/prereg/p1a-doc-typecheck.md#document-type-checking-of-the-association-destructor)

In §6.6, which specifies `import_prelude`, the wrapper also imports the synthetic input module to resolve the parameter types of `slice` and `nifti`. Standard `med.geometry` is loaded by the usual loader in both the snippet and the synthetic input module. [Coordinate Input Declaration](../../tests/doc/prelude/med/doc_coordinates.sal)

In Salus doc blocks, `doc_modules` maps external module names to `.sal` declaration files. Blocks needing a doc wrapper place imports at module scope while preserving the original imports and body text. If a child entry sets `"public": true`, its direct parent must be in the same list. Selecting that name from the parent binds the child module as a qualifier. Types and functions resolve via standard selective imports, and a public child sharing a name with a public member triggers a collision diagnostic. Full-path module aliases require that module itself to be registered.

When a body mixes module-qualified paths and unqualified type names (like §5.6), specify the registered module and selected names in `doc_imports`. The checker adds both a plain import and a selective import of that module to the wrapper and passes body inputs via `parameters`. Diagnostics on synthetic imports and parameters are reported as `wrapper` locations. [Audit Log Cross-Check](../../docs/prereg/p1a-doc-typecheck.md#document-type-checking-of-patient-record-access-audits)

When a declaration-only module block uses names from a registered module without qualification (like §7.3), it uses the same `doc_imports`. Without creating a wrapper function, the checker appends plain and selective imports after the synthesized `module` header, and diagnostics on those lines are reported as `wrapper`. This applies only to standalone module blocks whose original text is not moved, and is rejected for the same reason as `module_imports` if the original text already imports the same module. Combining it with body contexts such as `parameters` fails with an error requiring a statement body. [Source Cross-Check](../../docs/prereg/p1a-doc-typecheck.md#input-context-for-closure-async-and-infusion-rate-examples)

When a module fragment uses an unimported module solely as a qualifier (like §5.2 FHIR conversion), list the module name registered in `doc_modules` under `module_imports`. The checker inserts only a plain import of that module after the synthesized `module` header and creates no selective import. This key may be used only with `doc_modules` and applies only to module fragments whose original text is not moved. If the original text already imports the same module path (including aliased or selective imports), the checker rejects it because passing duplicate imports to the compiler would cause a duplicate-qualifier diagnostic on the original import. Alternate paths that produce the same qualifier by selecting a child from a parent module (such as `import med.a.{b}`) are not detected. Synthetic import locations are reported as `wrapper` and visible under `module_imports` in JSON. [Doc Section Registry](../../tests/doc/prelude/sections.json) · [Source Cross-Check](../../docs/prereg/p1a-doc-typecheck.md#documentation-context-for-pacs-server-sop-acceptance-and-fhir-conversion-inputs)

The checker passes `--doc-module MODULE=FILE.sal` and `--doc-public MODULE` only to `check --library --stdin`. The per-block list is visible under `doc_modules` in JSON. Unregistered external modules are never discovered by prefix or disk location, and `med.geometry` retains its built-in declaration. [Per-Block Module Registry](../../tests/doc/prelude/sections.json) · [Source Cross-Check](../../docs/prereg/p1a-doc-typecheck.md#per-block-external-module-context)

The registered `std.net` in §5.1 exports a doc-only nominal `TcpListener`. In doc checks, explicitly importing this public struct allows a local type binding of the same name. Importing only the module itself makes `net::TcpListener` the doc type while unqualified `TcpListener` remains the built-in handle. Wildcard imports cannot shadow built-in names. [TLS Listener Doc Type-Check](../../docs/prereg/p1a-doc-typecheck.md#document-type-checking-of-tls-listeners)

When a dotted path such as `import std.net.Tls;` ends in a public item of a registered module, that item is selected. If the full path is itself a separately registered module, it binds as a qualifier; if both exist with the same name, an ambiguity is reported. README and §6.2 type-check `Tls` and PACS types this way while keeping their original import lines intact. [Dotted-Path Source Cross-Check](../../docs/prereg/p1a-doc-typecheck.md#single-dotted-path-imports)

In `compiler.items`, `diagnostics` distinguishes physical source lines/columns, wrapper code, and linked file locations. `expectations` records whether the line and ID matched, whether a different code was emitted, or whether no diagnostic was observed on that line. Any unexpected error alongside a specified diagnostic prevents the item from passing. A body without a trailing expression is wrapped in `async fn … -> Result<void>` (`async-result-void`). A body with a trailing expression passes it to `Result::Ok(…)` inside `async fn … -> Result<_>` (`async-result-inferred`). The prototype infers the success type from `Result<_>` in function return position and uses the default `Error`. Per-doc parameters and synthetic modules apply to both wrappers.

Because incomplete checks and unobserved expected diagnostics still remain in the current docs, this command currently exits with 1. Individual diagnostics and expectations can be inspected in JSON. Running without `--compiler` performs only the existing grammar and marker checks. [98-Case Cross-Check and Next Scope](../../docs/prereg/p1a-doc-typecheck.md)

## Reviewing Docs with Project Declarations

`salproj` blocks in Markdown are project declaration examples. `--syntax` parses `salus` blocks and standalone `.sal` files with the design grammar. `.salproj` examples are checked with the prototype parser, and when also verifying results described in the docs, run `verify` on the same file. From the repository root:

```sh
make -C compiler/prototype
compiler/prototype/build/salus project --check examples/traceability.salproj
compiler/prototype/build/salus verify examples/traceability.salproj
```

The declaration check exits with code 0 and no output. Verification of the runnable example reports two traceability IDs, 0 missing, and two passing tests. [Example File](../../examples/traceability.salproj)

## Checking Korean Terminology Consistency

`check.py` also invokes [terminology.py](terminology.py) against [spec/korean-terminology.json](../../spec/korean-terminology.json) to catch awkward literal phrasing (`awkward-terminology`) across active `.ko.md` documentation and `.ko.svg` diagrams, as well as ID drift (`glossary-out-of-sync`) against [docs/korean-terminology.ko.md](../../docs/korean-terminology.ko.md).

```sh
python3 -IB tools/doccheck/terminology.py
python3 -IB tools/doccheck/terminology.py --advisory
```

Fenced code blocks, inline code spans, link destination URLs, HTML/XML comments, and frozen archive/preregistration scopes are excluded. Pass `--advisory` to inspect advisory style items as well.
