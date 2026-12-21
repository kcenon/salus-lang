# Smart Infusion Pump State Machine and Medication Dosing Guardrails (`infusion_pump`)

> **Language**: **English** | [한국어](README.ko.md)

A multi-module example project that applies Salus compound UCUM physical units (`kg`, `mg`, `mL`, `h`, `mg/mL`, `mL/h`, `mg/h`, `mg/kg`) to weight-based medication dosing calculations, enforces Dose Error Reduction System (DERS) soft/hard limit guardrails, and blocks illegal state transitions using an exhaustive `match` state machine.

## Salus Language Features Demonstrated

- **Compound UCUM dimensional arithmetic (`f64[kg]`, `f64[mg/kg]`, `f64[mg/mL]`, `f64[mL/h]`, `f64[mg/h]`, `f64[h]`)**: Verifies at compile time that weight × dose-per-weight yields total dose (`mg`), total dose ÷ concentration (`mg/mL`) yields infusion volume (`mL`), and infusion volume ÷ duration (`h`) yields flow rate (`mL/h`).
- **DERS dosing guardrails (`GuardVerdict`)**: Evaluates drug-library Soft Limits (warning, allowed to proceed) and Hard Limits (blocks infusion start unconditionally).
- **Explicit state machine (`PumpState`, `PumpCommand`, `Result<PumpState, TransitionError>`)**: Implements the `Idle → Primed → Infusing ↔ Paused / Alarmed → Stopped` transition table with exhaustive `match`, rejecting illegal transitions—such as starting infusion without priming or resuming during an alarm—as error values.
- **RAII safety clamp (`~ValveClamp`) & audit stream (`trace::audit`)**: Deterministically closes the valve clamp when an infusion session ends and logs all state transitions and hard-limit blocks to the audit stream.

## File Structure

| File | Role |
| --- | --- |
| `infusion_pump.salproj` | Defines the project entry point, check directories, and requirement list |
| `infusion_pump.requirements.txt` | 4 requirement IDs (`REQ-PUMP-DOSE`, `REQ-PUMP-GUARD`, `REQ-PUMP-STATE`, `REQ-PUMP-AUDIT`) |
| `pump/dosing.sal` | Compound UCUM dose/flow-rate calculations and DERS soft/hard limit classification |
| `pump/state.sal` | 6-state pump state machine transition table and illegal transition error enum |
| `pump/controller.sal` | Guardrail-integrated infusion start control, RAII `ValveClamp`, and `trace::audit` logging |
| `main.sal` | Normal infusion, soft-warning, hard-block, and illegal-transition scenarios plus `#[verifies]` unit tests |

## Running and Verification

```sh
# 1. Run the program (AST / MIR / LLVM native)
compiler/prototype/build/salus run examples/infusion_pump/main.sal
compiler/prototype/build/salus run --engine mir examples/infusion_pump/main.sal

# 2. Cross-check unit tests across all three engines
compiler/prototype/build/salus test --engines=both examples/infusion_pump

# 3. Verify project structure and requirement traceability
compiler/prototype/build/salus verify examples/infusion_pump/infusion_pump.salproj
```
