# 보안 정책, 지원 수명주기 및 조정된 취약점 공개(CVD)

> **언어**: [English](SECURITY.md) | **한국어**

이 문서는 Salus의 **목표 GA 지원 수명주기·조정된 취약점 공개(CVD) 정책**과 함께 **현재 Pre-Alpha 단독 유지관리자 역량의 실제 한계**를 정의합니다(`#72`, `#480`, FD&C Act §524B).

> **Pre-Alpha 단독 유지관리자 역량 안내 (`#480`, `#490`)**: 현재 `develop`(`VERSION`과 정합된 `0.2.0-alpha.4` 알파 사전 릴리스, **bus factor = 1**)에서 Salus는 단독 개발자(`kcenon`)가 **최선 노력(best-effort)** 수준으로 유지관리하며 **구속력 있는 응답·분류·지원 SLA를 제공하지 않습니다**. 아래 다년간 지원 기간과 `48시간`·`72시간`·`90일` 목표는 v1.0 GA 인력 충원 및 외부 규제 준비 완료를 전제로 한 **목표 GA(v1.x) 정책 약정**입니다.

## 1. 지원 버전 및 목표 GA 지원 수명주기

| 릴리스 계열 | 보안 지원 기간 | 패치 주기 | SBOM EOL 추적 |
| --- | --- | --- | --- |
| `v1.x` (목표 GA) | 목표 GA 약정: GA 릴리스일로부터 최소 3년(v1.0 GA 인력 확보 조건; 정확한 EOL은 GA 승인 시 확정) | Critical/High: 비정기 긴급 패치; Medium/Low: 분기별(목표) | 모든 SOUP 구성 요소는 `sbom.cdx.json`에 `salus:support_status`와 `salus:eol_date`를 포함 |
| Pre-Alpha / Pre-v1 (`develop`) | **보장 없음 (최선 노력 지원; bus factor = 1)** | `develop`에서 상시 최선 노력 반영 | 네이티브 `salus sbom`(`CycloneDX` / `SPDX`)으로 추적 |

## 2. 비공개 제보 채널 및 초기 접수 확인

- **비공개 채널**: 보안 취약점이나 안전 관련 컴파일러·런타임 결함은 `kcenon/salus-lang`의 GitHub Private Vulnerability Reporting을 통해 비공개로 제보합니다(패치되지 않은 취약점에 대해서는 공개 이슈를 열지 않습니다).
- **현재 Pre-Alpha 초기 접수 확인**: 단독 유지관리자(`kcenon`)의 역량 범위 내에서 최선 노력으로 응답합니다.
- **목표 GA 초기 접수 확인 SLA(v1.x 전용)**: v1.0 GA 유지보수 인력 가동 시 제보 접수 후 **48시간** 이내에 확인하고 내부 추적 ID(`CVD-YYYY-NNN`)를 부여한 뒤 분류(triage)를 시작합니다.

## 3. 영향 평가 및 영향받는 버전 식별

1. 고정된 커밋과 툴체인 환경을 기준으로 결함을 재현합니다.
2. 심각도(`critical`, `high`, `medium`, `low`)와 임상 안전 영향(IEC 62304 Class A/B)을 분류합니다.
3. 각 릴리스에 보관된 CycloneDX SBOM(`sbom.cdx.json`)과 영향받는 구성 요소 및 버전 범위를 대조하여 영향을 받는 모든 릴리스 버전을 식별합니다.

## 4. 사용자 통지 및 보안 권고 게시

- 다음 내용을 명시한 구조화된 보안 권고(security advisory)를 게시합니다:
  - 추적 ID, 심각도, 영향받는 릴리스 버전 및 영향받지 않는 릴리스 버전
  - 필요한 완화 조치 또는 우회 방법
  - 패치된 릴리스 버전과 기대 SHA-256 바이너리 다이제스트
- 갱신된 `SHA256SUMS` 및 `provenance.json`과 함께 GitHub Security Advisories와 릴리스 노트를 통해 통지합니다.

## 5. 패치 배포 및 검증 책임

- **유지관리자 책임**: 재현 가능한 릴리스 아카이브(`<artifact>.provenance.json`, 스키마 `salus.toolchain_release_provenance.v1`), 갱신된 CycloneDX SBOM(`<artifact>.cyclonedx.sbom.json`), `SHA256SUMS`, GitHub OIDC/Sigstore 아티팩트 증명(`actions/attest-build-provenance`, `actions/attest-sbom`) 및 회귀 테스트를 제공합니다.
- **운영자/배포자 책임**: 패치된 빌드를 서비스에 투입하기 전에 내려받은 툴체인 아카이브를 `SHA256SUMS` 및 GitHub OIDC 증명(`gh attestation verify`)으로 검증하고, 컴파일된 Salus 프로그램 바이너리는 네이티브 `salus provenance`(`salus.provenance.v1`)와 `salus verify-binary --provenance` 및 배포 무결성 자가 점검(`check_deployment_integrity`)으로 검증합니다.

## 6. 내부 기록 및 모의 결함 대응 훈련

- **G4 규제 판정 패키지**: [docs/prereg/g4-decision-package.md](docs/prereg/g4-decision-package.md)
- **자동화된 모의 CVD 훈련**: `python3 -IB tools/cvd_drill.py`
- **검증 테스트 스위트**: `python3 -IB tests/prototype/test_cvd_drill.py -v`

## SOUP 수명 주기 검토 및 업스트림 권고 분류 SLA

Pre-Alpha(`develop`) 단계에서는 의존성 갱신을 최선 노력으로 수행하며, 아래 주기는 현재 [`tools/cvd_drill.py`](tools/cvd_drill.py) 모의 훈련으로만 점검되는 **목표 v1.x GA 약정**입니다(`#480`, `#485`):

- **목표 GA 90일 정기 검토 및 출시 전 갱신**: [`spec/soup-inventory.ko.md`](spec/soup-inventory.ko.md)와 [`runtime/adapters/kcenon.lock.json`](runtime/adapters/kcenon.lock.json)에 등록된 모든 SOUP 항목은 최소 **90일**마다(`SOUP_REVIEW_CADENCE_DAYS = 90`) 그리고 모든 릴리스 후보 태그 발행 전에 정기 검토하여 지원 상태(`support_status`), 지원 종료일(`eol_date`), 업스트림 CVE 현황을 갱신하는 것을 목표로 합니다.
- **목표 GA 72시간 업스트림 SOUP 권고 분류 SLA**: GA 유지보수 역량 확보 시 내장·링크·`kcenon` SOUP 구성 요소에 영향을 미치는 신규 CVE 또는 업스트림 보안 권고는 48시간 최초 접수 확인 목표와 별도로 **72시간** 이내(`MAX_SOUP_TRIAGE_HOURS = 72`)에 영향도와 완화 조치를 분류하고 [`tools/cvd_drill.py`](tools/cvd_drill.py) 점검 기록에 반영하는 것을 목표로 합니다.
