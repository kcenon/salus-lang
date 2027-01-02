# 03. Safety Model

## 3.1 Four Layers of Defense and the Final Layer Outside the Language

Boundaries directly verifiable in the prototype include reuse of moved values, adding incompatible units, mixing LPS and RAS coordinates, printing protected strings to standard output, range type bounds, mixing code systems, and discarding a `Result`. [Currently checked scope and examples](guide/safety.md) Static checks run via `salus check`, while runtime contracts, array bounds, and resource cleanup are reproduced across AST, MIR, and native. The phases that enforce full borrowing rules and safety classes, along with per-control execution evidence, are recorded separately. [Static diagnostics](../spec/diagnostics.md) · [Per-hazard control verification](../spec/p0-hazards.md)

![Five Defense Layers of the Salus Safety Model](images/diagrams/safety-defense-layers.svg)

- **[1] Compile-time**: types, ownership, NLL borrows, UCUM units, coordinate frames, PHI flow, exhaustive matching, safety-class rules
- **[2] Runtime checks**: bounds, integer & NaN/Inf overflow, division by zero, contracts (`pre`/`post`/`assert`) — identical in AST, MIR, and native
- **[3] Interpreter analysis**: schedule exploration (default mode); dynamic UB detection & PHI taint tracking (precision mode, long-term roadmap)
- **[4] Failure isolation**: panic → notify supervisor first → enter safe state → unwind task destructors
- **[5] Outside the language**: hardware watchdog, separate monitor process, independent hardware interlock (must operate even if [1]–[4] all fail)

- Layer [2] must behave identically in both engines; there are no "debug-build-only checks."
- Layer [3] does not alter a program's logical semantics—it only observes and reports. Because execution is slower, however, time-dependent behavior can differ ([04](04-dual-execution.md) 4.6).
- Layer [5] covers failures that bypass [4]: stack overflow, out-of-memory, `abort` inside FFI, deadlock, and hardware faults (3.10).

## 3.2 Ownership and Borrowing

1. **Every value has a single owner.** Assignment and argument passing **move** by default—effectively making C++'s `std::move` the default. Copying occurs only for `Copy` types (such as integers) or via explicit `.clone()`.
2. **There are two kinds of borrows.** Any number of shared borrows `&T` may coexist, or a single exclusive borrow `&mut T`, but never both at once (Aliasing XOR Mutability).
3. **A borrow cannot outlive its owner.** Lifetimes are inferred in most cases and written explicitly (e.g., `'a`) only on structs that hold references.

A type can be `Copy` only when bitwise copy suffices and it has no destructor:

- **`Copy` types**: integers, floats, `bool`, `char`, unit and range types whose underlying type is `Copy`, and structs/enums whose fields are all `Copy` with `#[derive(Copy)]`.
- **Non-`Copy` types**: `Phi<T>` and `#[phi]` newtypes. Every point where PHI is copied must be visible in code via `.clone()`.
- **Not even `Clone`**: `Secret<T>`.

Three scenarios that cause UB in C++ become compile errors in Salus [CL-31]:

```salus
// (1) Use after move. In C++, this accesses a moved-from object
let vol = Volume::load(&series)?;
let job = RenderJob::new(vol);          // Ownership of `vol` moves into `job`
vol.dims();                             // ❌ Error: used moved value `vol` // expect-error: E_MOVE

// (2) Dangling reference. In C++, this returns a reference to a local variable
fn tag_label() -> &str {
    let s = String::from("PatientName");
    &s                                  // ❌ Error: `s` drops at end of function while reference escapes // expect-error: E_LIFETIME
}

// (3) Iterator invalidation. In C++, this mutates the vector while iterating
for inst in &series.instances {
    if inst.is_duplicate() {
        series.instances.remove(inst.index);   // ❌ Error: cannot borrow mutably while shared borrow is active // expect-error: E_BORROW
    }
}
series.instances.retain(|i| !i.is_duplicate()); // ✅ API expressing the intent directly
```

## 3.3 Eliminating C++ Undefined Behavior One by One

Safe code must not exhibit UB. Absence of memory-access errors is a guarantee [CL-05], and absence of Salus-specific UB is a goal to be checked in precise mode [CL-25]. The preconditions of these guarantees (that `core` and certified unsafe wrappers are correct) and their verification methods are recorded in the claims ledger. The table below shows how Salus handles behaviors that are undefined or unspecified in C++.

| Undefined or Unspecified in C++ | Handling in Salus |
|---|---|
| Signed integer overflow | Always checked; panics on overflow [CL-06]. When wrapping/saturating is intended, use `wrapping_*`, `saturating_*`, or `checked_*` |
| Out-of-bounds array access | Always checked; panics when out of bounds. `get(i)` returns `T?`. The compiler eliminates checks when bounds can be proven [CL-70] |
| Null dereference | No null pointers (`T?`) [CL-19] |
| Reading uninitialized variables | Static error (definite assignment analysis) [CL-36] |
| Use-after-free, dangling references | Ownership and lifetime checking |
| Data races | Static error via `Send`/`Sync` checking [CL-07] |
| Strict aliasing violations | Borrowing rules govern aliasing; type punning is allowed only inside `unsafe` |
| Unspecified function argument evaluation order | Fixed left-to-right |
| Integer division by zero | Checked; panics on zero. `checked_div` is also provided [CL-70]. Floating-point division also panics at the division operator when the divisor is zero (including `-0.0` and `0.0 / 0.0`) rather than returning infinity or NaN. Floating-point arithmetic whose result becomes infinite or NaN (e.g., overflow) likewise panics at that operator, because stopping immediately is safer in medical code than letting infinity or NaN silently flow into downstream calculations. Since NaN and infinity can still enter via named constants (`f64::NAN`, `f64::INFINITY`) and propagating `min`/`max` (row below), Class C requires floats crossing public boundaries (return values, outputs, actuator commands) to be `Finite` or range types. On 2026-11-30, the earlier edition's "floats follow IEEE 754" wording was updated to match the prototype's behavior (the owner directed on 2026-11-29 to proceed per governance recommendation; [ANO-007](anomalies.md#ano-007-reproduction)). Across AST, MIR, and native, the prototype stops at the operator with `division by zero` when dividing `f64` or `f32` (including unit quantities) with `/` or `/=` by `0.0` or `-0.0`, stops with `numeric overflow` on `f64`/`f32` arithmetic and `+=` yielding a non-finite result, and rejects `1.0 / 0.0` in constant initializers during `check`. Finite results (such as dividing a finite number by infinity to get 0) do not stop. Across MIR and native (including `--release` at `-O3`), `.checked_div()` is implemented on `f64`/`f32` (including unit quantities, returning `None` on zero divisors or non-finite results) and integer scalars (`i8`..`i64`, `u8`..`u64`, `usize`, returning `None` on zero or signed `MIN / -1`), while the frozen AST interpreter rejects `.checked_div()` with `E_AST` per ADR-017; `--release` (`-O3`) preserves the same floating-point fail-stop behavior. Class C float boundary rules (`Finite`/range types) and selectable optimizer configurations remain design specifications |
| Lossy conversions | Conversions that can truncate or overflow cannot use `as`; use `try_from` or explicit `wrapping_cast`/`saturating_cast`. The single rounding step in unit conversion is explicitly allowed as an exception ([02](02-syntax.md) 2.3) |
| Floating-point `min`/`max` and NaN | `min`/`max` propagate NaN (IEEE 754-2019 `minimum`/`maximum`). NaN-ignoring semantics like C's `fmin` are provided under a distinct name (`min_num`), because ignoring NaN would let `r.min(MAX)` return `MAX` on a NaN input [CL-69]. The current prototype executes `f64::NAN`, `f64::INFINITY`, `min`/`max`, and `is_nan` on unitless `f64`, and `is_finite` on both unitless and unit-typed `f64`. [HZ-P0-08](../spec/p0-hazards.md#reading-verification-ids) |
| Memory ordering of atomic operations | Only `SeqCst` is allowed in safe code. Weaker orderings (`Relaxed`, `Acquire`/`Release`) are isolated in `unsafe`, because the interpreter cannot reproduce weak memory effects [CL-61] |
| Stack overflow | Hitting the guard page aborts the process. Supervisors cannot catch it, so layer [5] handles it. Class C forbids recursion and computes a static stack bound. Code parsing untrusted inputs (DICOM SQ, nested FHIR JSON, etc.) enforces a nesting depth limit in all classes to prevent denial-of-service via crafted inputs |
| Out of memory | Default allocation failure aborts the process. Where failure must be handled, use fallible APIs such as `try_reserve`. Class C forbids allocation after initialization |

The CLI prototype executes `AtomicI32` `.store()` and `.load()`, allowing comparison of values read across two schedules. [Atomic operations walkthrough](usage.md#checking-return-values-of-atomic-loads)

**Why overflow checks stay on in release builds**: Rust disables integer overflow checks in release builds and wraps in two's complement. In medical computations such as cumulative infusion volume, pixel accumulation, and timer counters, silent wrap-around is hazardous. Salus therefore always checks; the cost is small in most code, and hot loops optimize explicitly with `wrapping_*` or range types.

## 3.4 Contracts

```salus
fn set_rate(&mut self, r: f64[mL/h]) -> Result<void, PumpError>
    pre(r >= 0.0[mL/h]) // Negative values passed to this internal call cannot enter the function body.
    post(self.rate <= MAX_RATE)
{ ... }
```

- Notation matches C++26 contracts, except that Salus uses `assert` where C++26 uses `contract_assert`.
- The difference lies in evaluation semantics: whereas C++26 leaves `ignore`, `observe`, `enforce`, or `quick_enforce` to the implementation, Salus **always enforces** contracts so both engines preserve identical semantics. [CL-35]
- Contract expressions must be side-effect-free, and the compiler checks this so that semantics remain identical regardless of how many times an engine or optimization level evaluates them. [CL-35]
- Violating a contract panics and follows the failure model in 3.10.
- Contract violations are themselves subject to risk analysis, because a badly written contract can halt therapy.
- In the interpreter, execution stops at the violation site and displays the call stack and argument values.

## 3.5 Unit Types (UCUM)

```salus
import med.units.*;

let dose   = 5.0[mg];
let weight = 70.0[kg];
let rate   = 0.1[mg/kg/h] * weight;         // f64[mg/h]; dimension computed by compiler
let conc   = 1000.0[ug/mL];                 // Equal to 1.0[mg/mL]
let flow: f64[mL/h] = (rate / conc) as f64[mL/h];   // ✅ Scale cancellation between mg and ug requires explicit `as` (factor 1000)

let bad: f64[mL/h] = dose / weight;         // ❌ Error: cannot assign mg/kg to mL/h // expect-error: E_UNIT
let p = sensor.read_f64() as f64[mm[Hg]];   // Only explicit `as` attaches units to external values
```

| Rule | Details |
|---|---|
| Same dimension, different scale (`mL/h`↔`L/min`) | Conversion factors between units sharing an origin are computed exactly as rationals at compile time and applied at runtime with a single multiplication (one rounding) ([02](02-syntax.md) 2.3). Integers convert only when exact. Class C requires explicit conversion with `as`. Offset-origin units follow the dedicated row below [CL-37] |
| Cancellation | Only identical symbols cancel automatically (`mg/kg/h · kg = mg/h`). Conversions where different symbols cancel dimensions (`mg/ug`) always require explicit `as`, because symbols alone cannot distinguish different kinds of quantities such as `mg/kg` (drug mass per body weight). Kind tags (e.g., UCUM annotations `{drug}`) are a research item (deadline end of P1b, [08](08-roadmap.md) 8.10) |
| Scale of dimensionless results | When different symbols cancel, a scale factor remains (`mL/L` is 10^-3). Assigning to a dimensionless type (`f64[1]`) or `%` requires normalizing the scale with `as`: e.g., `(250.0[mL] / 1.0[L]) as f64[1]` is 0.25, and `as f64[%]` is 25 |
| Different quantities of the same dimension | `Gy` and `Sv` (both `J/kg`) and `Bq` and `Hz` (both `1/s`) share physical dimensions. The prototype unit checker (`units.cpp`) distinguishes them at the type level using kind-tag dimensions (`absorbed_dose`, `equivalent_dose`, `activity`, `frequency`), rejecting mixed use (`Gy + Sv`, `Gy as f64[Sv]`, `Bq + Hz`) with `E_UNIT` and allowing only explicit conversions such as multiplying by a radiation weighting factor (`f64[Sv/Gy]`) (issue #39) |
| Unit-polymorphic functions | Unit-agnostic functions such as `approx_eq`, `scale`, and `ratio` use the `Quantity` concept (`fn approx_eq<Q: Quantity>(a: Q, b: Q, tol: Q) -> bool`). Because every unit type satisfies `Quantity`, no separate syntax for unit parameters is needed. Polymorphic functions that compute the resulting unit of multiplying or dividing two different dimensions at the type level were deferred to fallback in P1a, retaining only same-unit signatures based on `Quantity` (08 8.10, issue #33) |
| Different dimensions | Compile error [CL-03] |
| Molar conversion (`mg/dL`↔`mmol/L`) | Mass concentration and amount-of-substance concentration have different dimensions and never convert automatically; use explicit substance-specific functions carrying molar mass (e.g., `glucose::to_molar(x)`) |
| `[iU]` (international unit), `[arb'U]` (arbitrary unit) | Independent dimensions; insulin units and mg cannot convert to each other. Because international units have substance-specific definitions (e.g., insulin vs. vitamin D), substance-tag differentiation is researched alongside kind tags (deadline end of P1b). Until then, wrap each substance in a newtype |
| Clinical dimensionless quantities (HU, SUV, Z_EFF, etc.) | In UCUM, HU (`[hnsf'U]`) is a dimensionless unit of value 1, so dimension alone cannot distinguish it from `%` or other dimensionless values. The prototype unit checker (`units.cpp`) assigns HU a kind tag (`hounsfield`) and rejects mixing with `%` or `1` with `E_UNIT` [CL-14] (issue #39). Other clinical quantities such as `SUV` and `Z_EFF` are extended the same way as needed or wrapped in newtypes |
| Offset-origin units (`Cel`, `[degF]`) | Modeled as affine types. Values in `Cel` and `[degF]` are always absolute temperatures (points). Adding two absolute temperatures, multiplying or dividing an absolute temperature by a number, or combining an absolute temperature with another unit to form a derived unit fails to compile [CL-27]. The difference of two absolute temperatures yields a ratio-scale temperature of matching step size (`K` for `Cel`, `[degR]` for `[degF]`), and adding or subtracting that difference from an absolute temperature yields an absolute temperature. Rates of temperature change use ratio scales (`f64[K/h]`). `K` and `[degR]` are ratio scales and follow ordinary scale-unit rules without distinguishing absolute values from differences at the type level. Accordingly, offset-to-offset (`Cel`↔`[degF]`) and offset-to-ratio (`Cel`→`K`) conversions use `as` (02 2.3), whereas ratio-to-offset (`K`→`Cel`) cannot use `as` and requires an explicit constructor declaring an absolute temperature (`Cel::from_absolute`), preventing a 5 K difference from being turned into −268.15 Cel. Other special UCUM units (such as logarithmic scales) are outside this rule and will be decided after reviewing the UCUM specification ([08](08-roadmap.md) 8.11) |
| Notation | UCUM codes (`ug`, `mm[Hg]`, `kg/m2`) are primary. Clinical idioms are allowed only via a closed alias list (`mcg`, `mmHg`, `[hnsf'U]` / `HU`). Abbreviations on ISMP's error-prone list (`cc`/`CC`, `U`/`u`, `IU`/`Iu`/`iu`) are rejected with `E_UNIT` suggesting the proper UCUM code (UCUM's `U` is the enzyme unit µmol/min, not insulin units). The current prototype normalizes `mcg` (`ug`), `mmHg` (`mm[Hg]`), and `[hnsf'U]` (`HU`), and rejects `cc`/`CC`, `U`/`u`, and `IU`/`Iu`/`iu` with `E_UNIT`. [HZ-P0-10](../spec/p0-hazards.md#reading-verification-ids) |
| Runtime cost | Units are erased after compilation; `f64[mg]` is simply `f64` in machine code [CL-17] |
| Interoperability | Maps directly to FHIR `Quantity` (`system = http://unitsofmeasure.org`) |

## 3.6 Range Types and Code System Types

```salus
type HeartRate = u16 in 0..=350;            // Range the measurement device can produce; must cover asystole (0)
type SpO2      = f32[%] in 0.0..=100.0;     // Bounds inherit the underlying type's unit (%)

let hr = HeartRate::new(raw)?;              // Returns Err(OutOfRange) if outside bounds [CL-12]
const MAX_HR: HeartRate = HeartRate::of(300);   // constexpr constructor validates range at compile time

let glucose: Code<Loinc>  = loinc!("2345-7");     // Validates syntax and check digit at compile time
let finding: Code<Snomed> = snomed!("22298006");  // Myocardial infarction
let dx:      Code<Kcd<9>> = kcd!("I21.9", edition: 9);   // Korean Standard Classification of Diseases (9th rev.); editions are distinct types

fn order_lab(c: Code<Loinc>) { ... }
order_lab(finding);                         // ❌ Error: Code<Snomed> is not Code<Loinc> // expect-error: E_TYPE
```

- Range types encode only hard bounds that reject physically or device-impossible values—values a sensor or device cannot produce. Intended-use limits are handled not as types, but as soft limits (proceed after confirmation) as described below.
- Encoding normal clinical ranges as types would make the most critical values unrepresentable—such as heart rate 0 in cardiac arrest or the weight of an extremely premature infant. Normal ranges belong in alarm configuration, not types. Clinical alarms are a long-term roadmap item alongside Class C ([08](08-roadmap.md) 8.13).
- Hard bounds (physically impossible values enforced by types) are kept distinct from soft bounds (intended-use limits with confirmation). If a hard bound blocks a real patient, clinicians fall back to manual calculation, which is more dangerous.
- The only safe ways to construct a range type are `new` (returning `Result`) and `of` (`constexpr`). Deserialization also goes through `new`. Unchecked construction is allowed only inside `unsafe`.
- **Code system editions and licensing**
  - Code validity depends on edition: a code valid in KCD-8 can be retired in KCD-9, so the edition is encoded in the type.
  - SNOMED CT also tracks edition, module, and `effectiveTime`.
  - Default Salus distributions exclude terminology tables. Authorized users supply and declare their own release files, identified by edition and hash ([02](02-syntax.md) 2.11). Public examples and tests prefer synthetic codes; individual real codes and display names in existing documents are items to verify separately against their source terms and display/use conditions.
  - **LOINC** permits commercial and non-commercial use, copying, and distribution subject to conditions. When LOINC Table / Table Core data is used in electronic records or messages alongside lab results or clinical observations, license notices/references and the full §10 field set may be omitted (§8). Copying and distributing materials requires copyright notice, license text, and version or release date (§9). Incorporating portions of Group 1 or 3 materials into products or services requires appropriate notice for the distribution medium and attaching the corresponding LOINC identifier and display name to extracted information; third-party content must comply with separate terms or be removed (§10). Uses and distributions not otherwise specified also follow §10 notice and attribution requirements (§11). Restrictions on modifying Group 1/3 fields and terms for RELMA data and indices also apply (§§2, 6). Copying, distributing, or sharing access to RELMA Community Mappings information is prohibited, so it cannot be copied into or shared via caches (§7.2–3). Third-party content must be checked for source-specific terms and additional notices. Non-member territory reporting and fee waivers for certain SNOMED CT mappings/associations supporting LOINC use are limited to the content and purposes specified in the terms. [Regenstrief LOINC License](https://loinc.org/kb/license)
  - **SNOMED CT International Release** distinguishes internal use from product distribution under the Affiliate License Agreement. Distributors must verify Affiliate status, applicable sublicense terms, and release notices, version, and date on the distribution medium (§§2.1, 2.5, 8.3). End-user organizations' rights are verified via their own Affiliate license or applicable sublicense. Member territories follow local registration and national-edition terms, while non-member territories follow MLDS application, prior notification, usage reporting, and applicable fees for deployment/distribution territories (§§7, 9). In patient-information messages sent to third parties, SNOMED CT content is limited to identifiers and concept descriptions (§2.2.5). Public lookup services must prevent extraction of substantial terminology volumes and must not charge access fees except incidental to education or consulting (§2.2.4). [Affiliate License Agreement text](https://www.snomed.org/_files/ugd/b17a0e_eb9ad064a1774ccaa7e53000b108afd5.pdf) · [SNOMED International regional procedures](https://www.snomed.org/get-snomed)
  - **GPS distribution terms**. SNOMED International's current GPS distribution page and Technical Application section indicate CC BY-ND 4.0, whereas the 2025 Implementation Guide and the 2026-01-01 release-note text on the Release Management site indicate CC BY 4.0. Verify the terms applicable to the specific release being reused, and confirm with the rights holder when guidance conflicts. [Current GPS distribution guide](https://www.snomed.org/gps) · [GPS Technical Application section](https://docs.snomed.org/implementation-guides/gps-implementation-guide/technical-application) · [2025 GPS Implementation Guide §2](https://conf.spaces.snomed.org/wiki/spaces/RMT/pages/131958632/SNOMED%2BInternational%2BGlobal%2BPatient%2BSet%2BGPS%2Bpackage%2BImplementation%2BGuide%2B-%2B2025) · [Release Management release-note wording](https://conf.spaces.snomed.org/wiki/spaces/RMT/pages/131958316)
  - **Caching and sharing**. Material in a user's local cache remains subject to the source's use, access, and retention terms. Caching SNOMED CT International Release must likewise account for restricting access to authorized users and handling copies upon agreement termination (Affiliate Agreement §§2.7, 5.6). Before placing or serving real codes, display names, or mappings in distribution packages, public examples, CI artifacts, or caches shared across organizations, verify copying, distribution, and access rights for the specific source, edition, distributor/recipient roles, and operating territories. When a use case does not clearly fit the terms, confirm with the rights holder or relevant distribution authority.

## 3.7 PHI and Secret Values

```salus
struct Patient {
    id:    PatientId;            // #[phi] newtype: comparable/hashable, never printable
    name:  Phi<PersonName>;
    birth: Phi<Date>;
    rrn:   Secret<ResidentNo>;   // National ID number: non-copyable, zeroed on drop
}

io::println(f"{p.name}");                         // ❌ Error: Phi<T> does not implement Display // expect-error: E_PHI
log::info(f"patient {p.id.pseudonym()} admitted"); // ✅ Pseudonym ID; even masked names ("Hong G***") are PHI and excluded from logs
let shown = p.name.reveal(Purpose::Treatment);    // ✅ Explicit reveal records an audit entry automatically [CL-10]
let older = p.birth.map(|d| d.year() < 1960);     // Phi<bool>; derived values remain PHI
```

- Rules for `Phi<T>` [CL-04]:
  - Does not implement `Display`.
  - `Debug` prints only `<phi>`.
  - Serialization requires an explicit policy (`phi::Policy`).
  - Plaintext sockets, unencrypted files, and log sinks reject `Phi` at the type level. There are only two exceptions: plaintext channels declaring `phi = "plaintext-accepted"` with a risk-control ID ([05](05-network-hl7.md) 5.1), and review exports declaring `phi = "review-export"` with a risk-control ID ([08](08-roadmap.md) 8.14).
  - Closures passed to `map` must be pure. Calling sinks (logs, sockets, files) or mutating outer state is a compile error, enforced by the same purity checker used for contract expressions.
  - `reveal` first writes an audit record to a local durable buffer and fails if it cannot; forwarding to the hospital audit repository is asynchronous. Whether break-glass access is permitted is decided by product risk analysis. On automated paths, this failure is treated as a transient error (HL7 AR, [05](05-network-hl7.md) 5.2). Audit buffer failure raises a technical alert. For a patient whose identifying information cannot be shown because auditing failed, actions (assign, release) are also blocked. `audit::record` also returns `Result`. Any decision that creates or changes a patient linkage (automated matching, manual assignment, release, correction, discard) writes a decision audit (`audit::decide`) first and aborts if that write fails; archiving into the primary store and FHIR registration follow that decision. The same rule applies to both human actions and automated processing (e.g., automated re-matching). **Audit modes of the prototype `Phi::reveal`** [CL-10]: two environment variables and the build profile select the mode. The three modes below describe `salus run` with each engine (MIR, native, AST), `salus repl` with the MIR (default) or AST engine, and executables built by `salus build` with or without `--release`. The native REPL (`salus repl --engine native`) differs, as described last. **`SALUS_AUDIT_LOG=<file>` set**: each `reveal` appends a hash-chained record to that file before returning the value and also prints `audit:<reason>` to stderr. If the file cannot be opened or its existing chain does not verify, `reveal` stops with `[E_RUNTIME]` and does not return the value. **Audit required**: always on in executables built with `salus build --release`; in the other cases listed above, enabled by `SALUS_AUDIT_REQUIRED=1` (only the value `1` enables it, and no value turns it off in `--release`). If `SALUS_AUDIT_LOG` is unset or empty, `reveal` stops with `[E_RUNTIME]` and does not return the value. **Development default**: in `salus run`, the MIR and AST REPLs, and non-`--release` executables with neither variable set, `reveal` only prints `audit:<reason>` to stderr and returns the value. This mode is **not fail-closed**: the value is returned even when stderr is closed and no audit record remains. Set `SALUS_AUDIT_REQUIRED=1` together with `SALUS_AUDIT_LOG` whenever a development run must not reveal without a record. **Exception: the native REPL** (`salus repl --engine native`) ignores `SALUS_AUDIT_REQUIRED=1`. Without `SALUS_AUDIT_LOG` it returns the value and prints only `audit:<masked>` to stderr. With `SALUS_AUDIT_LOG` set it records an `audit` event with the detail `<masked>` instead of a `phi_reveal` event with the reason; if the log cannot be opened or its chain does not verify, it does not return the value. Issue #656 tracks this difference.
  - **Scope authorized by a decision audit**: a single decision authorizes only the linkage described in that record (job and job revision, target patient, order and order revision) and the subsequent archival/registration. Retries reuse the same decision; if the order or other content changes, a new decision and new decision audit are required. External effects (archival, FHIR registration) record a start audit upon initiation and a result audit (success, failure, uncertain) pointing to the decision upon completion. Outcomes whose reflection is unknown are recorded as uncertain rather than failure. These audits are written in the same transaction as the state transition and sent after commit so they are not lost; because delivery is asynchronous, absence of a record in the remote audit store does not by itself prove non-execution. During an audit outage, they route to the pending audit log. The imaging gateway contract is specified in [05](05-network-hl7.md) 5.8 [CL-28].
  - **Ingestion is an exception.** Refusing to receive images can cause modalities to give up retransmission or delete originals, losing clinical images ([09](09-conservative-review.md) E1). Therefore, while auditing is unavailable, received images are preserved in quarantine storage rather than sent to the primary archive or FHIR. Their audit entries go to a separate durable local pending audit log and are merged and re-matched once auditing recovers. In the imaging gateway, the audit outbox routes entries to this log ([05](05-network-hl7.md) 5.8). Because HL7 senders retain and retransmit messages, HL7 responds with a transient error (AR).
  - Essential human actions during an audit outage are performed only through the emergency action path backed by the same pending audit log ([05](05-network-hl7.md) 5.7).
  - Display APIs take `Phi<T>` and a display policy rather than plaintext, so `reveal` occurs inside the display boundary. Audit granularity matches what that boundary can observe: in v1's operator boundary API it is "delivering patient details to an authenticated user session," and in the long-term roadmap GUI where Salus renders the screen it is "the user viewing this patient on screen." Passing already-revealed plaintext to a display API triggers a lint warning ([08](08-roadmap.md) 8.14).
- **Static taint propagation**: values derived via `map` and similar operations remain `Phi` [CL-72]. Only three mechanisms can unwrap `Phi`:
  - **De-identification functions**: return a de-identified result type after passing defined checks. Actual re-identifiability and legal classification are evaluated by data and usage context.
  - **Pseudonymization**: yields `Pseudonym<T>`. Pseudonymized data is still personal data and may be logged only under permitted internal institutional policies; exporting records outside the institution requires a legal basis and institutional approval. [Record export policy](04-dual-execution.md#445-record-and-replay)
  - **Aggregation functions**: unwrap `Phi` only when the group has at least the minimum size (k) requested by the caller (`Phi::aggregate_count`, `Phi::aggregate_sum_i32`) [CL-72]. The language enforces a floor of 3 on k, since an aggregate of one or two patients is still personally identifiable: a threshold below 3 returns `None` whatever the slice length. The floor does not prevent re-identification by padding a group with known values, by differencing overlapping groups, or through auxiliary data; the product must assess those risks.
- Newtypes marked `#[phi]` (`PatientId`, `AccessionNo`, etc.) follow the same rules as `Phi`; in the prototype, `PatientId` trims whitespace and provides constant-time non-revealing matching (`.matches(&other)`) and empty checks (`.is_empty()`), while medical stdlib modules (`salus.hl7`, `salus.fhir`, `salus.dicom`, `salus.workflow`, `salus.audit`) default patient identifiers and demographics to `PatientId`/`Phi<str>`.
- `Secret<T>` (implemented in the prototype as a heap-pinned move-only handle `SecretBox` whose payload address never moves when handles transfer ownership; `Tested` with stated scope in [claims.md](../spec/claims.md)) forbids `Copy`, `Clone`, `Arc`, plaintext printing/f-string/logging, `.reveal()`, and `.map()`, compares in constant time (`.ct_eq(&other)` via Monocypher `crypto_verify`), wipes FFI staging key buffers immediately (`salus_secret_cstr_free`), and zeroes backing memory on deterministic drop and panic unwind (`-O3` verified via quarantine hooks). Best-effort POSIX `mlock` (`.try_mlock()`) and OS swap/core-dump suppression when `RLIMIT_MEMLOCK` denies locking, crashes bypassing drop (`SIGKILL`/abort), and external copies remain outside compiler drop guarantees. Serialization or storage must go through an encryption policy (for example, Korean resident registration numbers must be stored encrypted under Article 24-2 of the Personal Information Protection Act). [CL-43]
- In precise mode (long-term roadmap), the interpreter tracks values **dynamically** even after `reveal` (within Salus code only) and warns the moment such a value flows toward a log or file ([04](04-dual-execution.md)). Because v1 default mode lacks this tracking, traces, debuggers, and the REPL mask display by default ([08](08-roadmap.md) 8.6). Compiled binaries omit dynamic tracking and retain only static rules. [CL-46]
- **Crossing into native modules**: passing PHI to a native module (e.g., `med.render`) requires a policy object because dynamic tracking stops at the boundary; for instance, a display-only policy disallows PNG export.
- **Limitations**: PHI types prevent **accidental leaks through explicit data flow**. They do not stop implicit flows through comparison results (`bool`), leaks through `unsafe`/FFI, or malicious exfiltration.

## 3.8 unsafe Isolation and Supply Chain

- `unsafe` unlocks exactly five operations:
  - Dereferencing raw pointers
  - Calling `unsafe` functions (including FFI)
  - Accessing mutable global variables
  - Implementing `unsafe concept`
  - Accessing `union` fields
- Borrow checking is never disabled inside `unsafe`. [CL-42]
- In Class C, `unsafe` is permitted only inside approved HAL (hardware abstraction layer) modules; a blanket ban would make hardware control impossible because accessing motors or sensors requires `unsafe` ([07](07-regulatory.md) 7.2).
- **Preconditions of safe wrappers**: wrappers that expose a safe API over `unsafe` must check preconditions such as size and lifetime at runtime; a prose rationale alone is insufficient ([02](02-syntax.md) 2.13).
- Every `unsafe` block must carry `#[safety("rationale")]`. `salus audit unsafe` generates an inventory of locations, rationales, and review status. [CL-42]
- The P3 package permission design requires explicit permission declarations for `unsafe` and FFI usage and tracks packages holding those permissions across the dependency tree. Currently `.salproj` reads only the entry file, check scope, and requirements list. [Project and package design](02-syntax.md#212-modules-packages-and-visibility) [CL-63]
- Packages are signed and their hashes are pinned in the lock file (`salus.lock`). [CL-63]

## 3.9 Concurrency Safety

- `Send` marks types that may move across threads; `Sync` marks types that may be shared by reference across threads. Passing values that fail either bound is a compile error.
- **Locks wrap their data.** Data inside `Mutex<T>` cannot be accessed without holding the lock—unlike C++, where mutexes and protected data are separate. [CL-44]
- **Interior mutability**: sometimes a value must be mutated through a shared borrow (`&T`), such as a crosshair shared by multiple views. Interior mutability types handle this:
  - `Cell<T>`, `RefCell<T>`: single-threaded only (not `Sync`). `RefCell` enforces borrowing rules at runtime and panics on violation, so `RefCell` is disallowed in Class C.
  - `Mutex<T>`, `RwLock<T>`, atomic types: usable across threads.
  - Aliasing XOR Mutability still holds; interior mutability types simply enforce it dynamically.
- Channels are bounded by default with backpressure, preventing out-of-memory failures from unbounded queues.

## 3.10 Failure Model: From Panic to Safe State

```salus
Supervisor::new(strategy: Strategy::OneForOne)
    .child("hl7-in",   ctx.clone(), hl7_listener, restart: Restart::Permanent { max: 5, within: 60[s] })
    .child("pump-ctl", ctx.clone(), pump_control, restart: Restart::Never)
    .on_child_failure("pump-ctl", |cause| { // Failure of control task routes here to trigger safe-state transition and alarm.
        pump.enter_safe_state(SafeState::StopInfusion);   // Transition to predefined safe state
        alarm.raise(Alarm::SystemFault(cause.code()));
    })
    .run()
    .await
```

- On a recoverable panic, the supervisor is notified and only the panicking task unwinds, running its RAII destructors—following the Erlang/OTP supervision tree concept that influenced Streem. [CL-34]
- Exceeding restart limits escalates to the parent supervisor; the root supervisor performs a process-level fail-safe stop.
- The Class C profile aims to shrink panic paths themselves by forbidding `unwrap`, unproven indexing, and unchecked division ([07](07-regulatory.md)).
- **Limits of supervisors**: stack overflow, out-of-memory, `abort` inside FFI, deadlock, and hardware faults bypass supervisors. The last resort therefore lives **outside the language** (layer [5] in 3.1): a hardware watchdog or separate monitor process, plus independent hardware protection (such as a motor-controller interlock).
- **Safe state via RAII**: hardware handle destructors transition hardware to a safe state (for example, dropping a pump handle stops infusion). Because destructors run on unwind paths, they provide a first line of defense.
- **Notify first, unwind second**: on panic, the supervisor is notified before unwinding begins, so the supervisor can initiate safe-state actions without waiting for destructors to finish. [CL-76] Destructors running during unwind cannot perform blocking waits such as network round-trips ([02](02-syntax.md) 2.5).
- **Double panic**: a second panic during unwinding aborts the process, leaving recovery to the external watchdog (layer [5] in 3.1). [CL-34]
- **Lock poisoning**: a `Mutex` held during unwinding becomes poisoned. Subsequent `lock()` calls return `Err(Poisoned)`, forcing the next caller to handle potentially broken invariants. [CL-44]
- **Therapy tasks never auto-restart** (`Restart::Never`). Automatically restarting a therapy task risks carrying over stale therapy state; restart requires human verification.

### Summary: PHI Isolation & Ownership Lifecycle

![PHI Information Flow & Ownership Destruction Lifecycle](images/diagrams/phi-ownership-flow.svg)

| Protection Target | Compile-Time Rule | Runtime / Unwind Guarantee |
|---|---|---|
| `Phi<T>` & `PatientId` | Blocks `println`, `log::info`, `f"..."`, and `med.alert` with `E_PHI`; derived transforms keep `Phi<U>` | `.pseudonym()` emits one-way token; `.reveal(Purpose)` records mandatory audit entry [CL-10] |
| `Secret<T>` | Non-copyable, non-cloneable, move-only heap-pinned handle; cannot be placed inside `Arc` or plaintext sinks | Zeroes backing memory on deterministic drop/unwind (`crypto_wipe` barrier) and wipes crypto FFI staging buffers immediately |
| Task Panic & Hardware Handle | Supervisor notification registered before child failure | Notify supervisor first [CL-76], transition pump/hardware to safe state in `~T()`, external watchdog covers [5] |

---
> **Language**: **English** | [한국어](03-safety.ko.md)
