# Salus 저장소 분석

> **언어**: [English](repository-analysis.md) | **한국어**

후속 점검은 [2026-12-15에 확인한 문제와 개선 계획, `d41e7d1`까지의 측정 결과](quality/quality-d41e7d1.ko.md)를 참고한다.

2026-12-06, `develop`의 `eb01755` 기준의 시점 기록이다. 앞선 판은 2026-11-25 `main`의 `5003b86` 기준이었고, 그 뒤 주장 11개를 "시험함"으로 올린 것과 처리계 품질 도구(커버리지, 변이, 수용 시나리오, 지표 수집)를 더한 것이 가장 큰 변화다. 시험은 macOS arm64에서 돌렸다. 이 기계에는 Rust 도구 체인이 없어 Rust가 필요한 단계는 실행하지 않았다. 수치의 원자료는 [품질 지표 기준선 `eb01755`](quality/quality-eb01755.md)에 있다.

> [!NOTE]
> **시점 스냅샷 안내**: 이 문서는 2026-12-06(`eb01755`) 시점의 측정 기록을 보존한다. 이후 트랙에서 `engine.cpp`가 `engine_checker*.{hpp,cpp}` 및 `engine_interpreter.cpp`로 모듈화(~5.4만 줄)되었고, `stdlib/salus/` 23개 모듈과 `runtime/abi/` C99 심 및 `kcenon` C++20 어댑터가 추가되었으며, 주장 **23건의 `Evidenced` 승격**과 이상 **12건(`ANO-001`–`ANO-012`) 전수 공식 종결**이 완료되었다. 최신 상태는 [현재 상태](../docs/guide/status.ko.md)와 [P1a 종료 판정 근거](../docs/prereg/p1a-exit-evidence.ko.md)를 참고하며, 아래 구조 표의 소스 링크는 분할된 최신 파일 경로로 갱신했다.

## 현재 단계

Salus는 의료 시스템을 첫 대상으로 삼는 안전 우선 시스템 언어다. 설계 초안 v0.1.6과 동작하는 시제품이 있다. 공식 진행 단계는 타입과 단순 대여를 다루는 P1a다. G0 통과와 P0 완료가 기록되어 있으며, 다음 관문인 G1의 통과 기록은 없다. 주장 대장에 등록된 78개 항목 가운데 11개가 범위를 적은 "시험함"이고 67개는 "설계만"이며 "증거 있음"은 없다. 열린 이슈는 99건(#8~#106)이고 그중 P1a 마일스톤이 16건이다. [현재 상태](../docs/guide/status.ko.md#한-줄-요약) · [로드맵](../docs/08-roadmap.ko.md#다음-세션에서-이어갈-위치) · [주장 대장](../spec/claims.md) · [단계별 이슈 #32](https://github.com/kcenon/salus-lang/issues/32)

## 구현 구조

| 계층 | 구현 |
|---|---|
| 프런트엔드 | C++20 파서와 모듈 연결기가 `.sal` 소스를 AST로 만든다. `Checker`가 이름·타입·효과를 해석하고 이동 검사를 호출한다. 분석 결과는 AST 실행과 MIR 생성 양쪽에서 쓰인다. [CLI 진입](../compiler/prototype/cli/main.cpp) · [타입 검사](../compiler/prototype/typeck/engine_checker.hpp) · [이동 검사](../compiler/prototype/typeck/ownership.cpp) |
| 실행 | AST 인터프리터가 검사된 트리를 직접 실행한다. MIR 인터프리터는 낮춘 명령을 해석한다. 네이티브 빌드는 같은 MIR을 LLVM IR 텍스트로 내리고 `clang++`로 정적 런타임을 링크한다. [AST 실행](../compiler/prototype/typeck/engine_interpreter.cpp) · [MIR 변환](../compiler/prototype/mir/mir_lower.cpp) · [MIR 실행](../compiler/prototype/mir/mir_vm.cpp) · [네이티브 빌드](../compiler/prototype/codegen/native_build.cpp) |
| 개발 도구 | `.salproj`로 진입점과 검증 범위를 지정한다. CLI와 VS Code 확장은 진단, 테스트, 정의 이동, MIR 디버깅, 실행 기록·재생을 연결한다. 요구사항 ID에서 구현과 검증 테스트를 찾아 변경 영향도 볼 수 있다. [도구 안내](../docs/guide/tools.md) · [VS Code](../editors/vscode/README.md) |
| 검증 자산 | `spec/`에 설계 문법, 진단, 위해와 보장을 관리한다. `review/`에는 독립 단위 오라클, 소유권 의미론 모형, Rust 비교 구현과 의료 프로토콜 리허설이 있다. `tests/claims`는 "시험함" 주장의 거부·허용 사례를, `tests/acceptance`는 위해 통제의 수용 시나리오를 둔다. [검증 전략](../docs/08-roadmap.ko.md#86-검증-전략) · [시제품 CI](../.github/workflows/prototype-units.yml#L24) |
| 처리계 품질 도구 | `tools/verify.py`가 사례와 회귀 단계를 돌리고(`--fast`, `--changed`, `--full`), `tools/coverage.py`·`tools/mutate.py`·`tools/acceptance.py`가 줄·분기 커버리지, 소스 변이, 수용 시나리오를 잰다. `tools/quality.py`가 이 결과를 출처와 함께 한 표로 모은다. [처리계 품질 지표](../docs/prereg/toolchain-quality.md) |

처리계 C++ 소스는 약 3.9만 줄이다. `engine.cpp`(9,890줄)에 타입 검사기 `Checker`와 AST 인터프리터, REPL 세션이 함께 있고, 그다음이 `parse.cpp`(3,734줄)와 `mir_llvm.cpp`(3,279줄)다. MIR 명령에는 `Scale`, `Protect`, `AffineFlip`, `SpawnJob`, `VecRetainKeep`처럼 단위·보호 값·좌표계·잡·`Vec`의 연산이 직접 들어 있다. [MIR 명령](../compiler/prototype/mir/mir.hpp#L74)

단위와 좌표계를 타입으로 검사하고, 보호 문자열 출력과 이동한 값의 재사용을 거부한다. 계약·배열 경계·소멸 순서·태스크 스케줄링도 실행 사례에서 확인할 수 있다. 앞선 판 뒤로 `Option`과 `?.`, 직접 선언한 오류 타입, 범위 타입과 코드 체계, 튜플, `&mut self`, `move` 클로저, `for await`, `Arc<T>`, `loop`와 `%`, `Vec`의 첨자 읽기·삭제·`retain`이 더해졌다. [최근에 달라진 것](../docs/guide/status.ko.md#최근에-달라진-것) · [`Vec` 회귀 시험](../tests/prototype/test_cli.py#L5765)

## 검증 결과

`eb01755`에서 `python3 -B tools/verify.py --full --json`을 샌드박스 밖에서 돌린 결과다(약 35분). `cargo`와 `rustc`가 없다고 선언해 7단계(`rust`, `m2-live`, `m2-salus`, `m2-network`, `m2-restart`, `comparison`, `pilot`)를 사유와 함께 뺐고, 실행한 47단계는 모두 통과했다. 통과한 단계의 수치이며 빠진 단계는 통과로 읽지 않는다.

| 단계 | 결과 |
|---|---|
| 기본 검수 사례 | 55/55 통과. P0 위해 통제는 실행으로 확인 13건, 설계 연결만 확인 10건 |
| `cli`(`tests/prototype/test_cli.py`) | 시험 693건, 건너뜀 11건, 실패 0건 |
| `g2-engines`·`g2-parity`(실행기 대조) | 시험 108건(건너뜀 1건)과 15건, 불일치 0건 |
| `claims`·`claims-harness` | "시험함" 주장 11개의 사례 통과. 어긋난 기대값과 잘못된 처리계 동작을 잡는지 보는 하네스 시험 17건(아무것도 바꾸지 않은 대조 1건 포함) 통과 |
| `acceptance`(위해 통제의 수용 시나리오) | 펼친 시나리오 160건 통과. 구절 35개 중 근거 없음 2개, 시나리오가 없는 통제 10개 |
| 문서 예제의 시제품 검사 | 157건 중 통과 114, 기대 진단 일치 14, 차단 22, 유보 7. 안내서 예제 50건은 차단이 없다 |
| 새니타이저 5단계 | 모두 통과, 지적 0건(`sanitizer-cli` 693건, `sanitizer-engines` 108건 포함) |
| VS Code 확장 4단계 | `editor-lint` 9건, `debug-adapter` 174건, `test-explorer` 8건, `editor-modules` 37건 통과. 소스 매니페스트는 `0.39.0`이고 설치본을 검수한 판은 `0.33.0`이다. [소스 매니페스트](../editors/vscode/package.json#L5) · [설치본 기준](../docs/08-roadmap.md#L28) |

같은 커밋에서 잰 커버리지와 앞선 변이 결과는 다음과 같다.

| 지표 | 값 |
|---|---|
| 줄·분기 커버리지, 기본 묶음 8개 | 줄 73.1%(21542/29455), 분기 59.5%(14226/23923). [JSON](quality/coverage-eb01755-default.json) |
| 줄·분기 커버리지, 기본 + `cli`(pty 시험 1건 제외) | 줄 95.2%(28036/29455), 분기 85.4%(20433/23923). [JSON](quality/coverage-eb01755-with-cli.json) |
| `ownership.cpp` 변이 | 처리 뒤 점수 97.7%(334/342), 생존 8건, 동치 기록 12건. `08cacaa`의 결과다. 대상 파일은 그대로이나 측정 뒤 `engine.cpp`와 시험이 바뀌어 낡은 값이다 |
| `units.cpp` 변이 | 처리 뒤 점수 97.9%(228/233), 생존 5건, 동치 기록 5건. 같은 조건의 낡은 값이다 |

커버리지는 줄이 한 번 실행되었다는 값이며 시험이 그 동작을 검사했다는 뜻은 아니다. 임계값은 등록되지 않았다.

## 확인한 공백

1. **P1a 종료 근거가 남았다.** 설계 예제 107건 가운데 22건을 시제품이 끝까지 검사하지 못하고, 7건은 장기 과제로 유보해 검사하지 않는다. 차단 원문 22개는 저마다 담당 이슈에 연결되어 있다. 문서 검사용 선언을 더하면 풀리는 것(`Scp.accept` #8, `v251` 입력 타입 #15, 입력 문맥 #93·#96·#98)과 처리계 기능이 필요한 것(패턴 가드의 역참조 #92, 메서드 인자의 `move` 클로저 #9, `concept` #34, `derive` #29)이 있고, 나머지는 뒤 단계의 몫이다(표준·의료 라이브러리, 감독자, 디버거 API의 모듈 경계, 안전 등급 프로필). 위해 2차 분석과 종료 판정의 근거 정리(#16)도 남았다. [차단 원문과 담당 이슈 #35](https://github.com/kcenon/salus-lang/issues/35) · [P1a 종료 조건](../docs/08-roadmap.ko.md#다음-작업의-순서)
2. **"시험함" 주장의 범위 밖에 확인된 구멍이 있다.** 읽지 않은 `Result`를 담은 `var`에 다시 대입하면 첫 호출의 실패가 진단 없이 사라진다(#14). 버린 `Result`의 거부(CL-08)는 "시험함"이지만 이 경로는 사례에 없다. 데이터 경쟁 금지(CL-07)와 범위 타입의 역직렬화 검사(CL-12)는 검증 수단이 없어 "설계만"이다(#11, #10).
3. **세 실행기가 공유하는 분석과 실행기별 구현을 각각 검증해야 한다.** `Vec.push` 하나도 타입 검사·이동 규칙의 영향을 받고 AST·MIR·네이티브 각각에 실행 구현이 있다. 출력 일치 시험은 경로 사이의 차이를 찾고, 독립 오라클과 기대 진단 시험은 여러 경로가 공유하는 오류를 찾는 데 필요하다. [MIR의 `Vec` 실행](../compiler/prototype/mir/mir_vm.cpp#L970) · [네이티브의 `Vec` 변환](../compiler/prototype/codegen/mir_llvm.cpp#L1821) · [독립 오라클 CI](../.github/workflows/prototype-units.yml#L58)
4. **커버리지의 큰 몫이 CLI 시험 한 묶음에서 온다.** `cli` 묶음을 빼면 줄 커버리지가 95.2%에서 73.1%로 내려간다. `scheduler.cpp`는 `cli`를 넣어도 줄 75.7%·분기 64.7%다. 변이 시험에서 `ownership.cpp`의 생존 8건은 `cli` 전체가 잡지만 판정 묶음의 선택 밖이다. [생존 변이의 처리](../docs/prereg/toolchain-quality.ko.md#측정-1의-생존-변이-처리)
5. **이 기계에서 검증되지 않는 단계가 있다.** Rust 비교 구현과 M2 계열 7단계는 이번에도 돌지 않았다. CI는 `main`으로 가는 pull request에서만 돈다. Linux x86-64 QEMU 관측에는 250 ms ACK 초과 1건(ANO-003, #12)과 계측 네이티브 시험의 메모리 부족 종료(ANO-004, #13)가 남아 있고, 이 분석에서는 다시 실행하지 않았다. [이상 목록](../docs/anomalies.md#L20)
6. **수정한 이상의 종결 기록이 없다.** 미해결 8건 가운데 7건이 "수정 확인 대기"이고 종결은 0건이다(#100).
7. **사람의 관측과 전문가 검토는 0건이다.** 지금까지의 근거는 자동 시험과 기술 리허설이다. HL7 A01 처리와 DICOM 루프백은 합성 데이터 실험이고, 제품 의료 라이브러리, 릴리스 하드닝과 규제 증거 패키지는 계획에 있다. [라이브러리와 툴체인 범위](../docs/guide/status.ko.md#아직-없는-것)
