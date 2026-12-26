# ADR-017: 실행 엔진 단일화 타당성 실사 (AST 인터프리터 vs. MIR VM)

> **Language**: [English](adr-017-execution-engine-consolidation.md) | **한국어**

- **상태**: 제안됨 (Step 1.5 조기 타당성 실사 — [#585](https://github.com/kcenon/salus-lang/issues/585), [#593](https://github.com/kcenon/salus-lang/issues/593); 이 PR에서 코드 삭제 없음)
- **일자**: 2026-12-27
- **기준 리비전**: `develop @ cc6e047f`
- **추적 이슈**: [#585](https://github.com/kcenon/salus-lang/issues/585), [#590](https://github.com/kcenon/salus-lang/issues/590), [#593](https://github.com/kcenon/salus-lang/issues/593)
- **번호 부여 참고**: 초기 계획 노트에서는 ADR-016으로 지칭되었으나, ADR-016은 이미 2026-12-21 스택리스 코루틴 런타임 표준화([#524](https://github.com/kcenon/salus-lang/issues/524))에 할당되었으므로 본 결정 기록에는 **ADR-017**을 부여합니다.

## 1. 배경 및 호출 지점 전수 실사

Phase 2B(`#590`: `i32` 기본 로컬 정수 추론, 통합 `&T`/`&mut T`, `fn` 포인터, 즉시 `.await`되는 `async fn(&mut self)`), Phase 2C(`#591`: 반복형 `Box<T>` drop, 중첩 `Vec<T>`, FFI 경계 `unsafe` 포인터, `JsonValue` DOM), Phase 3(`#592`: 힙 고정 `Secret<T>`, 기본 `Phi<T>`) 구현에 착수하기 전에, 컴파일러가 3개 실행 엔진(AST 인터프리터, MIR VM, LLVM 네이티브 AOT)을 계속 유지할지 아니면 [04 §4.2](../04-dual-execution.ko.md#42-왜-mir에서-갈라지는가)에 명시된 단일 MIR VM으로 동적 실행을 수렴할지 보수적으로 실사했습니다.

### 1.1 실행 계층 코드 규모 (`develop @ cc6e047f`)

| 구성 요소 | 경로 | 줄 수(LOC) | 코어 비중 | 현재 역할 |
|---|---|---:|---:|---|
| AST 참조 인터프리터 | `compiler/prototype/typeck/engine_interpreter.cpp` | 4,016 | 22.0% | 기본 `salus run`, 기본 `salus repl`(`ReplInterpreter`), `--engines=both`, AST 재생 |
| AST 인터프리터 헤더 | `compiler/prototype/typeck/engine_interpreter.hpp` | 34 | — | `ReplInterpreter` Pimpl 선언 |
| MIR lowering | `compiler/prototype/mir/mir_lower.cpp` | 3,523 | 19.3% | 검사 완료 AST/Sema 공통 lowering (`salus::mir::lower` 및 `lower_repl_cell`) |
| MIR VM | `compiler/prototype/mir/mir_vm.cpp` | 3,807 | 20.8% | `salus run --engine mir`, `--trace-mir`, `salus debug`, 핫 리로드, 네이티브·MIR 재생 |
| LLVM 백엔드 | `compiler/prototype/codegen/mir_llvm.cpp` | 6,916 | 37.9% | `salus build`, `salus run --engine native`, `emit-llvm`, 네이티브 REPL JIT 헬퍼 |
| **합계 (코어 `.cpp` 4개)** | **lowering + 3개 실행 백엔드** | **18,262** | **100.0%** | **REPL 세션을 호스팅하는 `engine.cpp`(2,093 LOC) 및 `cli/repl.cpp`(1,150 LOC) 별도** |

통합 타당성을 좌우하는 두 가지 핵심 사실이 확인되었습니다:

1. **개발·디버깅 도구는 이미 MIR VM 전용으로 동작 중**: `salus debug`(`mir_debug.cpp`), 라이브 핫 리로드(`mir_reload.cpp`), `--trace-mir`, 중단 기록(interrupted recording), 입력 경계 포함 기록은 이미 MIR VM에서만 실행되며 `--engine ast`를 명시적으로 거부합니다(`compiler/prototype/cli/main.cpp:1239-1255`, `:2135`). 네이티브·MIR 기록의 기본 재생 엔진도 이미 MIR VM입니다(`cli/main.cpp:1252`).
2. **`--engine native`용 REPL MIR lowering이 이미 존재**: `mir::lower_repl_cell(cell, analysis)`(`compiler/prototype/mir/mir_lower.cpp:3487-3521`)는 `module.repl_binding_outputs`를 포함해 단일 REPL 셀을 MIR 모듈로 lowering하며, `run_native_repl`(`compiler/prototype/cli/repl.cpp:576`)에서 사용 중입니다.

### 1.2 호출 지점·테스트·CI·문서 전수 목록

| 영역 | 실측 위치 (`develop @ cc6e047f`) | `engine_interpreter.cpp` 결합 내용 |
|---|---|---|
| CLI `salus run` 및 `replay` | `compiler/prototype/cli/main.cpp:461, 723, 766, 1252-1253, 1961, 1970-1977` | `Action::RunAst`가 `salus run` 기본값이며 `--explore-schedules`가 AST와 MIR로 분기; `salus replay`는 `r.mir \|\| r.native`가 아니면 AST 사용 |
| CLI `salus repl` 및 세션 호스트 | `compiler/prototype/cli/repl.cpp:1080`, `compiler/prototype/typeck/engine.cpp:1392`(`ReplSession::Impl`), `engine_interpreter.cpp:3955-3977`(`ReplInterpreter`) | 기본 대화형·파이프 REPL의 모든 셀을 `ReplInterpreter`로 실행; `--engine native`는 `lower_repl_cell`(`cli/repl.cpp:576`)로 복사 가능 바인딩만 지원 |
| CLI `salus test` 및 `--engines=both` | `compiler/prototype/cli/cli_test.cpp:180-185, 592, 791-828` | `parse_cli_engines("both")`가 `{ast=true, mir=true, native=true}`(3개 엔진 전체)로 확장되며 `exercise()`가 AST-MIR-네이티브 결과를 대조 |
| 기록 드라이버 | `compiler/prototype/cli/cli_recording.cpp:515` | AST 실행 기반 기록에 `detail::execute_checked` 호출 |
| C++ 단위 테스트 | `tests/unit/frontend.cpp` (`salus::execute` / `detail::execute_checked` 9곳) | 검사 완료 프로그램의 AST 실행과 MIR VM 결과를 직접 비교 |
| Claim 검증 하네스 | `tests/claims/test_claims.py` (`PROMOTED` 15개 항목, `CL-62` 포함) | 정적 거부 및 정상 실행 검증 모두 `for engine in ("ast", "mir"):`로 고정 실행 |
| G2 교차 검증 하네스 | `tests/g2/test_engines.py`, `tests/g2/test_engine_parity.py` (`ENGINES = ("ast", "mir", "native")`) | 3개 엔진의 stdout, stderr `audit:`, 종료 코드, `--trace-tasks` 일치 여부 검증 |
| 교차 검증 퍼저 | `tests/fuzz/differential/ast_vs_mir_fuzz.cc`, `mir_vs_llvm_fuzz.cc:239`, `test_differential_parity.py` | AST vs. MIR(및 AST vs. MIR vs. C++ 오라클 vs. LLVM) 비교 |
| 프로토타입 CLI·예제 스위트 | `tests/prototype/test_cli.py` (`ast` 307건, `engine` 471건), `test_examples.py` (50), `test_declarative_sal_runner.py` (56), `tests/doc/test_compiler_examples.py` (48), `test_cli_contract.py` (36), `tests/prototype/golden/usage.txt` | 기본 `salus run`, 명시적 `--engine ast`, REPL 동작, `--help` 출력 골든 검증 |
| CI 및 빌드 타깃 | `compiler/prototype/Makefile:140, 148-149`, `.github/workflows/{ci-matrix,prototype-regression,release-multiplatform,fuzz-nightly,linux-x86-64-g2,linux-arm64-target-approval,macos-arm64-target-approval}.yml` | `salus test --engines=both`, `--engine ast` 스모크 검증, `diff_ast_mir` libFuzzer 타깃 실행 |
| 한영 문서 및 다이어그램 | `docs/`·`spec/` (**112**개 파일 일치 — 과거 `docs/prereg/` 기록 및 SVG 다이어그램 6쌍 포함) | 3개 실행 엔진, `salus run` AST 기본값, `--engine ast`, `CL-62` AST+MIR 문구 기술 |

## 2. `salus repl` MIR VM 이관 정량 비용 산출

`ReplInterpreter`를 대체하려면 단발성 `mir::run`을 넘어 세션 수명 동안 상태를 유지하는 기능이 MIR VM에 필요합니다. `mir::lower_repl_cell`(`mir_lower.cpp:3487-3521`)과 `ReplCellRollback`(`engine.cpp:1443-1555`)이 이미 프론트엔드·lowering 기반을 제공하고 있으며, 추가 작업은 `mir_vm.cpp`, `mir_lower.cpp`, `cli/`에 집중됩니다.

| 작업 항목 | 주요 변경 파일 | 예상 변경량 (LOC) | 기술 리스크 및 실패 양상 | 테스트·스위트 영향도 |
|---|---|---:|---|---|
| **세션 지속 VM 값 저장소 및 RAII 소유권 테이블** | `mir/mir_vm.cpp`, `mir/mir.hpp` | 250–350 | **중상**: 셀 간 소유·이동 전용 값 유지, `close_cell_scope()` 역순 소멸자 실행, `abandon_after_panic()` 정리가 `ReplInterpreter`와 동일함을 보장 | `tests/prototype/test_cli.py` REPL 소유·drop·패닉 케이스 |
| **증분 셀 lowering 및 바인딩 출력 정리** | `mir/mir_lower.cpp`, `typeck/engine.cpp` | 100–150 | **중**: `LetElse` 다중 바인딩, 이동 후 툼스톤 슬롯, 셀 추가 클로저·메서드 특수화, `ReplCellRollback`과의 원자적 롤백 정렬 | REPL `:type`, `:own`, `let ... else`, 지역 구조체 테스트 |
| **지속형 협력 스케줄러(`coop::Scheduler`) 및 async 셀** | `mir/mir_vm.cpp`, `typeck/engine.cpp` | 150–200 | **중상**: 비동기 `<repl>` 셀 실행 간 가상 시계 연속성, `IoReactor`·채널 상태, `:trace on\|off` 태스크 로그 유지 | `test_cli.py`의 async REPL·가상 시계·`:trace` 테스트 |
| **보호 값 마스킹(`CL-46`) 및 결과 포매팅 일치** | `mir/mir_vm.cpp`, `cli/repl.cpp` | 100–150 | **중하**: 직렬화 전 `str`, `Phi<T>`, `PatientId`, 향후 `Secret<T>` 마스킹 및 `<Type>`·단위·`Point3` 출력 형식 일치 | REPL 마스킹 출력 및 진단 위치 검증 |
| **소계: `MirReplSession` 코어** | **컴파일러 MIR + typeck REPL 호스트** | **600–900** | **전체 중상** (전환 전 동치 테스트 검증 뒤 활성화 가능) | 기존 REPL 테스트 100% 회귀 없이 통과 필수 |
| **CLI·하네스·퍼저·Claim·문서 전환** | `cli/{main,repl,cli_test,cli_recording}.cpp`, `tests/`, `docs/` | C++ 400–600 + 테스트·문서 갱신 | **중**: `--engine` CLI 계약, `test_cli.py` AST 케이스, `frontend.cpp`(9곳), `CL-62`, CI 워크플로, 한영 문서 일괄 정합성 | 테스트 약 10개 파일, CI 워크플로 7개, `CL-62`, 활성 `docs/` 및 SVG 6쌍 |

## 3. 대안 비교 (선택지 A vs. 선택지 B)

Phase 2B–4(`#590`–`#593`) 진입 시점의 선택지는 크게 두 가지입니다:

- **선택지 A — MIR VM 단일화 및 `engine_interpreter.cpp` 은퇴**: `salus run` 기본값과 `salus repl`을 MIR VM으로 이관하고 `--engines=both`를 MIR vs. 네이티브 2-엔진 비교로 전환하며, 독립 MIR 검증기(`mir::verify`)를 도입하고 `CL-62`를 갱신한 뒤 `engine_interpreter.{hpp,cpp}`(4,050 LOC)를 제거합니다.
- **선택지 B — `engine_interpreter.cpp`를 제한된 교차 검증 오라클로 유지**:
  - *세부안 B1 (`#590`–`#592` 전체에 걸친 3-엔진 완전 동치 유지)*: 일반 `&T`/`&mut T` reborrow, `fn` 포인터, 즉시 `.await` `async fn(&mut self)`, 반복형 `Box<T>` drop, 중첩 `Vec<T>`, `unsafe` 원시 포인터, `JsonValue`, 힙 고정 `Secret<T>`을 MIR lowering·MIR VM·LLVM뿐 아니라 AST 인터프리터에도 중복 구현합니다.
  - *세부안 B2 (safe 하위 집합 한정 교차 검증 오라클 유지 후 `#593`에서 은퇴)*: `#590`–`#592` 동안 기존 safe 하위 집합 동치만 유지하고 미지원 신규 시스템 프리미티브는 AST에서 fail-closed 거부하며, Phase 4(`#593`)에서 완전 이관·삭제합니다.

| 비교 항목 | 선택지 A: MIR VM 단일화 및 AST 은퇴 | 선택지 B1: 전체 3-엔진 동치 유지 | 선택지 B2: `#590`–`#592` 제한 유지 후 `#593` 은퇴 |
|---|---|---|---|
| **Phase 2B–3 (`#590`–`#592`) 구현 비용** | **최소**: 신규 포인터·reborrow·`async &mut self`·`Box`·`Secret`용 폐기 예정 AST 코드 약 1,200–1,800 LOC 회피(이관 비용 1,000–1,500 LOC 선투자) | **`bus factor = 1` 조건에서 지속 불가**: 모든 언어 기능을 AST·MIR VM·LLVM 3벌 구현·디버깅 | **중간 선지연·후반 이관**: fail-closed로 신규 AST 코드는 피하지만 REPL·CLI 이관 비용을 `#593`에서 그대로 지불 |
| **TCB 및 모놀리스 규모 (`#593`)** | **최선**: `4,050 LOC` 제거(실행 계층의 `-22.0%`), `mir_vm.cpp`(현 3,807 LOC) + `mir_lower.cpp` + `mir_llvm.cpp`만 유지 | **최악**: 4,016+ LOC 모놀리스가 영구 잔존하며 5,500+ LOC 이상으로 비대화 | **`#593` 시점에 선택지 A와 동일** |
| **`CL-02` 공통 모드 lowering 결함 리스크** | **보완 없이는 상승**: AST vs. MIR 비교가 `mir_lower.cpp` 공통 결함을 검출해 왔으므로, AST 은퇴 시 `mir::verify`(약 350–500 LOC) + 외부 인간·UCUM·`mir_vs_llvm_fuzz.cc` C++ 오라클 유지 필수 | **AST 오라클 보존**, 단 3-엔진 불일치 디버깅이 검토 역량 잠식 | **과도기 완충**: `#590` 수치 추론·`#591` 동안 AST 오라클을 유지하다 `#593`에서 `mir::verify`로 대체 |
| **`CL-62` (`증거 확보`) 및 CLI 계약 영향** | `spec/claims.{md,ko.md}`의 `CL-62` 문구, `tests/claims/test_claims.py`(`("ast", "mir")` → `("mir",)`), `CL-62/evidence.json`, `--engine` 골든 출력 및 활성 문서 갱신 필요 | 변경 없음 | `#590`–`#592` 동안 유지 후 `#593`에서 일괄 갱신 |
| **`04 §4.2` ("왜 MIR에서 갈라지는가") 정합성** | **100% 일치**: 설계 문서와 동일하게 검증 완료 MIR에서 실행 분기([04 §4.2](../04-dual-execution.ko.md#42-왜-mir에서-갈라지는가)) | 영구적 구조 괴리(문서는 MIR 분기, 구현은 3-엔진) | `#593`에서 설계 문서의 2-엔진 구조로 수렴 |

## 4. 제안 결정 및 단계별 이관 게이트

### 4.1 권고 결정

**선택지 A(MIR VM 동적 실행 단일화 및 `engine_interpreter.cpp` 은퇴)**를 권고합니다. `bus factor = 1` 환경에서 `#590`·`#591`·`#592`의 모든 신규 메모리·비동기·보안 기능을 3개 실행 엔진에 중복 구현하는 비용이 과도하며, 이미 디버거·핫 리로드·트레이스·재생 경로는 MIR VM 단독으로 수렴한 반면 `salus run`/`salus repl`만 [04 §4.2](../04-dual-execution.ko.md#42-왜-mir에서-갈라지는가) 설계와 어긋나 있기 때문입니다.

단, `mir_lower.cpp`의 공통 모드 결함을 감시할 **보완 장치 없이 AST 인터프리터를 삭제하면 [`CL-02`](../../spec/claims.ko.md)(`시험함`, 표본 상한) 근거가 약화**되므로, 선택지 A는 아래 **4개 필수 검증 게이트** 통과를 조건으로 합니다:

1. **게이트 1 — 독립 MIR 검증 패스(`CL-02` 공통 모드 결함 대책)**:
   - `compiler/prototype/mir/mir_verify.cpp`(약 350–500 LOC)를 추가해 `mir::lower` 직후, `mir_vm` 및 `mir_llvm` 진입 직전에 무조건 실행합니다.
   - 슬롯 타입 정합성, CFG 도달·분기 유효성, 초기화 전 읽기 부재, 정상·패닉 경로의 move/drop 균형, 미변환 임시 노드 부재를 검사합니다.
   - 사람이 작성한 기대값 스위트(`tests/run`, `tests/claims`), `tests/fuzz/differential/mir_vs_llvm_fuzz.cc`의 독립 C++ 산술·참조 오라클, M1 UCUM 유리수 오라클([08 공통 모드 결함](../08-roadmap.ko.md#공통-모드-결함))을 상시 유지합니다.
2. **게이트 2 — `MirReplSession` 기능 및 동치 완성**:
   - `mir_vm.cpp`·`mir_lower.cpp`·`engine.cpp` 전반에 약 600–900 LOC 규모의 영속 MIR VM REPL 세션을 구축해 소유·이동 전용 바인딩, `LetElse`, async 셀, 가상 시계 연속성, `:trace`, `:own`, `:type`, `:reset`, `:load`, 패닉 unwinding 후 등록 누수 0건, `CL-46` 마스킹을 모두 지원합니다.
   - 기존 REPL 테스트 100% 통과(단언 완화 금지)를 병합 조건으로 둡니다.
3. **게이트 3 — CLI·교차 검증 퍼징·`CL-62`·문서 전환**:
   - `salus run` 기본값을 MIR VM으로 전환하고 `salus test --engines=both`(`parse_cli_engines`)가 MIR VM vs. LLVM 네이티브를 대조하도록 바꿉니다. `tests/unit/frontend.cpp`(9곳)와 `tests/fuzz/differential/`(`mir_vs_llvm_fuzz.cc` + 독립 C++ 오라클)을 이관하고, `spec/claims.{md,ko.md}`(`CL-62`), `tests/claims/test_claims.py`, `tests/claims/CL-62/evidence.json`을 갱신·재검증합니다.
   - 과거 `docs/prereg/` 및 `docs/anomalies.*` 기록은 역사적 스냅샷으로 보존하고, 활성 `docs/` 및 6쌍의 SVG 다이어그램을 2-엔진 검증 완료 MIR 구조로 갱신합니다.
4. **게이트 4 — 엔진 삭제 및 `#593` TCB 마감**:
   - `engine_interpreter.{hpp,cpp}`(4,050 LOC)를 삭제하고 `Action::RunAst`를 제거하며(과도기에는 `--engine ast` 입력 시 명확한 안내와 함께 fail-closed 종료), `mir_vs_llvm`으로 대체된 `diff_ast_mir` CI 구성을 정리한 뒤 `#593` `review/quality/` 스냅샷에 축소된 TCB 지표를 반영합니다.

### 4.2 실행 순서 유의사항 (`제안됨` 상태 유지 동안)

본 ADR은 **어떠한 코드 변경이나 삭제도 수행하지 않으며** 소유자 승인 및 로드맵 실행 순서 확정 후 적용합니다:

- **선행 전환 경로**: `#590` 전에 게이트 1–4를 실행하면 Phase 2B(`IntVar`, `&T`/`&mut T`, `fn` 포인터, `async &mut self`), Phase 2C(`Box<T>`, 중첩 `Vec<T>`, 원시 포인터, `JsonValue`), Phase 3(`Secret<T>`, `Phi<T>`)을 모두 `typeck` + `mir_lower` + `mir_vm` + `mir_llvm`에만 구현할 수 있습니다.
- **이연 전환 경로 (제한적 B2)**: `#590`을 먼저 진행할 경우에는 기존 3-엔진 테스트 및 safe 하위 집합 AST 동치를 유지하면서 미지원 신규 시스템 프리미티브는 AST 경계에서 `[E_RUNTIME]`로 fail-closed 거부([04 §4.4.2](../04-dual-execution.ko.md#442-혼합-실행mixed-mode)의 `extern "C"` 정책과 동일)한 뒤, Phase 4(`#593`) 시작 시 게이트 1–4를 실행합니다. 특히 `#590` Part 1/2의 함수 스코프 정수 추론은 `typeck`(`analysis.exprs`) 단계에서 리터럴 타입을 확정하므로, AST 인터프리터에 추가 부담을 거의 주지 않습니다(핵심 부담은 `#590` Part 2/2와 `#591`).

## 5. 결과 및 재검토 기준

### 5.1 예상 결과

- **긍정적 영향**: `4,050 LOC`(실행 계층의 `22.0%`) 제거, Phase 2B–3 기간의 3-중 구현 드리프트 해소, `salus run`·`salus repl`·`salus debug`·`salus replay`의 단일 검증 완료 IR 실행 통합, Phase 4(`#593`) TCB 감사 표면 축소.
- **비용·부정적 영향**: `mir_verify.cpp` + `MirReplSession` + CLI/테스트 전환에 선행 `~1,000–1,500 LOC` 공수가 필요하며, lowering 이전 단계의 AST 참조 엔진이 사라지므로 `CL-02` 공통 모드 리스크를 `mir::verify`와 외부 오라클로 보전해야 하고, `CL-62` 및 활성 문서·CI의 동시 갱신이 요구됩니다.

### 5.2 재검토 트리거

게이트 1–2 구현 도중 다음 조건 중 하나라도 발생하면 본 결정을 재검토해 제한적 AST 오라클(선택지 B2) 유지를 검토합니다:

1. `MirReplSession`이 `mir_vm.cpp`의 결정적 실행 모델에 침습적 분기를 강제해 모놀리스 분할(`#593`) 이전 감사 가능성을 해칠 때.
2. `mir::verify` 도입 과정에서 `#590`–`#591` lowering의 구조적 불일치가 반복 관찰되어 AST 참조 인터프리터가 선행 결함을 직접 포착해야 할 때.
3. 일정상 REPL 이관의 ASan/UBSan·동시성 검증을 완료하기 전에 `#590`(`i32` 기본값 및 `&T`/`&mut T`) 착수가 우선될 때.
