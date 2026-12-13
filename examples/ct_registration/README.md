# CT/MRI 3D Coordinate Registration & Slice Geometry Verifier (`ct_registration`)

> **Language**: **English** | [한국어](README.ko.md)

A multi-module Salus example project that verifies registration error between DICOM (LPS) image coordinates and neurosurgery/viewer (RAS) coordinates, and checks slice thickness, spacing, and scan coverage with unit safety.

## Salus Features Covered

- **Coordinate-space type safety (`Lps` / `Ras`)**: Keeps `Point3::<Lps>::new(...)` and `Point3::<Ras>::new(...)` as distinct types and measures distance only after an explicit transform via `Affine::<Ras, Lps>::flip_xy() * ras`. Omitting the transform raises `E_SPACE` at compile time.
- **Physical length units (`mm`, `cm`, `m`)**: Represents slice thickness and scan coverage as `f64[mm]` and `f64[cm]`, converting explicitly with `as f64[cm]`.
- **Custom error types and `?` propagation**: Declares a `GeometryError` enum and propagates `Result<f64[mm], GeometryError>` with `?`.
- **`loop` with valued `break`**: Searches a landmark error array using a `loop` expression to find the first point exceeding the tolerance.
- **Contracts (`pre`/`post`) and requirements traceability**: Verifies `#[req]`, `#[risk_control]`, and `#[verifies]` across all three execution engines via `salus verify`.

## File Layout

- `ct_registration.salproj`: Project entry point, check scope, and requirements file
- `ct_registration.requirements.txt`: 4 requirement IDs
- `geo/space.sal`: RAS→LPS transformation and 3D registration error (`f64[mm]`) calculation
- `geo/slice.sal`: `GeometryError` enum, slice span (`mm`→`cm`) calculation, and `?` error propagation
- `geo/qc.sal`: `QcVerdict` enum, `loop`-based first out-of-tolerance landmark search, and exhaustive `match` formatter
- `main.sal`: Entry point and 4 `#[test]` cases compared across all three execution engines

## Run and Verify

```sh
salus=compiler/prototype/build/salus
"$salus" run examples/ct_registration/main.sal
"$salus" run --engine mir examples/ct_registration/main.sal
"$salus" verify examples/ct_registration/ct_registration.salproj
```
