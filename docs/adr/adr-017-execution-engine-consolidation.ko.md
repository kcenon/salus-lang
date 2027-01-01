# ADR-017: 실행 엔진 단일화 및 AST 인터프리터 제한 동결

> **Language**: [English](adr-017-execution-engine-consolidation.md) | **한국어**

- **상태**: 채택됨 ([#611](https://github.com/kcenon/salus-lang/issues/611)에서 개정 — 제한적 선택지 B2: AST 인터프리터를 `#590` 완료 기능 집합에서 동결; Phase 4 [#593](https://github.com/kcenon/salus-lang/issues/593) 평가 **판정: 동결 유지(Keep Frozen)**; 게이트 2 `MirReplSession` 기본 REPL 전환 완료)
- **일자**: 2026-12-27 (초기 타당성 실사); 2026-12-28 개정 ([#611](https://github.com/kcenon/salus-lang/issues/611)); 2026-12-28 Phase 4 판정 기록 ([#593](https://github.com/kcenon/salus-lang/issues/593)); 2026-12-31 게이트 2 기본 MIR REPL 기록
- **기준 리비전**: 초기 실사 `develop @ cc6e047f`; 개정 기준 `develop @ 8bfbbea4`; Phase 4 `#593` 평가 기준 `develop @ d8cfa678` (`#611`, `#608`, `#591`, `#592` 반영 후)
- **추적 이슈**: [#585](https://github.com/kcenon/salus-lang/issues/585), [#590](https://github.com/kcenon/salus-lang/issues/590), [#591](https://github.com/kcenon/salus-lang/issues/591), [#592](https://github.com/kcenon/salus-lang/issues/592), [#593](https://github.com/kcenon/salus-lang/issues/593), [#606](https://github.com/kcenon/salus-lang/issues/606), [#607](https://github.com/kcenon/salus-lang/issues/607), [#609](https://github.com/kcenon/salus-lang/issues/609), [#610](https://github.com/kcenon/salus-lang/issues/610), [#611](https://github.com/kcenon/salus-lang/issues/611)
- **번호 부여 참고**: 초기 계획 노트에서는 ADR-016으로 지칭되었으나, ADR-016은 이미 2026-12-21 스택리스 코루틴 런타임 표준화([#524](https://github.com/kcenon/salus-lang/issues/524))에 할당되었으므로 본 결정 기록에는 **ADR-017**을 부여합니다.

## 1. 배경 및 호출 지점 전수 실사

Phase 2B(`#590`: `i32` 기본 로컬 정수 추론, 통합 `&T`/`&mut T`, `fn` 포인터, 즉시 `.await`되는 `async fn(&mut self)`), Phase 2C(`#591`: 반복형 `Box<T>` drop, 중첩 `Vec<T>`, FFI 경계 `unsafe` 포인터, `JsonValue` DOM), Phase 3(`#592`: 힙 고정 `Secret<T>`, 기본 `Phi<T>`) 구현에 앞서 2026-12-27 초기 실사는 3개 실행 엔진(AST 인터프리터, MIR VM, LLVM 네이티브 AOT)을 모두 유지할지 아니면 [04 §4.2](../04-dual-execution.ko.md#42-왜-mir에서-갈라지는가)에 명시된 단일 MIR VM으로 동적 실행을 수렴할지 검토했습니다.

이후 `#590`과 사전 정비 4건(`#606`, `#609`, `#610`, `#607`)을 완료하며 확보한 실측 결과, 양 극단 모두 타당하지 않음이 확인되었습니다. 새 언어 기능을 매번 3벌 구현하는 비용은 지속 불가능하지만, 현재 근거만으로 AST 인터프리터를 삭제하는 것도 정당화되지 않습니다. 따라서 본 ADR을 선택지 A(예정된 제거)에서 **제한적 선택지 B2(제거 일정 없는 기능 동결)**로 개정합니다.

### 1.1 실행 계층 코드 규모 (`cc6e047f` 실사 vs. `#590` 이후 `8bfbbea4`)

| 구성 요소 | 경로 | `cc6e047f` LOC | `8bfbbea4` LOC | `#610` / `#611` 이후 역할 |
|---|---|---:|---:|---|
| AST 참조 인터프리터 | `compiler/prototype/typeck/engine_interpreter.cpp` | 4,016 | 4,422 (+406) | 동결된 비교 엔진(`--engine ast`, `salus repl --engine ast`, `--engines=both`, `salus verify`, AST 재생) |
| AST 인터프리터 헤더 | `compiler/prototype/typeck/engine_interpreter.hpp` | 34 | 34 | `ReplInterpreter` Pimpl 선언 |
| MIR lowering | `compiler/prototype/mir/mir_lower.cpp` | 3,523 | 3,865 | 검사 완료 AST/Sema 공통 lowering (`salus::mir::lower` 및 `lower_repl_cell`) |
| MIR 검증기 | `compiler/prototype/mir/mir_verify.cpp` | — | 1,651 | VM·LLVM 실행 전 구조·CFG·슬롯·소유권 전이 검증 (`#606`, `#609`) |
| MIR VM | `compiler/prototype/mir/mir_vm.cpp` | 3,807 | 4,098 | 기본 `salus run`, 기본 `salus test`, 기본 `salus repl`(`mir_repl.cpp`), `--trace-mir`, `salus debug`, 핫 리로드, MIR·네이티브 재생 (`#610`, 게이트 2) |
| LLVM 백엔드 | `compiler/prototype/codegen/mir_llvm.cpp` | 6,916 | 7,268 | `salus build`, `salus run --engine native`, `emit-llvm`, 네이티브 REPL JIT 헬퍼 |

`#590` 한 단계에서만 핵심 실행 계층 4개 파일(`engine_interpreter.cpp`, `mir_lower.cpp`, `mir_vm.cpp`, `mir_llvm.cpp`)이 **1,391줄** 늘어났고 그중 **406줄**이 `engine_interpreter.cpp`에 추가되었습니다. `#591`(`Box<T>`, 중첩 `Vec<T>`, 원시 포인터, `JsonValue`)과 `#592`(`Secret<T>`, 기본 `Phi<T>`)에서 같은 3중 구현을 반복하는 것은 기본 실행기가 아닌 엔진에 중복 비용을 쌓는 결과를 낳습니다.

### 1.2 즉시 제거를 기각한 실측 근거 (`#606`–`#610`)

사전 정비 4건에서 다음 사실이 확인되었습니다:

1. **구조적 MIR 검증(`#606`, `#609`)은 형태가 올바르면서 계산이 틀린 오류를 잡지 못함**: `mir::verify`(`mir_verify.cpp`)는 이제 `mir_vm`, `mir_llvm`, `mir_reload`, 네이티브 REPL 진입 전에 잘못된 MIR을 차단하고 검증 실패 삼킴 경로를 제거했습니다. 그러나 `#606` 변이 측정(`1,505`건)에서 **계산 변이 `852 / 1,505`건은 값 비교에서만 검출되었고 구조 검증 규칙의 검출은 `0`건**이었습니다.
2. **현재 외부·생성 오라클의 범위가 좁음**:
   - `tests/fuzz/differential/mir_vs_llvm_fuzz.cc`의 C++ 오라클은 단일 템플릿(정수 산술, 고정 배열, 반복문, 정수 `match`)만 생성합니다.
   - `tests/fuzz/differential/test_three_engine_fuzz.py`의 Python 오라클은 20개 시드의 단일 템플릿(구조체, 제네릭 소멸자 1종, 참조, `Vec`, 클로저, `Option`/`Result`, `Phi`)만 다룹니다.
   - 두 오라클 모두 사용자 정의 열거형, `async` 코드, 분기·반복문을 가로지르는 소유권 이동을 생성하지 않습니다.
   - AST 출력을 골든 파일로 동결해 두는 방식은 새 프로그램을 덮지 못하며 기존 AST 결함을 정답으로 굳혀 버리므로 대안이 되지 못합니다.
3. **기본 실행은 이미 MIR VM으로 이전됨 (`#610`)**: `salus run`과 `salus test`의 기본 엔진은 `mir`로 전환되었고(`CL-62` 갱신 완료), 개발 도구(`salus debug`, 핫 리로드, `--trace-mir`, 중단·입력 경계 기록)도 이미 MIR VM 단독으로 실행됩니다.
4. **시험 결과와 보고서가 실제 실행 엔진을 케이스별로 기록함 (`#607`)**: `salus test`와 `salus verify`는 케이스별 `engines`, 요약 `engine_sets`, `without_ast`, `// engines:` 제외 사유(`unsupported`)를 정확히 기록해 부분 실행을 3-엔진 비교로 오기하지 않습니다.

### 1.3 호출 지점·테스트·CI·문서 현황

| 영역 | 실측 위치 | `engine_interpreter.cpp` 결합 내용 |
|---|---|---|
| CLI `salus run` 및 `replay` | `compiler/prototype/cli/main.cpp` | `salus run` 기본값은 `Action::RunMir`(`#610`); 명시적 `--engine ast`는 실행 전 `check_ast_program_supported`를 거쳐 `detail::execute_checked` 호출; `salus replay`는 기존 AST 기록 또는 `--engine ast`에서만 사용 |
| CLI `salus repl` 및 세션 호스트 | `compiler/prototype/cli/repl.cpp`, `compiler/prototype/typeck/engine.cpp`(`ReplSession::Impl`), `mir/mir_repl.cpp`(`MirReplInterpreter`), `engine_interpreter.cpp`(`ReplInterpreter`) | 기본 대화형·파이프 REPL(`--engine mir`)은 지속형 `MirReplInterpreter`로 동결 이후 기능까지 실행; 명시적 `salus repl --engine ast`는 동결 기능 집합을 `ReplInterpreter`로 실행하며 미지원 신규 기능은 셀 커밋 전 `check_ast_repl_cell_supported`로 거부해 이전 바인딩을 보존; `--engine native`는 `lower_repl_cell` 사용 |
| CLI `salus test` 및 `--engines=both` | `compiler/prototype/cli/cli_test.cpp`, `cli_report.cpp` | `salus test` 기본값은 `mir`(`#610`); `--engines=both`와 `salus verify`는 동결 기능 집합에서 `{ast, mir, native}`를 비교하고 `// engines: mir, native` 지시어와 교집합을 취해 `without_ast`를 보고(`#607`) |
| 기록 드라이버 | `compiler/prototype/cli/cli_recording.cpp` | 명시적 `--engine ast` 요청 시에만 `detail::execute_checked` 호출 |
| C++ 단위 테스트 | `tests/unit/frontend.cpp` | 동결 기능 집합에서 `salus::execute` / `detail::execute_checked`와 MIR VM 결과를 직접 대조 |
| Claim 및 G2 교차 검증 하네스 | `tests/claims/test_claims.py`, `tests/g2/test_engines.py`, `tests/g2/test_engine_parity.py` | 동결 기능 집합 프로그램을 `ast`·`mir`·`native` 3개 엔진으로 비교 |
| 교차 검증 퍼저 | `tests/fuzz/differential/ast_vs_mir_fuzz.cc`, `mir_vs_llvm_fuzz.cc`, `test_differential_parity.py` | 동결 기능 집합 생성 프로그램에서 AST vs. MIR(및 C++ 오라클 vs. LLVM) 비교 |

## 2. `salus repl` MIR VM 이관 비용 (`#591`–`#592` 이후로 유예)

`ReplInterpreter`를 대체하려면 단발성 `mir::run`을 넘어 세션 수명 동안 상태를 유지하는 기능이 MIR VM에 필요합니다. `mir::lower_repl_cell`과 `ReplCellRollback`이 프론트엔드·lowering 기반을 제공하며, 남은 작업은 `mir_vm.cpp`, `mir_lower.cpp`, `cli/`에 집중됩니다. 개정 결정에 따라 이 이관 작업(게이트 2)은 **`#591`과 `#592` 완료 이후로 유예**하며, 향후 `#593`에서 AST 제거를 검토하기 위한 4개 필수 선행 조건 중 하나로 유지합니다.

| 작업 항목 | 주요 변경 파일 | 예상 변경량 (LOC) | 기술 리스크 및 실패 양상 | 테스트·스위트 영향도 |
|---|---|---:|---|---|
| **세션 지속 VM 값 저장소 및 RAII 소유권 테이블** | `mir/mir_vm.cpp`, `mir/mir.hpp` | 250–350 | **중상**: 셀 간 소유·이동 전용 값 유지, `close_cell_scope()` 역순 소멸자 실행, `abandon_after_panic()` 정리가 `ReplInterpreter`와 동일함을 보장 | `tests/prototype/test_cli.py` REPL 소유·drop·패닉 케이스 |
| **증분 셀 lowering 및 바인딩 출력 정리** | `mir/mir_lower.cpp`, `typeck/engine.cpp` | 100–150 | **중**: `LetElse` 다중 바인딩, 이동 후 툼스톤 슬롯, 셀 추가 클로저·메서드 특수화, `ReplCellRollback`과의 원자적 롤백 정렬 | REPL `:type`, `:own`, `let ... else`, 지역 구조체 테스트 |
| **지속형 협력 스케줄러(`coop::Scheduler`) 및 async 셀** | `mir/mir_vm.cpp`, `typeck/engine.cpp` | 150–200 | **중상**: 비동기 `<repl>` 셀 실행 간 가상 시계 연속성, `IoReactor`·채널 상태, `:trace on\|off` 태스크 로그 유지 | `test_cli.py`의 async REPL·가상 시계·`:trace` 테스트 |
| **보호 값 마스킹(`CL-46`) 및 결과 포매팅 일치** | `mir/mir_vm.cpp`, `cli/repl.cpp` | 100–150 | **중하**: 직렬화 전 `str`, `Phi<T>`, `PatientId`, `Secret<T>` 마스킹 및 `<Type>`·단위·`Point3` 출력 형식 일치 | REPL 마스킹 출력 및 진단 위치 검증 |
| **소계: `MirReplSession` 코어** | **컴파일러 MIR + typeck REPL 호스트** | **600–900** | **전체 중상** (`#591`·`#592` 이후로 유예) | 기존 REPL 테스트 100% 회귀 없이 통과 필수 |

## 3. 대안 비교 (선택지 A vs. 선택지 B1 vs. 개정된 제한적 선택지 B2)

- **선택지 A — MIR VM 단일화 및 일정 기반 제거**: `mir::verify`와 `MirReplSession` 완료 후 정해진 일정에 따라 `engine_interpreter.cpp`를 삭제합니다.
- **선택지 B1 — `#590`–`#592` 전체 3-엔진 완전 동치 유지**: `Box<T>`, 중첩 `Vec<T>`, FFI 원시 포인터, `JsonValue`, 힙 고정 `Secret<T>`을 MIR lowering·MIR VM·LLVM뿐 아니라 AST 인터프리터에도 중복 구현합니다.
- **제한적 선택지 B2 (`#611` 채택) — 제거 일정 없는 AST 인터프리터 기능 동결**: `engine_interpreter.cpp`를 `#590` 완료 기능 집합에서 동결하고, 신규 기능은 `typeck`·`mir_lower`·`mir_vm`·`mir_llvm`에만 구현하며 AST 경로에서는 실행 전 `E_AST`로 거부합니다. 동결 기능 집합에서는 3-엔진 비교를 유지하고, 향후 제거 여부는 `#593`에서 별도 근거로 결정합니다.

| 비교 항목 | 선택지 A: 일정 기반 제거 | 선택지 B1: 전체 3-엔진 동치 유지 | 제한적 선택지 B2 (채택) |
|---|---|---|---|
| **Phase 2C–3 (`#591`–`#592`) 구현 비용** | `#591` 전에 `MirReplSession` 600–900 LOC 선투자, AST 신규 구현 없음 | **`bus factor = 1`에서 지속 불가** (`#590`에서만 `+406` LOC, `#591`–`#592` 반복) | **선행 비용 최소**: `#591`–`#592`에서 AST 신규 구현 0건, `MirReplSession`은 `#591`–`#592` 이후로 유예 |
| **`CL-02` lowering 결함 검출** | **현재 기준 약화**: `mir::verify` 계산 변이 검출 `0/852`, 생성 오라클 범위 협소 상태에서 유일한 lowering 이전 기준 엔진 상실 | AST 오라클 유지되나 3중 구현·디버깅이 검토 역량 잠식 | **동결 기능 집합에서 유지** (`--engines=both`, `salus verify`, 퍼저); 신규 기능은 MIR vs. 네이티브 + 사람이 직접 계산한 기대 출력으로 검증 |
| **제거 판단 원칙** | 대체 오라클 근거 확보 전에 삭제를 예약 | 근거가 갖춰져도 영구 유지 | **제거 일정 없음**: `#593`의 4개 근거 조건이 모두 충족될 때만 제거하며, 하나라도 부족하면 동결 유지 |
| **REPL 사용성** | 게이트 2 완료 후 전면 지원 | 전면 지원 | 동결 기능 집합을 지원하며 미지원 신규 기능 셀은 커밋 전 `E_AST`로 거부해 이전 바인딩 보존 |

## 4. 개정 결정 (제한적 선택지 B2 — 제거 일정 없는 동결)

### 4.1 결정 내용

**제한적 선택지 B2(`compiler/prototype/typeck/engine_interpreter.cpp`를 `#590` 완료 기능 집합인 `develop @ 8bfbbea4`에서 동결하고 제거 일정을 두지 않음)**를 채택합니다:

1. **`engine_interpreter.cpp` 기능 추가 중단**: `#591`, `#592` 및 이후 새 언어 기능은 `typeck`, `mir_lower`, `mir_vm`, `mir_llvm`에만 구현합니다. `engine_interpreter.cpp`에는 보안·크래시 수정과 동결 게이트 유지보수 외에 새 언어 기능을 넣지 않습니다.
2. **실행 전 `E_AST` 거부**: 진입 함수에서 도달 가능한 동결 이후 기능은 `--engine ast`(`salus run --engine ast`, `--explore-schedules`, `replay --engine ast`, `salus test --engines=ast`)에서 **프로그램 출력이 나오기 전에** `[E_AST]` 진단으로 정적 거부하고 사용할 엔진(`--engine mir` / 기본 `salus run` 또는 `salus build`)을 안내합니다.
3. **지속형 MIR 기본 `salus repl` 및 `--engine ast` 커밋 전 거부**: 기본 `salus repl`(`--engine mir`)은 지속형 MIR VM 세션(`mir/mir_repl.cpp`)에서 실행되어 동결 이전·이후 기능(`#591`, `#592`, `#629`)을 모두 대화형으로 평가하며 RAII 소멸자, 협력 비동기 스케줄링, 보호 마스킹(`<masked>` / `<secret>`)을 유지합니다. 명시적 `salus repl --engine ast`는 동결 기능 집합을 위해 `ReplInterpreter`를 유지하며, 미지원 신규 기능 셀은 **셀을 커밋하거나 실행하기 전에** `[E_AST]`로 거부하고 `salus run`(`--engine mir`), 기본 `salus repl`, 또는 `salus repl --engine native`를 안내하므로 `ReplCellRollback`이 셀 메타데이터를 되돌리고 이전 바인딩(소멸자가 있는 소유 값 포함)이 그대로 유지됩니다.
4. **2-엔진 테스트 및 손으로 계산한 기대 출력 필수화**: 동결 이후 기능을 검증하는 테스트는 `// engines: mir, native` 지시어를 선언하고, AST 비교가 없는 만큼 **손으로 직접 계산한 기대 출력**(`// expect-stdout:`, `// expect-audit:` 또는 명시적 기대값 단언)을 반드시 포함해야 합니다. `salus test`와 `salus verify`는 케이스별 실행 엔진과 `without_ast` 건수를 사실대로 보고합니다(`#607`).
5. **동결 기능 집합의 3-엔진 비교 유지**: `--engines=both`, `salus verify`, G2 교차 검증 스위트, `ast_vs_mir_fuzz`는 동결 기능 집합에 속하는 모든 프로그램에서 `ast`·`mir`·`native` 3개 엔진을 계속 비교합니다.

### 4.2 향후 제거 결정을 위한 4개 필수 조건 (`#593` 추적)

AST 인터프리터 제거는 **예정되어 있지 않습니다**. `#593`에서 제거를 결정하려면 아래 **4개 조건이 모두** 충족되어야 하며, 하나라도 빠지면 동결 상태를 유지합니다:

1. 모든 Salus 실행 엔진과 독립적이고, 현재 생성 테스트(`mir_vs_llvm_fuzz.cc`, `test_three_engine_fuzz.py`)가 다루지 못하는 **사용자 정의 열거형, `async` 코드, 분기·반복문을 가로지르는 소유권 이동**까지 포함하는 외부 오라클.
2. 그 오라클을 만들거나 조정하는 데 쓰지 않은 **분리 평가(held-out) 프로그램**에서의 결함 검출 실적.
3. AST 비교로만 발견된 **lowering 결함 기록**(아래 4.3절)과 그 기록이 덮는 기간 및 `mir_lower.cpp` 변경 규모.
4. MIR 기반 `salus repl`(게이트 2, `MirReplSession`)과 기존 AST `.salrec` 기록의 재생 지원.

AST 출력을 복사해 만든 골든 파일은 대체 오라클 근거로 인정하지 않습니다.

### 4.3 AST 단독 검출 lowering 결함 기록 (`#593` 판단 근거)

`typeck`, `mir::verify`, MIR-네이티브 일치를 통과했으나 AST-MIR 비교에서만 발견된 `mir_lower.cpp` 결함은 커밋 SHA, 증상, 영향 범위와 함께 아래 표에 누적 기록합니다:

| 일자 | 커밋 / PR | 대상 기간 및 `mir_lower.cpp` 변경량 | 결함 요약 | AST 비교 단독 검출 여부 |
|---|---|---|---|---|
| 2026-12-28 | 기준선 (`8bfbbea4`, `#611`) | AST 동결 기준선에서 기록부 개설 | 동결 이후 신규 항목 없음; `#591`–`#593` 동안 AST 비교 단독 검출 결함 발생 시 즉시 추가 | 기준선 |
| 2026-12-28 | Phase 4 평가 (`8bfbbea4..d8cfa678`, `#608`, `#591`, `#592`) | `mir_lower.cpp` 변경 커밋 3건 (`6f52a2fb`, `dbefbb7f`, `d8cfa678`): `+669 / -189` LOC (`858`줄 변경); `engine_interpreter.cpp` `+280 / -0` LOC (`4,422 -> 4,702`)은 `E_AST` 동결 게이트 전용 | `#608`, `#591`, `#592` 기간 동안 동결 기능 집합에서 AST 비교 단독 검출 lowering 결함 `0`건 | 없음 (0건) |
| 2027-01-01 | M24 이후 평가 (`d8cfa678..f9ff8c4e`, `#620`, `#631`, `#633`, `#634`, `#635`, `#639`) | `mir_lower*` 변경 커밋 5건 (`c593e038`, `49ccf664`, `ec21278d`, `8abb16d7`, `e6a8cd7f`), `mir_lower.cpp` / `mir_lower_expr.cpp` / `mir_lower_internal.hpp` 모듈 분리 포함: `+4,351 / -3,854` LOC (`8,205`줄 변경); `engine_interpreter.cpp` `+26 / -1` LOC (`4,702 -> 4,727`)은 `E_AST` 동결 게이트 전용 | `#620`–`#639` 기간 동안 동결 기능 집합에서 AST 비교 단독 검출 lowering 결함 `0`건 | 없음 (0건) |

### 4.4 Phase 4 (`#593`) 제거 조건 평가 및 동결 유지 판정

`develop @ d8cfa678` 시점 평가에 이어, M24 이후 독립 외부 오라클(`tests/fuzz/differential/test_independent_oracle.py`)을 추가한 뒤 4.2절의 4개 필수 제거 조건을 재평가했습니다:

| # | 필수 조건 (4.2절) | M24 이후 충족 여부 | 실측 근거 |
|---|---|---|---|
| 1 | 사용자 정의 열거형·`async` 코드·분기/반복문 소유권 이동까지 포함하는 독립 외부 오라클 | **기준선 구축 완료** | `tests/fuzz/differential/test_independent_oracle.py`(`tools/verify.py` `safety-pr` 및 `.github/workflows/prototype-quality.yml` 등록)가 사용자 정의 단위/튜플/구조체 페이로드 `enum`, 결정론적 `async fn` + `task::scope`, 분기/반복문 RAII `~Lease()` 소유권 이동, `.checked_div()`를 조합한 합성 프로그램을 독립 순수 Python 참조 평가기로 MIR·네이티브 Debug·네이티브 `--release`와 대조 검증함 |
| 2 | 오라클 제작·조정에 쓰지 않은 분리 평가(held-out) 프로그램 검출 실적 | **기준선 구축 완료 (`60/60`)** | 비중첩 결정론적 시드(`20270101` 제작용 `12`건, `20270999` 분리 평가용 `12`건)에서 MIR·네이티브·릴리스 100% 일치 및 5종 합성 결함(열거형 페이로드, `.checked_div()`, RAII 소멸자 누락/역전, 반복문 산술, `async` 태스크 누락) 대상 `60/60`(`100%`) 검출 달성 |
| 3 | 대상 기간·`mir_lower.cpp` 변경량을 포함한 AST 단독 검출 lowering 결함 기록 | **기록 완료 (`0`건)** | `8bfbbea4..f9ff8c4e` 기간 `mir_lower*` 커밋 8건(`8bfbbea4..d8cfa678` 3건 `+669 / -189` LOC, `d8cfa678..f9ff8c4e` 5건 `+4,351 / -3,854` LOC)에서 동결 집합 AST 단독 결함 `0`건 기록 |
| 4 | 동작하는 MIR 기반 `salus repl`(`MirReplSession`, 게이트 2) 및 기존 AST `.salrec` 재생 지원 | **충족 (게이트 2 완료)** | 기본 `salus repl`(`--engine mir`)이 지속형 MIR VM 세션(`mir/mir_repl.cpp`)에서 동결 이후 기능(`#591`, `#592`, `#629`, `#633`, `#635`, `#639`)까지 실행하며, `salus repl --engine ast`와 `salus replay --engine ast`는 동결 집합 및 기존 AST 기록 재생을 계속 지원함 |

**판정 — 동결 유지(Keep Frozen)**: 4개 조건 모두 구체적 기준선 구현과 CI 게이트를 갖추었으나(조건 1·2 `test_independent_oracle.py`, 조건 3 `8bfbbea4..f9ff8c4e` 기록부, 조건 4 `MirReplSession`), 신규 독립 오라클이 향후 lowering 변경에 걸쳐 장기 관측 실적을 축적하는 동안 동결 집합의 저비용 lowering 이전 교차 검증 수단을 보존하기 위해 `compiler/prototype/typeck/engine_interpreter.cpp`(`4,727` LOC)는 즉시 제거 일정을 두지 않고 **동결 상태(`Keep Frozen`)를 유지**합니다.

- `CL-62`는 `salus run`, `salus test`, `salus repl`의 기본 엔진을 MIR VM으로 반영하며(`#610`, 게이트 2), `--engines=both`, `salus verify`, 명시적 `salus repl --engine ast`는 동결 이전 기능 집합에 대해 동결된 AST 엔진을 계속 사용합니다.
- 동결 코드에 불필요한 기계적 변경을 넣지 않기 위해 `tools/check_boundary.py`(`TCB_SOURCE_LINE_EXEMPTIONS`)에 `compiler/prototype/typeck/engine_interpreter.cpp`의 `#593` `2,500` LOC 모놀리스 상한 예외를 명시적으로 기록합니다.

## 5. 결과 및 알려진 한계

### 5.1 결과

- **긍정적 영향**: `#591`·`#592` 기간의 3중 기능 구현을 중단하고, 기본 MIR VM 실행(`#610`)과 사실 기반 엔진 보고(`#607`) 위에서 기존 언어 범위의 유일한 lowering 이전 교차 검증 비교를 보존하며, REPL 세션 바인딩을 깨뜨리지 않는 실행 전 `E_AST` fail-closed 거부를 보장합니다.
- **비용**: `engine_interpreter.cpp`(약 4.5k LOC)가 동결 비교 엔진으로 저장소에 남으며(동결 상태 동안 `#593`의 ~2,500 LOC 모놀리스 상한에서 명시적 예외 처리), 기여자는 동결 이후 기능 테스트에 `// engines: mir, native`와 손으로 계산한 기대 출력을 함께 유지해야 합니다.

### 5.2 알려진 한계

- **명시적 `--engine ast` REPL의 동결 유지**: `#591`, `#592`, `#629` 등 동결 이후 기능은 기본 `salus repl`(`--engine mir`)에서 대화형으로 실행할 수 있으며, 명시적 `salus repl --engine ast`는 비교용 동결 기능 집합으로 유지되어 커밋 전 `[E_AST]` 롤백으로 거부합니다.
- **lowering 이전 공유 계층의 공통 모드 한계**: AST 인터프리터는 **MIR lowering(`mir_lower.cpp`)에 대해서만** 독립적입니다. 파싱, 타입 검사, 상수 접기, 단위 환산, 협력 스케줄러는 MIR 경로와 공유하므로 그 공유 계층의 결함은 AST 비교로 드러나지 않습니다.
