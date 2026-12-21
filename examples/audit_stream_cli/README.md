# Stdin Audit Stream Filter & Aggregator CLI (`audit_stream_cli`)

> **Language**: **English** | [한국어](README.ko.md)

An example project demonstrating an **interactive stream-processing CLI tool** that operates as a Unix pipeline (`stdin` → `stdout`).
It supports `io::read_line()`, `--input FILE`, cryptographic execution recording (`--record --embed-input`) with deterministic replay (`salus replay`), and standalone native binary compilation (`salus build`).

## Project Form

- **Form**: Stdin/stdout stream-processing CLI tool
- **Input format**: `KIND|SEVERITY|DEVICE|DETAIL` (terminates on an `END` line or EOF)
  - `ALARM`: `CRIT` (ESCALATE), `WARN` (WARN), `INFO` (ARCHIVE)
  - `ACCESS`: `DENY` (ESCALATE), `INFO` (ARCHIVE)
  - `DOSE`: `OVERRUN` (ESCALATE), `WARN` (WARN), `OK` (ARCHIVE)

## Project Files

- `audit_stream_cli.salproj` — Project definition and requirements linkage
- `audit_stream_cli.requirements.txt` — Requirements list (`REQ-AUD-001`–`003`)
- `stream/parser.sal` — Newline stripping, 4-field parsing, and device ID character-set validation
- `stream/rules.sal` — Severity-based action classification (`Escalate`/`Warn`/`Archive`/`Reject`)
- `stream/stats.sal` — Per-event counter accumulation and single-line summary formatting
- `main.sal` — `io::read_line()` stream loop entry point and 3 unit tests

## Run and Verify

```sh
# 1. Run via stdin pipe
printf 'ALARM|CRIT|VENT-02|apnea-15s\nACCESS|INFO|PUMP-01|ok\nBADLINE\nEND\n' \
  | compiler/prototype/build/salus run examples/audit_stream_cli/main.sal

# 2. Record execution (--record --embed-input) and replay deterministically
printf 'ALARM|CRIT|VENT-02|apnea-15s\nEND\n' > /tmp/audit_in.txt
compiler/prototype/build/salus run --record /tmp/audit.salrec --embed-input --input /tmp/audit_in.txt examples/audit_stream_cli/main.sal
compiler/prototype/build/salus replay /tmp/audit.salrec --source examples/audit_stream_cli/audit_stream_cli.salproj

# 3. Build standalone native CLI binary
compiler/prototype/build/salus build -o /tmp/audit_stream_cli examples/audit_stream_cli/audit_stream_cli.salproj
/tmp/audit_stream_cli < /tmp/audit_in.txt

# 4. Verify the full project
compiler/prototype/build/salus verify examples/audit_stream_cli/audit_stream_cli.salproj
```
