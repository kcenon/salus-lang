# Salus의 Python 사용 범위

> **언어**: [English](python-dependencies.md) | **한국어**

Salus 시제품의 컴파일러 빌드, AST·MIR 인터프리터 실행, 그리고 기본 `standalone` 백엔드와 사전 빌드된 어댑터 아카이브를 쓰는 `--backend kcenon` 네이티브 프로그램 빌드·실행 모두 Python 없이 동작한다. Python은 저장소의 테스트, 문서 검사, 선택적 오프라인/CI 의존성 사전 취득(`tools/kcenon_deps.py`), 연구 결과 재현에 쓰인다. M2의 HL7 A01 재현에서는 Python 어댑터가 실제 메시지 전송과 저장도 맡으므로 그 실험을 실행하려면 Python이 필요하다. [시제품 빌드 정의](../compiler/prototype/Makefile) · [M2 재현 절차](prereg/m2-a01-equivalence.ko.md)

## 4계층 언어 경계

GitHub 이슈 `#420`에 따라 저장소는 컴파일러와 런타임에 대해 엄격한 무(無) Python 경계를 적용한다:

| 계층 | 범위 | 툴체인 / 언어 | Python 사용 |
|---|---|---|---|
| **1계층: 제품, 컴파일러, 런타임** | `compiler/prototype/`, `runtime/`, `stdlib/salus/` | C++20 + C99 + Salus | **Python 0%** (`standalone`·`--backend kcenon` 네이티브 빌드 모두 포함) |
| **2계층: 언어 및 3엔진 테스트** | `tests/ui/declarative/`, `tests/run/declarative/`, `salus test` | `.sal` + C++20 실행기 | 실행 시 Python 미사용(`// expect-error:`, `// expect-stdout:`, `// expect-panic:`, `// engines:`); 신규 언어 테스트의 단일 작성 대상 |
| **3계층: 저장소 QA 및 독립 오라클** | `tools/`, `review/`, 프로토콜·CI 스위트 | Python 3 (98% 표준 라이브러리) | `doccheck`, `verify`/`mutate`/`coverage`, 독립 유리수/십진 오라클, 네트워크·DICOM 하네스 |
| **4계층: 참조 구현 및 편집기** | `review/prototype-rust/`, `editors/vscode/` | Rust + Node.js | 미사용 |

`#420` 3단계 감사에 따라 네이티브 C++20 CLI와 선언적 `.sal` 테스트로 대체된 Stage 5-8 Python 시제품 모듈 5종(`salus_pkg.py`, `salus_bindgen.py`, `salus_lint.py`, `salus_regulatory.py`, `m5_volume_corpus.py`)은 고유 검증을 네이티브 CLI 및 `.sal` 픽스처로 이관한 뒤 제거했으며, `tools/qualification_kit.py`는 네이티브 `salus audit --json` 및 `salus coverage-matrix --json` 출력을 직접 사용하도록 분리했다. 나머지 14개 활성 스크립트(`salus_sbom_provenance.py`, `release_sign.py`, `release_symbols.py`, `salus_evidence.py`, `qualification_kit.py`, `cvd_drill.py`, `gateway_journal.py`, `quarantine_cli.py`, `med_core.py`, `med_dicom.py`, `med_hl7_fhir.py`, `net_audit_policy.py`, `m2_adt_a08_a40.py`, `p4_pacs.py`)는 활성 CI·릴리스 워크플로, Track M 재현성(`#101`), 또는 네이티브 CLI 대응 기능이 없는 G3·G3b·G4 검증 모델로 3계층에 명시적으로 유지한다.

`#420` 4단계에 따라 CI 워크플로([prototype-lint.yml](../.github/workflows/prototype-lint.yml), [prototype-regression.yml](../.github/workflows/prototype-regression.yml))는 [check_boundary.py](../tools/check_boundary.py)를 실행해 `compiler/`, `runtime/`, `stdlib/` 내 Python 호출 0건 유지와 [test_cli.py](../tests/prototype/test_cli.py) 상한(`25,063`줄)을 자동 검증한다. 루트 [.gitattributes](../.gitattributes)는 `tests/**`와 `review/**`에 `linguist-detectable=false`를 설정해 PR diff 노출은 유지하면서 GitHub 언어 통계가 C++20·Salus 코어를 반영하도록 구성한다.

## 컴파일러와 런타임

`make -C compiler/prototype`는 C++20 소스와 C로 작성된 Monocypher를 컴파일해 `salus` 바이너리와 정적 런타임 아카이브 `libsalus_rt.a`를 만든다. 네이티브 빌드에서 `salus build`는 LLVM IR을 생성하고 기본값 `clang++` 또는 `SALUS_CLANGXX`로 지정한 컴파일러를 호출해 이 아카이브를 링크한다. `--backend kcenon`을 지정한 경우에도 `salus build`는 `python3`를 호출하지 않고 `--kcenon-prefix DIR`, `SALUS_KCENON_PREFIX`, 또는 `.salus-build/kcenon-build` 아래의 사전 빌드 정적 아카이브와 선택적 `salus-kcenon-links.v1` 매니페스트를 C++20에서 직접 해석해 링크한다. `tools/kcenon_deps.py`는 오프라인·CI 사전 취득과 CMake 부트스트랩 보조 스크립트로만 사용된다. [컴파일과 링크 규칙](../compiler/prototype/Makefile) · [네이티브 빌드 구현](../compiler/prototype/native_build.cpp) · [kcenon 런타임 ABI](runtime/kcenon-runtime-abi.ko.md)

`salus test`는 `#[test]` 함수뿐 아니라 `tests/ui/declarative/`의 선언적 UI 픽스처(`// expect-error: CODE [substring]`)와 `tests/run/declarative/`의 3엔진 실행 픽스처(`// expect-stdout:`, `// expect-panic:`, `// engines:`)도 네이티브 C++20 실행기에서 Python 없이 실행한다. `#420`의 Python 테스트 동결 정책에 따라 모든 신규 언어·타입·단위·소유권·진단·순수 표준 라이브러리 테스트는 선언적 `.sal` 픽스처로 작성하며, 기존 `tests/prototype/` Python 스위트는 변경이 필요한 부분부터 점진적으로 이관한다(보이스카우트 규칙). [Salus 단위 테스트 사용법](usage.ko.md#salus-단위-테스트-실행하기) · [선언적 테스트 안내 및 동결 정책](../tests/ui/declarative/README.md) · [Make 테스트 대상](../compiler/prototype/Makefile)

로컬 macOS에서 `examples/prototype.sal`의 네이티브 실행 파일을 빌드한 뒤, AST·MIR과 생성한 실행 파일을 모두 `PATH`에서 명령을 찾을 수 없는 상태로 실행했다. 세 실행이 모두 `1 g`, `0 mm`, `accepted`를 출력했다. 같은 `PATH` 조건에서 기본 REPL과 네이티브 REPL은 `1 + 2`에 `3`을 반환했다. 네이티브 REPL에는 `SALUS_CLANGXX=/usr/bin/clang++`를 지정했다. `otool -L`로 확인한 `salus`와 네이티브 실행 파일의 동적 의존성은 `libc++`와 `libSystem`이었다. [실행 예제](../examples/prototype.sal)

## 저장소에서 Python을 사용하는 작업

실행 관측의 조사 기준은 커밋 `99df38c`다. 파일 수는 2026-11-26 `f8a1582`에서 다시 셌다. `git ls-files -- '*.py'`로 집계한 Git 추적 파일 105개 가운데 `review/`에 55개, `tests/`에 39개, `tools/`에 11개가 있다.

- **문서 검사와 저장소 검증.** `tools/doccheck/check.py`는 설계 문서의 주장 태그와 예제를 검사한다. 문서 검사에는 Python 3.9 이상과 표준 라이브러리가 필요하다. `python3 tools/verify.py`는 시제품을 빌드해 공개 CLI의 검수 사례를 확인한다. `--full`은 이어서 CLI·프런트엔드, 문서와 안내서 예제, M1·M2·G2, 보장 명세표(Claim Ledger) 시험, ASan·UBSan, Rust 비교판, 파일럿·AI 작성 실험, VS Code와 검증 스크립트 자체의 회귀 검사를 순서대로 실행한다. 전체 실행에는 Git, ASan·UBSan을 지원하는 C++ 컴파일러, `clang++`, Cargo·`rustc`, Node.js 22 이상도 필요하다. [문서 검사기 안내](../tools/doccheck/README.ko.md) · [전체 검증 사용법](usage.ko.md#한-번에-검증하기) · [검증 단계 정의](../tools/verify.py)
- **연구 검증과 재현.** M1 단위 환산 스크립트는 Salus의 결과를 독립 기준값과 비교하고, G2 측정 스크립트는 MIR·네이티브 실행 결과와 커버리지를 확인한다. 게이트웨이 검토에서는 Python 모델이 상태 전이와 속성을 검사한다. [M1 단위 환산](../review/m1-units/rehearse.py) · [G2 커버리지 측정](../review/g2-coverage/measure.py) · [게이트웨이 모델](../review/gateway-model/README.ko.md)
- **작성 실험과 성능 측정.** `review/ai-authoring`은 저장된 AI 작성 초안을 Python 기준값으로 재채점한다. 새 응답을 수집할 때는 `collect.py`가 별도로 설치하고 접속을 설정한 Claude Code CLI를 호출한다. `review/prototype-pilot`은 Salus·Rust 코드 수정 과제를 진행하고 채점한다. `review/thread-pool`은 Salus 네이티브 타일 처리 시간을 측정하고 JPEG-LS 측정 CSV를 공개 기준 래스터와 대조한다. [AI 작성 실험](prereg/ai-authoring.ko.md) · [응답 수집 도구](../review/ai-authoring/collect.py) · [코드 수정 파일럿](../review/prototype-pilot/pilot.py) · [타일 처리 측정](../review/thread-pool/measure_salus.py) · [JPEG-LS 검증](../review/thread-pool/check_jpeg_ls.py)
- **M2의 HL7 A01 송신과 관측.** `rehearse.py`는 합성 메시지를 파이프나 TCP로 보내고 ACK·Patient·감사 기록을 수집한다. `compare.py`는 이 결과를 기대값과 대조한다. Rust 기준 구현을 실행할 때는 `--processor`로 빌드된 실행 파일을 지정하거나 `rustc`로 소스에서 빌드한다. Salus의 `admission.sal`은 메시지 필드를 해석하고 재전송을 판정하며 ACK, FHIR Patient, 감사 JSON을 만든다. [송신·관측 실행기](../review/m2-equivalence/rehearse.py) · [관측 비교기](../review/m2-equivalence/compare.py) · [Salus 처리기](../review/m2-equivalence/admission.sal)
- **M2의 수신과 실제 저장.** Salus 파이프 모드의 `salus_transport.py`는 MLLP 프레임을 읽고 Salus 처리기와 조회·쓰기 요청을 주고받으며 로컬 저장과 ACK 전달을 맡는다. TCP 모드에서는 `tcp_transport.py`가 Rust 또는 Salus 처리기 앞에서 실제 루프백 연결을 받고, `a01_journal.py`가 SQLite에 트랜잭션 상태를 기록하며, `fhir_http.py`가 루프백 FHIR R4 서버로 HTTP 요청을 보내 Patient를 기록하고 읽는다. 이 Python 코드는 저장소 내부 모듈과 Python 표준 라이브러리를 사용한다. TCP 저널은 POSIX 환경의 `fcntl`로 파일을 잠근다. 재시작 테스트에 `--fhir-base`를 전달하면 `hapi_relay.py`가 실제 HAPI FHIR 서버를 중계해 저장 직후 응답 유실 같은 장애를 재현한다. [파이프 어댑터](../review/m2-equivalence/salus_transport.py) · [TCP 수신기](../review/m2-equivalence/tcp_transport.py) · [SQLite 저널](../review/m2-equivalence/a01_journal.py) · [FHIR HTTP 클라이언트](../review/m2-equivalence/fhir_http.py) · [HAPI 중계 테스트](../tests/m2/test_restart.py) · [HAPI 중계기](../tests/m2/hapi_relay.py)
- **DICOM 상호운용성.** Salus끼리의 C-ECHO와 CT C-STORE는 `.sal` 송수신기로 실행한다. Python 피어 검증은 별도 가상 환경에서 `pynetdicom==3.0.4`로 독립 SCU·SCP를 실행하고 `pydicom==3.0.2`로 보관 파일의 UID, 전송 구문, 영상 위치와 픽셀 바이트를 검사한다. DCMTK 비교는 `test_dcmtk.sh`가 Docker에서 Salus와 DCMTK 도구를 실행한다. 이 CI 작업의 도구 체인 이미지에는 Python 3가 설치되며, 스크립트는 Python을 호출하지 않는다. 두 DICOM 피어 검증은 `tools/verify.py --full`과 별도 명령으로 실행한다. [DICOM 실행과 독립 피어 검증](../examples/dicom/README.ko.md) · [Python 패키지 버전](../tests/dicom/requirements.txt) · [DCMTK 비교 스크립트](../tests/dicom/test_dcmtk.sh)
- **CI.** `prototype-units`는 `make test`, DICOM 가상 환경·DCMTK 검증, VS Code 확장 테스트, 저장소 검증, M1·G2 테스트를 실행한다. Linux의 ASan·UBSan 작업은 `make test`와 네이티브 G2 검사를 실행하고, macOS 작업은 네이티브 REPL 리로드를 별도로 검사한다. `design-docs`는 설계 문법을 검사하고 `tests/doc/`와 `tests/m2/`의 `test_*.py` 전체를 실행한다. M2 재시작 테스트는 이 CI 명령에서 로컬 시험용 HTTP 서버를 사용한다. 원격 저장소를 두기 전이라(로드맵 §8.11 버전 관리) 이 정의는 지금 돌지 않으며, 같은 명령을 로컬에서 실행한다. [시제품 CI](../.github/workflows/prototype-units.yml) · [설계 문서 CI](../.github/workflows/design-docs.yml) · [M2 재시작 테스트](../tests/m2/test_restart.py)
