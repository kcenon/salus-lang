# Actual Type Checking of P1a Documentation Examples

> **Language**: **English** | [한국어](p1a-doc-typecheck.ko.md)

On 2026-11-24, we checked the examples at `b53a35b` against the Darwin arm64 prototype. The design grammar passed all 98 existing items. The prototype checked 91 items, of which 57 complete modules passed. No item matched an actual `expect-error` on both line and diagnostic ID. The completion criteria for documentation type checking currently remain open. [§8.6 Executable Documentation](../08-roadmap.md#executable-documentation)

| Actual Verdict | Standalone Files | Markdown | Total |
|---|---:|---:|---:|
| Complete module passed type checking | 48 | 9 | 57 |
| Check incomplete due to compiler diagnostics | 1 | 32 | 33 |
| Expected diagnostic mismatch | 0 | 1 | 1 |
| Syntax-only check (long-term work) | 2 | 5 | 7 |
| Total | 51 | 47 | 98 |

Of the 21 markers, 6 in long-term work items are deferred. The 7 `E_BORROW` markers in the second-tier borrow examples and 7 diagnostics in general examples were not observed on their respective lines. In the narrowing conversion example in doc 02, line 88 (which expects `E_TYPE`) actually produced `E_SYNTAX` on `u8`. The `const` on line 85 of the same block was also rejected at the parse stage. The first diagnostics of the other 33 items consist of 32 `E_SYNTAX` diagnostics and 1 `E_NAME` where test-only `fixtures::ct_slices` failed to resolve. [Narrowing Conversions and Development-Only APIs](../02-syntax.md)

## Checking While Preserving Provenance and Source Locations

We run `salus check --library --max-errors 64`. Standalone files are read byte-for-byte, and blocks with an explicit module declaration also send their entire source verbatim. The remaining blocks use the module-vs-body split obtained from the design grammar. Original line and column numbers are restored by accounting for the document container prefix and hoisted imports. Diagnostics from wrapper code or other linked files are tagged with a separate origin so they are never conflated with identically numbered document lines. We never strip `...` or isolate only the line containing an expected error for checking.

Module roots were selected by reading the actual `entry` and `checks` fields from the example projects. This resolved incorrect file discovery for 5 DICOM libraries and 3 infusion-dose example libraries. The `dose.rate` and `app` blocks in doc 02 also passed once the linked infusion project was explicitly specified for the document; both blocks were fed verbatim. [Example Project](../../examples/modules/infusion.salproj) · [Document Project Mapping](../../tests/doc/prelude/projects.json) · [Example Library Check](../../tests/prototype/test_examples.py)

The design's `Result<T>` return wrapper and per-document API signature preconditions have not yet been applied. In the temporary `async` body, a trailing expression has a semicolon appended so its type is still checked. When this wrapper passes or emits the expected diagnostic, it is recorded as `body-only`. Across all 98 items, this verdict occurred 0 times. In separate reproduction cases for a valid body and an `E_TYPE` body, `body-only` was verified, and the complete module matched `E_TYPE` on the designated line. [Comparison Tests](../../tests/doc/test_compiler_examples.py)

## Follow-up Scope from the First Comparison

- Connect the `Result`, optional, and API signature preconditions defined in the docs—as well as mixed-item scopes—to actual type checking. In doc 03, the UCUM example was rejected first at the wildcard import and the PHI example at the in-body struct declaration; in doc 06, the coordinate-space example was rejected first at the in-body marker struct declaration. Reproductions of `E_UNIT`, `E_PHI`, and `E_SPACE` in small frozen UI cases serve as separate evidence. [03 Safety](../03-safety.md) · [06 Imaging](../06-pacs-3d.md) · [Frozen UI Cases](../../tests/ui/README.md)
- Grouped imports and async caller syntax currently mask primary borrow diagnostics in the larger examples. The README and doc 06 gateway blocks stopped at grouped imports, the doc 02 borrow example stopped at an `async` expression, and the standalone gateway stopped at a Grade B module attribute. Primary diagnostics for the seven second-tier borrow marker lines will be re-checked once those syntactic forms and signatures are resolved. [README](../../README.md) · [02 Concurrency](../02-syntax.md#210-async-and-structured-concurrency) · [Gateway Example](../../examples/radiology_gateway.sal)
- After supporting integer types and conversion-range syntax, verify that the lossy conversion on line 88 of doc 02 is rejected with the designed `E_TYPE`. `fixtures::ct_slices` requires its actual signature and the scope of test-only `dev::` before its semantics can be checked. Long-term feature markers and expected error codes were not altered to fit this observation. [Integer Types](../02-syntax.md#23-bindings-and-primitive-types) · [Development-Only APIs](../02-syntax.md#214-development-only-apis-dev)

```sh
make -C compiler/prototype
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json > /tmp/salus-doc-typecheck.json
python3 -IB -m unittest discover -s tests/doc
```

The comparison command for this revision exits with status code 1. Inspect `compiler.items` in the JSON output for source hashes, actual diagnostics, and marker-line statuses. The compiler SHA-256 used for this verdict is `a74ec353cb1e085be260bf9b2fd6e4009ef20af3139ed7984390ef4c144dbc56`. [Checker Usage](../../tools/doccheck/README.md#type-checking-against-the-prototype)

## First Follow-up Observation After Adding `u8` and `u16`

We re-checked the original 98 items on Darwin arm64 with the same command. 57 complete modules passed, 34 items were blocked by prototype diagnostics, and 7 long-term items underwent syntax-only checking. In the original block of doc 02, the `u8` syntax error disappeared. Because of syntax errors on `const` (line 85), `?` (line 89), and `i64` (line 90), checking still did not reach type checking. Consequently, the marker on line 88 changed from the previous 1 mismatched-code case to unobserved. The expected-diagnostic tally is 0 matched, 15 unobserved, and 6 deferred. The SHA-256 of the original block is `df033173989baa0a4460c90469c870feb75262cc17938284a0477e4ce127c6b4`. [Original §2.3](../02-syntax.md#23-bindings-and-primitive-types)

In a separate test placing the two verbatim lines into a valid module, we confirmed `[E_TYPE] cannot cast i32 to u8 without losing values` at `as` on line 88, column 15. The result of this separate test is not added to the 98-item tally.

```sh
python3 - <<'PYTHON' | compiler/prototype/build/salus check --stdin narrow-proof.sal
from pathlib import Path
lines = Path("docs/02-syntax.md").read_text().splitlines()
print("\n" * 84 + "module proof;\nfn main() {")
print("\n".join(lines[86:88]))
print("}")
PYTHON
```

The prototype checks decimal integer literals with an expected type against 0–255 for `u8` and 0–65,535 for `u16`. Standard execution and builds support comparisons, printing/interpolation, and pass-by-value in functions, arrays, and structs. `as` supports identity casts as well as `u8 → u16` and `u8/u16 → i32/f64`. Already-typed values are not implicitly converted in bindings. `f64 → u8/u16` and narrowing integer `as` casts are statically rejected. Arithmetic is written after an explicit widening such as `as i32`. Range-checked `try_from`, `const`, other integer widths, and narrow integer I/O in the native REPL remain to be implemented. [Required Unit Tests](../../tests/unit/frontend.cpp) · [Three-Engine Parity](../../tests/g2/test_engine_parity.py)

## Follow-up Observation After Adding Local `const` and `u32`

We re-checked the same 98 items with the original block hashes. The design grammar passed all 98 items. The prototype tally (57 passed, 34 blocked, 7 deferred) and expected-diagnostic tally (0 matched, 15 unobserved, 6 deferred) remain unchanged. In the original block of doc 02, the syntax error on `const MAX_BED: u32 = 600;` at line 85 disappeared. The remaining actual syntax diagnostics are `?` at line 89, column 28 and `i64` at line 90, column 8. Because of these two errors, the type diagnostic on line 88 is still unobserved in the original block. [Original §2.3](../02-syntax.md#23-bindings-and-primitive-types)

When verbatim lines 83–88 are checked inside a separate complete module, checking passes line 85 and emits `E_TYPE` on the narrowing cast at line 88, column 15. The value `600` from the line 85 declaration was also confirmed to produce identical output across AST, MIR, and native execution. Both results are observations from separate tests. [Unit Tests](../../tests/unit/frontend.cpp) · [Three-Engine Parity](../../tests/g2/test_engine_parity.py)

```sh
python3 - <<'PYTHON' | compiler/prototype/build/salus check --stdin const-proof.sal
from pathlib import Path
lines = Path("docs/02-syntax.md").read_text().splitlines()
print("\n" * 80 + "module proof;\nfn main() {")
print("\n".join(lines[82:88]))
print("}")
PYTHON
```

Local `const` declarations require an explicit `u8`, `u16`, or `u32` type annotation. Addition, subtraction, and multiplication of parenthesized decimal literals are evaluated at compile time, and each intermediate result must fit within the declared type. Other initializers, including calls and name references, are rejected. Declared names cannot be reassigned in the block and may be shadowed by another constant in an inner block. Module-level `const` and general compile-time function evaluation remain to be implemented.

In standard execution and builds, `u32` preserves 0–4,294,967,295. `u8/u16 → u32` and `u32 → f64` are supported as lossless `as` casts. `as` casts between `i32` and `u32` as well as runtime arithmetic on `u32` are rejected. The native REPL rejects signatures or function slots that use `u8`/`u16`/`u32`. The AST REPL checks local declarations inside blocks, while top-level `const` at the prompt produces a syntax error.

## Follow-up Observation After Adding `i64` and `into`

We checked the original 98 items and expected-diagnostic markers against the previous revision. The design grammar passed all 98 items, and the prototype tally (57 passed, 34 blocked, 7 deferred) and expected-diagnostic tally (0 matched, 15 unobserved, 6 deferred) remain unchanged. In the original block of doc 02, the `i64` syntax error on line 90 disappeared. Parsing still halts at the remaining syntax diagnostic on `?` at line 89, column 28, so the type diagnostic on line 88 is still not observed in the full block. [Original §2.3](../02-syntax.md#23-bindings-and-primitive-types)

In a separate execution using verbatim lines 87 and 90, we verified that AST, MIR, and native all print `300`. Three-engine regressions cross-check `i64` minimum and maximum values, `9,007,199,254,740,993` (exceeding `f64` integer precision), negative sign extension, zero extension of `u32` max, and single evaluation of receivers with side effects. [Unit Tests](../../tests/unit/frontend.cpp) · [Three-Engine Parity](../../tests/g2/test_engine_parity.py)

```sh
(
    set -e
    proof_dir=$(mktemp -d)
    trap 'rm -r "$proof_dir"' EXIT
    python3 - <<'PYTHON' > "$proof_dir/wide.sal"
from pathlib import Path
lines = Path("docs/02-syntax.md").read_text().splitlines()
print("\n" * 84 + "module proof;\nfn main() {")
print(lines[86] + "\n\n\n" + lines[89])
print("io::println(z);\n}")
PYTHON
    compiler/prototype/build/salus run "$proof_dir/wide.sal"
    compiler/prototype/build/salus run --engine mir "$proof_dir/wide.sal"
    compiler/prototype/build/salus build -o "$proof_dir/wide" "$proof_dir/wide.sal"
    "$proof_dir/wide"
)
```

`i64` statically checks the range of decimal literals when the expected type is known, and in standard execution and builds supports ordered comparisons, printing/interpolation, and pass-by-value in functions, arrays, and structs. When the expected type of a declaration, return, or call argument is `i64`, `.into()` widens `i32`/`u8`/`u16`/`u32` or returns `i64` unchanged. `as i64` supports the same widenings. Narrowing or precision-losing conversions such as `i64 → i32/f64`, as well as width changes without an explicit conversion, are static errors. General `i64` arithmetic is not yet supported, and the native REPL rejects direct `i64` types used in parameter, result, or value slots.

## Re-verification After Implementing `Result` and Checked Conversions

All 98 original items passed the design grammar. Actual type-checking results are 57 normal passes, 1 matched expected diagnostic, 33 blocked by diagnostics, and 7 deferred for long-term work. The 21 expected diagnostics tally 1 matched, 14 unobserved, and 6 deferred. The entire verbatim lines 83–90 of §2.3 produced **a single `E_TYPE` at line 88, column 15** inside an actual `async fn __doc_example() -> Result<void>`. This diagnostic corresponds to `x as u8` in the original. Bodies without a return expression are now checked as actual `Result<void>`. A trailing expression returning a value requires general `Result<T>` inference, so the prototype's temporary check continues to count those as `body-only`. [Original §2.3](../02-syntax.md#23-bindings-and-primitive-types) · [Tooling and Location Mapping](../../tools/doccheck/README.md#type-checking-against-the-prototype)

A separate comparison checked the same wrapper with only line 88 removed, succeeding with no output. Executing the original `x = 300` returns a range error in AST, MIR, and native alike; a separate entry point inspects that return value by pattern matching. No edits were made to the original example. [Comparison Test Executing the Original](../../tests/doc/test_compiler_examples.py)

`u8::try_from(i32)` produces `Ok(u8)` for 0–255 and otherwise produces `Err` with `Error::OutOfRange(file, line, col)` carrying the call site. The prototype supports `Result<u8>` and `Result<void>` using the default `Error`. `?` unwraps the success value and, on failure, returns the same error as the enclosing function's `Result`. Owned values are cleaned up in the same order as normal returns, and postconditions are also checked. Reaching the end of a `Result<void>` body normally returns `Ok`. Early returns inside contract/assertion predicates, local closures, and inline task bodies are rejected. Discarding a `Result` as a statement is `E_TYPE`, while an explicit `let _ = …` is allowed. Generalized error types, checked conversions for other widths, and optional types/chaining remain to be implemented.

Across all three engines, we verified early returns and skipped success paths for inputs `-1`, `256`, and `300`, while `0` and `255` returned values. Early-return observations include the order in which previously constructed struct-literal fields, function locals, and caller locals are each released once, as well as the originating error location. A separate test verifies that a failing postcondition is diagnosed after cleanup on an `Err` return. [Required Unit Tests](../../tests/unit/frontend.cpp) · [Three Engines and Observation Order](../../tests/g2/test_engine_parity.py)

```sh
python3 -IB tests/doc/test_compiler_examples.py CompilerExamples.test_actual_binding_example_uses_typed_result_wrapper
python3 -IB tests/g2/test_engine_parity.py compiler/prototype/build/salus -k checked_results
```

## Re-verification After Local Grouped and Wildcard Imports

Local-module `import p.{Type, f as alias};` and `import p.*;` bring public functions and types into the current file. Wildcards also include explicit re-exports of the target module. Private imports and private declarations inside the target are not propagated outward. Name collisions with other imports or declarations are diagnosed. We verified these rules on relative paths in an actual project, type definition locations, AST/MIR/native execution, and the native REPL. Unit arithmetic in that project printed `5 mg` across all three engines. Assigning a mass-divided-by-mass expression to `f64[mL/h]` in the same project emitted `E_UNIT` at the division on line 9, column 45. This project is a comparison separate from the original docs. [Local Module Regressions](../../tests/prototype/test_cli.py) · [Module Usage](../usage.md#re-exporting-public-names-from-local-modules)

We checked all 98 original sources and expected-diagnostic markers as-is: 57 normal passes, 1 matched expected diagnostic, 33 blocked, and 7 deferred, with markers remaining at 1 matched, 14 unobserved, and 6 deferred.

- The first diagnostic of the doc 03 unit example changed from a `*` syntax error at line 98, column 18 to `E_MODULE_UNSUPPORTED` at line 98, column 8: the prototype cannot read the symbol list of `med.units`. `E_UNIT` on line 106 remains unobserved, and the external `sensor` value is not declared in the original either. [03 Unit Example](../03-safety.md#35-unit-types-ucum)
- In the doc 06 gateway example, the import syntax errors at line 81, column 17 and line 82, column 23 disappeared. Because of a named-argument error at line 88, column 34, this block does not yet advance to module linking. The doc 06 coordinate example still needs in-body marker declarations at line 174 and context for external coordinate values. The doc 03 PHI example still needs separate type features such as in-body structs and `Phi<PersonName>`. [06 Imaging Examples](../06-pacs-3d.md) · [03 PHI Example](../03-safety.md#37-phi-and-secret-values)

```sh
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k private_selected_imports
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Preliminary Implementation of Nominal Coordinate Systems

As a preliminary step for §6.6, `Point3` resolves module-level marker struct declarations. A coordinate system is identified by the declaring module and name of `struct Space;`. `Space` declared in different modules denotes distinct coordinate systems. Referencing a public declaration via a qualified name, selective import, or re-export alias yields the same type. Distance calculations, argument passing, type annotations, and `as` match this identity. Private markers are rejected with `E_MODULE_PRIVATE` even on external calls to public functions returning `Point3` or arrays thereof. [Coordinate System Usage](../usage.md#aligning-ras-and-lps-to-compute-distance)

Separate CLI tests store two points from the same space in an array, print/interpolate them, and cross-check the `5 mm` distance and display including the defining module across AST, MIR, and native. In both the AST and native REPLs, points created earlier are used in subsequent cells. Names with a struct body or enum cannot appear in marker position. `struct Lps;` and `struct Ras;` are each distinct from the built-in coordinate systems, and `flip_xy()` converts only between built-in LPS and RAS. [Execution and Static Rejection Tests](../../tests/prototype/test_cli.py)

In `inspect`, marker tokens in type annotations and point constructors navigate to the same declaration. Qualified names and re-export aliases of public markers point to the name span in the original file. Separate from the built-in LPS/RAS fallback for coordinate arguments, regular struct types missing module qualification still emit the existing `E_NAME` with qualified-name guidance. [Navigation and Name-Resolution Regressions](../../tests/prototype/test_cli.py)

Original §6.6 emits `E_SYNTAX` at the first in-body marker declaration on line 174, column 1, so `E_SPACE` on line 182 is still unobserved. Checking the original text requires connecting in-body nominal declarations with external `slice`/`nifti` signatures and defining the roles of the two markers and conversion in the doc. Both the original text and expected line are preserved. [Original §6.6](../06-pacs-3d.md#66-3d-view-rendering-coordinate-systems-as-types)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k coordinate
python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus DiagnosticsCatalog.test_p1a_ui_baseline
```

## Block-Local Coordinate Systems

`struct Name;` inside a function body or nested block introduces a type name from its declaration point to the end of that block. Duplicate declarations in the same block produce `E_NAME`, and inner declarations shadow outer declarations of the same name. Constructing points or writing type annotations uses the visible declaration. Points returned from a block retain their original nominal type, so mixing them with points from a separate declaration of the same name or passing them as a function's different coordinate-system return type yields `E_SPACE`. Editor go-to-definition links constructor and annotation names to their respective declarations. [Coordinate System Usage](../usage.md#aligning-ras-and-lps-to-compute-distance)

In regressions, distances in the same local coordinate system were `5 mm` across AST, MIR, and native. The AST REPL uses local marker structs and points in subsequent cells. Value bindings in the native REPL preserve copyable points. Local declarations entered at the same position in separate cells are judged as distinct coordinate systems. After successfully reloading a native body, previous points remained usable, while a replacement with a mismatched return coordinate system was rejected with `E_SPACE`. [Three-Engine, REPL, and Navigation Regressions](../../tests/prototype/test_cli.py)

The doc checker inspects the five declarations of §6.6 in the function body as written. The first diagnostic is **`E_NAME` at line 180, column 22** because the external name `slice` is undeclared. The original **`E_SPACE` at line 182 remains unobserved**. Context supplying nominal types for external inputs and `flip_xy()` conversion rules remain to be added. [Actual Document Regressions](../../tests/doc/test_compiler_examples.py) · [Original §6.6](../06-pacs-3d.md#66-3d-view-rendering-coordinate-systems-as-types)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k block_coordinate
python3 -IB -m unittest discover -s tests/doc
```

## §3.5 Unit Example and Document-Only Sensor

We checked verbatim lines 98–107 as-is. The body checker imports public `Sensor` and `read_f64(Sensor) -> f64` from a designated synthetic project and wraps the block in an actual `async fn __doc_example(sensor: Sensor) -> Result<void>`. Method notation is checked against the actual function's arguments, return type, effects, and move rules only when both the receiver's nominal type and the selected function live in that module. The synthetic body of the declaration reads the given `f64` field. The scope observed in this context is type checking. [Original §3.5](../03-safety.md#35-unit-types-ucum) · [Context and Original SHA-256](../../tests/doc/prelude/sections.json) · [Sensor Declaration](../../tests/doc/prelude/med/units.sal)

The sole diagnostic in the original is **`E_UNIT` at line 106, column 27**. The location is `/` in `dose / weight`, and the message reports that `f64[mg/kg]` and `f64[mL/h]` have incompatible dimensions. A separate copy with only line 106 replaced by a blank line passed without diagnostics under the same context and wrapper; the sensor call and `mm[Hg]` attachment were also checked in that copy. Disabling the context yields `E_MODULE_UNSUPPORTED` at line 98, column 8. Inputs with mismatched receiver types, method names/arities, or return types, as well as using a receiver after moving it, were each rejected. [Regression Tests](../../tests/doc/test_compiler_examples.py) · [Separate Execution Evidence for Pressure Unit Conversion](m1-unit-oracle.md#additional-check-for-pressure-unit-mmhg)

All 98 original items passed the design grammar. Actual type checking now stands at 57 normal passes, 2 matched expected diagnostics, 32 blocked by diagnostics, and 7 deferred for long-term work. Of the 21 diagnostic markers, 2 matched, 13 are unobserved, and 6 are deferred. The full command below exits with status code 1 due to the blocked items.

```sh
python3 -IB tests/doc/test_compiler_examples.py CompilerExamples.test_actual_unit_example_and_blank_only_diagnostic_counterpart
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Standard Coordinate System Imports and Original §6.6 Comparison

§6.6 replaced its local `Lps`/`Ras` markers with `import med.geometry.{Lps, Ras};`. Built-in `med.geometry` exposes both standard markers during normal file execution and checking. Even when referenced via qualified names, selective aliases, or re-exports, they share the same identity as the built-in LPS/RAS used by existing callers. Applying standard `flip_xy()` to a point constructed with a same-named user marker produces `E_SPACE`. Standard declarations are not added to the execution's physical source list, so single-file recordings and body reloads preserve their existing format. [Usage](../usage.md#aligning-ras-and-lps-to-compute-distance)

In the synthetic context, `Slice.position` and `Nifti.origin` have standard `Point3<Lps>` and `Point3<Ras>` fields, respectively. Across the entire body, the marked direct distance call produced a single **`E_SPACE` at line 182, column 20**. A copy with only that single line replaced by a blank line checked cleanly through the subsequent `flip_xy()` and same-coordinate distance calculation. Passing LPS `(1, 2, 3) mm` and RAS `(-1, -2, 3) mm` fields to that copy and observing the final distance yielded `0 mm` across AST, MIR, and native. [§6.6 Example](../06-pacs-3d.md#66-3d-view-rendering-coordinate-systems-as-types) · [Synthetic Field Declarations](../../tests/doc/prelude/med/doc_coordinates.sal) · [Actual Document Regressions](../../tests/doc/test_compiler_examples.py)

All 98 items passed the design grammar. Type-checking results stand at 57 normal passes, 3 matched expected diagnostics, 31 blocked, and 7 deferred. Of the 21 diagnostic markers, 3 matched, 12 are unobserved, and 6 are deferred.

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k standard_coordinate
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Value-Returning Documentation Bodies

A trailing expression in a documentation body is passed as the argument to `Result::Ok(…)` while preserving its original tokens. Inside the actual `async fn … -> Result<_>`, the prototype type checker uses that expression's success type together with the default `Error`. Parameters and synthetic modules specified in the context are also passed into this wrapper. `_` in return position is the prototype's inference notation; other type positions continue to use the explicit `Result<u8>` and `Result<void>` notation. [Doc Checker Tool](../../tools/doccheck/README.md#type-checking-against-the-prototype)

An explicit `return Result::Ok(2)` checked earlier defaults its literal success value to `f64`. Because a trailing expression later must match that success type, returning `Result<u8>` yields `E_TYPE`. The function return context applies to return expressions. An unannotated `let value = Result::Ok(…)` emits `E_TYPE` stating that the constructor requires an expected type.

Both a trailing expression attaching `mm[Hg]` to a synthetic sensor's `read_f64` result and a trailing `u8::try_from(n)?` expression passed actual type checking. In quoted blocks, a name error on a trailing expression starting after a Korean string and an operator type error inside that expression mapped to the original name and operator columns, respectively. In execution parity checks, AST, MIR, and native all printed `2.5 mg` for a successful `f64[mg]` value and returned `Error::OutOfRange` on a checked-conversion failure. Wrapping a `void` expression also executed its side effect once and then returned `Ok`. [Document Wrapper and Execution Regressions](../../tests/doc/test_compiler_examples.py)

When an owned success value is unwrapped with `?` and returned, its destructor ran once across all three engines. In `if` and `match`, we verified in both branch orders that a branch yielding a concrete `Result` supplies the success type to an `Err` or `Ok` literal in another branch. In both the AST and native REPLs, we confirmed the success value's type and used a point from a local coordinate system in subsequent cells. Body replacements that change the success type were rejected by the debugger and native REPL. After replacing with a same-typed body, distance calculations still worked using the point from the previous cell. [Inferred Return-Type Regressions](../../tests/prototype/test_cli.py)

All 98 original items passed the design grammar. Type-checking results stand at 57 normal passes, 3 matched expected diagnostics, 31 blocked, and 7 deferred. Of the 21 diagnostic markers, 3 matched, 12 are unobserved, and 6 are deferred. Three original blocks with trailing expressions were checked using `async-result-inferred`, and all three halted at their existing `E_SYNTAX` locations.

| Original Block | Original `E_SYNTAX` Locations Before and After | Syntactic Scope |
| --- | --- | --- |
| [§2.10](../02-syntax.md#210-async-and-structured-concurrency), line 281 | Line 282, cols 1 & 30 | In-body `async fn` and `&PacsClient` |
| [§3.10](../03-safety.md#310-failure-model-from-panic-to-safe-state), line 221 | Line 221, col 25 | `:` in named argument |
| [REST Client](../05-network-hl7.md#rest-client), line 197 | Line 197, col 66; line 200, col 23; line 206, col 5 | `:` in named argument, method `::<…>`, `for await` |

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k inferred_result
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Named Function Arguments

Following §2.4 and `call_args` in the design grammar, positional arguments come first and remaining arguments can be specified by name. The given expressions are evaluated once each from left to right, and each value is passed to the named parameter. The prototype scope here covers user functions and local owned closures when all declared arguments are supplied. Default values and named arguments for built-in functions remain follow-up work. [Design Example](../02-syntax.md#24-functions) · [Grammar](../../spec/grammar.ebnf)

We called an imported `score(first: i32, weight: f64[mg], last: i32)` as `score(trace(1), last: trace(3), weight: 2[mg])`. AST, MIR, and native all produced argument side effects `1`, `3` and return value `13` in the same order. We also verified `weight` in contracts and the physical location of the call expression. In a reversed-order named call where the first expression constructed an owned value and the second panicked, all three engines recorded one construction effect and one destruction effect each while skipping remaining arguments and the callee body. Duplicate names, unknown names, missing arguments, trailing positional arguments, type mismatches, and move/borrow conflicts were all checked. [CLI Regressions](../../tests/prototype/test_cli.py)

We verified the same parameter mapping across qualified/selective imports, closures, async tasks, sequential and parallel CPU jobs, and REPL calls. If a reload alters named slots that a running function or native cell can still use, reload retains the current revision. Before execution or at an empty prompt, a candidate updating both the declaration and its named call sites is re-checked and applied. Calls using only positional arguments follow existing reload behavior even when parameter names change. [Reload and Impact-Analysis Regressions](../../tests/prototype/test_cli.py)

All 98 doc and example items passed the design grammar. Across full actual checking, `E_SYNTAX` diagnostics on `:` in argument lists dropped from 40 to 0. Original §2.4 continues to halt at existing syntax including default-value declarations. Below are before-and-after comparisons on identical originals:

| Original Block | Before | After |
| --- | --- | --- |
| [§3.10](../03-safety.md#310-failure-model-from-panic-to-safe-state), line 221 | `E_SYNTAX` at named argument on line 221, col 25 | `E_SYNTAX` at closure `\|` on line 224, col 35 |
| [REST Client](../05-network-hl7.md#rest-client), line 197 | `E_SYNTAX` at named argument (line 197, col 66), `::<…>` (line 200, col 23), `for await` (line 206, col 5) | `E_SYNTAX` at line 200, col 23 and line 206, col 5 |
| [Imaging Doc](../06-pacs-3d.md), line 129 | `E_SYNTAX` at named argument on line 130, col 81 | `E_NAME` at `dicomweb::Client::connect` on line 130, col 11 |

Type-checking results are 57 passes, 3 matched expected diagnostics, 28 blocked, 3 mismatched expected diagnostics, and 7 deferred. Of the 21 diagnostic markers, 3 matched, 8 are unobserved, 4 produced a different code, and 6 are deferred. The four newly observed different codes are on existing expected `E_BORROW` lines: README line 65, doc 06 line 92, and standalone example `radiology_gateway.sal` lines 106 and 151. [Document Regressions](../../tests/doc/test_compiler_examples.py)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k named_arguments
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Literal Default Values for Function Parameters

§2.4 and the design grammar allow `= expr` on parameters. This prototype checks numeric literals, negated numeric literals, unit-annotated quantities, `bool`, and plain strings in the type context of the function declaration. Default `f64` values must be finite, and out-of-range default literals emit `E_TYPE` at the declaration. Out-of-range general `f64` literals are reported as `E_RUNTIME` at evaluation time. Non-literal default expressions parsed by supported syntax (such as parameter references or calls) emit `E_TYPE` at the declaration; general expression defaults are follow-up work. Explicit argument expressions are evaluated once each from left to right. Named calls may omit middle slots, passing the default value checked at the declaration; slots without defaults require an argument. [Design §2.4](../02-syntax.md#24-functions) · [Argument Evaluation Model](../../review/p1a-semantics/README.md)

We called a reduced `connect(host: &str, port: u16 = 104, timeout: f64[s] = 30[s])` from another module as `connect("primary", port: 11112)`. AST, MIR, and native all printed the explicit port `11112` and default timeout `30 s`. We also cross-checked middle-slot omission, explicit-value precedence, reversed named arguments and output ordering, async calls/tasks, and CPU jobs. `E_TYPE` and `E_UNIT` on invalid declarations map to the physical column of the default expression regardless of whether the function is called. [CLI Regressions](../../tests/prototype/test_cli.py) · [Document Regressions](../../tests/doc/test_compiler_examples.py)

The caller determines default values. On a value-only reload, running callers used the previously checked default while callers in the new revision used the new default. Replaying an MIR recording that preserves the decisive source produced the same values. A candidate that removed a default while leaving a new-revision call missing that required argument was rejected with `E_TYPE`. When all calls in the new revision were updated to pass the argument explicitly, a paused native cell still used the previously checked default, while omitting the argument in a subsequent cell produced `E_TYPE`. Because CPU jobs require value parameters even for omitted slots, submitting a job that passes a defaulted `&str` is rejected. Git impact analysis also detected changes to functions where only a default value changed. [Reload and Impact-Analysis Regressions](../../tests/prototype/test_cli.py)

All 98 original items passed the design grammar. Syntax diagnostics on `=` in parameter lists dropped from 1 to 0. **Line 119, column 34** of §2.4 passed the default-value token and emitted `E_SYNTAX` at `...` on **line 119, column 86**. Diagnostics for the in-body function item on line 114 and `constexpr`/`...` on line 130 remain. In a comparison moving the `connect` declaration to module scope with only a placeholder body, `Duration` produced `E_TYPE`; replacing `Duration` with `f64[s]` produced `E_TYPE` on `Result<Conn>`. Overall totals are 57 passes, 3 matched expected diagnostics, 28 blocked, 3 mismatched expected diagnostics, and 7 deferred. [Original §2.4](../02-syntax.md#24-functions)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k parameter_defaults
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Synchronous Default Expressions for Function Parameters

The prototype checks synchronous arithmetic, unit operations, and function calls inside parameter default expressions. Because the expression uses the declaring module's names and imports, it may call private functions in that module. The declaration checks all referenced names and parameter types. Default expressions for explicitly supplied slots are skipped, while those for omitted slots execute once. Module-level constants and constant imports remain separate implementation scope. Default expressions containing direct `await`, `?`, `return`, or local move-closure declarations—as well as default arguments creating new exclusive or shared resource borrows—are diagnosed with `E_TYPE`.

Calling an imported `distance(x: i32 = triple(2))` caused AST, MIR, and native to each print `20` once from the declaring module's private `triple` and return `6`. A same-named function on the caller side had no effect. A panicking default expression overridden by an explicit value did not execute, and omitting a slot defaulted to `2[mg] + 4[mg]` yielded `6 mg`. Only calls that omit the argument inherit the default expression's effects and dependencies: a contract call with an explicit argument passes, whereas one using a printing default emits `E_TYPE`. We cross-checked owned objects of public types and their destruction; private parameter types and use-after-move inside default expressions were rejected. [Execution, Effect, and Ownership Regressions](../../tests/prototype/test_cli.py)

In MIR reload and recording replay preserving decisive source, old and new callers evaluated `seed(1)` and `seed(2)`, respectively. When a nested default used by an active native cell was removed in the new revision, the remaining cell continued using the previously checked nested call value, while new cells checked against the new declaration and defaults. [Reload and Recording Regressions](../../tests/prototype/test_cli.py)

All 98 original items passed the design grammar, and actual type-checking diagnostics and tallies matched the preceding literal-default comparison: 57 passes, 3 matched expected diagnostics, 28 blocked, 3 mismatched expected diagnostics, and 7 deferred. §2.4 continues to halt at the recorded original locations (in-body function item, `...`, `constexpr`). In a reduced example with a misspelled function name in the default, `E_NAME` was observed at the starting column of the default expression even when every call passed an explicit value. [Document Regressions](../../tests/doc/test_compiler_examples.py)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k general_parameter_default
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Function Body Omissions

In the prototype's Markdown checking mode, an entire function body may be written as `{ ... }`. The parser reads the original tokens and checks the actual function declaration. We verified declarations with explicit `i32` and `Result<u8>` return types. Errors in parameter types, default expressions, `pre`, and `post` are reported at their original Markdown lines and columns. For `Result<_>` with inferred success type, a concrete return type is used instead of an omitted body. From non-omitted callers, we cross-checked diagnostics for argument types, print effects of omitted-slot defaults, and double moves of owned arguments. Return values, effects, and ownership of omitted bodies are excluded from the evidence scope. Calls reaching a function whose effects are unverified undergo normal argument/return type checking, and in effect-restricted contracts, `assert`, and CPU jobs they emit `E_TYPE` at the call site. [Document Location Regressions](../../tests/doc/test_compiler_examples.py) · [CLI Regressions](../../tests/prototype/test_cli.py)

This path applies only to standard input under `check --library --doc-omissions --stdin NAME`. Standalone `.sal` examples and imported files use normal syntax. Standard `check`, AST/MIR execution, LLVM emission, and native builds return `E_SYNTAX` on omission markers. Mixing `...` with other body tokens violates function omission syntax, while `...` inside strings and comments is handled normally. Structs and control blocks follow their own omission rules. [Document Checking Path](../../tools/doccheck/README.md#type-checking-against-the-prototype)

All 98 original items passed the design grammar. In §2.4, the `connect` omission diagnostic at **line 119, column 86** and the recovery diagnostic at **line 130, column 42** disappeared. Diagnostics remain at the local function (line 114, col 1), `let` during recovery (line 120, col 1), `constexpr` (line 130, col 1), and the synthetic wrapper's closing brace; because of syntax errors, the block still does not reach type checking of the whole declaration. In a comparison placing the single `connect` line verbatim in a module, `Duration` emitted `E_TYPE`; replacing it with `f64[s]` emitted `E_TYPE` on `Result<Conn>`. Replacing both types with `f64[s]` and `Result<u8>` passed with the omission marker intact. Other blocks and tallies are unchanged: 57 normal passes, 3 matched expected diagnostics, 28 blocked, 3 mismatched expected diagnostics, and 7 deferred. Because local functions, `constexpr`, omissions in other positions, and unmet expected diagnostics remain, §8.6's full documentation type-checking completion criterion is not yet satisfied. [Original §2.4](../02-syntax.md#24-functions) · [Roadmap §8.6](../08-roadmap.md#executable-documentation)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k documentation_omissions
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Struct Body Omissions

Under `check --library --doc-omissions --stdin NAME`, `struct Name { ... }` is checked as a fieldless nominal type at module or block scope. Callers can construct `Name {}`, write its type, and pass its values. Two declarations with the same name are distinct types. Reading a field or using named initialization on an omitted struct inspects the actually resolved struct declaration and reports `E_DOC_FRAGMENT` at the original field location. Private fields, nonexistent fields on other structs, ordinary type errors, and diagnostics from other functions remain unchanged. An `assert` test passing an omitted struct produced the same result as an empty struct; adding a printing destructor reported `E_TYPE` at the same call. Type, move, and effect evidence obtained in omitted state is limited to the displayed empty layout. [CLI Regressions](../../tests/prototype/test_cli.py) · [Diagnostics Catalog](../../tests/prototype/test_diagnostics_catalog.py)

Unmarked Markdown blocks halt with `fragment_required` and diagnostics. Blocks where the author supplies a `fragment` marker with rationale and reviewer count toward the existing 20% cap and continue to undergo design-grammar checking. Normal execution and builds, standalone examples, and linked sources reject `{ ... }`. String/comment contents and nested blocks are not treated as struct omission markers. [Markdown Location and Marker Regressions](../../tests/doc/test_compiler_examples.py) · [Authoring Rules](../../tools/doccheck/README.md#type-checking-against-the-prototype)

All 98 original items passed the design grammar, and the prototype's individual diagnostics and tallies matched the immediately preceding revision. The original §2.11 block halts at `#[` (line 312, col 1) and `derive` (col 3). In separate module and local declaration comparisons using verbatim line 314 (`struct CtSlice { ... }`), normal checking emitted `E_SYNTAX` while doc checking exited with code 0; the local comparison bound `CtSlice {}` to the actual type. Macros, attributes, and unmet expected diagnostics in the original docs remain. [Original §2.11](../02-syntax.md#211-attributes-and-macros) · [Roadmap §8.6](../08-roadmap.md#executable-documentation)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k documentation
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Control-Block Omissions

In the prototype, when `{ ... }` in Markdown constitutes an entire supported block expression, it is type-checked as an empty block. `if`, `if let`, `else`, `while`, `while let`, synchronous `for`, individual `match` arms, `let … else`, and task-scope bodies use this path. Condition and iterable types, pattern exhaustiveness and binding scopes, and print effects in header expressions were verified by the standard checker. Because an omitted branch has type `void`, combining it with a value-requiring branch yields `E_TYPE`. An empty failure block in `let … else` fails the divergence requirement and produces `E_MATCH`. Actual statements outside nested empty blocks continue to be checked. [CLI Regressions](../../tests/prototype/test_cli.py)

This syntax is permitted only in doc-only standard-input checking. Normal `.sal` checking, execution, builds, and imported files report `E_SYNTAX` on the same code. Empty-block lowering is not applied to direct bodies of destructors or move closures, entire `match` arm lists, `for await`, or `loop`. Markdown status follows standard type-checking results. In quoted blocks, valid `for` and `if` tails checked as `Result<void>`, and invalid conditions or iterables mapped to `E_TYPE` at the original lines and columns. [Markdown Location Regressions](../../tests/doc/test_compiler_examples.py)

All 98 original items passed the design grammar, and the prototype's per-item diagnostics, verdicts, and expected-diagnostic tallies matched the immediately preceding revision. The full §2.10 block is still blocked first at the local `async fn` and `&PacsClient` on line 282. Checking line 292 (`for await msg in mllp_stream { ... }`) separately yields `E_SYNTAX` on `await` in async iteration. A comparison preparing an array and removing only `await` emitted `E_SYNTAX` on `...` under normal checking and exited 0 under doc checking. Evidence for this change is therefore limited to checking empty bodies in supported syntax. [Original §2.10](../02-syntax.md#210-async-and-structured-concurrency) · [Roadmap §8.6](../08-roadmap.md#executable-documentation)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k documentation
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Borrow Lifetimes of Local `String`

The prototype checks strings created by `String::from` as owned values. An `&owner` taken from a named owner inherits the original owner's scope. Provenance is preserved through aliases, block tails, `if`/`match` branches, explicit `return`, and function tails. If a local reference escapes its owner's scope, `E_LIFETIME` is emitted. Moving or reassigning an owner while a shared borrow is live, storing a borrow in an aggregate, or capturing it in a move closure emits `E_BORROW`. Passing as `&str` uses `&owner`, and `String::from(view)` creates an owned value. Function signatures and aggregate fields that transfer ownership specify `String`. Existing plain `str` and `&str` calls, static string returns, and owned returns were cross-checked across all three engines, which continue to use the existing text value representation. [CLI Regressions](../../tests/prototype/test_cli.py) · [Diagnostics Catalog](../../tests/prototype/test_diagnostics_catalog.py)

Borrows can flow through synchronous `&str` parameters. The production checker collects formal-parameter provenances reachable from return expressions and substitutes actual arguments at call sites. We cross-checked imported functions that return one input, read an input and return a static string, or return either of two inputs. In-progress recursive calls and string returns from omitted function bodies conservatively include the passed borrow inputs. Reload verifies the return-provenance assumptions relied on by active old code: if a new function adds a borrowed input to its return set that old code depends on, reload rejects it; before execution or after the call completes, the candidate checked against the new source can be applied. MIR recording and replay saving a new revision applied before execution yielded identical results. Evidence at this stage is limited to local shared string borrows and synchronous calls. [P1a Model](../../review/p1a-semantics/README.md) · [Roadmap §8.5](../08-roadmap.md#85-core-challenge-of-p1a-the-borrow-checker)

We read verbatim **lines 40–43** of §3.2 and preserved original line numbers with a module header and blank lines. In the preceding revision, this input emitted `E_NAME` on `String::from` at line 41, col 13. The current revision emits `E_LIFETIME` on `&s` at **line 42, col 5**. The full original block starting at line 34 still halts with `E_SYNTAX` at the local `fn` on line 40, col 1 and at `for` on line 46, col 1 during recovery, so line 42 remains unobserved in the full-original tally. External context for `Volume`, `RenderJob`, and `series`, along with their borrow and method syntax, remains separate scope. [Original §3.2](../03-safety.md#32-ownership-and-borrowing) · [Original Location Regressions](../../tests/doc/test_compiler_examples.py)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k string_borrows
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Non-Capturing Local Functions

The production parser preserves function items belonging to `stmt` in grammar section 5 as in-block declarations. The prototype resolves synchronous `fn` and `async fn` by name from their declaration point to the end of that block. Duplicate function names in the same block produce `E_NAME`. Same-named functions in different blocks and module-level functions are distinguished by their declaration locations. Local functions may call themselves recursively and reference other functions and types visible at the declaration point. Values accessible inside the body, contracts, and default expressions are limited to the function's own bindings and parameters; locals from the caller or enclosing function are not captured. Declarations and bodies are checked regardless of whether they are called. [Design Grammar Section 5](../../spec/grammar.ebnf) · [CLI Regressions](../../tests/prototype/test_cli.py)

In valid code, we cross-checked shadowing, recursion, local functions and default expressions across modules, `await` and scope submission of local async functions, and local CPU jobs across AST, MIR, and native. Definitions and references of same-named functions in `inspect` resolve to the actually bound declaration. When an older frame calls a local function, it uses that frame's revision, while subsequent frames use the new body. Reloads that widen the effects of module functions or implicit destructors dynamically called by active local predicates are rejected. Effects of same-named local functions and module functions are kept distinct. [Navigation and Reload Comparisons](../../tests/prototype/test_cli.py)

We wrapped verbatim **lines 40–43** of §3.2 as an uncalled local function preserving original line numbers; the standard checker reported `E_LIFETIME` on `&s` at **line 42, col 5**. Immediately after implementing local functions, the first diagnostic of the full block starting at line 34 shifted from the local `fn` at **line 40, col 1** to the general closure `|i|` at **line 51, col 25**, and the recovery diagnostic at line 46, col 1 disappeared. The expected diagnostic on line 42 remains unobserved in the full block; that closure, external `Volume`/`RenderJob`/`series`, and other borrow context remain separate scope. [Original §3.2](../03-safety.md#32-ownership-and-borrowing) · [Original Location Comparisons](../../tests/doc/test_compiler_examples.py)

The design grammar passed all 98 originals. Type-checking tallies are 57 normal passes, 3 matched expected diagnostics, 28 blocked, 3 mismatched expected diagnostics, and 7 deferred. Three other blocks whose diagnostics changed now halt at `constexpr` in §2.4, `&PatientId` and a string token in §2.7, and `&PacsClient` and `for await` in §2.10. [Original §2.4, §2.7, §2.10](../02-syntax.md)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k local_function -k local_async_functions
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Non-Capturing General Closures

The standard parser now reads `|params| expr`, `|params| { … }`, `||`, and explicit return types before blocks. The prototype binds synchronous closures with explicit parameter types to `let` and calls them by name. Omitted parameter types on immediately invoked literals are inferred from the actual types of the corresponding positional arguments. Argument expressions execute once each in source order. Bodies may reference parameters, their own locals, and static functions and types visible at the declaration point. Parameter/return types and predicate effects are checked, and implicit captures are reported as `E_BORROW`. Passing/nesting callable values, higher-order API argument contexts, implicit borrow captures, passing borrowed local `String` arguments, and `async` closures remain follow-up scope. In MIR debugger and native REPL reload comparisons, active callers executed the old closure body while new callers executed the new body. Existing `move` closure capture and call rules are preserved. [§2.9 Design](../02-syntax.md#29-closures-and-pipelines) · [Three-Engine, Type, and Effect Regressions](../../tests/prototype/test_cli.py)

The `E_SYNTAX` on `|i|` at **line 51, col 25** of §3.2 disappeared. On the full original block starting at line 34, the checker now reports `E_NAME` on `Volume::load` at **line 35, col 11**. External `Volume`, `RenderJob`, and `series` declarations and the higher-order argument context for `retain` remain. `E_MOVE` (line 37), `E_LIFETIME` (line 42), and `E_BORROW` (line 48) remain unobserved in the full block. In the standalone comparison keeping only verbatim lines 40–43 in place, `E_LIFETIME` continues to be reported at **line 42, col 5**. [Original §3.2](../03-safety.md#32-ownership-and-borrowing) · [Original Location Comparisons](../../tests/doc/test_compiler_examples.py)

Compared against `994a55c`, the design-grammar and type-checking verdict counts across the same 98 originals are unchanged: 57 normal passes, 3 matched expected diagnostics, 28 blocked, 3 mismatched expected diagnostics, and 7 deferred. Among the 31 blocked/mismatched items, originals whose first diagnostic is `E_SYNTAX` dropped from 25 to 21. In addition to §3.2, `Supervisor::new` in §3.10, `Association::connect` in §6.2, and the `Result` constraint in §7.3 surfaced as earlier diagnostics. General-closure diagnostics disappeared from §2.9 and `examples/radiology_gateway.sal`, while separate syntax such as expression-bodied `move` closures and pipelines remains blocked. Original expected diagnostics stand at 3 matched, 8 unobserved, 4 different code, and 6 deferred. The four frozen UI fail-and-fix pairs for units, coordinates, PHI, and ownership matched existing expectations. [Frozen UI Samples](../../tests/ui/p1a-baseline.json)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k closure
python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus -k p1a_ui_baseline
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Struct Associated Functions

Receiverless functions may be declared inside a §2.5 struct body and called as `Type::name(...)`. Function bodies, signatures, argument evaluation, and moves are checked through the same path as ordinary functions. Name resolution keys off the actual nominal struct declaration. Public types and public functions from linked modules may be called via module qualifiers, selective imports, or re-export aliases. Declaring a same-named type in a block also shadows the outer type's associated functions. Methods declaring a `self` receiver and general nominal shared borrows remain follow-up scope. [§2.5 Design](../02-syntax.md#25-structs-destructors-and-methods) · [CLI Comparisons](../../tests/prototype/test_cli.py)

In a reduced runnable example, ownership of a nominal `Volume` was transferred into `RenderJob::new(Volume)`. AST, MIR, and native all read the same ID and ran the original value's destructor once. A counterexample reading a field from the original name after transfer produces `E_MOVE`. Arguments of a different nominal type, private members/types, duplicate declarations, and invalid returns in uncalled functions were each rejected at their original locations. Associated-function references in `inspect` and aliased breakpoints in the native REPL resolved to the actual declaration. [CLI Comparisons](../../tests/prototype/test_cli.py)

Comparing grammar results, compiler diagnostic lists, and expected diagnostics across all 98 originals before and after `ef7d8f6` confirmed no differences. The full §2.5 block halts at `Vec<PresentationContext>` syntax on **line 140, col 14**. §3.2 still requires synthetic API declarations, explicit `Result<Volume>`, shared borrows of `&Series`, the `vol.dims()` observer, and diagnostic ordering. Immediately after implementing associated functions, the checker rejected explicit nominal success types like `Result<Volume>`. The full block's first diagnostic remains `E_NAME` on `Volume::load` at **line 35, col 11**, so `E_MOVE` (line 37), `E_LIFETIME` (line 42), and `E_BORROW` (line 48) in the full block were not promoted. [Original §3.2](../03-safety.md#32-ownership-and-borrowing)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k associated_func
python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus -k p1a_ui_baseline
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Explicit Nominal `Result` Success Types

Structs and enums may be specified as the success type of `Result<T>` using the default `Error`. The same type can be used in function and associated-function signatures, value bindings, and aggregate fields. Imports and re-export aliases pointing to the same declaration denote the same success type, while same-named declarations in different modules are kept distinct. Explicit nominal results interoperate with matching success values inferred via `Result<_>`. User-defined error types remain follow-up scope. [Concrete-Type and Existing Inference Regressions](../../tests/prototype/test_cli.py)

In a reduced example, `Volume::load` returns an actual `Result<Volume>`. When a caller returning a nominal enum result propagates a failure with `?`, we verified the common error value across all three engines. On the success path, the owned value moves and its destructor runs once. Calls exposing private success types, mismatched success values, use-after-move, direct/indirect layout cycles, printing protected values, and hidden destructor effects in predicates are all rejected. In MIR and native reloads, candidates switching to a different nominal success type with identically named fields were rejected; when only the body was edited, in-flight calls used the previously held value while new calls used the new value. In the AST REPL, a result containing a local type was destructured in the next cell, and a depth-limit diagnostic across linked files pointed to the actual use site. [Three-Engine and Reload Comparisons](../../tests/prototype/test_cli.py)

`Result<Conn>` and body omission from §2.4 were checked in a reduced signature supplying nominal `Conn`. Providing the same `Conn` to the full verbatim declaration on **line 119** halts at `Duration` on **line 119, col 50**. The first diagnostic of the full §2.4 block remains `constexpr` syntax. Immediately after implementing nominal `Result`, full §3.2 still emitted `E_NAME` on `Volume::load` at **line 35, col 11**, as connecting the real signature requires `&Series` borrows and a synthetic API context. Neither block was promoted to a matched diagnostic. [Original §2.4](../02-syntax.md#24-functions) · [Original §3.2](../03-safety.md#32-ownership-and-borrowing) · [Original Declaration Location Regressions](../../tests/doc/test_compiler_examples.py)

Before and after `c875997`, all 98 items kept the same design-grammar results, type-checking categories, and expected diagnostics. Only the wording of the user error-type diagnostic at **line 116, col 39** of §7.3 updated to match the supported scope, while `E_TYPE` remained unchanged. [Original §7.3](../07-regulatory.md#73-traceability) · [Frozen UI Samples](../../tests/ui/p1a-baseline.json)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k nominal_result -k inferred_result
python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus -k p1a_ui_baseline
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Shared Struct Borrows in Synchronous Functions

Synchronous parameters of functions and associated functions may write nominal shared struct types such as `&Series`. Callers pass `&` applied to a named owner, and received references may be forwarded by name to parameters of the same type. Ownership stays with the caller during reading. Moving, reassigning, or suspending across the owner in a subsequent argument is rejected. Copyable values from fields and arrays may be read, while extracting owned fields or returning, storing, or capturing references is disallowed. Extracting handles capable of mutating interior shared state and passing them to child tasks are also blocked. [§8.5 Primary Analysis](../08-roadmap.md#85-core-challenge-of-p1a-the-borrow-checker) · [CLI Regressions](../../tests/prototype/test_cli.py)

We passed the same reference to multiple slots for a `Series` imported via a re-export alias from another module, inspected nested fields, fixed arrays, and owned strings, received the nominal result of `Volume::load`, and verified identical output and single destructor execution across AST, MIR, and native. Mismatched nominal types, private fields, move/mutation during a live borrow, async parameters, and child-task forwarding were cross-checked via diagnostics. [Execution and Diagnostic Comparisons](../../tests/prototype/test_cli.py)

The §8.6 prelude supplies `series: Series` along with declarations for `Volume::load(series: &Series) -> Result<Volume>` and `RenderJob::new(volume: Volume) -> RenderJob`. Body omission is permitted in one explicitly designated prelude file during doc checking. Immediately after implementing shared parameters, checking advances past verbatim **lines 35–36** and emits `E_NAME` on `vol.dims()` at **line 37, col 5**. The `E_MOVE` marker on line 37 is recorded as a different code, while `E_LIFETIME` (line 42) and `E_BORROW` (line 48) remain unobserved. A comparison replacing only line 37 with a blank line observed `E_LIFETIME` at **line 42, col 5**. Shared receivers for `.dims()`, borrowed iteration/mutation of `series.instances`, and `retain` remain follow-up scope. [Synthetic Signatures](../../tests/doc/prelude/med/doc_ownership.sal) · [Original §3.2](../03-safety.md#32-ownership-and-borrowing) · [Original and Counterpart Tests](../../tests/doc/test_compiler_examples.py)

Before and after `9322f43`, all 98 originals passed the design grammar. Compiler tallies are 57 normal passes, 3 matched expected diagnostics, 27 blocked, 4 mismatched expected diagnostics, and 7 deferred. Expected diagnostics stand at 3 matched, 7 unobserved, 5 different code, and 6 deferred. Six originals besides §3.2 parsed shared nominal types and either moved past prior `&` diagnostics or updated their messages. Originals still hitting a first syntax diagnostic are blocked by separate constructs such as dereferencing, generics, optional types, and struct updates. The four frozen UI fail-and-fix pairs matched existing expectations. [Frozen UI Samples](../../tests/ui/p1a-baseline.json)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k shared_structure_parameters
python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus -k p1a_ui_baseline
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Shared-Receiver Methods and Move Checking of Preceding Statements

Synchronous `fn name(&self, ...)` on a struct is selected from the receiver's actual nominal type. It applies the same argument, return, visibility, and effect checks as ordinary functions, and methods may also be invoked inside functions taking a shared reference. The receiver is evaluated first and ownership remains with the caller until the call completes; attempting to move or mutate that owner while evaluating later arguments is rejected. `&mut self`, value receivers, and async shared methods remain follow-up scope. Across AST, MIR, and native, we cross-checked actual values and destruction orders for field, array-element, and temporary receivers. The editor navigates method bodies to the declaring type, and reload permits body replacement while rejecting changes that turn a method into a receiverless associated function. [§2.5 Design](../02-syntax.md#25-structs-destructors-and-methods) · [CLI Comparisons](../../tests/prototype/test_cli.py)

When checking a function body encounters a diagnostic in a later statement, only the prefix of completely type-checked statements preceding it is fed to the existing move analysis. If an earlier statement has a move error, it is reported first, followed by later diagnostics if the diagnostic limit allows. Partially checked statements and contract move judgments do not use this path. [Diagnostic Order and Limit Comparisons](../../tests/prototype/test_cli.py)

We added a synthetic `Volume.dims(&self)` signature returning 3-axis integer dimensions to the §3.2 doc prelude. Across the **entire original**, we observed `E_MOVE` on `vol` at **line 37, col 1** and `E_LIFETIME` on `&s` at **line 42, col 5**. `E_BORROW` on line 48 (mutating `series.instances` while iterating) remains unobserved, so the overall block verdict is blocked. A copy blanking only line 37 reproduces the lifetime diagnostic on line 42 independently. [Original §3.2](../03-safety.md#32-ownership-and-borrowing) · [Synthetic Signatures](../../tests/doc/prelude/med/doc_ownership.sal) · [Original Comparison Regressions](../../tests/doc/test_compiler_examples.py)

Before and after `1850196`, all 98 originals passed the design grammar. §3.2 is the only original whose compiler diagnostics changed. Current tallies are 57 normal passes, 3 matched expected diagnostics, 28 blocked, 3 mismatched, and 7 deferred. Diagnostic markers stand at 5 matched, 6 unobserved, 4 different code, and 6 deferred. The four frozen UI pairs were verified. [Frozen UI Samples](../../tests/ui/p1a-baseline.json)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k shared_method -k complete_prefix
python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus -k p1a_ui_baseline
python3 -IB -m unittest discover -s tests/doc
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Owned Collection `Vec<T>`

`Vec::<T>::new()` constructs an empty variable-length collection. `push(value)` appends one element to a `var` collection or its field. `len()` preserves ownership and returns the current length as `i32`. Non-copy elements are moved into the collection after evaluation and capacity allocation succeed. When a collection is dropped, elements are destroyed once each in reverse insertion order. Across AST, MIR, and native, we cross-checked empty length, imported nominal types, field length on shared parameters, use-after-move after push, and drop order when a subsequent element evaluation fails. Fixed-array length and indexing semantics remain unchanged. [Three-Engine and Diagnostic Regressions](../../tests/prototype/test_cli.py)

Prototype scope here covers supported scalars, owned `String`, and module-declared struct/enum elements. Shared-reference elements, nested `Vec`, and recursive layouts through `Vec` are not yet supported. These results provide ownership and execution evidence for general programs. Safety-class dynamic allocation restrictions, shared iteration, `remove`, and `retain` remain follow-up scope. [Allocation Rules](../07-regulatory.md)

The synthetic `Series` for §3.2 was given a `Vec<Instance>` field. The **entire original** emits the same two diagnostics as before: `E_MOVE` at line 37, col 1 and `E_LIFETIME` at line 42, col 5. A copy blanking only those first two defects emits `E_BORROW` on `&series.instances` at line 46, col 13: because shared struct references can currently only be passed to synchronous calls, this diagnostic fires before shared iteration begins. The target mutation conflict on line 48 remains unobserved. [Original §3.2](../03-safety.md#32-ownership-and-borrowing) · [Synthetic Collection Declaration](../../tests/doc/prelude/med/doc_ownership.sal) · [Original Comparison](../../tests/doc/test_compiler_examples.py)

Before and after `473938b`, all 98 originals passed the design grammar. §2.5 now halts at the mutable receiver on line 146 instead of `Vec` type syntax, and §2.10 drops the `Vec` syntax diagnostic on line 282 while retaining `for await` on line 292. Two `Vec` type syntax diagnostics disappeared from `examples/radiology_gateway.sal`. Other diagnostics, overall verdicts, and marker tallies are unchanged. [Frozen UI Samples](../../tests/ui/p1a-baseline.json)

## Shared `Vec` Iteration

`for value in &values` evaluates a named `Vec` or its field once and iterates from front to back. Scalars are copied; owned structs and enum payloads are borrowed without moving; `String` elements are read as `&str` bound to the loop body. Mutating the same collection, moving its owner, or suspending while holding the borrow produces `E_BORROW`. Collections in disjoint fields may be mutated. `break`, `continue`, `return`, empty collections, post-loop appends, and reverse-order element destruction were verified across AST, MIR, and native. [Regression Tests](../../tests/prototype/test_cli.py) · [Guide Example](../guide/safety.md#owned-collection-vec)

The entire original §3.2 emits the same `E_MOVE` (line 37, col 1) and `E_LIFETIME` (line 42, col 5) as before. In the copy blanking those two defects, checking passes shared iteration on line 46 and the observer call on line 47, then observes `E_NAME` on missing `remove` at **line 48, col 26**. The target `E_BORROW` will be checked once `remove` is implemented. [Original Comparison](../../tests/doc/test_compiler_examples.py)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k vector
python3 -IB tests/doc/test_compiler_examples.py
python3 -IB tests/doc/test_guide_examples.py
```

## Removing `Vec` Elements

`remove(index)` checks a 0-based `i32` index on a mutable collection. If in bounds, it moves the element out to the caller and preserves the order of the remaining elements; if out of bounds, it panics before mutating the collection. Across AST, MIR, and native, we cross-checked removing a middle element, ownership of nominal elements and `String`, bounds failures, and cleanup order when a subsequent argument panics. [Regression Tests](../../tests/prototype/test_cli.py) · [Guide Example](../guide/safety.md#owned-collection-vec)

The copy of §3.2 blanking only the first two defects now emits `E_BORROW` on `instances` at **line 48, col 16**, reporting that the receiver collection is borrowed by the immediately enclosing loop. The entire original still halts at the check error inside local function `tag_label` and reports **`E_MOVE` at line 37, col 1 and `E_LIFETIME` at line 42, col 5**, so the full-original verdict and tallies remain unchanged. `retain` on line 51 is follow-up scope. [Original](../03-safety.md#32-ownership-and-borrowing) · [Original Comparison Tests](../../tests/doc/test_compiler_examples.py)

## Diagnostic Recovery in Local Function Bodies

When `check --max-errors N` has remaining diagnostic budget, it preserves body errors of a local function whose signature and default expressions succeeded and continues checking subsequent statements. Move errors from the local body and outer scope are reported in source order. Checking does not continue past signature, default-expression, or return-type-inference diagnostics, and analyses required for execution or builds still stop at the first diagnostic. [Limit, Nesting, and Execution Regressions](../../tests/prototype/test_cli.py)

Across the **entire original** §3.2 wired to its doc prelude, we observed **`E_MOVE` at line 37, col 1**, **`E_LIFETIME` at line 42, col 5**, and **`E_BORROW` at line 48, col 16** in order. All three expected markers match their original locations one-to-one, classifying the block as a matched expected diagnostic. A copy blanking only those three defects emits `E_TYPE` on the closure argument at **line 51, col 25**; replacing only the argument with an integer emits `E_NAME` on `retain` at **line 51, col 18**, confirming that the method and callback argument remain follow-up scope. [Original](../03-safety.md#32-ownership-and-borrowing) · [Original Comparison Tests](../../tests/doc/test_compiler_examples.py)

Type-audit results across the 98 design originals stand at 57 normal passes, 4 matched expected diagnostics, 27 blocked, 3 mismatched expected diagnostics, and 7 deferred. Of the 21 diagnostic markers, 6 matched, 5 are unobserved, 4 produced a different code, and 6 are deferred. All 129 items including the user guide passed the design grammar, with compiler tallies of 82 normal passes, 10 matched expected diagnostics, 27 blocked, 3 mismatched expected diagnostics, and 7 deferred.

```sh
make -C compiler/prototype
python3 -IB tests/doc/test_compiler_examples.py
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Conditional `Vec` Retention

`retain(|value| …)` passes each element of a mutable collection in front-to-back order once to a synchronous non-capturing closure. Scalars are copied and owned values are borrowed. Elements yielding `true` remain in order while those yielding `false` are destroyed immediately. Compaction moves each retained element once into the gap, taking time linear in element count. Even if the closure or a destructor panics, already-removed elements are never double-freed, and an enclosing struct's destructor observes the remaining unchecked elements with accurate length and order. Verified across AST, MIR, native, and the REPL calling loaded functions. [Execution Regressions](../../tests/prototype/test_cli.py) · [User Example](../guide/safety.md#owned-collection-vec)

The §3.2 doc-checking prelude takes `initial_series: Series` and declares `var series = initial_series;` in the synthetic header. Full checking preserving the original block and locations continues to match **`E_MOVE` at line 37, col 1**, **`E_LIFETIME` at line 42, col 5**, and **`E_BORROW` at line 48, col 16**. In the copy blanking those three defects, **line 51 (`series.instances.retain(|i| !i.is_duplicate());`)** passed type checking. Supplying an immutable `series: Series` parameter to the same copy emits `E_TYPE` at **line 51, col 8** requiring a mutable owner. Audit verdicts across the 98 originals and 31 guide items are unchanged. [Original](../03-safety.md#32-ownership-and-borrowing) · [Synthetic Header](../../tests/doc/prelude/sections.json) · [Original Comparison Tests](../../tests/doc/test_compiler_examples.py)

## Exclusive Receivers on Synchronous Methods

`&mut self` accepts a `var` or its field as receiver. From receiver evaluation until call completion, reads, moves, and mutations of overlapping fields are checked. Inside the method, disjoint fields may be exclusively borrowed or re-borrowed as shared. Mutations overlapping a shared borrow and `.await` in arguments produce `E_BORROW`. Replacing a receiver field installs the new value before destroying the previous owned value, so even during panic unwinding an enclosing destructor reads the new field. Reloading between shared and exclusive receivers is rejected as an interface change. General `&mut` struct references, indexed mutable receivers, value receivers, and async receivers remain follow-up scope. [Execution, Contract, and Reload Regressions](../../tests/prototype/test_cli.py)

Placing verbatim **line 146** (`echo(&mut self)`) of §2.5 inside a minimal `Association` passes signature checking. The full original halts with `E_SYNTAX` at the value receiver `close(self)` on **line 148, col 20**. Blanking only line 148 emits `E_TYPE` on `TlsStream` at **line 139, col 11**, without checking subsequent medical-protocol types and APIs. Original §3.4 is a standalone function with a receiver, so it emits `E_SYNTAX` at **line 82, col 13**. Placing the verbatim method inside a synthetic struct with `rate: f64[mL/h]` emits `E_TYPE` on the user-defined `PumpError` result type at **line 82, col 41**; reaching `MAX_RATE` and the contracts requires additional context. All 129 items passed the design grammar, and compiler tallies match the previous revision. [Original §2.5](../02-syntax.md#25-structs-destructors-and-methods) · [Original §3.4](../03-safety.md#34-contracts) · [Original Comparison Tests](../../tests/doc/test_compiler_examples.py)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k mutable_receiver -k shared_method_reload
python3 -IB tests/doc/test_compiler_examples.py
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Value Receivers on Synchronous and Async Methods

`self` is the first owned parameter. Calls move the receiver (from a name, temporary, or field) before evaluating other arguments. Reusing the receiver in later arguments, moving a borrowed value, or moving an owned field out of an enclosing struct with a destructor is rejected. A method may return `self` to transfer ownership back. Normal destruction rules apply to value receivers; destructor-skipping `into_parts` decomposition from §2.5 is out of scope.

Async value receivers are directly `.await`ed. We triggered timeouts both inside the call body and while awaiting later arguments, confirming the moved receiver was destroyed once in both cases. Early returns and panics in later arguments, as well as panics in the method body after awaiting, were cross-checked across AST, MIR, and native. The AST REPL runs both sync and async methods; the native REPL (which accepts sync modules) runs sync methods. The editor displays value receivers as `self` and links calls to method definitions. Changing a shared receiver to a value receiver is rejected on reload. Async borrowed receivers and passing owned values into separate child tasks remain follow-up scope. [Execution, Editor, and Reload Regressions](../../tests/prototype/test_cli.py)

Placing verbatim **line 146** (`echo(&mut self)`) and **line 148** (`async fn close(self) -> Result<void>`) of §2.5 inside a minimal `Association` with doc body omissions enabled passes signature checking. The full original halts with `E_TYPE` at **line 139, col 11** due to unsupported `TlsStream`, so actual TLS connections and A-RELEASE round-trip types/behavior were not observed here. [Original §2.5](../02-syntax.md#25-structs-destructors-and-methods) · [Original Comparison Tests](../../tests/doc/test_compiler_examples.py)

All 98 design originals and 31 user-guide items passed the design grammar. Design-original compiler tallies stand at 57 normal passes, 4 matched expected diagnostics, 27 blocked, 3 mismatched expected diagnostics, and 7 deferred. First-diagnostic `E_SYNTAX` among blocked/mismatched items dropped from 21 to 20. The 21 original diagnostic markers stand at 6 matched, 5 unobserved, 4 different code, and 6 deferred.

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k owned_receiver -k shared_method_reload
python3 -IB tests/doc/test_compiler_examples.py
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Directly Awaited Async Shared Receivers

Async `&self` methods from §8.5 are invoked in the form `value.read().await`. Ownership stays with the caller; the receiver is borrowed first and remaining arguments are evaluated afterward. Even while directly awaiting in a later argument, moving or mutating the same place or overlapping fields is disallowed. Disjoint fields may be read or mutated, and the shared receiver inside the method body may be re-borrowed to other shared methods. General async struct shared parameters, `&mut self`, and futures sent to separate tasks or stored remain follow-up scope. [§8.5 Rules](../08-roadmap.md#85-core-challenge-of-p1a-the-borrow-checker)

Across AST, MIR, and native, we cross-checked named, field, and temporary receivers. Triggering timeouts while awaiting either a later argument or the method body confirmed caller ownership remained intact. Early returns/panics in arguments and post-await panics in method bodies produced matching caller/callee destruction orders. Using `.await` in predicates or contracts emits a static diagnostic. Owners persist across cells in the AST REPL; the native REPL accepts sync modules. The debugger rejects reloads that change receiver kind or replace the body of a live async call, while body updates after the call returns take effect on subsequent calls. [Execution and Reload Regressions](../../tests/prototype/test_cli.py)

The full original of the §5.2 MLLP server is blocked at the external module alias `E_MODULE_UNSUPPORTED` on **line 127, col 27** and `async move` expression `E_SYNTAX` on **line 138, col 13**. Preserving only verbatim **line 141** (`fhir.upsert(adt_to_patient(&adt)?).await?;`) at the same line number with synthetic nominal patient and client types passes type checking. This minimal context verifies the synchronous `adt_to_patient` shared argument and async method call form of §5.2. Removing only `.await` emits `E_TYPE` on `upsert` at **line 141, col 30**. The original's `Arc`, TLS, MLLP, and FHIR implementations are outside the scope of this check. [Original §5.2](../05-network-hl7.md#mllp-server-and-automatic-ack) · [Original Comparison Tests](../../tests/doc/test_compiler_examples.py)

All 98 design originals and 31 user-guide items passed the design grammar. Design-original compiler tallies stand at 57 normal passes, 4 matched expected diagnostics, 27 blocked, 3 mismatched expected diagnostics, and 7 deferred, with 20 first-diagnostic `E_SYNTAX` items among blocked/mismatched originals.

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k async_shared_receiver
python3 -IB tests/doc/test_compiler_examples.py
python3 -IB tests/doc/test_guide_examples.py
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Nominal Error Types in `Result`

In `Result<T, E>`, `E` is a declared struct or enum, and `T` is a scalar (such as a quantity), a storable aggregate, or `void`. Aliases pointing to the same declaration denote the same type, while same-named declarations in different modules or blocks are distinct. `Result<T>` and `Result<_>` use the built-in `Error`; a same-named user error is selected via normal name resolution in an explicit `Result<T, Error>`. Existing `u8::try_from` conversions and call-site tracking using the default error type remain unchanged.

`Result::Ok` and `Result::Err` check their payloads against the expected type, and `match` can destructure error variants. `?` moves the original error even when the success type differs, and rejects mismatched error types at check time. Private types, layout cycles, protected fields, and destructor effects are checked for both variants. Across AST, MIR, and native, we cross-checked same-type returns and failures reconstructed into a different success type. If a postcondition panics, both the held error and local values are destroyed once each. The AST REPL preserves owned results across cells and keeps nominal success/error types and coordinate markers declared at identical line/col positions in different cells distinct. In the native REPL, results can be destructured within a single cell, while cross-cell storage remains limited to existing copy types. [Execution, Destructuring, and REPL Regressions](../../tests/prototype/test_cli.py)

- **§2.8** · The optional type in original `Result<String?>` emits `E_SYNTAX` at **line 219, col 46**. This block combines DB signatures, optional types/chaining, and `??`. Unqualified `Ok(…)`/`Err(…)` notation is also separate follow-up syntax; this implementation handles the same error values via `Result::Ok`/`Result::Err`. [Original §2.8](../02-syntax.md#28-errors-and-optionals)
- **§3.4** · The full original emits `E_SYNTAX` at **line 82, col 13** where a standalone function has a receiver. Placing the verbatim code inside a synthetic `Pump` emits `E_TYPE` at **line 82, col 41** for missing `PumpError`. Adding a synthetic error enum lets the verbatim signature pass and advances contract checking of the full method to `E_NAME` on `MAX_RATE` at **line 84, col 23**. [Original §3.4](../03-safety.md#34-contracts)
- **§7.3** · The full original emits `E_TYPE` at **line 116, col 39** for missing `RateError`. Defining a synthetic enum with the two variants named in the original lets the verbatim `Result<f64[mL/h], RateError>` signature pass. The next diagnostic in the full block is `E_TYPE` on the closure passed to `map_or` at **line 117, col 32**. Raising the diagnostic limit shows unqualified `Err` at **line 132, col 40** (`E_NAME`) and `f64::NAN` at **line 139, col 23** (`E_SYNTAX`). [Original §7.3](../07-regulatory.md#73-traceability) · [Three-Original Comparison Tests](../../tests/doc/test_compiler_examples.py)

All 129 items passed the design grammar. Compiler results across the 98 originals stand at 57 normal passes, 4 matched expected diagnostics, 27 blocked, 3 mismatched expected diagnostics, and 7 deferred, with 20 first-diagnostic `E_SYNTAX` items among blocked/mismatched originals.

When a native REPL default-argument reload regression received the trailing stderr newline in a separate read, it reported leftover bytes after exit. We updated the test's diagnostic reader to wait until the end of the matched line, verified with simulated reads splitting code prefix, body, and newline as well as multiline output, and confirmed the default-argument regression checks both the full diagnostic and empty stderr after exit. [REPL Regressions](../../tests/prototype/test_cli.py)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k custom_result -k nominal_result -k inferred_result
python3 -IB tests/doc/test_compiler_examples.py
python3 -IB tests/doc/test_guide_examples.py
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Unqualified `Result` Constructors

In return expressions, annotated bindings, function arguments and default arguments, struct fields, and array elements whose expected type is `Result`, values can be constructed with `Ok(…)` and `Err(…)`. Existing functions, local functions, closures, and selective imports resolve first; even if their arguments or types do not match, diagnostics target that existing declaration rather than falling back to constructors. When one branch of `Result<_>` returns a concrete `Result`, its success type propagates to constructor branches. We also cross-checked shadowing in branches and cases where `Result` is a module qualifier or a type with associated functions. A standalone constructor without an expected type, or requiring success-type inference from `Err` alone, produces `E_TYPE`. [Name-Resolution, Inference, and Three-Engine Regressions](../../tests/prototype/test_cli.py)

At this stage, `Result<void, E>` was constructed with zero-argument `Ok()`. The unit value expression `()` and unqualified patterns are addressed in the next stage. Supported REPL types execute under both notations, and the editor shows the result type for built-in constructors and the declaration location for normal calls. [Design EBNF](../../spec/grammar.ebnf) · [REPL and Editor Regressions](../../tests/prototype/test_cli.py)

- **§2.8** · Continues to emit `E_SYNTAX` on `String?` at **line 219, col 46**. This block also needs optional chaining, `??`, and DB context. [Original §2.8](../02-syntax.md#28-errors-and-optionals)
- **§7.3** · In a reduced context with a synthetic error enum and range conditions, we verified `return Err(…)` on **lines 121 and 124** and `Ok(r)` on **line 126** with verbatim text and locations. The full original halts on undeclared `RateError` at **line 116, col 39**; supplying the error declaration moves the diagnostic to `E_TYPE` on the `map_or` closure argument at **line 117, col 32**. With a raised diagnostic limit, `Err` at **line 132, col 40** emits `E_TYPE` requiring an expected `Result` type (adding `Result` equality to comparison operators is separate work), and `f64::NAN` at **line 139, col 23** remains `E_SYNTAX`. [Original §7.3](../07-regulatory.md#73-traceability) · [Original Comparison Tests](../../tests/doc/test_compiler_examples.py)

All 129 items passed the design grammar, and compiler verdicts and diagnostic-marker tallies across the 98 originals match the preceding entry.

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k bare_result_constructors -k inferred_result
python3 -IB tests/doc/test_compiler_examples.py
python3 -IB tests/doc/test_guide_examples.py
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## `Result` Patterns and Unit Success

`Ok(value)` and `Err(error)` patterns follow the scrutinee's actual `Result` type in `match`, `if let`, `while let`, and `let … else`. Nested patterns and guards use the existing variant-checking and ownership rules. Precedence for function or closure names `Ok` and `Err` applies in expression position. Unparenthesized `Ok` and `Err` bind values as ordinary identifiers wherever identifier bindings are permitted. Other enums use `Type::Variant`.

For `Result<void, E>`, `Ok(())` and `Ok()` construct and destructure the same success value. Existing `Result::Ok` unit patterns and qualified constructors remain usable. `()` is a `void` expression, and no payload is stored in the success variant. Using a unit pattern on a valued success or error payload emits `E_TYPE` at `()`. Across AST, MIR, and native, we cross-checked destructuring paths that destroy an owned error once each. Single-cell execution and reformatting in both the AST and native REPLs were also verified. The editor displays token spans and variant names for built-in pattern names. [Execution, REPL, and Editor Regressions](../../tests/prototype/test_cli.py)

- **Radiology Gateway** · In a comparison using synthetic `Result` scrutinees, we verified `Err(e)` at **line 181, col 16** and **line 367, col 16**, `Ok(d)` at **line 216, col 17**, and `Err(_)` at **line 221, col 17** at their original locations. **Line 197** preserved the entire success branch. The `Ok(())` returns at **line 254, col 80** and **line 383, col 72** preserved the original `let … else` patterns and columns using a synthetic `Claim` scrutinee. [Original](../../examples/radiology_gateway.sal)
- **Alert Function** · We checked verbatim **lines 434–439** with synthetic `alert` and `diag` modules. When `alert::raise` returns `Result<void, Issue>`, checking passes; changing the success type in the synthetic module to `i32` emits the unit-payload diagnostic at original **line 436, col 12**. [Original](../../examples/radiology_gateway.sal) · [Comparison Tests](../../tests/doc/test_compiler_examples.py)

Of the 26 diagnostics in the full radiology gateway original, five `E_SYNTAX` diagnostics disappeared: **line 197, col 32**, **line 216, col 17**, **line 254, col 84**, **line 383, col 76**, and **line 436, col 9**. The first diagnostic of the original remains `E_SYNTAX` on `#![safety_class(B)]` at **line 29, col 1**. Full-program context—including async iteration and closures, async functions taking general borrows, and medical libraries—remains, and the expected `E_BORROW` diagnostics on lines 106 and 151 do not yet match.

All 129 items passed the design grammar. Compiler results across the 98 originals stand at 57 normal passes, 4 matched expected diagnostics, 27 blocked, 3 mismatched expected diagnostics, and 7 deferred. The 31 guide items stand at 25 normal passes and 6 matched expected diagnostics.

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k bare_result_constructors -k result_patterns
python3 -IB tests/doc/test_compiler_examples.py
python3 -IB tests/doc/test_guide_examples.py
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Optional Types and Optional Patterns

`Option<T>` and `T?` denote the same built-in enum type, and `T??` and `Option<Option<T>>` denote the same nesting. `Some(payload)` takes its payload type from context or infers it from the value. `None` is constructed in contexts providing an expected type (returns, arguments, annotations). Same-named local bindings, functions, and imported functions follow normal precedence in expressions. In patterns, built-in variants are selected when the resolved scrutinee is `Option`; in positions allowing ordinary bindings, `None` continues to bind a variable name for other types.

Optionals can hold numbers, units, arrays, owned `String`, nominal structs, enums, and so on. Passing an owned value to `Some` moves it, and only the active payload is released. `void` and borrows follow payload restrictions. Nested `Result<String?>` distinguishes `Err` from both `Ok` cases. Postfix `?` on expressions continues to propagate only `Result`. `x as T?` parses as propagation after a cast, while nested types inside angle brackets are written `Option<T?>`. Existing `Vec` element-type constraints and native REPL cross-cell storage constraints remain unchanged. [Three-Engine and REPL Regressions](../../tests/prototype/test_cli.py)

- **§2.6** · The original emits `E_SYNTAX` at dereferencing (**line 185, col 48**) and the `Map` generic borrow (**line 192, col 25**). With synthetic `Lookup` and `Order`, we checked verbatim `Order?` on **line 192** and `let Some(order) … return None` / `Some(order.clone())` on **lines 193–194**. [Original](../02-syntax.md#26-enums-and-pattern-matching)
- **§2.8** · The `E_SYNTAX` on `Result<String?>` at **line 219, col 46** disappeared. Using a synthetic parameter in place of DB context, we checked the return type at the same column along with `Ok(None)` and `Ok(Some(String …))`. Restoring only the original `&PatientId` parameter emits `E_TYPE` at **line 219, col 18**. Checking the original **line 221** chain on a synthetic `Patient?` emits `E_TYPE` at **col 9** stating that `?` requires a `Result` operand. The first diagnostic of the full original is now `E_SYNTAX` on `??` at **line 224, col 31**; `??` coalescing and `?.` optional chaining require separate implementation. [Original](../02-syntax.md#28-errors-and-optionals) · [Original Location Comparisons](../../tests/doc/test_compiler_examples.py)
- **Radiology Gateway** · Seven `Some` pattern syntax diagnostics disappeared from the original at **299:12**, **309:9**, **313:9**, **316:9**, **321:9**, **336:13**, and **339:13**. Total diagnostics dropped from 21 to 14, with the first diagnostic still at the file safety-class attribute on **line 29, col 1**. [Original](../../examples/radiology_gateway.sal)

All 129 items passed the design grammar, and compiler verdicts across the 98 originals and 31 guide items match the preceding entry.

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k test_option_
python3 -IB tests/doc/test_compiler_examples.py
python3 -IB tests/doc/test_guide_examples.py
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Null-Coalescing Operator for Optional Values

`Option<T> ?? T` produces `T`. The left-hand side is evaluated once: if `Some`, the payload is extracted; if `None`, the right-hand side is evaluated once. Owned payloads are moved out rather than left behind to be double-freed. Returns and panics on the right-hand side apply only when the right-hand side is evaluated. Right-hand literals adopt the payload type, emitting existing unit diagnostics on unit mismatch. A standalone `None` on the left obtains its payload type from an outer expected type or from the right-hand side. [Evaluation Order, Type, and Drop Regressions](../../tests/prototype/test_cli.py)

Coalescing is right-associative, binding tighter than comparisons and looser than arithmetic. `T??` and `T? ?` denote nested optional types in type position. In expressions, postfix `?` binds first in `expr? ?? fallback`, and the formatter preserves the separating space in consecutive propagation `expr? ?`. The bitwise operator precedence tiers of the full design grammar remain separate scope in this prototype. [Associativity and Precedence](../../spec/grammar.ebnf) · [Formatter and REPL Regressions](../../tests/prototype/test_cli.py)

The coalescing syntax error at **line 224, col 31** disappeared from the full original of §2.8. The first diagnostic is now `E_TYPE` on the `&PatientId` parameter at **line 219, col 18**. Checking **all of line 224** with a synthetic `Id` and `ward_name` returning `Result<String?>` emits `E_TYPE` on `.into()` at **col 37**, since `.into()` currently only supports integer widening to `i64`; replacing the fallback with `String::from("미배정")` <!-- doccheck-allow: hangul --> passes. Optional chaining on **line 221** remains follow-up scope. [Original §2.8](../02-syntax.md#28-errors-and-optionals) · [Original Location Comparisons](../../tests/doc/test_compiler_examples.py)

All 129 items passed the design grammar, and compiler verdicts across the 98 originals and 31 guide items match the preceding entry.

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k test_coalesce_
python3 -IB tests/doc/test_compiler_examples.py
python3 -IB tests/doc/test_guide_examples.py
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Optional Chaining and Equality

The `Option` receiver of `?.` is evaluated once. On `None`, consecutive postfix operations and their argument expressions are skipped. On `Some`, evaluation continues on the payload and wraps the result. An intermediate `None` within the same chain also skips the remaining path. Parenthesizing breaks a chain into an independent expression. If a plain final access returns `Option<T>`, that value is preserved inside the outer chain's `Some`. On a `Result` receiver, `Err` propagates out of the function while `Ok` continues postfix operations on the payload. `T?` in types and standalone `?` in expressions retain their existing rules. `Option` chains require storable values. [Three-Engine Regressions for Indexing, Argument Evaluation, and Owned Cleanup](../../tests/prototype/test_cli.py)

`==` and `!=` on `Option` observe both values. When tags differ, payloads are not read. Two `Some` values compare their comparable payloads of the same type. While evaluating the right-hand side, the value referenced by the left-hand operand cannot be moved or mutated. [Equality and Borrow Regressions](../../tests/prototype/test_cli.py)

- **§2.8** · The full original's first diagnostic remains `E_TYPE` on the `&PatientId` parameter at **line 219, col 18**. Checking the entire **line 221** chain with a synthetic `Patient?`: when `Ward.name` is an actual owned `String`, `.clone()` at **line 221, col 32** emits `E_MOVE`; keeping the same line verbatim with a synthetic `Label.clone() -> String` passes. The string `.into()` restriction on **line 224** also remains. [Original](../02-syntax.md#28-errors-and-optionals) · [Original Location Comparisons](../../tests/doc/test_compiler_examples.py)
- **HZ-P0-13** · **Line 18, col 22** of the previous file moved the outer `packet` inside an assertion, emitting `E_MOVE`. In the registered file, only that `read` call was hoisted to a local binding before the assertion, preserving the **line 12** chain, both branch inputs, the in-index assertion, and expected values unchanged. Executing the updated file across AST, MIR, and native passed both the assertion that indexing is skipped on `None` and the assertion yielding `7` on `Some`. [Executable File](../../tests/run/p0-optional-chain.sal) · [Hazard Control HZ-P0-13](../../spec/p0-hazards.md)

All 129 items passed the design grammar. Baseline checks stand at 43/43, hazard source syntax at 6/6, and 8 of the 23 hazard controls now pass linked to runnable cases.

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k test_optional_chain_ -k test_option_equality
python3 -IB tests/doc/test_compiler_examples.py
python3 -IB tools/verify.py --hazard HZ-P0-13 --json
python3 -IB tools/verify.py --json
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Owned String Cloning and Conversion

`String.clone()` performs a shared read of its receiver to produce an independently owned value; the original name, struct field, or array element remains usable afterward. `.into()` on `str` and `&str` performs the same conversion as `String::from` wherever the expected type is owned `String`, without attaching the original borrow lifetime to the result. The native runtime stores immutable text via reference counting and manages cloned and original owned slots separately, so clones remain usable after the original is reassigned or goes out of scope. Assignment and owned function arguments follow existing move rules. [Three-Engine and REPL Regressions](../../tests/prototype/test_cli.py)

We placed verbatim **line 221** (chain) and **line 224** (fallback) of §2.8 with original text and line numbers into the same synthetic module, with `Ward.name` as owned `String` and lookup taking a synthetic `Id`. Outer `None` and intermediate `None` printed `미배정`, <!-- doccheck-allow: hangul --> the present case printed `ward`, and the error path propagated the error without evaluating the fallback—identically across all three engines. The full original's first diagnostic remains `E_TYPE` on `&PatientId` at **line 219, col 18**; built-in protected-type borrows and the actual lookup library are not part of this reduced execution setup. [Original §2.8](../02-syntax.md#28-errors-and-optionals) · [Original Location and Execution Comparisons](../../tests/doc/test_compiler_examples.py)

All 129 items passed the design grammar, and compiler verdicts across the 98 originals and 31 guide items match the preceding entry.

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k test_owned_string_clone -k test_str_into_owned -k test_string_clone_and_into
python3 -IB tests/doc/test_compiler_examples.py -k original_optional
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Shared Arguments for Protected Patient Identifiers

`&PatientId` on a synchronous function is a shared argument for the built-in protected value. A named `PatientId` owner or its field is borrowed via `&id` or `&record.id`, and an existing shared `id` parameter may be forwarded directly to another shared parameter. Borrowed values cannot be passed as plain value arguments, returned, stored, or captured. While evaluating remaining arguments after forming a borrow argument, that place cannot be mutated or suspended across. Printing or interpolating a value-typed `PatientId` still emits `E_PHI`, while using a shared argument as a value in such expressions emits `E_BORROW`. Cross-module calls, named arguments, field borrows, and forwarding of the actual protected type were checked and lowered to MIR and native. The prototype does not expose a public constructor for `PatientId`. [Argument, Borrow, and PHI Comparisons](../../tests/prototype/test_cli.py)

For execution parity of optional chaining and defaults, we passed a synthetic lookup `Result<Patient?>` directly and compared all four outcomes (outer `None`, intermediate `None`, present value, and error) across all three engines. [Lookup Result Execution Comparisons](../../tests/prototype/test_cli.py)

We connected the [registered context](../../tests/doc/prelude/sections.json) to all of **lines 219–224** of §2.8. The doc wrapper takes `id: PatientId`, and the doc-only `med.db` provides field types for `Patient`, `Admission`, and `Ward` along with the signature `find_patient(id: &PatientId) -> Result<Patient?>` (its omitted body is used only for doc checking). Preserving the original snippet byte-for-byte, **all of lines 219–224 passed without diagnostics**. Removing the context emits `E_NAME` on `db::find_patient` at **line 220, col 13**; keeping the signature while omitting `id` from the wrapper emits `E_NAME` on `id` at **line 224**. [Original](../02-syntax.md#28-errors-and-optionals) · [Doc Lookup Signature](../../tests/doc/prelude/med/db.sal) · [Original Location Comparisons](../../tests/doc/test_compiler_examples.py)

Among the 98 originals, §2.8 moved from blocked to normal pass. Tallies now stand at 58 normal passes, 4 matched expected diagnostics, 26 blocked, 3 mismatched expected diagnostics, and 7 deferred. First-diagnostic `E_SYNTAX` among the 29 blocked/mismatched items is 19, occurring at the same original locations as at `4fefa1d`. Diagnostics and verdicts for all other originals match the preceding revision, and the design grammar passes 129/129 including the 31 guide items.

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k test_patient_id_shared_arguments -k test_optional_lookup_result
python3 -IB tests/doc/test_compiler_examples.py -k original_optional
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
python3 -IB tools/verify.py --hazard HZ-P0-13 --json
```

## Borrow Captures in Async Handlers

General `async |…|` and `async ||` expressions and block bodies are now parsed. Captures that actually require borrowing an outer local emit `E_BORROW` at the closure's `async` keyword. Capture analysis detects already-borrowed values, explicit shared borrows, and calls with shared or exclusive receivers. When a parameter, local declaration, pattern, or task-scope binder shadows the same name, it is not treated as an outer capture. Supported execution paths are local binding and immediate invocation of non-capturing closures: the call result is awaited at the call site, and omitted parameter types on immediate invocations are determined by the actual arguments. Identical results were verified across AST, MIR, and native. General callback registration, owned captures, and standalone `async move` remain to be implemented, while existing `task::scope` paths continue to work. [§8.5 Borrow Rules](../08-roadmap.md#85-core-challenge-of-p1a-the-borrow-checker) · [CLI Regressions](../../tests/prototype/test_cli.py)

| Original | Reduced Context Confirming Diagnostic | Full Original Check |
|---|---|---|
| README | Line 65, col 19 `E_BORROW` (`quarantine`) | `E_SYNTAX` at tuple `let` on line 66, col 17 |
| §6.2 | Line 92, col 19 `E_BORROW` (`archive`); line 97, col 18 `E_BORROW` (`index`) | `E_SYNTAX` at tuple `let` on line 93, col 17 |
| Standalone Gateway | Line 106, col 21 & line 151, col 19 `E_BORROW` (`ctx`) | First error is module attribute `E_SYNTAX` at line 29, col 1, followed by syntax diagnostics at line 107, col 55 and line 134, col 21 |

In the reduced contexts, the original handler header and representative borrow expressions were placed on their original lines with synthetic receivers and signatures. In a counterpart moving the same-named declaration inside the closure, the checker reports an unsupported callback argument instead of a borrow diagnostic. The full originals were checked unchanged. Compared against `a7579f9`, three mismatched-line items became blocked, and all five corresponding expected lines are unobserved in full checking. Totals across the 98 originals stand at 58 normal passes, 4 matched expected diagnostics, 29 blocked, and 7 deferred; the 21 expected diagnostics stand at 6 matched, 9 unobserved, and 6 deferred. Among the 29 blocked originals, 19 have a syntax error as their first diagnostic. Design grammar passes 129/129 including the 31 guide items. [Original Location and Shadowing Comparisons](../../tests/doc/test_compiler_examples.py) · [Original README](../../README.md#2-quick-taste) · [Original §6.2](../06-pacs-3d.md#62-pacs-network-services-dimse) · [Original Gateway](../../examples/radiology_gateway.sal)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k test_async_closures
python3 -IB tests/doc/test_compiler_examples.py -k async_handler
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Anonymous Tuples and Destructuring

Anonymous tuple types are distinguished by order, length, and element types. Specifying the same nominal element through an alias yields the same tuple type, whereas distinct nominal elements with coincidentally identical names or layouts remain distinct. Tuples can be returned from functions and as the success value of `Result<(Instance, Issues)>` with `?` error propagation. Elements are evaluated once each from left to right; if a later expression propagates an error or panics, previously constructed elements are released in reverse order. In `let (inst, _issues)`, both names own their respective elements, while elements discarded with `_` are released during initializer cleanup. Positional access `.0.1` consists of two ordinary postfix fields and can also trail an existing optional chain starting with a named field. Moving one element leaves siblings intact, and reusing an already-moved element is rejected. Printing or interpolating protected elements is rejected with existing diagnostics. [Design Grammar](../../spec/grammar.ebnf) · [Three-Engine and Ownership Regressions](../../tests/prototype/test_cli.py)

Single-element values are spelled `(value,)` and patterns `(name)`, preserving existing semantics for `(value)` expressions and `()`. Implemented tuple patterns cover destructuring into names, `_`, and nested tuples. The AST prompt supports binding and destructuring tuples; the native prompt supports element access on temporary tuples and destructuring inside blocks, subject to existing copy-type restrictions on persistent prompt bindings. [Language Tour](../guide/language.md#tuples)

Verbatim **line 66** of README and **line 93** of §6.2 were placed at their original line numbers inside synthetic `Request`, `Dataset`, `Instance`, and `Issues` contexts. The success path printed query results `3` and `28`, and the error path printed `7` from the `?`-propagated error, identically across AST, MIR, and native. The full originals were untouched: README's first diagnostic is `E_MODULE_UNSUPPORTED` on the `med.pacs` selective import at **line 52, col 8**, and §6.2's is at **line 81, col 8**. The gateway's full check keeps its first diagnostic at the module attribute `E_SYNTAX` on **line 29, col 1**, while tuple-binding syntax diagnostics at line 160, col 9 and line 669, col 9 disappeared. Only these three originals changed diagnostics. [Original-Line Execution Comparisons](../../tests/doc/test_compiler_examples.py) · [Original README](../../README.md#2-quick-taste) · [Original §6.2](../06-pacs-3d.md#62-pacs-network-services-dimse) · [Original Gateway](../../examples/radiology_gateway.sal)

Verdicts across the 98 originals remain 58 normal passes, 4 matched expected diagnostics, 29 blocked, 0 mismatched expected diagnostics, and 7 deferred. First-diagnostic syntax errors dropped from 19 to 17, and design grammar passes 129/129 including the 31 guide items.

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k anonymous_tupl
python3 -IB tests/doc/test_compiler_examples.py -k tuple_bindings
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Per-Block External Module Context

We registered external module names and source files in contexts pinned by file, start line, and original SHA-256. Submodules selectable from a parent are marked public in the same context list. The doc checker passes this list via link options without modifying the originals. The loader checks actual `module` declarations, public types/functions, and declared names of child files in the registered sources, so an alias to a selected child and an alias to its full path denote the same nominal type while same-named types in other modules remain distinct. Selecting or aliasing an unregistered module emits existing diagnostics, and normal `check`/`run`/`build` do not apply this context. Existing single-file preludes and standard `med.geometry` keep their existing linking paths. [Module Registry](../../tests/doc/prelude/sections.json) · [Checker Usage](../../tools/doccheck/README.md)

| Original | Reduced Type Comparison of Registered Declarations | First Diagnostic of Full Original |
|---|---|---|
| README line 52 | `Scp` is a nominal type, and the selected `sop` qualifier reads the child module's doc `SopClass` type, matching an alias imported via the child's full path. | `E_MODULE_UNSUPPORTED` on `med.workflow` selective import at line 55, col 8 |
| §6.2 line 81 | `Scp` and `Query` are types; `sop` and `ts` are distinct submodules containing their own doc type declarations. | `E_MODULE_UNSUPPORTED` on `med.pacs.store` selective import at line 82, col 8 |
| §5.2 line 127 | `med.hl7.v2.v251 as v251` selects the actual `Message` enum and passes the payload of `Message::AdtA01(adt)` as an `&v251::AdtA01` argument. | `E_SYNTAX` on standalone `async move` at line 138, col 13 |

Reduced type comparisons used the registered sources and original import lines. These declarations provide module-resolution evidence and do not test SOP constants, servers, or HL7 API body behavior. Source hashes of all three full originals match `6a26b88`. Full §5.2 halts before full module-graph linking because a parse diagnostic fires first. Overall verdicts remain 58 normal passes, 4 matched expected diagnostics, 29 blocked, 0 mismatched expected diagnostics, and 7 deferred. With §5.2's alias diagnostic gone, originals whose first diagnostic is a syntax error shifted from 17 to 18. Design grammar passes 129/129 including the guide. [Actual Originals and Type Comparisons](../../tests/doc/test_compiler_examples.py)

```sh
make -C compiler/prototype
python3 -IB tests/doc/test_compiler_examples.py -k external_module
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Single Dotted-Path Imports

If the full path of `import a.b.C as Name;` resolves to a source module, it binds that module as a qualifier; otherwise, it selects `C` from the immediate parent's public types, functions, and re-exports. Variants of an imported enum are accessed as `Name::Variant`. If both an actual module and a public item exist, `E_NAME` is reported on the final segment. If the file exists but has syntax, module-name, or read errors, that module's diagnostics are emitted. Existing visibility, name-collision, linked nominal-type, and go-to-definition rules apply. We cross-checked selected types/functions and separate child modules across all three local engines, and replayed dotted-path function calls from saved source alone after body reload. [Design Grammar](../../spec/grammar.ebnf) · [CLI Regressions](../../tests/prototype/test_cli.py)

The original import lines of both blocks were left untouched. `std.net` declares `Tls` and `from_env()` from §5.1, while `med.pacs.store` and `med.workflow` declare single-text-argument `open` based on actual calls. `med.pacs` cross-checks `Scp::bind` arguments and the `Tls` type across both docs. Bodies use doc-only omission markers. For `MatchKeys::of` and `Event::InstanceReceived` payloads whose input formats are not revealed, only nominal type names were linked; SOP constant values, array lengths, and handler callbacks are absent from this context. [Registered Declarations](../../tests/doc/prelude/sections.json) · [Original TLS](../05-network-hl7.md#51-network-secure-by-default) · [Linked Signature Regressions](../../tests/doc/test_compiler_examples.py)

| Original | First Diagnostic Observed in Full Check | Subsequent Diagnostic in Same Check |
|---|---|---|
| README | Line 59, col 27 `E_TYPE`: prototype `main` cannot return `Result<void>`. | `E_NAME` on unregistered `env::get` at line 60, col 39 |
| §6.2 | Same `main` return-type `E_TYPE` at line 84, col 27 | `E_SYNTAX` on unimplemented value path `sop::STORAGE_ALL` at line 89, col 17 |

In reduced contexts, the original import lines and declared calls of both blocks checked cleanly without diagnostics, and `Tls` resolved to the same type whether accessed via alias or parent qualifier. Using the same external alias without registration emits the existing `E_MODULE_UNSUPPORTED`. Compared against `579df5e`, only these two blocks (with unchanged original hashes) changed diagnostics. Tallies across the 98 originals remain 58 normal passes, 4 matched expected diagnostics, 29 blocked, 0 mismatched, and 7 deferred, with 18 first-diagnostic syntax errors and 129/129 design grammar including the guide. [Original Comparisons](../../tests/doc/test_compiler_examples.py)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k dotted_single_import
python3 -IB tests/doc/test_compiler_examples.py -k external_module
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## `Result<void>` Entry Point

We executed parameterless synchronous and asynchronous `main() -> Result<void>` with explicit `Ok(())` and implicit end-of-body `Ok()`. On direct returns of the built-in `Error` and `?` error propagation after an actual `await`, AST, MIR, and native all completed cleanup before emitting the fixed diagnostic and exit code 1. Existing `void` and `i32` entry points exit with code 0 on success. Result tracing, recording, replay, and schedule exploration distinguish `Ok`, `Err`, and panic. User error types, valued success types, and parameterized entry points are rejected. [Execution Policy](../usage.md#entry-point-results) · [Regression Tests](../../tests/prototype/test_cli.py)

With the same original hashes and external-module list, the two originals that changed relative to `b050841` are below. Counterparts with module registration disabled remain at `E_MODULE_UNSUPPORTED` on line 52, col 8 and line 81, col 8, respectively.

| Original | Previous First Diagnostic | Current First Diagnostic |
|---|---|---|
| README | `main` return-type `E_TYPE` at line 59, col 27 | `E_NAME` on `env::get` at line 60, col 39; current context does not link that call. |
| §6.2 | Same `main` return-type `E_TYPE` at line 84, col 27 | `E_SYNTAX` on `sop::STORAGE_ALL` at line 89, col 17; parsed as a qualified function path requiring an argument list. |

The `async move` diagnostic at line 138, col 13 of §5.2 is unchanged. Design grammar passes 129/129 including the guide. Prototype verdicts across the 98 originals stand at 58 normal passes, 4 matched expected diagnostics, 29 blocked, 0 mismatched, and 7 deferred. With §6.2's second diagnostic promoted to first, originals whose first diagnostic is `E_SYNTAX` shifted from 18 to 19. [Original Comparisons](../../tests/doc/test_compiler_examples.py)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k test_checked_main
python3 -IB tests/doc/test_compiler_examples.py -k external_module
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Module Constants and PACS Documentation Context

Module-level `const` requires an explicit type annotation and evaluates its initializer at compile time. Scalar constants may reference public constants in their own module or directly imported modules. Aliases, single/selective/wildcard imports, and re-exports preserve the definition's value and type. Unit mismatches, cyclic initializers, arithmetic range errors, private access, assignments, and calls are all checked. We placed verbatim line 27 of `examples/infusion_rate.sal` (`export const MAX_RATE: f64[mL/h] = 999.9[mL/h];`) at the same line in a separate module, imported it, and verified `999.9 mL/h` across all three engines; the full standalone infusion example remains deferred as long-term work. [Language Guide](../guide/language.md#values-and-variables) · [Execution Comparisons](../../tests/doc/test_compiler_examples.py)

We added `std.env.get(key: str) -> Result<String>` solely to README's doc registration. To check both `?` operators on lines 60–61, `Quarantine.open` and `WorkflowDb.open` are assumed to take owned `String`; the env lookup body is omitted. Public PACS constants use `= ...;` only inside registered doc modules, supplying only their declared type to the checker. README line 64 constructs an array directly from two `SopClass` constants (`CT_IMAGE_STORAGE`, `MR_IMAGE_STORAGE`), while §6.2 reads `STORAGE_ALL` (line 89) and `PREFERRED_LOSSLESS` (line 90) as distinct opaque nominal list types; UIDs, full list lengths, values, and production method signatures are left unspecified. [Doc Module Registry](../../tests/doc/prelude/sections.json)

We checked the full originals and reduced counterparts separately. In reduced contexts placing the original call lines on the same line numbers with test receivers accepting a two-element array or the respective opaque types, checking passed, while changing array length or nominal type emitted `E_TYPE` on the same line. Actual first diagnostics of the full originals are:

| Original | First Diagnostic at `0330773` | Current First Diagnostic |
|---|---|---|
| README | Line 60, col 39 `E_NAME`, `env::get` | Line 64, col 10 `E_NAME`, `Scp` has no `.accept()` |
| §6.2 | Line 89, col 17 `E_SYNTAX`, argument list required after `sop::STORAGE_ALL` | Same line, further left at col 10 `E_NAME`, `Scp` has no `.accept()` |

When full checking fails to resolve a receiver method, it does not type-check that call's arguments; the reduced comparisons verified the types of qualified constants. §5.2's first diagnostic remains `async move` at line 138, col 13. Original hashes are unchanged, and design grammar passes 129/129 including the guide. Across the 98 originals, tallies stand at 58 normal passes, 4 matched expected diagnostics, 29 blocked, 0 mismatched, and 7 deferred, with first-diagnostic syntax errors among blocked originals dropping from 19 to 18. [Original Checks and Reduced Comparisons](../../tests/doc/test_compiler_examples.py)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k module_constants
python3 -IB tests/doc/test_compiler_examples.py -k external_module -k infusion_rate_module_constant
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Struct Update Literals

`Type { field: value, ..base }` evaluates explicit fields in written order and then evaluates the same-nominal-type base expression once; even when explicit fields cover every slot, the base expression still runs. Inherited fields are read in declaration order, moving owned fields and copying copyable ones. When the base is a name or projection path, overwritten slots retain their original values; if all previously moved fields are overwritten by explicit fields, the remaining live fields of the base may still be pulled. Shared borrows, array indexing, and destructor rules follow ordinary field projection, and private fields of external modules remain blocked. A comma separates explicit values from the trailing base; `field: a..b` remains a range expression as before. [Design §2.5](../02-syntax.md#25-structs-destructors-and-methods) · [CLI Comparisons](../../tests/prototype/test_cli.py)

Across all three engines, we cross-checked cleanup on `?` in explicit fields as well as `?`, early return, and panic in base expressions. Explicit fields constructed before an exit are released in reverse construction order. Unused fields of a temporary base and fields moved into the new struct are each released once at their respective lifetimes. Formatting and go-to-definition treat the base expression as a normal expression.

| Original | Full Check | Separate Reduced Execution |
|---|---|---|
| §5.2 FHIR Conversion | `E_SYNTAX` on `..` at **line 172, col 9** disappeared. Current first diagnostic is `E_NAME` on `v251::AdtA01` at **line 167, col 24** (this block has no import linking `v251`). | Placed verbatim `..r4::Patient::default()` on line 172 with synthetic `Patient`, confirming explicit value `12` and inherited `inherited`. |
| §6.7 Volume Construction | Deferred as long-term work per its original marker. | Placed verbatim explicit fields and `..VolumeOptions::default()` on lines 194–196 with synthetic types, confirming `0.01 mm`, `Resample`, and inherited boolean `true`. |

Declarations used in synthetic executions do not fix production FHIR/HL7 conversion or volume-processing signatures. Relative to `6f00ce4`, original hashes and 98-item verdicts in the full audit are unchanged, with FHIR conversion being the sole original whose diagnostics changed in full checking. First-diagnostic syntax errors among blocked originals dropped from 18 to 17, and design grammar passes 129/129 including the guide. [Original-Line Execution Comparisons](../../tests/doc/test_compiler_examples.py)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k struct_update
python3 -IB tests/doc/test_compiler_examples.py -k struct_update
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Owned `async move` Futures

Inside a function body, `async move { … }` moves or copies each referenced outer binding once and defers body execution until `.await`. Inner declarations may shadow outer names, while the initializer of `let value = value + 1` still sees the existing binding. `.await` consumes the future. `return` and `?` return the block's result, and `?` checks the `Result` error type used in the block. Discarding an unexecuted future via `let _ = …` releases its captures. Across all three engines, we cross-checked drop order on completion, error, panic, and deadline cancellation. [Concurrency Guide](../guide/concurrency.md#owned-futures) · [CLI Regressions](../../tests/prototype/test_cli.py)

Each future block has a unique inferred type. We checked local storage, argument inference on immediately invoked closures for passing by value, and results of reusable synchronous `move` closures. The prototype has no common named future type and no direct `spawn` of futures; existing direct-await rules for `async fn` calls and borrow-carrying calls remain. Module functions may be awaited at the AST prompt; constructing blocks directly at the prompt and using the native REPL with async modules are out of scope at this stage. A future's body is pinned to the defining revision, and debugger reload rejects body changes to producers that can return futures via an inferred return type.

In a reduced execution preserving verbatim **line 137** (`let fhir = fhir.clone();`) and **line 138** (`async move {`) of §5.2 on their original lines, we called a synchronous handler taking a synthetic `Message` twice. The synthetic handler clones a local `String` and returns an owned future per call; creating both futures and awaiting the second one first printed `created`, `second`, `7`, `failed` in that order across all three engines. `Arc`, original MLLP/FHIR methods, and protocol effects remain separate assumptions. [Unmodified Original](../05-network-hl7.md#mllp-server-and-automatic-ack) · [Reduced Execution](../../tests/doc/test_compiler_examples.py)

The full original and registered context were not modified. The syntax error on `async move` at **line 138, col 13** from `c4938fb` disappeared; the first error under registered context is now `E_SYNTAX` on `::` in `msg.typed::<v251::Message>()` at **line 139, col 32**. Disabling module registration first observes `E_MODULE_UNSUPPORTED` on the external module alias at **line 127, col 27**. This block is the only original whose diagnostics changed between audits. Tallies across the 98 originals remain 58 passes, 4 matched expected diagnostics, 29 blocked, 0 mismatched, and 7 deferred, with 17 first-diagnostic syntax errors and 129/129 design grammar including the guide. [Document Audit](../../tools/doccheck/README.md)

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k test_async_move_
python3 -IB tests/doc/test_compiler_examples.py -k owned_async_move -k registered_external_modules
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Synchronous Methods Taking Explicit Type Arguments

A synchronous receiver method on a nominal struct may declare one type parameter, with callers specifying a concrete type via `value.echo::<T>(…)`. Concrete-type aliases and visibility resolve at the call site, while other names inside the body resolve at the declaration site. Re-export aliases of the same declaration share one specialization, while distinct nominal types with the same name produce distinct specializations. Standard receiver rules and argument ownership apply unchanged. Signatures, default expressions, contracts, local declarations, and bodies of used specializations are checked, and recursive self-calls during checking must use the same type. Methods that are never specialized are speculatively specialized—in a discard-results pass after checking all bodies—using probe types `i32`, `bool`, and `String` one by one. If a failure occurs in a top-level statement that does not touch the type parameter, that diagnostic is reported as a definition-site error. A touching statement is one that mentions `T` or a parameter whose type uses `T`, mentions any token written by an earlier touching statement, calls a generic method with an explicit type argument, or uses a result position (`return`, `?`, tail expression) when the return type touches `T` or is inferred (`Result<_>`). Because tokens include type names, variant names, method names, and numeric literals, sharing even a single token with a touching statement marks a statement as touching (e.g., `let m: Option<i32> = Some(missing);` after `let w: Option<T> = Some(v);`). When the return type touches `T`, statements containing tail expressions of local functions, closures, or blocks also touch it (e.g., `fn inner(n: i32) -> i32 { n + nope }` inside a method returning `-> T`). Failures caused when a probe recursively specializes itself with the receiver's concrete type are ignored. Thus, undeclared names or type errors in non-touching statements are rejected even without calls (at most one per method), whereas errors in statements touching `T` (such as `v + 1`), signature/precondition errors, move checking, and module effect checking are checked only at specialization time. This gap relative to doc 02 §2.7 ("generic bodies are checked at the definition site") remains open. [Anomaly List ANO-008](../anomalies.md#ano-008-reproduction) We cross-checked all three synchronous receiver kinds, owned `String`, same-named nominal types, and nested `Result<T>` across all three engines. Type-argument inference/omission, async/standalone generic declarations, and receiverless generic declarations are not supported. In the REPL, concrete calls are placed in a loaded module's function body or default expression and that function is called; calling a method with explicit type arguments directly at the prompt emits `E_TYPE`. When reloading while a native cell is evaluating a default expression, the existing cell calls the previous specialization and subsequent cells call the new specialization. [Language Guide](../guide/language.md#structs) · [CLI Regressions](../../tests/prototype/test_cli.py)

- **§5.2 MLLP Server** · Placed `match msg.typed::<v251::Message>()? {` verbatim at line 139 and connected it to a separately registered doc signature `Envelope.typed<T>() -> Result<T>`. The concrete type is `Message` declared in the existing doc `med.hl7.v2.v251`. After `?`, the `AdtA01` pattern of that enum checked the actual `&v251::AdtA01` argument; before `?`, the same versioned pattern works inside `Result::Ok`. Using `Result::Ok` after `?`, or another enum's pattern with a same-named variant, emits `E_TYPE` at line 140, col 1. Under registered context, the full original's first diagnostic is now `E_SYNTAX` on the `other` name-binding pattern at **line 144, col 21**; disabling registration hits `E_MODULE_UNSUPPORTED` at **line 127, col 27** first. [Original §5.2](../05-network-hl7.md#mllp-server-and-automatic-ack)
- **§5.3 REST Client** · Checked `fhir.search::<r4::Observation>()` on **line 200** with a separating semicolon against a separate synthetic method and nominal type, verifying propagation of that type through the synthetic method's `Result<T?>`. The full original emits `E_SYNTAX` on `!` of `loinc!` at **line 202, col 25** and also `E_SYNTAX` on async iteration at **line 206, col 5**. [Original §5.3](../05-network-hl7.md#rest-client)
- **Radiology Gateway** · Among trailing diagnostics, `E_SYNTAX` on the generic method call at **line 107, col 55** disappeared. The first diagnostic remains `E_SYNTAX` on the module attribute at **line 29, col 1**. [Standalone File](../../examples/radiology_gateway.sal)

Bytes of all three originals and registered full-document contexts are unchanged. Reduced checks verify nominal call and pattern types without production MLLP/FHIR implementations. Design grammar passes 129/129 including the guide. Prototype verdicts across the 98 originals remain 58 passes, 4 matched expected diagnostics, 29 blocked, 0 mismatched, and 7 deferred, with 17 first-diagnostic syntax errors. [Original and Reduced Comparison Tests](../../tests/doc/test_compiler_examples.py) · [Audit Command](../../tools/doccheck/README.md)

## Whole-Value Bindings in `match`

In `match value { other if condition(other) => first(other), remaining => second(remaining) }`, each name binds the entire scrutinee value in its own arm. The scrutinee expression is evaluated once. Guards may read or borrow owned values, leaving the original value intact for subsequent arms if the guard evaluates to false. The selected arm body may move the owned value or its owned fields. An unguarded name arm covers all remaining cases, and subsequent arms are diagnosed as unreachable. Each alternative in `|` binds the same names with the same types. `None` resolves as a variant when matching an `Option` and as an ordinary identifier binding for other scrutinees. Existing `Some(…)`, `Ok(…)`, `Err(…)`, qualified variants, and scrutinee type coverage remain intact. Across AST, MIR, and native, arm selection, single evaluation, and owned cleanup matched. We also verified arm scoping in the REPL, formatting, go-to-definition, and pure-scalar debugger breakpoint conditions. [CLI Regressions](../../tests/prototype/test_cli.py)

- **§5.2 MLLP Server** · The byte-identical full original under registered context now stops first at `E_MODULE_UNSUPPORTED` on the `med.hl7.v2` selective import at **line 126, col 8** (or at the module alias diagnostic on **line 127, col 27** with registration disabled). Moving only **line 144** into an actual doc `v251::Message` and synthetic `Ack` context emitted `E_NAME` on unsupported `other.event()` at **line 144, col 72**; replacing only that call with `event(other)` passes `other` as a nominal `v251::Message` argument. [Original §5.2](../05-network-hl7.md#mllp-server-and-automatic-ack)
- **Radiology Gateway** · The full original's first diagnostic remains `E_SYNTAX` on the module attribute at **line 29, col 1**. The trailing name-pattern error at **line 134, col 21** disappeared, leaving `E_SYNTAX` on `return` in expression position at **col 30** of the same line. Placing the same line against a synthetic `i32` scrutinee yields the same syntax diagnostic, while wrapping `return` in a block lets the arm interpolating `other` pass type checking. [Original Gateway](../../examples/radiology_gateway.sal#L134)

Relative to `eb66673`, both originals' bytes, doc registrations, and 98-item verdicts are unchanged: 58 passes, 4 matched expected diagnostics, 29 blocked, 0 mismatched, and 7 deferred. Originals whose first diagnostic is `E_SYNTAX` dropped from 17 to 16, and design grammar passes 129/129 including the guide. Synthetic declarations in reduced checks are not connected to production HL7 responses. [Original and Reduced Comparison Tests](../../tests/doc/test_compiler_examples.py) · [Document Audit](../../tools/doccheck/README.md)

## Connecting MLLP Documentation Modules

The §8.6 registration is pinned to the original hash `a1049002f2a91e2d618c5351d326bba4f469b827f492ecfcf2ae5227243082b4` of the §5.2 MLLP server block. It connects existing `std.env`, `std.net`, and `med.hl7.v2.v251` along with new `med.hl7.v2`, its public child `med.hl7.v2.mllp`, and `med.fhir`. `mllp` is a module, while `Message` and `Ack` are nominal types on the parent. The original selective import and a separate direct alias refer to the same `mllp::Server` type. [Registry List](../../tests/doc/prelude/sections.json)

- Separating `Client::connect` on **line 133** from the outer `Arc::new` passes owned `String` from existing `env::get` and `Smart` from `Smart::from_env()?`; these parameter types and `Result<Client>` form the checking context for that call. `Server::bind` on **line 135** checks `Result<Server>` with the original address and `tls: Tls::from_env()?`. Passing `Tls` as the FHIR auth argument emits `E_TYPE`. [Original and Type Comparisons](../../tests/doc/test_compiler_examples.py)
- A separate check of **lines 139–142** specifies existing `v251::Message` on the incoming message's synchronous `typed<T>(&self) -> Result<T>`, checking the `AdtA01` pattern after `?` and `Ack::accept(&msg)`. `Ack::reject(&msg, reason)` takes the incoming message and a text reason. Returning `v251::Message` as the original incoming `Message` result emits `E_TYPE`, as does a test-only `v231::Message::AdtA01` pattern from a same-named enum. [HL7 Declarations](../../tests/doc/prelude/med/hl7/v2.sal) · [Versioned Declarations](../../tests/doc/prelude/med/hl7/v2/v251.sal)
- Omitting `mllp` from registration yields `E_NAME`, removing its public flag yields `E_MODULE_PRIVATE`, and omitting `med.fhir` yields `E_MODULE_UNSUPPORTED` on the selective import. All new function bodies are omitted and rejected when doc-omission mode is disabled. This registration is not used as evidence for env lookup, TLS connections, FHIR requests, ACK generation/transmission, callbacks, or `Arc<T>` execution. [Omission and Visibility Comparisons](../../tests/doc/test_compiler_examples.py)

At the stage of linking doc modules, `E_MODULE_UNSUPPORTED` at **line 126, col 8** disappeared from the full original, and the first diagnostic moved to `E_NAME` on `Arc::new` at **line 133, col 16**. Running doc checks without registration preserves the alias diagnostic at **line 127, col 27**. Relative to `6ad9132`, this block is the sole original with changed diagnostics. Tallies across the 98 originals remain 58 passes, 4 matched expected diagnostics, 29 blocked, 0 mismatched, and 7 deferred, with 16 first-diagnostic syntax errors and 129/129 design grammar including the guide. [Original §5.2](../05-network-hl7.md#mllp-server-and-automatic-ack) · [Audit Command](../../tools/doccheck/README.md)

## Shared Ownership with `Arc`

`Arc::new(value)` evaluates its argument once and moves it into a shared box. Callers may write the type via `Arc::<T>::new(…)` or rely on an expected `Arc<T>` context. Handles are move-only, and `.clone()` creates a new owned handle pointing to the same box. Runtime borrows and temporary references do not count toward the language's owned handle count. The last handle leaving the atomic count cleans up the payload once via the existing drop/unwind path. Type identity and protected-value rules of `Arc<T>` follow its payload type. [Language Guide](../guide/concurrency.md#shared-ownership-handles)

Shared `&self` methods borrow the payload for invocation, and async methods keep the handle alive while directly awaited. Mutable/value receivers, direct field access, and borrowed returns are rejected. Synchronous `move` closures may borrow a captured handle to clone it per call, and an `async move` future may take ownership of the cloned handle. Drop orders for unexecuted discards, completion, cancellation, and panics were cross-checked across all three engines. Task submission (`spawn`, `spawn_parallel`, and `task::supervise`) now enforces compile-time `Send` and `Sync` eligibility checks: passing `Arc<T>` succeeds when `T` satisfies both `Send` and `Sync` (for example, `Arc<Mutex<T>>`), while `Arc<T>` whose payload lacks `Send` or `Sync` is rejected with `E_TYPE`, and non-`Arc` aggregates containing `Arc` remain rejected with `E_MOVE` ([Language Guide](../guide/concurrency.md#shared-ownership-handles)). [CLI Regressions](../../tests/prototype/test_cli.py)

- **§5.2 MLLP Server** · Checked **line 133** with existing doc modules in a `Result<Arc<Client>>` return context. The full original's first diagnostic moved from `Arc::new` to `E_TYPE` on the inline `move` closure at **line 136, col 21** (disabling registered modules still hits the alias diagnostic at line 127, col 27). Actual callback registration and FHIR transmission remain separate assumptions. [Original §5.2](../05-network-hl7.md#mllp-server-and-automatic-ack)
- **Radiology Gateway** · Placed **lines 55–58** at their original lines in a reduced `Ctx` linked to existing doc types `WorkflowDb`, `Quarantine`, `Archive`, and `Client`, initializing fields via `Arc::new` and cloning the FHIR handle from a shared `Ctx`. Returning the clone as a database handle emits `E_TYPE`. The full original's first diagnostic at **line 29, col 1** and remaining diagnostics are unchanged. Derived attributes, task eligibility, and storage implementations from the original were not used in this reduced check. [Original Gateway](../../examples/radiology_gateway.sal#L55)

Original byte hashes and 98-item verdicts match `4027846`, with §5.2 MLLP being the sole original whose diagnostics changed in the full audit: 58 passes, 4 matched expected diagnostics, 29 blocked, 0 mismatched, and 7 deferred, with 16 first-diagnostic syntax errors and 129/129 design grammar including the guide. [Original Comparisons](../../tests/doc/test_compiler_examples.py) · [Audit Command](../../tools/doccheck/README.md)

## `Fn` Callbacks on Synchronous Methods

`F: Fn` on a synchronous receiver method accepts one type parameter and one direct callback argument of that type. The concrete type comes from a local closure name or synchronous closure expression. Closure parameter types are annotated, and actual argument and return types are checked upon specializing the method. A method may invoke the same callback multiple times or pass it to another `F: Fn` method; storing, returning, or async-capturing the callback itself is rejected. Because specialization requires a closure type, bodies of uncalled `F: Fn` methods are not checked (remaining scope of ANO-008). `FnMut`/`FnOnce` bounds and passing callbacks across tasks are not yet supported. [Design §2.9](../02-syntax.md#29-closures-and-pipelines) · [Language Guide](../guide/language.md#structs)

Synchronous `move` closures own their captures and borrow their shared environment during invocation. The original `Arc` handle stays in the closure, and each call can `.clone()` an independent handle to move into an owned future. Interior mutability via `Cell` within the same execution context is supported. Across all three engines, we invoked a callback twice on distinct inputs, awaited both futures in reverse order, and verified drop order of each input and the final shared payload. Mismatched concrete arguments/returns, escaping callbacks, and callback printing inside contracts were also rejected. [CLI Regressions](../../tests/prototype/test_cli.py)

We wired verbatim **line 136** (callback expression) and **line 137** (`fhir.clone()`) of §5.2 to a synthetic synchronous `Adapter.repeat` taking existing doc `Message` and `Arc<Client>`. The method passes two messages and returns the two owned futures produced by the handler; changing the handler to accept `Client` instead of `Message` emits `E_TYPE`. This reduced check verifies only types and lifetimes during invocation. Because the original `.on_message` stores a long-lived handler invoked repeatedly and concurrently by the server, this check does not finalize its registration signature or threading bounds. Under registered context, the full original still halts at `E_TYPE` on the inline `move` argument at **line 136, col 21**. [Original §5.2](../05-network-hl7.md#mllp-server-and-automatic-ack) · [Reduced Type Comparisons](../../tests/doc/test_compiler_examples.py)

Hashes, verdicts, and diagnostics across all 98 originals match `f6cbf92`: 58 passes, 4 matched expected diagnostics, 29 blocked, 0 mismatched, and 7 deferred, with 16 first-diagnostic syntax errors and 129/129 design grammar including the guide. [Audit Command](../../tools/doccheck/README.md)

## `return` in Expression Position

`return` may now appear in expression position, including `other => return value` in `match`. The returned expression follows the result type of the innermost function or owned `async move` future, and `return` itself has type `Never`; for `void`, the value may be omitted. It shares the same postcondition checks and early-return cleanup paths as `return value;` statements and block tail returns. Unselected branches and arguments after a `return` do not execute. Across AST, MIR, and native, we cross-checked preserving the return value while cleaning up owned temporaries in reverse order. Existing return restrictions in general closures, inline task bodies, contracts, default expressions, and the REPL remain. [Design Grammar](../../spec/grammar.ebnf#L203) · [CLI Regressions](../../tests/prototype/test_cli.py)

Placing verbatim **line 134** of the radiology gateway at its original line inside a function with synthetic `Envelope`, `Ack`, and `i32` conditions, we executed both the selected and fallback arms. Both original `other => return Ok(…)` and a brace-wrapped `return Ok(…);` counterpart printed `지원하지 않는 ORC-1 7` <!-- doccheck-allow: hangul --> and `accepted` in the same order across all three engines. In the full original, one trailing `E_SYNTAX` at **line 134, col 30** disappeared, while the first diagnostic remains `E_SYNTAX` on the module attribute at **line 29, col 1**. [Original Gateway](../../examples/radiology_gateway.sal#L134) · [Original Location Comparison Tests](../../tests/doc/test_compiler_examples.py)

Hashes and verdicts across all 98 originals match `696047b`: 58 passes, 4 matched expected diagnostics, 29 blocked, 0 mismatched, and 7 deferred, with 16 first-diagnostic syntax errors and 129/129 design grammar including the guide. [Document Audit](../../tools/doccheck/README.md)

## `for await` Asynchronous Iteration

In the prototype, asynchronous iteration is written `for await pattern in producer { … }`, applying the design grammar's loop form to an execution contract of `async fn next(&self) -> Option<T>` declared on an owned nominal struct. The producer expression is evaluated once, stored for the loop, and `next` is directly awaited. On `Some`, the item is bound using existing exhaustive `for` patterns; completing the body or executing `continue` starts the next call, while `None`, `break`, function return, panic, or cancellation prevents further calls. Propagating `Result` items is handled by `?` in the body. Shared/exclusive borrowed producers, direct iteration over `Arc` or channels, and `next` methods with parameters or type parameters are out of scope. [Design Grammar](../../spec/grammar.ebnf#L221) · [Execution and Rejection Comparisons](../../tests/prototype/test_cli.py)

We compared a synthetic timer-stopped `Feed` against an equivalent-lifetime `while let Some(…) = feed.next().await`. Single producer construction, four sequential calls, cleanup of three items and the producer, and virtual-clock results matched across AST, MIR, and native. We also verified that `Result` propagation, `break`, return, timeout during await, and unwinding prevent subsequent calls and release only live values.

- **§2.10 line 292** · Verified the exact line with a synthetic `mllp_stream` under doc-only checking (normal checking emits a syntax error on `...`). The full original's first diagnostic moved from the syntax error at **292:5** to `E_BORROW` on the shared `&PacsClient` argument at **282:29**. [Original §2.10](../02-syntax.md#210-async-and-structured-concurrency)
- **§5.3 line 206** · Verified the exact loop header and `obs?` on **line 207** with synthetic `Result<i32>` items across all three engines. The trailing syntax error at **206:5** disappeared from the full original, while the first `loinc!` syntax error at **202:25** remains. [Original §5.3](../05-network-hl7.md#rest-client)
- **Radiology Gateway lines 180, 366, 425** · Executed all three loop headers against synthetic producers across all three engines. The three **col 9** syntax errors disappeared from the full original, while the first module-attribute syntax error at **29:1** remains. Reduced comparisons do not include real MLLP, FHIR search, workflow, or audit service implementations. [Original Gateway](../../examples/radiology_gateway.sal) · [Five-Original Location Comparisons](../../tests/doc/test_compiler_examples.py)

Relative to `327d6ff`, hashes and verdicts across all 98 originals are unchanged: 58 passes, 4 matched expected diagnostics, 29 blocked, 0 mismatched, and 7 deferred. First-diagnostic syntax errors dropped from 16 to 15, and design grammar passes 129/129 including the guide. [Document Audit](../../tools/doccheck/README.md)

## Hexadecimal and Binary Integer Literals

`0x` and `0b` are followed by one or more digits in the corresponding radix. `_` after the first digit has no effect on the value and may appear consecutively or at the end; the same separator rule applies to each digit group of decimal integers and floating-point significands, whereas only digits may follow the optional sign of a decimal exponent. Integer contexts (`i32`, `i64`, `u8`, `u16`, `u32`), numeric patterns, and static constants judge literals by actual magnitude and sign regardless of radix. Contextless numbers and unit-annotated numbers follow existing `f64` rules. Tuple field indices and fixed array lengths retain decimal-digit notation. The formatter preserves original spelling. [Design Lexical Rules](../../spec/grammar.ebnf#L240) · [Literal Regressions](../../tests/prototype/test_cli.py)

We placed verbatim **line 21** of §6.1 on the same line and gave a synthetic `Dataset.get_private` returning its arguments `u16` and `u8` parameter context; `0x0029` (41) and `0x10` (16) matched across AST, MIR, and native. The full original's first diagnostic shifted from hex `E_SYNTAX` at **21:54** to `E_MODULE_UNSUPPORTED` on the `med.dicom` selective import at **14:8**. The synthetic function simply returns the two received integers. [Original §6.1](../06-pacs-3d.md#61-dicom-data-model) · [Original Location Comparison Tests](../../tests/doc/test_compiler_examples.py)

Relative to `114572a`, hashes and verdicts across all 98 originals are unchanged: 58 passes, 4 matched expected diagnostics, 29 blocked, 0 mismatched, and 7 deferred. First-diagnostic syntax errors dropped from 15 to 14, and design grammar passes 129/129 including the guide. Existing range, overflow, and integer-context checks for HZ-P0-04 remain intact. [Document Audit](../../tools/doccheck/README.md) · [HZ-P0-04 Verification Ledger](../../spec/p0-hazards.md)

## Connecting DICOM Documentation Modules

We registered `med.dicom` and its public child `med.dicom.tag` pinned to the original SHA-256 of the **line 14** block in §6.1. The call on **line 16** uses `Dataset::read_file(path: str) -> Result<Dataset>`. The doc fixture body is omitted; checking verifies the string path type and the nominal `Dataset` unwrapped by `?`. `Tag` is a non-generic marker verifying only the selective import name and type, and public child `tag` provides the qualifier without defining dictionary entries. The original contract whereby `Tag<PN>` determines the protected result type of `get` remains open. [Original §6.1](../06-pacs-3d.md#61-dicom-data-model) · [Per-Block Registry](../../tests/doc/prelude/sections.json)

A reduced check placing verbatim **lines 14 and 16** at their original positions passed under registered context. Passing `bool` instead of a string, or expecting `Tag` from the lookup result, emits `E_TYPE`. Omitting or making the public child private fails the selective import, and making `read_file` private rejects line 16. Even with doc declaration files present on disk, normal check/run/build preserve the unregistered external-module diagnostic. [Original Location and Negative Comparisons](../../tests/doc/test_compiler_examples.py)

The full original's first diagnostic shifted from `E_MODULE_UNSUPPORTED` on the `med.dicom` selective import at **14:8** to `E_SYNTAX` on `tag::PatientName` at **18:23** (a qualified path with no constant declaration is parsed as a function requiring an argument list). Relative to `5aea54d`, hashes and verdicts across all 98 originals are unchanged: 58 passes, 4 matched expected diagnostics, 29 blocked, 0 mismatched, and 7 deferred. Originals stopping first at a syntax error shifted from 14 to 15, and design grammar passes 129/129 including the guide. [Document Audit](../../tools/doccheck/README.md)

## Unit Aliases and Forbidden Abbreviations

`mcg` is stored as the canonical atom `ug` in both simple and compound units. `f64[mcg]` and `f64[ug]` are the same type, `mcg/ug` cancels to dimensionless `1`, and conversions to `mg` use the existing scale factor. Runtime quantity display prints `ug`, while the formatter preserves original spelling. `cc` is a forbidden abbreviation when used as a standalone atom: `E_UNIT` preserves the original line and column and suggests `mL`. The intra-unit offset in the message is based on whitespace-normalized display (`[ug / cc / h]` points to the fourth character of `ug/cc/h`). Unregistered spellings differing only in case undergo existing symbol checks. [§3.5 Unit Rules](../03-safety.md#35-unit-types-ucum) · [Three-Engine Comparisons](../../tests/prototype/test_cli.py)

Both frozen originals were used verbatim. Assertions in the valid source passed across AST, MIR, and native, and the forbidden-abbreviation source emitted `E_UNIT` with `mL` guidance at **5:18** across check, both interpreters, and build. `python3 -IB tools/verify.py --hazard HZ-P0-10` passed both `unit-alias` and `forbidden-unit`. Baseline checks stand at 45/45 and hazard source syntax at 6/6; 9 of 23 hazard controls now pass, with 14 in design-linked state. [Hazard Controls and Verification IDs](../../spec/p0-hazards.md#reading-verification-ids)

## Explicit Discard of `Result` and Futures

Existing rejection of implicit discards on `Result` and standalone `async move { … }` futures is preserved. `let _ = g(args);` may now also be used on direct calls to ordinary async functions, async methods taking owned `self`, and non-capturing async closures. Explicit arguments are evaluated in source order, followed by omitted default expressions. Owned arguments and owned receivers of the call move, and temporaries are released in reverse order at the end of the statement. The async body and contracts do not execute. If an argument panics or returns via `?`, remaining arguments are skipped and normal cleanup runs. Synchronous `Result` functions still execute their body and clean up the result. [Original §2.8](../02-syntax.md#28-errors-and-optionals) · [Evaluation Order and Cleanup Comparisons](../../tests/prototype/test_cli.py)

Async calls with shared receivers must still be immediately `.await`ed, and strings borrowed from an owner still cannot be passed as async arguments. Static string literals that do not borrow an owner are accepted under existing signature rules. Restrictions on storing or returning direct calls as separate future variables remain unchanged. General `async move |…|` with captures and built-in time/channel/scope calls follow existing restrictions.

Across all three engines, we cross-checked explicit-discard evaluation/drop order and the three implicit-discard diagnostics. `python3 -IB tools/verify.py --hazard HZ-P0-09` passed all four registered cases. Baseline checks stand at 49/49, hazard source syntax at 10/10, and 10 of 23 hazard controls pass with 13 design-linked. Hashes, verdicts, and diagnostics across all 98 originals match `cdd6d21`, and design grammar passes 129/129 including the guide. [Hazard Control Verification Ledger](../../spec/p0-hazards.md#reading-verification-ids)

## `f64` NaN and Bound Selection

In the prototype, `f64::NAN` is an explicit NaN value of unitless `f64`, and may also be used as the initializer of a same-typed module constant. `a.min(b)` and `a.max(b)` evaluate receiver and argument once each from left to right; if either is NaN, they return canonical quiet NaN. Between differently signed zeros, `min` selects negative zero and `max` selects positive zero. `is_nan()` tests for NaN, while ordinary comparisons follow IEEE policy. Providing these methods on unit quantities and integers, `min_num`, and FFI floating-point environments remain follow-up scope. [§3.3 Floating-Point Policy](../03-safety.md#33-eliminating-c-undefined-behavior-one-by-one) · [Sign-Bit Unit Tests](../../tests/unit/frontend.cpp)

Non-finite results from ordinary numeric literals, binary arithmetic, unit conversions, and constant arithmetic remain rejected. In this bound-selection revision, `as f64` and unit attachment on explicit NaN are also rejected with `E_RUNTIME` across all three engines to match the existing AST finiteness check; identity casts of finite values preserve value and sign. Executables emitted with `--no-salus-runtime` have no external `f64` input path: if the linked code contains no explicit NaN construction, identity casts continue to lower without runtime diagnostic calls, while casts reachable by explicit NaN retain the check and `--no-salus-runtime` rejection. [Type Checking and Execution Regressions](../../tests/prototype/test_cli.py)

All six assertions of the frozen HZ-P0-08 original passed across all three engines. Baseline checks stand at 50/50, hazard source syntax at 10/10, and 11 of 23 hazard controls pass with 12 design-linked. Original hashes, verdicts, and default diagnostics across the 98 originals from `e5a3f8a`—and 129/129 design grammar including the guide—are unchanged. In a counterpart declaring synthetic `RateError` for §7.3 with a raised error-recovery limit, the `f64::NAN` syntax error on line 139 disappeared, leaving `E_NAME` on `Result.is_err()` at **col 46** of the same line. [Verification Ledger](../../spec/p0-hazards.md#reading-verification-ids) · [Frozen Original](../../tests/run/p0-nan-min-max.sal)

## Document Type Checking of Pump Contracts

Lines 82–85 of §3.4 were pinned to original SHA-256 `a6cab52590d44e5828a886222ec77ffd4e2137d5d950714dca98b343cb61e95a`. The checking wrapper provides `Pump` and `rate: f64[mL/h]`, and the registered doc module exports nominal marker `PumpError` and `MAX_RATE: f64[mL/h]` with an omitted initializer. Actual pump upper limits and the omitted method body are outside this check. [Original §3.4](../03-safety.md#34-contracts) · [Registered Context](../../tests/doc/prelude/sections.json) · [Doc Module](../../tests/doc/prelude/med/doc_pump.sal)

The original passed, including both contracts. Changing only `rate` to `f64[kg]` in the wrapper emitted `E_UNIT` at original postcondition **84:20**. In a separate precondition counterpart copy (not matching the registered hash) changing only parameter `r` to `f64[kg]`, `E_UNIT` fired at corresponding **83:11**. Invalid types in the wrapper field and registered module constant are distinguished as `E_TYPE` at `wrapper` 4:11 and `linked` 4:24, respectively. Without registration, the original retains the receiver syntax diagnostic at **82:13**. [Original and Negative Comparisons](../../tests/doc/test_compiler_examples.py)

Compared to the audit at `f03a237`, only this single original moved from blocked to accepted; the other 97 originals and 31 guide records are unchanged. New original totals are 59 passes, 4 matched expected diagnostics, 28 blocked, 0 mismatched, and 7 deferred, with first-diagnostic `E_SYNTAX` dropping from 15 to 14 and design grammar at 129/129 including the guide. [Document Audit](../../tools/doccheck/README.md)

## Document Type Checking of Patient-Record Access Audits

Lines 238–244 of §5.6 were pinned to original SHA-256 `2d1165620970b262c49ae930a3bd31771eb9a2fb186c0829549e61e03a78333a`. The wrapper imports the `med.audit` qualifier along with `Event`, `Action`, and `Purpose`, and supplies parameters `user`, `session`, and `p`. The return types of `user.id()` and `session.peer_addr()` are distinct nominal types without internal representation, while `p.id` is the actual built-in protected type `PatientId`. The context supplies only the event variants used in the original and the signature `record(Event) -> Result<void>`. Representation of user IDs or addresses, audit transmission, and storage are outside this check. [Original §5.6](../05-network-hl7.md#56-audit-logging) · [Registered Context](../../tests/doc/prelude/sections.json) · [Doc Module](../../tests/doc/prelude/med/doc_audit_access.sal)

The full original passed under registered context. Mutating context field types one by one emitted `E_TYPE` at original **239:19** (`who`), **240:22** (`from`), **242:14** (`action`), and **243:14** (`purpose`). Changing `patient`'s expected type to a user ID emitted `E_PHI` at **241:19** where the protected patient ID is passed. Changing `record` to return `void` or a `Result` with a different error type emitted `E_TYPE` on `?` at **244:3**. Without registration, the original keeps `E_NAME` on `audit::record` at **238:1**. [Original and Negative Comparisons](../../tests/doc/test_compiler_examples.py)

Compared to `b516ea3`, only this one record out of 129 moved from blocked to accepted. Original tallies stand at 60 passes, 4 matched expected diagnostics, 27 blocked, 0 mismatched, and 7 deferred, with 14 first-diagnostic `E_SYNTAX` items and 129/129 design grammar including the guide. [Document Audit](../../tools/doccheck/README.md)

## Nominal Structs Taking a Single Type Argument

Module-level `struct Box<T> { value: T; }` instantiates as `Box<i32>`, `Box<String>`, etc. Non-parameter names in field types resolve in the declaring module, while type arguments at use sites resolve in the caller's scope. Two instantiations are identical when both struct declaration and concrete type argument match; re-export aliases preserve the declaration. Phantom state parameters like `struct State<T>;` are also distinguished. Standard visibility rules apply to type arguments and public fields. [Implementation and Regressions](../../tests/prototype/test_cli.py)

We cross-checked `Box::<T> { … }` literals, same-type struct updates, function arguments/returns, shared borrows, and `Result<Box<T>>` across all three engines. Already-evaluated owned fields clean up in standard order on `?` and panic paths. Only one type parameter on module structs is supported here; multiple parameters, generic enums, and methods/destructors on generic structs remain follow-up scope.

Original lines 141–147 of §6.4 are unchanged, with first unregistered diagnostic `E_NAME` on `ds` at **141:14**. The identity of `Dataset<Pseudonymized>` required by the original is now expressible, while the `deidentify` receiver and profile-chain doc signatures are checked in a separate step. Relative to `e3ebca6`, original tallies (60/4/27/0/7) and 14 first-diagnostic syntax errors are unchanged. In §2.6, the secondary diagnostic on `Map<AccessionNo, Order>` shifted from **192:25 → 192:39**; in §3.6, after `Code<T>` syntax, macro diagnostics at **135:34** and **136:35** and numeric type-argument syntax at **137:23** remain (first diagnostics of those blocks are unchanged). Design grammar passes 129/129 including the guide. [Original §6.4](../06-pacs-3d.md#64-de-identification) · [Document Audit](../../tools/doccheck/README.md)

## Generic Receivers and De-identification Type States

Synchronous methods on generic structs support `&self`, `&mut self`, and `self`, applying the receiver's concrete type argument across parameters, return types, default expressions, and bodies. Unspecialized methods undergo definition-site probe specialization identical to explicit-type-argument methods. Import aliases and re-exports resolve to the original declaration. Across AST, MIR, and native, we verified owned `String` passing, owned-field replacement on exclusive receivers, and move/cleanup on value receivers. Direct prompt specialization calls follow existing boundaries, while wrappers in loaded modules ran in both the AST and native REPLs. Combining struct-level and method-level type parameters, async receivers, associated functions, and destructors remain follow-up scope. [Execution and Rejection Comparisons](../../tests/prototype/test_cli.py)

Lines 141–147 of §6.4 were pinned to original SHA-256 `8fffd3c95b9be402fc73d989601a9821fc3d6d0c5f377cada743c3019313e281`. Doc-only `med.doc_deid` names the original receiver state `Original` and takes `Dataset<Original>` and `UidMap` as wrapper inputs. It declares the three options and checks `Profile::Basic` as a nominal enum variant. The three `.with` calls resolve `with(Profile, DeidOption) -> Profile` selectively imported from the same doc module via the existing doc-only extension rule, while `deidentify(&self, Profile, &UidMap) -> Result<Dataset<Pseudonymized>>` is an ordinary generic-receiver method on the struct. These doc signatures capture the type relationships of the key-retained case; UID handling, key destruction, and pixel processing are out of scope. [Original §6.4](../06-pacs-3d.md#64-de-identification) · [Registered Context](../../tests/doc/prelude/sections.json) · [Doc Module](../../tests/doc/prelude/med/doc_deid.sal)

The full original passed. Omitting the extension import emits `E_NAME` at **143:10**, and omitting `CleanPixelData` emits `E_NAME` at **144:15**. Altering `with`'s option type emits `E_TYPE` at **143:15**, changing `UidMap` to another borrowed type emits `E_TYPE` at **146:5**, and dropping `Result` or changing its error type emits `E_TYPE` on `?` at **147:2**. In a separate copy appending a type annotation on line 148, only `Dataset<Pseudonymized>` was accepted, while `Dataset<Original>`, `Dataset<Anonymized>`, and a same-named local pseudonymized state were rejected with `E_TYPE`. Without registration, the original keeps `E_NAME` on `ds` at **141:14**. [Original and Type Comparisons](../../tests/doc/test_compiler_examples.py)

Compared to `9c0e7cc`, only the §6.4 record out of 129 moved from blocked to accepted. Original tallies stand at 61 passes, 4 matched expected diagnostics, 26 blocked, 0 mismatched, and 7 deferred, with 14 first-diagnostic `E_SYNTAX` items and 129/129 design grammar including the guide. [Document Audit](../../tools/doccheck/README.md)

## Document Type Checking of TLS Listeners

Lines 37–47 of §5.1 were pinned to original SHA-256 `9de8b42e3d8cf7280e99d9b4740d1a96bff74813d0656c76bdaa3e80d9597d3a`. Registered `std.net` and its public child `std.net.tls` describe the config builder, `ClientAuth::Required` taking named argument `ca: str`, `bind`'s `tls` parameter, and `Result` returns. `f64[s]` for `read_timeout` and `i32` for `max_connections` are types chosen to check the original calls; TLS transport, certificate loading, and production timeout/connection policies are not part of this context. [Original §5.1](../05-network-hl7.md#51-network-secure-by-default) · [Registered Context](../../tests/doc/prelude/sections.json) · [Listener Declarations](../../tests/doc/prelude/std/doc_tls_listener.sal) · [TLS Config Declarations](../../tests/doc/prelude/std/net/tls.sal)

Only in doc mode can public struct `TcpListener` from registered `std.net` be selectively imported under that same name. Qualified paths and import aliases of the nominal type resolve to the same declaration. Normal-mode name reservation, the built-in `TcpListener` without explicit selection, and live handles from `tcp::*` retain their existing semantics. Assigning between the two types produces `E_TYPE`. Live resource parameters written `&mut TcpListener` and `&mut self` on the nominal type were also checked separately. [Reservation and Assignment Comparisons](../../tests/doc/test_compiler_examples.py)

Registering the child module without its public flag emits `E_MODULE_PRIVATE` at original **37:17**; omitting child registration emits `E_MODULE_UNSUPPORTED` on the parent's import at linked **2:8**. In doc signature checks, `ca` emitted `E_TYPE` at **42:48**, `tls` at **45:55**, and connection count at **47:22**; requiring mass instead of time emitted `E_UNIT` at **46:19**; removing `Result` from the builder or `bind` emitted `E_TYPE` at each `?`. Without registration, the original's first diagnostic is `E_MODULE_UNSUPPORTED` at **37:8**. [Original and Negative Comparisons](../../tests/doc/test_compiler_examples.py)

Compared to `86017b3`, input bytes are identical and only the §5.1 record moved from blocked to accepted. Original tallies stand at 62 passes, 4 matched expected diagnostics, 25 blocked, 0 mismatched, and 7 deferred, with 14 first-diagnostic `E_SYNTAX` items and 129/129 design grammar including the guide. [Document Audit](../../tools/doccheck/README.md)

## Lossless `i32` Unit Conversions

`i32[ms]` and `i32[s]` are distinct from unitless `i32`. Where an integer quantity type is expected, `1500[ms]` parses as an exact integer literal; without an expected type, it parses as an existing `f64` quantity. Same-unit comparisons and addition/subtraction of ratio units preserve units. Attaching a unit to a unitless integer or widening to same-unit `f64` requires explicit `as`. Array indices and range bounds still require unitless integers. [§2.3 Conversion Rules](../02-syntax.md#23-bindings-and-primitive-types) · [Type and Execution Regressions](../../tests/prototype/test_cli.py)

Conversion checking uses prime-factor exponents of UCUM atoms and rational origin offsets. `as` multiplies only when dimensions and origins match and the reduced scale factor's denominator is 1; even when a specific value has no remainder, any remaining denominator is rejected. Overflow in constant expressions emits `E_TYPE` at compile time, while dynamic overflow emits `E_RUNTIME` at the conversion site. Across AST, MIR, and native, we cross-checked positive/negative/zero values, identity conversions at `i32` endpoints, multiplications near max/min, and zero with huge scale factors. `checked_convert`, `round_convert`, other integer widths, and multiplication/division of integer quantities remain follow-up scope. [Exact 2^31 Boundary Tests](../../tests/unit/frontend.cpp)

The frozen HZ-P0-12 original is now rejected with `E_UNIT` at **5:13** instead of a syntax error at **3:30**, and `python3 -IB tools/verify.py --hazard HZ-P0-12` passed. Baseline checks stand at 51/51, hazard source syntax at 10/10, and 12 of 23 hazard controls are execution-verified with 11 design-linked. Relative to `1950e27`, 98-original verdicts (62/4/25/0/7), first diagnostic locations, and 129/129 design grammar including the guide are unchanged. Only two diagnostic messages expanded their list of supported types, and all 398 existing `f64` conversions matched the independent oracle. [Verification Ledger](../../spec/p0-hazards.md#reading-verification-ids) · [Oracle Reproduction](m1-unit-oracle.md)

## Unit Exponents and BMI

Suffix exponents on registered atoms are decimal integers with an optional `+` or `-`. Whitespace is allowed between atom and exponent, while sign and digits must be adjacent. `kg/m2` equals `kg/m/m`, `/s-2` equals `s.s`, and `m0` equals `1`. `mcg2` normalizes to `ug.ug`, while `cc2` still emits `E_UNIT` with `mL` guidance. For `[degR]2` and `mm[Hg]2`, the exponent applies to the entire bracketed atom. `Cel` and `[degF]` accept only standalone exponent 1 to preserve origin semantics. Neutral factor `1` remains allowed, while other numeric scale factors, caret notation, parentheses, and implicit multiplication of adjacent atoms are rejected. [Unit Grammar](../../spec/grammar.ebnf#L117) · [Boundary Tests](../../tests/unit/frontend.cpp)

Both exponent tokens and accumulated per-atom exponents are bounded to ±64. Existing limits of 256 bytes (after normalizing whitespace/comments) and 64 factors passed to the unit checker remain. Output keeps existing repeated notation and appends exponents like `1/m64` or `mm[Hg]64` only when repeated form could not be round-tripped; the formatter preserves source spelling. Converting ±3 square centimeters (`i32[cm2]`) to `i32[mm2]` yielded `300 mm.mm` and `-300 mm.mm` across all three engines, while the reverse `as` is rejected because remainders can occur. [Three-Engine and Formatter Comparisons](../../tests/prototype/test_cli.py)

We copied verbatim **lines 114–116** (BMI function) of §2.4 and executed `bmi(80[kg], 2[m])`; with original return type `f64[kg/m2]`, AST, MIR, and native all printed `20 kg/m/m`. The full block keeps `E_SYNTAX` on `constexpr fn` at **130:11**. Relative to `e5452fc`, original verdicts/diagnostics and 129/129 design grammar including the guide are unchanged. [Original §2.4](../02-syntax.md#24-functions) · [Original Reproduction Tests](../../tests/doc/test_compiler_examples.py)

## Constant Functions

When checking a `constexpr fn` call inside a module `const` initializer, actual arguments are evaluated in source order and positional/named arguments are bound to checked parameters. The callee resolves its body in its declaring module's namespace, and the existing constant evaluator executes the type-checked scalar body. Selective imports and re-export aliases point to the original declaration. Constants initialized from such calls produce identical values across AST, MIR, and native, and ordinary function bodies may call the same function with dynamic arguments. Changing a module `constexpr fn` body is rejected on reload.

The prototype supports synchronous scalar parameters and results, immutable `let`, blocks/conditionals/returns, direct constant references, scalar operators and comparisons, and `i32[unit]` casts under existing rules. Local `constexpr fn` declarations are also supported and callable from initializers of existing `u8`/`u16`/`u32` and `i32[unit]` local `const` declarations. Signed 32-bit overflow and division by zero report `E_TYPE` at the operator's source location during constant evaluation and existing `E_RUNTIME` at runtime. Conditionals and logical operators evaluate only the taken path. The checker verifies purity across all branches, rejecting calls to non-const or effectful functions, mutable locals, contracts, default arguments, and struct/array computations. Cyclic calls and call depths exceeding 64 functions are rejected, and each constant evaluation is capped at 100,000 expressions.

Verbatim [§2.4 line 130](../02-syntax.md#24-functions) (`constexpr fn crc_table() -> [u32; 256] { ... }`) was checked for its array return signature under `check --library --doc-omissions --stdin docs/02-syntax.md`. Normal checking rejects the omission marker with `E_SYNTAX` at line 130, col 42; in doc mode, appending a constant call emits `E_TYPE` at line 131, col 17 (an omitted constant function body has no compile-time value). This check covers only the original signature and provides no evidence for actual CRC computation or compile-time array results.

Relative to `e804739`, §2.4's first diagnostic moved from `E_SYNTAX` at line 130, col 11 to `E_TYPE` on unsupported `Duration` at line 119, col 50. The other 128 compiler records are unchanged. Design grammar is 129/129, original tallies remain 62 normal passes, 4 matched expected diagnostics, 25 blocked, 0 mismatched, and 7 deferred, and first-diagnostic `E_SYNTAX` dropped from 14 to 13. Re-run with `python3 -IB -m unittest discover -s tests/prototype -p test_cli.py -k constexpr` and `python3 -IB -m unittest discover -s tests/doc -p test_compiler_examples.py -k constexpr`.

## 64-Bit Integer Quantities

`i64[unit]` is a signed 64-bit value whose unit is part of its type. Integer unit literals written where this type is expected preserve their written unit. `ns` is 10⁻⁹ of `s`; for example, given `let elapsed: i64[s] = 2[s];`, `elapsed as i64[ns]` yields `2000000000 ns`. Implicit passing of decimal literals, implicit stripping of units, and width-changing quantity conversions are rejected. `i64` quantities support same-unit comparisons, while existing restrictions on `i64` arithmetic and native REPL `i64` values remain.

Explicit `as` applies exact positive integer scale factors between units of the same dimension and origin. Ratios with a remaining denominator (such as `ns` to `s`) are rejected regardless of the current value. Values never pass through binary64: AST and MIR check sign-specific bounds before multiplying, and native checks whether an `i128` product fits in `i64`. At scale factor 2⁶³, −1 converts to `i64` minimum; above that scale, only 0 succeeds. Overflowing conversions report `E_TYPE` in constant initializers/literals and `E_RUNTIME` at the conversion site at runtime.

`python3 -IB -m unittest discover -s tests/prototype -p test_cli.py -k i64_quantity` verifies 2⁵³+1, endpoints, exact second/millisecond conversions, compound unit scales, constant/dynamic overflow, and type boundaries across all three engines. Original §2.4 is unchanged, with first diagnostic `E_TYPE` (`Duration`) at line 119, col 50; `Duration` alias literal context, floating-point rounding, and doc `Conn` are connected next. Relative to `5a01d5a`, all 98 original and 31 guide compiler records and 129/129 design grammar remain unchanged.

## `Duration` Defaults and Seconds Conversion

`Duration` and `i64[ns]` are the same canonical type in arguments, returns, constants, and composite types. Wherever this type is expected, integer literals such as `30[s]` and `500[ms]` may be written losslessly provided the literal's unit satisfies the same time dimension and integer scale rules. Values already typed with another unit require explicit conversion; floating-point values like `0.5[s]` and unitless literals cannot be passed implicitly.

`Duration::from_secs_f64(0.5, round: Nearest)` produces `500000000 ns` at runtime. The prototype multiplies the exact value of a unitless binary64 seconds value by 10⁹ and rounds once to the nearest nanosecond, breaking ties away from zero. `Nearest` is the sole explicit rounding mode. NaN, infinities, and results outside signed 64-bit range report `E_RUNTIME` at the call site. This constructor evaluates at runtime and is rejected in constant initializers. [§2.4 Functions](../02-syntax.md#24-functions)

Following §8.6, we registered only the doc nominal declaration of `Conn` in the [checking context](../../tests/doc/prelude/sections.json). Checking verbatim lines 114–130 byte-for-byte now passes `connect`'s signature and `30[s]` default, line 120's named argument and error propagation, `dilute`'s pre/postconditions, and `crc_table`'s array return signature. Removing the registration emits `E_TYPE` on `Conn` at original line 119, col 71. Bodies of `connect` and `crc_table` are omitted in the original; three-engine execution evidence comes from separate time-conversion/argument tests and BMI with real bodies.

Relative to `222ae08`, only this single block changed in the audit; the other 128 compiler records and 129/129 design grammar are unchanged. Original tallies stand at 63 normal passes, 4 matched expected diagnostics, 24 blocked, 0 mismatched, and 7 deferred, with 13 first-diagnostic `E_SYNTAX` items. Re-run with `python3 -IB -m unittest discover -s tests/prototype -p test_cli.py -k duration` and `python3 -IB -m unittest discover -s tests/doc -p test_compiler_examples.py -k bmi`.

## Integer-Based Nominal Range Types

`type HeartRate = u16 in 0..=350;` defines a copyable nominal type sharing the underlying integer's value representation. Prototype range declarations support unitless `u8`, `u16`, `u32`, `i32`, and `i64` with integer literal bounds within each base type's range. Lower bounds are inclusive; `..` excludes the upper bound while `..=` includes it. Checking cannot be bypassed by assigning or casting between distinct range declarations or raw integers. Selected or re-exported module names refer to the same declaration. Changing a module range definition is rejected on reload.

Construction uses single-positional-argument `new` and `of`. `new(raw)` evaluates its base-typed argument once and returns `Ok` when in range or `Err(Error::OutOfRange(file, line, column))` otherwise, where the three `i64` fields record the check call's source file index, line, and column. `of` verifies a constant expression at compile time and emits `E_TYPE` at the argument on range violation. `==` and `!=` are supported between values of the same nominal type. The AST REPL supports range checks, while direct range values in the native REPL are not yet supported. Floating-point ranges, deserialization, and code systems remain follow-up scope.

We placed verbatim lines 129, 132, and 133 of [§3.6](../03-safety.md#36-range-types-and-code-system-types) at their original coordinates and ran them with synthetic `raw: u16` inputs. Across AST, MIR, and native, `300` equaled the constant, `350` was valid and unequal to the constant, and `351` propagated `Error::OutOfRange` at original line 132, col 10. The full original still has `f32` at line 130, col 18 and code-system syntax errors starting at line 135. Relative to `87310f3`, only §3.6's first diagnostic shifted from line 129, col 1 to line 130, col 18; the other 128 records, 63/4/24/0/7 tallies, and 129/129 design grammar are unchanged.

[HZ-P0-11](../../spec/p0-hazards.md) runs via `python3 -IB tools/verify.py --hazard HZ-P0-11`, passing dynamic range comparison and half-open constant rejection (2/2), with overall baseline checks at 53/53 and hazard syntax at 12/12. Of 23 hazard rows, 13 pass execution verification and 10 are design-linked.

## `binary32` and Units

Numeric literals in module constants, bindings, arguments, and returns where `f32` is expected round directly from source text to IEEE binary32 without passing through an intermediate binary64 value. Contextless numbers and existing `f64` paths are unchanged. `f32[%]`, `f32[1]`, and unitless `f32` are distinct types, and same-unit `f32` and `f64` cannot be mixed implicitly. `as` widens `f32` to same-unit `f64` losslessly; narrowing `f64` variables or computations to `f32` and converting between different `f32` units are not supported.

Values of the same width and unit support comparisons and binary32 four-function arithmetic, with existing unit-combination rules for ratio multiplication and division. Computing `16_777_216 + 1` in `f32` yields `16_777_216`. Subnormals and signed zeros are preserved, displaying both positive and negative zero as `0`. Non-finite results and division by zero emit `E_TYPE` in constants and `E_RUNTIME` at runtime. AST, MIR, and native all use binary32 for storage and arithmetic; direct `f32` values in the native REPL are outside this verification scope.

In full checking of [original §3.6](../03-safety.md#36-range-types-and-code-system-types), the parser now reads `f32[%]`, shifting the first diagnostic from line 130, col 18 to `E_SYNTAX` on `!` of `loinc!` at line 135, col 34. At that stage, checking line 130 alone at original coordinates emitted `E_TYPE` at line 130, col 18 because range types required unitless integer bases; `SpO2` ranges/constructors and code systems remained separate work. Relative to `1c77c73`, the other 128 records, 63/4/24/0/7 tallies, and 129/129 design grammar are unchanged. Run literal/runtime comparisons with `python3 -IB -m unittest discover -s tests/prototype -p test_cli.py -k binary32`.

## `binary32`-Based Nominal Range Types

When determining the non-empty interval of `type SpO2 = f32[%] in 0.0..=100.0;`, both bounds are read directly from source into binary32. Unitless bound literals inherit the base type's unit, while explicit bound units must match the base unit. When both rounded bounds are equal, only an inclusive interval forms a valid single-point range; non-finite bounds (including after rounding) and empty intervals are rejected.

Call arguments must match the base type and unit. `new` evaluates its argument once and compares the rounded value against the lower and inclusive/exclusive upper bounds; `of` performs the same check at compile time. Nominal types are copyable and not interchangeable with other nominal types or underlying floats. For both integers and binary32, exiting early via `return` or `?` inside the argument skips the range check; propagated error locations and single cleanup of owned locals were verified across all three engines. The three `i64` fields of `Error::OutOfRange` hold the file index, line, and column of the `new` call. We cross-checked ±0, smallest subnormal, the midpoint just above 100 and larger decimals, and explicitly unit-annotated `f32::NAN as f32[%]`: `new` on NaN returns `Err`, and `of` emits `E_TYPE`. Literals or arithmetic producing ±infinity halt during argument evaluation on the existing `E_RUNTIME` path. Because both bounds are finite and checked via ordered comparisons, constructors never accept non-finite values.

Verbatim lines 129, 130, 132, and 133 of [original §3.6](../03-safety.md#36-range-types-and-code-system-types) were placed at their original coordinates; across all three engines, we verified `SpO2` accepting `100` and rejecting NaN alongside integer `HeartRate`. At that stage, the full original's first syntax block was `!` of `loinc!` at line 135, col 34. Relative to `37920fe`, all 129 compiler audit records, 129/129 design grammar, and 63/4/24/0/7 original tallies are unchanged. Code systems, `f64`-based ranges, and deserialization remain follow-up scope.

`python3 -IB tools/verify.py --hazard HZ-P0-11` passed all four integer and binary32 cases. Baseline checks stand at 55/55, hazard source syntax at 14/14, and 13 execution-verified / 10 design-linked rows out of 23 remain unchanged. [Range Tests](../../spec/p0-hazards.md#reading-verification-ids)

## LOINC Literals and Nominal Codes

Numeric LOINC literals `loinc!("2345-7")` validate an ASCII-digit body, a hyphen, and a single check digit: doubling every other digit of the body from the right, summing the digits of those products with the remaining digits, and verifying the total including the check digit is divisible by 10. Format and check-digit errors emit `E_TYPE` at the string literal without embedding the string value in the diagnostic. Release membership must be verified separately; Regenstrief documents historical codes listed in the terminology despite check-digit mismatches. Letter-prefixed identifiers, other code systems, and general macros are outside this check. [Regenstrief Mod 10 Rule](https://loinc.org/kb/users-guide/calculating-mod-10-check-digits) · [Historical Exceptions](https://loinc.org/kb/users-guide/calculating-mod-10-check-digits/terms-with-invalid-check-digits)

The value preserves the decoded code spelling (including leading zeros). `Code<Loinc>` is distinct from plain strings and imported same-named nominal types, and supports copying, equality comparison, function arguments/returns, and module constants. Across AST, MIR, and native, we verified printing and inequality of `2345-7` and official worked example `12345-5`. Placing verbatim **§2.11 line 316**, **§3.6 line 135**, and **§5.3 line 202** unchanged printed `2345-7` across all three engines (the reduced §5.3 input supplied only a synthetic `.param` method taking `Code<Loinc>`). [General Execution Tests](../../tests/prototype/test_cli.py) · [Original Location Tests](../../tests/doc/test_compiler_examples.py)

In the full audit versus `1147ccd`, §3.6's first diagnostic shifted from `loinc!` at **135:34** to `E_SYNTAX` on `snomed!` at **136:35**. In §5.3, the `loinc!` syntax error at **202:25** disappeared, leaving `E_NAME` on `Client::connect` at **197:12** first. §2.11's first diagnostic remains attribute `E_SYNTAX` at **312:1**. The other 127 compiler records and 63/4/24/0/7 original tallies are unchanged, first-diagnostic syntax errors dropped from 13 to 12, and design grammar is 129/129. [Document Audit](../../tools/doccheck/README.md)

## SNOMED CT Concept Literals

`snomed!("22298006")` checks that the entire string consists of 6–18 ASCII digits with no leading zero. The first two of the rightmost three digits must be concept partition `00` (international) or `10` (extension). Extension identifiers require a non-empty item identifier and a 7-digit ASCII namespace (internal zero padding allowed). A Verhoeff check runs from the right including the final digit. Failures emit `E_TYPE` at the string literal without embedding the full value in the diagnostic. Namespace assignment and release membership/activity are outside static format checking. [SCTID Constraints](https://docs.snomed.org/snomed-ct-specifications/snomed-ct-release-file-specification/snomed-ct-identifiers/6.3-sctid-constraints) · [Partition](https://docs.snomed.org/snomed-ct-specifications/snomed-ct-release-file-specification/snomed-ct-identifiers/6.5-partition-identifier) · [Namespace](https://docs.snomed.org/snomed-ct-specifications/snomed-ct-release-file-specification/snomed-ct-identifiers/6.6-namespace-identifier) · [Verhoeff Rule](https://docs.snomed.org/snomed-ct-specifications/snomed-ct-release-file-specification/snomed-ct-identifiers/6.4-check-digit/6.4.2-check-digit-computation)

`Code<Snomed>` is distinct from `Code<Loinc>`, strings, and same-named user nominal types. Values are stored verbatim up to 18 digits without numeric conversion. We verified international example `100005`, extension example `10989121108`, and 18-digit example `999999990989121104` across all three engines. Description, relationship, and expression identifiers are rejected even with valid check digits. [Official Identifier Examples](https://docs.snomed.org/snomed-ct-specifications/snomed-ct-release-file-specification/snomed-ct-identifiers/6.8-example-snomed-ct-identifiers)

Verbatim **line 136** of §3.6 printed `22298006` at its original position across all three engines. In a reduced counterpart excluding the KCD declaration, keeping verbatim **line 139** (signature) and **line 140** (call) emitted `E_TYPE` at **140:11**. At that stage, the full original hit `E_SYNTAX` on numeric type argument `9` at **137:23** first, leaving line 140 unobserved in the full audit. Relative to `c858147`, the other 128 audit records, 63/4/24/0/7 tallies, 12 first-diagnostic syntax errors, and 129/129 design grammar are unchanged. [Original](../03-safety.md#36-range-types-and-code-system-types) · [Engine and Original Tests](../../tests/doc/test_compiler_examples.py)

## KCD Edition Distinction and Original Type Checking

`Code<Kcd<8>>` from `kcd!(string_literal, edition: 8)` and `Code<Kcd<9>>` from `edition: 9` are distinct nominal types. The edition must be explicit and use decimal spelling `8` or `9`. Based on Statistics Korea's 3–6 character primary classification examples, spelling validation checks one ASCII uppercase letter, two digits, and an optional dot followed by 1–3 digits. Range notations, dagger/asterisk notations, and neoplasm morphology codes are outside this format. Original `I21.9` and examples `H26`, `H26.0`, `H26.00`, and `H26.000` preserve their dots and trailing zeros. Edition-specific membership and cross-edition mapping require separate verification against the official tables. [8th Notice](https://mods.go.kr/board.es?act=view&bid=107&list_no=388059&mid=a10403040000) · [9th Notice](https://mods.go.kr/boardDownload.es?bid=107&list_no=437419&seq=1) · [Primary Classification Digit Examples](https://kostat.go.kr/boardDownload.es?bid=246&list_no=437418&seq=1#page=4)

Verbatim **line 137** of §3.6 printed `I21.9` across AST, MIR, and native. To the full **lines 129–140**, we added only the hash-pinned `raw: u16` parameter; the existing doc wrapper supplies `Result<void>` for `?`, and the omitted function on line 139 checks as a doc signature. The sole diagnostic—`E_TYPE` at marked **140:11**—is the mismatch between the `Code<Loinc>` parameter and the `Code<Snomed>` argument. Without context, undeclared `raw` emits `E_NAME` on line 132; supplying `raw: i32` emits `E_TYPE` on that line. [Original](../03-safety.md#36-range-types-and-code-system-types) · [Registered Context](../../tests/doc/prelude/sections.json) · [Original Comparison Tests](../../tests/doc/test_compiler_examples.py)

Compared to `4e63c47`, §3.6 moved from syntax-blocked at **137:23** to matched expected diagnostic at **140:11**. Original tallies stand at 63 passes, 5 matched expected diagnostics, 23 blocked, 0 mismatched, and 7 deferred. First-diagnostic syntax errors dropped from 12 to 11. The other 128 compiler records are unchanged, and design grammar passes 129/129 including the guide. [Document Audit](../../tools/doccheck/README.md)

## Document Type Checking of the `Association` Destructor

To verbatim **lines 138–151** of §2.5, we linked opaque nominal types `TlsStream`, `PresentationContext`, `SocketAddr`, and `AeTitle`. Leaving `Association`'s original fields, methods, and destructor untouched, we inserted only the doc signature `fn abort_quietly(&self) -> void { ... }` before the struct's closing brace; the shared receiver and `void` return form the doc context for checking the original destructor call. Real network behavior for TLS, C-ECHO, A-RELEASE, and A-ABORT and omitted bodies are outside this check. [Original](../02-syntax.md#25-structs-destructors-and-methods) · [Doc Context](../../tests/doc/prelude/sections.json)

Original bytes and SHA-256 are pinned, and locations of synthetic imports and the shared method outside the original are reported as `wrapper`. The registered original passes type checking. Without context, `TlsStream` emits `E_TYPE` at **139:11**; omitting only the method emits `E_NAME` at **150:27**; changing the shared receiver to `&mut self` emits `E_BORROW` at **150:22**. Diagnostics from all three negative counterparts map back to the original. [Original Location and Borrow Comparisons](../../tests/doc/test_compiler_examples.py)

Relative to `9aa943f`, original tallies stand at 64 normal passes, 5 matched expected diagnostics, 22 blocked, 0 mismatched, and 7 deferred. First-diagnostic syntax errors remain 11, the 128 other compiler records are unchanged, and design grammar passes 129/129 including the guide. [Document Audit](../../tools/doccheck/README.md)

## Expression Bodies and Call Modes of Synchronous Owned Closures

Synchronous `move` closures accept both expression and block bodies. Capturing an owned struct or `Vec` transfers ownership into the closure. A body that only observes captures yields `Fn`; mutating a field or calling an exclusive-receiver method yields `FnMut`; consuming an owned value yields `FnOnce`. Whether the original binding was `let` or `var` does not restrict mutating values moved into the closure. `FnMut` binds the new closure with `var`, preserving captures across calls; re-entering the same mutable closure inside its own call arguments or suspending during an exclusive reservation is rejected. `FnOnce` transfers owned captures upon invocation after argument evaluation completes. Across all three engines, we verified that destructors of captures and passed arguments run once each both when leaving scope uncalled and after a single call.

Early `return` is permitted inside `move |…| -> T { … }` with an explicit return type. Reusing the moved queue name or calling an `FnOnce` a second time produces `E_MOVE`. Reassigning a whole capture or compound-assigning a scalar capture is rejected with `E_TYPE`, while existing `Cell` and `Arc` capture paths remain. Generic callback constraints continue to use `F: Fn`. [General Execution and Cleanup Regressions](../../tests/prototype/test_cli.py)

We placed verbatim **line 246** of [original §2.9](../02-syntax.md#29-closures-and-pipelines) at its original position and invoked it twice on standalone `Message` and `Queue` types (initial queue bound with `let`), printing `3` and `8` across all three engines. In this closure revision, the syntax error at **246:35** disappeared from the full original, making pipeline `E_SYNTAX` at **250:5** the first diagnostic (with the same code also remaining at **256:5**). Relative to `10e88df`, §2.9's diagnostic location shifted, and the inline-closure `E_TYPE` at **136:21** of §5.2 now mentions both local `let` and `var` at the same location. The other 127 records, 64/5/22/0/7 tallies, 11 first-diagnostic syntax errors, and 129/129 design grammar are unchanged. [Original Execution Comparisons](../../tests/doc/test_compiler_examples.py)

## Pipe Operator and Direct Calls

`|>` is left-associative, binding looser than ranges and tighter than assignment. The rightmost postfix operation on the right-hand side must be a call. `x |> f(a)` and `x |> t.run(a)` use the argument slots, name resolution, effect/ownership checks, and evaluation order of `f(x, a)` and `t.run(x, a)`, respectively. If an optional receiver is `None`, the prepended first argument is not evaluated either. Propagating a call result wraps it as `(x |> f(a))?`. Both the deadline first argument of `task::timeout_at` and the single inline `async |s| { … }` body argument of `task::scope` may be piped; task-scope checking, cancellation, and cleanup follow existing direct calls, and doc checking inspects omitted blocks in both calls identically. [Design Grammar](../../spec/grammar.ebnf) · [Check and Execution Regressions](../../tests/prototype/test_cli.py)

We placed verbatim **lines 249–252** of [original §2.9](../02-syntax.md#29-closures-and-pipelines) at their original coordinates and sorted a synthetic position array `[5[mm], 2[mm]]`; after verifying the named `0.1[mm]` spacing argument, AST, MIR, and native all printed `2 mm to 5 mm`. The full original now passes parsing and emits `E_NAME` on undeclared `values` at **245:15**. Checking verbatim **lines 255–258** separately at original coordinates emits `E_NAME` at **258:8** on the final `stream::sink` call; executing the concurrent stream API is outside this stage's scope. [Original Execution Comparisons](../../tests/doc/test_compiler_examples.py)

Relative to `5091165`, only §2.9 changed among the 129 records. Original tallies remain 64/5/22/0/7, first-diagnostic syntax errors dropped from 11 to 10, and design grammar is 129/129. [Document Audit](../../tools/doccheck/README.md)


## `f64` Finiteness Testing and Explicit Special Values

On unitless `f64` and `f64` quantities in the prototype, `is_finite()` evaluates its receiver once, returning true for finite values (including both signed zeros, smallest subnormal, and max finite) and false for NaN and ±infinity. The separate negativity condition is checked by the original comparison expression. `f64::INFINITY` produces positive infinity, and unary `-` produces negative infinity. Applying `as f64[unit]` directly to `f64::NAN`, `f64::INFINITY`, or their unary negations attaches the unit without numeric conversion; attachment via variables or constant names, re-conversion of existing units, `as f64`, and ordinary float literals/arithmetic follow existing finiteness and dimension rules. Unit attachment on direct special values is also allowed in constant initializers, while `is_finite()` calls are currently outside constant-evaluation scope. [Three-Engine and Diagnostic Tests](../../tests/prototype/test_cli.py)

Bytes and line coordinates of §7.3 **lines 120, 139, and 140** and the infusion example's **lines 50, 87, and 88** were preserved in reduced counterparts, verifying rejection of non-finite quantities and postconditions on finite quantities across all three engines. `is_err()` in the reduced counterparts reads a boolean field on an observation struct; `Result` methods, infusion calculations, clinical limits, and production risk controls in the examples are outside this execution scope. The full §7.3 original's first diagnostic remains `E_TYPE` on undeclared `RateError` at **116:39**. The standalone infusion example remains deferred in the doc audit, and its first diagnostic under plain `check --library` is module-attribute `E_SYNTAX` at **9:1**. [Original §7.3](../07-regulatory.md#73-traceability) · [Infusion Example](../../examples/infusion_rate.sal) · [Reduced Execution Tests](../../tests/doc/test_compiler_examples.py)

Relative to `0fcde27`, design grammar is **129/129** and all 129 compiler audit records are identical: 98 originals stand at **64** normal passes, **5** matched expected diagnostics, **22** blocked, **0** mismatched, and **7** deferred, with **10** first-diagnostic syntax errors. All six assertions of the frozen HZ-P0-08 test also passed on the existing source. [Document Audit Reproduction](../../tools/doccheck/README.md) · [Hazard Verification](../../spec/p0-hazards.md)

## Addition of DICOM Query/Retrieve Lab Sources

We added 9 source files (5 entry files, 4 modules) for the Study Root Query/Retrieve lab under `examples/dicom/`. All pass both the design grammar and prototype type checking. Design grammar now totals **150/150** across 107 originals and 43 guide items. Prototype verdicts across the 107 originals are **73** normal passes, **5** matched expected diagnostics, **22** blocked, **0** mismatched, and **7** deferred—the existing 98 items and 22 blocked diagnostics are unchanged, with the 9 new passes coming from the new sources. The 43 guide items stand at 35 normal passes and 8 matched expected diagnostics. [Document Audit](../../tools/doccheck/README.md) · [Lab Record](dicom-network.md#queryretrieve-loopback-pilot)

## Directly Awaited Async Shared Parameters

We extended §8.5's Tier-1 rule ("a future carrying a borrow is awaited immediately where it is created") to non-receiver parameters. Callers may declare `async fn fetch(client: &Client, n: i32)` and `async fn lookup(id: &PatientId)` and await them at the call site as `fetch(&client, n).await`. The caller borrows the place from argument creation until the call returns or is cancelled. Even while a subsequent argument suspends on `.await`, moving or mutating the same place or overlapping fields emits `E_MOVE`. The body may read fields of the parameter and re-borrow it by name to another shared parameter. Binding the future to a name, returning it, discarding it with `let _ =`, or constructing it inside a synchronous `move` closure emits `E_TYPE`; passing it to a child task via `s.spawn` emits `E_BORROW` at the argument. Existing rejections for shared arguments of synchronous calls crossing an await, `&Cell` parameters, and async `&mut self` remain unchanged. [§8.5 Rules](../08-roadmap.md#85-core-challenge-of-p1a-the-borrow-checker) · [CLI Regressions](../../tests/prototype/test_cli.py)

Across AST, MIR, and native, we cross-checked cross-module `export async fn`, forwarding already-borrowed parameters, borrowing struct fields, and awaiting in subsequent arguments. Even after timeouts during callee await or subsequent-argument await, the caller retained ownership and reused the value; panics during argument evaluation and inside the callee body produced matching caller/callee drop orders. The AST REPL retains owners across cells. The debugger rejects reloads changing a parameter from `&Meter` to `Meter` and replacing the body of a live call. Three existing "async shared parameters rejected" tests were updated to verify the new boundaries at the same locations (`E_TYPE` for stored futures, `E_BORROW` for returning a borrowed parameter).

Placing verbatim **lines 282–283** of [original §2.10](../02-syntax.md#210-async-and-structured-concurrency) at their original coordinates with only synthetic `PacsClient` and `Study` passes type checking in doc-omission mode (with the iterator chain on **line 284** replaced by `Ok(studies)`). In the same context, **line 289** of **lines 287–290** emits the marked `E_BORROW` (`&ris`), whereas **line 288** emits `E_TYPE` before the borrow check because `fetch_priors` does not return `void`. Because prototype `spawn` does not yet support value-returning child tasks, this marker can appear as `wrong-code` in the full original until that feature lands. The full original's first diagnostic shifted from `E_BORROW` at **282:29** to `E_TYPE` on undeclared `PacsClient` at the same location. Eleven functions in the radiology gateway—including `async fn ingest(ctx: &Ctx, …)` and `hold(var tx, job: &Job, …)`—also use this shared-reference parameter form, though the full original still halts first at the module attribute on **29:1**. [Original Location Comparisons](../../tests/doc/test_compiler_examples.py)

Relative to `b8fa5da`, only §2.10 changed diagnostics. Original tallies across 107 items stand at **73** normal passes, **5** matched expected diagnostics, **22** blocked, **0** mismatched, and **7** deferred, with **10** first-diagnostic syntax blocks and **156/156** design grammar including the guide.

First diagnostics and root causes of the blocked originals (22 at time of writing; currently 20 blocked and 1 diagnostic mismatch) are listed below. (A) indicates syntax/features not yet in the prototype; (B) indicates assumptions about unimplemented standard/medical libraries or members absent from their doc declarations; (C) indicates reliance on names, types, or imports undeclared in the original block. Where resolving an earlier cause still leaves a later one, both are noted.

| Original | First Diagnostic | Category and Cause |
|---|---|---|
| §6.2 77 | 90:10 `accept_transfer_syntaxes` | (B) Doc `Scp` lacks server-configuration methods after `accept` |
| §2.6 176 | 192:39 `Map<AccessionNo, Order>` | (A) Two-argument `Map<K, V>` (line 192), shared enum parameter (line 183). Dereference on line 185 is now [parsed](#dereferencing-borrowed-fields-in-pattern-guards). Followed by (C) undeclared `AlarmPriority`, `Percent`, `Order` |
| §2.7 201 | 209:33 `&[T]` slice parameter | (A) `concept` (line 201) and `impl` (line 205) pass as of [#34]. Followed by (A) `&[T]` slices, `&dyn`, two-argument `Map<K, V>` |
| §2.9 245 | 245:26 inline closure argument to `map` | (A) Passing closures as arguments. Inputs and stage signatures are linked via doc context. Followed by (A)/(B) `stream::` |
| §2.10 281 | 284:16 `into_iter`, 288:13 value-returning `spawn` | Diagnostic mismatch (line 288 marker gets a different code). (A) Iterator chains and value-returning `spawn`. External types and inputs are linked via doc context |
| §2.11 312 | `#[derive]` | (A) Attributes/`derive` on in-body structs. Followed by (B) `fhirpath!` |
| §2.13 411 | `extern "C"` | (A) FFI, raw pointers, `unsafe`, `derive` |
| §2.14 471 | `fixtures::ct_slices` | (C) Undeclared test fixtures and `reconstruct` |
| §3.7 159 | in-body `struct` | (A) Statement-position structs, `Phi<PersonName>`. Followed by (B)/(C) `Secret`, `p` |
| §3.10 221 | `Supervisor::new` | (B) `std.task` supervisor |
| §5.1 55 | `#[allow(…)] let` | (A) Statement attributes. Followed by (B) `TcpListener::bind_plaintext` |
| §5.2 88 | `Phi<Xpn>` | (A) `Phi<T>` beyond `str`, `derive`. Followed by (B) `med.hl7` types and (C) `msg` |
| §5.2 121 | 144:21 `E_MATCH` (unreachable `other` arm) | (B) Doc `v251::Message` has only the `AdtA01` variant. Inline `move` argument on line 136 passes via doc `Server.on_message<F: Fn>` ([#9](#captures-and-ownership-of-move-closures-passed-as-method-arguments)) |
| §5.2 165 | 167:42 `r4::Patient` | (B) No doc `med.fhir.r4`. `v251` is linked via synthetic import in registered context |
| §5.3 197 | `Client::connect` | (C) No imports in block. Followed by (B) FHIR client |
| §6.1 14 | `tag::PatientName` | (B) Doc `med.dicom.tag` lacks tag constants and `Tag<PN>` |
| §6.1 45 | 46:3 `#[iod(CtImage)]` | (A) `#[derive(DicomIod)]` on line 45 parses as of [#29]. Followed by (A) `#[iod]`/`#[tag]` field attributes and (B) IOD types |
| §6.2 110 | `Association::connect` | (B)/(C) DIMSE connection without imports |
| §6.3 129 | `dicomweb::Client` | (B) DICOMweb client |
| §7.3 114 | 117:32 closure argument to `map_or` | (A) Closure arguments, `Result` `==` and `is_err`. `RateError` and `MAX_RATE` are linked via doc context |
| Radiology Gateway | 29:1 `#![safety_class(B)]` | (A) Module attributes (safety-class rules are P5), `derive`, `#[test_only]`, `var` parameters. Followed by (B) library alias imports |

```sh
make -C compiler/prototype
python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k async_shared_structure -k async_shared_receiver
python3 -IB tests/doc/test_compiler_examples.py -k section_2_10
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Documentation Context for PACS Server SOP Acceptance and FHIR Conversion Inputs

We declared doc-only `accept` on `Scp` for README **line 47** and §6.2 **line 77** (issue #8). Because the prototype lacks overloading, slices, and constrained generics—and generic methods `accept<T>` require explicit type arguments at call sites (`E_TYPE` at 89:10)—one declaration cannot accept both originals' different argument types. We split the per-block `med.pacs` declaration files: §6.2 adds `fn accept(self, classes: StorageSopClasses) -> Scp` to existing [`med/pacs.sal`](../../tests/doc/prelude/med/pacs.sal), while README uses new [`med/doc_gateway_pacs.sal`](../../tests/doc/prelude/med/doc_gateway_pacs.sal) with the same `bind` and `fn accept(self, classes: [SopClass; 2]) -> Scp`. Both take a value receiver and return `Scp`. That chained method lookup resolves the next method on `Scp` is observed in §6.2 via the full-block diagnostic at 90:10 (`Scp` has no `.accept_transfer_syntaxes()`). In README, full checking stops at 65:19, so `accept`'s return type does not affect the outcome (a copy returning `Tls` still matched the expected diagnostic); for README this is verified by the verbatim-line test below. Because declaration files are split per block, cross-document consistency (whether one production `Scp.accept` signature can satisfy both docs) is not verified here. Since `bind` is written separately in both files, a test verifies the two lines are identical (mutating only README's `bind` to `ae: String` still passed the README block audit and failed only this cross-check). The production API's SOP-list type, length, UIDs, and negotiation behavior are left unspecified; length 2 in README's declaration is doc context matching the original array length.

README's line 65 comment states that the handler borrows a local value, and line 67 calls `quarantine.put(&inst).await?`. On this basis, we added shared-receiver `async fn put(&self, instance: &Instance) -> Result<StoredInstance>` and two opaque nominal types to `Quarantine` in [`med/pacs/store.sal`](../../tests/doc/prelude/med/pacs/store.sal) shared by README and §6.2, leaving `Archive` and `Index` untouched. The only part of this declaration actually exercised by checking is that the receiver is a shared borrow: because checking halts at the closure-header capture diagnostic at line 65, col 19, the argument type, return type, and `async` modifier of line 67 are never checked against the original. Copies changing the parameter to `i32`, removing it, returning `i32`, or making it synchronous all emitted the same `E_BORROW` at 65:19. Changing the receiver to `self` emits owned-capture `E_TYPE` at 65:19, and `&mut self` emits `E_BORROW` (mutable receiver on async function) at line 8, col 25 of the declaration file. After matching the marker, the rest of the block (`on_store` itself on line 65, plus `parse_lenient`, `MatchKeys::of`, `journal.receive`, `Event`, and `.serve()` on lines 66–75) is not checked. Even though `journal.receive` in the same closure is undeclared, the first diagnostic is still `E_BORROW` on `quarantine` because the prototype reports shared-borrow capture diagnostics ahead of owned-capture diagnostics for a given async closure; a separate probe reversing use order and declaration order behaved identically ([ANO-011 reproduction](../anomalies.md#ano-011-reproduction)). This ordering is current runtime behavior, not a specified rule.

When `put` was absent, `E_TYPE` at 65:19 (``capturing owned value `quarantine` in an async closure is not supported``) was neither a borrow error nor a doc-vs-language mismatch, but a diagnostic defect where calling a missing method or reading a missing field on a captured value inside an async closure emitted owned-capture `E_TYPE` instead of `E_NAME` ([ANO-011](../anomalies.md), severity unclassified, pending `kcenon` decision). On 2026-12-06, we fixed `closure_free_names` so unresolved members are not classified as owned captures and instead report `E_NAME` at the call/access site, updating the sub-test without `put` to expect `E_NAME` at 67:37 (`blocked`, marker `missing`).

The §5.2 **line 165** FHIR conversion block imports only `med.fhir.r4` while using `&v251::AdtA01` (issue #15). We registered existing doc [`med.hl7.v2.v251`](../../tests/doc/prelude/med/hl7/v2/v251.sal) for this block and added a single synthetic `import med.hl7.v2.v251;` after the synthetic `module` header via the new `module_imports` section key (no selective imports; synthetic line origin is `wrapper`; original hash `4d457bf6…` unchanged). Because doc `AdtA01` is a fieldless nominal type, `pid` access in the body is not yet checked. [Doc Section Registry](../../tests/doc/prelude/sections.json) · [Checker Description](../../tools/doccheck/README.md)

| Original | First Diagnostic at `3f45ee8` | Current First Diagnostic | `E_BORROW` Marker |
|---|---|---|---|
| README | Line 64, col 10 `E_NAME`, `Scp` has no `.accept()` | **Line 65, col 19** `E_BORROW`, async closure captures borrow of `quarantine` (sole diagnostic) | Line 65 marker matched; block is matched expected diagnostic |
| §6.2 | Line 89, col 10 `E_NAME`, `Scp` has no `.accept()` | **Line 90, col 10** `E_NAME`, `Scp` has no `.accept_transfer_syntaxes()` | Did not reach lines 92 & 97 markers (`missing`) |
| §5.2 FHIR Conversion | Line 167, col 24 `E_NAME`, `v251::AdtA01` | **Line 167, col 42** `E_NAME`, unregistered `r4::Patient` | No marker |

Next required are declarations for `accept_transfer_syntaxes`, `allow_callers`, `on_store`, `on_find`, and `serve` in §6.2 and doc `med.fhir.r4` in §5.2; these were not declared here.

Verbatim-line tests place README line 64 and §6.2 line 89 `.accept(…)` on their original lines as the tail expression of `fn probe(scp: Scp) -> Scp`: original arguments pass, while passing `sop::STORAGE_ALL` or `["CT", "MR"]` to README's declaration—or README's two-element array, `ts::PREFERRED_LOSSLESS`, or `"CT"` to §6.2's—emits `E_TYPE` on the original line. Registering a copy of README omitting only `Quarantine.put` reverts to 65:19 `E_TYPE`, marker `wrong-code`, and block mismatch. Removing `module_imports` from FHIR conversion reverts to the original `E_NAME` at line 167, col 24; renaming the declaration to `AdtA02` emits ``module `med.hl7.v2.v251` has no struct or enum `AdtA01` `` at the same spot. Mutating `accept`'s return to `void` or `Query`, pointing README at §6.2's declaration file, dropping `put` or changing its receiver to `self`/`&mut self`, or making the checker ignore `module_imports` each failed the corresponding test; mutating `put`'s parameter type did not fail (matching the unchecked scope above). Separate tests verify that `module_imports` rejects unregistered names, duplicates, empty lists, combinations with incompatible context keys, non-module blocks, and modules already imported by the original, and reports `E_MODULE_NOT_FOUND` on unreadable registered files with `wrapper` origin (failing when the synthetic snippet offset is altered to `0`). [Original Location Comparisons](../../tests/doc/test_compiler_examples.py)

Compared to `3f45ee8`, only these three blocks changed among 157 compiler records. Tallies across the 107 originals stand at **73** normal passes, **6** matched expected diagnostics, **21** blocked, **0** diagnostic mismatches, and **7** deferred; the 21 original markers stand at 8 matched, 7 unobserved, 0 different code, and 6 deferred. First-diagnostic syntax blocks remain **10**, and design grammar is **157/157** including the guide.

```sh
make -C compiler/prototype
python3 -IB tests/doc/test_compiler_examples.py -k scp_accept -k pacs_servers -k fhir_conversion_resolves
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Input Context for Closure, Async, and Infusion-Rate Examples

Blocks at §2.9 **line 245**, §2.10 **line 281**, and §7.3 **line 114** were previously blocked by names undeclared in the originals, preventing checking of subsequent bodies and `expect-error` markers (issues #93, #96, #98). We added three doc-only declaration files and registered contexts without editing the originals or compiler. These declarations supply doc-checking context and do not define production API signatures. [Doc Section Registry](../../tests/doc/prelude/sections.json)

| Original | Previous First Diagnostic | Current Full-Original Diagnostics | Verdict and Markers |
|---|---|---|---|
| §2.9 245 | 245:15 `E_NAME` undeclared `values` | **245:26** `E_TYPE` inline closure passed to `map` (`call a closure directly or bind it to a local let`) (sole diagnostic) | Blocked. No marker |
| §2.10 281 | 282:29 `E_TYPE` undeclared `PacsClient` | **284:16** `E_NAME` `Vec<Study>` has no `.into_iter()`, **288:13** `E_TYPE` child task is not `void` (`fetch_priors` returns `Result<Vec<Study>>`) | **Diagnostic mismatch**. Line 288 different code, line 289 unobserved |
| §7.3 114 | 116:39 `E_TYPE` undeclared `RateError` | **117:32** `E_TYPE` closure passed to `map_or`, **132:40** `E_TYPE` `Err` without expected `Result` type, **139:46** `E_NAME` `Result` has no `.is_err()` | Blocked. No marker |

**Unchecked scope.** `check --library` checks `main`, top-level functions, destructors, and definition-site checks of unspecialized generic methods independently (`independent` in `compiler/prototype/engine.cpp`). Once a body ends with a diagnostic, checking skips remaining statements in that function and moves to the next function. Three exceptions exist in the implementation: diagnostics in local-function bodies are preserved while continuing to subsequent statements ([Diagnostic Recovery in Local Function Bodies](#diagnostic-recovery-in-local-function-bodies)); diagnostics for unread `Result`/owned-future bindings are likewise preserved while continuing; and when a later statement emits a diagnostic, move checking runs on the completely checked preceding prefix and prepends any move diagnostic ([Shared-Receiver Methods and Move Checking of Preceding Statements](#shared-receiver-methods-and-move-checking-of-preceding-statements)). The first two exceptions apply only while `--max-errors` budget remains (`local_body_recovery_limit_`). Closure bodies do not recover separately (the scope-closure diagnostic in §2.10 terminated the wrapper body). Observations across all three blocks match this behavior: blanking line 132 in §7.3 revealed 133:36, and blanking line 139 revealed 140:51; changing line 126 to `Ok(true)` while keeping line 117 produced no line 126 diagnostic, whereas blanking line 117 revealed 126:8; altering a stage on line 250 in §2.9 while keeping line 245 emitted only 245:26; registering `mllp_stream` as `i32` in §2.10 emitted no line 292 diagnostic. Accordingly, the following ranges past the diagnostics above were not checked in the full-original audit; observations on line-blanked copies below are separate checks reusing the registered contexts:

- §2.9: all of lines 246–258 (the body is a single wrapper function).
- §2.10: line 289 (same scope body as line 288) and `for await` on line 292 (after the scope statement in the wrapper body).
- §7.3: `check_rate` body lines 118–127 (halts at postcondition on line 117), line 133, and lines 140–141.

### §2.9 Closures and Pipelines

We registered [`med.doc_pipeline`](../../tests/doc/prelude/med/doc_pipeline.sal) and connected `values: Vec<i32>`, `queue: Queue`, `instances: Vec<Instance>` via `parameters` and `Message`, `Queue`, `Instance`, and the three stage functions via `doc_imports`, using existing keys (`parameters`, `doc_modules`, `doc_imports`).

- **Line 245**: `values` resolves, but its type is not checked (a copy with `values: bool` emits the same 245:26) because the prototype rejects closures in argument position before method lookup. `Vec<i32>` is doc context grounded in `x * 2`. In a §7.3 probe, even passing a locally bound closure as a method argument emitted `a local closure can only be called by name`; without first-class closure passing, whether `map` exists is not observed.
- **Line 246** (copy blanking line 245): passes. Changing `var` to `let` emits **246:1** `E_TYPE` `a FnMut closure must be bound with var`. Based on the comment ("mutates captured value, so `FnMut`"), `Queue.push` is declared `&mut self`; declaring `&self` lets the `let` copy pass too, so this check depends on that declaration. While the original says "bind with `var` to call it" (line 246 comment, line 270 rule), the prototype rejects the `let` binding itself at the binding site even without any call; this stricter prototype behavior is filed as [ANO-012](../anomalies.md) (the guide's closure table states the binding rule matching the prototype). Moving the parameter `queue` into `move` and mutating it is accepted.
- **Lines 249–252** (copy blanking line 245): pass. Declaring distinct nominal types per stage (`Vec<Instance>`→`Series`→`SpacingCheck`→`Report`) verifies that the left-hand value of `|>` type-checks against the right-hand call's argument. Because the original stage calls have no other positional arguments (`tolerance` is named), the piped value is the sole positional argument, so this check does not distinguish first-position vs. other-position insertion. Returning `SpacingCheck` from the sort stage emits `E_TYPE` at **250:8**, and returning `Series` from the spacing stage emits `E_TYPE` at **251:8** (diagnostics attach to the preceding stage call that produced the value). Declaring `tolerance` as `f64[s]` emits `E_UNIT` at **251:33**. Stage type names are doc context absent from the original.
- **Lines 255–258** streams: left as unsupported API. The copy blanking line 245 halts at **258:8** `E_NAME` `unknown function stream::sink` (outermost call reported first); also blanking line 258 hits 257:8 `stream::stage`, and blanking 257–258 hits 256:8 `stream::filter`. Because arguments of unresolved functions are not checked, `hl7_in`, `store`, `parse_results`, and `Event` were not declared (omitting `hl7_in` yields the same 258:8).

### §2.10 Async and Structured Concurrency

We registered [`med.doc_priors`](../../tests/doc/prelude/med/doc_priors.sal) and linked `pacs`, `pid`, `ris`, and `mllp_stream` via `parameters` using existing keys.

- **Lines 282–283**: pass in the full original. Changing `find_studies`'s parameter to `&RisClient` emits `E_PHI` at **283:37**.
- **Line 284**: iterator chains (`into_iter`, `filter`, `collect`) are absent from the prototype (A). Fields of `Study` and `Modality` are unreachable past this diagnostic and were not declared.
- **Line 288** marker `E_BORROW` → actual **288:13** `E_TYPE` (different code). The cause is the return type declared on `fetch_priors` on original line 282, independent of synthetic declarations. A copy deleting line 282's return type matches the marker with `E_BORROW` (`a child task cannot capture a shared structure reference`) on `&pacs` at **288:26**. Tier-1 rules reject this borrow; matching the marker on the unmodified original requires value-returning `spawn` (A).
- **Line 289** marker `E_BORROW` → unobserved in the full original because checking stops at line 288 (independent of `load_reports`'s declaration). In a copy blanking line 288, it depends on the declaration: since the original gives no signature, we declared `Result<Vec<Report>>` by analogy with neighboring `fetch_priors`, yielding **289:13** `E_TYPE` (different code); declaring `void` matches `E_BORROW` on `&ris` at **289:26**, but we did not register `void` merely to manufacture a match.
- **Line 292**: passes with doc `MllpStream` in a copy blanking the scope (lines 287–290); making `next` return a non-`Option` emits `E_TYPE` at **292:18**.
- Tier-1 vs. Tier-2 distinction: what Tier-1 confirmed is `E_BORROW` on lines 288–289 in the respective copies (passing shared struct borrows to child tasks). The original's claim that this block passes under Tier-2 (allowing borrows outside the scope, [CL-15]) can only be checked once #20's Tier-2 checker exists. Independent of borrow rules, missing prototype features are value-returning `spawn` (lines 288–289) and iterator chains (line 284); `for await … { ... }` on line 292 is already supported in doc-omission mode.

The block's verdict changed from blocked to diagnostic mismatch because the doc's line 288 marker and the prototype's diagnostic code genuinely differ; the marker was left untouched. `tools/verify.py` and fixed-count tests do not count this category. Because `tools/quality.py`'s doc-example summary previously omitted diagnostic mismatches, this block was missing from the summary; we added diagnostic mismatches to the summary and status labels with a regression test failing if omitted. "0 mismatches" figures in the roadmap, README, and status docs were status snapshots and updated accordingly; searching the roadmap, `verify.py`, and tests found no requirement making 0 mismatches a P1a exit gate. Matching line 288's marker requires value-returning `spawn`.

### §7.3 Infusion-Rate Contracts

In [`med.doc_rate`](../../tests/doc/prelude/med/doc_rate.sal), we placed `RateError` with the two variants named in the original and `MAX_RATE: f64[mL/h]` with an omitted value. Because this block is a declarations-only module block using both names unqualified—and previously `doc_imports` only worked on statement-body wrappers while `module_imports` only supported non-selective imports—we extended the checker so `doc_imports` also works on standalone module blocks, appending plain and selective imports after the synthetic `module` header and reporting their diagnostics as `wrapper`. Like `module_imports`, it rejects modules already imported by the original and errors if combined with `parameters` (which requires a statement body). [Checker Description](../../tools/doccheck/README.md)

In the full original, line 116's signature passes, though the error variants and `MAX_RATE`'s type are not checked (a copy making `RateError` a fieldless struct and `MAX_RATE` `f64[mg]` emitted the same three diagnostics). In a copy blanking line 117, the body (lines 118–127) passes against the registered declarations: changing `MAX_RATE` to `f64[mg]` emits `E_UNIT` at **123:10**, renaming `AboveLimit` emits `E_NAME` at **124:20**, and turning `RateError` into a struct emits `E_NAME` at **121:20**.

In a reduced execution keeping verbatim lines 114–116 and 118–127 byte-for-byte on their original lines (with synthetic cap `999.9 mL/h`), we verified all branches by checking whether success values matched input and printing error variants; AST, MIR, and native output matched identically:

| Input | Expected and Observed | Defect Caught |
|---|---|---|
| `5.0[mL/h]` | `Ok` (same value) | Rejecting a normal value |
| `MAX_RATE` | `Ok` (same value); line 133 "boundary value passes" | Treating the upper bound as exclusive |
| `999.9000000000001[mL/h]` (next binary64 above cap), `1000.0[mL/h]` | `Err(AboveLimit)` | Clamping values just above cap to cap, or loosening the cap (the over-infusion this example prevents) |
| `9999.0[mL/h]` | `Err(AboveLimit)` | Clamping far-above values to cap (values near the cap alone would not catch a wide-range clamp) |
| `f64::NAN`, `f64::INFINITY`, `-f64::INFINITY` as `f64[mL/h]` | `Err(Invalid)` | Non-finite values slipping past comparisons (negative infinity is rejected by either condition on line 120, so defects isolating only `-∞` are not separately distinguished) |
| `-1.0e-9[mL/h]` (just below 0), `-1.0[mL/h]` | `Err(Invalid)` | Allowing negatives; loosened lower bounds like `r < -0.5[mL/h]` would not be caught by `-1.0` alone |
| `0.0[mL/h]`, `-0.0[mL/h]` | `Ok` (same value); line 117 `v >= 0.0` | Treating lower bound as exclusive, or rejecting `-0.0` by sign bit |

Temporarily mutating the original file failed this test as expected: changing `>` to `>=` on line 123 made `MAX_RATE` return `AboveLimit`; changing line 124 to `return Ok(MAX_RATE);` made `9999` return `Ok(999.9 mL/h)`; dropping `!r.is_finite() ||` on line 120 made NaN return `Ok(nan mL/h)` and infinity return `AboveLimit`; changing `<` to `<=` made `0` return `Invalid`. Two mutations flagged in cross-review (which a single `9999` input would miss) also failed: changing line 124 to `if r < MAX_RATE * 2.0 { return Ok(MAX_RATE); } return Err(RateError::AboveLimit);` made both near-cap values return `Ok(999.9 mL/h)`, and changing line 123 to `r > MAX_RATE * 2.0` made both return `Ok` (same value). A lower-bound mutation flagged on re-check (`r < -0.5[mL/h]` on line 120) also failed with `-1.0e-9` returning `Ok` (same value). The original file was restored.

Differences between full-example checking and reduced execution by original location are summarized below (the earlier reduced check verifying finiteness alone is in [`f64` Finiteness Testing and Explicit Special Values](#f64-finiteness-testing-and-explicit-special-values)):

| Original Location | Full Original Audit | Verified by Reduced Execution | Differed in Reduced Execution |
|---|---|---|---|
| Lines 114–115 `#[req]`, `#[risk_control]` | No diagnostics | Kept on same lines | Trace linking (`salus trace`) and requirement/hazard IDs not checked |
| Line 116 signature | Passes (`RateError` resolved); variants and cap unchecked | Same line | `RateError` and `MAX_RATE` are local declarations in reduced source with synthetic cap |
| Line 117 postcondition | **117:32** `E_TYPE` (`check_rate` stops here) | None | Blanked: prototype cannot pass closures to `map_or`, matching `out` in `post` emits `E_MOVE`, and `is_ok` emits `E_NAME`. Range claim substituted with output comparison |
| Lines 118–127 body | Unchecked | Executed byte-for-byte across 12 inputs above on all three engines | None |
| Lines 128–134 upper-bound test | **132:40** `E_TYPE` (`Err` on RHS lacks expected `Result` type; separate probe shows `==` on `Result` is undefined). Line 133 unchecked | Printed and compared variants and values for both inputs (lines 132–133) via `match` | `match` output instead of `==`; `#[test]`/`#[verifies]` linking on lines 129–130 and `salus test`/`salus verify` not checked |
| Lines 136–141 abnormal-value test | **139:46** `E_NAME` (no `is_err`). Lines 140–141 unchecked | Verified NaN, infinities, and negatives yield `Invalid` | `match` output instead of `is_err()`; `#[test]`/`#[verifies]` linking on lines 136–137 and `salus test` not checked |

Next required are `Result` equality, methods such as `is_err` and `map_or`, passing closures as arguments, and a way to inspect `Result` outcomes inside postconditions.

### Tally

Compared to `4c66154`, only these three blocks changed among 157 compiler records. Tallies across the 107 originals stand at **73** normal passes, **6** matched expected diagnostics, **20** blocked, **1** diagnostic mismatch, and **7** deferred; the 21 original markers stand at 8 matched, 6 unobserved, 1 different code, and 6 deferred. First-diagnostic syntax blocks remain **10**, and design grammar is **157/157** including the guide.

```sh
make -C compiler/prototype
python3 -IB tests/doc/test_compiler_examples.py -k section_2_9_registered -k section_2_10_registered -k section_7_3 -k module_block
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus --json
```

## Dereferencing Borrowed Fields in Pattern Guards

The guard `*measured > *limit * 1.5` on **line 185** of §2.6 is now parsed and checked (issue #92). The full original's first diagnostic shifted from **185:48** `E_SYNTAX` (unary `*`) to **192:39** `E_SYNTAX` (two-argument `Map<K, V>`). The original was not modified.

**Specification and interpretation.** No design doc explicitly specifies dereferencing rules. The [grammar](../../spec/grammar.ebnf) places `*` in `unary_expr`. Item 1 of [03 §3.2](../03-safety.md#32-ownership-and-borrowing) states that assignment and argument passing move by default and copying occurs only for `Copy` types or `.clone()`, while Item 2 introduces shared borrows `&T`; the same section defines `Copy` as integers, floats, `bool`, `char`, and unit/range types whose base is `Copy`. Because the §2.6 example reads pattern bindings from a borrowed `a: &Alarm` with `*`, we treat those bindings as shared references and adopt the narrowest interpretation here:

- Accepted: `*name` on `bool`, `i32`, `i64`, `f32`, `f64` (including unit quantities) bound by matching a borrowed `Vec` element (`for a in &alarms`) or enum payload thereof. The result is a copy with the same type and unit, identically in guards, arm bodies, and statement starts.
- Rejected at `*`: non-references (locals, bindings from owned scrutinees, results of dereferencing, expressions like `*(n + 1)`) emit `E_TYPE`. Borrowed bindings of unsupported types (other integers like `u8`/`u16`/`u32`, range types, `str`) also emit `E_TYPE` but report that dereferencing that type is not yet supported rather than claiming it is not a reference (since they are copyable, the issue is support scope, not moves). Non-copy borrowed values (borrowed enum/struct elements, shared struct parameters, borrowed `String`) emit `E_BORROW` because extracting an owned value from a borrow is a move. `*r = v` emits `E_TYPE`.
- Left out of scope: shared enum parameters (line 183 `a: &Alarm`), other `Copy` values such as range types, assignment through `&mut`, raw pointers, `Deref`, bindings matching an owned scalar (`n` in `for v in &values { match v { n => … } }` is not treated as a reference), and dereferencing inside closures (`move || *n` emits `E_TYPE`, `|| *n` emits capture-rejection `E_BORROW`).
- Unchanged existing behavior: the prototype previously bound scalar bindings of borrowed scrutinees as copies readable by bare name, so mixed expressions like `measured > *limit * 1.5` continue to pass; we did not narrow comparisons to reference-only.

**Implementation.** The parser reads `*` in operand position as dereference. Because multiplicative `*` is consumed first after a left operand, `x * *y` parses as `x * (*y)` and `*limit * 1.5` as `(*limit) * 1.5`. The checker marks copy-scalar bindings produced by borrowed patterns and accepts `*name` only on marked bindings (`check_dereference`). Because the mark attaches only to the binding, `y` in `let y = *measured;` is not a reference. Across all three engines, `*` uses the binding's value directly (AST returns operand value, MIR lowering returns operand slot, native follows MIR). Because accepted operands are copy scalars only, move checking (`ownership.cpp`) required no changes.

**Testing.** Each test targets a specific defect and was verified to fail against intentionally broken compiler mutations (reverted afterward):

| Test | What It Checks | Defect Caught | Broken Compiler Mutation |
|---|---|---|---|
| [Original Comparison](../../tests/doc/test_compiler_examples.py) execution | Lines 176–189 at original coordinates with only line 183 changed to `for a in &alarms`. At cap `100.0[mL/h]`: `150.0` (exact 1.5×), `149.99999999999997`, `50.0` → `Medium`; `150.00000000000003` (next binary64), `300.0` → `High`; `Occlusion` → `High`; `BatteryLow` 9/10 → `Medium`/`Low`. Identical across AST, MIR, native | Comparison direction/boundary, swapping `measured` and `limit`, guard failure hitting wrong arm, single-engine divergence | Changing `>` to `>=` in AST: `150` becomes `High`. Making `*measured` read `limit` in AST: both `High` cases become `Medium`. Negating `*` in MIR: AST passes, MIR fails |
| Arm body in same source | `*measured;` statement and count `4` via `if *measured > *limit` | Different parsing outside guards or at statement start | Fails on both mutations above |
| Line 185 variants in same test | `*measured > 1.5` and `*measured > 150.0[mL]` → **185:58** `E_UNIT`; `**measured` → **185:48** `E_TYPE`; `*a == *a` → **185:48** `E_BORROW`; matching owned `Alarm` → **185:48** `E_TYPE` | Dereference dropping units, dereferencing arbitrary values, moving out of borrowed enum, treating all pattern bindings as references | Dropping units: unitless comparison passes. Allowing non-references: `**measured` and owned scrutinee pass. Allowing non-copy: `*a` turns into `E_TYPE` (incomparable) |
| [Diagnostics Catalog](../../tests/prototype/test_diagnostics_catalog.py) (5 cases) | `*` on local quantity (`E_TYPE`), `*` on struct element with destructor (`E_BORROW`), `*` on borrowed `String` payload (`E_BORROW`, mentions `String`), `*` on borrowed `u8` binding (`E_TYPE`, unsupported type), `*n = 2` (`E_TYPE`) match in message, line, and col across `check`, AST, MIR, and `build` | Divergent rejection across engines, moves leading to double-free, misleading "not a reference" on borrowed values | Non-reference/non-copy mutations fail corresponding cases; removing unsupported-type branch or `String` text fails the two new cases |
| [Expression Parser Table](../../tests/unit/frontend.cpp) (3 rows) | Parse trees of `*m > *l * 1.5`, `x * *y`, `-*x` | Regression altering multiplicative expression parsing | Parsing `*`'s operand as multiplicative expression fails table and original comparison |

The pre-fix build (`5e47a62`) rejected the original-comparison source with `E_SYNTAX` at **185:48**. The original-comparison source also produced identical output under `--sanitize-native` (not added to the test suite).

**Tally.** Compared to the build at `5e47a62`, only §2.6 shifted location among the 21 doc-audit findings. Tallies across the 107 originals remain **73** normal passes, **6** matched expected diagnostics, **20** blocked, **1** diagnostic mismatch, and **7** deferred, with **10** first-diagnostic syntax blocks and **157/157** design grammar.

```sh
make -C compiler/prototype
python3 -IB tests/doc/test_compiler_examples.py -k alarm_guard -k order_example
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus
```

## Captures and Ownership of `move` Closures Passed as Method Arguments

We verified the cause and behavior of `on_message(move |msg: Message| { … })` on **line 136** of the §5.2 MLLP server example, which was previously blocked at `136:21 E_TYPE` (`bind a move closure to a local let or var before calling it`) (issue #9). Neither the original nor compiler sources were changed; we added `export fn on_message<F: Fn>(self, handler: F) -> Server { ... }` to `Server` in doc-only [`med/hl7/v2/mllp.sal`](../../tests/doc/prelude/med/hl7/v2/mllp.sal).

- **Equivalent execution comparison**: Against a standalone receiver (`Server`) without medical libraries, passing a `move |msg: Message|` closure capturing an owned struct (`Guard` with destructor) and `Arc<Client>` directly as an argument vs. binding it to `let handler = move …` first produced identical output (`2612`, `after`) and identical drop order (`drop guard 10`, `drop client 7`) across AST, MIR, and LLVM native.
- **Ownership and type rejections**: Reusing moved `guard` after the call or in a later argument of the same call is rejected with `E_MOVE` (`use of moved value 'guard'`); mismatching the handler parameter type to `Wrong` is rejected with `E_TYPE`; and a capture-mutating `FnMut` inline `move` closure is rejected with `E_TYPE` (`a Fn callback must not mutate or consume its captures`).
- **MLLP original comparison**: Linking doc `on_message` advances past the inline `move` closure on line 136 and lines 137–140 (`fhir.clone()`, `async move`, `msg.typed::<v251::Message>()?`) before stopping at **144:21 `E_MATCH`** (`unreachable match arm`, since doc `v251::Message` has only the `AdtA01` variant). A copy omitting `on_message` reproduces the previous **136:21 `E_TYPE`**. Overall tallies (`accepted=114`, `expected-errors=15`, `blocked=20`, `diagnostic-mismatch=1`, `deferred=7`, design grammar `157/157`) are unchanged.

```sh
python3 -IB tests/doc/test_compiler_examples.py -k test_inline_move_closure_method_argument_matches_bound_closure_and_checks_ownership
python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus
```

## Exhaustive Coordinate, Phase, and Expected-Error Audit of the 22 Blocked Originals from Baseline (`eb01755`) (Issue #35)

As of 2026-12-06 (`1bc26de`), we exhaustively audited all 22 blocked originals from baseline `eb01755` for their initial diagnostic, current coordinates, owning issue or deferred phase, and reachability of any masked `expect-error` markers.

| # | Original Block | Initial Diagnostic at `eb01755` | Current Status & Coordinates at `1bc26de` | Owning Issue / Deferred Phase | `expect-error` Reachability |
|---|---|---|---|---|---|
| 1 | `README.md` 47 | 64:10 `E_NAME` (`Scp.accept`) | **Matched expected diagnostic** (65:19 `E_BORROW`) | #8 (done, PR #110) | Line 65 `E_BORROW` **matched** |
| 2 | `docs/02-syntax.md` 176 (§2.6) | 185:48 `E_SYNTAX` (`*measured`) | Blocked 192:39 `E_SYNTAX` (`Map<K, V>`) | #92 (done, PR #112) → follow-up 2-arg generics | No marker |
| 3 | `docs/02-syntax.md` 201 (§2.7) | 201:1 `E_SYNTAX` (`concept`) | Blocked 209:33 `E_SYNTAX` (`&[T]`) | #34 (done, PR #118) → follow-up slices, `&dyn` | No marker |
| 4 | `docs/02-syntax.md` 245 (§2.9) | 245:15 `E_NAME` (`values`) | Blocked 245:26 `E_TYPE` (inline closure arg) | #93 (done, PR #111) → follow-up non-`move` closure args, P3 streams | No marker |
| 5 | `docs/02-syntax.md` 281 (§2.10) | 282:19 `E_NAME` (`PacsClient`) | **Diagnostic mismatch** 284:16 `E_NAME` (`.into_iter()`), 288:13 `E_TYPE` | #96 (done, PR #111) → follow-up value-returning `spawn`, iterators | Line 288 `E_BORROW` **mismatch** (`wrong-code`), line 289 `E_BORROW` **unreached** (`missing`) |
| 6 | `docs/02-syntax.md` 312 (§2.11) | 312:1 `E_SYNTAX` (in-body `#[derive]`) | Blocked 312:1 `E_SYNTAX` | #29 (done, PR #119, top-level `#[derive(Clone)]`) → follow-up statement attributes, P3 `fhirpath!` | No marker |
| 7 | `docs/02-syntax.md` 411 (§2.13) | 413:1 `E_SYNTAX` (`extern "C"`) | Blocked 413:1 `E_SYNTAX` | #45 (P3 FFI) | No marker |
| 8 | `docs/02-syntax.md` 471 (§2.14) | 473:18 `E_NAME` (`fixtures::ct_slices`) | Blocked 473:18 `E_NAME` | #103 (P1b test context) | No marker |
| 9 | `docs/03-safety.md` 159 (§3.7) | 159:1 `E_SYNTAX` (in-body `struct`) | Blocked 159:1 `E_SYNTAX` | #46 (P3 `med.phi`, `Secret<T>`) | Line 166 `E_PHI` **unreached** (`missing`) |
| 10 | `docs/03-safety.md` 221 (§3.10) | 221:1 `E_NAME` (`Supervisor::new`) | Blocked 221:1 `E_NAME` | #18 (P1b supervisor) | No marker |
| 11 | `docs/05-network-hl7.md` 55 (§5.1) | 55:1 `E_SYNTAX` (statement attr `#[allow]`) | Blocked 55:1 `E_SYNTAX` | #104 (P3 `std.net` plaintext channel) | No marker |
| 12 | `docs/05-network-hl7.md` 88 (§5.2) | 94:15 `E_SYNTAX` (`Phi<Xpn>`) | Blocked 94:15 `E_SYNTAX` | #46 (P3 general `Phi<T>`) | Line 108 `E_TYPE` **unreached** (`missing`) |
| 13 | `docs/05-network-hl7.md` 121 (§5.2) | 136:21 `E_TYPE` (`on_message` move closure) | Blocked 144:21 `E_MATCH` (unreachable `other`) | #9 (done, PR #114) → P3 HL7 message variant set | No marker |
| 14 | `docs/05-network-hl7.md` 165 (§5.2) | 167:24 `E_NAME` (`v251::AdtA01`) | Blocked 167:42 `E_NAME` (`r4::Patient`) | #15 (done, PR #110) → P3 `med.fhir.r4` | No marker |
| 15 | `docs/05-network-hl7.md` 197 (§5.3) | 197:12 `E_NAME` (`Client::connect`) | Blocked 197:12 `E_NAME` | #51 (P3 FHIR REST client) | No marker |
| 16 | `docs/06-pacs-3d.md` 14 (§6.1) | 18:23 `E_SYNTAX` (`tag::PatientName`) | Blocked 18:23 `E_SYNTAX` | #58 (P3b DICOM tags) | No marker |
| 17 | `docs/06-pacs-3d.md` 45 (§6.1) | 45:3 `E_SYNTAX` (`#[derive(DicomIod)]`) | Blocked 46:3 `E_SYNTAX` (`#[iod(CtImage)]`) | #29 (done, PR #119) → P3b DICOM IOD attributes/derives | No marker |
| 18 | `docs/06-pacs-3d.md` 77 (§6.2) | 89:10 `E_NAME` (`Scp.accept`) | Blocked 90:10 `E_NAME` (`accept_transfer_syntaxes`) | #8 (done, PR #110) → P3b/P4 PACS SCP builder | Lines 92 & 97 `E_BORROW` **unreached** (`missing`) |
| 19 | `docs/06-pacs-3d.md` 110 (§6.2) | 110:13 `E_NAME` (`Association::connect`) | Blocked 110:13 `E_NAME` | #74 (P4 DIMSE SCU) | No marker |
| 20 | `docs/06-pacs-3d.md` 129 (§6.3) | 130:11 `E_NAME` (`dicomweb::Client::connect`) | Blocked 130:11 `E_NAME` | #76 (P4 DICOMweb) | No marker |
| 21 | `docs/07-regulatory.md` 114 (§7.3) | 116:37 `E_NAME` (`RateError`) | Blocked 117:32 `E_TYPE` (`map_or` closure arg) | #98 (done, PR #111) → follow-up non-`move` closure args, `Result` methods | No marker |
| 22 | `examples/radiology_gateway.sal` | 29:1 `E_SYNTAX` (`#![safety_class(B)]`) | Blocked 29:1 `E_SYNTAX` | #65 (P5 safety-class profiles) | No marker |

Totals (all 157 items = 107 originals + 50 guide): `design syntax: 157/157 passed`, `accepted=114`, `expected-errors=15`, `blocked=20`, `diagnostic-mismatch=1`, `deferred=7`. Among the 30 markers: `matched=17`, `missing=6` (§2.10 line 289, §3.7 line 166, §5.2 line 108, §6.2 lines 92 & 97, plus 1 separate expected marker outside §2.6), `wrong-code=1` (§2.10 line 288), and `deferred=6`.
