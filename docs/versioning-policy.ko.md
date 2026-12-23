# Salus 버전 관리·호환성·지원 중단(Deprecation) 정책

> **언어**: [English](versioning-policy.md) | **한국어**

- **단일 기준 버전 파일**: [`VERSION`](../VERSION) (`0.2.0-alpha.4`)
- **상태**: Pre-Alpha 엔지니어링 정책 (`clinical_regulatory_ready: false`, `v1_release_ready: false`, 단독 메인테이너 `bus factor = 1`)
- **추적 이슈**: [#479](https://github.com/kcenon/salus-lang/issues/479) · [#490](https://github.com/kcenon/salus-lang/issues/490) · [보안 정책](../SECURITY.ko.md)

---

## 1. 릴리스 트레인과 SemVer 2.0 체계

Salus는 저장소 루트 [`VERSION`](../VERSION)을 단일 기준점(single source of truth)으로 하는 **Semantic Versioning 2.0 (`MAJOR.MINOR.PATCH[-PRERELEASE]`)** 규칙을 따릅니다.

| 단계 | 태그 / `VERSION` 형식 | GitHub Release 플래그 | 의도된 범위와 대상 |
|---|---|---|---|
| **Pre-Alpha -> Alpha** | `0.2.0-alpha.N`, `0.3.0-alpha.N` | 사전 릴리스(`--prerelease`) | 보수적 재평가 개선 마일스톤, POSIX 툴체인 강화(`x86_64-unknown-linux-gnu`, `aarch64-unknown-linux-gnu`, `aarch64-apple-darwin`), 합성 데이터 평가 전용 |
| **Beta** | `0.Y.0-beta.N` | 사전 릴리스(`--prerelease`) | `Class A/B` 문법·표준 라이브러리 인터페이스 고정 및 멀티 플랫폼 적격성 사전 리허설 |
| **Release Candidate** | `1.0.0-rc.N` | 사전 릴리스(`--prerelease`) | 외부 인적 규제·보안 검토(`#32`, `#71`, `#73`) 조건을 충족할 때의 GA 동결 후보 |
| **정식 출시(GA)** | `1.0.0` (`v1.x`) | 정식 릴리스 | Class A/B 의료 시스템 툴체인 (`#32` 승인 및 `bus factor > 1` 인력 확보 조건) |

> [!IMPORTANT]
> `v0.2.0-alpha.4` 같은 알파/베타 Git 태그는 소프트웨어 형상 관리, SBOM·출처(provenance) 추적성, 재현 빌드 검증을 위한 엔지니어링 기준선입니다. 임상 적합성, IEC 62304 도구 적격성 평가, 실제 환자 환경 사용 승인을 의미하지 않습니다(`clinical_regulatory_ready: false`).

---

## 2. 단일 기준 버전(Single Source of Truth) 매핑

모든 구성 요소는 루트 [`VERSION`](../VERSION)(`0.2.0-alpha.4`)과 일치하도록 자동 검증됩니다.

| 배포/실행 대상 | 바인딩 방식 | 일치 검증 규칙 |
|---|---|---|
| **컴파일러 CLI 및 `version.hpp`** | `compiler/prototype/version.hpp`의 `salus::kSalusVersion` (`salus --version`) | `tests/prototype/test_cli_lint_and_safety_class.py`와 `release-multiplatform.yml`이 검증 |
| **LSP 서버 (`salus lsp`)** | `initialize` 응답의 `result.serverInfo.version`이 `salus::kSalusVersion` 사용 | 기존 불일치 값 `0.4.0` 제거 |
| **CycloneDX / SPDX SBOM** | `salus sbom`이 `salus`, `libsalus_rt`, C99 shim 버전에 `salus::kSalusVersion` 기록 | `compiler/prototype/cli/cli_sbom.cpp`의 고정 문자열 `0.1.6` 제거 |
| **적격성 검증 키트** | `tools/qualification_kit.py`가 `ROOT / "VERSION"`에서 `TOOL_VERSION` 읽기 | `salus --version == f"salus {TOOL_VERSION}"` 강제 |
| **OCI 컨테이너 (`Dockerfile`)** | `ARG SALUS_VERSION=0.2.0-alpha.4` 및 `docker-multiarch.yml`의 `VERSION` 주입 | `org.opencontainers.image.version` 레이블에 반영 |
| **VS Code 확장 (`.vsix`)** | `editors/vscode/package.json`에는 `VERSION`의 숫자 코어(`0.2.0`)를 기록하고, `package.cjs`가 코어 일치 검증 후 사전 릴리스 접미사가 있으면 `vsce package --pre-release` 전달 | VS Code Marketplace와 `@vscode/vsce`가 `-alpha.N` 접미사를 허용하지 않는 제약 대응 |
| **Git 태그 및 Release** | 태그 `v<VERSION>`(`v0.2.0-alpha.4`); `release-multiplatform.yml`이 `${GITHUB_REF_NAME#v} == VERSION` 검증 | `.tar.gz`, `.vsix`, `SHA256SUMS`, `.cyclonedx.sbom.json`, `.provenance.json` 및 GitHub OIDC/Sigstore 아티팩트 증명 업로드 |

---

## 3. 호환성 보장 범위 (`v0.x` vs. `v1.0+`)

| 인터페이스 | `v0.x` (Pre-Alpha / Alpha / Beta) | `v1.0+` (목표 GA) |
|---|---|---|
| **핵심 언어 및 3-엔진 의미론** | 3개 실행 엔진 일관성을 우선하며 마이너(`0.Y.0`) 개정 시 릴리스 노트와 Claim Ledger 갱신을 동반해 정리 가능 | 주 버전(`1.x`) 내 하위 호환 유지 |
| **표준 라이브러리 (`stdlib/salus/*.sal`)** | 프로토타입 API(`23/24`종 `#![safety_class(B)]`, `salus.net` Class A)는 마이너 버전에서 검증·오류 세분화 가능 | 공개 시그니처 SemVer 준수 및 유예 기간 유지 |
| **flat C ABI (`runtime/abi/salus_rt_*.h`)** | 구조체 레이아웃과 ABI 오류 코드는 명시적으로 버전을 관리하며 호환되지 않는 변경 시 `0.Y.0` 마이너 올림 | 주 버전 내 하위 호환 추가 확장만 허용 |
| **CLI JSON 스키마 및 `.salrec`** | `salus.provenance.v1`, `salus.evidence.v1`, `salus-g4-review-dossier-v1`, CycloneDX 1.5, SPDX 2.3, `.salrec` `SALREC01`/`SALREC02`는 새 스키마 ID 또는 하위 호환 필드 추가로만 진화 | 주 버전(`1.x`) 전반에서 기존 스키마 리더 유지 |
| **LSP / DAP / VS Code 설정** | `sources 1`, `revisions 1` 등 기능 협상 플래그 기반 호환 | 하위 호환 기능 협상 유지 |

---

## 4. 지원 중단(Deprecation) 예고 기간 및 보안 예외

1. **`v0.x` (Pre-Alpha / Alpha / Beta)**:
   - 보안·안전 긴급 수정을 제외한 계획된 호환성 변경은 최소 **1개 마이너 릴리스** 전에 릴리스 노트·문서·CLI 경고를 통해 안내합니다.
   - `v0.2.0-alpha.1` 이전의 파편화된 개발 버전 표기(`0.1.6`, LSP `0.4.0`, VS Code `0.39.0` -> `0.2.0` pre-release)는 `v0.2.0-alpha.1` 기준선부터 즉시 단일 `VERSION` 체계로 통합합니다.
2. **`v1.0+` (목표 GA)**:
   - 지원 중단 대상 API, CLI 플래그, 스키마 필드는 컴파일·린트·CLI 경고와 함께 최소 **2개 마이너 릴리스 또는 12개월** 중 긴 기간 동안 동작을 유지한 뒤 다음 주 버전(`v2.0.0`)에서 제거합니다.
3. **보안 및 환자 안전 예외**:
   - 암호화 하향(downgrade), 메모리 안전성 결함, fail-open 검증 취약점, SOUP CVE 대응은 패치 릴리스에서 즉시 차단(fail-closed) 변경을 적용할 수 있으며, [보안 정책](../SECURITY.ko.md) 권고와 SBOM/`[CL-*]` 갱신을 함께 게시합니다.
4. **지원 플랫폼 정책**:
   - `v0.x` 및 `v1.0`은 [ADR-013](adr/adr-013-posix-v1-platform-policy.ko.md)에 따라 POSIX 호스트(`x86_64-unknown-linux-gnu`, `aarch64-unknown-linux-gnu`, `aarch64-apple-darwin`)만 지원하며 네이티브 Windows 타깃(`#89`)은 fail-closed 차단합니다.
