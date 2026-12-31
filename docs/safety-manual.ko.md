# Salus 안전 매뉴얼 (적격성 평가 전 초안, 대상: IEC 62304 Class A/B)

> **언어**: [English](safety-manual.md) | **한국어**

> **상태**: Salus는 아직 공식 IEC 62304 / ISO 13485 도구 적격성 평가(tool qualification)를 거치지 않은 프로토타입 툴체인이며, 규제 적합성을 보증하지 않습니다(`docs/guide/faq.ko.md` 참고). 이 문서는 Salus를 평가하거나 적격성을 검증하려는 조직을 위해 **의도된** 대상 범위, 신뢰 컴퓨팅 기반(TCB), 알려진 제약 사항 및 제품 제조사의 책임을 정의합니다.

## 1. 대상 범위 및 안전 등급

- **대상 범위 (적격성 평가 전)**: 제품 제조사가 독립적으로 검증하고 적격성 평가를 마친 뒤 `x86_64-unknown-linux-gnu` 환경에서 IEC 62304 Class A·B 의료 소프트웨어 개발을 지원하는 것을 목표로 합니다. 시제품·v1 지원 POSIX 툴체인 타깃은 `x86_64-unknown-linux-gnu`, `aarch64-unknown-linux-gnu`, `aarch64-apple-darwin`입니다([ADR-013](adr/adr-013-posix-v1-platform-policy.ko.md)).
- **범위 외**: 네이티브 Windows 호스트 및 타깃 트리플(`*-windows-*`, MSVC, MinGW, Cygwin — `ADR-013`에 따라 fail-closed 차단, `#89` 이연; WSL2 또는 Linux Docker 권장), IEC 62304 Class C / 경성 실시간 / 동적 할당 없는 임베디드 타깃, `wasm32` 웹 뷰어, 3D 렌더링, GUI 프레임워크.

## 2. 신뢰 컴퓨팅 기반(TCB) 및 프로파일 강제

![신뢰 컴퓨팅 기반(TCB) 및 제조사 공동 책임 모델](images/diagrams/tcb-shared-responsibility.ko.svg)

- **TCB 경계**: Salus 컴파일러 프론트엔드·타입 검사기·MIR-to-LLVM 백엔드(`compiler/prototype/`), 외부 `clang++`/`clang`(`LLVM 16+`) 드라이버 및 링커, 표준 라이브러리 모듈(`stdlib/salus/*.sal`), 자동 컴파일되는 독립 C99 런타임 shim(`stdlib/salus/*_shim.c`), 선택형 `runtime/adapters/` C++20/C++23 어댑터, 네이티브 런타임 아카이브(`libsalus_rt.a`), `sbom.cdx.json`으로 추적되는 선언된 SOUP 구성 요소.
- **정적 프로파일 규칙(`#![safety_class(A|B)]`)**:
  - 상위 등급 모듈(Class B)은 하위 등급 모듈(Class A)을 `import`할 수 없습니다(`[E_PROFILE]`, `CL-13` 참조 — `stdlib/salus/` 24종 중 23종은 `#![safety_class(B)]`로, `salus.net`은 Class A로 표기되어 있으며 혼합 등급 링크 시 `salus lint`가 `W_MED_MIXED_SAFETY_CLASS`(`[CL-13]`) 경고를 보고합니다. `CL-13`은 `spec/claims.ko.md`에서 컴파일러 규칙 범위로 `시험함(범위 명시)` 상태이며 절차적 검토와 SMT 정적 증명은 범위 외입니다).
  - **IEC 62304 §5.3.5 비분리(Non-Segregation) 주의**: 정적 모듈 `import` 방향 제한은 컴파일 시점 심볼 경계만 검사하며 런타임 메모리·CPU·결함 분리를 제공하지 않습니다(`docs/07-regulatory.ko.md`). OS·프로세스 경계로 분리하지 않으면 동일 프로세스 장애 도메인을 공유합니다.
  - Class B는 일반 함수, 중첩 함수 및 `~T()` 소멸자 내부에서 `.unwrap()`, `.expect()`, 명시적 `panic(...)` 호출을 금지합니다(`[E_PROFILE]`).
  - 시제품 `#![safety_class(C)]`는 typeck와 LLVM 코드 생성에서 `#[init]` 외 동적 할당 금지, 고정 배열·상수 범위 외 `for`/`while`/`loop`의 `#[bounded(N)]` 런타임 패닉 상한(`E_RUNTIME`, SMT 종료 증명 아님), 비-`#[init]` 함수의 LLVM `"warn-stack-size"="8192"`, `async` 및 공개 경계 순수 실수 차단을 추가로 강제하며, `extern "C"` FFI 호출은 `-ffp-contract=off`와 `fegetenv`/`fesetenv` 반올림·FTZ 보존(`[W_FP_ENV]`)을 적용합니다.
  - 공개(exported) 비테스트 Class B 함수는 `#[req("...")]` 추적을 반드시 선언해야 합니다(`[E_PROFILE]`).
  - Class B의 `#[allow(plaintext, ...)]`는 비어 있지 않은 `reason = "..."` 속성이 필수입니다(`[E_TYPE]`).
- **`unsafe` 감사**: 모든 `unsafe { ... }` 블록(`~T()` 소멸자 내부 포함)은 `unsafe-audit.json` 감사 대상이며, 비어 있지 않은 `#[safety("...")]` 안전 근거를 반드시 명시해야 합니다(`CL-42`).
- **보호 PHI 공개(`Phi.reveal(reason)`)**: `Phi.reveal(reason)`은 문자열 리터럴에 대해 컴파일 시점(`[E_PHI]`)에, 동적 문자열에 대해 AST·MIR VM·LLVM 네이티브 3개 실행기 모두에서 런타임(`[E_RUNTIME]`, `[CL-10]`)에 빈 문자열 또는 공백 사유를 거부하고 `audit:` 기록을 남깁니다. **프로토타입 한계(`CL-10`)**: 현재 프로토타입에서 감사 출력은 언어 타입 수준에서 위변조 방지 외부 암호화 저장소에 바인딩되지 않고 프로세스 감사 스트림(`stderr` 또는 런타임 감사 sink)으로 기록됩니다.

## 3. 알려진 제한 사항 및 잔여 사용적합성 위험

- **형성 평가(formative usability evaluation)**: 2026-12-06 로드맵 결정([08-roadmap.ko.md](08-roadmap.ko.md) §8.15)에 따라 격리 조정 CLI의 대표 사용자 대상 형성 평가는 "측정하지 않음"(`0`명)으로 기록하며, `G3B-WALKTHROUGH-2026-001`은 대화형 실제 CLI 빌드가 아닌 메모리 내 Python 컨트롤러 모델(`tools/quarantine_cli.py`)로 과업을 검증했습니다. 조정 CLI를 배포하는 제품 제조사는 자체 IEC 62366 사용적합성 엔지니어링 파일에서 `usability/reconciliation-cli-handoff.json`(증거 패키지 내 `usability/handoff.json`)에 문서화된 잔여 사용 오류 위험을 검토하고 완화해야 합니다.
- **외부 SOUP**: TLS(`OpenSSL`), SQLite(`libsqlite3`), AEAD/해싱(`Monocypher`·`PicoSHA2`), 선택형 `kcenon` C++ 런타임 라이브러리 및 호스트 OS 라이브러리는 [spec/soup-inventory.ko.md](../spec/soup-inventory.ko.md)에 등재되며 목표 v1.x GA 90일 검토 주기·72시간 보안 권고 정책(`SECURITY.ko.md`; 현재 Pre-Alpha `develop`은 최선 노력 지원, bus factor = 1)을 기준으로 `sbom.cdx.json`으로 추적합니다.

## 4. 도구 적격성 검증 키트 실행

평가할 컴파일러와 같은 디렉터리에 있는 `libsalus_rt.a`를 사용해 적격성 검증 키트를 실행합니다. 합성 예제와 바이너리, 테스트 결과, MIR 추적, 증거 패키지와 보고서를 보관하려면 새 출력 디렉터리를 지정합니다. `--output`을 생략하면 보고서를 출력한 뒤 임시 산출물을 삭제합니다.

```sh
make -C compiler/prototype all
python3 -IB tools/qualification_kit.py --compiler compiler/prototype/build/salus --output sample-evidence
python3 -IB tests/prototype/test_qualification_kit.py -v
```

키트는 Class B 위반 거부(`#[req]` 누락, Class B의 Class A 가져오기, `allow(plaintext)` `reason` 누락, 근거 없는 `unsafe {}`, 네이티브 `salus evidence` 비릴리스 및 잘못된 사용적합성 인계 거부, 변조 바이너리 거부)와 합성 예제의 감사 결과(`--safety-class B --json`)를 확인하고 AST·MIR·네이티브에서 테스트를 실행한 뒤 릴리스 바이너리도 실행합니다. 추적성 표의 두 행은 하나의 판단 지점을 공유하며, 키트는 해당 위치에서 MIR 분기 양쪽이 모두 실행되었는지와 `coverage-matrix`·`provenance`·`salus evidence` 간 `mir_digest` 일치를 검사합니다(`CL-59`). SBOM은 예제 소스와 내장 `Monocypher`·`PicoSHA2` SOUP를 다루며, 통과 판정은 이 합성 예제에만 적용됩니다. 실제 제품과 의존성, 대상 환경, 도구 적격성은 제품 팀이 별도로 평가해야 합니다.

네이티브 `salus evidence --usability-handoff <파일>`은 `evidence/manifest.json`(스키마 `salus.evidence.v1`, `mir_digest` 및 `usability_handoff_sha256` 포함 `bundle_digest` 봉인)과 `evidence/usability/handoff.json`(`usability/reconciliation-cli-handoff.json`)을 생성하며, 기본 설정으로 호스트에서 독립 실행형 `--release` 빌드를 새로 생성해 제출된 바이너리와 바이트 단위로 일치할 때만 수락합니다(제출된 바이너리는 직접 실행하지 않습니다). `tools/qualification_kit.py`는 네이티브 `salus` 하위 명령으로 만든 `provenance.json`·`sbom.cdx.json`·`traceability.json`·`unsafe-audit.json`을 `evidence/manifest.json`과 함께 패키지에 저장합니다([증거 일대일 대조표](verification/evidence-parity-530.ko.md)). `salus provenance`는 비교 결과를 `host_release_comparison`에 기록하며 `match`일 때만 `reproducible`이 참이고 `profile`이 `release`가 됩니다. 툴체인, 사용자 지정 링크 옵션, 서명이나 백엔드가 달라지면 일치하지 않을 수 있습니다. 이전 macOS 릴리스는 임시 디버그 맵 정보를 제외하도록 다시 빌드합니다. 바이트 일치는 로컬 재현성을 보여 줄 뿐이며, 소스 이력과 서명자 신원은 별도로 검증해야 합니다.

## 5. 제품 제조사 책임

| 산출물 · 활동 | 툴체인 제공자 (Salus) | 제품 제조사 |
|---|---|---|
| 컴파일러·런타임 출처 증명 | 소스, 적격성 검증 키트(`tools/qualification_kit.py`), 알려진 이상 목록 제공 | `provenance.json`에 `salus` 및 `libsalus_rt.a` SHA-256 해시 고정 |
| 대상 환경 빌드 검증 | AST·MIR·네이티브 실행 결과 일치 및 `--release` 바이트 단위 재현성 검증 지원 | 실제 대상 빌드 환경에서 키트 실행 후 `evidence/manifest.json` 보관 |
| SOUP · 보안 권고 관리 | `OpenSSL`, `libsqlite3`, `monocypher`, 어댑터 이력을 `sbom.cdx.json`으로 추적 | 임상 SOUP 영향 평가, 보안 패치·권고(`SECURITY.ko.md`) 검증 및 적용 |
| 사용적합성 · 인허가 승인 | 조정 CLI 사용 위험 인계 자료(`usability/handoff.json`) 제공 | 전체 IEC 62366 사용적합성 파일, 외부 RA 검토, 침투 테스트, 임상 배포 승인 |

도입 조직의 필수 이행 절차는 다음과 같습니다:

1. `provenance.json`에 Salus 컴파일러 바이너리 SHA-256과 타깃 런타임을 고정합니다.
2. 대상 빌드 환경에서 적격성 검증 키트를 실행하고 출력을 제품의 릴리스 증거 패키지(`evidence/manifest.json`)와 함께 보관합니다.
3. [SECURITY.md](../SECURITY.ko.md)에 따라 패치된 릴리스와 보안 권고를 검증합니다.
4. 임상 배포 전에 외부 인허가(RA) 검토, 침투 테스트 및 임상 도메인 승인을 완료합니다(`docs/prereg/g4-decision-package.ko.md`).

## 6. 외부 RA 검토 제출 및 차단 발견사항 해결 절차 (`#71`, `#27`)

- **검증 게이트 상태**: **외부 RA 검토 대기 중**(`Issue #71`, 연계 릴리스 증거 패키지 `Issue #27`). 프로토타입 자동화 검증은 통과했으나 공식 외부 규제 전문가 서명은 아직 수행되지 않았습니다.
- **결정 #23 2단계 LLM-대리 마일스톤 기록**: 개인 프로젝트 마일스톤 추적([08-roadmap.ko.md](08-roadmap.ko.md) 결정 `#23`)에서는 적대적 LLM-대리 RA 감사 기록(`review/g4-llm-proxy/ra-review-71.json`, `independent_human_reviewers: 0`)으로 `personal_milestone_ready: true`만 충족하며, `clinical_regulatory_ready` 및 `v1_release_ready`는 독립 외부 규제 전문가 서명이 기록되기 전까지 `false`로 유지합니다.
- **버전 결합 산출물 해시**: `python3 -IB tools/qualification_kit.py --output <dir>` 실행 시 `tool_version`(`VERSION` 기준), `host_platform`, `kit_repository_head`, `compiler_sha256`, `runtime_sha256`, `binary_sha256`, `safety_manual_sha256`(`docs/safety-manual.md`), `soup_inventory_sha256`([spec/soup-inventory.md](../spec/soup-inventory.md)), `kcenon_lock_sha256`(`runtime/adapters/kcenon.lock.json`)이 `evidence/manifest.json`(`salus.evidence.v1`) 및 `evidence/usability/handoff.json`과 함께 `report.json` 및 `evidence/provenance.json`에 기록됩니다.
- **샘플 제품·참조 연동(`#27`, `M14`)**: 본 적격성 검증 키트는 네이티브 `salus evidence --usability-handoff`로 Class B 프로파일 강제, 비릴리스·잘못된 인계 자료 거부, MIR 분기 추적성, CycloneDX 1.5 SBOM 생성을 확인하며, 런타임 연동 구성은 `M14` 참조 예제([examples/hospital_gateway/README.ko.md](../examples/hospital_gateway/README.ko.md))에서 확인할 수 있습니다.

### 외부 RA 검토 체크리스트 및 차단 발견사항 기록표

| RA 검토 항목 | 결합된 증거 패키지 산출물 | 통과 기준 | 판정 상태 |
|---|---|---|---|
| Class A·B 범위, TCB 경계 및 제조사 책임 | `docs/safety-manual.md` (`safety_manual_sha256`) | 경계 명확성 확보 및 Class A·B 적용 공백 0건 | [ ] 통과 / [ ] 보완 |
| SOUP 목록, `kcenon` lockfile 및 CycloneDX SBOM | `spec/soup-inventory.md`, `kcenon.lock.json`, `sbom.cdx.json` | 모든 런타임·내장 SOUP 및 목표 v1.x GA 90일/72시간 관리 체계(`SECURITY.ko.md`; Pre-Alpha 최선 노력) 일치 | [ ] 통과 / [ ] 보완 |
| 버전 결합 적격성 검증 키트 및 비릴리스 거부 | `report.json`, `evidence/provenance.json`, `evidence/traceability.json` | 대상 호스트에서 SHA-256 일치 및 `non_release_refused: true` 확인 | [ ] 통과 / [ ] 보완 |
| 조정(reconciliation) CLI 잔여 사용 위험 인계 (`G3b-9`) | `evidence/usability/handoff.json`, `usability/` | 제조사 IEC 62366 완화 의무 명시(`formative_usability: "not measured"`) | [ ] 통과 / [ ] 보완 |

차단 발견사항 기록: _아직 기록 없음 — 외부 RA 검토(`#71`) 미착수 상태. 차단 발견사항 발생 시 ID, 심각도, 영향받는 산출물 SHA-256, 수정 커밋 및 외부 검토자 재검증 결과를 기록해야 G4 ① 기준을 통과할 수 있습니다._
