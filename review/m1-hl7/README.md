# M1 HL7 v2 용어 사전

[HL7 Terminology 7.5.0](https://terminology.hl7.org/7.5.0/en/index.html)의 영어 CodeSystem JSON 원본 9개에서 Salus가 대조할 35개 표 항목을 추린다. 입력별 SHA-256, 정식 시스템 URI와 CodeSystem 자체의 판 `3.0.0`을 확인한다. THO 릴리스 번호와 MSH-12의 HL7 v2 메시지 판은 별개다. 이 사전의 구조·메시지·이벤트는 각 표의 어휘이고, 메시지 조합의 적합성과 인터페이스의 수신 조건은 별도다. [생성기와 원본 해시](generate_dictionary.py) · [HL7 설계의 버전·ACK 경계](../../docs/05-network-hl7.md#52-hl7-v2)

| 표 | 용도 | 선택한 코드 |
|---|---|---|
| 0003 | MSH-9.2 이벤트 | A01, A08, A40, O01, O23 |
| 0076 | MSH-9.1 메시지 유형 | ACK, ADT, OMI, ORM |
| 0354 | MSH-9.3 메시지 구조 | ACK, ADT_A01, ADT_A39, OMI_O23, ORM_O01 |
| 0008 | MSA-1의 ACK 결과 | AA, AE, AR, CA, CE, CR |
| 0155 | MSH-15/16의 ACK 조건 | AL, ER, NE, SU |
| 0357 | ERR-3 코드 | 101(필수 필드 누락) |
| 0119 | ORC-1 오더 제어 | NW, XO, CA, DC |
| 0104 | MSH-12 메시지 판 | 2.3.1, 2.4, 2.5.1 |
| 0211 | MSH-18 문자셋 표기 | ASCII, KS X 1001, UNICODE UTF-8 |

ADT A01·A08은 `ADT_A01` 구조를, A40은 `ADT_A39` 구조를 사용한다. `ORM^O01`은 기존 오더 인터페이스 대조에, `OMI^O23`은 영상 오더 설계 대조에 남겼다. 원본에서 `O01`과 `ORM_O01`의 상태는 `deprecated`다. 0076의 `ORM`은 상태가 `active`이고 공표 주석은 `4 - Deprecated`다. 사전은 상태와 공표 주석을 그대로 구분한다. [이벤트 0003](https://terminology.hl7.org/7.5.0/en/CodeSystem-v2-0003.html) · [메시지 유형 0076](https://terminology.hl7.org/7.5.0/en/CodeSystem-v2-0076.html) · [구조 0354](https://terminology.hl7.org/7.5.0/en/CodeSystem-v2-0354.html)

AA·AE·AR은 original 응답과 enhanced의 애플리케이션 응답에 쓰인다. CA·CE·CR은 enhanced의 수락 응답 코드다. 같은 `CA`라도 0008에서는 수락 응답, 0119에서는 오더 취소 요청이어서 두 항목을 각각 둔다. 조건 코드와 문자셋 이름을 포함하므로 이후 말뭉치의 어휘를 대조할 수 있다. 실제 enhanced 응답 시점, 문자 인코딩·디코딩, 오더와 환자 병합의 실행 정책은 별도 시험 대상이다. [ACK 0008](https://terminology.hl7.org/7.5.0/en/CodeSystem-v2-0008.html) · [조건 0155](https://terminology.hl7.org/7.5.0/en/CodeSystem-v2-0155.html) · [오더 0119](https://terminology.hl7.org/7.5.0/en/CodeSystem-v2-0119.html) · [문자셋 0211](https://terminology.hl7.org/7.5.0/en/CodeSystem-v2-0211.html)

## 재현

```sh
tho_work=$(mktemp -d)
for table in 0003 0008 0076 0104 0119 0155 0211 0354 0357; do
  curl -fsSL "https://terminology.hl7.org/7.5.0/en/CodeSystem-v2-$table.json" -o "$tho_work/CodeSystem-v2-$table.json" || exit 1
done
python3 -IB review/m1-hl7/generate_dictionary.py "$tho_work" > "$tho_work/salus-hl7.json"
SALUS_HL7_THO_DIR="$tho_work" python3 -IB -m unittest discover -s tests/m1 -p test_hl7_dictionary.py
```

스키마 1의 `tables`는 네 자리 표 번호로 구분한다. 각 표의 `source`는 원본 URL·정식 URI·판·SHA-256을, `concepts`는 코드·표시·상태와 있는 경우 원문의 두 주석을 담는다. 산출물은 `kind: salus_m1_derived_vocabulary`로 표시한다. 오프라인 생성은 파일을 읽어 JSON만 stdout에 쓰고, 원본이나 판이 달라지면 종료 코드 2와 오류로 끝난다.

2026-11-24 기준판 `c8e63b2` 위에서 합성 원본으로 쓴 네 시험은 빈 생성기에서 단언 실패 2건과 출력 해석 오류 2건을 냈고 구현 뒤 통과했다. 공식 원본으로는 기존 M2의 세 합성 스냅샷에 있는 요청 10행과 정규화된 ACK 10행의 코드, ERR-3 한 행을 대조했다. 재전송 중복·거부 입력도 포함한 횟수다. 예를 들어 2.4는 판 표에 있지만 M2에서 해당 입력을 거부한다. 기본 출력과 macOS의 `LC_ALL=en_IE.ISO8859-1` 출력에서 Unicode 이스케이프를 사용하는 같은 JSON을 얻었다. SHA-256은 `998f91ccc54d82ead99639b7be1805fce9091863a2cb4f0c7e397530383fbcee`로 일치했다. 기본 CI는 원본 없이 합성 시험을 실행한다. [시험](../../tests/m1/test_hl7_dictionary.py) · [M2 합성 스냅샷](../m2-equivalence/examples)

THO 7.5.0의 안내는 HL7이 만든 용어 콘텐츠에 CC0를 적용하며, 제3자 콘텐츠 및 전체 HL7 v2 메시지 명세의 이용 조건은 별도다. 재배포하는 변형물은 HL7 원본과 구분하고 HL7이 보증하거나 승인한 것으로 표시하지 않는다. 이 작업은 원본 및 결과 파일을 로컬에 두며 생성기와 자체 시험만 저장소에 둔다. HL7 원시 말뭉치, 버전별 스키마와 나머지 M1 산출물은 별도다. [THO 7.5.0 이용 조건](https://terminology.hl7.org/7.5.0/en/license.html)
