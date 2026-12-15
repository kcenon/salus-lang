# 성능 보장 시험, 핫 경로 최적화 및 3-엔진 벤치마크 기록

> **언어**: [English](perf-guarantees-and-benchmarks.md) | **한국어**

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

## 2. 컴파일러·런타임 핫 경로 및 구조적 최적화

### 2.1 초기 핫 경로 최적화 (`#123`)

- **LLVM 패닉 경로 `cold noreturn` 힌트** ([mir_llvm.cpp](../../compiler/prototype/mir_llvm.cpp)): `@salus_fail`·`@salus_raise` 선언과 REPL 내부 `@salus_fail` 정의에 `cold noreturn`을 추가해 LLVM `-O2`가 모든 오버플로·0나눗셈·유한성 검사 분기에서 정상 경로 우선으로 코드 배치와 레지스터 할당을 수행하도록 개선했다.
- **MIR VM 프레임 슬롯 풀링 및 인라인 `i32` 검사** ([mir_vm.cpp](../../compiler/prototype/mir_vm.cpp)): `run_frames()` 루프 외부 `try/catch` 이동, `checked_i32()` 64비트 인라인 연산, `Machine::slot_pool_` 도입.

### 2.2 구조적 실행기 최적화 (`perf/structural-vm-ast-compiler-opt`)

기능·안전 목표(`CL-06` 오버플로/0나눗셈 검사, `std::isfinite` 검사, RAII 소멸 순서, 재귀 깊이 한도, 디버거·`--trace-mir` 관측성)를 100% 유지하면서 세 실행 계층의 구조적 병목을 제거했다.

- **MIR VM 사전 디코딩 바이트코드 캐시 + 객체 풀** ([mir_vm.cpp](../../compiler/prototype/mir_vm.cpp)):
  1. `Function::code`를 최초 실행 시 24바이트 고정 크기 `FastInst`(`FastOp`) 배열로 지연 컴파일해 `fast_cache_`에 캐싱한다. 디버거(`debugger_`)와 MIR 추적(`hits_`)이 비활성인 일반 실행 경로에서 `run_fast()`가 `frames_.back()`/`std::string` 연산자 비교/`std::vector::at()`/불필요한 `std::variant` 재구성을 제거하고 슬롯을 제자리(`set_i32`/`set_f64`/`set_bool`) 갱신한다.
  2. 스칼라 산술·비교(`I32`/`U16`/`F64`/`Bool`), 단위 `Scale`, `Branch`/`Jump`, `RangeHasNext`/`RangeTake`, `TextParseIntOk`/`TextParseIntValue`, `Field`, `Guard`, `CallSimple`/`ReturnSimple`을 전용 opcode로 처리하고 그 외 명령은 기존 `step()`으로 안전하게 폴백한다.
  3. `Machine::object_pool_`을 도입해 소멸 완료된 단독 참조(`use_count() == 1`) `Object`와 `children` 버퍼 용량을 재사용해 열거형/구조체 생성·해제 루프의 힙 할당을 제거했다.
- **AST 인터프리터 동기 고속 경로 (`eval_sync` / `call_sync`)** ([engine.cpp](../../compiler/prototype/engine.cpp)):
  1. `is_sync_fn()`이 함수 AST와 호출 그래프에 중단점(`Scope`, `Timeout`, `Await`, `for await`, `SleepUntil`, `TaskSupervise`, `Spawn*`, `Channel*`, `NextJob`, `Atomic*`)이 없음을 정적으로 검증·캐싱(`sync_fn_cache_`)한다.
  2. 동기 함수는 C++20 코루틴(`coop::Routine<Value>`) 프레임 힙 할당 없이 C++ 호출 스택에서 직접 실행(`call_sync`→`invoke_sync`→`eval_block_sync`→`eval_sync`)하며, 단순 `while`/`for x in a..b`/`Block`(바인딩 없음)/`match`(가드·바인딩 없음)에서 반복당 `Env` 해시맵 할당과 빈 `drain()` 호출을 제거했다.
- **LLVM IR 이미터 문자열 할당 절감** ([mir_llvm.cpp](../../compiler/prototype/mir_llvm.cpp)): `line()`·`start_block()`·`store()`를 `std::string_view` 기반으로 전환하고 `load()`/`store()`를 출력 스트림에 직접 기록하며, 모듈 결합 시 `body.str()` 복사 대신 C++20 `body.view()`를 사용한다.

### 2.3 구조적 최적화 전후 비교 (`56b3e02` 기준선 대비, `Darwin arm64`, 7회 중앙값, warmup 제외)

| 워크로드 | AST 전 → 후 (변화) | MIR 전 → 후 (변화) | Native `-O2` (후) | MIR/Nat (후) | AST/Nat (후) |
| --- | ---: | ---: | ---: | ---: | ---: |
| `unit_loop` (200k `f64[mg]`) | 326.64 → **56.68 ms** (**-82.6%**) | 33.22 → **11.55 ms** (**-65.2%**) | 6.69 ms | 1.73x | 8.47x |
| `int_arith` (200k `i32`) | 456.16 → **86.39 ms** (**-81.1%**) | 45.52 → **15.73 ms** (**-65.4%**) | 7.10 ms | 2.22x | 12.17x |
| `call_loop` (50k calls) | 152.89 → **36.92 ms** (**-75.9%**) | 15.73 → **10.17 ms** (**-35.3%**) | 6.88 ms | 1.48x | 5.37x |
| `range_deserialize` (20k `from_str`) | 43.20 → **17.06 ms** (**-60.5%**) | 16.43 → **11.07 ms** (**-32.6%**) | 9.94 ms | 1.11x | 1.72x |

검증 근거: `python3 -IB tools/lint.py` (44파일, 경고 0건), `tests/perf/test_perf_guarantees.py` (14/14 통과), `tests/g2/test_native_lifecycle_asan.py` (3/3 통과), `tests/g2/test_engines.py` (108건, 107 통과 / 1 건너뜀, 0 실패), `tools/verify.py --fast` (43단계 + 검수 사례 55/55 통과). Linux x86-64 및 Rust CI 단계는 로컬 macOS arm64 환경에서 미실행.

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

### 새 벤치마크 보고서 읽기

체크아웃 커밋과 측정 대상 컴파일러를 구분한다. JSON에는 측정 도구, 컴파일러, 같은 디렉터리에 네이티브 런타임이 있으면 그 런타임, 각 작업 소스의 SHA-256을 기록한다. 소스 해시가 서로 다르면 해당 항목의 비교를 생략한다. 해시가 없는 이전 기준선은 같은 소스를 썼는지 직접 확인한다.

컴파일러 처리량을 측정하기 전에 타입 오류를 거부하는지 확인한다. IR 출력 시간을 측정할 때마다 측정이 끝난 뒤 보조 함수 500개와 main, 진입점 정의가 모두 있는지 검사한다.

실행기나 워커 수마다 첫 실행 한 번을 제외한다. JSON은 측정한 표본을 순서대로 남기고 p95는 최근접 순위 방식으로 계산한다. 네 작업의 합은 `3999470`이어야 하며 매번 지정한 워커 수와 작업 4건이 표시된 풀 요약이 하나 있어야 한다. 최고치는 측정한 표본 전체의 최댓값이다. 측정값의 적용 범위는 해당 호스트와 작업으로 한정한다.

## 4. 남은 경계

- **MLLP 루프백 250 ms ACK 공식 판정 (`#12`, `#55`)**: 기준 환경은 Linux x86-64이며 `rustc` 비교군이 필요하므로 별도 이슈에서 측정한다.
- **상수 시간 비교 계측 (`CL-43`, `Secret<T>`)**: P3 `med.phi` 구현 이후 통계적 타이밍 분석으로 추가한다.
- **무할당 Class C (`CL-18`) 및 safe 영상 코덱 성능 (`#87`)**: 장기 로드맵 단계 범위다.
- **주장 승격**: `spec/claims.md`의 `CL-17`, `CL-06`, `CL-73` 상태 변경은 P2/G2 공식 검토와 소유자(`kcenon`) 판정을 따른다.
