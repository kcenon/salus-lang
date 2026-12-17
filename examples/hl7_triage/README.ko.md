# HL7 v2 스타일 응급실 메시지 파싱 및 병행 라우팅 (`hl7_triage`)

> **언어**: [English](README.md) | **한국어**

응급실 ADT/ORU 메시지(`MSH|...`)를 파싱해 ACK(`AA`/`AE`)를 생성하고, 중증도 우선순위(`High`/`Normal`/`Low`)에 따라 병렬 CPU job과 가상 시계 기한(`task::timeout_at`)을 활용해 라우팅하는 다중 모듈 Salus 예제 프로젝트입니다.

## 다루는 Salus 기능

- **파이프 구분 텍스트 파싱**: `text::field`, `text::field_count`, `text::byte_len`으로 HL7 v2 스타일 세그먼트 필드를 추출하고, 필수 필드가 누락된 경우 `Result<Envelope, ParseError>`로 거부합니다.
- **PHI 보호와 감사 기록**: 환자 식별자는 PHI 보호 값(`Phi::new(...)`)으로 격리하고, 감사 스트림(`trace::audit`)에는 제어 ID와 ACK 코드만 기록합니다.
- **구조적 동시성과 병렬 CPU job**: `task::scope` 안에서 `s.spawn_parallel(..., task::Priority::High/Normal/Low)`로 우선순위별 작업을 제출하고 `s.join_next().await`로 제출 순서대로 결과를 회수합니다.
- **고정 크기(bounded) 채널·가상 시계·원자 변수**: `channel::bounded`, `time::sleep_until`, `task::timeout_at`, `AtomicI32`, RAII 소멸자(`~DispatchGuard`)로 기한 초과로 인한 취소 시에도 리소스 정리가 보장되는지 검증합니다.
- **시간 단위와 `Duration`**: ACK SLA 예산(250 ms)을 `Duration`(`i64[ns]`)으로 표현해 단위 혼용을 방지합니다.

## 파일 구성

- `hl7_triage.salproj`: 프로젝트 설정 파일
- `hl7_triage.requirements.txt`: 요구사항 ID 4건
- `hl7/parser.sal`: `Envelope` 구조체, `ParseError` 열거형, HL7 스타일 메시지 파싱 및 ACK 문자열 생성
- `hl7/triage.sal`: 이벤트 유형별 우선순위 분류, 중증도 가중치 계산(병렬 CPU job 커널), SLA 예산 검사(`Duration`)
- `hl7/router.sal`: `task::scope`·`spawn_parallel`·`channel::bounded`·`timeout_at`·`AtomicI32` 기반 병행 라우터
- `main.sal`: 비동기 진입점과 3개 실행 엔진 대조용 동기·비동기 `#[test]` 4건

## 실행과 검증

```sh
salus=compiler/prototype/build/salus
"$salus" run examples/hl7_triage/main.sal
"$salus" run --engine mir examples/hl7_triage/main.sal
"$salus" verify examples/hl7_triage/hl7_triage.salproj
```
