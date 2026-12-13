# Parallel CPU Worker-Pool Biosignal Batch Engine (`signal_batch`)

> **Language**: **English** | [한국어](README.ko.md)

A batch-processing engine example project that combines cooperative async tasks (`s.spawn`) with a **priority-based parallel CPU job worker pool (`s.spawn_parallel` + `task::Priority::High|Normal|Low`)** and supports **deterministic schedule exploration (`--explore-schedules`)**.

## Project Structure

- **Type**: Parallel CPU worker pool + deterministic schedule-exploration batch engine
- **Highlights**:
  - Assigns execution priorities via `s.spawn_parallel(..., task::Priority::High|Normal|Low)` while always collecting results in submission order via `s.join_next().await` to preserve determinism.
  - Guarantees identical output for native binaries built with `salus build` regardless of `--job-workers auto` or `--job-workers 2`.
  - Supports model-checking all possible task interleavings with `salus run --explore-schedules`.

## Files

- `signal_batch.salproj` — Project definition and requirement linkage
- `signal_batch.requirements.txt` — Requirement list (`REQ-SIG-001`–`003`)
- `dsp/window.sal` — Pure-CPU 4-sample peak-to-peak amplitude and total variation calculation
- `dsp/detector.sal` — Normal/caution/critical classification after baseline correction
- `dsp/summary.sal` — Multi-channel batch summary formatting
- `main.sal` — Entry point combining an async baseline-correction task with 3-tier priority parallel jobs, plus 3 unit tests

## Running and Verification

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
