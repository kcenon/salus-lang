# DICOM 메타데이터 비식별화 및 Part 10 인제스트 검증기 (`dicom_deid`)

> **언어**: [English](README.md) | **한국어**

연구용 PACS·의료 AI 학습 파이프라인으로 DICOM 영상을 반출하기 전에, DICOM PS3.15 Basic Application Level Confidentiality Profile에 따라 환자 식별자(`PatientName`, `PatientID`)를 Salus `Phi` 타입으로 격리·가명화하고, SOP Class·Transfer Syntax·UID 형식 및 DICOM Part 10 이진 프리앰블(`128B 0x00 + "DICM"`)을 검증하는 다중 모듈 예제 프로젝트입니다.

## 시연하는 Salus 언어 기능

- **DICOM UID & 표준 클래스 검증 (`text::contains_only`, `text::byte_len`, `enum`)**: DICOM UID 최대 길이(64바이트)와 허용 문자(`0-9`, `.`)를 검사하고, CT/MR Image Storage SOP Class와 Explicit/Implicit VR Little Endian Transfer Syntax를 분류합니다.
- **PHI 비노출 비식별화 (`Phi<str>`, `trace::audit`)**: 원본 `PatientName`·`PatientID`를 PHI 보호 값(`Phi<str>`)으로 감싸 표준 출력·감사 로그·비식별 헤더로 실수 유출되는 것을 컴파일 타임에 차단하고, 결정적 연구용 가명 ID(`SUBJ-...`)와 날짜 이동(date shift)을 적용합니다.
- **DICOM Part 10 이진 프리앰블 (`Bytes`, `bytes::new/push/get/len/drop`)**: 128바이트 `0x00` 프리앰블과 4바이트 `"DICM"` 매직 시그니처(`0x44 0x49 0x43 0x4D`)를 선형 소유 `Bytes` 버퍼로 생성·검증합니다.
- **규제 추적성 (`#[req]`, `#[risk_control]`, `#[verifies]`)**: 비식별화 누락 방지·비표준 SOP 거부·Part 10 무결성 검증을 다루는 요구사항 4건과 위험 통제를 3개 실행 엔진에서 대조 검증합니다.

## 파일 구성

| 파일 | 역할 |
| --- | --- |
| `dicom_deid.salproj` | 프로젝트 진입점, 검사 디렉터리, 요구사항 목록 정의 |
| `dicom_deid.requirements.txt` | 요구사항 ID 4건 (`REQ-DEID-UID`, `REQ-DEID-PROFILE`, `REQ-DEID-DICM`, `REQ-DEID-AUDIT`) |
| `deid/uid.sal` | DICOM UID 문법 검사, SOP Class·Transfer Syntax 화이트리스트 분류 |
| `deid/profile.sal` | `Phi` 기반 PS3.15 비식별화 프로필(가명화 ID, 날짜 이동, 비식별 메타데이터 생성) |
| `deid/part10.sal` | DICOM Part 10 `128B + "DICM"` 프리앰블 빌더·검증기 및 `trace::audit` 인제스트 기록 |
| `main.sal` | CT/MR 비식별화 파이프라인, 비표준 UID/SOP 거부, Part 10 검증 및 `#[verifies]` 테스트 |
| `deid_cli.sal` | `salus.dicom::open_part10` -> `deidentify()` -> `write()` 기반 실 Part 10 `.dcm` CLI 및 fail-closed 검증 |

## 실행과 검증

```sh
# 1. 프로그램 실행 (AST / MIR / LLVM 네이티브)
compiler/prototype/build/salus run examples/dicom_deid/main.sal
compiler/prototype/build/salus run --engine mir examples/dicom_deid/main.sal

# 2. 세 실행기에서 단위 테스트 대조
compiler/prototype/build/salus test --engines=both examples/dicom_deid

# 3. 프로젝트 구조 및 요구사항 추적성 검증
compiler/prototype/build/salus verify examples/dicom_deid/dicom_deid.salproj
```
