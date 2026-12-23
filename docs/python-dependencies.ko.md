# Salus의 Python 사용 범위

> **언어**: [English](python-dependencies.md) | **한국어**

Salus 프로토타입 컴파일러 빌드, AST·MIR 인터프리터 실행, 그리고 기본 `standalone` C99 백엔드와 사전 빌드 아카이브를 쓰는 `--backend kcenon` 네이티브 실행 파일 빌드 모두 **Python 호출 없이(0%)** 동작합니다. Python은 저장소의 QA 자동화, 문서·Claim 검사(`tools/doccheck/`), 선택적 사전 취득 보조 도구(`tools/kcenon_deps.py`), 독립 Track M 연구 오라클 영역에만 격리하여 사용합니다. [프로토타입 빌드 정의](../compiler/prototype/Makefile) · [시스템 아키텍처](architecture.ko.md)

![저장소 4계층 언어 및 툴체인 격리 경계](images/diagrams/repo-language-boundary.ko.svg)

## 4계층 언어 경계

저장소는 제품·컴파일러·런타임 코어와 QA 검증 하네스 사이에 엄격한 4계층 경계를 강제합니다:

| 계층 | 저장소 범위 | 툴체인 / 언어 | Python 역할 |
|---|---|---|---|
| **1계층: 제품·컴파일러·런타임** | `compiler/prototype/`, `runtime/`, `stdlib/salus/` | C++20 + C99 + Salus | **Python 0%** (`standalone` C99 및 `--backend kcenon` 네이티브 빌드 모두 Python 비의존) |
| **2계층: 선언적(Declarative) 언어 테스트** | `tests/ui/declarative/`, `tests/run/declarative/`, `salus test` | `.sal` + C++20 테스트 러너 | 실행 시 Python 미사용(`// expect-error:`, `// expect-stdout:`, `// engines:`); 신규 언어 테스트의 단일 작성 대상 |
| **3계층: 저장소 QA 및 독립 오라클** | `tools/`, `review/`, 프로토콜·CI 스위트 | Python 3 (98% 표준 라이브러리) | `doccheck`, `verify.py`, 독립 M1 단위 오라클, M2·DICOM 전송 하네스, CI·릴리스 도구 |
| **4계층: 참조 구현 및 에디터** | `review/prototype-rust/`, `editors/vscode/` | Rust + TypeScript / Node.js | 미사용 (선택적 보조 스크립트만 해당) |

### 자동 강제되는 경계 규칙

- **Python 없는 코어 CI 감시**: CI 워크플로([prototype-lint.yml](../.github/workflows/prototype-lint.yml), [prototype-regression.yml](../.github/workflows/prototype-regression.yml))가 [tools/check_boundary.py](../tools/check_boundary.py)를 실행해 `compiler/`, `runtime/`, `stdlib/` 내부의 Python 파일 및 호출 0건을 강제하고, 기존 Python CLI 스위트([test_cli.py](../tests/prototype/test_cli.py))의 줄 수를 `19,751`줄 상한으로 동결하며, `CI_PROFILES["safety-pr"]`에 명시적 허용 목록 외의 바이너리 미실행 Python 전용 단계가 추가되지 않도록 감시합니다.
- **네이티브 `--backend kcenon` 링크**: `salus build --backend kcenon`은 `python3`를 호출하지 않고 `--kcenon-prefix`와 `salus-kcenon-links.v1` 매니페스트를 C++20에서 직접 해석해 링크합니다(`compiler/prototype/codegen/native_build.cpp`). `tools/kcenon_deps.py`는 오프라인·CI 사전 취득 및 CMake 부트스트랩 보조 도구로만 남습니다.
- **선언적 테스트 단일화 정책**: 신규 언어·소유권·UCUM 단위·진단·순수 표준 라이브러리 테스트는 `tests/ui/declarative/`와 `tests/run/declarative/`의 `.sal` 픽스처로 작성하며 기존 Python 테스트는 점진적으로 이관합니다. [선언적 테스트 안내](../tests/ui/declarative/README.md)
- **저장소 언어 통계 분리**: 루트 [.gitattributes](../.gitattributes)가 `tests/**`와 `review/**`를 `linguist-detectable=false`로 지정해 PR diff 노출은 유지하면서 언어 비율이 C++20·Salus 코어를 정확히 반영하도록 합니다.
- **유지되는 3계층 스크립트**: 적격성 검증 키트 조합·CVD/봉인 진단 운영 훈련·libFuzzer 제품 퍼징 근거·`#101` Track M 재현성 검증을 위해 `qualification_kit.py`, `cvd_drill.py`, `sealed_diag_drill.py`, `drill_audit.py`, `g4_review_dossier.py`, `g3b_reconcile_walkthrough.py`, `product_fuzz_evidence.py`, `gateway_journal.py`, `quarantine_cli.py`, `m2_adt_a08_a40.py`를 3계층에 유지합니다(`salus_sbom_provenance.py`, `salus_evidence.py`, `release_symbols.py`, `release_sign.py`는 `#530`에서 네이티브 `salus` CLI 및 GitHub OIDC/Sigstore 증명으로 대체·제거되었으며, `med_core.py`, `med_dicom.py`, `med_hl7_fhir.py`, `net_audit_policy.py`, `p4_pacs.py`와 9개 시뮬레이션 스위트는 `#531`에서 55개 메서드 감사([model-sim-retirement.md](verification/model-sim-retirement.md))를 거쳐 제거됨). `CI_PROFILES["track-m-reference"]`는 비제품 참조인 `#101` Track M 재현 모델만 실행합니다.

## 독립 네이티브 실행 검증

`make -C compiler/prototype`는 C++20 코어와 내장 C99 암호 라이브러리(Monocypher)를 컴파일해 `salus`와 정적 런타임 아카이브 `libsalus_rt.a`를 생성합니다. `salus build`가 생성하는 실행 파일은 OS 시스템 라이브러리(`libc++`, `libSystem`)만 동적 링크하며, `PATH`가 비어 있는 환경에서도 AST·MIR·네이티브·REPL이 모두 동일하게 동작함을 확인했습니다. [컴파일과 링크 규칙](../compiler/prototype/Makefile) · [kcenon 런타임 ABI](runtime/kcenon-runtime-abi.ko.md)

## 3계층 Python QA 및 오라클 작업

Git으로 추적되는 236개 Python 파일(`review/` 59, `tests/` 140, `tools/` 37)은 모두 3계층에만 존재하며 코어 계층에는 0개입니다:

- **문서 검사 및 저장소 회귀 검증**: `tools/doccheck/check.py`(Python 3.9+ 표준 라이브러리)가 `[CL-*]` 보장 태그·앵커·EBNF 문법을 검사하고, `tools/verify.py`(`--fast`, `--changed`, `--full`)가 C++·Rust·Node.js·새니타이저·동작 일치 검증을 일괄 조율합니다. [문서 검사기 안내](../tools/doccheck/README.ko.md) · [전체 검증 사용법](usage.ko.md#한-번에-검증하기)
- **연구 검증 및 독립 오라클**: M1 유리수 단위 오라클(`review/m1-units/rehearse.py`), G2 커버리지 스크립트(`review/g2-coverage/measure.py`), 게이트웨이 상태 모델(`review/gateway-model/README.ko.md`)이 컴파일러·런타임과 독립적으로 결과를 대조합니다.
- **작성 실험 및 성능 측정**: `review/ai-authoring/`, `review/prototype-pilot/`, `review/thread-pool/`이 작성 비용과 병렬 타일 디코딩 성능을 C++·JPEG-LS 기준과 비교합니다. [AI 작성 실험](prereg/ai-authoring.ko.md) · [타일 처리 측정](prereg/thread-pool-jobs.ko.md)
- **M2 HL7 A01 전송·저장 오라클**: `salus_transport.py`, `tcp_transport.py`, `a01_journal.py`, `fhir_http.py`, `hapi_relay.py`가 Salus와 Rust 참조 구현 간의 크래시 복구·ACK 동작 일치를 검증합니다. [M2 재현 절차](prereg/m2-a01-equivalence.ko.md)
- **DICOM 독립 피어 검증**: 별도 가상 환경의 `pynetdicom==3.0.4`/`pydicom==3.0.2`(`tests/dicom/requirements.txt`)와 Docker DCMTK(`test_dcmtk.sh`)가 C-ECHO·C-STORE·Query/Retrieve 상호운용성을 검증합니다. [DICOM 실습](../examples/dicom/README.ko.md)
- **CI 워크플로**: GitHub Actions에서 `develop`과 `main` 대상 PR마다 린트, Python 없는 코어 경계 감시, ASan/UBSan/TSan 회귀, 문서 문법/Claim 검사, M2 재시작 일치, `kcenon` live-link를 자동 검증합니다. [프로토타입 CI](../.github/workflows/prototype-units.yml) · [회귀 CI](../.github/workflows/prototype-regression.yml) · [설계 문서 CI](../.github/workflows/design-docs.yml)
