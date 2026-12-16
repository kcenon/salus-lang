# Salus 저장소 기술 분석

> **언어**: [English](analysis-b87359f.md) | **한국어**

기준 리비전은 `b87359f5925db65cf95594d8beb66e9d5adc439a`이며 그 시점의 기록이다. 그 뒤의 구현 범위는 [현재 상태](guide/status.ko.md)에 있다. `git archive`로 추출한 커밋을 macOS arm64에서 빌드하고 실행했다. 컴파일러는 Apple Clang 21.0.0, 시험 도구는 Python 3.9.6과 Node.js 26.13.1을 사용했다. 작업 트리의 미커밋 소스와 에디터 설정은 분석 범위에서 제외했다.

## 현재 구현

Salus는 의료 시스템에서 생길 수 있는 단위·좌표계·보호 값의 혼용과 자원 수명 오류를 언어에서 줄이려는 C++20 기반 시제품이다. 한 저장소에 언어 설계, 컴파일러, VS Code 확장, 위해 통제 대장과 검증 도구가 들어 있다. 현재 가장 구체적인 실행 근거는 언어 기능의 정적 진단, 엔진별 실행 결과, 그리고 소스 위치나 효과 순서까지 대조하는 회귀 시험에서 나온다. [프로젝트 개요](../README.ko.md) · [위해 통제 대장](../spec/p0-hazards.ko.md)

| 경로 | 구현과 역할 |
|---|---|
| 공통 프런트엔드 | 소스를 구문 트리로 읽고 시작 파일을 기준으로 로컬 모듈을 연결한다. 타입·단위·가시성·이동·효과 검사 결과가 실행과 코드 생성에 쓰인다. `.salproj`는 진입 파일과 검증 범위를 지정한다. [CLI](../compiler/prototype/main.cpp) · [파서](../compiler/prototype/parse.cpp) · [모듈 연결](../compiler/prototype/modules.cpp) · [의미 분석](../compiler/prototype/analysis.hpp) |
| AST 실행 | `run --engine ast`는 검사한 구문 트리를 실행한다. 정적 검사의 주 진입점과 AST 실행기는 `engine.cpp`에 있고, 소유 값의 이동 검사는 `ownership.cpp`의 별도 검사기가 맡는다. [정적 검사와 AST 실행](../compiler/prototype/engine.cpp) · [이동 검사](../compiler/prototype/ownership.cpp#L62) |
| MIR와 네이티브 | MIR 실행기는 타입을 부여한 중간 표현을 실행한다. 네이티브 빌드는 같은 MIR에서 LLVM IR을 만들어 Clang으로 런타임과 연결한다. `test --engines=both`는 AST·MIR·네이티브 세 경로를 대조한다. [MIR 변환](../compiler/prototype/mir_lower.cpp) · [MIR 실행](../compiler/prototype/mir_vm.cpp) · [LLVM 생성](../compiler/prototype/mir_llvm.cpp) · [네이티브 빌드](../compiler/prototype/native_build.cpp) · [테스트 명령](../compiler/prototype/cli_test.cpp) |
| 동시성과 기록 | 협력 스케줄러는 제한된 스케줄 탐색과 선택 경로 재현을 지원한다. CPU 워커 풀은 효과가 제한된 별도 잡을 처리한다. 실행 기록은 관찰한 입력·사건과 실행 결과를 대조하는 데 쓰인다. 로컬 모듈의 v2 기록은 소스 파일 묶음도 확인한다. [스케줄러](../compiler/prototype/scheduler.cpp) · [CPU 워커 풀](../compiler/prototype/cpu_job_pool.cpp) · [기록 구조](../compiler/prototype/recording.hpp) · [기록 저장](../compiler/prototype/recording_file.cpp) |
| 편집기와 추적성 | VS Code 확장은 컴파일러의 진단과 MIR 디버거를 연결한다. 이번에 시험한 확장 소스는 `0.39.0`이고 설치 안내는 `0.33.0` 패키지를 가리킨다. `salus verify`는 진입 소스를 검사하고 지정한 요구사항의 구현·테스트 연결을 대조한 뒤 선택된 테스트를 세 경로에서 실행한다. `trace --impact`는 Git 변경과 호출 관계로 다시 볼 함수·테스트를 찾는다. [확장 버전](../editors/vscode/package.json#L5) · [설치 안내](../editors/vscode/README.ko.md#L12) · [프로젝트 검증](../compiler/prototype/main.cpp#L602) · [변경 영향 분석](../compiler/prototype/cli_impact.cpp) |

MIR와 네이티브가 같은 표현을 쓰므로 MIR 변환이 의미를 바꾸면 두 경로가 같은 오답을 낼 수 있다. AST도 공통 프런트엔드의 결함을 공유한다. 저장소는 이 문제를 단위 환산의 독립 유리수 오라클과 G2의 사전 등록 기대값으로 일부 보완한다. G2는 표준 출력뿐 아니라 패닉 위치, 해제와 감사 순서, 스케줄과 같은 관측을 비교한다. 적용 범위는 등록한 입력, 도달 경로와 지원 플랫폼에 귀속된다. [M1 오라클](../review/m1-units/oracle.py) · [G2 관측 계획](prereg/g2-coverage.ko.md) · [공통 모드 결함](08-roadmap.ko.md#공통-모드-결함)

## 최신 커밋의 네이티브 REPL

- REPL은 모듈 그래프를 검사하고 호스트 프로세스에서 공유 라이브러리를 연다. `:reload`는 파일 집합·단위가 포함된 서명·타입 배치 등의 호환성을 확인하고, 새 라이브러리의 콜백과 함수 진입점을 확인한 뒤 세션을 교체한다. 실행 중인 호출은 자신이 시작한 라이브러리를 참조로 유지한다. 정지에서 이어 갈 때 아직 진입하지 않은 호출은 승인된 최신 판을 사용한다. [세션과 리로드](../compiler/prototype/repl.cpp#L477) · [호출 시점의 판 선택](../compiler/prototype/repl.cpp#L639) · [동적 로더](../compiler/prototype/native_build.cpp#L265)
- 셀의 바인딩 변경은 실행이 끝난 뒤 반영한다. 테스트는 취소·인수 평가 중 패닉·함수 안 패닉에서 기존 바인딩이 유지되는지, 일시 중지한 소유 인수가 실제 진입 시에만 넘어가는지를 확인한다. 이미 소비한 입력과 내보낸 출력은 그 시점에 남는다. 소멸자가 없는 구조체·열거형과 그 배열은 셀 안에서 생성·이동할 수 있다. 여러 셀에 저장하는 바인딩은 복사 가능한 지원 타입으로 제한되고, 사용자 소멸자와 태스크는 네이티브 REPL 지원 범위 밖이다. [셀 실행과 반영](../compiler/prototype/repl.cpp#L357) · [소유권 회귀](../tests/prototype/test_cli.py#L4343) · [REPL 사용법](usage.ko.md#네이티브-repl에서-구조체와-열거형-다루기)
- `examples/enum.sal`에서 AST·MIR·빌드한 실행 파일의 출력 네 줄이 일치했다. 네이티브 REPL에서 `:type Job::Queued(3)`은 `Job`을, 같은 식의 평가는 `<Job>`을 표시했다. `io::println(describe(Job::Queued(3)))`은 `queued 3`을 출력했고, `let job = Job::Queued(3);`은 `E_TYPE`으로 거부됐다. 이 실측은 CLI 도움말의 `scalar module graph` 설명보다 넓은 지원 범위를 보여 준다. [열거형 예제](../examples/enum.sal) · [CLI 도움말](../compiler/prototype/main.cpp#L101)

## 보장과 검증 결과를 해석할 때의 경계

1. **출시 프로필과 호스트 네이티브 빌드.** `salus build -o`는 실행 가능한 호스트 바이너리를 생성한다. 이 바이너리에는 실행 기록 기능이 있고 선택한 경우 MIR 추적 훅도 생성된다. 같은 예제를 `build -o … --release`로 실행하자 종료 코드 2와 `unknown, incomplete or repeated option '--release'`가 반환됐다. CL-01의 출시 프로필은 별도 목표이며, 대장은 계측 부재 검사와 출시 증거 패키지를 요구한다. [빌드 경로](../compiler/prototype/main.cpp#L516) · [현재와 설계 명령](../README.ko.md#2-맛보기) · [CL-01](../spec/claims.ko.md#L19)
2. **종료 코드와 위해 통제.** `python3 -IB tools/verify.py --hazard HZ-P0-15 --json`은 종료 코드 0, `status: "design_only"`, 빈 `cases`를 반환했다. 이 명령은 PHI 열람과 감사에 대한 설계 연결을 확인한다. 자동화에서 각 위해 통제의 시험 통과 여부를 판정할 때는 종료 코드와 JSON `status` 및 사례 목록을 함께 읽어야 한다. [종료 코드 매핑](../tools/verify.py#L464) · [위해 통제 대장](../spec/p0-hazards.ko.md#L21)
3. **합성 의료 리허설과 제품 기능.** M2의 범위는 합성 HL7 ADT A01 입력의 ACK·FHIR Patient·감사 결과 비교다. `review/`의 Rust 처리기, Salus 입력 처리기와 시험용 전송·서버가 이 리허설을 이루며, 실제 의료 라이브러리·영상 게이트웨이·PACS 동작은 각각의 구현 및 통합 검증 게이트에 귀속된다. 보장 명세표(Claim Ledger)의 `시험함`은 구현자와 독립된 시험 작성자를 요구한다. 기존 기술 검증 승인도 기록의 `3ed62fa`에 귀속되므로 이번 검증 결과를 별도로 읽어야 한다. [M2 검증 범위](prereg/m2-a01-equivalence.ko.md) · [제품 관문](08-roadmap.ko.md#833-관문) · [보장 명세표(Claim Ledger) 등급](../spec/claims.ko.md#L9) · [기존 승인 범위](prereg/prototype-diagnostics-pilot.ko.md#2026-11-18-시제품-기술-검증-승인)

## 로컬 재현 결과

| 명령 또는 확인 항목 | 결과 |
|---|---|
| `make -C compiler/prototype -j 8 test` | CLI·프런트엔드·진단 목록·명령 계약·예제의 여섯 시험 묶음에서 457개 중 446개 통과. 비교할 이전 컴파일러 바이너리를 지정해야 하는 11개는 건너뛰었다. |
| `python3 -B tools/doccheck/check.py --syntax --json` | 오류 0건. 주장 33개와 인용 116건을 확인했고 문서 Salus 블록 47개와 예제 파일 37개가 설계 문법 검사에 통과했다. |
| `python3 -m unittest discover -s tests/doc -v` | 34개 시험 통과. |
| `python3 -IB tools/verify.py --json` | 빌드와 기본 사례 42개 통과. 아카이브에 Git 메타데이터가 없어 보고된 `git_head`는 `null`이다. |
| `compiler/prototype/build/salus verify examples/traceability.salproj` | 요구사항 ID 2개, 정적 연결 문제 0건, 테스트 2개 통과. |
| `python3 -IB -m unittest discover -s tests/m1 -p 'test_*.py'` | 24개 시험 통과. AST·MIR·네이티브에서 각각 등록 사례 397개를 대조하는 시험을 포함한다. |
| `python3 -IB -m unittest discover -s tests/g2 -p 'test_*.py'` | 144개 중 143개 통과. 이전 네이티브 기록 컴파일러 바이너리가 필요한 시험 1개는 건너뛰었다. |
| `SALUS_CLANGXX=/usr/bin/clang++ SALUS_TEST_NATIVE_REPL_SANITIZE=1 python3 -IB tests/prototype/test_cli.py compiler/prototype/build-repl-sanitize/salus -k repl_native` | 네이티브 REPL 시험 39개 통과. 호스트를 ASan·UBSan으로 빌드하고, REPL이 로드하는 라이브러리에도 새니타이저를 적용했다. [CI 빌드 플래그](../.github/workflows/prototype-units.yml) |
| `npm --prefix editors/vscode ci --offline`, `npm --prefix editors/vscode test` | Node.js 확장 시험 261개 중 244개 통과, 17개 건너뜀. 이전 버전의 Git 이력과 바이너리, 파일 시스템과 Node.js의 런타임 조건에 따른 건너뜀을 포함한다. |
| `python3 -IB tests/m2/test_equivalence.py` | 비교기 시험 17개 통과. |
| `python3 -IB review/m2-equivalence/rehearse.py --engine ENGINE --case CASE` | `ast`·`mir`·`native`에 `training-admission`과 `retry-and-rejection`을 각각 실행했다. 여섯 실행의 ACK·Patient·감사 결과가 해당 사례의 고정 기대값과 일치했다. |
| `python3 -IB -m unittest discover -s tests/m2 -p 'test_*.py'` | `rustc`가 `PATH`에 없어 Rust 처리기가 필요한 네 그룹이 준비 단계에서 중단됐다. |
