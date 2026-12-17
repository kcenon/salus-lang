# 보안 정책, 지원 수명주기 및 조정된 취약점 공개(CVD)

> **언어**: [English](SECURITY.md) | **한국어**

이 문서는 Salus의 공식 지원 수명주기, 비공개 결함·취약점 제보 채널, 영향 평가, 사용자 통지 및 패치 검증 책임을 정의합니다(`#72`, FD&C Act §524B).

## 1. 지원 버전 및 지원 수명주기

| 릴리스 계열 | 보안 지원 기간 | 패치 주기 | SBOM EOL 추적 |
| --- | --- | --- | --- |
| `v1.x` (GA) | GA 릴리스일로부터 최소 3년(정확한 EOL은 GA 승인 시 확정) | Critical/High: 비정기 긴급 패치; Medium/Low: 분기별 | 모든 SOUP 구성 요소는 `sbom.cdx.json`에 `salus:support_status`와 `salus:eol_date`를 포함 |
| Pre-v1 (`develop`) | 개발 중 최선 노력(best-effort) 지원 | `develop`에서 상시 반영 | `tools/salus_sbom_provenance.py`로 추적 |

## 2. 비공개 제보 채널 및 초기 접수 확인

- **비공개 채널**: 보안 취약점이나 안전 관련 컴파일러·런타임 결함은 `kcenon/salus-lang`의 GitHub Private Vulnerability Reporting을 통해 비공개로 제보합니다(패치되지 않은 취약점에 대해서는 공개 이슈를 열지 않습니다).
- **초기 접수 확인 SLA**: 제보 접수 후 **48시간** 이내에 유지관리자(`kcenon`)가 확인하고 내부 추적 ID(`CVD-YYYY-NNN`)를 부여한 뒤 분류(triage)를 시작합니다.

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

- **유지관리자 책임**: 재현 가능한 패치 릴리스(`provenance.json`), 갱신된 `sbom.cdx.json`, 서명된 `SHA256SUMS` 및 회귀 테스트를 제공합니다.
- **운영자/배포자 책임**: 패치된 빌드를 서비스에 투입하기 전에 내려받은 바이너리를 `SHA256SUMS`와 대조 검증하고 `salus verify-binary` 및 배포 무결성 자가 점검(`check_deployment_integrity`)을 실행합니다.

## 6. 내부 기록 및 모의 결함 대응 훈련

- **G4 규제 판정 패키지**: [docs/prereg/g4-decision-package.md](docs/prereg/g4-decision-package.md)
- **자동화된 모의 CVD 훈련**: `python3 -IB tools/cvd_drill.py`
- **검증 테스트 스위트**: `python3 -IB tests/prototype/test_cvd_drill.py -v`
