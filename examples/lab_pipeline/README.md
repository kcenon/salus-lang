# Clinical Laboratory Specimen Analysis Pipeline (`lab_pipeline`)

> **Language**: **English** | [한국어](README.ko.md)

A multi-module Salus example project that calculates reagent dilution concentrations for a specimen batch, filters outliers from a measurement collection (`Vec<i32>`), and produces a quality summary using the pipe operator (`|>`) and optional values (`T?`).

## Salus Features Covered

- **Single-type-parameter generic structs**: Wraps assay results and batch numbers in `Tagged<T>` and reads them through receiver methods.
- **Dynamic collections `Vec<T>` and closures**: Uses `Vec::<i32>::new()`, `push`, `len`, indexing `v[i]`, shared iteration `for x in &v`, predicate filtering `retain(|x| ...)`, and element removal `remove(i)`.
- **Pipe operator (`|>`) and default/named arguments**: Chains numeric calibration steps clearly as `raw |> adjust_offset(offset: 2) |> scale_value(factor: 2)`.
- **`constexpr fn` and module `const`**: Computes reference thresholds as compile-time constants.
- **Struct update syntax and method receivers**: Demonstrates `Specimen { urgent: true, ..base }` alongside `&self`, `&mut self`, and ownership-consuming `self` methods.
- **Tuples and optional values (`T?`)**: Uses `(i32, i32)` tuple returns and destructuring, `Option<i32>` (`i32?`), `??`, and `?.` chaining.
- **Mass and volume unit quantities**: Computes with `f64[mg]`, `f64[g]`, `mcg` (`ug` alias), `f64[mL]`, `f64[L]`, and derived concentration units `f64[mg/mL]` via explicit conversions (`as`).

## File Structure

- `lab_pipeline.salproj`: Project configuration file
- `lab_pipeline.requirements.txt`: 4 requirement traceability IDs
- `lab/sample.sal`: `Specimen` struct (associated functions and `&self`/`&mut self`/`self` methods), `Tagged<T>` generic struct, and dilution concentration calculations
- `lab/analyzer.sal`: `constexpr fn`, pipe-based calibration functions, `Vec<i32>` quality filters (`retain`/`remove`), and tuple aggregation
- `lab/report.sal`: Batch summary report generation using optional values (`T?`, `??`, `?.`)
- `main.sal`: Execution entry point and 4 `#[test]` cases for cross-engine verification

## Running and Verification

```sh
salus=compiler/prototype/build/salus
"$salus" run examples/lab_pipeline/main.sal
"$salus" run --engine mir examples/lab_pipeline/main.sal
"$salus" verify examples/lab_pipeline/lab_pipeline.salproj
```
