# P2·G2 네이티브 수명 계약 검수 및 Linux x86-64 의미 일치 동결 명세 (이슈 #43, #19, #13)

> **언어**: [English](g2-native-freeze.md) | **한국어**

2026-12-07 기준 커밋 `75098fd`에서 네이티브 LLVM 백엔드·런타임 수명 계약 검수(`#43`), Linux x86-64 정식 타깃 G2 의미 일치 동결 명세·CI 파이프라인(`#19`), 그리고 `ANO-004`(`#13`) 계측 네이티브 16건 재실행 절차를 정리한다.

## 1. LLVM 백엔드·네이티브 런타임 수명·언와인드 검수 (`#43`)

`compiler/prototype/mir_llvm.cpp` 및 `native_owned.cpp`, `native_tasks.cpp`, `native_object.cpp` 검수 결과:
- **역순 소멸 및 단일 해제**: `salus_owned_drop`은 `std::unique_ptr<Object>`로 소유권을 인수해 정상 반환·패닉 언와인드 어느 경로에서도 객체당 1회만 소멸자를 호출한다.
- **이중 패닉 즉시 정지**: `native_owned.cpp:33`에서 `unwinding()` 중 2차 패닉 발생 시 `double panic while unwinding`을 기록하고 즉시 종료한다(`CL-34`).
- **비동기 타임아웃 취소 정리**: `task::timeout_at` 만료 시 취소된 자식 태스크의 `Handle` 소멸자가 1회 실행되며 ASan/UBSan 오류가 0건임을 `tests/g2/test_native_lifecycle_asan.py`로 고정했다.

## 2. G2 MIR·네이티브 의미 일치 동결 명세 (`#19`)

| 기준 항목 | 고정 대상 | 비교 방법·원시 비트 관측 | 제외 근거 |
|---|---|---|---|
| 고정 사례 16건·관측 지점 24개 | `review/g2-coverage/plan.json`, `review/g2-coverage/sources/` | `measure.py`로 MIR VM과 네이티브 실행의 stdout·stderr·진단 위치·종료 코드 대조 | 없음 (전수 포함) |
| 단위 환산·정적 거부 398건 | `review/m1-units/rehearse.py --engines both` | 독립 유리수 UCUM 오라클 기준 `f64` 88건·정적 거부 310건(원시 binary64 반올림 대조) | 정수 환산·HU(G3b) 별도 범위 |
| 차등 엔진 시험 108건 | `tests/g2/test_engines.py` | MIR·네이티브 출력·종료 코드·진단·실행 기록 대조 | 호스트 의존 항목은 명시 skip |

## 3. Linux x86-64 정식 타깃 실행 및 `ANO-004` (`#13`) 결과

- **Linux x86-64 CI 정식 실행 완료 (2026-12-10, run `48285360398`)**: `.github/workflows/linux-x86-64-g2.yml`(`ubuntu-latest` x86-64, Linux `7.0.0-1020-azure`, `16366632 KiB` RAM, `Ubuntu clang version 21.1.8`, `Python 3.14.4`)에서 기준 커밋 `e6a359b73f98406d8c603bf03cc99f4c38480786`의 일반·계측 빌드와 단위 오라클을 전수 실행했다.
  - **일반 ELF (`#19`)**: `16/16` 사례 `scalar-match`, `24/24` 관측 지점 하한 충족, `unmeasured=[]`, `floor_failures=[]` ([normal.json](../../review/g2-coverage/evidence/e6a359b-linux-x86-64/normal.json)).
  - **계측 ELF (`#13`, `ANO-004`)**: LLVM ASan + 런타임 ASan/UBSan으로 `16/16` 사례 `scalar-match`, `24/24` 관측 지점 하한 충족, 새니타이저 오류 0건 ([sanitized.json](../../review/g2-coverage/evidence/e6a359b-linux-x86-64/sanitized.json)).
  - **UCUM 독립 오라클 (`#19`)**: `398/398` (`convert=88`, `dimension=302`, `precision=3`, `absolute-required=5`), `mir=398`, `native=398`, `failures=[]` ([unit-oracle-398.json](../../review/g2-coverage/evidence/e6a359b-linux-x86-64/unit-oracle-398.json)).
  - **수명·엔진 차등 시험 (`#43`, `#19`)**: `tests/g2/test_native_lifecycle_asan.py` 및 `tests/g2/test_engines.py` Linux x86-64 CI 통과.
- **계약 검증 자동화**: `tests/g2/test_g2_evidence_contract.py`가 저장된 Linux x86-64 원자료와 매 CI 실행 산출물(`--check-dir artifacts/g2-linux-x86-64`)에서 `16/16`·`24/24`·`398/398` 충족을 자동 검증한다.
- **재현 명령 (Linux x86-64 러너)**:
  ```sh
  make -C compiler/prototype -j$(nproc) CXX=clang++
  make -C compiler/prototype sanitized-runtime -j$(nproc) CXX=clang++
  python3 -IB review/g2-coverage/measure.py --salus compiler/prototype/build/salus --sanitize-native
  python3 -IB review/m1-units/rehearse.py --engines both
  python3 -IB tests/g2/test_g2_evidence_contract.py -v
  ```
- `docs/prereg/g2-coverage.md`와 `docs/anomalies.md`의 `ANO-004` 기록을 위 원자료와 연결했으며, `ANO-004` 공식 종결(`2026-12-13`) 및 G2 관문 서명(`2026-12-17`)은 아래 §4에 기록했다.

## 4. G2 검증 게이트 소유자 서명 및 P1b/P2 종료 승인 (2026-12-17, 결정 #22)

- **서명자**: `kcenon` (G1 계속 결정 #21 이후 P1b/P2 종료 및 G2 관문 사후 승인)
- **기준 시각 (UTC) 및 커밋**: `2026-12-17T10:36:48Z`, `develop` @ `8cb8c74`

| G2 통과 기준 (§8.3.3) | 검증 근거 요약 | 판정 (`kcenon`) |
|---|---|---|
| G2 ① 동결 시험 세트 및 커버리지 하한 불일치 0건 | Linux x86-64 CI `normal.json`: `16/16` `scalar-match`, 관측 지점 `24/24` 하한 충족 (run `48285360398`, `tests/g2/test_g2_evidence_contract.py`) 및 차등 엔진 시험 `108`건 (`tests/g2/test_engines.py`) | **통과** |
| G2 ② 공통 결함 완화: 독립 UCUM 오라클(`f64` 398건 이상) | `unit-oracle-398.json`: `398/398` (정상 환산 `88`건 + 정적 거부 `310`건), `mir`·`native` 양쪽 불일치 `0`건 | **통과** |
| G2 ③ ASan 계측 네이티브 unsafe 경로 오류 0건 | Linux x86-64 CI `sanitized.json`: `16/16` `scalar-match`, `24/24` 하한 충족, 새니타이저 오류 `0`건 (LLVM `-fsanitize=address` + 런타임 ASan/UBSan); `ANO-004`는 `2026-12-13` `kcenon` 공식 종결 확인 (`docs/anomalies.md`) | **통과** |
| G2 ④ 비교 범위 제외 검토·근거·결정 기록 | §2에 제외 근거 고정 (정수 단위 환산 및 CT HU는 별도/G3b 범위로 분리, 호스트 의존 항목 명시 건너뛰기); MIR 명령 커버리지 대조는 [g2-mir-inventory.ko.md](g2-mir-inventory.ko.md)에 추적 | **통과** |

- **P1b/P2 부속 확인 사항**:
  - P1b 개발 도구 및 VS Code `0.39.0` `.vsix` 패키징(`darwin-arm64`·`linux-x64`) 검증 완료 ([p1b-tooling-checklist.ko.md](p1b-tooling-checklist.ko.md)).
  - 컴파일러 코어 Python 무의존 경계 확정(`PR #420`, `tools/check_boundary.py`) 및 비-v1 `Linux-aarch64` 타깃 승인 근거 아카이브(`PR #447`, v1 Linux x86-64 G2 기준선 외 v1.1 후보 자료).
- **최종 판정 (`kcenon`)**: `[x] P1b 종료·P2 종료 및 G2 통과 (P3 진입)` — [docs/08-roadmap.ko.md](../08-roadmap.ko.md#815-결정-기록) **결정 #22**로 기록함.
