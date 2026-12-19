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
# 1. 프로젝트 전체 검증 (정적 검사 + 요구사항 추적 + AST/MIR/네이티브 단위 테스트)
compiler/prototype/build/salus verify examples/mllp_bridge/mllp_bridge.salproj

# 2. 실소켓 루프백 서버/클라이언트 연동 테스트 (터미널 1: 서버)
compiler/prototype/build/salus run --engine mir examples/mllp_bridge/server.sal
# 출력 예: ready 54321

# 3. 클라이언트에서 위 포트 번호로 HL7 ORM^O01 메시지 전송 (터미널 2)
printf '54321\nMSH|^~\\&|HIS|HOSP|RIS|RAD|20261210|ORM^O01|MSG1001\n' \
  | compiler/prototype/build/salus run --engine mir examples/mllp_bridge/client.sal
# 출력: ack-ok MSA|AA|MSG1001|ACCEPTED:ORM^O01
```
