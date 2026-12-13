# HL7 v2-Style Emergency Room Message Parsing and Concurrent Routing (`hl7_triage`)

> **Language**: **English** | [한국어](README.ko.md)

A multi-module Salus example project that parses emergency room ADT/ORU messages (`MSH|...`), generates ACK responses (`AA`/`AE`), and routes messages according to acuity priority (`High`/`Normal`/`Low`) using parallel CPU jobs and virtual-clock deadlines (`task::timeout_at`).

## Salus Features Covered

- **Pipe-delimited text parsing**: Extracts HL7 v2-style segment fields using `text::field`, `text::field_count`, and `text::byte_len`, rejecting missing required fields with `Result<Envelope, ParseError>`.
- **PHI protection and audit logging**: Isolates patient identifiers with `Phi::new(...)` and records only control IDs and ACK codes to the audit stream (`trace::audit`).
- **Structured concurrency and parallel CPU jobs**: Submits prioritized work inside `task::scope` via `s.spawn_parallel(..., task::Priority::High/Normal/Low)` and collects results in submission order with `s.join_next().await`.
- **Bounded channels, virtual clock, and atomics**: Verifies cleanup guarantees on deadline cancellation using `channel::bounded`, `time::sleep_until`, `task::timeout_at`, `AtomicI32`, and an RAII destructor (`~DispatchGuard`).
- **Time units and `Duration`**: Expresses the ACK SLA budget (250 ms) as a `Duration` (`i64[ns]`) to prevent unit mismatches.

## File Structure

- `hl7_triage.salproj`: Project configuration file
- `hl7_triage.requirements.txt`: 4 requirement IDs
- `hl7/parser.sal`: `Envelope` struct, `ParseError` enum, HL7-style message parsing, and ACK string generation
- `hl7/triage.sal`: Event-type priority classification, acuity weight calculation (parallel CPU job kernel), and SLA budget checks (`Duration`)
- `hl7/router.sal`: Concurrent router built on `task::scope`, `spawn_parallel`, `channel::bounded`, `timeout_at`, and `AtomicI32`
- `main.sal`: Async entry point and 4 sync/async `#[test]` cases for cross-engine verification

## Running and Verification

```sh
salus=compiler/prototype/build/salus
"$salus" run examples/hl7_triage/main.sal
"$salus" run --engine mir examples/hl7_triage/main.sal
"$salus" verify examples/hl7_triage/hl7_triage.salproj
```
