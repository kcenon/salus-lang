# P2·G2 네이티브 수명 계약 검수 및 Linux x86-64 의미 일치 동결 명세 (이슈 #43, #19, #13)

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

## 3. Linux x86-64 정식 타깃 실행 및 `ANO-004` (`#13`) 상태

- **로컬 환경(macOS arm64) 미실행 사유**: 현재 작업 호스트는 macOS arm64이므로 Linux x86-64 정식 타깃 ELF 및 Linux x86-64 `ANO-004` 계측 16건은 **로컬에서 미실행**이며 통과로 간주하지 않는다.
- **자동화 CI 파이프라인**: `.github/workflows/linux-x86-64-g2.yml`(`ubuntu-latest` x86-64, 충분한 메모리로 QEMU OOM 회피)에 일반 16건, `--sanitize-native` 16건(`#13`), 398건 단위 오라클(`#19`), `#43` ASan 수명 회귀 시험과 아티팩트 업로드를 연결했다.
- **재현 명령 (Linux x86-64 러너)**:
  ```sh
  make -C compiler/prototype -j$(nproc) CXX=clang++
  make -C compiler/prototype sanitized-runtime -j$(nproc) CXX=clang++
  python3 -IB review/g2-coverage/measure.py --salus compiler/prototype/build/salus --sanitize-native
  python3 -IB review/m1-units/rehearse.py --engines both
  ```
- Linux x86-64 CI 실행 원자료가 확보되면 `docs/prereg/g2-coverage.md`와 `docs/anomalies.md`의 `ANO-004` 상태를 `kcenon` 검토 후 갱신한다.
