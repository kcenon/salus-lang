# M1 HL7 v2 용어 사전

> **언어**: [English](README.md) | **한국어**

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

THO 7.5.0의 안내는 HL7이 만든 용어 콘텐츠에 CC0를 적용하며, 제3자 콘텐츠 및 전체 HL7 v2 메시지 명세의 이용 조건은 별도다. 재배포하는 변형물은 HL7 원본과 구분하고 HL7이 보증하거나 승인한 것으로 표시하지 않는다. 이 작업은 원본 및 결과 파일을 로컬에 두며 생성기와 자체 시험만 저장소에 둔다. 원시 말뭉치는 아래에 기록한다. 버전별 스키마와 나머지 M1 산출물은 별도다. [THO 7.5.0 이용 조건](https://terminology.hl7.org/7.5.0/en/license.html)

## 합성 원시 HL7 말뭉치

[원시 파일](corpus/)은 전부 합성 데이터다. 각 세그먼트를 단일 CR(`0D`)로 끝내며 LF·BOM·MLLP 경계 바이트를 담지 않는다. 파일별 SHA-256으로 원시 바이트를 고정하고 Git의 줄 끝 변환을 해제했다. 요청 6개와 ACK 5개에 대해 별도로 적은 기대 필드를 원시 바이트에서 읽어 대조한다. [원시 해시 목록](corpus/SHA256SUMS) · [고정 기대값과 시험](../../tests/m1/test_hl7_corpus.py)

| 요청 | 구조·메시지 판 | 인코딩과 검증할 내용 | 함께 둔 응답 |
|---|---|---|---|
| [A01 원본](corpus/a01-original.hl7) | `ADT^A01^ADT_A01`, 2.5.1 | MSH-18 생략, 실제 ASCII 바이트. 기존 M2 등록 입력과 동일하다. | original AA |
| [A01 PID-3 누락](corpus/a01-missing-id.hl7) | `ADT^A01^ADT_A01`, 2.5.1 | MSH-18 생략, 실제 ASCII 바이트. 기존 M2 거부 입력과 동일하다. | original AE와 ERR-3의 101, ERR-4의 E |
| [A08 갱신](corpus/a08-enhanced-utf8.hl7) | `ADT^A08^ADT_A01`, 2.5.1 | `UNICODE UTF-8`. PID-5에 미리 조합된 희귀 음절 `힣`(U+D7A3)과 한자 `漢字`를 넣었다. MSH-15/16은 AL/AL이다. | enhanced 수락 CA와 나중의 애플리케이션 AA |
| [A40 병합](corpus/a40-euc-kr.hl7) | `ADT^A40^ADT_A39`, 2.5.1 | `KS X 1001` 선언의 이 시험은 EUC-KR 바이트를 쓴다. PID-5의 `한`·`漢`·`字`는 각각 선택한 2바이트 매핑이다. PID-3의 생존 식별자와 MRG-1의 이전 식별자를 대조한다. | — |
| [ORM 오더](corpus/orm-o01-ascii.hl7) | `ORM^O01^ORM_O01`, 2.3.1 | `ASCII`. ORC-1 `NW`, 오더 ID, OBR-4 절차와 이 예제의 OBR-18 검사 번호를 대조한다. | — |
| [OMI 영상 오더](corpus/omi-o23-ascii.hl7) | `OMI^O23^OMI_O23`, 2.5.1 | `ASCII`. ORC·OBR 뒤 IPC의 검사 번호·절차·검사 UID·단계·모달리티를 둔다. MSH-15/16은 AL/NE다. | enhanced 수락 CA |

A01·A08·A40의 구조와 병합 방향은 HL7 v2.5.1 제3장을, ORM과 OMI의 구조는 각 메시지 판의 제4장을 참고했다. IPC의 검사 번호 등은 IHE 방사선 기술 프레임워크의 ORM→OMI 필드 이동과도 대조했다. OMI는 기본 오더 메시지의 일부 필드를 고정한 예로, IHE RAD-4의 전체 요구 조건이나 ORI의 애플리케이션 응답을 시험하지 않는다. ORM의 ORR도 별도다. [HL7 v2.5.1 환자 관리](https://hl7.eu/HL7v2x/v251/std251/ch03.html) · [HL7 v2.3.1 오더](https://www.hl7.eu/HL7v2x/v231/std231/CH4.html) · [HL7 v2.5.1 오더 §4.4.12–13](https://hl7.eu/HL7v2x/v251/std251/ch04.html) · [IHE Radiology TF-2x Appendix N](https://www.ihe.net/uploadedFiles/Documents/Radiology/IHE_RAD_TF_Vol2x.pdf)

응답마다 송·수신 애플리케이션과 시설을 뒤집고 응답 자체의 MSH-10을 별도로 부여했다. MSA-2는 원 요청의 MSH-10과 일치한다. A08의 수락과 애플리케이션 응답은 서로 다른 메시지 판별 ID와 시각을 사용하며, 시험은 이 두 응답을 별도 단계로 대조한다. UTF-8 A08의 PID-5는 `ed 9e a3 5e e6 bc a2 e5 ad 97`, EUC-KR A40은 `c7 d1 5e f9 d3 ed ae`로 고정했다. CPython의 `euc_kr`이 `힣`을 여덟 바이트 조합으로 처리한다는 별도 관측은 이 음절의 KS X 1001 단일 2바이트 매핑이나 수신 장비 지원을 뜻하지 않는다. [HL7 v2.5.1 제2장 §§2.9·2.15.8](https://www.hl7.eu/HL7v2x/v251/std251/ch02.html) · [문자셋 표 0211](https://terminology.hl7.org/7.5.0/en/CodeSystem-v2-0211.html) · [CPython EUC-KR 구현](https://github.com/python/cpython/blob/v3.13.0/Modules/cjkcodecs/_codecs_kr.c#L50-L140)

```sh
python3 -IB -m unittest discover -s tests/m1 -p test_hl7_corpus.py
(cd review/m1-hl7/corpus && shasum -a 256 -c SHA256SUMS)
```

2026-11-24 기준판 `9901c70` 위에서 작성한 여섯 고정 시험은 파일을 만들기 전에 목록 실패 1건과 파일 누락 오류 16건을 냈다. 작성 과정에서 독립 기대값 대조로 A01 AA의 잘못된 수신 애플리케이션을 찾아 바로잡았다. 해시와 응답 단계 시험까지 합친 최종 시험은 8/8이며 원시 파일 11개의 해시가 일치했다.

M2의 실제 지원 비교는 위 A01 원본·PID-3 누락 요청을 포함하는 등록 훈련·재전송 사례에 한한다. macOS arm64의 파이프 리허설에서 두 등록 사례를 실행해 Rust 1.90.0과 Salus AST·MIR·네이티브가 모두 독립 기대값과 일치했고, 세 Salus 실행기 각각은 Rust 결과와도 일치했다. 현재 처리기는 지원하는 A01-T/D·2.5.1 입력에서 MSH-8, -13 이후의 추가 헤더가 비어 있는 경로를 쓴다. 원시 말뭉치의 ACK 자체 ID·시각은 각 시험의 독립 값이며, M2 출력과는 ACK 코드·원 요청 ID·ERR-3만 대응한다. A08·A40, 오더, 명시 문자셋, enhanced ACK의 실제 상호운용과 병합·오더 효과는 아직 이 시험으로 판정하지 않는다. [M2의 실행 경계](../../docs/prereg/m2-a01-equivalence.md)
