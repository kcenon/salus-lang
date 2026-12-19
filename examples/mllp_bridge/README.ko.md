# HL7 v2 MLLP 루프백 TCP 클라이언트/서버 브리지 (`mllp_bridge`)

> **언어**: [English](README.md) | **한국어**

실제 루프백 TCP 소켓(`tcp::listen_loopback_plaintext`, `tcp::accept`, `tcp::connect_loopback_plaintext`)과 선형 소유 `Bytes` 버퍼를 사용해 **클라이언트/서버 네트워크 서비스** 형태로 구성한 Salus 예제 프로젝트입니다.

## 프로젝트 형태

- **형태**: 다중 진입점(서버 + 클라이언트) 루프백 TCP 네트워크 서비스
- **프로토콜**: HL7 v2 MLLP (`0x0B` 시작 + HL7 페이로드 + `0x1C 0x0D` 종료)
- **검증**: framing smuggling 차단, MSH 메시지 유형 화이트리스트(`ADT^A01`, `ORM^O01`, `ORU^R01`), `MSA|AA`/`MSA|AE` ACK 응답

## 구성 파일

- `mllp_bridge.salproj` — 프로젝트 정의 및 요구사항 연결
- `mllp_bridge.requirements.txt` — 요구사항 목록 (`REQ-MLLP-001`~`003`)
- `mllp/frame.sal` — MLLP 인코더/디코더 및 내부 경계 바이트 smuggling 차단
- `mllp/ack.sal` — HL7 MSH 검증 및 `MSA|AA`/`MSA|AE` 응답 생성
- `mllp/transport.sal` — TCP 스트림 MLLP 송수신 및 포트 파서
- `server.sal` — `salus.framing::FrameBuf` 스트리밍 재조립 및 `salus.hl7`/`Phi<str>` ACK 처리 기반 유한 다중 연결 루프백 TCP MLLP 서버 (`[max_conns]`)
- `client.sal` — 루프백 TCP MLLP 클라이언트 진입점

## 실행 및 검증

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
