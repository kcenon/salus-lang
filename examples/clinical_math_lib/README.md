# Clinical Pharmacokinetics & Biomarker Library Package (`clinical_math_lib`)

> **Language**: **English** | [한국어](README.ko.md)

An example project demonstrating reusable **library-only modules (`--library`)** without `main()` alongside a **native interactive REPL (`salus repl --engine native`)** workflow using compile-time checked **UCUM physical units** (`cm`, `kg`, `m2`, `mL/min`, `mg`, `h`, `mg/h`).

## Project Form

- **Form**: Library package + native REPL workflow
- **Highlights**:
  - Each `pk/*.sal` module is independently checked without `main()` via `salus check --library`.
  - Uses explicit UCUM unit types (`f64[cm]`, `f64[kg]`, `f64[m2]`, `f64[mL/min]`, `f64[mg]`, `f64[h]`, `f64[mg/h]`) to enforce dimensional safety at compile time.
  - Because the module graph is pure scalar/unit code, it can be compiled and invoked immediately on macOS/Linux with `salus repl --engine native`, and function bodies can be hot-reloaded after edits via `:reload`.
  - All public functions carry `pre(...)` / `post(r: ...)` contracts and IEC 62304 traceability tags.

## Project Files

- `clinical_math_lib.salproj` — Project definition and requirements linkage
- `clinical_math_lib.requirements.txt` — Requirements list (`REQ-PK-001`–`003`)
- `pk/bsa.sal` — Newton's method square root, Mosteller body surface area (`mosteller_bsa`), and Devine ideal body weight (`devine_ibw`)
- `pk/clearance.sal` — Cockcroft-Gault creatinine clearance (`cockcroft_gault`) and renal function tier classification (`renal_tier`)
- `pk/dosing.sal` — Vancomycin loading dose cap (`3000 mg`) and renal-tier maintenance infusion rate (`mg/h`)
- `demo.sal` — REPL/verification entry point and 3 unit tests

## Run and Verify

```sh
# 1. Standalone static check of library modules
compiler/prototype/build/salus check --library --project examples/clinical_math_lib/clinical_math_lib.salproj examples/clinical_math_lib/pk/bsa.sal
compiler/prototype/build/salus check --library --project examples/clinical_math_lib/clinical_math_lib.salproj examples/clinical_math_lib/pk/clearance.sal
compiler/prototype/build/salus check --library --project examples/clinical_math_lib/clinical_math_lib.salproj examples/clinical_math_lib/pk/dosing.sal

# 2. Import library modules directly in the REPL for interactive calculation
printf 'mosteller_bsa(160.0[cm], 90.0[kg])\ndevine_ibw(177.8[cm], 0)\n:quit\n' \
  | compiler/prototype/build/salus repl examples/clinical_math_lib/pk/bsa.sal
printf 'cockcroft_gault(68.0, 72.0[kg], 1.0, 0)\nrenal_tier(20.0[mL/min])\n:quit\n' \
  | compiler/prototype/build/salus repl examples/clinical_math_lib/pk/clearance.sal
printf 'dosing::vancomycin_loading(70.0[kg])\nevaluate_patient_tier(50.0, 172.0[cm], 70.0[kg], 0.9, 0)\n:quit\n' \
  | compiler/prototype/build/salus repl --engine native examples/clinical_math_lib/demo.sal

# 3. Verify the full project (traceability + AST/MIR/native test parity)
compiler/prototype/build/salus verify examples/clinical_math_lib/clinical_math_lib.salproj
```
