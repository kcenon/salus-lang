# Getting Started

> **Language**: **English** | [한국어](getting-started.ko.md)

This guide covers building the prototype and checking, running, testing, and building your first program. Following it from start to finish takes about 10 minutes.

## Prerequisites

| Tool | Purpose | If missing |
|---|---|---|
| C++20 compiler (`clang++` or `g++`) and GNU Make 3.81 or later | Building the `salus` prototype | Cannot get started |
| `clang++` | Native executables for `salus build` and `salus test --engines=both` | Only the interpreters (`run`, `debug`, `repl`) can be used |
| Python 3.9 or later | Repository verification script (`tools/verify.py`) | Not required to use the language |
| Git | `salus trace --impact` | Only that command is unavailable |

The tested environments are macOS arm64 and Linux x86-64. Behavior on other platforms has not been verified.

## Building

Run these commands from the repository root (the directory containing `README.md` and `compiler/`).

```sh
make -C compiler/prototype
alias salus="$PWD/compiler/prototype/build/salus"
salus --help
```

All commands in this guide assume you run them from the repository root with the alias above. If you do not set the alias, use `compiler/prototype/build/salus` in place of `salus`.

To verify your installation in one step, run the verification script. Your setup is ready if it finishes reporting that automated verification passed with 55/55 verification cases passing (as of 2026-11-26).

```sh
python3 -IB tools/verify.py
```

## First Program

Create a file named `hello.sal` and write the following:

```salus
module hello;

fn main() {
    let name = "Salus";
    io::println(f"안녕, {name}!");
}
```

```text
안녕, Salus!
```

- The first declaration in a file must be `module name;`. Omitting it produces `E_SYNTAX`.
- Execution starts in `main`.
- `f"..."` interpolates expressions inside braces into the string. Without `f`, the braces are printed literally.

## Check, Run, and Build

The same source file can be executed in three ways. All three must produce the same output and exit code.

```sh
salus check hello.sal                 # 정적 검사만 한다. 통과하면 출력 없이 종료 코드 0이다
salus run hello.sal                   # 검사한 뒤 AST 인터프리터로 실행한다
salus run --engine mir hello.sal      # 검사한 뒤 MIR 인터프리터로 실행한다
salus build -o hello hello.sal        # MIR을 LLVM으로 내려 실행 파일을 만든다(clang++ 필요)
./hello
```

| Mode | When to use |
|---|---|
| `run` (AST) | Fastest way to try code. Supports all prototype syntax |
| `run --engine mir` | Runs on the same execution engine used by the debugger and execution recordings |
| `build` | Produces a standalone executable that runs without the compiler or source. CPU jobs run on real worker threads |

If a source file that passes `check` contains syntax not yet supported by the MIR lowering pass, `run --engine mir` and `build` report the location with `E_MIR`. In that case, use the AST interpreter.

## Reading Errors

Diagnostics follow the format `file:line:column: [CODE] description`. The following program adds milligrams and grams directly:

```salus
module dose;

fn main() {
    let total = 250.0[mg] + 0.75[g]; // expect-error: E_UNIT
    io::println(total);
}
```

```text
dose.sal:4:27: [E_UNIT] cannot add f64[mg] and f64[g]; both measure the same dimension at a different scale and Salus never converts implicitly; convert explicitly with `as f64[mg]`
```

Following the message, replacing the right-hand operand with `0.75[g] as f64[mg]` prints `1000 mg`. If there is even one static diagnostic, the program does not run and exits with code 1. Causes and fixes for each diagnostic code are documented in [Resolving Diagnostics](diagnostics.md).

To see multiple errors at once, run `salus check --max-errors 50 file.sal`. The default stops at the first error.

## Adding a Test

Write tests in the same file by annotating a zero-argument function with `#[test]`.

```salus
module rate;

fn ml_per_hour(volume: f64[mL], duration: f64[h]) -> f64[mL/h] {
    volume / duration
}

fn main() {
    io::println(ml_per_hour(500[mL], 4[h]));
}

#[test]
fn divides_volume_by_time() {
    assert(ml_per_hour(500[mL], 4[h]) == 125[mL/h]);
    assert(ml_per_hour(0[mL], 1[h]) == 0[mL/h]);
}
```

```text
125 mL/h
```

```sh
salus test rate.sal                   # AST 인터프리터에서 실행한다
salus test --engines=both rate.sal    # AST·MIR·네이티브에서 실행하고 결과를 대조한다
```

If the last line reads `1 passed, 0 failed, 0 errors`, the test passed. `--engines=both` reports `E_TEST_DIFF` if output, return value, or panic location differs across any of the three engines.

## Using VS Code

The extension package (VSIX) is not tracked in Git, so it is not present in a fresh clone. Build and install it with Node.js 22 or later and npm. The packaging command rebuilds `salus` for the current machine and bundles it into the extension.

```sh
cd editors/vscode
npm ci
npm run package                                 # salus-<플랫폼>-<버전>.vsix를 만든다
code --install-extension "$(ls -t salus-*.vsix | head -n 1)"    # 방금 만든 파일 하나를 설치한다
```

Pass only a single file to `--install-extension`. If older VSIX files are present in the directory, a glob like `salus-*.vsix` can install the wrong version; pick the newest file as shown above or pass the exact filename printed by the package command.

If you already have a distributed VSIX file, install it directly with `code --install-extension file.vsix`.

When you open a `.sal` file, diagnostics appear in the **Problems** panel as you edit, and you can run the file with the **▶ Run Current File** button in the top right. **F5** launches the MIR debugger. See the [extension README](../../editors/vscode/README.md) for full details.

## What to Read Next

- To learn the syntax step by step: [Language Tour](language.md)
- For safety features such as units, ownership, and protected values: [Types for Safety](safety.md)
- For runnable examples in the repository: [`examples/`](../../examples/) and [Language Examples](../../examples/language/README.md)
