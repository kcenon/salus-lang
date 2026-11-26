# Salus 저장소 분석

2026-11-25, `main`의 `5003b86` 기준의 시점 기록이다. 그 뒤의 기능과 수치(2026-11-26 `f8a1582`: 기본 검수 55/55, 안내서 예제 43건, 설계 예제 차단 22건, 주장 7개 시험함)는 [현재 상태](../docs/guide/status.md#최근에-달라진-것)에 있다. 아래 "확인한 공백" 1의 `&mut` 수신자, `for await`, `Vec` 순회 중 대여 충돌은 그 뒤 구현됐다. 시험은 macOS arm64에서 저장소의 기존 빌드와 설치된 VS Code 확장 개발 의존성을 사용해 실행했다.

## 현재 단계

Salus는 의료 시스템을 첫 대상으로 삼는 안전 우선 시스템 언어다. 설계 초안 v0.1.6과 동작하는 시제품이 있다. 공식 진행 단계는 타입과 단순 대여를 다루는 P1a다. G0 통과와 P0 완료가 기록되어 있으며, 다음 관문인 G1에 필요한 참가자 실험은 아직 시작되지 않았다. 주장 대장에 등록된 78개 항목(보장 74개와 목표 4개)은 모두 설계 상태다. [현재 상태](../docs/guide/status.md#한-줄-요약) · [로드맵](../docs/08-roadmap.md#다음-세션에서-이어갈-위치) · [주장 대장](../spec/claims.md)

## 구현 구조

| 계층 | 구현 |
|---|---|
| 프런트엔드 | C++20 파서와 모듈 연결기가 `.sal` 소스를 AST로 만든다. `Checker`가 이름·타입·효과를 해석하고 이동 검사를 호출한다. 분석 결과는 AST 실행과 MIR 생성 양쪽에서 쓰인다. [CLI 진입](../compiler/prototype/main.cpp#L369) · [타입 검사](../compiler/prototype/engine.cpp#L611) · [이동 검사](../compiler/prototype/ownership.cpp#L652) |
| 실행 | AST 인터프리터가 검사된 트리를 직접 실행한다. MIR 인터프리터는 낮춘 명령을 해석한다. 네이티브 빌드는 같은 MIR을 LLVM IR 텍스트로 내리고 `clang++`로 정적 런타임을 링크한다. [AST 실행](../compiler/prototype/engine.cpp#L6410) · [MIR 변환](../compiler/prototype/mir_lower.cpp#L1378) · [MIR 실행](../compiler/prototype/mir_vm.cpp#L1208) · [네이티브 빌드](../compiler/prototype/native_build.cpp#L220) |
| 개발 도구 | `.salproj`로 진입점과 검증 범위를 지정한다. CLI와 VS Code 확장은 진단, 테스트, 정의 이동, MIR 디버깅, 실행 기록·재생을 연결한다. 요구사항 ID에서 구현과 검증 테스트를 찾아 변경 영향도 볼 수 있다. [도구 안내](../docs/guide/tools.md) · [VS Code](../editors/vscode/README.md) |
| 검증 자산 | `spec/`에 설계 문법, 진단, 위해와 보장을 관리한다. `review/`에는 독립 단위 오라클, 소유권 의미론 모형, Rust 비교 구현과 의료 프로토콜 리허설이 있다. [검증 전략](../docs/08-roadmap.md#86-검증-전략) · [시제품 CI](../.github/workflows/prototype-units.yml#L18) |

단위와 좌표계를 타입으로 검사하고, 보호 문자열 출력과 이동한 값의 재사용을 거부한다. 계약·배열 경계·소멸 순서·태스크 스케줄링도 실행 사례에서 확인할 수 있다. 최근 변경은 명목 타입을 넣은 `Result`, 구조체 공유 대여와 `&self`, 소유 `Vec<T>`의 `new`·`push`·`len` 및 역순 소멸에 집중되어 있다. [`Vec` 회귀 시험](../tests/prototype/test_cli.py#L4002) · [안전 타입 안내](../docs/guide/safety.md)

## 검증 결과

| 명령 | 결과 |
|---|---|
| `make -C compiler/prototype test` | CLI, 프런트엔드, 진단 대장, 명령 계약과 예제 회귀 시험 통과. Python 시험 555건 중 통과 544건, 건너뜀 11건, 실패 0건. |
| `python3 -IB tools/verify.py` | 기본 검수 42/42 통과. P0 위해 통제 7건을 실행으로 확인했고, 16건은 설계 연결을 확인했다. |
| `python3 -IB tests/doc/test_guide_examples.py` | 세 시험 통과. 실행 예제 25건을 AST·MIR·네이티브에서 대조하고 오류 예제 6건의 기대 진단을 확인했다. |
| `python3 -IB tools/doccheck/check.py --syntax` | 설계 문법 129/129 통과. |
| `python3 -IB tools/doccheck/check.py --syntax --compiler compiler/prototype/build/salus` | 일반 통과 82건, 기대 오류 일치 9건, 유보 7건, 차단 28건, 지정 진단 불일치 3건. 종료 코드 1. |
| `python3 -IB tests/prototype/test_cli.py compiler/prototype/build/salus -k vector` | 소유 `Vec`의 동작, 패닉 시 정리와 진단을 다루는 시험 3건 통과. |
| `npm --prefix editors/vscode test` | 소스 버전 `0.39.0`에서 통과 256건, 건너뜀 5건, 실패 0건. 설치 안내의 VSIX 예시는 로드맵이 별도로 기록한 `0.33.0` 설치본이다. [소스 매니페스트](../editors/vscode/package.json#L5) · [설치본 기준](../docs/08-roadmap.md#L28) |

## 확인한 공백

1. **P1a에서 문서와 구현을 맞추는 일이 남았다.** 사용자 안내서 밖의 설계 예제 98건 중 31건이 실제 처리계에서 차단되거나 지정한 진단과 다르다. `&mut` 수신자, `for await`, `concept`, `std.net`의 선택 가져오기 등이 현재 범위를 보여 준다. 소유권 검사의 원문 예제에서는 이동과 지역 문자열의 수명 오류가 확인됐고, `Vec` 순회 도중의 대여 충돌은 검증 과제로 남았다. 일반 문서 CI는 설계 문법을 검사하고, 시제품 CI는 사용자 안내서 예제를 실행한다. P1a의 진행을 추적할 때는 컴파일러를 지정한 감사 결과에서 차단·불일치 항목을 직접 비교할 수 있다. [문서 CI](../.github/workflows/design-docs.yml#L18) · [사용자 안내서 CI](../.github/workflows/prototype-units.yml#L21) · [P1a 종료 조건](../docs/08-roadmap.md#다음-작업의-순서)
2. **세 실행기가 공유하는 분석과 실행기별 구현을 각각 검증해야 한다.** `engine.cpp`에 타입 검사기와 AST 인터프리터가 같이 있다. `Vec.push`만 해도 타입 검사·이동 규칙의 영향을 받고, AST·MIR·네이티브 각각에 실행 구현이 있다. 출력 일치 시험은 경로 사이의 차이를 찾고, 독립 오라클과 기대 진단 시험은 여러 경로가 공유하는 오류를 찾는 데 필요하다. [공통 검사와 AST 실행](../compiler/prototype/engine.cpp#L6410) · [MIR의 `Vec` 실행](../compiler/prototype/mir_vm.cpp#L873) · [네이티브의 `Vec` 변환](../compiler/prototype/mir_llvm.cpp#L1636) · [독립 오라클 CI](../.github/workflows/prototype-units.yml#L46)
3. **의료 제품 판단에는 별도 검증이 남아 있다.** HL7 A01 처리와 DICOM C-ECHO·C-STORE의 루프백은 합성 데이터 실험이다. 제품 의료 라이브러리, 릴리스 하드닝과 규제 증거 패키지는 계획에 있다. 기록된 Linux x86-64 QEMU 관측에는 250 ms ACK 초과 1건과 계측 네이티브 시험의 메모리 부족 종료가 남아 있다. 이 분석에서는 해당 관측을 재실행하지 않았다. [라이브러리와 툴체인 범위](../docs/guide/status.md#아직-없는-것) · [이상 목록](../docs/anomalies.md#L9)
