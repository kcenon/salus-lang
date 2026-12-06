# 성능 보장 시험, 핫 경로 최적화 및 3-엔진 벤치마크 기록

이 문서는 이슈 `#123`에서 도입한 결정론적 성능 보장 시험(`tests/perf/test_perf_guarantees.py`), 컴파일러·런타임 핫 경로 최적화(`mir_llvm.cpp`·`mir_vm.cpp`), 3-엔진·병렬 워커 풀·컴파일러 처리량 벤치마크 하네스(`tools/bench.py`·`tests/bench/*.sal`)의 설계와 기준선 실측을 기록한다.

## 1. 결정론적 성능 보장 시험 (`perf-guarantees` 단계)

벽시계 시간(wall-clock) 측정은 공유 CI 러너 부하에 따라 오탐(flake)이 생길 수 있으므로, `tools/verify.py --fast`의 `perf-guarantees` 단계는 시간 잡음과 무관하게 구조적 성능 보장을 단언하는 14개 시험([test_perf_guarantees.py](../../tests/perf/test_perf_guarantees.py))으로 구성한다.

| 범주 | 시험 항목 | 검증하는 보장 | 관련 주장·이슈 |
| --- | --- | --- | --- |
| 제로 비용 단위 IR | `test_f64_unit_arithmetic_matches_raw_f64_ir`, `test_i32_unit_arithmetic_matches_raw_i32_ir` | `f64[mg]`·`i32[ms]` 연산이 원시 `f64`·`i32`와 정규화 후 동일한 LLVM IR 함수 본문을 생성 | [CL-17](../../spec/claims.md) |
| 최소 환산 명령어 | `test_unit_conversions_emit_minimal_ops`, `test_quantity_polymorphic_function_erases_units`, `test_unit_alias_and_phi_wrapper_zero_allocation` | `g→mg`는 `fmul` 1회, `Cel→K`는 `fadd` 1회, `s→ms`는 `mul nsw i64` 1회만 생성; `<Q: Quantity>` 단형화·단위 별칭(`mcg`/`ug`)·`Phi<str>`에 힙 할당(`@salus_owned_new`) 없음 | [CL-17](../../spec/claims.md) |
| 최적화 안전성 (`-O0` vs `-O2`) | `test_panic_helpers_marked_cold_noreturn`, `test_o0_and_o2_preserve_integer_overflow_and_float_div_zero`, `test_o0_and_o2_preserve_effect_order_across_panic` | `@salus_fail`에 `cold noreturn` 부여; 동일 IR을 `-O0`과 `-O2`로 링크해도 `i32` 오버플로·실수 0나눗셈·패닉 전후 출력 및 소멸자(`~Guard`) 순서가 동일 | [CL-06](../../spec/claims.md), [CL-73](../../spec/claims.md) |
| 컴파일러 선형 스케일링 | `test_function_count_ir_scales_linearly`, `test_quantity_monomorphization_deduplicates_same_unit`, `test_concept_impl_and_derive_clone_scale_linearly`, `test_broken_attribute_impl_recovery_terminates_quickly` | 함수 수($100 \to 400$) 및 `#[derive(Clone)]` 필드 수($32 \to 128$)의 IR 증가율 $\le 4.5\times$; 동일 단위 `<Q: Quantity>` 호출 중복 단형화 0건; `concept`/`impl` 200개 정상 통과; 깨진 속성+`impl` 복구가 2초 내 종료 | 프론트엔드·단형화 회귀 방지 |
| 유계 메모리·언와인드 | `test_windowed_parallel_jobs_bound_peak_capture_bytes`, `test_mir_frame_pooling_preserves_deep_call_and_unwind` | 윈도우 크기 4에서 입력 청크 16→64(4배) 증가 시 `--job-stats`의 `peak-pending <= 4`, `peak-capture-bytes` 증가율 $\le 1.25\times$; MIR 프레임 풀링 후 재귀 소멸자 언와인드가 네이티브와 일치 | [thread-pool-jobs.md](thread-pool-jobs.md) |

재현 명령:

```bash
python3 -IB tests/perf/test_perf_guarantees.py compiler/prototype/build/salus -v
```

## 2. 컴파일러·런타임 핫 경로 최적화

- **LLVM 패닉 경로 `cold noreturn` 힌트** ([mir_llvm.cpp](../../compiler/prototype/mir_llvm.cpp)): `@salus_fail`·`@salus_raise` 선언과 REPL 내부 `@salus_fail` 정의에 `cold noreturn`을 추가해 LLVM `-O2`가 모든 오버플로·0나눗셈·유한성 검사 분기에서 정상 경로 우선으로 코드 배치와 레지스터 할당을 수행하도록 개선했다.
- **MIR VM 핫 루프 및 프레임 슬롯 풀링** ([mir_vm.cpp](../../compiler/prototype/mir_vm.cpp)):
  1. `run_frames()`에서 매 명령어(`step()`)마다 들어가던 `try/catch`를 `while` 루프 바깥으로 이동했다(예외가 발생하면 항상 되감고 재전파하므로 의미 동일).
  2. `checked_i32()`를 인라인 64비트 연산 + 느린 패닉 헬퍼(`i32_fail`)로 전환해 정상 정수 산술 경로의 외부 호출과 `try/catch`를 제거했다.
  3. `is_arithmetic()`·`compare()`의 문자열 비교를 길이·첫 문자 분기로 단순화했다.
  4. `Machine::slot_pool_`을 도입하고 `Op::Call`에서 임시 `arguments` 벡터 할당 없이 호출 대상 프레임 슬롯에 직접 적재해 함수 호출당 힙 할당·해제를 제거했다.

최적화 전후 비교(같은 머신 `Darwin arm64`, 5회 중앙값, warmup 제외):

| 워크로드 | 최적화 전 MIR (`e6b7547`) | 최적화 후 MIR | 변화 |
| --- | ---: | ---: | ---: |
| `unit_loop` (200,000회 `f64[mg]`) | 33.29 ms | 32.41 ms | -2.6% |
| `int_arith` (200,000회 검사된 `i32`) | 46.53 ms | 45.37 ms | -2.5% |
| `call_loop` (50,000회 함수 호출) | 19.40 ms | 15.94 ms | -17.8% |

## 3. 3-엔진·병렬 풀·컴파일러 처리량 기준선 (`tools/bench.py`)

측정 환경: `Darwin arm64`, 8코어, 각 항목 warmup 1회 제외 후 5회 측정 중앙값([bench.py](../../tools/bench.py), [tests/bench/](../../tests/bench/)).

### 3.1 3-엔진 실행 시간

| 워크로드 | AST (median) | MIR (median) | Native `-O2` (median) | MIR / Native | AST / Native |
| --- | ---: | ---: | ---: | ---: | ---: |
| `unit_loop` (200k `f64[mg]`) | 272.68 ms | 32.41 ms | 7.23 ms | 4.48x | 37.72x |
| `int_arith` (200k `i32`) | 437.09 ms | 45.37 ms | 8.02 ms | 5.66x | 54.50x |
| `call_loop` (50k calls) | 150.57 ms | 15.94 ms | 7.32 ms | 2.18x | 20.57x |
| `range_deserialize` (20k `from_str`) | 42.98 ms | 15.90 ms | 9.18 ms | 1.73x | 4.68x |

### 3.2 네이티브 병렬 워커 스케일링 (`s.spawn_parallel`, 4 CPU 잡)

| 워커 수 | median | p95 | 1워커 대비 배율 | `peak-active` |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 256.13 ms | 257.85 ms | 1.00x | 1 |
| 2 | 146.62 ms | 166.18 ms | 1.75x | 2 |
| 4 | 72.16 ms | 73.81 ms | 3.55x | 4 |

### 3.3 컴파일러 처리량 (500함수 합성 모듈)

- `salus check`: **5.42 ms** (median)
- `salus emit-llvm`: **7.92 ms** (median)

재현 및 기준선 비교 명령:

```bash
python3 -IB tools/bench.py --runs 5 --json /tmp/salus-bench.json
python3 -IB tools/bench.py --runs 5 --compare /tmp/salus-bench.json
```

## 4. 남은 경계

- **MLLP 루프백 250 ms ACK 공식 판정 (`#12`, `#55`)**: 기준 환경은 Linux x86-64이며 `rustc` 비교군이 필요하므로 별도 이슈에서 측정한다.
- **상수 시간 비교 계측 (`CL-43`, `Secret<T>`)**: P3 `med.phi` 구현 이후 통계적 타이밍 분석으로 추가한다.
- **무할당 Class C (`CL-18`) 및 safe 영상 코덱 성능 (`#87`)**: 장기 로드맵 단계 범위다.
- **주장 승격**: `spec/claims.md`의 `CL-17`, `CL-06`, `CL-73` 상태 변경은 P2/G2 공식 검토와 소유자(`kcenon`) 판정을 따른다.
