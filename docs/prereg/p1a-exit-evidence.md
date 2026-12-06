# P1a 종료 판정 근거 모음 (이슈 #16)

2026-12-06 기준 커밋 `143c62e`(macOS arm64)에서 P1a 종료 판정에 필요한 동결 UI 세트 결과, 설계 예제 차단 원문 매핑, 위해 통제 23건의 검증 ID와 2차 분석 갱신, 그리고 남은 미달 기준과 판정자를 정리한다. [P1a 착수 판정](p1a-entry.md) · [22건 전수 대조표](p1a-doc-typecheck.md#기준판eb01755-22개-차단-원문의-좌표단계기대-오류-대조-이슈-35) · [P0 위해 분석](../../spec/p0-hazards.md)

## 1. 동결된 P1a UI 세트 결과

`p1a-entry.md`에서 동결한 `tests/ui/p1a-baseline.json`의 소유권·단위·PHI·좌표계 4개 위반과 4개 수정 예를 현재 기준선(`143c62e`)에서 재확인했다.

| 영역 | 거부 사례 | 수정 예 | 결과 (`143c62e`) |
|---|---|---|---|
| 소유권 | 이동 후 사용 (`E_MOVE`) | 소유권 유지 수정본 | 통과 |
| 단위 | 차원 불일치 (`E_UNIT`) | 호환 단위 환산 수정본 | 통과 |
| PHI | 보호 값 보간 출력 (`E_PHI`) | 가명/허용 출력 수정본 | 통과 |
| 좌표계 | LPS·RAS 혼용 거리 (`E_SPACE`) | `Affine` 명시 변환 수정본 | 통과 |

재현 명령: `python3 -IB tests/prototype/test_diagnostics_catalog.py compiler/prototype/build/salus DiagnosticsCatalog.test_p1a_ui_baseline` (통과, 0.037초).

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

## 4. P1a 종료 판정 현황, 미달 기준 및 판정자

- **판정자**: 프로젝트 소유자 `kcenon` (로드맵 §8.3.3·§8.11).
- **현재 판정**: **종료 판정 대기 (미종결)**.
- **미달 및 남은 요건**:
  1. **이상 항목 종결 기록(`#100`)**: `ANO-001`·`002`·`005`~`011`의 `kcenon` 종결 기록, `ANO-008`~`011`의 별도 세션 독립 재확인, `ANO-012`(`FnMut` `let` 바인딩 규칙)의 설계·구현 선택 판정이 필요하다.
  2. **주장 승격 결정**: `OBSERVED` 상태의 `CL-07`·`CL-12`에 대한 별도 교차 검토와 `spec/claims.md`의 "시험함" 승격 여부 결정이 필요하다.
  3. **미실행 환경 검증**: 현재 로컬 머신(macOS arm64)에는 Rust 툴체인(`cargo`·`rustc`)과 정식 타깃 Linux x86-64가 없어 `tools/verify.py --full`의 Rust 7단계(`rust`, M2 4단계, `comparison`, `pilot`)와 Linux x86-64 네이티브·새니타이저 확인은 CI/Linux 환경에서 보완해야 한다.
  4. **소유자 최종 승인**: 위 항목을 대조한 `kcenon`의 P1a 종료 승인 기록이 완료되면 P1a를 종결하고 G1 관문 판정(`#17`, `#36`, `#101`)으로 넘어간다.
