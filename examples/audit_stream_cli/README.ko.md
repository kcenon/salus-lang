# 표준 입력 감사 스트림 필터·집계 CLI (`audit_stream_cli`)

> **언어**: [English](README.md) | **한국어**

유닉스 파이프(`stdin` → `stdout`) 형태로 동작하는 **대화형 스트림 처리 CLI 도구** 예제 프로젝트입니다.
`io::read_line()`, `--input FILE`, 암호화된 실행 기록(`--record --embed-input`)과 결정적 재생(`salus replay`), 그리고 단독 네이티브 바이너리 빌드(`salus build`) 워크플로를 모두 지원합니다.

## 프로젝트 형태

- **형태**: 표준 입력/표준 출력 스트림 처리 CLI 도구
- **입력 형식**: `KIND|SEVERITY|DEVICE|DETAIL` (`END` 줄 또는 EOF에서 종료)
  - `ALARM`: `CRIT`(ESCALATE), `WARN`(WARN), `INFO`(ARCHIVE)
  - `ACCESS`: `DENY`(ESCALATE), `INFO`(ARCHIVE)
  - `DOSE`: `OVERRUN`(ESCALATE), `WARN`(WARN), `OK`(ARCHIVE)

## 구성 파일

- `audit_stream_cli.salproj` — 프로젝트 정의 및 요구사항 연결
- `audit_stream_cli.requirements.txt` — 요구사항 목록 (`REQ-AUD-001`~`003`)
- `stream/parser.sal` — 개행 제거, 4필드 파싱, 장치 ID 문자 집합 검증
- `stream/rules.sal` — 심각도 기반 조치(`Escalate`/`Warn`/`Archive`/`Reject`) 분류
- `stream/stats.sal` — 이벤트별 카운터 누적 및 한 줄 요약 포맷
- `main.sal` — `io::read_line()` 스트림 루프 진입점 및 3개 단위 테스트

## 실행 및 검증

```sh
# 1. 표준 입력 파이프로 실행
printf 'ALARM|CRIT|VENT-02|apnea-15s\nACCESS|INFO|PUMP-01|ok\nBADLINE\nEND\n' \
  | compiler/prototype/build/salus run examples/audit_stream_cli/main.sal

# 2. 실행 기록(--record --embed-input) 후 결정적 재생(replay)
printf 'ALARM|CRIT|VENT-02|apnea-15s\nEND\n' > /tmp/audit_in.txt
compiler/prototype/build/salus run --record /tmp/audit.salrec --embed-input --input /tmp/audit_in.txt examples/audit_stream_cli/main.sal
compiler/prototype/build/salus replay /tmp/audit.salrec --source examples/audit_stream_cli/audit_stream_cli.salproj

# 3. 단독 네이티브 CLI 바이너리 빌드
compiler/prototype/build/salus build -o /tmp/audit_stream_cli examples/audit_stream_cli/audit_stream_cli.salproj
/tmp/audit_stream_cli --input /tmp/audit_in.txt

# 4. 전체 프로젝트 검증
compiler/prototype/build/salus verify examples/audit_stream_cli/audit_stream_cli.salproj
```
