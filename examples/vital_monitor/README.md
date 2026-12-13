# Vital Signs Early Warning Monitor (`vital_monitor`)

> **Language**: **English** | [한국어](README.ko.md)

A multi-module Salus example project that validates ward and ICU patient vital signs and computes a NEWS2 (National Early Warning Score 2)-style early warning score and response tier.

## Salus Features Covered

- **Range Types**: Encodes device-measurable bounds in types (`HeartRate = u16 in 0..=350`, `SpO2 = f32[%] in 0.0..=100.0`, `SystolicBp = u16 in 0..=300`) and rejects out-of-range inputs as `Result::Err`.
- **Unit Quantities & Temperature Distinction**: Separates absolute temperature (`f64[Cel]`) from temperature delta (`f64[K]`), converts explicitly to Fahrenheit (`as f64[[degF]]`), and uses `f64[mm[Hg]]` for blood pressure.
- **Medical Coding Systems**: Validates the syntax and check digits of LOINC (`loinc!`), SNOMED CT (`snomed!`), and KCD-9 (`kcd!`) literals at compile time.
- **Protected Values (PHI) & Audit Logging**: Wraps patient identifiers in `Phi::new(...)` to prevent plaintext output and log leakage at compile time (`E_PHI`), recording only de-identified event codes via `trace::audit`.
- **Ownership & Destructors (RAII)**: Guarantees session-termination audit logging via the `MonitorSession` destructor (`~MonitorSession()`).
- **Requirement Traceability & Risk Controls**: Cross-checks `#[req]`, `#[risk_control]`, `#[verifies]`, and `vital_monitor.requirements.txt` with `salus verify`.

## Files

- `vital_monitor.salproj`: Project entry point, inspection scope, and requirements file definition
- `vital_monitor.requirements.txt`: 5 traced requirement IDs
- `vitals/types.sal`: Range types, medical code constants, alert tier enum, and error types
- `vitals/news2.sal`: Per-vital scoring, temperature delta (`f64[K]`), and `pre`/`post` contracts
- `vitals/alert.sal`: Alert tier classification, PHI-free audit logging, and `MonitorSession` RAII guard
- `main.sal`: Example execution flow and 5 `#[test]` cases for 3-engine comparison

## Running and Verification

```sh
salus=compiler/prototype/build/salus
"$salus" run examples/vital_monitor/main.sal
"$salus" run --engine mir examples/vital_monitor/main.sal
"$salus" verify examples/vital_monitor/vital_monitor.salproj
```
