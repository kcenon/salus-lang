# Language Tour

> **Language**: **English** | [한국어](language.ko.md)

This tour introduces the syntax currently supported by the prototype in order. Every example in this document has been executed on all three engines (AST, MIR, and native) and verified to produce the same output. Because the design document [02-syntax](../02-syntax.md) includes syntax that is not yet implemented, treat this document and [Current Status](status.md) as the reference for what works today.

Units, ownership, protected values, and `Result` are covered in [Types for Safety](safety.md). [Concurrency](concurrency.md) introduces tasks, channels, and [`async move { ... }` owned futures](concurrency.md#owned-futures).

## Program Shape

```salus
module clinic.queue;

fn waiting(total: i32, served: i32) -> i32 {
    total - served
}

fn main() {
    io::println(waiting(12, 5));
}
```

```text
7
```

- The first declaration is `module name;`. Module names may be dot-separated.
- Functions are written `fn name(param: Type) -> ReturnType { body }`. Omitting the return type means the function returns no value.
- If the last expression in a block has no trailing semicolon, its value is the result of the block. A function body is also a block, so it returns a value without `return`. Use `return value;` for early returns.
- Comments start with `//`.
- Built-in names such as `io::println` and `text::field` are available without `import`.

The entry function `main()` takes no parameters. Both synchronous and asynchronous `main` functions may return `void`, `i32`, or `Result<void>` using the built-in `Error` type. A `Result<void>` entry point implicitly returns `Ok()` when it reaches the end. Returning `Err` or propagating an error with `?` runs cleanup and exits with code 1 and a fixed diagnostic. [Entry-point results](../usage.md#entry-point-results)

## Values and Variables

```salus
module bindings;

fn main() {
    let limit: i32 = 8;         // Cannot be reassigned
    var used: i32 = 0;          // `var` permits reassignment
    used += 3;
    used = used + 1;
    let free: i32 = limit - used;
    let label = if free > 0 { "open" } else { "full" };
    io::println(f"{label}: {free} of {limit}");
}
```

```text
open: 4 of 8
```

- `let` is immutable and `var` is mutable. Assigning to a `let` binding produces `E_TYPE` (`declare it with var`).
- Types are annotated as `name: Type` and are usually inferred for local bindings. Unconstrained bare integer literals default to `i32`, while decimal or exponent literals default to `f64` (see [Integers and Floats](#integers-and-floats) below).
- `if` is an expression that produces a value. Both branches must have the same type.

### Constants and Compile-Time Evaluation

Module `const` declarations require a type annotation, and their values are evaluated at compile time. Functions declared with `constexpr fn` may be called in constant initializers.

```salus
module constants;

constexpr fn twice(n: i32) -> i32 { n * 2 }

const BEDS_PER_WARD: i32 = 8;
const CAPACITY: i32 = twice(BEDS_PER_WARD);     // Evaluates to 16 at compile time
const MAX_RATE: f64[mL/h] = 999.9[mL/h];

fn main() {
    io::println(CAPACITY);
    io::println(MAX_RATE);
    io::println(twice(21));                     // Same function works at runtime too
}
```

```text
16
999.9 mL/h
42
```

- Constants may hold integers, floats, their unit quantities, `bool`, `char`, `str`, [code values](safety.md#code-systems), and [range type](safety.md#range-types) values. Initializers may use literals, other constants, arithmetic and logical operators, integer-quantity unit conversions, and `constexpr fn` calls.
- A constant may reference constants declared later in the same module. Mutual cycles are diagnosed.
- A `constexpr fn` may use scalar parameters and return values, immutable local bindings, conditional branches, early returns, and calls to other `constexpr fn` functions. It can also be called like a normal function at runtime.
- Exporting with `export const MAX_RATE: ...` lets other modules read it as `limits::MAX_RATE` or import it selectively. Local bindings shadow module constants of the same name.
- Local `const` declarations inside functions accept constant expressions of `i8`, `i16`, `u8`, `u16`, `u32`, `u64`, `usize`, `char`, `i32[unit]`, or a range type.

[Execution and limits of constant functions](../prereg/p1a-doc-typecheck.md#constant-functions)

### Primitive Types

| Type | Values | Notes |
|---|---|---|
| `i32` | Signed 32-bit integer | Default for integer arithmetic. Overflow and division by zero halt at runtime with `E_RUNTIME` |
| `i8`, `i16`, `i64`, `u8`, `u16`, `u32`, `u64`, `usize` | Other integer widths | Literal ranges are checked, and `i8`/`i16`/`i32` may serve as bounded range bases. `usize` is fixed to unsigned 64-bit (`size_t`) on supported POSIX targets and cannot be a range base or implicit array index. Lossless conversions use `as` (`i8 as i16`/`i32`/`i64`, `count as i64`, `count as f64`, `small as f32`). Allowed only when every value of the source type fits exactly in the target: up to `u16`/`i16` for `f32`, and up to `i32`/`u32` for `f64`. Potentially lossy conversions use `u8::try_from(value)` |
| `f32`, `f64` | Single- and double-precision floats | Unconstrained decimal/exponent literals and integer unit literals (e.g. `5[mg]`) default to `f64`. `let p: f32[%] = 98.0[%];` rounds directly from source text to binary32. Dynamic values of the two widths are never mixed implicitly |
| `bool` | `true`, `false` | `&&` and `\|\|` short-circuit |
| `char` | Unicode scalar value (`U+0000..=U+D7FF`, `U+E000..=U+10FFFF`) | Literals use `'a'`, escapes (`\0`, `\n`, `\r`, `\t`, `\'`, `\\`, `\u{...}`), and reject surrogates. `u8 as char` and `char as u32`/`u64`/`usize` widen losslessly. `char` is excluded from `extern "C"` signatures and `#[repr(C)]` pointers |
| `str` | String value | Literals are `"..."`; interpolation is `f"..."` |
| `String` | Owned string | Created with `String::from("...")` or `"...".into()` when `String` is expected. Use `.clone()` for a separate owned copy and `&name` to borrow |

### Integers and Floats

Unconstrained bare integer literals default to `i32` and unify with a local integer or float type when constrained within a function body. Literals with a decimal point or exponent evaluate as `f64`.

```salus
module numbers;

fn half(n: i32) -> i32 { n / 2 }

fn main() {
    io::println(half(-7));      // `i32` division truncates toward zero
    io::println(-7.0 / 2.0);    // Decimal literals default to `f64`
    let n: i32 = 10;
    io::println((7 / 2) + n);   // `i32` context from right-hand `n` propagates to left operand
    let wide: i64 = 3000000000;
    io::println(wide);
}
```

```text
-3
-3.5
13
3000000000
```

Integer literals support decimal, `0x` hexadecimal, and `0b` binary forms, and may contain `_` separators after the first digit (`1_000_000`, `0xFF_FF`). Floating-point significands also allow separators.

- Out-of-range literals such as `let n: i32 = 2147483648;` are rejected by `check` with `E_TYPE`.
- Runtime arithmetic overflow (`2147483647 + 1`) halts at that operator with `E_RUNTIME`. Values never wrap silently.
- The remainder operator `%` operates on two matching unitless integer values (`i8`, `i16`, `i32`, `i64`, `u32`, `u64`, `usize`) and has the same precedence as `*` and `/`. Because `/` truncates toward zero, the sign of the remainder matches the left operand (`-7 % 3` is `-1`, `7 % -3` is `1`). Dividing by zero or evaluating `MIN % -1` on signed integers halts at that operator with `E_RUNTIME`, just like `/`. `%=` is also supported. `%` on `f64` or `f32` is `E_TYPE`, and `%` on integer unit quantities is `E_UNIT`.

Special `f64` values are written by name only. Unitless `f64` provides `f64::NAN` and `f64::INFINITY`; to attach a unit, write an explicit cast such as `f64::NAN as f64[mg]`.

| Method | Result |
|---|---|
| `a.is_nan()` | True if NaN |
| `a.is_finite()` | True for finite values and both signed zeros; false for NaN and infinity. Also works on unit quantities |
| `a.min(b)`, `a.max(b)` | Returns NaN if either operand is NaN, so NaN is never silently dropped |

Separate finiteness checks apply to arithmetic and unit conversions. Dividing a floating-point number by `0.0` or `-0.0` (including `0.0 / 0.0`) does not return infinity or NaN; it halts at that operator with `E_RUNTIME` (`division by zero`). Any `f64` or `f32` `+`, `-`, `*`, or `/` whose result is infinite or NaN also halts at that operator. `1.0 / 0.0` in a module constant initializer is rejected before execution by `check` with `E_TYPE`. Operations with finite results, such as dividing a finite number by `f64::INFINITY` to get `0`, do not halt. [03 §3.3](../03-safety.md#33-eliminating-c-undefined-behavior-one-by-one) · [NaN verification](../../spec/p0-hazards.md#reading-verification-ids)

## Control Flow

```salus
module loops;

fn main() {
    var total: i32 = 0;
    for i in 1..=4 {            // 1, 2, 3, 4 (`1..4` excludes end bound)
        total += i;
    }
    io::println(total);

    let samples: [i32; 3] = [120, 250, 90];
    var slow: i32 = 0;
    for value in samples {      // Iterates fixed-length array elements
        if value >= 200 {
            slow += 1;
        }
    }
    io::println(slow);

    var countdown: i32 = 3;
    while countdown > 0 {
        countdown -= 1;
        if countdown == 1 {
            break;              // `continue` is also supported
        }
    }
    io::println(countdown);
}
```

```text
10
1
1
```

`for` iterates over fixed-length arrays, integer ranges (`a..b`, `a..=b`), and shared-borrowed `Vec`s (`for value in &values`). `for await`, which iterates over asynchronous producers, is covered in [Concurrency](concurrency.md#async-iteration).

An unconditional `loop` exits only via `break`. Writing `break value` makes that value the result of the `loop` expression.

```salus
module search;

fn main() {
    var readings = Vec::<i32>::new();
    readings.push(118);
    readings.push(95);
    readings.push(140);
    var i: i32 = 0;
    let first_odd = loop {
        if readings[i] % 2 == 1 {
            break readings[i];      // Yields this value as the loop result
        }
        i += 1;
    };
    io::println(first_odd);
    io::println(i);
    io::println(-7 % 3);            // Remainder sign follows the left operand
}
```

```text
95
1
-1
```

- `break` and `continue` apply to the innermost enclosing loop. A valued `break` is allowed only inside `loop`; using it in `while` or `for` produces `E_TYPE`.
- Within a single `loop`, either every `break` carries a value or none does. The value's type becomes the type of the `loop` expression; a `loop` with only valueless `break` has type `void`.
- A `loop` with no `break` is a diverging expression that can exit only via `return` or panic, so it may sit at the end of a function returning `i32`. The same holds for a `loop` where every `break` expression diverges, such as `break return 1;`.
- When a valued `loop` is used as a statement such as `loop { break 5; }`, its value is discarded without error. If the value is owned, it is released at the end of the statement.
- Moving the same value on every iteration is rejected with `loop may move ... more than once`, just as in `while`.

## Arrays

Fixed-length arrays have type `[ElemType; length]`. Indices are `i32`, and out-of-bounds indexing halts at runtime with `E_RUNTIME`.

```salus
module arrays;

fn last(samples: [i32; 3]) -> i32 {
    samples[samples.len() - 1]
}

fn main() {
    let samples: [i32; 3] = [5, 9, 12];
    let zeros: [i32; 3] = [0; 3];   // Repeats the value three times
    io::println(last(samples));
    io::println(last(zeros));
}
```

```text
12
0
```

Use `var` for indexed writes such as `a[i] = x` and `a[i] += 1`. Earlier copies of a Copy array keep their values. The index and right-hand side can read the array or change a disjoint field. Mutably borrowing the same array through its enclosing struct during the write is rejected with `E_BORROW`.

For dynamically sized collections, use `Vec<T>`. Create one with `Vec::<T>::new()`, append with `push`, and check its length with `len()`. Read elements through shared iteration or indexing `values[i]`, overwrite elements with `values[i] = x` (on `var` or `&mut` `Vec<T>`), remove an element with `remove(index)` or `pop()`, clear with `clear()`, or transform with `retain`, `map`, `filter`, `fold`, `any`, and `all` (`map`/`filter`/`fold`/`any`/`all` currently require Copy element types). Indexing borrows the element just like arrays: copyable elements (`i32`, etc.) are read by value, while move-only elements such as structs and `String` are used in place (`values[i].field`, `values[i].read()`, `io::println(values[i])`). Use `remove(i)` to take an element out. Out-of-bounds indexing halts with `E_RUNTIME` (`Vec index out of bounds`). See [Types for Safety](safety.md#owned-collection-vec) for an example.

## Slices (`&[T]`, `&mut [T]`)

Slices provide borrowed, zero-copy views (`&[T]` shared, `&mut [T]` mutable) into `[T; N]` arrays, `Vec<T>`, or existing slices without allocating a new container.

```salus
module slices;

fn sum(items: &[i32]) -> i32 {
    var acc: i32 = 0;
    for x in items {
        acc += x;
    }
    acc
}

fn zero_first(items: &mut [i32]) {
    if !items.is_empty() {
        items[0] = 0;
    }
}

fn main() {
    var a: [i32; 4] = [10, 20, 30, 40];
    let head = &a[..2];
    let mid = &a[1..=2];
    io::println(sum(head));
    io::println(mid.len());
    io::println(mid.first() ?? -1);
    zero_first(&mut a[2..]);
    io::println(f"{a[2]} {a[3]}");
}
```

```text
30
2
20
0 40
```

- Borrow a full array or vector via `&a`, `&mut a`, `&v`, or `&mut v` (including array fields such as `&w.arr`), or select a subrange with `&a[lo..hi]`, `&a[lo..=hi]`, `&a[lo..]`, `&a[..hi]`, `&a[..=hi]`, or `&a[..]`.
- Read `.len()`, `.is_empty()`, `.get(i)`, `.first()`, and `.last()` (`Option<T>` for Copy elements), iterate with `for x in s`, index `s[i]`, or mutate in place via `m[i] = x` and `m[i].field = x` on `&mut [T]`. Out-of-bounds slice indices or ranges halt at runtime with `E_RUNTIME`, and slices cannot be formatted or printed directly (`E_TYPE`).
- Return borrows are checked for parameter provenance (`E_BORROW`), slice elements are invariant, closures cannot return slices (`E_BORROW`), and slices cannot be stored in structs, enums, tuples, arrays, `Vec<T>`, `Result<T, E>`, `Phi<T>`, or `extern "C"` signatures (`E_TYPE`). Slicing `Phi<T>` directly produces `E_PHI`.

## Tuples

Use tuples to group a few values without naming a struct, such as returning two values from a function.

```salus
module pairs;

fn split(total: i32, size: i32) -> (i32, i32) {
    (total / size, total % size)
}

fn main() {
    let (full, rest) = split(17, 5);
    io::println(f"{full} full, {rest} left");
    let reading = (36.5[Cel], true);
    io::println(reading.0);
    let nested = ((1, 2), "tag");
    io::println(nested.0.1);
    let ((x, _), label) = nested;
    io::println(f"{label} {x}");
}
```

```text
3 full, 2 left
36.5 Cel
2
tag 1
```

- Tuple types list their element types in order, such as `(i32, bool)`. Two tuple types match only when their element count, order, and types all match.
- Access elements with `pair.0`, `pair.1`, and chain accesses for nested tuples such as `nested.0.1`.
- Destructure with `let (a, b) = pair;`. Pattern positions accept identifiers, `_` (discard), and nested tuple patterns. An identifier starting with an underscore like `_issues` is a regular readable binding.
- Destructuring moves ownership of the tuple. Reading `nested.0.1` after destructuring in the example above produces `E_MOVE`.
- Single-element tuples are written `(T,)` for the type and `(value,)` for the value. `(value)` is a parenthesized expression, and `()` is `void`.

## Structs

```salus
module order;

struct Order {
    id: i32;
    urgent: bool;

    fn routine(id: i32) -> Order {          // Associated function without receiver; called as Order::routine(...)
        Order { id: id, urgent: false }
    }

    fn label(&self) -> str {                // Method taking &self; called as order.label()
        if self.urgent { "urgent" } else { "routine" }
    }

    async fn label_after_wait(&self) -> str {
        time::sleep_until(1).await;
        self.label()
    }

    fn expedite(&mut self) {
        self.urgent = true;
    }

    fn finish(self) -> str {
        f"{self.id} {self.label()}"
    }
}

async fn main() {
    let first = Order::routine(7);
    var second = Order::routine(8);
    second.expedite();
    let label = first.label_after_wait().await;
    io::println(f"{first.id} {label}");
    io::println(second.finish());
}
```

```text
7 routine
8 urgent
```

- Declare fields as `name: Type;` and construct instances with `Type { field: value }`.
- Functions without a receiver are associated functions and are called as `Order::routine(...)`.
- Synchronous methods take `&self` to read or `&mut self` to mutate fields. `&mut self` methods can be called on `var` bindings or their fields.
- `self` (a value receiver) moves the receiver into the method. After `second.finish()` in the example above, `second` can no longer be used.
- An `async` `&self` method is awaited directly at the call site, as in `first.label_after_wait().await`. The caller retains ownership of `first` during the wait and can use it again afterward. Async value-receiver methods are also awaited directly (`item.close().await`), as are async functions taking shared non-receiver parameters (`async fn f(o: &Order)` called as `f(&first).await`).
- Destructors `~Type() { ... }` are covered in [Types for Safety](safety.md#ownership-and-move).

### Update Literals and Type Parameters

```salus
module settings;

struct Alarm {
    low: i32;
    high: i32;
    muted: bool;
}

struct Tagged<T> {
    value: T;
    source: str;

    fn get(&self) -> T { self.value }
}

fn main() {
    let base = Alarm { low: 40, high: 120, muted: false };
    let night = Alarm { muted: true, ..base };
    io::println(f"{night.low}..{night.high} muted={night.muted}");

    let count = Tagged::<i32> { value: 7, source: "manual" };
    let flag = Tagged::<bool> { value: true, source: "sensor" };
    io::println(f"{count.get()} from {count.source}");
    io::println(f"{flag.get()} from {flag.source}");
}
```

```text
40..120 muted=true
7 from manual
true from sensor
```

**Update literals** such as `Alarm { muted: true, ..base }` set the explicitly listed fields and take the remaining fields from `base`.

- Explicitly listed fields are evaluated first in source order, followed by a single evaluation of the base expression. The base must have the same type.
- If a copied-over field is an owned value, it is moved out of the base. Owned fields cannot be taken from a borrowed value or from a struct with a destructor.
- Updating a struct from another module requires every field—including those taken from the base—to be public. [Behavior and source checks](../prereg/p1a-doc-typecheck.md#struct-update-literals)

Structs, enums, and functions may declare one or more **type parameters** (with optional `Quantity` or `concept` bounds, including cross-module `concept` declarations and associated types).

- Construct instances with an explicit type argument such as `Tagged::<i32> { ... }`. `Tagged<i32>` and `Tagged<bool>` are distinct types. Even a fieldless `struct State<T>;` produces distinct types for different arguments, which can be used to encode state in the type system.
- Inside methods, `T` is bound to the receiver's type argument, and the body is checked for each concrete instantiation. Even for a method that is never called, `check` can report errors on statements completely unrelated to `T` (such as `let x = undeclared_name;`) at that line. However, this definition-site check is narrow: it skips statements mentioning `T`, values of type `T`, or any token (including type, variant, or method names) shared with an earlier statement that touches `T`, and reports at most one error per method. Everything else is checked when called with a concrete type.
- Synchronous methods on ordinary structs may also take a single type parameter, such as `fn echo<T>(&self, value: T) -> T`, called with `order.echo::<i32>(7)`. Definition-site checking follows the same narrow rules as above.
- `fn apply<F: Fn>(&self, callback: F, value: i32) -> i32 { callback(value) }` is a method accepting a closure parameter. Call it as `apply(|n: i32| n + 1, 7)`; the method may invoke the callback multiple times during the call. The body of such a method is checked only at call sites.

[Type specialization](../prereg/p1a-doc-typecheck.md#nominal-structs-taking-a-single-type-argument) · [Explicit type arguments](../prereg/p1a-doc-typecheck.md#synchronous-methods-taking-explicit-type-arguments) · [Callback scope](../prereg/p1a-doc-typecheck.md#fn-callbacks-on-synchronous-methods)

## Enums and match

Enum variants may have no payload, positional fields, or named fields. `match` must be exhaustive; omitting a case produces `E_MATCH` identifying what is missing.

```salus
module triage;

enum Job {
    Idle,
    Queued(i32),
    Held { count: i32, retry: bool },
}

fn describe(job: Job) -> str {
    match job {
        Job::Idle => "idle",
        Job::Queued(count) | Job::Held { count, .. } if count < 0 => "invalid",
        Job::Queued(count) => f"queued {count}",
        Job::Held { retry: again, .. } if again => "retry",
        Job::Held { count, .. } => f"held {count}",
    }
}

fn level(score: i32) -> str {
    match score {
        0 => "none",
        1..=3 => "low",
        4 | 5 => "mid",
        _ => "high",
    }
}

fn main() {
    io::println(describe(Job::Queued(3)));
    io::println(describe(Job::Held { count: 7, retry: true }));
    io::println(describe(Job::Held { count: 7, retry: false }));
    io::println(level(2));
    io::println(level(9));
}
```

```text
queued 3
retry
held 7
low
high
```

- Arms are tested top to bottom, and the first matching arm is chosen. If an `if condition` guard evaluates to false, matching continues with the next arm.
- `other => return value` returns immediately from the enclosing function when that arm is selected. The return value is checked against the function's return type, and the arm does not contribute a value to the `match`. In a `void` function, `other => return` may omit the value.
- `_` ignores remaining values, while `other => ...` binds the entire remaining value to `other`. That binding is visible only in the arm's guard and body. An owned value can be read in the guard and moved in the body once the arm is selected.
- Alternatives joined by `|` must bind the same names with the same types. Use `..` to ignore remaining fields.
- When matching elements of a shared-borrowed `Vec` (`for a in &alarms { match a { ... } }`), pattern-bound `bool`, `i32`, `i64`, `f32`, and `f64` (including unit quantities) are treated as shared references and may be read with `*measured`. The result is a copy preserving any unit, and works identically in guards and bodies, though not inside closures (`move || *n` is `E_TYPE`, and `|| *n` is rejected as a capture with `E_BORROW`). Writing the bare name reads the same value. Applying `*` to a non-reference value is `E_TYPE`; applying `*` to a non-copy borrowed value such as a struct, string, or enum is `E_BORROW`; applying `*` to a borrowed binding of an unsupported type (other integers such as `u8`, range types, or `str`) is `E_TYPE`; and `*r = v` is not yet supported.
- Signed integers (`i8`, `i16`, `i32`) and `char` match literals and ranges (`1..=3`, `'a'..='z'`), and strings match literals. Exhaustive `char` matches span the valid scalar ranges across the surrogate gap (`U+D800..=U+DFFF`).
- Qualify variants with their enum name, as in `Job::Queued`. Writing `Idle =>` without qualification binds the entire remaining value to a variable named `Idle`, causing subsequent arms to trigger `unreachable match arm`.
- Only `Option`'s `None` and `Some(...)` and `Result`'s `Ok(...)` and `Err(...)` may omit their qualifier. [Optional values and Result](safety.md#optional-values)

### Extracting Values with Patterns

`if let`, `while let`, and `let ... else` extract values only when a pattern matches. The `else` block of `let ... else` must diverge via `return`, `break`, or `continue`.

```salus
module records;

enum Record {
    End,
    Line(str),
}

fn code_of(record: Record) -> str {
    let Record::Line(line) = record else {
        return "end";
    };
    let "REPLY" = text::field(line, "|", 0) else {
        return "skipped";
    };
    let code = text::field(line, "|", 1);
    if let "" = code {
        return "empty";
    }
    code
}

fn main() {
    io::println(code_of(Record::Line("REPLY|ACK")));
    io::println(code_of(Record::Line("EVENT|ACK")));
    io::println(code_of(Record::Line("REPLY|")));
    io::println(code_of(Record::End));
}
```

```text
ACK
skipped
empty
end
```

## More on Functions

```salus
module calls;

fn scale(value: i32, factor: i32 = 2, offset: i32 = 0) -> i32 {
    value * factor + offset
}

fn main() {
    io::println(scale(3));                      // Uses default arguments
    io::println(scale(3, offset: 1));           // Skips middle parameter by naming `offset`
    io::println(scale(3, offset: 1, factor: 10));

    fn twice(n: i32) -> i32 { n * 2 }           // Local function inside block
    let add = |x: i32, y: i32| x + y;           // Closure
    io::println(add(twice(2), 1));
}
```

```text
6
7
31
5
```

- Positional arguments come first, followed by named arguments written `name: value`. Argument expressions are evaluated once each in the order written.
- Parameters may specify default values with `= expr`.
- Local functions and `|x| ...` closures cannot access outer local variables; doing so produces `E_BORROW` (`a non-capturing closure cannot capture ...`). Pass needed values as parameters, or transfer ownership with a `move` closure as shown below.

### Capturing Closures and Pipes

```salus
module tally;

struct Counter {
    total: i32;

    fn add(&mut self, amount: i32) { self.total += amount; }
    fn value(&self) -> i32 { self.total }
}

fn double(n: i32) -> i32 { n * 2 }
fn add(n: i32, amount: i32) -> i32 { n + amount }

fn main() {
    let counter = Counter { total: 0 };
    var bump = move |amount: i32| -> i32 {
        counter.add(amount);
        counter.value()
    };
    io::println(bump(3));
    io::println(bump(4));

    io::println(5 |> double() |> add(1));
}
```

```text
3
7
11
```

A **`move` closure** takes ownership of outer values used in its body. Copyable values are copied, while owned values such as structs and `Vec` are moved. In the example above, `counter` is moved into `bump` and can only be accessed through `bump` afterward.

| What the closure does with captured values | Binding | Calls |
|---|---|---|
| Reads only | `let` | Multiple |
| Mutates fields or calls `&mut self` methods | `var` | Multiple |
| Consumes an owned value (moves it elsewhere) | `let` | Once |

Reassigning an entire captured binding is not yet supported. [Ownership checks](../prereg/p1a-doc-typecheck.md#expression-bodies-and-call-modes-of-synchronous-owned-closures)

The **pipe operator** `x |> f(a)` is equivalent to `f(x, a)`. It passes the left-hand value as the first argument to the right-hand call, letting multi-step pipelines read in execution order.

- `x |> t.run(a)` is equivalent to `t.run(x, a)`. The right-hand side must end in a call.
- Pipes are left-associative: `5 |> double() |> add(1)` means `add(double(5), 1)`.
- To apply `?` to a piped call result, parenthesize it: `(x |> f(a))?`.
- In `x |> opt?.run(a)`, if `opt` is `None`, neither `x` nor `a` is evaluated.

[Pipe source checks](../prereg/p1a-doc-typecheck.md#pipe-operator-and-direct-calls)

### Async Closures

Inside an `async` function, you can define `let next = async |n: i32| -> i32 { n + 1 };` and call it directly with `next(2).await`. Like synchronous non-capturing closures, it cannot borrow outer values (`E_BORROW`), nor can it be passed as a callback or spawned as an independent task. To hold outer values for deferred execution, use an [`async move { ... }` owned future](concurrency.md#owned-futures). The body of `task::scope(async |scope| { ... })` is a separate structured-task construct.

### Contracts

Declare function preconditions and postconditions with `pre` and `post`. They are checked at runtime, and a violation halts with `E_RUNTIME` at the contract's source location.

```salus
module contracts;

fn difference(upper: i32, lower: i32) -> i32
    pre(upper >= lower)
    post(result: result >= 0)
{
    upper - lower
}

fn main() {
    let gap = difference(7, 3);
    assert(gap == 4);
    io::println(gap);
}
```

```text
4
```

Calling `difference(3, 7)` halts at the `pre` line with `precondition failed in difference`. Contract conditions must evaluate to `bool` and cannot perform output or read input (`E_TYPE`).

## Strings and I/O

| Function | Behavior |
|---|---|
| `io::println(value)` | Prints a value on its own line, including its unit if present |
| `io::read_line()` | Reads one line from standard input including its line ending; returns an empty string at EOF |
| `text::field(string, delimiter, index)` | Returns a single field split by `delimiter` (0-based; missing fields return an empty string) |
| `text::field_count(string, delimiter)` | Returns the number of fields |
| `text::byte_len(string)` | Returns the UTF-8 byte length |
| `log::info(string)` | Writes one general log line; cannot accept protected values |
| `trace::audit(string)` | Writes to the audit stream (standard error) prefixed with `audit:` |

```salus
module echo;
// stdin: ACK\n\nBUSY\nSTOP\nOK\n

fn main() {
    var seen: i32 = 0;
    while true {
        let raw = io::read_line();
        if raw == "" {                                  // EOF
            break;
        }
        let line = text::field(text::field(raw, "\r\n", 0), "\n", 0);  // Strips trailing line endings
        if line == "" {
            continue;                                   // Skips empty lines
        }
        if line == "STOP" {
            break;
        }
        seen += 1;
        io::println(match line {
            "OK" | "ACK" => "accepted",
            "BUSY" => "retry",
            _ => "unknown",
        });
    }
    io::println(f"{seen} replies");
}
```

```text
accepted
retry
2 replies
```

The output above comes from `printf 'ACK\n\nBUSY\nSTOP\nOK\n' | salus run echo.sal`. You can also supply an input file with `salus run --input file echo.sal`.

## Splitting Across Files

`import a.b;` loads `a/b.sal` relative to the directory containing the entry source (the module root). That file must declare `module a.b;`. Other modules can only access functions, structs, and enums marked with `export`, qualified by the last path segment.

```text
bag_timer/
├── main.sal            module bag_timer;     import pump.settings; import pump.bag;
└── pump/
    ├── settings.sal    module pump.settings; export fn rate(state: str) -> i32 { … }
    └── bag.sal         module pump.bag;      export fn minutes_left(…) -> i32 { … }
```

In `main.sal`, call them as `settings::rate("RUN")` and `bag::minutes_left(400, 100)`. This exact layout lives in [`examples/bag_timer/`](../../examples/bag_timer/).

```sh
printf 'RUN\nFAST\n' | salus run examples/bag_timer/main.sal
```

| Import form | Usage |
|---|---|
| `import dose.rate;` | `rate::ml_per_hour(...)` |
| `import dose.rate as r;` | `r::ml_per_hour(...)` |
| `import dose.rate.ml_per_hour as dose_per_hour;` | `dose_per_hour(...)` |
| `import dose.rate.{ml_per_hour};` | `ml_per_hour(...)` |
| `import dose.rate.*;` | Uses all exported names directly |
| `export import dose.order.{Order};` | Re-exports imported names as public items of this module |

- If the end of a dotted path resolves to a module, it creates a module qualifier; otherwise it selects an exported item from the preceding module. If both are possible, `E_NAME` is reported. Use `.{name}` to select an item explicitly.
- Accessing unexported items or private fields from another module is rejected with `E_MODULE_PRIVATE`.
- Structs with the same name defined in different modules are distinct types.
- **General `type` aliases**: `type Alias = TargetType;` (module-level or block-local) creates a transparent alias to any non-closure type, supporting forward references and cycle detection (`E_TYPE`); `export type` aliases require every referenced target type to be `export` (`E_MODULE_PRIVATE`), and aliases unwrap transparently for struct literals, enum variants, associated calls, range constructors, coordinate markers, and `impl`.
- **Test-only items (`#[test_only]`)**: Mark test/dev helper `fn`, `struct`, `enum`, `type`, `const`, or struct methods with `#[test_only]` to allow calls inside `#[test]`, other `#[test_only]`, `dev.*` modules, and the REPL while rejecting product-code references with `E_PROFILE` and excluding test-only items from `salus build --release` binaries (also exempted from `#[req]` in `salus trace` and Class B/C profile checks).
- Errors inside an imported module are reported with that module file's line and column.

A larger example is in [`examples/modules/`](../../examples/modules/), and the complete rules are in [Modules in Usage](../usage.md#splitting-code-across-multiple-files-into-modules).

## Variance and Subtyping Policy

Salus uses **strict nominal invariance** across its entire type system:

- **No implicit subtyping**: Distinct nominal types (including structs, enums, range types, and unit quantities with distinct symbols) never implicitly coerce to one another. Conversions are always explicit via `.into()`, `as`, or explicit constructors.
- **Invariant generic type parameters**: All generic containers and nominal types (`struct S<A, B>`, `enum E<L, R>`, `Vec<T>`, `Option<T>`, `Result<T, E>`, `Arc<T>`, `Phi<T>`) are **invariant** in every type parameter.
- **Invariant mutable references (`&mut T`) and sound shared borrows (`&T`)**: Mutable references (`&mut T`) are strictly invariant in `T` and subject to call-site and per-scope non-lexical lifetime (NLL) exclusivity checks, preventing aliasing-induced soundness defects. Shared references (`&T`) enforce borrow-origin lifetime provenance on returned references (both free functions and borrowed-receiver methods) and prohibit escaping references to local stack bindings or owned parameters.
- **Canonical evaluation & UTF-8 slicing semantics**: On `Vec` index assignment `v[i] = rhs`, `i` and `rhs` are evaluated before the bounds check across all three engines (AST, MIR, Native); compound assignment `v[i] += rhs` evaluates `i` exactly once and checks bounds before reading the element. `text::slice(s, start, end)` clamps byte offsets and floor-aligns both endpoints to valid UTF-8 codepoint boundaries so slices never split a multi-byte character.

### Using a returned structure reference

Use a plain `let` inside a function for a returned `&T`, as in `let item = view(&record);`. The same rule applies if a branch selects the reference or a method returns it. You can read `item.id`, copy a scalar into a `var`, or call a shared method. You can change a mutable owner again after the reference's last use.

The prototype rejects a reference in a `var`, a pattern that takes ownership, an array or a persistent REPL binding. You cannot move an owned field out of a returned reference. While a call evaluates later arguments, the borrowed receiver's source remains borrowed. A shared method returning a reference can keep the whole receiver borrowed, even if its body selects one field. For disjoint access, pass just the required field to a function, as in `view(&pair.left)`.

## Syntax Not Yet Available

These features appear in the design documents but are not yet accepted by the prototype. Using them typically produces `E_SYNTAX`, `E_NAME`, or `E_TYPE`.

- Generic async methods and compile-time array evaluation
- Async `&mut self`, async struct borrows not awaited directly at the call site (storing, returning, or passing futures to tasks), and storing references inside structs
- Remainder on floats and unit quantities, and stream-processing APIs
- Closure parameters on free functions, generic `FnMut` and `FnOnce` bounds, and `async move |...|` closures
- `f64`-based range types, code systems outside LOINC, SNOMED CT, and KCD, and general macros
- Production-certified medical libraries (`med.hl7`, `med.fhir`, `med.pacs`) beyond the prototype runtime shims and `kcenon` adapters

See [Current Status](status.md) for which phase each feature is planned for.
