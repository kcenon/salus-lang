# 병렬 CPU 워커 풀 생체신호 배치 엔진 (`signal_batch`)

> **언어**: [English](README.md) | **한국어**

협력 비동기 태스크(`s.spawn`)와 **우선순위 기반 병렬 CPU job 워커 풀**(`s.spawn_parallel` + `task::Priority::High|Normal|Low`)을 결합하고, **결정적 스케줄 탐색**(`--explore-schedules`)까지 검증할 수 있는 배치 처리 엔진 예제 프로젝트입니다.

## 프로젝트 형태

- **형태**: 병렬 CPU 워커 풀 + 결정적 스케줄 탐색 배치 엔진
- **특징**:
  - `s.spawn_parallel(..., task::Priority::High|Normal|Low)`로 실행 우선순위를 지정하면서도, `s.join_next().await`로 항상 제출 순서대로 결과를 회수해 결정성을 유지합니다.
  - `salus build`로 만든 네이티브 바이너리에서 `--job-workers auto` / `--job-workers 2` 옵션을 바꾸어도 동일한 출력을 보장합니다.
  - `salus run --explore-schedules`로 가능한 태스크 인터리빙 전체를 모델 체킹할 수 있습니다.

## 구성 파일

- `signal_batch.salproj` — 프로젝트 정의 및 요구사항 연결
- `signal_batch.requirements.txt` — 요구사항 목록 (`REQ-SIG-001`~`003`)
- `dsp/window.sal` — 순수 CPU 4-샘플 피크-투-피크 진폭 및 총변동량 계산
- `dsp/detector.sal` — 기준선 보정 후 정상/주의/위험 등급 판정
- `dsp/summary.sal` — 다중 채널 배치 요약 포맷
- `main.sal` — 비동기 기준선 보정 태스크 + 3단계 우선순위 병렬 CPU job 실행 진입점 및 3개 단위 테스트

## 실행 및 검증

```sh
# 1. 프로젝트 전체 검증 (정적 검사 + 요구사항 추적 + AST/MIR/네이티브 테스트 대조)
compiler/prototype/build/salus verify examples/signal_batch/signal_batch.salproj

# 2. 태스크 스케줄 추적 실행
compiler/prototype/build/salus run --trace-tasks examples/signal_batch/main.sal

# 3. 결정적 스케줄 탐색 (모든 인터리빙에서 동일 결과 확인)
compiler/prototype/build/salus run --explore-schedules examples/signal_batch/main.sal

# 4. 네이티브 멀티코어 워커 풀 빌드 및 실행
compiler/prototype/build/salus build -o /tmp/signal_batch examples/signal_batch/signal_batch.salproj
/tmp/signal_batch --job-workers auto
```
