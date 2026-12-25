# Salus 예제 모음

> **언어**: [English](README.md) | **한국어**

이 디렉터리에는 실행 가능한 단일 파일 예제, 다중 모듈 의료 도메인 `.salproj` 프로젝트, 아키텍처 패턴 예제(archetype), Tier-0 결정론적 TUI 앱, DICOM/FHIR 수용 예제, 그리고 제품 설계 예시가 정리되어 있습니다. 각 계층이 언어 코어·안전 타입·런타임 C ABI와 어떻게 연결되는지는 [시스템 아키텍처 가이드](../docs/architecture.ko.md)를 참고하시기 바랍니다.

저장소 루트에서 프로토타입을 빌드하고 전체 예제를 실행·검증합니다:

```sh
make -C compiler/prototype -j
compiler/prototype/build/salus test --engines=both examples/logic.sal       # 3-엔진 실행 결과 일치 검증
compiler/prototype/build/salus verify examples/vital_monitor/vital_monitor.salproj
python3 -IB tests/prototype/test_examples_e2e.py                             # 실행 가능 예제 85종 빌드·실행·결과 검증
make -C compiler/prototype test                                              # 컴파일러·예제·E2E 통합 검증 타깃
python3 -IB tools/verify.py --full                                           # 저장소 전체 검증(examples 및 examples-e2e 포함)
```

`tests/prototype/test_examples.py`가 3-엔진 동등성·서식·라이브러리·`.salproj` 검증을 수행하며, `tests/prototype/test_examples_e2e.py`는 **실행 가능한 예제 85종 전부**(`run` `58`종은 기본 `--release` 및 추적 전용 사례 비릴리스 빌드, 루프백 MLLP/DICOM/병원 게이트웨이·실 `.dcm` 비식별화 CLI·`salus.db` StgCmt 저널 CLI·파일 보관소·PTY TUI·무런타임 `--no-salus-runtime` `27`종은 디버그 및 `--release` 양쪽 빌드)를 실제 빌드·실행해 출력과 동작 결과를 자동 검증합니다.

| 예제 계층 | 대표 검증 명령 | 다루는 아키텍처 범위 |
|---|---|---|
| **1. 단일 파일 실습** | `salus test --engines=both <파일.sal>` | 기본 문법, 계약, RAII 해제 순서, 비동기 채널, CPU job, 추적성 |
| **2. 의료 `.salproj` 프로젝트 (11종)** | `salus verify <프로젝트.salproj>` | 다중 모듈 UCUM 단위, `Lps`/`Ras` 좌표, `Phi<T>`, 코드 검증, `task::supervise`, `stdlib/salus/` |
| **3. 아키텍처 패턴 예제 (6종)** | `salus verify` / `emit-llvm --no-salus-runtime` | 런타임 없는 임베디드, 순수 라이브러리, 리플레이 CLI, MLLP 브리지, 원자적 파일 보관소, 배치 엔진 |
| **4. TUI 및 하이브리드 CLI/TUI 앱 (4종)** | `salus verify <tui.salproj>` | 결정론적 프레임버퍼 UI (`ADR-011`) 및 순수 Salus [`salus.tui`](../stdlib/salus/tui.sal) 셀 차이 렌더링·하이브리드 CLI+TUI |
| **5. DICOM 및 v1.1/v1.2 스위트** | `salus verify` / `tests/dicom/` | 루프백 DIMSE C-ECHO/C-STORE/Q-R과 MWL·StgCmt·MPPS·FHIR IG/R5·3D 볼륨 |
| **6. 제품 설계 예시 (3종)** | `python3 -B tools/doccheck/check.py --syntax` | 미래 제품 목표 문법 예시(실행 대상 아님) |

## 1. 단일 파일 언어 예제

개별 파일은 `compiler/prototype/build/salus run <파일>`로 실행하거나 `salus test --engines=both <파일>`로 AST·MIR·네이티브 결과를 대조합니다.

| 예제 | 주제 |
|---|---|
| [hello.sal](hello.sal), [prototype.sal](prototype.sal) | 첫 프로그램; 단위 수량, RAS/LPS 좌표 변환, `Phi` 기초 |
| [integers.sal](integers.sal), [branches.sal](branches.sal), [logic.sal](logic.sal), [fibonacci.sal](fibonacci.sal) | 정수 연산, 분기, 단락 평가(short-circuit), 재귀, 구조체 |
| [match.sal](match.sal), [enum.sal](enum.sal), [pattern_bindings.sal](pattern_bindings.sal), [string_patterns.sal](string_patterns.sal) | exhaustive `match`, 열거형 분해, `if let` / `let ... else`, 문자열 패턴 |
| [loops.sal](loops.sal), [batch_latency.sal](batch_latency.sal), [arrays.sal](arrays.sal) | `while let`, `for` 범위/배열, `var` 누적 |
| [contracts.sal](contracts.sal), [guards.sal](guards.sal), [cleanup_panic.sal](cleanup_panic.sal), [reply_balance.sal](reply_balance.sal) | `pre`/`post` 계약, 정상 반환 및 패닉 시 RAII 해제 순서, `--trace-result`·`--record` 리플레이 |
| [temperature.sal](temperature.sal) | 절대 눈금 온도(`Cel`, `[degF]`) vs. 온도 차이(`K`)와 명시적 `Cel::from_absolute` 변환 |
| [channel.sal](channel.sal), [cpu_jobs.sal](cpu_jobs.sal), [windowed_jobs.sal](windowed_jobs.sal), [timeout.sal](timeout.sal), [atomic.sal](atomic.sal), [lost_update.sal](lost_update.sal) | 비동기 태스크, 채널, 우선순위 CPU job, 가상 시계 타임아웃, 원자 연산, 스케줄 탐색 |
| [traceability.sal](traceability.sal) / [traceability.salproj](traceability.salproj) | 요구사항·위험 통제 추적성 (`salus trace`, `salus verify`) |
| [language/](language/README.ko.md) | 입문용 문법·단위 실습 3종(포장 계획, 냉장 온도 기록, 검사 기록 분류) |
| [modules/](modules/), [bag_timer/](bag_timer/) | 다중 파일 로컬 모듈 `import`, 가시성, 프로젝트 검증 |

## 2. 의료 도메인 프로젝트 (`.salproj`)

11종의 다중 모듈 도메인 프로젝트 모두 `compiler/prototype/build/salus verify <프로젝트.salproj>`로 AST·MIR·LLVM 네이티브 3개 실행 엔진에서 검증합니다.

| 프로젝트 | 주요 내용 |
|---|---|
| [vital_monitor/](vital_monitor/README.ko.md) | 범위 타입, 체온·혈압, LOINC/SNOMED/KCD-9 코드, `Phi` 감사 |
| [lab_pipeline/](lab_pipeline/README.ko.md) | 제네릭 구조체, `Vec` 필터링, 파이프(`\|>`), 튜플, `Option<T>`, 희석 농도 단위 |
| [ct_registration/](ct_registration/README.ko.md) | 명시적 `Point3<Lps>` / `Point3<Ras>` 변환, 슬라이스 범위, 랜드마크 QC |
| [hl7_triage/](hl7_triage/README.ko.md) | HL7 파이프 구분 파싱, `Phi` 격리, 병렬 CPU job, `timeout_at` |
| [device_supervisor/](device_supervisor/README.ko.md) | `task::supervise` 재시작 예산, `Arc<T>`, `AtomicI32`, RAII 인터록 |
| [med_coding/](med_coding/README.ko.md) | `loinc::parse` / `snomed::parse` / `kcd8::parse` / `kcd9::parse`, `concept`/`impl`, `#[derive(Clone)]` |
| [telemetry_frame/](telemetry_frame/README.ko.md) | 소유 `Bytes` 버퍼, 빅엔디안 코덱, 체크섬 검증, 파형 통계 |
| [infusion_pump/](infusion_pump/README.ko.md) | 복합 UCUM 단위(`mg/kg`, `mg/mL`, `mL/h`), DERS 가드레일, RAII 밸브 클램프 |
| [dicom_deid/](dicom_deid/README.ko.md) | PS3.15 `Phi` 비식별화, UID/SOP/전송구문 화이트리스트, Part 10 프리앰블 검사 |
| [pacs_router/](pacs_router/README.ko.md) | AE Title 검증, `Phi` 격리 MWL 매칭, `task::supervise` C-STORE 재시도 및 팬아웃 |
| [hospital_gateway/](hospital_gateway/README.ko.md) | `stdlib/salus/` (`hl7`, `fhir`, `json`, `workflow`) + 라이브 TLS 1.3 mTLS·SQLite WAL·해시 체인 감사 |

## 3. 아키텍처 패턴 예제

| 프로젝트 | 패턴 설명 |
|---|---|
| [embedded_pid/](embedded_pid/README.ko.md) | 런타임 없는 임베디드 PID 커널 (`salus emit-llvm --no-salus-runtime`) |
| [clinical_math_lib/](clinical_math_lib/README.ko.md) | `main()` 없는 라이브러리 패키지 (`salus check --library`, `salus repl`) |
| [audit_stream_cli/](audit_stream_cli/README.ko.md) | 표준 입력 파이프 CLI 및 결정론적 `--record --embed-input` / `salus replay` |
| [mllp_bridge/](mllp_bridge/README.ko.md) | HL7 v2 MLLP 루프백 TCP 브리지 |
| [report_vault/](report_vault/README.ko.md) | 덮어쓰기 방지(non-overwriting) 원자적 파일 보관소 (`file::publish_new`, `file::read`) |
| [signal_batch/](signal_batch/README.ko.md) | 병렬 CPU 워커 풀 생체신호 배치 엔진 (`--job-workers auto`, `--explore-schedules`) |

## 4. Tier-0 결정론적 TUI 앱 ([ADR-011](../docs/tui-architecture.ko.md))

| 프로젝트 | 주요 내용 |
|---|---|
| [med_ops_tui/](med_ops_tui/README.ko.md) | `Phi<str>` 대체 식별자, 좌우 대조 확인 단계, 유휴 잠금과 `salus.tui` 라이브 셀 차이 UI를 갖춘 격리 조정 TUI |
| [icu_dashboard_tui/](icu_dashboard_tui/README.ko.md) | 경보 우선순위, CJK 표시 폭 계산, ANSI/텍스트 배지와 `salus.tui` 라이브 UI를 갖춘 ICU 다병상 모니터 |
| [viewer_state_tui/](viewer_state_tui/README.ko.md) | `Lps`/`Ras` 변환, W/L 프리셋, 환자 전환 마스킹과 `salus.tui` 라이브 UI를 갖춘 4패널 뷰어 상태 모델 |
| [hybrid_tui/](hybrid_tui/README.ko.md) | 스크립트 CLI와 대화형 셀 차이 TUI를 자동 전환하는 순수 Salus 하이브리드 배포 피커 (`salus.tui` + `salus.cli`) |

## 5. DICOM 루프백 및 v1.1/v1.2 수용 예제

- [dicom/](dicom/README.ko.md): `pynetdicom`·`DCMTK`와 양방향 검증한 루프백 C-ECHO, 비압축 CT C-STORE, Study Root C-FIND/C-MOVE/C-GET (합성 데이터·평문 루프백 전용).
- 수용 예제 프로젝트: [dicom_mwl/](dicom_mwl/README.ko.md), [dicom_stgcmt/](dicom_stgcmt/README.ko.md), [dicom_mpps/](dicom_mpps/README.ko.md), [fhir_ig_validator/](fhir_ig_validator/README.ko.md), [fhirpath_subset/](fhirpath_subset/README.ko.md), [fhir_r5_compat/](fhir_r5_compat/README.ko.md), [volume_3d_measure/](volume_3d_measure/README.ko.md).

## 6. 제품 설계 예시 (실행 대상 아님)

아래 세 파일은 v1 및 장기 제품 문법 설계 예시로, 프로토타입 실행 대신 `python3 -B tools/doccheck/check.py --syntax`로 문법을 검사합니다.

- [infusion_rate.sal](infusion_rate.sal)
- [radiology_gateway.sal](radiology_gateway.sal)
- [viewer_4panel.sal](viewer_4panel.sal)
