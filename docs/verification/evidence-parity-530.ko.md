# 이슈 #530 필드별 동등성 비교: `tools/salus_evidence.py` vs 네이티브 `salus evidence`

> **언어**: [English](evidence-parity-530.md) | **한국어**

이 동등성 대조표는 `#530`의 일환으로 폐기된 `tools/salus_evidence.py`(`salus-evidence-package-v1`) 래퍼의 모든 입력, 검증 게이트, 출력 증거 산출물을 네이티브 `compiler/prototype/build/salus` 하위 명령과 1:1로 매핑합니다.

## 검증 게이트 및 프로파일 강제

| 점검 항목 / 요구사항 | 폐기된 Python (`tools/salus_evidence.py`) | 네이티브 CLI (`salus evidence --usability-handoff`) | 상태 / 근거 |
|---|---|---|---|
| 비릴리스 프로파일 거부 (G4 기준 6) | 문자열 확인 `profile == "release"`, `provenance.get("profile") == "release"`, `provenance.get("reproducible") is True`, `host_release_comparison == "match"` | 기본 standalone/kcenon `--release` 호스트 바이너리를 항상 다시 빌드하고(`salus::mir::matches_host_release`) 정확한 바이너리 바이트를 대조 | 네이티브 CLI에서 강화됨(합성 JSON 메타데이터 전달로 우회 불가) |
| 유효한 릴리스 `binary_digest` | `_is_hex64(provenance.get("binary_digest"))` | `salus::replay::source_digest`를 통해 `--binary` 파일 바이트에서 직접 `binary_digest` 계산 | 네이티브 CLI에서 강화됨(JSON 신뢰 대신 바이너리에서 직접 계산) |
| IEC 62304 안전 등급 확인 | `"A"` 또는 `"B"` 허용, 그 외 `E_EVIDENCE_CLASS` 발생 | `--safety-class A\|B` 플래그 + `salus::detail::analyze(..., safety_class)` 강제 | 동등함(잘못된 등급이나 분석 위반 시 종료 코드 2로 fail-closed 종료) |
| 사용적합성 인계 검증 (`E_EVIDENCE_USABILITY`) | 비어 있지 않은 문자열 `formative_usability`, 음이 아닌 정수(bool 제외) `representative_user_participants`, 비어 있지 않은 `residual_use_risks`, 비어 있지 않은 `manufacturer_duties` 요구 | `--usability-handoff FILE`이 출력 디렉터리 생성 전에 `formative_usability`, `representative_user_participants`(엄격한 `Type::Int >= 0`), `residual_use_risks`(`array_len >= 1`), `manufacturer_duties`(`array_len >= 1`) 검증 | 1:1 동등(`compiler/prototype/cli/cli_sbom.cpp` + `compiler/prototype/runtime/live_io.cpp`); 디렉터리 생성 전에 `E_EVIDENCE_USABILITY`(종료 코드 2)로 실패 |
| 입력 자기 덮어쓰기 방지 | `out_dir`에 직접 쓰기 | `--binary`, 입력 소스/프로젝트, 연결된 모듈 및 `--usability-handoff`에 대해 `manifest.json`과 `usability/handoff.json`의 경로 동등성(`aliases_output`) 검사 | 네이티브 CLI에서 강화됨 |

## 출력 증거 산출물

| Python 패키지 산출물 (`evidence/`) | 네이티브 동등 산출물 | 동등성 비고 |
|---|---|---|
| `evidence/evidence-manifest.json` (`file_sha256`, `product`, `safety_class`, `profile`) | `evidence/manifest.json` (`schema: "salus.evidence.v1"`, `release_only: true`, `safety_class`, `runtime_backend`, `entry`, `source_digest`, `mir_digest`, `binary_digest`, `binary_size`, `mir_decision_points`, `plaintext_allows`, `unsafe_blocks`, `extern_functions`, 선택적 `kcenon_lock_digest`, 선택적 `usability_handoff` + `usability_handoff_sha256`, `bundle_digest`) | `bundle_digest`가 `usability_handoff_sha256`을 포함한 모든 매니페스트 필드를 봉인합니다. 아래의 하위 JSON 증거 산출물은 전체 적격성 검증 키트(`tools/qualification_kit.py`) 조립 시 네이티브 CLI 하위 명령으로 직접 생성합니다. |
| `evidence/usability/handoff.json` | `salus evidence --usability-handoff FILE`이 원자적으로 기록하는 `evidence/usability/handoff.json` | G4 기준과 연관된 잔여 사용 위험 인계 자료를 네이티브로 보존하고 `usability_handoff_sha256`을 `manifest.json` 및 `bundle_digest`에 결합 |
| `evidence/provenance.json` | `salus provenance -b BIN --json FILE` (`salus.provenance.v1`) | 네이티브 컴파일러 CLI가 직접 생성(`tools/qualification_kit.py`가 원시 네이티브 JSON 출력을 그대로 기록) |
| `evidence/sbom.cdx.json` | `salus sbom --json FILE` (CycloneDX 1.5) 및 전체 릴리스 타볼용 `tools/generate_release_sbom.py` | 네이티브 컴파일러 CLI가 직접 생성 |
| `evidence/traceability.json` | `salus coverage-matrix --json FILE` + `salus trace` + `salus run --engine mir --trace-mir` | `tools/qualification_kit.py`에서 네이티브 커버리지/추적 출력으로부터 조립 |
| `evidence/unsafe-audit.json` | `salus audit --safety-class A\|B --json FILE` | 네이티브 컴파일러 CLI가 직접 생성(`manifest.json`에도 `unsafe_blocks`, `plaintext_allows`, `extern_functions` 요약 개수 기록) |
