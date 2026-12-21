# Embedded Freestanding PID Temperature Control Kernel (`embedded_pid`)

> **Language**: **English** | [한국어](README.ko.md)

A Salus example project demonstrating **freestanding LLVM IR** linked independently without the `libsalus_rt.a` runtime archive.
It implements a closed-loop PID temperature controller and emergency over-temperature cutoff logic for neonatal incubators and blood warmers using pure scalar operations.

## Project Form

- **Form**: Freestanding embedded control kernel (`salus emit-llvm --no-salus-runtime`) + multi-module PID verification suite
- **Highlights**: `standalone_cutoff.sal` uses zero `io::println`, `trace::audit`, tasks, or runtime panics so it links directly via `emit-llvm --no-salus-runtime` without `libsalus_rt.a`, while `main.sal` verifies the 4-tick PID loop and prints `pid-cycle ticks=4 overtemp-cutoff=true recovery=true status=0`.

## Project Files

- `embedded_pid.salproj` — Project entry point, check scope, and requirements list
- `embedded_pid.requirements.txt` — Tracked requirements (`REQ-PID-001`–`003`)
- `pid/gains.sal` — Incubator/blood-warmer PID gains and over-temperature cutoff thresholds
- `pid/clamp.sal` — Duty-cycle saturation, anti-windup integral clamping, and emergency over-temperature cutoff
- `pid/step.sal` — Discrete-time single-step PID state transition function
- `main.sal` — Multi-module 4-tick closed-loop simulation entry point (prints `pid-cycle ... status=0`) and 4 unit tests
- `standalone_cutoff.sal` — Freestanding (`--no-salus-runtime`) triple-thermistor over-temperature cutoff watchdog kernel linked without `libsalus_rt.a`

## Run and Verify

```sh
# 1. Verify the full project (static check + traceability + AST/MIR/native test parity)
compiler/prototype/build/salus verify examples/embedded_pid/embedded_pid.salproj

# 2. Emit standalone runtime-free LLVM IR and link directly without libsalus_rt.a
compiler/prototype/build/salus emit-llvm --no-salus-runtime examples/embedded_pid/standalone_cutoff.sal > /tmp/cutoff.ll
clang++ -Wno-override-module /tmp/cutoff.ll -o /tmp/cutoff && /tmp/cutoff

# 3. Verify execution across all three engines
compiler/prototype/build/salus run examples/embedded_pid/main.sal
compiler/prototype/build/salus run --engine mir examples/embedded_pid/main.sal
compiler/prototype/build/salus run examples/embedded_pid/standalone_cutoff.sal
```
