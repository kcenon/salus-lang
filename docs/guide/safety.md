# Types for Safety

> **Language**: **English** | [한국어](safety.ko.md)

This is where Salus differs most from other languages. Mistakes such as mixing incompatible units, confusing coordinate frames, logging patient identifiers, or reusing a moved resource are rejected by `check` **before execution**. This document covers only what the prototype actually checks today, in order: units, coordinate frames, range types, code systems, protected values, ownership and borrowing, `Result` and optional values, and panics. The full design is in [03-safety](../03-safety.md).

Examples in this document that trigger errors carry `// expect-error: CODE` on the offending line. Each diagnostic has been verified on that line with the prototype.

![Five Defense Layers of the Salus Safety Model](../images/diagrams/safety-defense-layers.svg)

## Quantities with Units

Appending `[unit]` to a number creates a quantity. Its type is written `f64[mg]`.

```salus
module infusion;

fn rate(volume: f64[mL], duration: f64[h]) -> f64[mL/h] {
    volume / duration
}

fn main() {
    let hourly = rate(500[mL], 4[h]);
    io::println(hourly);
    io::println(hourly as f64[mL/min]);          // Explicit `as` converts scales within the same dimension
    let total = 250.0[mg] + (0.75[g] as f64[mg]);
    io::println(total);
    io::println(1500[ms] as f64[s]);
}
```

```text
125 mL/h
2.0833333333333335 mL/min
1000 mg
1.5 s
```

There are three rules:

1. **Values of different dimensions cannot be added, compared, or assigned.** `5[mg] + 2[mL]` produces `E_UNIT`.
2. **Values of the same dimension at different scales are never converted implicitly.** `250[mg] + 0.75[g]` also produces `E_UNIT`. State which side to convert explicitly with `as f64[mg]`.
3. **Multiplication and division combine units.** `500[mL] / 4[h]` has type `f64[mL/h]`. Exponents are also supported, so `kg/m2` equals `kg/m/m` and `s-1` equals `1/s`.

```salus
module mixed;

fn main() {
    let dose = 5[mg];
    let volume = 2[mL];
    io::println(dose + volume); // expect-error: E_UNIT
}
```

Supported units (in UCUM notation — **33 curated unit atoms** plus unitless `1` and clinical aliases `mcg`, `mmHg`, `[hnsf'U]`):

| Category | Units |
|---|---|
| Mass | `ug` (alias `mcg`), `mg`, `g`, `kg` |
| Length / Volume | `mm`, `cm`, `m`, `mL`, `L` |
| Time | `ns`, `ms`, `s`, `min`, `h` |
| Pressure | `mm[Hg]` (alias `mmHg`) |
| Temperature | `K`, `Cel`, `[degF]`, `[degR]` |
| Radiation Absorbed Dose | `mGy`, `Gy` |
| Radiation Equivalent Dose | `uSv`, `mSv`, `Sv` |
| Radioactivity | `Bq`, `kBq`, `MBq` |
| Frequency | `Hz`, `kHz` |
| CT Attenuation | `HU` (alias `[hnsf'U]`) |
| Ratio / Unitless | `%` (`1` for dimensionless scalars) |

`mcg` aliases `ug` (`250[mcg]` prints as `250 ug`), `mmHg` normalizes to `mm[Hg]`, and `[hnsf'U]` normalizes to `HU`. Writing ISMP error-prone abbreviations (`cc`/`CC` suggesting `mL`, `U`/`u`, or `IU`/`Iu`/`iu`) fails at `check` with `E_UNIT` due to clinical misreading risk.

### Integer Quantities and Duration

In addition to `f64`, quantities can have underlying types `f32`, `i32`, or `i64`. Use integer quantities for durations or counts where rounding must not occur.

```salus
module timing;

fn wait_for(timeout: Duration) -> i64[ns] { timeout }  // Duration aliases i64[ns]

fn main() {
    let short: i32[s] = 2[s];
    io::println(short as i32[ms]);              // Coarse to fine unit: exact integer multiplication
    let long: i64[s] = 2[s];
    io::println(long as i64[ns]);
    io::println(wait_for(500[ms]));             // Lossless integer literals pass directly
    io::println(Duration::from_secs_f64(0.5, round: Nearest));

    let dose = 250[mcg];                        // `mcg` aliases `ug`
    io::println(dose);
    let bmi: f64[kg/m2] = 70[kg] / (1.75[m] * 1.75[m]);
    io::println(bmi);
}
```

```text
2000 ms
2000000000 ns
500000000 ns
500000000 ns
250 ug
22.857142857142858 kg/m/m
```

- `as` conversions on integer quantities are allowed **only in the direction of exact multiplication**. Converting seconds to milliseconds is allowed, whereas the reverse direction can lose a remainder and produces `E_UNIT`. If the multiplication overflows, execution halts at runtime.
- `Duration` is an alias for `i64[ns]`. Anywhere a `Duration` is expected, an integer literal that converts losslessly to nanoseconds (such as `500[ms]`) is accepted directly.
- Creating a `Duration` from floating-point seconds requires an explicit rounding mode, such as `Duration::from_secs_f64(0.5, round: Nearest)`.
- `i32` quantities support addition and subtraction of matching units; `i64` quantities support comparison and conversion of matching units.
- `f32` quantities (`let p: f32[%] = 98.5[%];`) round source literals directly to single precision. `f32` and `f64` values are never mixed implicitly.

```salus
module lossy;

fn main() {
    let elapsed: i32[ms] = 1500[ms];
    io::println(elapsed as i32[s]); // expect-error: E_UNIT
}
```

[Integer conversion and overflow tests](../prereg/p1a-doc-typecheck.md#lossless-i32-unit-conversions) · [Unit exponents and BMI](../prereg/p1a-doc-typecheck.md#unit-exponents-and-bmi)

### Temperature: Points and Differences

Celsius and Fahrenheit are **points** on a temperature scale, while Kelvin here represents a **difference**. Two points cannot be added, and subtracting two points yields a difference.

```salus
module fridge;

fn main() {
    let start = 4[Cel];
    let end = start + 3[K];                     // Point + Difference = Point
    let change: f64[K] = end - start;           // Point - Point = Difference
    io::println(end);
    io::println(end as f64[[degF]]);            // Inner brackets preserve UCUM Fahrenheit notation
    io::println(change);
    io::println(Cel::from_absolute(273.15[K])); // Explicit constructor required to turn absolute K into Cel
}
```

```text
7 Cel
44.6 [degF]
3 K
0 Cel
```

Adding two temperature points such as `start + start` produces `E_UNIT`.

## Coordinate Frames

`Point3<Lps>` and `Point3<Ras>` are distinct types. To measure the distance between two points in different coordinate frames, you must apply a transform first. This prevents left-right flip mistakes in medical imaging.

```salus
module frames;

fn main() {
    let lps = Point3::<Lps>::new(1.0[mm], 2.0[mm], 3.0[mm]);
    let ras = Point3::<Ras>::new(-1.0[mm], -2.0[mm], 3.0[mm]);  // Same location expressed in RAS frame
    let aligned = Affine::<Ras, Lps>::flip_xy() * ras;          // RAS → LPS
    io::println(lps.distance(aligned));
}
```

```text
0 mm
```

Omitting the transform and writing `lps.distance(ras)` produces `E_SPACE`. This check catches mixing coordinate frames in code; it cannot prevent incorrect image headers or flips introduced at the display stage.

## Range Types

`type Name = BaseType in range;` guarantees at the type level that a value lies within that range. Because no out-of-range value can be constructed, receivers do not need to re-check the bounds.

```salus
module vitals;

type HeartRate = u16 in 0..=350;            // Device-producible range (covers 0)
type SpO2 = f32[%] in 0.0..=100.0;

const RESTING: HeartRate = HeartRate::of(60);   // Constant constructor checks range at compile time

fn describe(raw: u16) -> str {
    match HeartRate::new(raw) {             // Runtime values construct via Result
        Ok(rate) => f"rate {rate}",
        Err(_) => "rejected",
    }
}

fn main() {
    io::println(RESTING);
    io::println(describe(72));
    io::println(describe(400));
    match SpO2::new(99.0[%]) {
        Ok(value) => io::println(value),
        Err(_) => io::println("rejected"),
    }
}
```

```text
60
rate 72
rejected
99 %
```

- `HeartRate::new(value)` returns `Result<HeartRate>`, yielding `Err` if `value` is out of range.
- `SpO2::from_str("98.5")` parses a decimal in the declared unit. For `f32`, malformed input, overflow and a nonzero value rounding to zero (such as `-1e-50`) yield `ParseError::InvalidScalar`. Signed zeros and representable subnormals are valid scalars. The range check uses the rounded value and reports `ParseError::OutOfRange` if it falls outside the interval.
- `HeartRate::of(value)` is used in constant positions and fails to compile if out of range (`E_TYPE`, ``constant is outside `HeartRate` range 0..=350``).
- `0..=350` includes 350, whereas `0..350` excludes it.
- Supported underlying types are integers (`i8`, `i16`, `u8`, `u16`, `u32`, `i32`, `i64`), `f32`, and `f32[unit]`. When a unit is present, pass a value carrying that unit such as `SpO2::new(99.0[%])`. NaN is rejected.
- Range types with different names are distinct types even if their ranges are identical. Underlying-type values cannot be passed directly without construction.

Choose ranges based on **what the device can physically produce**. Narrowing a range to clinical normal limits would discard genuinely critical measurements.

## Code Systems

Observation and diagnosis codes have distinct types per code system. You cannot pass a SNOMED CT code to a function expecting a LOINC code.

```salus
module codes;

const GLUCOSE: Code<Loinc> = loinc!("2345-7");

fn is_glucose(code: Code<Loinc>) -> bool {
    code == GLUCOSE
}

fn main() {
    let infarction = snomed!("22298006");           // Code<Snomed>
    let diagnosis = kcd!("I21.9", edition: 9);      // Code<Kcd<9>>
    io::println(is_glucose(loinc!("2345-7")));
    io::println(GLUCOSE);
    io::println(infarction);
    io::println(diagnosis);
}
```

```text
true
2345-7
22298006
I21.9
```

| Literal | Type | Checked at compile time |
|---|---|---|
| `loinc!("2345-7")` | `Code<Loinc>` | Numeric body, hyphen, and Mod 10 check digit |
| `snomed!("22298006")` | `Code<Snomed>` | 6–18 digits without leading zero, Verhoeff check digit, and concept-ID partition (`00`, `10`) |
| `kcd!("I21.9", edition: 9)` | `Code<Kcd<9>>` | One uppercase letter + two digits, optional dot + 1–3 digits. Edition 8 (`edition: 8`) is a distinct type `Code<Kcd<8>>` |

```salus
module codes_mixed;

fn order(test: Code<Loinc>) -> bool { true }

fn main() {
    io::println(order(snomed!("22298006"))); // expect-error: E_TYPE
}
```

- Code values are copyable and support `==` and `!=` between matching types. They can be used in constants, function parameters, and return values.
- Plain strings cannot be passed where a code is expected. A literal with an invalid check digit (`loinc!("2345-8")`) produces `E_TYPE`.
- Validation checks **syntax only**. It does not verify whether the code exists in a terminology release or is currently active.

[LOINC Mod 10 rules](https://loinc.org/kb/users-guide/calculating-mod-10-check-digits) · [SNOMED CT identifier specification](https://docs.snomed.org/snomed-ct-specifications/snomed-ct-release-file-specification/snomed-ct-identifiers) · [Statistics Korea KCD 9th revision reference](https://kostat.go.kr/boardDownload.es?bid=246&list_no=437418&seq=1#page=4) · [Source checks](../prereg/p1a-doc-typecheck.md#loinc-literals-and-nominal-codes)

## Protected Values (PHI)

A value wrapped with `Phi::new(value)` cannot be printed, logged, or interpolated into strings.

![PHI Information Flow & Ownership Destruction Lifecycle](../images/diagrams/phi-ownership-flow.svg)

```salus
module audit;

fn main() {
    let id = Phi::new("SYNTHETIC-ID");
    log::info("accepted");          // Plaintext messages without protected values are allowed
    log::info(f"patient {id}"); // expect-error: E_PHI
}
```

- `io::println(id)`, `log::info(f"... {id}")`, passing a protected value to ordinary string functions, and matching it against string patterns all produce `E_PHI`.
- All `Phi<T>` values and `PatientId` are **non-`Copy` owned values** subject to move semantics: reusing a moved value, repeating it in `[x; N]`, or calling `.reveal()` / `.map()` twice on a `Phi<T>` without duplicating triggers `E_MOVE`. (`PatientId` is a distinct nominal type without `.reveal()` or `.map()`.)
- Call `.clone()` to duplicate a `Phi<T>` or `PatientId` explicitly, or derive `#[derive(Clone)]` on structs holding cloneable protected fields (fixed-size non-`Copy` array and tuple fields such as `[Phi<T>; N]` do not derive `Clone`; clone elements individually or use `Vec<Phi<T>>`). `.clone()` on `Phi<T>` must stay pure (impure `.clone()` paths are rejected with `E_PHI` `[CL-72]`).
- A named identifier can be borrowed as `&id` for a `&PatientId` parameter. For an `async` function, await it directly at the call site as `lookup(&id).await`. When forwarding an already-borrowed parameter to another `&PatientId` parameter, pass `id` directly. Passing a borrowed parameter by value, returning it, or storing it produces `E_BORROW`.
- The debugger and REPL mask strings and protected values as `<masked>`.
- Calling `.reveal(reason)` unwraps `Phi<T>` after emitting an `audit:<reason>` entry; empty or whitespace-only reasons are rejected at compile time for string literals (`[E_PHI]`) and at runtime across AST, MIR VM, and native (`[E_RUNTIME]`, `[CL-10]`). **Prototype ceiling (`CL-10`, `CL-43`)**: at the language level, `.reveal()` writes to the process audit stream (with fail-closed audit gating verified in `salus.clinical.gateway`), and heap-pinned move-only `Secret<T>` zero-on-drop is `Tested` (scope stated; OS swap/core-dump and `SIGKILL` limits apply).
- This mechanism prevents accidental explicit flows; it is not a security barrier against intentional exfiltration.

```salus
module phi_clone;

fn main() {
    let id = Phi::new("SYNTHETIC-ID");
    let dup = id.clone();
    if id.reveal("primary") == dup.reveal("backup") {
        log::info("cloned");
    }
}
```

```text
audit:primary
audit:backup
cloned
```

## Ownership and Move

A struct value has only one owning binding at a time. Passing it to another function or assigning it to another binding **moves** ownership, and the original binding can no longer be used. When the owner leaves scope, its destructor `~Type()` runs once.

```salus
module guards;

struct Guard {
    label: str;
    ~Guard() { trace::audit(self.label); }      // Runs when owner's lifetime ends
}

fn hand_off(guard: Guard) -> Guard { guard }    // Returns received ownership intact

fn main() {
    let first = Guard { label: "first" };
    {
        let second = Guard { label: "second" };
        let owner = hand_off(first);            // Ownership moves from `first` to `owner`
        io::println(owner.label);
    }                                           // Drops `owner` then `second` in reverse creation order
    io::println("done");
}
```

```text
first
audit:first
audit:second
done
```

Using the original binding after a move produces `E_MOVE`.

```salus
module moved;

struct Guard {
    label: str;
    ~Guard() { trace::audit(self.label); }
}

fn consume(guard: Guard) {
    io::println(guard.label);
}

fn main() {
    let guard = Guard { label: "line" };
    consume(guard);
    io::println(guard.label); // expect-error: E_MOVE
}
```

- Copyable values such as numbers, `bool`, `char`, unit quantities, and `str` are copied rather than moved, whereas all `Phi<T>` values and `PatientId` are non-`Copy` and move unless cloned explicitly with `.clone()`.
- Moving the same value inside a loop is rejected with `loop may move ... more than once`.
- When execution halts with a panic, destructors of live values still run in reverse order. Panicking again inside a destructor (a double panic) aborts the process immediately, so avoid fallible operations in destructors. [Example](../../examples/cleanup_panic.sal)

## Borrowing

To allow read-only access without transferring ownership, borrow with `&`.

```salus
module borrow;

struct Series {
    id: i32;
    slices: i32;

    fn is_empty(&self) -> bool { self.slices == 0 }
}

fn describe(series: &Series) -> str {           // Read-only borrow keeps ownership with caller
    if series.is_empty() { "empty" } else { "ready" }
}

fn shout(text: &str) -> i32 { text::byte_len(text) }

fn main() {
    let series = Series { id: 7, slices: 12 };
    io::println(describe(&series));
    io::println(series.id);                     // Owner stays usable after shared borrow

    let name = String::from("sensor");          // Owned 6-byte string (prints byte_len == 6)
    io::println(shout(&name));
}
```

```text
ready
7
6
```

If a borrowed reference outlives its owner, `E_LIFETIME` is reported; moving or mutating the owner while borrowed produces `E_BORROW`.

`name.clone()` reads an owned `String` and creates a separately owned copy; the original and clone can each be moved independently. `let saved: String = view.into();` obtains an owned `String` from a borrowed string in the same way. The expected `String` type required by `.into()` can come from a variable annotation, return type, function argument, or the `??` fallback of a `String?`.

```salus
module dangling;

fn pick() -> &str {
    let local = String::from("temp");
    &local // expect-error: E_LIFETIME
}

fn main() {
    io::println(pick());
}
```

```salus
module busy;

fn main() {
    let owner = String::from("abc");
    let view = &owner;
    let moved = owner; // expect-error: E_BORROW
    io::println(view);
}
```

Current borrow checking covers CFG NLL local `&T`/`&mut T` bindings, shared borrows in synchronous and `async` calls, local `String` values, shared iteration over `Vec`, general and forwarded `&mut T` struct parameters, disjoint field borrows, `[T; N]` / `&mut Vec<T>` indexing, and non-dangling `&T` struct returns (see the exact boundary table below). A mutable receiver `&mut self` is borrowed exclusively from the start of argument evaluation until the call returns. Reading or mutating overlapping fields while evaluating arguments produces `E_BORROW`; read the needed values into local variables first, then call the method.

A mutable receiver may assign new values to fields of `self`. Replacing an owned field installs the new value first and then destroys the previous value. Even if the previous value's destructor panics, the enclosing value is cleaned up with the new field in place. Scalar `&mut T` references (e.g., `&mut i32`), storing references inside structs, and passing borrows to tasks belong to the deferred/Phase 2 boundary.

A value receiver `self` is cleaned up like an owned function parameter. If the method returns a value, the caller takes ownership of it. The caller moves the receiver before evaluating trailing arguments; if a trailing argument or async call ends in a panic or cancellation, the moved value is still cleaned up. Owned fields of a struct with a destructor cannot be partially moved out even inside a value-receiver method.

A directly awaited `async` `&self` method holds a shared borrow of the receiver from the start of trailing-argument evaluation through return or cancellation. Trailing-argument evaluation may suspend, and mutating or moving overlapping fields remains forbidden throughout. If an array element is the receiver, the array path is borrowed while other struct fields remain usable. The method may read the shared receiver and reborrow it to other shared methods. Temporary receivers are cleaned up by the caller. The future cannot be stored, returned, or passed to a separate task.

Shared struct parameters (`async fn fetch(client: &Client, n: i32)`) and `&PatientId` parameters on async functions follow the same rules. Await them directly at the call site (`fetch(&client, n).await`), and `client` cannot be moved or mutated even while trailing arguments suspend. An already-borrowed parameter is reborrowed by name (`fetch(client, 1).await`). The same applies to `&Vec<T>` and `&Arc<T>` parameters and to async methods combining `&self` with shared parameters (`a.compare(&b, later().await).await`). A borrowed `Vec` does not move its elements while awaiting, and a borrowed `Arc` does not change its reference count. Binding such a call's future to a name, returning it, or discarding it with `let _ =` produces `E_TYPE`; spawning it onto a child task with `s.spawn(...)` produces `E_BORROW`. Borrows passed to tasks are part of Borrow Checking Phase 2. [Roadmap 8.5](../08-roadmap.md#85-core-challenge-of-p1a-the-borrow-checker)

### Supported vs. Unsupported Borrow Forms

| Form | Status | Rules and Diagnostics |
|---|---|---|
| Named struct `&T` / `&mut T` (and `&self` / `&mut self`) | **Supported** | CFG NLL local borrows, forwarded `&mut T` parameters, disjoint field borrows, and non-dangling `&T` struct returns (`E_BORROW` / `E_LIFETIME`). |
| Local `&str` & `&Cell<i32>` | **Supported** | Shared string views in functions and `let` / synchronous call borrows of `Cell<i32>` (`E_LIFETIME` if outliving owner). |
| `Vec<T>` shared iteration & `[T; N]` / `&mut Vec<T>` indexing | **Supported** | Shared element views in iteration and in-place element indexing; a shared `Vec` element cannot expose a mutable shared handle (`Channel` / `AtomicI32`: `E_BORROW`). |
| Synchronous `move \|...\|` closures | **Supported** | Captures owned values explicitly by move (`move`). |
| Scalar `&mut T` (e.g. `&mut i32`) | **Unsupported** | Rejected at `check` (`E_TYPE`: mutable `&mut` reference needs a named struct owner). |
| Struct interior references | **Unsupported** | Storing `&T` or `&mut T` inside struct fields is not supported (`E_TYPE` / `E_BORROW`). |
| Slices (`&[T]`, `&mut [T]`) | **Supported** | Borrowed zero-copy array/`Vec`/sub-slice views (`&a[lo..hi]`, `..=`, open bounds, coercion from `&a`/`&v`/`&mut a`/`&mut v`); non-Copy slices use in-place reads/writes (`s[i].field`, `m[i] = x`), return borrows preserve parameter origin (`E_BORROW`), and mutable slices disallow aliasing (`E_BORROW`). |
| Borrowing / non-`move` capturing closures & task-spanning borrows | **Unsupported** | Non-`move` closures cannot capture bindings, and `&T` / `&str` borrows cannot be passed into `async move` or `s.spawn(...)` (`E_BORROW`). |

## Owned Collection: Vec

```salus
module batch;

struct Sample {
    label: str;
    ~Sample() { trace::audit(self.label); }
}

fn main() {
    var samples = Vec::<Sample>::new();
    samples.push(Sample { label: "a" });
    samples.push(Sample { label: "b" });
    samples.push(Sample { label: "c" });
    io::println(samples.len());
    for sample in &samples {
        io::println(sample.label);
    }
    samples.remove(1);
    samples.retain(|sample| sample.label == "a");
    io::println(samples.len());
}
```

```text
3
a
b
c
audit:b
audit:c
1
audit:a
```

`push`, `remove`, and `retain` can be called on a `var` collection or its field. `for sample in &samples` leaves element ownership in the collection and reads from front to back. Non-copy elements are borrowed in the loop body, and the collection can be mutated again after the loop ends. Indexing `samples[i]` also borrows the element: in-place use such as `samples[i].label` is allowed, whereas moving a non-copy element out with `let s = samples[i];` produces `E_MOVE` (use `remove(i)` instead). Mutating the same collection while evaluating an index expression produces `E_MOVE`; mutating it during shared iteration produces `E_BORROW`.

`remove(index)` returns the element at the 0-based `i32` index while preserving the order of the remaining elements. Out-of-bounds indices halt with `E_RUNTIME`. If the return value is unused as in the example above, the removed element is destroyed at the end of the statement. When the collection is dropped, remaining elements are destroyed in reverse order.

`retain` calls a synchronous non-capturing closure once per element from front to back. Non-copy elements are borrowed inside the closure. Elements for which the closure returns `true` remain in order; elements returning `false` are destroyed in place. If the closure or a destructor panics, remaining elements follow the standard panic cleanup rules.

## Failures as Values: Result and ?

Salus has no exceptions. Functions that can fail return `Result<T, E>`, and callers handle them with `match` or propagate errors upward with `?`. `Result<T>` uses the default `Error` type.

```salus
module narrow;

enum CountError { OutOfRange(i32) }

fn to_byte(value: i32) -> Result<u8, CountError> {
    match u8::try_from(value) {
        Ok(byte) => Ok(byte),
        Err(_) => Err(CountError::OutOfRange(value)),
    }
}

fn print_byte(value: i32) -> Result<void, CountError> {
    let byte = to_byte(value)?;                // Propagates the same CountError on failure
    io::println(byte);
}

fn report(value: i32) {
    match print_byte(value) {
        Ok(()) => {},
        Err(CountError::OutOfRange(_)) => io::println("out of range"),
    }
}

fn main() {
    report(200);
    report(300);
}
```

```text
200
out of range
```

- Using a `Result`-producing expression as a standalone statement produces `E_TYPE` (`unused Result`). Binding it to a name and never reading it (`let saved = store();`) also counts as discarding it and produces `E_TYPE` (``unused Result bound to `saved` ``), including underscore-prefixed names like `_saved`. To discard intentionally, write `let _ = ...;` verbatim; alternative spellings such as `var _ = ...;` or `let _ | _ = ...;` are not accepted. Reassigning a `var` holding a `Result` requires that the current value was read on every path first: if it was only handled on one branch or a previous loop iteration's value is overwritten unread, that assignment produces ``unused Result in `pending` is overwritten``, and if the last assigned value is never read before leaving the scope where the `var` was declared (including via `return`, `break`, or `continue`), it produces ``unused Result assigned to `pending` `` (both `E_TYPE`). `pending = retry(pending);` reads the previous value on the right-hand side before overwriting it. This check catches discarding a `Result` as a whole; it does not catch a `Result` nested inside a tuple or struct, nor one that is read without handling the error. Paths that leave a function via `?` propagation or panic are already reporting failure and do not reject an unread reassignment. Outer `var` bindings cannot be captured by ordinary closures, and moving a `Result` into a `move` closure counts as reading it, so failing to call that closure can drop the error. Owned futures are discarded with the same syntax: discarding a borrow-free async call with `let _ = g(args);` evaluates only its arguments and does not execute the function body, whereas a synchronous `Result` function executes and its returned result is discarded. [Discard verification](../../spec/p0-hazards.md#reading-verification-ids)
- `?` is used inside a function returning a `Result` with the same error type (the success type may differ). To convert between error types, use `match` as in the example above.
- In return expressions, type annotations, and function arguments where `Result` is expected, construct values with `Ok(value)` and `Err(error)`. If a function, closure, or imported function has the same name, that name is resolved first. `Result::Ok(...)` and `Result::Err(...)` refer to the built-in constructors when `Result` denotes the built-in namespace; if a module alias or type named `Result` is in scope, normal qualified-name rules apply.
- User-defined structs and enums may be used as error types. Passing an owned value to `Err(error)` transfers ownership into the result.
- In `match`, `if let`, `while let`, and `let ... else`, `Ok(value)` and `Err(error)` destructure according to the scrutinee's `Result` type. Bare `Ok` or `Err` without parentheses acts as an ordinary identifier binding where bindings are accepted. Variants of other enums must be written `Type::Variant`.
- A `Result<void, E>` success is constructed with `Ok(())` or `Ok()`, and destructured with `Ok(())`, `Ok()`, or `Result::Ok`. `()` is a `void` expression with no stored payload.
- Success types may be scalars, structs, enums, or other value types. A `Result<void, E>` function that finishes normally returns `Result::Ok`. `Result<_>` keeps the default `Error` type and infers the success type.

## Optional Values

Salus has no null. When a value may be absent, mark its type with `?` so callers must handle the missing case.

```salus
module lookup;

struct Bed {
    ward: str;
    number: i32;
}

fn find(code: str) -> Bed? {
    match code {
        "A1" => Some(Bed { ward: "A", number: 1 }),
        _ => None,
    }
}

fn number_of(code: str) -> i32 {
    find(code)?.number ?? 0
}

fn main() {
    io::println(number_of("A1"));
    io::println(number_of("Z9"));
    if let Some(bed) = find("A1") {
        io::println(bed.ward);
    }
    let Some(bed) = find("Z9") else {
        io::println("no bed");
        return;
    };
    io::println(bed.ward);
}
```

```text
1
0
A
no bed
```

| Syntax | Meaning |
|---|---|
| `Bed?` | Same type as `Option<Bed>` |
| `Some(value)`, `None` | Present value, absent value |
| `a ?? b` | Value inside `a` if `Some`, otherwise `b` (`b` is evaluated only when needed) |
| `a?.field` | Skips all trailing accesses, calls, and indices and evaluates to `None` if `a` is `None` |
| `if let Some(x) = a`, `let Some(x) = a else { ... }` | Extracts the value only when present |

Detailed rules:

`Option<T>` and `T?` are the same type. `Some(value)` wraps a value, while `None` requires a context that fixes the `Option` type (such as a return type or variable annotation). Owned values are supported, as in `let label: String? = Some(String::from("ready"));`. `let Some(text) = label else { return; };` moves the value into `text` on success. `match label { Some(text) => ..., None => ... }` handles both variants. `if let None` and similar patterns match the empty variant when the scrutinee is an `Option`, and act as ordinary variable bindings on other types.

`option ?? fallback` evaluates the left-hand `Option<T>` once, unwrapping the inner value if `Some`, and evaluates the right-hand `T` only if `None`. `a ?? b ?? c` groups as `a ?? (b ?? c)`, and `opt ?? 0 > 5` parses as `(opt ?? 0) > 5`. For nested optionals, `Some(None)` is outer-present and returns the inner `None`.

A function returning `Result<String?>` distinguishes `Ok(Some(text))`, `Ok(None)`, and `Err(error)`. In `lookup()? ?? "default".into()`, `?` propagates `Err` first and `??` applies to the resulting optional. In type position, `T??` denotes a nested optional type.

`packet?.payload.values[index()]` skips all trailing postfix operations when `packet` is `None`, and continues on the payload when `Some`. In `packet?.payload?.values[index()]`, an intermediate `None` also skips remaining indexing and argument evaluation. Parentheses terminate the chain, and if the final plain access already yields an optional, it is wrapped one level deeper. Applying `?.` to a `Result` propagates `Err` and continues postfix operations on the `Ok` payload. The result of an `Option` chain must be a storable value.

If the payload supports equality comparison, `Option` also supports `==` and `!=`: two `None`s are equal, two `Some`s compare their payloads, and ownership of both operands is preserved. [Optional-chain runtime test](../../tests/run/p0-optional-chain.sal)

## Panics: Unrecoverable Errors

Conditions that indicate a program bug halt execution with a **panic** rather than returning a value. The exit code is 1 and the diagnostic is `E_RUNTIME`.

| Condition | Diagnostic location |
|---|---|
| `i32` overflow, division or remainder by zero (`/` / `%`) | The operator |
| Floating-point division by zero, or floating-point arithmetic producing infinity or NaN | The operator |
| Array or `Vec` index out of bounds | Opening bracket |
| Nested call depth exceeds the engine stack limit (`256` frames / `288` with destructor reserve in AST, MIR VM, and REPL; OS thread stack guard or `SALUS_CALL_LIMIT` in compiled native executables) | The call expression |
| `assert(condition)` is false | `assert` |
| `pre`/`post` contract violation | The contract line |

The AST interpreter, MIR VM, and native REPL enforce a nested call depth limit of **`256`** frames including the entry frame (`call_limit`), plus **`32`** reserved cleanup frames (`cleanup_call_reserve`, up to `288` total) so destructors can still run cleanly while unwinding. Compiled native executables are not artificially capped at `256` calls and instead enforce a target OS thread stack guard (reporting `E_RUNTIME` stack overflow while unwinding live destructors), while honoring `SALUS_CALL_LIMIT=<N>` when an explicit call-count bound or interpreter parity boundary is needed. On panic, destructors of live values run in reverse order before exiting. Use `salus test --engines=both` to verify that all three engines report the same location and cleanup order.

## Summary: What Is Caught and When

| Mistake | Caught at | Diagnostic |
|---|---|---|
| Unit or dimension mismatch, implicit conversion, lossy integer conversion, forbidden abbreviations `cc`/`CC`/`U`/`u`/`IU`/`Iu`/`iu` | `check` | `E_UNIT` |
| Mixing coordinate frames | `check` | `E_SPACE` |
| Printing or logging a protected value | `check` | `E_PHI` |
| Using a moved value | `check` | `E_MOVE` |
| Reference outliving its owner | `check` | `E_LIFETIME` |
| Moving or mutating while borrowed | `check` | `E_BORROW` |
| Non-exhaustive `match` | `check` | `E_MATCH` |
| Discarded `Result`, type mismatch, out-of-range literal | `check` | `E_TYPE` |
| Mixing code systems, invalid check digit, out-of-range constant for a range type | `check` | `E_TYPE` |
| Out-of-range runtime input for a range type | Runtime | `Err` of `Result` (handled as a value) |
| Overflow, division by zero, out-of-bounds index, contract violation | Runtime | `E_RUNTIME` |

This table reflects what the prototype implements today. Language-wide guarantees (such as "safe code has no undefined behavior") remain **design goals**; per-item conditions and verification status are tracked in the [Claims Register](../../spec/claims.md).
