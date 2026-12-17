# Salus 안전 매뉴얼 (적격성 평가 전 초안, 대상: IEC 62304 Class A/B)

> **언어**: [English](safety-manual.md) | **한국어**

> **상태**: Salus는 아직 공식 IEC 62304 / ISO 13485 도구 적격성 평가(tool qualification)를 거치지 않은 프로토타입 툴체인이며, 규제 적합성을 보증하지 않습니다(`docs/guide/faq.ko.md` 참고). 이 문서는 Salus를 평가하거나 적격성을 검증하려는 조직을 위해 **의도된** 대상 범위, 신뢰 컴퓨팅 기반(TCB), 알려진 제약 사항 및 제품 제조사의 책임을 정의합니다.

## 1. 대상 범위 및 안전 등급

- **대상 범위 (적격성 평가 전)**: 제품 제조사가 독립적으로 검증하고 적격성 평가를 마친 뒤 `x86_64-unknown-linux-gnu` 환경에서 IEC 62304 Class A·B 의료 소프트웨어 개발을 지원하는 것을 목표로 합니다.
- **범위 외**: IEC 62304 Class C / 경성 실시간 / 동적 할당 없는 임베디드 타깃, `wasm32` 웹 뷰어, 3D 렌더링, GUI 프레임워크.

## 2. 신뢰 컴퓨팅 기반(TCB) 및 프로파일 강제

![신뢰 컴퓨팅 기반(TCB) 및 제조사 공동 책임 모델](images/diagrams/tcb-shared-responsibility.ko.svg)

- **TCB 경계**: Salus 컴파일러 프론트엔드·타입 검사기·MIR-to-LLVM 백엔드(`compiler/prototype/`), 네이티브 런타임 라이브러리(`libsalus_rt.a`), `sbom.cdx.json`으로 추적되는 선언된 SOUP 구성 요소.
- **정적 프로파일 규칙(`#![safety_class(A|B)]`)**:
  - 상위 등급 모듈(Class B)은 하위 등급 모듈(Class A)을 `import`할 수 없습니다(`E_PROFILE`, `CL-13`).
  - Class B는 `.unwrap()`, `.expect()` 및 명시적 `panic(...)`을 금지합니다.
- **`unsafe` 감사**: 모든 `unsafe { ... }` 블록은 `unsafe-audit.json` 감사 대상이며, 비어 있지 않은 `#[safety("...")]` 안전 근거를 반드시 명시해야 합니다(`CL-42`).

## 3. 알려진 제한 사항 및 잔여 사용적합성 위험

- **형성 평가(formative usability evaluation)**: 2026-12-06 로드맵 결정([08-roadmap.ko.md](08-roadmap.ko.md) §8.15)에 따라 격리 조정 CLI의 대표 사용자 대상 형성 평가는 "측정하지 않음"으로 기록합니다. 조정 CLI를 배포하는 제품 제조사는 자체 IEC 62366 사용적합성 엔지니어링 파일에서 `usability/handoff.json`에 문서화된 잔여 사용 오류 위험을 검토하고 완화해야 합니다.
- **외부 SOUP**: TLS(`OpenSSL`), SQLite(`libsqlite3`), AEAD/해싱(`Monocypher`·`PicoSHA2`), 선택형 `kcenon` C++ 런타임 라이브러리 및 호스트 OS 라이브러리는 [spec/soup-inventory.ko.md](../spec/soup-inventory.ko.md)에 등재되며 90일 검토 주기와 72시간 보안 권고 SLA(`SECURITY.md`)를 적용해 `sbom.cdx.json`으로 추적합니다.

## 4. 도구 적격성 검증 키트 실행

평가할 컴파일러와 같은 디렉터리에 있는 `libsalus_rt.a`를 사용해 적격성 검증 키트를 실행합니다. 합성 예제와 바이너리, 테스트 결과, MIR 추적, 증거 패키지와 보고서를 보관하려면 새 출력 디렉터리를 지정합니다. `--output`을 생략하면 보고서를 출력한 뒤 임시 산출물을 삭제합니다.

```sh
make -C compiler/prototype all
python3 -IB tools/qualification_kit.py --compiler compiler/prototype/build/salus --output sample-evidence
python3 -IB tests/prototype/test_qualification_kit.py -v
```

키트는 Class B 위반 거부와 합성 예제의 감사 결과를 확인하고 AST·MIR·네이티브에서 테스트를 실행한 뒤 릴리스 바이너리도 실행합니다. 추적성 표의 두 행은 하나의 판단 지점을 공유하며, 키트는 해당 위치에서 MIR 분기 양쪽이 모두 실행되었는지 검사합니다. SBOM은 예제 소스만 다루며, 통과 판정은 이 합성 예제에만 적용됩니다. 실제 제품과 의존성, 대상 환경, 도구 적격성은 제품 팀이 별도로 평가해야 합니다.

`salus evidence`는 기본 설정으로 호스트에서 독립 실행형 `--release` 빌드를 새로 생성해 제출된 바이너리와 바이트 단위로 일치할 때만 수락합니다(제출된 바이너리는 직접 실행하지 않습니다). `salus provenance`는 비교 결과를 `host_release_comparison`에 기록하며 `match`일 때만 `reproducible`이 참이고 `profile`이 `release`가 됩니다. 툴체인, 사용자 지정 링크 옵션, 서명이나 백엔드가 달라지면 일치하지 않을 수 있습니다. 이전 macOS 릴리스는 임시 디버그 맵 정보를 제외하도록 다시 빌드합니다. 바이트 일치는 로컬 재현성을 보여 줄 뿐이며, 소스 이력과 서명자 신원은 별도로 검증해야 합니다.

## 5. 제품 제조사 책임

| 산출물 · 활동 | 툴체인 제공자 (Salus) | 제품 제조사 |
|---|---|---|
| 컴파일러·런타임 출처 증명 | 소스, 적격성 검증 키트(`tools/qualification_kit.py`), 알려진 이상 목록 제공 | `provenance.json`에 `salus` 및 `libsalus_rt.a` SHA-256 해시 고정 |
| 대상 환경 빌드 검증 | AST·MIR·네이티브 실행 결과 일치 및 `--release` 바이트 단위 재현성 검증 지원 | 실제 대상 빌드 환경에서 키트 실행 후 `evidence-manifest.json` 보관 |
| SOUP · 보안 권고 관리 | `OpenSSL`, `libsqlite3`, `monocypher`, 어댑터 이력을 `sbom.cdx.json`으로 추적 | 임상 SOUP 영향 평가, 보안 패치·권고(`SECURITY.md`) 검증 및 적용 |
| 사용적합성 · 인허가 승인 | 조정 CLI 사용 위험 인계 자료(`usability/handoff.json`) 제공 | 전체 IEC 62366 사용적합성 파일, 외부 RA 검토, 침투 테스트, 임상 배포 승인 |

도입 조직의 필수 이행 절차는 다음과 같습니다:

1. `provenance.json`에 Salus 컴파일러 바이너리 SHA-256과 타깃 런타임을 고정합니다.
2. 대상 빌드 환경에서 적격성 검증 키트를 실행하고 출력을 제품의 릴리스 증거 패키지(`evidence-manifest.json`)와 함께 보관합니다.
3. [SECURITY.md](../SECURITY.ko.md)에 따라 패치된 릴리스와 보안 권고를 검증합니다.
4. 임상 배포 전에 외부 인허가(RA) 검토, 침투 테스트 및 임상 도메인 승인을 완료합니다(`docs/prereg/g4-decision-package.md`).
