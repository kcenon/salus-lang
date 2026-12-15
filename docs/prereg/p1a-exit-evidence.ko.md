# P1a 종료 판정 근거 모음 (이슈 #16)

> **언어**: [English](p1a-exit-evidence.md) | **한국어**

2026-12-07 기준 커밋 `75098fd`(macOS arm64, 직전 `143c62e`에서 갱신)에서 P1a 종료 판정에 필요한 동결 UI 세트 결과, 설계 예제 차단 원문 매핑, 위해 통제 23건의 검증 ID와 2차 분석 갱신, `CL-07`·`CL-12` 교차 검토 결과, 그리고 남은 미달 기준과 `kcenon` 최종 승인 체크리스트를 정리한다. [P1a 착수 판정](p1a-entry.md) · [22건 전수 대조표](p1a-doc-typecheck.ko.md#기준판eb01755-22개-차단-원문의-좌표단계기대-오류-대조-이슈-35) · [P0 위해 분석](../../spec/p0-hazards.md)

## 1. 동결된 P1a UI 세트 결과

`p1a-entry.md`에서 동결한 `tests/ui/p1a-baseline.json`의 소유권·단위·PHI·좌표계 4개 위반과 4개 수정 예를 현재 기준선(`75098fd`)에서 재확인했다.

| 영역 | 거부 사례 | 수정 예 | 결과 (`75098fd`) |
|---|---|---|---|
| 소유권 | 이동 후 사용 (`E_MOVE`) | 소유권 유지 수정본 | 통과 |
| 단위 | 차원 불일치 (`E_UNIT`) | 호환 단위 환산 수정본 | 통과 |
| PHI | 보호 값 보간 출력 (`E_PHI`) | 가명/허용 출력 수정본 | 통과 |
| 좌표계 | LPS·RAS 혼용 거리 (`E_SPACE`) | `Affine` 명시 변환 수정본 | 통과 |

재현 명령: `python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus DiagnosticsCatalog.test_p1a_ui_baseline` (통과, 0.037초).
추가 재현(`75098fd`): `python3 -IB tools/verify.py --fast` 통과(28개 빠른 단계 전부 통과, 검수 사례 `55/55` 통과, 95.7초; 28개 확장 단계는 `--fast` 제외) 및 `python3 -IB tests/claims/test_claims.py` 통과(4/4, 12.7초).

## 2. P1a 완료 이슈 및 문서 원문 매핑 (`#8`~`#11`, `#29`, `#33`~`#35`, `#92`, `#100`)

| 이슈 | PR | 내용 요약 | 연결 근거 |
|---|---|---|---|
| `#8`·`#15` | PR #110 | PACS `Scp.accept`·`Quarantine.put` 및 FHIR `v251::AdtA01` 문서 문맥 연결 | README 65:19 `E_BORROW` 일치, §6.2 90:10·§5.2 167:42 전진 |
| `#14` | PR #109 | `var`에 담긴 미사용 `Result`·소유 퓨처 재대입 거부 (`ANO-010`, `CL-08`) | `tests/claims/CL-08/` 9건 추가 |
| `#93`·`#96`·`#98` | PR #111 | §2.9·§2.10·§7.3 입력 문맥 연결 (`ANO-012` 접수) | `docs/prereg/p1a-doc-typecheck.md` |
| `#92` | PR #112 | 패턴 가드에서 대여한 스칼라 필드 역참조(`*measured`) | §2.6 첫 진단 `185:48` → `192:39` |
| `ANO-011` | PR #113 | 비동기 클로저 내 미선언 멤버 접근을 `E_NAME`으로 보고 | `test_diagnostics_catalog.py`, `test_compiler_examples.py` |
| `#9` | PR #114 | 메서드 인자 인라인 `move` 클로저 캡처·소유권 검증 | §5.2 MLLP 첫 진단 `136:21` → `144:21` |
| `#10` | PR #115 | 정수 범위 타입 외부 문자열 역직렬화 `T::from_str -> Result<T, ParseError>` | `tests/claims/CL-12/` (`OBSERVED`) |
| `#11` | PR #116 | 네이티브 워커(`spawn_parallel`) 경계의 `Send`/`Sync` 정적 검사 | `tests/claims/CL-07/` (`OBSERVED`) |
| `#33` | PR #117 | `Quantity` 컨셉 단위 다형 자유 함수 구현 및 P1a 폴백 대안 확정 | `docs/08-roadmap.md` §8.10, `test_diagnostics_catalog.py` |
| `#34` | PR #118 | `concept` 선언과 `impl Concept for Type` 제네릭 제약 검사 연결 | §2.7 첫 진단 `201:1` → `209:33` |
| `#29` | PR #119 | `#[derive(Clone)]` 최소 확장 경로·원문 위치 오류 연결·컴파일 시점 격리 | §6.1 첫 진단 `45:3` → `46:3`, `tests/unit/frontend.cpp` |
| `#100` | PR #120 | 수정 확인 대기 이상 9건(`ANO-001`·`002`·`005`~`011`) 종결 근거 대조표 | `docs/anomalies.md` (`kcenon` 종결 판정 대기) |
| `#35` | PR #121 | 기준판(`eb01755`) 22개 차단 원문의 현재 좌표·담당 단계·기대 오류 전수 대조 | `docs/prereg/p1a-doc-typecheck.md` |

전체 문서 감사 집계(`python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus`): `design syntax: 157/157 passed`, `accepted=114`, `expected-errors=15`, `blocked=20`, `diagnostic-mismatch=1`, `deferred=7`.

## 3. 위해 통제 23건의 검증 ID와 2차 분석 갱신

| 분류 | 위해 ID | 상태 | 검증 ID / 근거 | 담당 단계 |
|---|---|---|---|---|
| 실행 검수 통과 (13건) | `HZ-P0-01`~`HZ-P0-13` | 통과 (`verify.py --fast` 55/55, 수용 시나리오 160건) | `CL-03`·`04`·`05`·`06`·`08`·`11`·`12`·`19`, `case:*`, `tests/run/p0-*`, `tests/ui/p0-*` (`HZ-P0-11`에 `tests/claims/CL-12/` 역직렬화 경계 추가) | P1a (언어·시제품 통제 완료) |
| 단위 표시·입력 (1건) | `HZ-P0-14` | 설계 연결 (`design_only`) | `CL-23` (`med.units` 표시·입력 정책, 끝자리 0·앞자리 0·단위 없는 입력 거부) | P3 (`med.units`) · G3b 사용적합성 |
| 감사·네트워크·프로토콜·워크플로 (9건) | `HZ-P0-15`~`HZ-P0-23` | 설계 연결 (`design_only`) | `CL-09`·`10`·`21`·`28`·`29`·`30`·`50`·`51`·`53`·`55`·`56`·`78`, `spec/gateway-transitions.md` | P3 (`std.net`, HL7, FHIR, 감사) · P3b/G3b (DICOM, 게이트웨이) |

추가로 동시성 데이터 경쟁 통제(`CL-07`)는 이슈 #11에서 `s.spawn_parallel` 경계의 `Send`/`Sync` 정적 검사와 `tests/claims/CL-07/` 6건으로 연결했으며, 범위 타입 역직렬화(`CL-12`)는 이슈 #10에서 `T::from_str`과 `tests/claims/CL-12/` 5건으로 연결했다.

## 4. `CL-07`·`CL-12` 교차 검토 및 `spec/claims.md` 승격 권고안 (2026-12-07)

`OBSERVED` 상태인 두 주장에 대해 반례·경계 조건·변이 민감도를 기준판 `75098fd`에서 교차 검토했다. `spec/claims.md`의 상태 변경은 소유자(`kcenon`) 승인 후 반영한다.

| 주장 | 기존 시험 (`tests/claims/`) | 2026-12-07 교차 검토(반례·경계·변이) | 승격 권고 및 조건·한계 문구 |
|---|---|---|---|
| `CL-07` (`Send`/`Sync` 정적 검사) | `tests/claims/CL-07/` 6건 (AST/MIR/네이티브 통과) | 중첩 구조체 `&Outer { i: Inner { c: Cell<i32> } }` 공유 대여 거부(`E_TYPE`, non-`Sync`), 중첩 `Holder { a: Arc<Cell<i32>> }` 전송 거부(`E_TYPE`, non-`Send`) 확인. 검사 비활성화 시 `reject-*` 5건이 즉시 실패해 변이 탐지됨. | **조건부 "시험함(범위 명시)" 승격 권고**. 한계 문구: `task::scope`의 `spawn_parallel` CPU 워커 경계 정적 `Send`/`Sync` 검사 범위이며, `TSan` 계측 네이티브 실행(Linux x86-64 포함)은 미실행이고 `unsafe`·FFI 및 전체 다중 스레드 실행기의 건전성 증명이 아니다. |
| `CL-12` (범위 타입 역직렬화 및 코드 체계) | `tests/claims/CL-12/` 5건 (AST/MIR/네이티브 통과) | `Age = i32 in 0..=120` 경계 검증: `"0"`·`"120"` 수용, `"121"`·`"-1"`·`""`·`" 10 "`·`"+10"`·`"999999999999999999999"`(오버플로)·`"10a"` 거부 확인. **관측된 한계**: ① 선행 0(`"010"`)은 `10`으로 수용됨(선행 0 거부는 P3 `med.units` / `CL-23` 범위), ② 실수 범위 타입(`f32 in 0..=100`)의 `from_str`은 미지원(`E_TYPE: only supported for integer range types`). | **조건부 "시험함(범위 명시)" 승격 권고**. 한계 문구: 정수 범위 타입의 `new`·`of`·`from_str` 및 명목 코드 체계 혼용 거부 범위이며, 실수 범위 타입의 문자열 역직렬화, 일반 외부 포맷(JSON/HL7/DICOM) 역직렬화, 선행 0 거부는 범위 밖이다. |

## 5. P1a 종료 판정 현황, 미달 기준 및 `kcenon` 최종 승인 체크리스트

- **판정자**: 프로젝트 소유자 `kcenon` (로드맵 §8.3.3·§8.11).
- **현재 판정**: **승인 완료 — 프로젝트 소유자 `kcenon`이 2026-12-15(`develop` @ `fbf59ad`) P1a 종료를 승인했다; G1 관문 판정(`#17`, `#36`, `#101`)은 별도 진행한다.**
- **P1a 종료 승인 기록**: 승인자 `kcenon`, 승인일 `2026-12-15`, 기준 커밋 `develop` @ `fbf59ad`, 범위 `P1a 종료 완료; 이슈 #16·#100 종결; G1 관문 판정(#17·#36·#101) 및 P1b 착수는 별도.`
- **선결 요건 이행 현황 (2026-12-15 갱신)**:
  1. **이상 항목 종결 기록(`#100`)**: 2026-12-13 완료 — `kcenon`이 `ANO-012` 선택지 ①(`docs/02-syntax.ko.md` §2.9 바인딩 규칙 정합화)을 포함해 12개 전 항목(`ANO-001`~`ANO-012`)의 회귀 재확인과 공식 종결을 기록했다(`docs/anomalies.ko.md`).
  2. **주장 승격 결정**: 완료 — `CL-07`·`CL-12`를 포함해 시제품 범위 23개 주장이 `spec/claims.ko.md`에서 `status: evidenced`로 승격되었으며 `tests/claims/CL-*/evidence.json` 및 CI 워크플로에 연결되었다.
  3. **타깃 및 새니타이저 CI 검증**: Linux x86-64 ASan/UBSan, TSan(`prototype-tsan.yml`, `kcenon-tsan.yml`), MSan(`prototype-msan.yml`), G2/G3/G3b 동치 워크플로(`linux-x86-64-g2.yml`, `linux-x86-64-g3.yml`, `linux-x86-64-g3b.yml`)가 CI에서 상시 검증되며, 로컬 macOS 호스트의 Rust 7단계 미설치 생략은 `--full --json` 보고서에 명시적으로 기록된다.
  4. **사전 G1 기술 검증 요약 (Phase 1~3, 2026-12-15 갱신)**:
     - **Phase 1 (PR #394)**: 추적 중이던 `default.profraw` 제거 및 `*.profraw`/`*.profdata` 무시 규칙 추가, Re-Audit #12 잔여 Low 2건(`N12-L1` IPv6 대괄호 `Host` 및 IP 리터럴 SNI 생략, `N12-L2` SQLite `journal_state` 엄격 정수 저장 클래스·백엔드 파리티) 해소, 핵심 한·영 문서(`README`, `docs/guide/status`, `docs/prereg/p1a-exit-evidence`, `docs/08-roadmap`, `review/repository-analysis`) 동기화, `kcenon-live-link` macOS 러너 경합 완화 및 로컬 macOS arm64 ASan/UBSan 실링크(7/7) 검증 완료.
     - **Phase 2 (PR #395)**: AST·MIR VM·LLVM 네이티브·Native REPL 4경로에서 고정 배열 `[T; N]` 첨자 대입(`arr[i] = v`, 복합 대입 `op=`, `s.arr[i] = v`, 중첩 `mat[i][j] = v`) 및 COW/`RepeatArray` 확장·결정론적 `Owned` 소멸자·경계 패닉·ASan/UBSan 검증 구현, `f32` 범위 타입 `T::from_str` 지원, 동결 설계 문서 수정 없이 `tests/doc/test_compiler_examples.py` 노후 단언 5건 복구(`tests/doc` 119/119 통과), `docs/guide/status.{md,ko.md}` 동기화 완료.
     - **Phase 3 (PR #396, SOUP 및 G1 준비 검증)**: `tests/prototype/test_kcenon_live_link.py`에 오프라인 9개 저장소 `runtime/adapters/kcenon.lock.json` (`salus.kcenon.lock.v1`) 무결성 및 `--release` `main` 해석 검증 추가(`.github/workflows/prototype-regression.yml` 상시 회귀 편입) 및 `python3 -IB review/g1-hypothesis-a/investment_boundaries.py` 통과 확인 — 2026-12-15 `kcenon`이 P1a 종료를 승인했으며 G1 관문 판정(`#17`·`#36`·`#101`)을 앞두고 있다.
  5. **소유자 최종 승인 체크리스트**:
     - [x] `ANO-001`·`002`·`005`~`011` 심각도 확정 및 `종결` 기록 (`#100`, 2026-12-13 종결 완료)
     - [x] `ANO-012` 방향 확정 (선택지 ① `docs/02-syntax.ko.md` §2.9 바인딩 규칙 채택, 2026-12-13 종결 완료)
     - [x] `CL-07`·`CL-12`의 `spec/claims.ko.md` 승격 승인 (`Evidenced` 승격 완료; 총 23건 `Evidenced`)
     - [x] Linux x86-64 네이티브·새니타이저(`ASan`/`UBSan`/`TSan`/`MSan`) 및 G2/G3/G3b CI 검증 연결 및 로컬 Rust 미실행 단계 추적 확인
     - [x] P1a 종료 승인 및 G1 관문 판정(`#17`, `#36`, `#101`) 개시 서명 (2026-12-15 `fbf59ad` 기준 `kcenon` P1a 종료 승인 완료; G1 관문 판정 대기)
