# M1 합성 FHIR R4 말뭉치

> **언어**: [English](README.md) | **한국어**

FHIR **R4 4.0.1**에서 §5.3의 구조와 표현 경계를 대조한다. 신규 합성 JSON 리소스 9개와 기존 M2 세 스냅샷에 있는 최종 `Patient` 표현 5개를 사용한다. M2 리소스는 `patients`에서 직접 읽는다. 두 구현이 부여한 리소스 ID의 차이를 없애거나 원본을 복사하지 않는다. [신규 리소스](corpus/) · [M2 결과 표현](../m2-equivalence/examples/) · [FHIR 설계](../../docs/05-network-hl7.md#53-fhir)

| 파일 | 고정한 기대값 |
|---|---|
| `study-available`, `study-entered-in-error` | 같은 합성 Study UID에 `available`과 `entered-in-error` 두 상태를 둔다. `subject.reference`는 기존 M2 기준 자료의 `Patient/p-71`이다. |
| `study-missing-status`, `study-missing-subject`, `study-invalid-status` | 각각 `status`와 `_status` 동시 누락, `subject` 누락, 허용 목록 밖의 `complete`를 확인한다. |
| `patient-primitive-extension` | `birthDate` 값 없이 `_birthDate.extension`에 `data-absent-reason=unknown`을 둔다. 별도 일반 확장은 그대로 보존할 대상으로 둔다. |
| `patient-unknown-modifier` | 합성 미인식 URL은 `modifierExtension`에 있다. JSON 구조가 통과해도 의미를 확인할 수 없는 수정 확장이다. 향후 Salus 타입 접근의 `UnknownModifier`를 대조할 입력으로 둔다. |
| `observation-decimal`, `observation-quoted-decimal` | 수량의 원시 JSON 숫자 토큰 `1.50`과 인용된 문자열 `"1.50"`을 구분한다. 후자는 R4 수량의 숫자 타입에 맞지 않는다. |

R4 `ImagingStudy.status`와 `subject`의 카디널리티는 각각 1..1이다. `subject`는 Patient·Device·Group을 가리킬 수 있으며 이 말뭉치에서만 Patient를 고정했다. JSON의 원시 단일 값은 `_birthDate`처럼 밑줄 동반 객체에 확장이 있고 값이 없을 수 있다. 원시 decimal은 JSON 숫자이며 `1.50`의 뒤 0은 정밀도 정보다. 이 말뭉치의 토큰 검사는 수치 비교 대신 숫자 토큰 철자를 읽는다. [R4 ImagingStudy](https://hl7.org/fhir/R4/imagingstudy.html) · [R4 JSON 원시값](https://hl7.org/fhir/R4/json.html#primitive) · [R4 decimal](https://hl7.org/fhir/R4/datatypes.html#decimal) · [Data Absent Reason 확장](https://hl7.org/fhir/R4/extension-data-absent-reason.html)

## 두 검증 경로

오프라인 시험은 위 고정 필드와 토큰, M2에서 재사용하는 리소스 ID를 검사한다. `study_issue`는 이 말뭉치의 구조 거부 세 가지를 확인하는 좁은 검사다. 외부 참조 해석, series·instance와 절차·사유, 다른 구조 불변식 및 확장의 의미는 별도 범위다. `entered-in-error`는 본문 상태만 확인한다.

```sh
python3 -IB -m unittest discover -s tests/m1 -p test_fhir_corpus.py
```

공식 자료를 지정한 추가 시험은 배포된 R4 JSON Schema(draft-06)의 해당 리소스 정의를 `jsonschema` 4.23.0으로 실행한다. 공식 `ImagingStudy` StructureDefinition은 별도로 카디널리티·대상 타입·필수 바인딩을 대조한다. 원본 파일은 작업 디렉터리 밖에 내려받으며, SHA-256은 시험 소스에 고정했다. [공식 R4 JSON Schema ZIP](https://hl7.org/fhir/R4/fhir.schema.json.zip) · [공식 R4 ImagingStudy StructureDefinition](https://hl7.org/fhir/R4/imagingstudy.profile.json) · [R4 검증 방식](https://hl7.org/fhir/R4/validation.html)

```sh
fhir_work=$(mktemp -d)
python3 -m venv "$fhir_work/venv"
"$fhir_work/venv/bin/python" -m pip install 'jsonschema==4.23.0'
curl -fsSL https://hl7.org/fhir/R4/fhir.schema.json.zip -o "$fhir_work/schema.zip"
unzip -p "$fhir_work/schema.zip" fhir.schema.json > "$fhir_work/fhir.schema.json"
curl -fsSL https://hl7.org/fhir/R4/imagingstudy.profile.json -o "$fhir_work/imagingstudy.profile.json"
SALUS_FHIR_R4_DIR="$fhir_work" "$fhir_work/venv/bin/python" -IB -m unittest discover -s tests/m1 -p test_fhir_corpus.py
```

실행 결과, 공식 JSON Schema가 신규 리소스 9개 중 6개와 M2의 `Patient` 5개를 받아들였다. `subject` 누락, 상태 `complete`, 문자열 decimal은 각각 `required`·`enum`·`type` 오류였다. `status`와 `_status`가 모두 없는 경우는 공개 JSON Schema를 통과했다. 공식 StructureDefinition의 1..1과 대조해 이 사례는 별도 국소 검사에서 거부했다. 이 결과는 공개 스키마로 확인할 수 있는 범위이며, 공식 Java Validator 실행·프로파일·참조·용어 적합성 판정은 별도다. 두 확장 입력의 보존과 차단, 소수점 철자의 Salus 왕복 검증도 P3 구현에 남아 있다. [시험과 고정 해시](../../tests/m1/test_fhir_corpus.py)

2026-11-24 기준판 `a275d61`에서 파일을 만들기 전에 고정 시험을 실행해 파일 누락 오류 8건을 확인했다. 파일을 추가한 뒤 오프라인 4/4, 공식 자료를 공급한 실행 6/6이 통과했다.
