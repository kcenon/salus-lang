# Using the Tools

> **Language**: **English** | [한국어](tools.ko.md)

A single `salus` command handles checking, running, testing, traceability, formatting, and building. This document covers the commands used in everyday work. The debugger and execution recordings are covered separately in [Debugging and Execution Recording](debugging.md). All options are listed in `salus --help` and [Usage](../usage.md).

## Command Overview

| Command | What it does |
|---|---|
| `salus check FILE` | Runs static checks only. Exits 0 with no output on success |
| `salus run FILE` | Checks and runs `main`. Use `--engine mir` to select the MIR interpreter |
| `salus build -o OUT FILE` | Builds a native executable (`--release` enables PIE, stack-protector, symbol stripping, and blocks trace hooks; requires `clang++`) |
| `salus pkg SUBCMD` | Manages package dependencies, `salus.lock`, and local vendoring (`salus pkg --help`) |
| `salus test [FILE\|DIR]` | Runs `#[test]` functions |
| `salus trace [FILE\|DIR]` | Checks links between requirement IDs, implementations, and tests |
| `salus verify FILE.salproj` | Runs check + trace + three-engine tests in one step |
| `salus fmt FILE` | Prints formatted source code |
| `salus units --help` | Lists the supported unit display and input options |
| `salus repl [FILE]` | Evaluates expressions interactively |
| `salus debug FILE` | Launches the MIR source debugger |
| `salus replay REC.salrec` | Replays a recorded execution |
| `salus inspect FILE` | Emits symbol, type, and reference information as JSON for editors |
| `salus project FILE.salproj` | Emits resolved entry source, check scope, and requirements paths as JSON |
| `salus sources DIR --keep REC.salrec` | Finds source files in a replay source store not needed by any recording (deletes only when `--prune` is passed) |

Run `salus --help` to see all options.

The `FILE` argument accepts either a `.sal` source file or a `.salproj` project file.

Exit codes have consistent meanings across commands:

| Code | Meaning |
|---|---|
| 0 | Success |
| 1 | Source diagnostic, failed test, or runtime panic |
| 2 | Tool or environment problem such as invalid options, unreadable files, or replay mismatch |
| 3 | Schedule exploration hit its limit before finishing |

## Checking

```sh
salus check app.sal                     # 첫 오류 하나를 보고한다
salus check --max-errors 50 app.sal     # 서로 독립인 오류를 50개까지 보고한다
salus check --library units.sal         # main이 없는 모듈을 검사한다
```

`run`, `build`, `test`, and `debug` all run the same static checks first. A program that fails checking does not execute.

## Formatting and reading quantities

`salus units format 30.0400 mg` prints `30.04 mg`. Use `--kind measurement` before the value to retain the fractional digits, including trailing zeros. The default is `dose`. Specify the kind at most once.

`salus units parse-entry '30.0400 mg'` returns JSON with `dose_display`, `measurement_display` and `unit`. Supply one line with a value and an explicit unit. Spaces around operators are allowed. Attach an exponent to its symbol, as in `kg/m2`. Empty units and detached exponents such as `mg 5` produce `E_UNIT` and exit 1.

`--allow-alias` selects whole-unit spellings before parsing. For example, `salus units parse-entry --allow-alias 'ml=mL,mmHg=mm[Hg]' '10.0 ml'` uses `mL`. The only supported pairs are `ml=mL`, `mmHg=mm[Hg]` and `mcg=ug`. The parser already recognizes `mcg`. Selecting the last pair also changes its output spelling to `ug`.

**Compatibility change.** Earlier versions allowed arbitrary replacements, including changing a recognized unit without converting the value. Unsupported, repeated or malformed pairs now exit 2, even if the entry uses another unit. For scale changes use an explicit conversion in [Salus source](safety.md).

## Choosing an Execution Mode

```sh
salus run app.sal                       # AST 인터프리터
salus run --engine mir app.sal          # MIR 인터프리터
salus run --input data.txt app.sal      # 표준 입력 대신 파일을 읽힌다
salus run --trace-tasks app.sal         # 태스크 스케줄 이벤트를 표준 오류에 쓴다
salus run --trace-result app.sal        # main의 반환값을 표준 오류에 쓴다
salus build -o app app.sal && ./app
```

You can override the compiler used for native builds with the `SALUS_CLANGXX` environment variable. `salus build --sanitize-native` builds an executable with ASan and UBSan enabled (first run `make -C compiler/prototype all sanitized-runtime`).

## Testing

Mark a zero-argument function with `#[test]` to define a test. Both synchronous and asynchronous functions are supported. Returning normally passes; panicking on an assertion or contract fails. A file containing only tests does not need a `main` function.

```sh
salus test examples/logic.sal                                   # AST에서 실행
salus test --engines=both examples/logic.sal                    # AST·MIR·네이티브 대조
salus test --list examples/logic.sal                            # 이름과 위치만 본다
salus test --filter zero_groups_skip_division examples/logic.sal
salus test --json examples                                      # 디렉터리 아래를 모두 실행하고 JSON으로 낸다
```

```text
passed zero_groups_skip_division (examples/logic.sal:16)
passed group_size_boundary (examples/logic.sal:21)
2 passed, 0 failed, 0 errors
```

`--engines=both` runs each test separately on all three engines and compares standard output, audit logs, return values, and panic locations byte-for-byte. Any mismatch reports `E_TEST_DIFF`. Because this verifies that behavior observed in the interpreter matches the compiled binary, running with this option before committing is recommended.

Each test starts with empty input and a fresh schedule. Pass `--input FILE` if a test requires input.

## Requirements Traceability

Annotating source code with requirement and risk-control IDs lets the tool locate which functions implement them and which tests verify them.

```salus
module batch;

#[req("REQ-BATCH-SIZE")]
#[risk_control("RC-CAPACITY", hazard = "HZ-OVERFLOW")]
export fn accepts_count(count: i32) -> bool {
    count >= 1 && count <= 8
}

fn main() {
    io::println(accepts_count(8));
}

#[test]
#[verifies("REQ-BATCH-SIZE", "RC-CAPACITY")]
fn accepts_endpoints() {
    assert(accepts_count(1));
    assert(accepts_count(8));
}

#[test]
#[verifies("RC-CAPACITY")]
fn rejects_outside_range() {
    assert(!accepts_count(0));
    assert(!accepts_count(9));
}
```

```text
true
```

| Attribute | Target | Meaning |
|---|---|---|
| `#[req("ID")]` | Implementation function | This function implements the requirement |
| `#[risk_control("ID", hazard = "HZ-...")]` | Implementation function | This function implements the risk control for the named `hazard` |
| `#[verifies("ID", ...)]` | `#[test]` function | This test verifies the listed IDs |

```sh
salus trace examples/traceability.sal                                   # ID별 구현과 테스트 위치
salus trace --requirements ids.txt examples/traceability.sal            # 목록의 ID가 모두 구현·검증되었는지
salus test --verifies RC-CAPACITY --engines=both examples/traceability.sal   # 그 ID의 테스트만 실행
```

```text
RC-CAPACITY [risk_control, hazard=HZ-OVERFLOW]
  implementation examples/traceability.sal:5:11 accepts_count
  test examples/traceability.sal:15:4 accepts_endpoints
  test examples/traceability.sal:22:4 rejects_outside_range
REQ-BATCH-SIZE [requirement]
  implementation examples/traceability.sal:5:11 accepts_count
  test examples/traceability.sal:15:4 accepts_endpoints
2 IDs, 0 issues (static links)
```

A requirements list file is a plain text file with one ID per line. If a listed ID has no implementation, `E_TRACE_IMPLEMENTATION` is reported; if it has no verifying test, `E_TRACE_TEST` is reported, and the exit code is 1.

`trace` only verifies that **static links exist**. Determining whether a test adequately verifies its requirement remains a human judgment.

### Finding Tests to Rerun After Code Changes

```sh
salus trace --impact 970f286..b6912f6 examples/traceability.sal
```

This reports functions modified between two Git commits, the IDs linked to them, and the tests that should be rerun. It follows call relationships (including contracts and destructors) and ignores functions with only comment or whitespace changes. Uncommitted edits are not compared. Range notations `REV`, `BASE..TIP`, and `BASE...TIP` are supported.

## Project Files (.salproj)

Use a `.salproj` file to share the entry file and verification scope across your team, CI, and editor.

```salproj
entry "app.sal";                        // 필수. 실행할 시작 소스
checks ".";                             // 테스트와 추적에서 읽을 파일이나 폴더. 생략하면 entry
requirements "requirements.txt";        // 구현·검증되어야 할 요구사항 ID 목록
```

Paths are resolved relative to the directory containing the `.salproj` file. The directory containing `entry` becomes the module root.

```sh
salus run examples/traceability.salproj         # entry를 실행한다
salus verify examples/traceability.salproj      # 검사 → 추적 → 세 실행기 테스트
salus project examples/traceability.salproj     # 해석된 경로를 JSON으로 본다
```

`verify` is convenient as a single-line CI check. It checks the entry source, verifies traceability links when `requirements` is set, and compares test results across AST, MIR, and native engines. If no tests are found, it fails with `E_TEST_NONE`.

## Formatting

```sh
salus fmt app.sal                       # 서식을 맞춘 소스를 표준 출력에 쓴다
salus fmt --check app.sal               # 바꿀 것이 있으면 종료 코드 1(CI용)
salus fmt --indent-width 2 --stdin < app.sal
```

The default indentation is 4 spaces. Use `--indent-width 1` through `16` or `--use-tabs` to customize it. Because `fmt` does not modify files in place, redirect output to a temporary file and move it over the original to overwrite.

## Interactive Interpreter (REPL)

```sh
salus repl examples/prototype.sal
```

```text
salus> let mass = total(250[mg], 750[mg])
mass : f64[g]
salus> :type mass
f64[g]
salus> mass
1 g
salus> :own mass
mass : f64[g] (copy)
salus> :quit
```

| Input | Action |
|---|---|
| Expression, `let name = expr` | Evaluates and keeps bindings. Adding a trailing `;` suppresses printing the result |
| `:type expr` | Shows the type without executing |
| `:own name` | Shows ownership state (`copy`, `owned`, `moved`, `partially moved`) |
| `:load path` | Checks a module and opens a fresh scope |
| `:reset` | Clears bindings and restarts in the same module |
| `:{` ... `:}` | Multi-line input block |
| `:trace on` / `:trace off` | Toggles task schedule event output |
| `:help`, `:quit` | Shows help or exits |

Inputs with type or ownership errors are not executed. String and protected-value results are displayed as `<masked>`. `salus repl --engine native module.sal` compiles functions to native code before calling them and lets you replace function bodies with `:reload`. [Native REPL hot reload](../usage.md#hot-reloading-function-bodies-in-the-native-repl)

## Delegating Code to AI

When asking an AI to write a Salus function, provide three things:

1. The module declaration for the first line (for example, `module study;`)
2. The function signature: parameter and return types and units
3. Boundary conditions: whether endpoints are inclusive and how empty input should be handled

Check the generated code first with `salus check --library`, then add `#[test]` cases covering boundary values and run `salus test --engines=both`. Prompt examples and measured results are in [Usage](../usage.md#delegating-salus-function-authoring-to-ai).
