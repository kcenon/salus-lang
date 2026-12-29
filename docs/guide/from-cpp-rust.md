# Guide for C++ and Rust Developers

> **Language**: **English** | [한국어](from-cpp-rust.ko.md)

Salus draws its execution model from C++ and its safety rules from Rust. This guide helps developers familiar with either language quickly see what is the same and what is different in the **current prototype**. Every behavior described here has been verified against the prototype. For the full target comparison table, see [02-syntax](../02-syntax.md), which also includes syntax not yet implemented.

## At a Glance

| | C++ | Rust | Salus (prototype) |
|---|---|---|---|
| Declaration | `int n = 8;` | `let n: i32 = 8;` | `let n: i32 = 8;` |
| Mutable variable | Mutable by default, `const` for immutable | `let mut n` | `var n` |
| Function | `int f(int a)` | `fn f(a: i32) -> i32` | `fn f(a: i32) -> i32` |
| Methods | Inside class body | `impl` blocks | Inside `struct` body or `impl` blocks |
| Resource cleanup | Destructor `~T()` | `Drop` trait | Destructor `~T()` |
| Passing values | Copy by default, `std::move` opt-in | Move by default | Structs move by default; use after move is `E_MOVE` |
| Null | `nullptr` | None (`Option`) | None (`T?`) |
| Errors | Exceptions, error codes | `Result`, `?` | `Result`, `?`; no exceptions |
| Discarded return value | `[[nodiscard]]` warning | `#[must_use]` warning | Discarding `Result` is an error (`E_TYPE`) |
| Branching | `switch` (missing cases allowed) | `match` (exhaustive) | `match` (exhaustive, `E_MATCH`) |
| Signed integer overflow | Undefined behavior | Panic in debug, wrap in release by default | Panic in every executor (`E_RUNTIME`) |
| Out-of-bounds array access | Undefined behavior | Panic | Panic (`E_RUNTIME`) |
| Modules | Headers or C++20 modules | `mod`, `use`, `pub` | `module`, `import`, `export` |
| Contracts | C++26 `pre`/`post` | None (`assert!`) | `pre`/`post`/`assert` |
| Testing | External frameworks | `#[test]` | `#[test]`, in the same file |
| String formatting | `std::format` | `format!` | `f"… {expr}"` |
| Units | Libraries (`mp-units`, etc.) | Libraries (`uom`, etc.) | Language syntax `5[mg]`, diagnostic `E_UNIT` |

## Where the Two Languages Meet

The program below combines elements from C++ (methods inside a struct, `~T()` destructors) with elements from Rust (`Result` and `?`, borrows `&`, exhaustive `match`).

```salus
module tour;

struct Lease {
    bed: i32;
    ~Lease() { trace::audit(f"release bed {self.bed}"); }

    fn label(&self) -> str { f"bed {self.bed}" }
}

enum LeaseError { Full }

fn acquire(bed: i32, capacity: i32) -> Result<Lease, LeaseError> {
    if bed > capacity {
        return Err(LeaseError::Full);
    }
    Ok(Lease { bed: bed })
}

fn describe(lease: &Lease) -> str { lease.label() }

fn admit(bed: i32) -> Result<str, LeaseError> {
    let lease = acquire(bed, 2)?;
    let text = describe(&lease);
    Ok(text)
}

fn main() {
    for bed in 1..=3 {
        match admit(bed) {
            Ok(text) => io::println(text),
            Err(LeaseError::Full) => io::println("ward full"),
        }
    }
    let spare: Lease? = None;
    io::println(spare?.bed ?? 0);
}
```

```text
audit:release bed 1
bed 1
audit:release bed 2
bed 2
ward full
0
```

- When `admit` returns, `lease`'s destructor runs (RAII), so `release bed 1` appears before `bed 1`. `trace::audit` writes to the audit stream (stderr).
- `describe(&lease)` only borrows `lease`, so `lease` remains in `admit`.
- `spare?.bed ?? 0` skips field access when absent and falls back to the default value, matching Swift, Kotlin, and C#.

## Coming from C++

What feels familiar first: value semantics, deterministic destruction at end of lifetime (reverse construction order), methods inside the struct body, default arguments, `constexpr`, `module`/`import`/`export`, and `pre`/`post` contracts all follow C++'s shape.

Habits that trip you up at first:

| C++ habit | In Salus |
|---|---|
| Keep using `y` after `T x = y;` | Structs **move** on assignment and argument passing. Using `y` afterward is `E_MOVE`. Borrow with `&y` for read-only access. Numbers, `bool`, `str`, and unit quantities are copied |
| `int n = 3;` | Types come after names: `let n: i32 = 3;`. Use `var` for mutable bindings |
| Untyped integer literals are `int` | Unconstrained bare integer literals default to `i32` (`-7 / 2 == -3`) and adapt locally when constrained (e.g. `i64`/`u8`/`f64`). Function signatures and `const` declarations require explicit types |
| `int` widens implicitly to `long` | No implicit conversions. `let w: i64 = n;` is `E_TYPE`; write `n as i64`. For potentially lossy conversions, use `u8::try_from(n)` |
| `if (x) stmt;` | No parentheses required around conditions, and braces are mandatory. `if` is an expression, so there is no `?:` |
| `n++`, `a % b`, `for (;;)` | `n += 1`. `%` supports unitless `i32`/`i64`/`u32`/`u64` and sign follows the left operand, as in C++. Infinite loops use `loop { … }` |
| `switch` compiles with missing `case`s | `match` must be exhaustive; missing cases report `E_MATCH` with the missing values |
| Throw exceptions and `try`/`catch` | No exceptions. Return `Result<T, E>` and handle with `?` or `match`. Bug-class errors panic |
| Return values can be ignored | Discarding a `Result` is `E_TYPE`. To discard intentionally, write `let _ = f();` |
| `nullptr`, dereferencing empty `optional` | No null. `T?` must be unwrapped via `match`, `if let`, or `??` before use |
| Naming conventions like `double dose_mg` | `f64[mg]`. Mismatched units produce `E_UNIT` |
| Declaring a name once per block | Same — redeclaring in the same scope is `E_NAME` |
| Defaulted struct `==` (`= default`) | Struct equality is not implemented yet; compare fields |
| Templates, concepts, overloading | Multi-parameter generics (`struct`/`enum`/`fn`), `concept` with associated types and cross-module `impl`, and `Quantity` bounds are supported; ad-hoc overloading is intentionally omitted |
| Raw pointers, `reinterpret_cast`, inline assembly | No `reinterpret_cast` or inline assembly; raw FFI pointers (`*const T`/`*mut U`) and `extern "C"` calls are permitted only inside explicit `#[safety("...")] unsafe { ... }` blocks |

Integer overflow is undefined behavior in C++, whereas Salus halts at the operator. Saving the snippet below as `example.sal` and running it exits with code 1, and all three executors report the exact same location.

```salus
module overflow;
// exit: 1

fn next(n: i32) -> i32 { n + 1 }

fn main() {
    io::println(next(41));
    io::println(next(2147483647));
    io::println("unreachable");
}
```

```text
42
example.sal:4:28: [E_RUNTIME] i32 overflow in `+`
```

Line 2 (`// exit: 1`) is a marker read by this guide's automated test suite, not a language feature.

## Coming from Rust

Ownership and moves, shared borrows, `Result`/`Option`/`?`, exhaustive `match`, `if let`/`while let`/`let … else`, `#[test]`, and the names and meanings of `Vec`, `String`, and `Arc` match Rust. Key differences:

| Rust habit | In Salus |
|---|---|
| `let mut x` | `var x`. `mut` is reserved, so `let mut` is `E_SYNTAX` |
| Shadowing with `let x = x + 1;` | Redeclaring in the same scope is `E_NAME`; use a new name. Shadowing an outer name in an inner block is allowed |
| `impl T { … }` | Methods and associated functions are written inside the `struct` body |
| `impl Drop for T` | `~T() { … }` |
| Struct fields `a: i32,` | Fields end with semicolons: `a: i32;`. Enum variants use commas |
| `let n = 8;` is `i32` | Same for unconstrained bare integers (`i32`), with local function-body inference for other constrained widths; function signatures and `const` require explicit types |
| `?` converts errors via `From` | `?` requires matching error types; use `match` to convert between different error types |
| `&mut T` parameters | General `&mut T` parameters, local `&T`/`&mut T` bindings with NLL, disjoint field borrows, and `&T` reference returns are supported; storing references inside structs and explicit lifetime parameters are not yet supported |
| Closures borrow from the environment | `\|x\| …` cannot capture outer variables (`E_BORROW`). Transfer ownership with `move \|x\| …` |
| Traits and generic functions | Multi-parameter generic functions/structs/enums, `concept` with associated types (including cross-module `impl`), and `F: Fn` method callbacks are supported |
| `#[derive(PartialEq, Clone, Debug)]` | `#[derive(Clone)]` is supported on structs (`String`, `Arc`, and derived structs have `.clone()`); struct `==` and `Debug` printing do not exist yet |
| `loop`, `break value`, `values[i]` (`Vec`) | Same meaning. `values[i] = x` works on fixed-size `[T; N]` and `var` / `&mut` `Vec<T>`; moving non-copy elements out still requires `remove(i)` or `pop()`. `%` works on `i32`/`i64`/`u32`/`u64`, not `f64`/`f32` |
| Wrapping overflow in release builds | Always panics across every executor |
| Discarding `Result` is a warning | It is an error — even when bound to a name and never read |
| Detached tasks via `tokio::spawn` | Tasks can only be spawned inside `task::scope` and cannot outlive it. Scheduling is deterministic and time uses virtual ticks |
| Positional arguments only `f(a, b)` | Named arguments and default values are supported: `scale(3, offset: 1)` |
| `unsafe`, `extern "C"` | Supported for FFI with mandatory `#[safety("...")]` justification |
| `cargo` and crates | `salus pkg` supports lockfiles (`salus.lock`) and vendoring for local/git dependencies; no public central registry yet |

Compared with Rust's full lifetime system, Salus supports CFG NLL local `&T`/`&mut T` borrows, general and forwarded `&mut T` parameters, disjoint field borrows, `[T; N]` / `&mut Vec<T>` indexing, and non-dangling `&T` struct returns, while scalar `&mut i32` references, storing references inside structs, and task-spanning borrows remain out of scope (move values or read fields into locals before passing). [Borrowing](safety.md#borrowing)

## Features Not in Either Language

| Feature | One-line summary | Guide |
|---|---|---|
| Unit quantities | `5[mg]`, `f64[mL/h]`. Checks dimensions and scales with no implicit conversion | [Units](safety.md#quantities-with-units) |
| Temperature points and differences | `4[Cel] + 3[K]` works; `4[Cel] + 4[Cel]` is rejected | [Temperature](safety.md#temperature-points-and-differences) |
| Coordinate frame types | Mixing `Point3<Lps>` and `Point3<Ras>` produces `E_SPACE` | [Coordinate Frames](safety.md#coordinate-frames) |
| Range types | `type HeartRate = u16 in 0..=350;` | [Range Types](safety.md#range-types) |
| Code systems | Validates `loinc!("2345-7")` check digits at compile time | [Code Systems](safety.md#code-systems) |
| Protected values | `Phi::new(…)` cannot be passed to output or logs (`E_PHI`) | [Protected Values](safety.md#protected-values-phi) |
| Three-executor comparison | Runs the same tests on both interpreters and native, comparing results | [Testing](tools.md#testing) |
| Requirements traceability | Compiler tooling reads `#[req]` and `#[verifies]` directly | [Traceability](tools.md#requirements-traceability) |
| Deterministic schedules and exploration | Varies task schedules to find failures and reproduces them deterministically | [Concurrency](concurrency.md#exploring-all-possible-schedules) |
| Execution recording and replay | Records a native run and reopens it in the debugger | [Recording and Replay](debugging.md#recording-and-replay) |
| Pipe `\|>` | `x \|> f(a)` is `f(x, a)` | [Pipes](language.md#capturing-closures-and-pipes) |

## What Not to Expect Yet

- **Minimal high-level frameworks.** `stdlib/salus/` already provides 24 prototype modules (collections, strings, filesystem `fs`, TCP/UDP `net`, TLS/HTTP, SQLite `db`, HL7/FHIR/DICOM helpers, virtual and real clocks), while general-purpose async web frameworks and certified clinical libraries are not shipped yet.
- **Native C ABI only for external interop.** C ABI (`extern "C"` + `salus bindgen`) and package management (`salus pkg` with `salus.lock` and vendoring) exist today, whereas `import cpp` and a public central package registry do not exist yet.
- **Unverified performance targets.** Native builds are development artifacts used to verify equivalence with the interpreters. Measurements exist only for isolated experiments such as the CPU job worker pool.
- **No compatibility promises.** Syntax and behavior may change between revisions.

See [Current Status: Not Yet Implemented](status.md#what-is-still-missing) for the full list. For a comparison with adding libraries and lints to Rust or C++, see [Roadmap 8.8](../08-roadmap.md#88-alternative-review-must-it-be-a-new-language).
