# Quick Reference

> **Language**: **English** | [한국어](cheatsheet.ko.md)

Syntax and commands that work in the current prototype, collected on one page. Explanations and runnable examples are in the documents linked at the end of each section. If this is your first time reading, start with [Getting Started](getting-started.md) and [Language Tour](language.md).

## File Structure

| Construct | Form |
|---|---|
| Module declaration (first declaration in file, required) | `module clinic.queue;` |
| Imports | `import dose.rate;` → `rate::f(…)` · `import dose.rate as r;` · `import dose.rate.{f};` · `import dose.rate.*;` |
| Exports | `export fn …`, `export struct …`, `export const …` |
| Entry point | `fn main() { … }` · `async fn main() { … }` · `fn main() -> Result<void> { … }` |
| Comment | `// single line` |

## Values and Types

| Construct | Form |
|---|---|
| Immutable / mutable bindings | `let limit: i32 = 8;` · `var used: i32 = 0;` |
| Constants | `const BEDS: i32 = 8;` · `constexpr fn twice(n: i32) -> i32 { n * 2 }` |
| Integers | `i32` (default), `i64`, `u8`, `u16`, `u32`, `u64`. Literals: `1_000`, `0xFF`, `0b1010` |
| Floating-point | `f64` (default for untyped numbers), `f32` |
| Other primitive types | `bool`, `str`, `String` (`String::from("…")`, `.clone()`) |
| Conversions | `n as i64` when lossless; `u8::try_from(n)` (`Result`) when lossy |
| Arrays | `var a: [i32; 3] = [5, 9, 12];` · `a[i] += 1;` · `[0; 3]` · `a[i]` · `a.len()` |
| Slices | `&[T]` / `&mut [T]` · `&a[lo..hi]`, `&a[..=end]`, `&a[..]`, `&a`, `&mut v` · `len()`, `is_empty()`, `get(i)`, `first()`, `last()` |
| Remainder | `a % b` · `n %= 10` (unitless `i32`, `i64`, `u32`, or `u64` of matching type; sign follows the left operand: `-7 % 3` is `-1`) |
| Tuples | `(i32, bool)` · `pair.0` · `let (a, b) = pair;` |
| Growable collection | `Vec::<T>::new()`, `push`, `len`, `v[i]` (read/write via `var`/`&mut`), `remove(i)`, `retain(\|x\| …)`, `for x in &v` |
| Optional values | `T?` or `Option<T>` · `Some(v)`, `None` · `a ?? b` · `a?.field` |
| Errors | `Result<T, E>` (`E` defaults to `Error`) · `Ok(v)`, `Err(e)` · `f()?` · `let _ = f();` |
| String interpolation | `f"{name}: {count}"` |

## Control Flow

| Construct | Form |
|---|---|
| Conditional (expression) | `let label = if free > 0 { "open" } else { "full" };` |
| Range loop | `for i in 0..n { … }` (exclusive end) · `for i in 1..=n { … }` (inclusive end) |
| Array / `Vec` loop | `for value in samples { … }` · `for value in &values { … }` |
| Conditional loop | `while condition { … }` · `while true { … }` · `break;` · `continue;` |
| Infinite loop | `loop { … }` · `let found = loop { if done { break value; } };` (`break` with a value is only allowed in `loop`) |
| Pattern matching | `match x { 0 => "none", 1..=3 => "low", 4 \| 5 => "mid", _ => "high" }` |
| Guards and bindings | `Job::Queued(n) if n < 0 => …` · `other => …` |
| Pattern extraction | `if let Some(x) = a { … }` · `while let … = … { … }` · `let Some(x) = a else { return; };` |

## Functions, Structs, and Enums

| Construct | Form |
|---|---|
| Function | `fn scale(value: i32, factor: i32 = 2) -> i32 { value * factor }` |
| Named arguments | `scale(3, factor: 10)` |
| Contracts | `fn f(a: i32) -> i32 pre(a >= 0) post(result: result >= 0) { … }` · `assert(condition);` |
| Closures | `\|x: i32, y: i32\| x + y` (cannot capture outer variables) · `move \|n: i32\| -> i32 { … }` |
| Pipe | `5 \|> double() \|> add(1)` |
| Struct | `struct Order { id: i32; urgent: bool; }` · `Order { id: 7, urgent: false }` |
| Struct update literal | `Alarm { muted: true, ..base }` |
| Methods | Inside the struct body: `fn label(&self) -> str`, `fn expedite(&mut self)`, `fn finish(self) -> str` |
| Associated functions | No receiver: `fn routine(id: i32) -> Order` → `Order::routine(7)` |
| Destructor | `~Guard() { … }` |
| Type parameter | `struct Tagged<T> { value: T; }` → `Tagged::<i32> { value: 7 }` |
| Enum | `enum Job { Idle, Queued(i32), Held { count: i32, retry: bool } }` → `Job::Queued(3)` |
| Type alias | `type DoseMg = f64[mg];` · module or local alias to any non-closure type (supports forward refs; checks cycles) |

## Safety Types

| Construct | Form |
|---|---|
| Unit quantities | `250.0[mg]` · types `f64[mg]`, `f64[mL/h]`, `i32[ms]` |
| Unit conversion (must be explicit) | `0.75[g] as f64[mg]` · `2[s] as i32[ms]` (exact direction only for integers) |
| Duration | `Duration` (= `i64[ns]`) · `Duration::from_secs_f64(0.5, round: Nearest)` |
| Temperature | Point `4[Cel]`, difference `3[K]` · `point + diff`, `point - point` |
| Coordinate frames | `Point3::<Lps>::new(x, y, z)` · `Affine::<Ras, Lps>::flip_xy() * p` |
| Range types | `type HeartRate = u16 in 0..=350;` · `HeartRate::new(v)` (`Result`) · `HeartRate::of(60)` (constant) |
| Code systems | `loinc!("2345-7")` · `snomed!("22298006")` · `kcd!("I21.9", edition: 9)` |
| Protected values | `Phi::new("…")` (non-`Copy`; explicit duplication via pure `.clone()`). Passing to output, logs, or interpolation triggers `E_PHI` |
| Borrowing | `fn f(series: &Series)` → `f(&series)` |
| Shared ownership | `Arc::new(v)` · `handle.clone()` |

Supported units (33 curated atoms + unitless `1`): `ug` (`mcg`), `mg`, `g`, `kg`, `mm`, `cm`, `m`, `mL`, `L`, `ns`, `ms`, `s`, `min`, `h`, `mm[Hg]`, `K`, `Cel`, `[degF]`, `[degR]`, `mGy`, `Gy`, `uSv`, `mSv`, `Sv`, `Bq`, `kBq`, `MBq`, `Hz`, `kHz`, `HU`, `SUV`, `Z_EFF`, `%` (`1`). [Types for Safety](safety.md)

## Concurrency

| Construct | Form |
|---|---|
| Async functions and awaiting | `async fn f() { … }` · `f().await` · shared arguments like `async fn g(c: &Client)` are awaited in place as `g(&c).await` |
| Task scope | `task::scope(async \|s\| { s.spawn(f()); }).await;` |
| Channel | `let ch = channel::bounded(1);` · `ch.send(v).await` · `ch.recv().await` |
| CPU jobs | `s.spawn_parallel(work(x), task::Priority::High);` · `s.join_next().await` |
| Deadlines | `task::timeout_at(tick, async \|s\| { … }).await` (`bool`) · `time::sleep_until(tick).await` · `time::now()` |
| Shared integer | `AtomicI32::new(0)` · `.load()` · `.store(v)` |
| Async iteration | `for await item in producer { … }` |

[Concurrency](concurrency.md)

## Built-in Functions

| Function | Behavior |
|---|---|
| `io::println(value)` | Print one line |
| `io::read_line()` | Read one line (including trailing newline; `""` on EOF) |
| `text::field(s, delim, index)` · `text::field_count(s, delim)` · `text::byte_len(s)` | Split field, count fields, byte length |
| `log::info(s)` | General log |
| `trace::audit(s)` | Audit stream (stderr, `audit:` prefix) |

## Attributes

| Attribute | Target |
|---|---|
| `#[test]` | Zero-argument test function |
| `#[test_only]` | Test/dev-only `fn`, `struct`, `enum`, `type`, `const`, or method (blocked in product code; stripped in `--release`) |
| `#[req("ID")]` | Function implementing a requirement |
| `#[risk_control("ID", hazard = "HZ-…")]` | Function implementing a risk control |
| `#[verifies("ID", …)]` | Test verifying those IDs |

## Commands

| Goal | Command |
|---|---|
| Type-check only | `salus check app.sal` · `--max-errors 50` · `--library` (module without `main`) |
| Run | `salus run app.sal` · `--engine ast` · `--input file` |
| Build executable | `salus build -o app app.sal` |
| Test | `salus test app.sal` · `--engines=both` · `--filter name` · `--verifies ID` |
| Requirements traceability | `salus trace app.sal` · `--requirements ids.txt` · `--impact commit..commit` |
| Project verification | `salus verify app.salproj` |
| Format | `salus fmt app.sal` · `--check` |
| Interactive REPL | `salus repl app.sal` |
| Debugger | `salus debug app.sal` → `b line`, `c`, `s`, `n`, `o`, `locals`, `bt`, `panic on`, `q` |
| Schedule exploration | `salus run --engine mir --explore-schedules app.sal` |
| Record and replay | `salus run --record r.salrec app.sal` · `salus replay r.salrec` · `--debug` |

Exit codes: 0 success, 1 source diagnostic / failed test / panic, 2 tool or environment error, 3 schedule exploration limit reached. [Using the Tools](tools.md) · [Debugging and Execution Recording](debugging.md)

## Diagnostic Codes

| Code | Meaning | Phase |
|---|---|---|
| `E_SYNTAX` | Invalid syntax | Check |
| `E_NAME` | Name not found or redeclared | Check |
| `E_TYPE` | Type mismatch, discarded `Result`, out-of-range literal, mixed code systems | Check |
| `E_UNIT` | Unit or dimension mismatch, implicit conversion | Check |
| `E_SPACE` | Coordinate frame mismatch | Check |
| `E_PHI` | Plaintext output of a protected value | Check |
| `E_MOVE` | Use of a moved value | Check |
| `E_BORROW` · `E_LIFETIME` | Borrow rule violation, reference outliving its owner | Check |
| `E_MATCH` | Non-exhaustive pattern match | Check |
| `E_MIR` | Construct not yet supported by the MIR engine / build (runs on AST) | Before run / build |
| `E_AST` | Post-freeze construct outside the frozen AST interpreter / default REPL (use `salus run` / `--engine mir` or `salus build`) | Before AST run / REPL commit |
| `E_MODULE_…` · `E_PROJECT…` | Module and project file errors | Check |
| `E_TEST_…` · `E_TRACE_…` | Test comparison and requirements traceability errors | Test / Trace |
| `E_RUNTIME` | Overflow, division by zero, out-of-bounds index, contract failure, deadlock | Runtime |

[Resolving Diagnostics](diagnostics.md)

## Not Yet Implemented

Storing references inside structs, `%` on floating-point numbers, async `&mut self`, general compile-time macros, and clinically certified product medical libraries (`med.hl7`, `med.fhir`, `med.pacs`; prototype `salus.hl7`/`salus.fhir`/`salus.dicom`/`salus.workflow` modules exist for synthetic data). [Current Status](status.md#what-is-still-missing)
