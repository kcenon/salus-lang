# 02. Salus Syntax and Reading Safety Information

## 2.1 First Program

```salus
module hello;                 // First declaration in a source file is the module name

import std.io;

export fn main() {
    let name = "Salus";       // Prototype infers this immutable binding as str
    io::println(f"Hello, {name}!");
}
```

After building the prototype, running `compiler/prototype/build/salus run examples/hello.sal` from the repository root prints the greeting formatted above. The same example can be executed on MIR or built into a native executable. [First program source](../examples/hello.sal) · [Running on all three engines](usage.md#printing-interpolated-strings-across-all-three-executors)

Naming conventions follow C++20 modules:

- Module names and `import` paths are joined with `.`.
- Qualified names inside code are joined with `::`, e.g., `import std.io;` followed by `io::println`.

## 2.2 What Was Adopted and From Where

| Origin | Adopted Feature | Salus Notation |
|---|---|---|
| C++20/23/26 | Modules | `module a.b;` `import x.y;` `export` |
| | Methods and associated functions inside structs | `struct S { fn m(&self) { ... } }` |
| | RAII destructors | `~S() { ... }` |
| | Concepts (constraints), monomorphized templates | `concept Ord { ... }`, `fn f<T: Ord>(...)` |
| | Compile-time evaluation | `constexpr fn` |
| | Contracts (C++26) | `pre(...)`, `post(r: ...)`, `assert(...)` (corresponds to C++26 `contract_assert`) |
| | `std::expected` (C++23) | `Result<T, E>` (`Result<void>` allowed) |
| | Designated initializers (C++20) | `Patient { id: x, name: y }` |
| Rust | Ownership, move, borrowing | Move by default, `&T`, `&mut T` |
| | Algebraic enums, exhaustive pattern matching | `enum`, `match` |
| | Explicit concept implementation | `impl Ord for Dose { ... }` |
| | Error propagation, `unsafe` isolation, attributes | `?`, `unsafe { }`, `#[derive(...)]` |
| | Thread-safety markers | `Send`, `Sync` |
| Swift, Kotlin, C# | Optional shorthand, chaining, coalescing, named arguments | `T?`, `a?.b`, `a ?? b`, `bind(addr, ae: "GW")` |
| F# | Units of measure | `f64[mg]`, `5.0[mg]` |
| Ada | Range types | `u16 in 0..=350` |
| Ruby, Streem, F# | Block arguments (Ruby), pipeline concept (Streem's `\|`), `\|>` notation (F#, Elixir) | `\|x\| x * 2`, `\|>` |
| Newly introduced | PHI/secret types, coordinate system types, safety classes, dev-only APIs | `Phi<T>`, `Point3<Lps>`, `#![safety_class(C)]`, `dev::` |

> **What "C++-based" means**: What Salus inherits from C++ is primarily **semantics** (RAII, value semantics, monomorphized generics, modules, contracts) and **interoperability**. For declaration syntax, instead of C++'s "type name" order, Salus uses "name: type" order like Carbon and Cpp2. This eliminates C++'s declaration/expression ambiguities (such as the most vexing parse). As a result, the surface appearance is closer to Rust. What a C++ developer needs to learn does not stop at borrowing rules alone: `let`/`var`, enums carrying data with `match`, `T?` and `?`, explicit concept implementations, and unit types are also new.

### Is the Syntax Familiar to C++ Developers?

C++ developers are already familiar with blocks, `::`, pass-by-value, and `~Guard()`. Function declarations and expression returns use Salus notation. For example, `fn add(a: i32, b: i32) -> i32 { a + b }` is a complete function. `return` is also supported for early returns or to emphasize a return point. Both forms go through the same integer addition check: given `2147483647` and `1`, AST, MIR, and native all report overflow. [Design principles](01-concept.md#14-design-principles)

The same criteria apply whether a human writes the code or an AI drafts it.

| What to Judge in Code | Recommended Notation and Rationale |
|---|---|
| Input and output types | Write `name: Type` and `-> Result` at function boundaries. Locally, infer from expressions with a fixed return type such as `let record = io::read_line();`. Because an untyped `0` in the prototype is `f64`, write `let window: i32 = 8;` for integer limits. |
| Which values change and when code waits | Declare updated values with `var outstanding: i32 = 0;` to make reassignment and integer arithmetic explicit. `io::println(s.join_next().await);` directly shows the sequence of one await followed by one print. |
| What must not be omitted for clarity | Keep input units, points where resource ownership is transferred, error handling, and non-default job classes visible. Keep names that are referenced in multiple places or explain a policy. |

In the stream example, the AI eliminated two single-use result variables while declaring the uncollected job limit `window` and current count `outstanding` as `i32`, rejecting fractional assignments. The three-branch `match` choosing the job class also remains visible in the source. Default `salus fmt` full UTF-8 source shrank from 39 lines / 1,115 bytes to 37 lines / 1,045 bytes. Feeding 0, 7, 8, 9, and 519 lines to both the old and new code matched output and submission/collection traces. This figure measures a single example's code size; when evaluating AI usability, first-attempt compilation success, behavioral test pass rate, and reviewer edit volume are recorded alongside model and prompt. [Stream example](../examples/windowed_jobs.sal) · [Input boundary and open-stream tests](../tests/g2/test_engines.py)

When positions are needed—such as rows of image tiles—pass a `Range<i32>` to `for row in rows`. `0..jobs` expresses the common C++ idiom `i = 0`, `i < jobs`, `++i` at once; `0..=last` includes the endpoint. Learning these two notations makes it straightforward to pinpoint iteration bounds, job priorities, and await sites in AI-generated code. The tile example from commit `15be51c` produces the same results on the same inputs while shrinking in default formatting from 72 lines / 1,803 bytes to 66 lines / 1,661 bytes. [Tile example](../review/thread-pool/tile_jobs.sal) · [Output and job-class check](../review/thread-pool/measure_salus.py)

In an Opus rehearsal implementing the same tasks in two Salus notations, all four `for` drafts were shorter than their paired `while` drafts. Providing the first line `module study;` for both notations led all eight drafts to compile on the first attempt. Simply learning array and range iteration shortened AI drafts, while per-job priority and result collection were verified via execution traces. [Per-task code size, tokens, and elapsed time](prereg/ai-authoring.md#2026-11-20-technical-rehearsal-results)

### Quick Reference for C++ Developers

| C++ | Salus |
|---|---|
| `const T&` / `T&` | `&T` / `&mut T` |
| `T&&` + `std::move(x)` | Just `x` (move is the default) |
| `std::unique_ptr<T>` / `std::shared_ptr<T>` | `Box<T>` / `Arc<T>` (thread-shared), `Rc<T>` |
| `std::optional<T>` / `std::expected<T,E>` / `std::variant` | `T?` / `Result<T, E>` / `enum` |
| `std::span<T>` / `std::string_view` | `&[T]` / `&str` |
| `virtual` + inheritance | `dyn Concept` + composition |
| `template<typename T> requires C<T>` | `fn f<T: C>(...)` |
| `throw` / `try` / `catch` | `Err(e)` / `?` / `match` |
| `#include` | `import` |

## 2.3 Bindings and Primitive Types

```salus
let a = 10;                    // Immutable by default; cannot be reassigned
var b = 0;                     // Mutability is explicit
const MAX_BED: u32 = 600;      // Compile-time constant

let x: i32 = 300;
let y: u8 = x as u8;           // ❌ Error: lossy conversions cannot use `as` // expect-error: E_TYPE
let y: u8 = u8::try_from(x)?;  // ✅ Err when out of range
let z: i64 = x.into();         // ✅ Widening without loss uses `into()`
```

In prototype 0.26.0, `var` infers its type from the initializer or uses an explicit type annotation. Whole names can be reassigned with `=`, and the result of compound arithmetic assignment must satisfy that type and unit. `var` on a pattern declaration applies to each name introduced by that declaration. [Mutable binding runnable example](usage.md#aggregating-batch-latencies-with-var)

- Primitive types:
  - Integers: `i8`–`i128`, `u8`–`u128`, `isize`/`usize`
  - Floating point: `f32`, `f64`
  - Others: `bool`, `char` (Unicode scalar), `str` (UTF-8 slice), `String` (owned string)
- **No implicit conversions.** Lossy numeric casts cannot use `as` [CL-32]. `as` is used only for the following three purposes. Unlike Rust's `as`, which silently truncates values, Salus's `as` does not:
  - **Lossless numeric conversion** (`i32 as i64`). Conversions that lose precision on large integers, such as `i64 as f64`, cannot use `as`.
  - **Attaching a unit** (`raw as f64[mm[Hg]]`).
  - **Unit conversion** (`dose as f64[mg/kg/h]`). The calculation rule is fixed per unit category. Both engines perform the same operations in the same order with the same constants, so results are bit-for-bit identical:
    - **Scale units** (units sharing an origin—most UCUM units plus ratio-scale temperatures `K` and `[degR]`): the compiler computes the exact rational conversion factor p/q and chooses the nearest floating-point constant c at compile time. At runtime, it performs a single multiplication `x × c`.
    - **Offset-origin units** (absolute temperatures in `Cel` or `[degF]`): conversion is `x × c + d`. The compiler computes c and d exactly as rationals and chooses the nearest floating-point constant for each at compile time. At runtime, multiplication and addition are executed in that order with separate rounding—never fused into FMA ([04](04-dual-execution.md) 4.5.1). When c = 1 (`Cel`→`K`), only addition is performed. For example, `[degF]`→`Cel` uses c = 5/9 and d = −160/9. Converting from a ratio-scale temperature to an offset-origin unit (`K`→`Cel`) is disallowed with `as`; type rules for absolute temperatures vs. differences are in [03](03-safety.md) 3.5. [CL-37]
    - Note that this is not exact arithmetic: because rounding occurs, round-trip conversions such as mg→ug→mg may not return to the original value. Consequently, the independent oracle ([08](08-roadmap.md) 8.6) derives c and d separately from UCUM definitions, applies this exact evaluation rule, and compares bit-for-bit against that rather than against infinite-precision math.
  - **Integer unit conversion**: only multiplication to a smaller unit (`30[s]` to ns) is allowed with `as`. Overflow panics at runtime, or fails at compile time for constants. Division to a larger unit (`1500[ms]` to s) truncates and is disallowed with `as`; use `checked_convert` or `round_convert(mode)` with an explicit rounding mode. Integer values of offset-origin units cannot use `as` because non-integer c or d can truncate; use `round_convert(mode)`. [CL-37]
- **Pointer reinterpretation does not use `as`.** Use `ptr.cast::<T>()`, allowed only inside `unsafe`—for the same reason C++ separates `static_cast` and `reinterpret_cast`.
- `void` is an ordinary type with a single value, written `()` (like Swift's `Void`). Unlike C++, no separate template specialization for `void` is needed.
- Binding mutability is written `var`, while reference exclusivity is written `&mut`. The two concepts differ, so their syntax differs: `&mut` is closer to "exclusive access" than merely "mutable."

## 2.4 Functions

```salus
fn bmi(weight: f64[kg], height: f64[m]) -> f64[kg/m2] {
    weight / (height * height)              // Final expression is the return value (`return` is also allowed)
}

// Named arguments and defaults prevent mixing up parameters of the same type
fn connect(host: &str, port: u16 = 104, timeout: Duration = 30[s]) -> Result<Conn> { ... }
let c = connect("pacs.local", port: 11112)?;   // Named arguments follow positional arguments

// Contracts (C++26 syntax); always enforced in all execution engines [CL-35]
fn dilute(dose: f64[mg], volume: f64[mL]) -> f64[mg/mL]
    pre(volume > 0.0[mL])
    post(r: r >= 0.0[mg/mL])
{
    dose / volume
}

constexpr fn crc_table() -> [u32; 256] { ... }   // Evaluated at compile time by the interpreter engine
```

Time is also a unit. `Duration` is an alias for `i64[ns]`. `30[s]` and `500[ms]` convert to `ns` without loss and can be passed directly. Floating-point literals like `0.5[s]` are rejected; convert them with an explicit rounding mode such as `Duration::from_secs_f64(0.5, round: Nearest)`.

## 2.5 Structs, Destructors, and Methods

```salus
export struct Association {
    sock: TlsStream;
    pcs:  Vec<PresentationContext>;

    // Associated function acting as a constructor
    fn request(addr: SocketAddr, ae: AeTitle, pcs: Vec<PresentationContext>)
        -> Result<Association> { ... }

    fn echo(&mut self) -> Result<void> { ... }    // Verifies peer response via C-ECHO.
    fn is_open(&self) -> bool { ... }
    async fn close(self) -> Result<void> { ... }  // Normal shutdown: A-RELEASE handshake (with timeout)

    ~Association() { self.abort_quietly(); }      // Leaving scope without closing sends only A-ABORT
}
```

- **No constructor syntax.** Values are constructed only via struct literals and associated functions.
  - A struct literal must determine every field's value: explicitly written, taken from the field's default (`field: T = expr`), or copied from another value with `..other`.
  - Therefore uninitialized fields—and "half-constructed objects"—cannot exist. [CL-36]
- **Destructors** are written `~T()` like C++, but are never called on moved-from values. Drop flags track this; most are resolved statically at compile time, with runtime flags attached only for conditional moves. There is no C++ "moved-from state." [CL-34]
- Destructors cannot return errors. If cleanup fails, it only logs. When failure must be handled explicitly, call an explicit `close()` first.
- Destructors must not perform blocking waits (such as network round-trips), because doing so would block the executor in async contexts. Graceful shutdown uses `close().await`, and a lint warns if a path leaves scope without closing. [CL-34]
- **No partial moves out of types with destructors**: you cannot move a single field out of a type that defines `~T()`, because the destructor would then access an already-moved field. If fields must be extracted, provide a consuming decomposition method (e.g., `into_parts`) taking `self` without running the destructor. [CL-34]
- **Partial initialization**: if `?` exits early while evaluating a struct literal, already-constructed fields are dropped in reverse order of construction. [CL-36]
- **Temporary lifetimes**: temporaries in a statement are dropped at the end of that statement. For example, in `orders.lock().await?.get(&k).cloned()`, the lock guard is released when the statement finishes. Temporaries in a block's tail expression are dropped before the block's local variables (matching Rust 2024 rules). [CL-36]
- **No inheritance.** Code reuse uses composition and concepts.

## 2.6 Enums and Pattern Matching

Synchronous `for pattern in array` evaluates a fixed-length array expression once and binds each element in order. The pattern must match every element. In `for value in tile { total += value; }`, `value` is in scope only inside the body and has the element type. [Array iteration and ownership](usage.md#iterating-over-fixed-length-arrays-with-for)

`a..b` and `a..=b` are copyable values of type `Range<i32>`. The first excludes the endpoint and the second includes it. A range expression evaluates both endpoints once from left to right. In `for i in a..b`, `i` has type `i32` with no cost of expanding the range into an array. [Range usage](usage.md#splitting-work-with-integer-ranges)

The prototype evaluates `while` boolean conditions and `while let` pattern conditions on each iteration. Both loop bodies must evaluate to `void` or diverge. `break` and `continue` apply to the innermost loop within the same function or task body. An unconditional `loop` exits only via `break`, and `break [expr]` determines the value of the `loop` expression. The prototype accepts valued `break` only when the innermost loop is `loop`, requiring all `break`s in a `loop` to either all yield a value or all omit it. [Loops and ownership walkthrough](usage.md#processing-multiple-lines-of-input-with-while)

The prototype branches on or destructures `bool`, `i32`, `str`, concrete and generic user-defined enums (e.g., `enum Either<L, R>`), built-in `Option`/`Result`, and tuples with `match`, `if let`, and pattern `let` (up to enums in 0.25.0; the rest in `f8a1582` on 2026-11-26). If a `let` pattern is refutable, a diverging `else` block is required. Enums support unit variants, tuple variants, and named-field variants. When a payload is an enum, nested variant patterns such as `Outer::Wrap(Inner::Item(x))` are supported, and matching scalar literals and `i32` ranges such as `Outer::Wrap(Inner::Item(-2..=0))` can appear in each field. As in the guard `*measured > *limit * 1.5` in the design example below, `bool`, `i32`, `i64`, `f32`, and `f64` bound by matching a shared-borrowed `Vec` element are read by dereferencing while preserving units (2026-12-06). Shared enum borrow parameters (such as `a: &Alarm`) remain follow-on scope. [Currently runnable scope](guide/language.md#enums-and-match) [Integer patterns](usage.md#classifying-queue-states-with-match) · [String patterns](usage.md#classifying-responses-with-string-patterns) · [Enums](usage.md#extracting-enum-variants-and-fields) · [Conditional bindings](usage.md#binding-variables-when-a-pattern-matches)

```salus
enum Alarm {
    HighRate { measured: f64[mL/h], limit: f64[mL/h] },
    Occlusion,
    BatteryLow(Percent),
}

// Priority rules below illustrate syntax only; actual alarm priorities follow product risk analysis
fn priority(a: &Alarm) -> AlarmPriority {
    match a {
        Alarm::HighRate { measured, limit } if *measured > *limit * 1.5 => AlarmPriority::High,
        Alarm::HighRate { .. } => AlarmPriority::Medium,
        Alarm::Occlusion       => AlarmPriority::High,
        Alarm::BatteryLow(p)   => if p.get() < 10 { AlarmPriority::Medium } else { AlarmPriority::Low },
    }   // Omitting any case is a compile error (exhaustiveness check)
}

fn order_of(orders: &Map<AccessionNo, Order>, acc: &AccessionNo) -> Order? {
    let Some(order) = orders.get(acc) else { return None; };   // let-else exits via the else block when absent
    Some(order.clone())
}
```

## 2.7 Concepts and Generics

```salus
concept Identified {
    fn id(&self) -> Uid;
}

impl Identified for Instance {
    fn id(&self) -> Uid { self.sop_instance_uid.clone() }
}

fn index<T: Identified>(items: &[T]) -> Map<Uid, &T> { ... }   // Monomorphized (generated like templates)
fn audit_all(items: &[&dyn Identified]) { ... }                 // Dynamic dispatch only when needed
```

- C++20 concepts are structural: any type matching the constraints satisfies them automatically. Salus concepts require an **explicit `impl`**, preventing accidental conformance.
- Generic bodies are type-checked at their definition site, avoiding the instantiation-time error cascades of C++ templates.

## 2.8 Errors and Optionals

```salus
fn ward_name(id: &PatientId) -> Result<String?> {
    let p = db::find_patient(id)?;             // Returns Err immediately on failure (no exceptions)
    Ok(p?.admission?.ward.name.clone())        // Optional chaining: None if any step is None
}

let name = ward_name(&id)? ?? "unassigned".into();  // ?? : default value when None
```

- `T?` is shorthand for `Option<T>`. Null pointers do not exist.
- **No exceptions.** Errors are values of `Result<T, E>`, propagated with `?`.
- `Result<T>` is shorthand for `Result<T, Error>`. `Error` is a fixed-size value containing an error code, a static message, and a source location. Features that require allocation, such as chaining causes (`.context(...)`), are available only where allocation is permitted. Class C modules must specify the error type explicitly.
- Meaning of `?` and `?.`:
  - `a?`: valid only when `a` is a `Result`. Returns immediately on `Err`.
  - `a?.b`: if `a` is a `Result`, propagates `Err` and then accesses `b` (`o.code()?.to_string()`). If `a` is `T?`, the whole expression evaluates to `None` when `a` is `None` (optional chaining, as in `p?.admission` above).
  - `?` and `?.` after a cast apply to the cast result: `x as T?` parses as `(x as T)?` and `x as T?.field` parses as `(x as T)?.field`. Inside angle brackets, `T?` in `x as Vec<T?>` is an optional type. Allowed receiver types follow the rules above.
  - Optional chaining short-circuits across the entire following chain of postfix operations (as in Swift). Thus `p?.admission?.ward.name.clone()` produces `String?`, where `.ward` accesses the non-`None` `Admission`.
  - To extract a value from `T?`, use `??`, `let-else`, or `match`.
  - Although one symbol has two uses, the receiver type always disambiguates it uniquely.
- A function or closure returning `Result<void, E>` returns `Ok(())` when execution reaches the end of its body.
- **Discarding a result is a compile error.** Dropping a `Result` or future unused is a compile error in every safety class [CL-08]. Intentional discard must be written `let _ = …;`. Without rejecting implicit discard, combining it with the implicit `Ok(())` rule above would allow `archive.put(&inst).await;` (missing `?`) to silently succeed even when archiving failed. The prototype rejects standalone statement discards and bindings that name a whole `Result` or owned future without reading it (values nested inside destructured patterns or fields are not yet checked). When held in a local `var`, that value must be read on every path before reassignment, and the final assigned value must be read before leaving the `var`'s scope (including via `return`, `break`, or `continue`). This is stricter than "used if read on at least one branch," because an overwritten first value can never be observed later through that name. The prototype does not yet check paths exiting via `?` propagation or panic (which report failure), initial declaration values unread on early-exit paths, values inside tuples/fields or parameters, `var` across REPL cells, or values moved into a `move` closure that is never called. In the prototype, discarding a direct borrow-free call to an ordinary async function evaluates only the arguments without running the body. [Discard audit](../spec/p0-hazards.md#reading-verification-ids)
- **Error codes and protocol responses**: error codes in `Error` map directly to protocol statuses (DIMSE status codes, HL7 ACK codes), letting handlers pick the right response without downcasting or RTTI.
- `panic` is reserved for program bugs (contract violations, broken invariants). Handling follows the failure model in [03](03-safety.md).

## 2.9 Closures and Pipelines

```salus
let doubled = values.map(|x| x * 2);
var sender  = move |msg: Message| queue.push(msg);   // Takes ownership of queue; mutating capture makes it FnMut (`var` required)

// x |> f(a, b) is equivalent to f(x, a, b) (pure syntactic sugar)
let report = instances
    |> sort_by_position()
    |> check_spacing(tolerance: 0.1[mm])
    |> summarize();

// Stream pipelines: whether stages run concurrently is shown by the function name
hl7_in.messages()
    |> stream::filter(|m| m.event() == Event::ORU_R01)
    |> stream::stage(parse_results, workers: 4, partition_by: |m| m.patient_key())
    |> stream::sink(store);
// Messages for the same patient are processed in arrival order on a sticky worker
```

In Streem, the pipeline itself expressed concurrency. In Salus, `|>` is pure syntactic sugar, and concurrent execution cost is made **explicit in the function name** such as `stream::stage`. Ownership moves between stages, preventing data races. Only a call expression may appear on the right-hand side of `|>` (`x |> f(a) + 1` is an error).

`stream::stage` **preserves input order** by default. For parallel execution, `partition_by` must specify the ordering key (such as patient), because reordering a single patient's HL7 A01→A08→A03 messages or result corrections corrupts patient state. [CL-38]

Closures follow these rules:

- **Call concepts**: depending on how a closure uses captured values, the compiler determines which of the following it implements:
  - `Fn`: only reads captured values; callable multiple times and concurrently.
  - `FnMut`: mutates captured values; must be bound as `var` (exclusive borrow).
  - `FnOnce`: consumes ownership of captured values; callable at most once.
- **Capture mode**: without `move`, captures borrow only as strongly as needed (shared borrow if sufficient, else exclusive borrow, else move). With `move`, all captured values are moved.
- **Concurrently invoked handlers**: server handlers such as `on_message` and `on_store` may run concurrently and therefore require `Fn` (and `Sync` when called across threads). Mutating state inside them requires interior mutability types such as `Mutex` ([03](03-safety.md) 3.9).
- **Async closures**: each call returns a future that may borrow captured values and thus cannot outlive the closure.

## 2.10 Async and Structured Concurrency

The CLI prototype executes `async fn`, `.await`, `task::scope`, `.spawn(...)`, bounded integer channels, `for await` over nominal producers, `async move { … }` owned futures, and single-task `Arc<T>`. [Currently runnable scope](guide/concurrency.md) Scopes with a deadline are created via `task::timeout_at`; once the deadline expires, the call returns after verifying cleanup of cancelled tasks. [Channel example usage](usage.md#verifying-channel-receive-order) · [Virtual clock and timeouts](usage.md#reproducing-timeouts-with-the-virtual-clock)

```salus
// doc: requires borrowck-2
async fn fetch_priors(pacs: &PacsClient, pid: &PatientId) -> Result<Vec<Study>> {
    let studies = pacs.find_studies(pid).await?;    // Postfix .await composes cleanly with ?
    Ok(studies.into_iter().filter(|s| s.modality == Modality::CT).collect())
}

task::scope(async |s| {                // All child tasks complete before the scope exits
    s.spawn(fetch_priors(&pacs, &pid)); // Outer borrows require borrowck pass 2 [CL-15] // expect-error: E_BORROW
    s.spawn(load_reports(&ris, &pid)); // expect-error: E_BORROW
}).await?;

for await msg in mllp_stream { ... }   // Async stream iteration
```

- **No orphan tasks.** Every task belongs to a scope. [CL-39]
- Only `Send` types can move across threads, and only `Sync` types can be shared across threads. Data races are compile errors [CL-07].
- **Borrowing and parallelism are not combined.** No sound scoped API is known to provide concurrency, parallelism, and borrowing simultaneously (the Scoped Task trilemma): if the parent future is dropped or leaked mid-flight, a child on another thread could keep using borrowed data after its lifetime ends. Salus therefore enforces:
  - Child tasks that borrow outer values (`s.spawn`, server handlers) are **polled together on the same thread** as the parent—concurrent, not parallel. The example above falls into this category.
  - Tasks running in parallel on other threads (`s.spawn_parallel`) capture **owned values only** (such as `Arc`). [CL-39]
  - CPU-intensive work (codecs, reconstruction) passes owned data to a native worker pool.
    The current reference executor accepts synchronous CPU jobs via `s.spawn_parallel(compute(value), task::Priority::High)` and yields `i32` results in submission order from `s.join_next().await`. Priority is chosen per job. AST and MIR run jobs one by one. In normal native execution, the same scheduler selects jobs by priority and dispatches them to a fixed worker pool; users never create workers or shared locks. [Runnable example](../examples/cpu_jobs.sal) · [Tile statistics measurements and adoption criteria](prereg/thread-pool-jobs.md)
  - **Cancellation and leaks**: dropping a parent future immediately drops the child futures polled alongside it, so cancelling a scope via `select` or timeout leaves no dangling borrows. [CL-39]
  - Salus provides no safe API to skip destructors (`forget`). However, `Rc` cycles can still leak memory, and leaked values do not run their destructors.
  - Therefore guarantees that rely on destructors (`Secret` zeroing, hardware safe state) must account for leaks: `Secret` and hardware handles cannot be placed in `Rc`, and the ultimate safe state is guaranteed by a watchdog outside the language ([03](03-safety.md) 3.1).
- **Async frames do not move.** If a reference to a frame-owned value crosses `.await`, that reference points inside the frame itself. Rust solved this with `Pin`; Salus instead makes async frames immovable objects like C++20 coroutines and never exposes `Pin` to users.
  - A future value is a handle to a pinned frame. The handle can move into an executor queue, while the frame stays at its original address.
  - Because frames require allocation, `async` is disallowed in Class C modules.

## 2.11 Attributes and Macros

```salus
#[derive(Debug, Clone, DicomIod)]
#[req("SRS-IMG-014")]                       // Requirements traceability ([07](07-regulatory.md))
struct CtSlice { ... }

let glucose = loinc!("2345-7");             // name!(...) denotes a compile-time macro
let path    = fhirpath!("Patient.name.where(use='official').family");
```

Macros are hygienic and restricted to compile-time tasks such as literal validation and code generation.

- Macros and `derive` run inside the compiler's interpreter sandbox with no network or filesystem access, mitigating supply-chain risk from arbitrary build-time code execution. [CL-40]
- Macros that require external data must declare their data files in the package manifest and pin their hashes in the lock file so builds remain reproducible. [CL-40]
- `loinc!` checks only syntax and the check digit. Whether a code actually exists depends on the terminology release version and is checked at runtime against a terminology service or a declared release file.

## 2.12 Modules, Packages, and Visibility

- In the language design, declarations are module-private by default. Declarations exposed to other modules are marked `export`. [CL-41]
- In the prototype, `module` names a single source file. Team-shared programs and verification inputs are declared in an arbitrarily named `.salproj` file. For single-file experiments, `salus run hello.sal` suffices.

```salproj
entry "traceability.sal"; // Locates the entry source relative to the project file directory.
requirements "traceability.requirements.txt"; // Cross-checks list IDs against source implementations and tests.
// Omitting `checks` inspects the entry source above for `trace` and `test`.
```

A single `entry` line forms a valid project. `checks` names a file or directory scanned by tests and requirement tracing, defaulting to the entry file. `requirements` points to the requirement ID list checked against implementation and tests. Each directive may appear at most once. Strings, semicolons, and comments follow standard Salus syntax. Units, per-job priorities, await sites, and per-requirement verification functions are read from the source files themselves. [Running and verifying with `.salproj`](usage.md#sharing-programs-and-verification-materials-with-salproj)

Project declarations follow the grammar below. The `entry` path must end with `.sal`. The three directive keywords are special only in project files and remain usable as variable names in ordinary source files. Comments may also precede the first directive.

```ebnf
project   = { directive } ;
directive = ("entry" | "checks" | "requirements") string ";" ;
```

The prototype checks and executes local modules imported by the entry source together. `import dose.rate;` loads `dose/rate.sal` relative to the entry source's directory (the module root), and that file must declare `module dose.rate;`. Imported modules may import other modules from the same root, and a module imported through multiple paths is loaded only once.

```salus
module dose.rate;
import dose.round; // In this file, the qualifier for `dose.round` is its final segment `round`.

export fn ml_per_hour(volume_ml: i32, minutes: i32) -> i32 {
    round::nearest(volume_ml * 60, minutes)
}
```

- When importing a whole module, its functions are called as `qualifier::function(...)`. The default qualifier is the last segment of the import name written in that file. Writing `import dose.round as rounding;` binds `rounding::nearest(...)` in that file without changing the module path or declarations. Ordinary imports in one file are visible only in that file.
- Functions are module-private by default. Private functions are callable within the same module, while other modules may call only `export fn`. Unqualified calls resolve functions in the current file and exported functions selectively imported into it.
- It is an error if a local module qualifier collides with another import in the same file, a built-in namespace such as `io`, `text`, or `time`, or a struct/enum defined in that file.
- Imports starting with `std` or `med` denote built-in or medical libraries and are not resolved from local files. Prototype built-in functions remain usable without imports.
- The entry point is `main` in the entry source. Imported modules need not define `main`, and if they do, it is not treated as an entry point. Cyclic imports are reported at the import that closes the cycle.
- Imported modules use `async fn`, `.await`, task scopes (`task::scope`, `task::timeout_at`), `spawn`, `spawn_parallel`, `join_next`, channels, `AtomicI32`, and the virtual clock (`time::now`, `time::sleep_until`) under the same rules as the entry source. Contract, assertion, destructor, synchronous-function restrictions, and CPU job effect checks also apply across module calls, and runtime errors report the location in the file where the operation occurred. Grouped (`.{…}`) and wildcard (`.*`) imports from local modules bring selected exported names into the current file without a qualifier. Importing a local module does not automatically re-export selected names. Aliasing and selective imports on built-in libraries (`std`, `med`) are rejected in the prototype. [Runnable example](../examples/modules/app.sal) · [Usage and limitations](usage.md#splitting-code-across-multiple-files-into-modules) · [Diagnostics](../spec/diagnostics.md#local-module-diagnostics)

`export import dose.order.{Order, Verdict as Result};` in a module header re-exports public declarations by name. Only the listed names enter the module's public API, preserving the original declaration's type and visibility. [Re-export usage](usage.md#re-exporting-public-names-from-local-modules)

When importing a whole module, `export struct` and `export enum` use the same qualifier as functions. After `import dose.order;`, `order::Order` refers to the public type declared by the directly imported `dose.order`, while unqualified `Order` refers to a declaration in the current file or a selectively imported public type.

```salus
module dose.order;

export struct Order { export volume_ml: i32; export minutes: i32; }
export enum Verdict { Empty, Accepted(i32), TooFast { rate: i32, maximum: i32 } }
export struct Label { export order_id: i32; check: i32; } // Only this module reads and writes `check`.
```

```salus
module app;
import dose.order;
import dose.limit; // limit::judge(o: order::Order) -> order::Verdict

fn report(verdict: order::Verdict) -> str {
    match verdict {
        order::Verdict::Empty => "nothing to infuse",
        order::Verdict::Accepted(per_hour) => f"accepted at {per_hour} mL/h",
        order::Verdict::TooFast { rate, maximum } => f"{rate} mL/h exceeds {maximum} mL/h",
    }
}

fn main() {
    let orders: [order::Order; 1] = [order::Order { volume_ml: 250, minutes: 120 }];
    for o in orders {
        io::println(report(limit::judge(o)));
    }
}
```

- Qualified types may appear in any type position: parameters, return types, local annotations, struct fields, enum payloads, and array elements (including nested arrays). Syntax is single-level `qualifier::Type`; longer paths such as `a::b::Type` are syntax errors. A qualifier may match a built-in type spelling such as `i32` from `import lib.i32;` or `Range`/`u32`, in which case `i32::Data` in type position refers to that module's type rather than the built-in type. Keywords and built-in namespaces (`task`, `Phi`, `Point3`, etc.) cannot be qualifiers.
- Type identity is the single declaration in its defining module. Two declarations in different modules are distinct types even if their names and field layouts match, whereas a module imported along two diamond paths yields the same type. Values received through another module's public function retain their defining module's type. [CL-41]
- Receiving, passing, and inferring values does not require importing the type's module; direct import is required only when naming the type, constructing a struct literal, or matching/constructing a variant directly.
- From another module, only `export` struct fields can be read, regardless of whether the value's type was annotated or inferred. Constructing a struct literal (`order::Order { ... }`) from another module requires both the type and all its fields to be public; types with private fields are constructed by public functions in their defining module. Callers may store, pass, and drop such values whole and read only their public fields. [CL-41]
- All variants of an exported enum are public. `order::Verdict::Empty` and `order::Verdict::Accepted(r)` use the same shape in constructors and patterns. Named-field variant constructors must populate every field just like same-module enums (`order::Verdict::TooFast { rate, maximum }`), while `..` to omit remaining fields (`order::Verdict::TooFast { rate, .. }`) is allowed only in patterns. Patterns work in `match`, `if let`, `let ... else`, `while let`, and `for`, with the same exhaustiveness and binding rules as same-module enums. Nested variant patterns also use qualifiers of directly imported public enums.
- Private structs and enums may not appear as values in expressions outside their defining module. If a public function's parameter or return type, a public field's type, or a variant payload contains a private type (even inside an array), calling that function, reading that field, constructing that variant, or binding that payload to a name from another module reports `E_MODULE_PRIVATE`. The declaration itself, same-module usage, unused public functions, and payloads discarded with `_` are not errors. [CL-41]

Deployable packages require dependency versions, safety classes, SOUP metadata, and network/file/FFI/unsafe permissions. Their declaration syntax and checks are defined in P3. By design, the compiler cross-checks imports and unsafe/FFI usage against audit metadata, while runtime boundaries—including per-port/per-path restrictions and indirect calls—are enforced by deployment configuration, OS sandboxes, and process isolation. [Package stages](08-roadmap.md#831-track-l-phases) [CL-63]

## 2.13 unsafe and C/C++ Interoperability

In v1, C libraries are called via the C ABI. Declarations are generated from C headers by a binding generator and wrapped in safe wrappers before being exposed to regular code.

```salus
struct CodecHandle;                      // Opaque C-side type

extern "C" {                             // Declarations generated from C headers by bindgen (all calls are unsafe)
    fn codec_open(path: *const u8, len: usize) -> *mut CodecHandle;
    fn codec_close(h: *mut CodecHandle);
}

#[derive(Debug, Error)]
enum CodecError { OpenFailed }

/// Safe wrapper: binds lifetime via RAII and turns null returns into Result
export struct Codec {
    raw: *mut CodecHandle;

    export fn open(path: &str) -> Result<Codec> {
        #[safety("`path` is valid for `len` bytes and `codec_open` only copies it per library docs; null return indicates failure")]
        unsafe {
            let raw = codec_open(path.as_ptr(), path.len());
            if raw.is_null() { return Err(CodecError::OpenFailed.into()); }
            Ok(Codec { raw: raw })
        }
    }

    ~Codec() {
        #[safety("`raw` is a valid pointer returned by `open`, and the destructor runs once")]
        unsafe { codec_close(self.raw); }
    }
}
```

`import cpp` for reading C++ headers directly is on the long-term roadmap ([08](08-roadmap.md) 8.13). The example below illustrates that design.

```salus
// doc: roadmap(import cpp, "Uses C++ header binding", Codex)
import cpp "vtkImageData.h" as vtk;     // Reads the header via Clang to generate bindings (all unsafe)

export fn to_vtk(v: &Volume) -> Result<vtk::Ptr<vtk::ImageData>> {
    let (x, y, z) = (i32::try_from(v.dims.x)?, i32::try_from(v.dims.y)?, i32::try_from(v.dims.z)?);
    #[safety("Verifies target buffer element count equals `v.voxels.len()` before copying; copied into a vtk-owned buffer so lifetime decouples from `v`")]
    unsafe {
        let img = vtk::ImageData::New();
        img.SetDimensions(x, y, z);
        img.AllocateScalars(vtk::VTK_SHORT, 1);
        if usize::try_from(img.GetNumberOfPoints())? != v.voxels.len() {
            return Err(VtkError::SizeMismatch.into());   // Refuse to copy on size mismatch; verify invariants instead of assuming
        }
        ptr::copy(v.voxels.as_ptr(), img.GetScalarPointer().cast::<i16>(), v.voxels.len());
        Ok(img)
    }
}
```

- Every `unsafe` block must carry `#[safety("rationale")]`. `salus audit unsafe` compiles the full list into a report that feeds into risk analysis. [CL-42]
- The rationale states the safety conditions the code actually relies on—such as pointer validity and buffer size equality in the two examples above. Safe wrappers do not merely state size and lifetime conditions in prose; they **verify them at runtime**, because interpreter checks do not reach across FFI buffers. Since the compiler cannot judge rationale quality, code review ensures it. [CL-42]
- All external C/C++ code enters as `unsafe` and is exposed to regular code only after being wrapped in a safe wrapper. [CL-42]
- **Phased adoption.** Header-level C++ interoperability is a hard problem that took Swift years to refine. v1 provides only C ABI (`extern "C"`) shims and a binding generator, deferring `import cpp` to the long-term roadmap ([08](08-roadmap.md) 8.13).

## 2.14 Development-Only APIs (`dev::`)

```salus
#[test]
fn reconstruct_rejects_too_few_slices() {
    let slices = fixtures::ct_slices(2);
    dev::breakpoint_if(slices.len() < 3);   // Permitted in test and experiment modules only
    dev::trace(f"slices: {slices.len()}");
    assert(reconstruct(&slices).is_err());  // Cannot reconstruct a volume from fewer than 3 slices
}
```

- Breakpoints and traces are normally **set in the debugger without editing source**; most cases are handled by conditional breakpoints and logpoints (breakpoints that print values without stopping).
- `dev::` is allowed only in **test and experimental modules** (`#[test]` functions, `dev`-profile-only modules). Using it in a product module is a compile error regardless of profile. [CL-20]
- Arguments to `dev::` calls are evaluated in both engines. In the interpreter they signal the debugger; in instrumented native (`test` profile) they are no-ops. Either way they do not affect program results.
- **Test-only items**: items marked `#[test_only]` compile only in the `test` profile. Test constructors and fake-PHI generators such as `PatientId::test` belong here; referencing them in product code is a compile error, and they are excluded from release binaries. [CL-20]
- The initial design made `dev::` a compile error only in release builds. However, that would require editing source before deployment so the debugged and deployed sources would differ. Silently stripping calls would also drop argument side effects and diverge the two engines' semantics. Both options were therefore rejected ([09](09-conservative-review.md) B12).

---
> **Language**: **English** | [한국어](02-syntax.ko.md)
