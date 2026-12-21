# HL7 v2 MLLP Loopback TCP Client/Server Bridge (`mllp_bridge`)

> **Language**: **English** | [한국어](README.ko.md)

A Salus example project structured as a **client/server network service** using real loopback TCP sockets (`tcp::listen_loopback_plaintext`, `tcp::accept`, `tcp::connect_loopback_plaintext`) and linearly owned `Bytes` buffers.

## Project Structure

- **Type**: Multi-entry-point (server + client) loopback TCP network service
- **Protocol**: HL7 v2 MLLP (`0x0B` start + HL7 payload + `0x1C 0x0D` end)
- **Validation**: Framing smuggling prevention, MSH message type allowlist (`ADT^A01`, `ORM^O01`, `ORU^R01`), and `MSA|AA`/`MSA|AE` ACK responses

## Files

- `mllp_bridge.salproj` — Project definition and requirement linkage
- `mllp_bridge.requirements.txt` — Requirement list (`REQ-MLLP-001`–`003`)
- `mllp/frame.sal` — MLLP encoder/decoder and interior framing-byte smuggling prevention
- `mllp/ack.sal` — HL7 MSH validation and `MSA|AA`/`MSA|AE` response generation
- `mllp/transport.sal` — TCP stream MLLP send/receive and port parser
- `server.sal` — Bounded multi-connection loopback TCP MLLP daemon (`[max_conns]`) wired to `salus.framing::FrameBuf` streaming reassembly and `salus.hl7`/`Phi<str>` ACK handling
- `client.sal` — Loopback TCP MLLP client entry point

## Running and Verification

```sh
# 1. Verify the full project (static check + traceability + AST/MIR/native unit tests)
compiler/prototype/build/salus verify examples/mllp_bridge/mllp_bridge.salproj

# 2. Live loopback socket server/client test (Terminal 1: server)
compiler/prototype/build/salus run --engine mir examples/mllp_bridge/server.sal
# Example output: ready 54321

# 3. Send HL7 ORM^O01 message from client to the port above (Terminal 2)
printf '54321\nMSH|^~\\&|HIS|HOSP|RIS|RAD|20261210|ORM^O01|MSG1001\n' \
  | compiler/prototype/build/salus run --engine mir examples/mllp_bridge/client.sal
# Output: ack-ok MSA|AA|MSG1001|ACCEPTED:ORM^O01
```
