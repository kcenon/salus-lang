# Tutorial: Building an Infusion Rate Checker

> **Language**: **English** | [한국어](tutorial.ko.md)

In this tutorial, you will build a small program from start to finish: a checker that reads an IV bag code and an infusion pace, calculates the hourly pump rate, and rejects any rate the pump cannot be set to. Along the way you will use units, range types, `Result`, `match`, input handling, tests, requirements traceability, a project file, and the debugger. Expect about 30 minutes.

This tutorial assumes you have completed [Getting Started](getting-started.md) and have the `salus` command available. Every Salus example below has been executed on all three engines (AST, MIR, and native) and verified to produce the shown output.

> The numbers and rules in this tutorial are invented solely for learning the syntax. They are not clinical guidelines and must not be used for real infusion pumps or prescription checks.

## What We Will Build

| Input line | Meaning | Output |
|---|---|---|
| `M\|STD` | 500 mL bag at standard pace (4 hours) | `M STD: 125 mL/h` |
| `L\|STAT` | 1000 mL bag in 30 minutes | `L STAT: rate out of range` |
| `X\|STD` | Unknown bag code | `unknown bag X` |
| `END` | End of input | Count of accepted orders |

Create a working directory and work inside it. Name the source file `check.sal`.

## Step 1: Computing with Units

Dividing volume by time gives an infusion rate. Put units directly on the parameters and return type.

```salus
module infusion_check;

fn rate(volume: f32[mL], duration: f32[h]) -> f32[mL/h] {
    volume / duration
}

fn main() {
    io::println(rate(500.0[mL], 4.0[h]));
    io::println(rate(1000.0[mL], 0.5[h]));
}
```

```text
125 mL/h
2000 mL/h
```

```sh
salus run check.sal
```

- Appending `[unit]` to a number such as `500.0[mL]` produces a quantity. The checker derives the resulting unit `mL/h` from the division and checks it against the return type.
- We chose `f32` as the underlying type here because the range type in Step 3 accepts `f32` (not `f64`) among floating-point types. For calculations that do not need a range type, `f64` is the usual choice. [Quantities with Units](safety.md#quantities-with-units)

## Step 2: Seeing What the Checker Catches

Try passing 30 minutes directly in minutes.

```salus
module infusion_check;

fn rate(volume: f32[mL], duration: f32[h]) -> f32[mL/h] {
    volume / duration
}

fn main() {
    io::println(rate(500.0[mL], 30.0[min])); // expect-error: E_UNIT
}
```

```text
check.sal:8:33: [E_UNIT] argument 2 (`duration`) of `rate` expects f32[h] but receives f32[min]
```

Minutes and hours share the same dimension, yet Salus never converts implicitly. This prevents mistakes like reading 30 as hours and infusing 60x too slowly or 60x too fast before the program ever runs. Execution does not start and the exit code is 1.

There are two ways to fix this:

- Write the value in the expected unit: `0.5[h]`. This tutorial takes that approach.
- For `f64` quantities, convert explicitly with `30[min] as f64[h]`. An `as` cast on `f32` quantities cannot change units (`an f32 cast cannot remove or change a unit`).

## Step 3: Range Types and Failure Values

Suppose the pump can only be set between 0.1 and 999 mL/h. Encoding that range in a type means any function receiving a `PumpRate` never needs to re-validate its bounds. Because an unknown bag code and an out-of-range rate are distinct failures, model them with an enum.

```salus
module infusion_check;

type PumpRate = f32[mL/h] in 0.1..=999.0;

enum Rejected {
    UnknownBag(str),
    OutOfRange,
}

fn bag_volume(code: str) -> Result<f32[mL], Rejected> {
    match code {
        "S" => Ok(100.0[mL]),
        "M" => Ok(500.0[mL]),
        "L" => Ok(1000.0[mL]),
        other => Err(Rejected::UnknownBag(other)),
    }
}

fn plan(bag: str, duration: f32[h]) -> Result<PumpRate, Rejected> {
    let volume = bag_volume(bag)?;
    match PumpRate::new(volume / duration) {
        Ok(rate) => Ok(rate),
        Err(_) => Err(Rejected::OutOfRange),
    }
}

fn report(bag: str, duration: f32[h]) {
    match plan(bag, duration) {
        Ok(rate) => io::println(f"{bag}: {rate}"),
        Err(Rejected::UnknownBag(name)) => io::println(f"unknown bag {name}"),
        Err(Rejected::OutOfRange) => io::println(f"{bag}: rate out of range"),
    }
}

fn main() {
    report("M", 4.0[h]);
    report("L", 0.5[h]);
    report("X", 1.0[h]);
}
```

```text
M: 125 mL/h
L: rate out of range
unknown bag X
```

Four new constructs were introduced:

| Code | What it does |
|---|---|
| `type PumpRate = f32[mL/h] in 0.1..=999.0;` | A type that cannot hold out-of-range values; `PumpRate::new(value)` returns a `Result` |
| `Result<f32[mL], Rejected>` | Return type for fallible functions: `Ok(value)` on success, `Err(error)` on failure |
| `bag_volume(bag)?` | Returns the same error immediately on failure, or unwraps the value on success |
| `other => Err(Rejected::UnknownBag(other))` | Binds any remaining string to `other` and wraps it in the error |

Because `PumpRate::new` fails with the built-in `Error` type, you cannot forward it directly with `?`. `?` requires matching error types, so `plan` translates the error with `match`.

**The checker catches missing cases.** Delete the `Err(Rejected::OutOfRange) => ...` line in `report` and run `salus check check.sal`; the checker points to the start of the `match`:

```text
check.sal:28:5: [E_MATCH] non-exhaustive match: missing a payload of Result<PumpRate, Rejected>::Err; add an unguarded arm
```

Whenever you add a new variant to `Rejected` later, every `match` that forgets to handle it is flagged the same way. Restore the deleted line and continue.

## Step 4: Reading Input and Adding Tests

Accept the infusion pace as a code too, and read orders line by line from standard input. At the bottom, add two tests and link requirement and risk-control IDs to the implementation and tests. Here is the complete file—replace `check.sal` with this:

```salus
module infusion_check;

// stdin: M|STD\nL|STAT\n\nX|STD\nM|NOW\nEND\nS|STD\n

type PumpRate = f32[mL/h] in 0.1..=999.0;

enum Rejected {
    UnknownBag(str),
    UnknownPace(str),
    OutOfRange,
}

fn bag_volume(code: str) -> Result<f32[mL], Rejected> {
    match code {
        "S" => Ok(100.0[mL]),
        "M" => Ok(500.0[mL]),
        "L" => Ok(1000.0[mL]),
        other => Err(Rejected::UnknownBag(other)),
    }
}

fn pace_duration(code: str) -> Result<f32[h], Rejected> {
    match code {
        "SLOW" => Ok(8.0[h]),
        "STD" => Ok(4.0[h]),
        "STAT" => Ok(0.5[h]),
        other => Err(Rejected::UnknownPace(other)),
    }
}

#[req("REQ-RATE")]
#[risk_control("RC-RATE-LIMIT", hazard = "HZ-OVERINFUSION")]
fn plan(bag: str, pace: str) -> Result<PumpRate, Rejected> {
    let volume = bag_volume(bag)?;
    let duration = pace_duration(pace)?;
    match PumpRate::new(volume / duration) {
        Ok(rate) => Ok(rate),
        Err(_) => Err(Rejected::OutOfRange),
    }
}

fn main() {
    var accepted: i32 = 0;
    var seen: i32 = 0;
    while true {
        let raw = io::read_line();
        if raw == "" {
            break;
        }
        let line = text::field(raw, "\n", 0);
        if line == "" {
            continue;
        }
        if line == "END" {
            break;
        }
        seen += 1;
        let bag = text::field(line, "|", 0);
        let pace = text::field(line, "|", 1);
        match plan(bag, pace) {
            Ok(rate) => {
                accepted += 1;
                io::println(f"{bag} {pace}: {rate}");
            },
            Err(Rejected::UnknownBag(name)) => io::println(f"unknown bag {name}"),
            Err(Rejected::UnknownPace(name)) => io::println(f"unknown pace {name}"),
            Err(Rejected::OutOfRange) => io::println(f"{bag} {pace}: rate out of range"),
        }
    }
    io::println(f"{accepted} of {seen} accepted");
}

#[test]
#[verifies("REQ-RATE")]
fn divides_volume_by_duration() {
    match plan("M", "STD") {
        Ok(rate) => assert(rate == PumpRate::of(125.0[mL/h])),
        Err(_) => assert(false),
    }
}

#[test]
#[verifies("RC-RATE-LIMIT")]
fn rejects_rates_the_pump_cannot_set() {
    match plan("L", "STAT") {
        Err(Rejected::OutOfRange) => {},
        _ => assert(false),
    }
    match plan("L", "SLOW") {
        Ok(_) => {},
        Err(_) => assert(false),
    }
}
```

```text
M STD: 125 mL/h
L STAT: rate out of range
unknown bag X
unknown pace NOW
1 of 4 accepted
```

Save the sample input to a file and run the program:

```sh
printf 'M|STD\nL|STAT\n\nX|STD\nM|NOW\nEND\nS|STD\n' > orders.txt
salus run --input orders.txt check.sal
```

- The `// stdin: ...` comment on line 3 is a marker read by this guide's automated test runner; it is not a language feature and can be removed.
- `io::read_line()` includes the trailing newline and returns an empty string at EOF. `text::field(raw, "\n", 0)` strips the newline.
- Blank lines are skipped with `continue`, and `S|STD` after `END` is never read.
- There is no implicit conversion from `str`, so this step maps symbolic pace codes (`SLOW`, `STD`, `STAT`) with `match`; when parsing numeric strings, use `strings::parse_i32` / `strings::parse_i64` (from `salus.strings`) or `text::parse_i32` / `text::parse_i64`.
- `#[test]` functions live in the same file as `main`. `PumpRate::of(...)` is a compile-time-checked constructor for constant values.

## Step 5: Verifying with the Tools

### Testing Across All Three Engines

```sh
salus test --engines=both check.sal
```

```text
passed divides_volume_by_duration (check.sal:75)
passed rejects_rates_the_pump_cannot_set (check.sal:84)
2 passed, 0 failed, 0 errors
```

`--engines=both` runs each test separately in the AST interpreter, MIR interpreter, and native executable and compares the results (requires `clang++`). This confirms that behavior seen in the interpreter matches the compiled binary.

### Checking Requirements Traceability

The tool locates links across IDs attached with `#[req]`, `#[risk_control]`, and `#[verifies]`.

```sh
salus trace check.sal
```

```text
RC-RATE-LIMIT [risk_control, hazard=HZ-OVERINFUSION]
  implementation check.sal:33:4 plan
  test check.sal:84:4 rejects_rates_the_pump_cannot_set
REQ-RATE [requirement]
  implementation check.sal:33:4 plan
  test check.sal:75:4 divides_volume_by_duration
2 IDs, 0 issues (static links)
```

If you remove the `#[verifies(...)]` line from `rejects_rates_the_pump_cannot_set` and rerun, `trace` emits `E_TRACE_TEST` reporting that risk control `RC-RATE-LIMIT` has no verifying test. The tool checks only that **a static link exists**; whether the test is sufficient remains a human judgment.

### Verifying Everything with a Project File

Create two files in the same directory. Put only requirement IDs (one per line) in the requirements list; risk-control IDs (`RC-...`) are read from `#[risk_control]` in source and should not be listed there (listing them causes `E_TRACE_CONFLICT`).

```sh
printf 'REQ-RATE\n' > requirements.txt
printf 'entry "check.sal";\nrequirements "requirements.txt";\n' > check.salproj
salus verify check.salproj
```

`verify` runs checking, traceability, and three-engine testing in sequence and exits non-zero if any step fails. Seeing `2 passed, 0 failed, 0 errors` on the final line means everything passed—a single line you can drop into CI. [Project Files](tools.md#project-files-salproj)

### Building a Native Executable

```sh
salus build -o check check.sal
./check < orders.txt
```

The output matches the interpreter, and the built binary runs without `salus` or the source file. Use `salus build --release -o check check.sal` for `-O3` optimization, PIE, stack-protector, symbol stripping, and release trace/record guards (`CL-01`); binary code signing and product deployment qualification remain separate release processes (`SECURITY.md`, `07-regulatory.md`).

## Step 6: Inspecting with the Debugger

Set a breakpoint on line 36 (the range check) and inspect the values.

```sh
salus debug --input orders.txt check.sal
```

```text
(salus) b 36
breakpoint on line 36
(salus) c
[breakpoint] plan at check.sal:36:5 (task 1, frame 2)
(salus) locals
  bag: str = <masked>
  pace: str = <masked>
  volume: f32[mL] = 500 mL
  duration: f32[h] = 4 h
(salus) bt
#0 plan at check.sal:36:5 (frame 2)
#1 main at check.sal:60:9 (frame 1)
(salus) q
```

- Quantities are displayed with their units.
- Strings are shown as `<masked>`. Because strings may contain patient information, the debugger never displays them, and breakpoint conditions cannot compare strings.
- To stop only on a specific order, add a scalar condition: `b 36 if duration == 0.5[h]` breaks only on the 30-minute order (`L|STAT`).
- Pressing `c` again stops at the next order. In VS Code, **F5** opens the same debugger. [Debugging and Execution Recording](debugging.md)

## Try Going Further

| Exercise | What to use |
|---|---|
| Add a 250 mL bag `P` | Add an arm to `bag_volume` and add a test |
| Add a "missing pace" rejection reason for empty pace codes | Add a variant to `Rejected`; the checker points out every `match` to update |
| Print the maximum accepted rate at the end | Optional `PumpRate?` with `??`, or a `var` with comparisons |
| Group bag and pace into an `Order` struct and pass `plan(&order)` | [Structs](language.md#structs), [Borrowing](safety.md#borrowing) |
| Move the lookup tables to `pump/tables.sal` | [Splitting Across Files](language.md#splitting-across-files): `export fn` and `import pump.tables;` |
| Record a failing run and inspect it later | `salus run --record`, `salus replay --debug`. [Execution Recording](debugging.md#recording-and-replay) |

## Features Used in This Tutorial

| Topic | Detailed reference |
|---|---|
| Unit quantities, explicit conversions | [Safety: Quantities with Units](safety.md#quantities-with-units) |
| Range types | [Safety: Range Types](safety.md#range-types) |
| `Result`, `?`, error enums | [Safety: Failures as Values](safety.md#failures-as-values-result-and-) |
| `match` and exhaustiveness checking | [Language: Enums and match](language.md#enums-and-match) |
| Reading input | [Language: Strings and I/O](language.md#strings-and-io) |
| Testing, traceability, project files | [Using the Tools](tools.md) |
| Debugger | [Debugging and Execution Recording](debugging.md) |
| Diagnostic code meanings | [Resolving Diagnostics](diagnostics.md) |
