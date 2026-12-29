# Getting Started

> **Language**: **English** | [한국어](getting-started.ko.md)

This guide covers building the prototype and checking, running, testing, and building your first program. Following it from start to finish takes about 10 minutes.

![Salus Developer & Verification Workflow](../images/diagrams/dev-workflow-lifecycle.svg)

## Prerequisites

| Tool | Purpose | If missing |
|---|---|---|
| C++20 compiler (`clang++` or `g++`) and GNU Make 3.81 or later | Building the `salus` prototype | Cannot get started |
| `clang++` | Native executables for `salus build` and `salus test --engines=both` | Only the interpreters (`run`, `debug`, `repl`) can be used |
| Python 3.9 or later | Repository verification script (`tools/verify.py`) | Not required to use the language |
| Git | `salus trace --impact` | Only that command is unavailable |

The tested environments are Linux x86-64 (`x86_64-unknown-linux-gnu`), Linux arm64 (`aarch64-unknown-linux-gnu`), and macOS arm64 (`aarch64-apple-darwin`). Windows native builds are unsupported (`ADR-013`, fail-closed; use WSL2 or Linux Docker). [Platform Support](../container.md#platform-support-tiers)

## Installing a Prebuilt Release

Extract the release archive for your platform and run `install.sh` from the extracted directory:

```sh
tar -xzf salus-<platform>.tar.gz
cd salus-<platform>
./install.sh                  # Installs into ~/.local (or pass --prefix /usr/local)
```

If you prefer not to run `install.sh`, keep `bin/` and `share/salus/` together inside the extracted directory and add `<extracted>/bin` to `PATH`. Copying only `bin/salus` without `share/salus/` causes `E_MODULE_NOT_FOUND` for `salus.*` modules unless `share/salus/` is installed under a standard prefix or `SALUS_STDLIB_DIR` / `SALUS_HOME` is set.

## Building

Run these commands from the repository root (the directory containing `README.md` and `compiler/`).

```sh
make -C compiler/prototype
alias salus="$PWD/compiler/prototype/build/salus"
salus --help
```

All commands in this guide assume you run them from the repository root with the alias above. If you do not set the alias, use `compiler/prototype/build/salus` in place of `salus`.

To verify your installation in one step, run the verification script. Your setup is ready if it finishes reporting that automated verification passed with 58/58 verification cases passing.

```sh
python3 -IB tools/verify.py
```

## First Program

Create a file named `hello.sal` and write the following:

```salus
module hello;

fn main() {
    let name = "Salus";
    io::println(f"Hello, {name}!");
}
```

```text
Hello, Salus!
```

- The first declaration in a file must be `module name;`. Omitting it produces `E_SYNTAX`.
- Execution starts in `main`.
- `f"..."` interpolates expressions inside braces into the string. Without `f`, the braces are printed literally.

## Check, Run, and Build

The same source file can be executed in three ways. All three must produce the same output and exit code.

```sh
salus check hello.sal                 # Static checks only; exits 0 silently on success
salus run hello.sal                   # Check then run on the MIR VM (default)
salus run --engine ast hello.sal      # Check then run with the AST interpreter
salus build -o hello hello.sal        # Lower MIR via LLVM into a native executable (requires clang++)
./hello
```

| Mode | When to use |
|---|---|
| `run` (MIR VM) | Default no-compile interpreter; runs on the same engine used by the debugger and execution recordings |
| `run --engine ast` | Runs on the AST reference interpreter |
| `build` | Produces a standalone executable that runs without the compiler or source. CPU jobs run on real worker threads |

If a source file that passes `check` contains syntax not yet supported by the MIR lowering pass, `run`, `build`, and `debug` report the location with `E_MIR`. In that case, use `salus run --engine ast`.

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
salus test rate.sal                   # Run on the MIR VM (default)
salus test --engines=both rate.sal    # Cross-check AST, MIR, and native outputs
```

If the last line reads `1 passed, 0 failed, 0 errors`, the test passed. `--engines=both` reports `E_TEST_DIFF` if output, return value, or panic location differs across any of the three engines.

## Using VS Code and Antigravity

The repository provides shared IDE launch, task, and extension configuration in [`.vscode/launch.json`](../../.vscode/launch.json), [`.vscode/tasks.json`](../../.vscode/tasks.json), and [`.vscode/extensions.json`](../../.vscode/extensions.json). Release archives also bundle the platform `.vsix` package under `editors/vscode/` and these IDE templates under `share/salus/vscode/`, and GitHub Releases publish signed `.vsix` packages (`linux-x64`, `linux-arm64`, `darwin-arm64`).

To install a prebuilt `.vsix` package from a release archive or GitHub Releases:

```sh
code --install-extension salus-<platform>-<version>.vsix   # VS Code
agy --install-extension salus-<platform>-<version>.vsix    # Antigravity (or Extensions -> Install from VSIX)
```

To build the extension package from source (Node.js 22+ and npm required; rebuilds `salus`, `libsalus_rt.a`, and bundles `share/salus/stdlib` + `runtime/abi`):

```sh
cd editors/vscode
npm ci
npm run package                                 # Builds salus-<platform>-<version>.vsix
code --install-extension "$(ls -t salus-*.vsix | head -n 1)"    # Installs the newest package built above
```

Pass only a single file to `--install-extension`. If older VSIX files are present in the directory, a glob like `salus-*.vsix` can install the wrong version; pick the newest file as shown above or pass the exact filename printed by the package command.

When you open the repository or a `.sal` / `.salproj` file in VS Code or Antigravity:

- Diagnostics appear in the **Problems** panel as you edit, and you can run the file with the **▶ Run Current File** button in the top right.
- Open the **Run and Debug** panel (`Cmd/Ctrl+Shift+D`) and select preconfigured `.vscode/launch.json` profiles such as **Salus: Debug Active File (MIR)** (**F5**), **Salus: Run Active File (AST)**, **Salus: Build & Run Active File (Native)**, **Salus Extension: Launch Extension Host**, or **C++ Compiler: Debug salus CLI (LLDB)**. See the [extension README](../../editors/vscode/README.md) for full details.

## What to Read Next

- To learn the syntax step by step: [Language Tour](language.md)
- For safety features such as units, ownership, and protected values: [Types for Safety](safety.md)
- For runnable examples in the repository: [`examples/`](../../examples/) and [Language Examples](../../examples/language/README.md)
