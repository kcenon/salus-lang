# M1 산출물과 정상 입력 시드

> **언어**: [English](m1-readiness.md) | **한국어**

2026-11-24 기준판 `85aeb9d` 위에서 §8.3.2의 M1 산출물을 대조했다. M1 자료는 G1 전에 준비하고 트랙 L이 멈추어도 재사용한다. 아래의 기술 관측은 G1·G2·G3·G3b 관문 판정과 별개다. 이 대조에는 새 제품 동작을 포함하지 않았다. [트랙 M 단계](../08-roadmap.ko.md#832-트랙-m의-단계) · [G0 위임 판정과 이후 경계](g0-review.md)

| M1 요구 | 현재 산출물과 관측 | 남은 범위 |
|---|---|---|
| 적합성 말뭉치 | HL7 원시 11개, FHIR R4 신규 자원 9개와 기존 M2 Patient 5개, DICOM Part 10 합성 CT 4개를 기존 판독기로 대조한다. | HL7 A08·A40/오더/enhanced ACK의 종단 간 동작, FHIR의 프로파일·참조·용어 의미와 직렬화, DICOM 전체 IOD 및 상호운용의 제품 판정은 별도다. [HL7](../../review/m1-hl7/README.ko.md#합성-원시-hl7-말뭉치) · [FHIR](../../review/m1-fhir/README.md) · [DICOM](dicom-network.ko.md#m1-합성-part-10-말뭉치) |
| 퍼징 시드의 정상 입력 | 원본을 참조하는 [TSV 목록](../../review/m1-seeds.tsv)에 17개 파일의 경로, SHA-256, 형식과 기대 관측을 적었다. 아래의 기본 시험에서 원본을 읽는다. | 이번 재현은 정상 입력과 지정 범위의 기대 동작 확인에 한한다. 관문별 퍼징의 대상·누적 CPU 시간 및 미해결 크래시 판정은 별도다. [CPU 계상과 범위](verification-cpu-budget.md) |
| 사전 생성기 | 고정 공식 원본으로 UCUM 지원 표기 19개, DICOM PS3.6 요소 5,310행, HL7 THO 선택 용어 35개를 생성한다. 생성 결과의 사용 범위·원본 권리는 각 기록에 있다. | 실제 제품 사전과 소비 코드의 적용 범위·버전은 구현 단계에서 고정한다. [UCUM](m1-unit-oracle.ko.md#ucum-지원-단위-사전-생성) · [DICOM](dicom-network.ko.md#m1-ps36-태그-사전-생성) · [HL7](../../review/m1-hl7/README.md) |
| 시뮬레이터 | MLLP 송신기, 모달리티 SCU, FHIR 목 서버를 사용한다. 목 서버는 저장 뒤의 HTTP 응답 유실과, 저장 전에 보류한 PUT의 조건을 경쟁 커밋 뒤 확인하는 경우를 재현한다. 2026-11-25 대조에서는 모달리티 SCU가 M1 CT 네 파일을 독립 Storage SCP에 보냈다. | G3 현장 장애 연습, 영상 게이트웨이의 사건 경계 및 M4 대조는 별도다. [송신·유실·지연 재현](m2-a01-equivalence.ko.md#m1-시뮬레이터-대조) · [CT 전송 재현](#2026-11-25-g1-전-산출물-재현) |
| 독립 오라클 | UCUM 정의의 분수 환산 오라클과 398건의 대조기, 합성 저장값에서 픽셀을 복원해 HU를 계산하는 42건 오라클이 있다. 기대값에는 생성기나 Salus 처리계의 수치 계산을 사용하지 않는다. | G2 정식 타깃별 원시 비트 관측과 P2 전 동결, G3b의 실제 HU 경로와 비교가 남아 있다. [단위](m1-unit-oracle.ko.md#g2-최소-사례와-채택-기준) · [CT HU](g3b-ct-hu.md) |

## 목록과 판독 증거

목록은 저장소 루트의 상대 경로를 가리킨다. 사례를 복사하거나 다시 직렬화하지 않는다. HL7은 요청 5개와 성공 또는 수락 ACK 4개다. FHIR은 공개 R4 스키마가 받아들이는 JSON 4개다. DICOM은 두 전송 구문과 두 이름 문자셋을 조합한 CT 4개다. M2 스냅샷의 Patient는 기존 FHIR 시험이 컨테이너 JSON에서 읽으며, 독립 리소스 파일 시드로 세지 않는다. 오류·누락·미인식 수정 확장 사례도 기존 말뭉치에 보존했다. TSV의 SHA-256은 `cb134d21ad61a95c3621de331bba6bd23eea5909fd7ca0fb0d594d876e5291ff`다. [목록 검사](../../tests/m1/test_seed_catalog.py)

| 파일 묶음 | 실제 정상 판독과 기대값 |
|---|---|
| HL7 ER7 | 원시 바이트에서 CR 경계, 문자셋, 이벤트·구조, ACK 단계와 원문 제어 ID를 읽는다. 정상 A01 파일은 실제 Rust 및 Salus AST·MIR·네이티브의 등록 리허설에 사용한 원문과 바이트가 같다. 이 사례는 모든 실행에서 상관 AA, Patient 1건 및 등록 감사 1건을 기대한다. 다른 HL7 원문의 판독은 고정 필드의 국소 대조다. [원시 판독](../../tests/m1/test_hl7_corpus.py) · [실제 A01 기대값](../../review/m2-equivalence/examples/reference.json) |
| FHIR R4 | JSON에서 두 ImagingStudy 상태와 Patient 참조, 동반 원시값 확장, decimal 토큰 `1.50`을 대조한다. 판을 고정한 공식 JSON Schema로 선택한 네 자원의 구조도 확인한다. [FHIR 판독과 스키마](../../review/m1-fhir/README.ko.md#두-검증-경로) |
| DICOM Part 10 | 바이트 판독과 독립 pydicom 판독에서 전송 구문·SOP UID·PN 그룹·기하·픽셀을 대조한다. 예상 픽셀은 0, 127, 128, 65535다. [DICOM 판독과 재생성](dicom-network.ko.md#m1-합성-part-10-말뭉치) |

기본 CI는 기존 판독의 정상 사례 목록과 TSV의 전체 경로를 대조하고 파일별 SHA-256을 검사한다. 거부 예제의 올바른 해시를 적더라도 정상 예제 자리를 대신할 수 없는지 별도로 확인한다. 형식과 기대값은 기존 판독 시험에서 대조한다. 공식 FHIR·DICOM·HL7 원본과 독립 디코더를 사용하는 추가 실행의 입력·환경 변수는 위 각 자료의 재현 절에 있다. 원시 HL7 파일 자체는 CR 구분 ER7이며 A01을 송신기에 넣을 때에는 기존 MLLP 경로가 프레임을 씌운다. 아래 명령에는 Python, 시제품 빌드 도구 및 A01 비교용 `PATH`의 `rustc`가 필요하다.

```sh
python3 -IB -m unittest discover -s tests/m1 -p 'test_*.py'
python3 -IB review/m2-equivalence/rehearse.py --engine all --case training-admission
python3 -IB review/m1-units/rehearse.py --engines ast
python3 -IB review/m1-units/rehearse.py --engines both
python3 -IB review/m1-units/rehearse.py --engines both --pressure-pairs
python3 -IB review/m1-hu/oracle.py
```

macOS arm64에서 공식 원본과 독립 판독기를 포함한 M1 시험 62건이 통과했다. 등록 A01은 실행별 고정 기대값 4개와 Rust 기준 대조 3개가 일치했다(Rust 1.90.0). 단위 대조는 수치 88건과 정적 거부 310건이 MIR 및 네이티브 경로에서 모두 기대값과 일치했다. HU 오라클은 합성 입력 42건에서 기대값과 일치했다. 이 기록은 현 호스트의 시제품 및 오프라인 도구 관측이다.

## 2026-11-25 G1 전 산출물 재현

§8.3.2가 정한 다섯 종류의 M1 산출물을 Salus 기준판 `e93f89634520043a6be2c2e3c69f0e71fa26bfc8`에서 재현했다. macOS arm64, Python 3.13.18, rustc 1.90.0, pydicom 3.0.2, pynetdicom 3.0.4, jsonschema 4.23.0을 사용했다.

| M1 산출물 | 새 실행의 관측 |
|---|---|
| 적합성 말뭉치 | 고정 바이트의 HL7 ER7 11개에서 A01·A08·A40·ORM·OMI, 원 응답·enhanced ACK, UTF-8·EUC-KR을 읽었다. FHIR R4 픽스처 9개와 M2 Patient 5개에서 리소스 정의와 값의 경계를 대조했다. DICOM Part 10 네 파일은 다시 생성한 바이트가 원본과 같았고 원시 판독과 pydicom이 두 이름 문자셋, 두 전송 구문, 기하와 픽셀에 일치했다. [HL7 판독 시험](../../tests/m1/test_hl7_corpus.py) · [FHIR 판독 시험](../../tests/m1/test_fhir_corpus.py) · [DICOM 판독 시험](../../tests/m1/test_dicom_corpus.py) |
| 정상 퍼징 시드 | HL7 9개, FHIR 4개, DICOM 4개의 경로와 각각의 SHA-256을 확인했다. TSV 해시는 위 11월 24일 기록과 같다. 각 판독의 정상 입력 집합을 재사용한다. [시드 목록](../../review/m1-seeds.tsv) · [목록 검사](../../tests/m1/test_seed_catalog.py) |
| 사전 생성기 | UCUM 2.2 XML로 표기 19개, DICOM PS3.6 2026d DocBook XML로 5,310행(데이터 요소 5,268·파일 메타 22·디렉터리 19·RTP 1), HL7 THO 7.5.0의 고정 CodeSystem JSON 9개로 35개 항목을 생성했다. 각각 두 번 생성한 파일이 바이트 단위로 같고 아래 해시가 기존 기록과 일치했다. [UCUM 원본과 생성기](m1-unit-oracle.ko.md#ucum-지원-단위-사전-생성) · [DICOM 원본과 생성기](dicom-network.ko.md#m1-ps36-태그-사전-생성) · [HL7 원본과 생성기](../../review/m1-hl7/README.md) |
| 시뮬레이터 | 파이프로 재현한 A01의 Rust·AST·MIR·네이티브가 각 기대값 및 Rust 기준에 일치했다. MLLP TCP와 FHIR HTTP 루프백 시험 13개는 상관 ACK, 저장 후 응답 유실과 재전송, 저장 전 지연과 경쟁 커밋을 포함한다. 새 Storage SCU 시험은 합성 M1 파일 4개를 세 엔진에서 각각 독립 pynetdicom Storage SCP로 보냈다(12회). 받은 명령의 ID·SOP, 협상 구문, 문자셋과 PN 그룹, Study·Series UID, 기하·픽셀 형식·픽셀 바이트, 성공 응답과 정상 release가 일치했다. Verification SCU의 세 엔진 C-ECHO 대조도 통과했다. [A01 실행](../../review/m2-equivalence/rehearse.py) · [FHIR 목 서버 시험](../../tests/m2/test_network.py) · [모달리티 SCU 시험](../../tests/dicom/test_store.py) · [C-ECHO 시험](../../tests/dicom/test_echo.py) |
| 독립 오라클 | UCUM 정의를 별도 유리수로 계산하는 대조는 AST·MIR·네이티브에서 각각 수치 88건, 정적 거부 310건이 일치했다. 별도 압력 후보 39건도 MIR·네이티브에서 일치했다. HU는 합성 셀 바이트에서 직접 저장값과 HU를 계산해 42건(저장 셀 10·선형 6·패딩 3·부적합 17·범위 밖 6)을 고정 기대값과 대조했다. HU 검사도 기존 M1 CI 목록에 포함했다. [단위 대조기](../../review/m1-units/rehearse.py) · [독립 HU 계산](../../review/m1-hu/oracle.py) · [HU 회귀](../../tests/m1/test_hu_oracle.py) |

공식 R4 4.0.1의 JSON Schema SHA-256은 `2230406893b4cf002a4ee1e5e2bbeca22ac5d2d4931b3e9ef7b9594bbc376a01`이고, ImagingStudy StructureDefinition은 `c95aa595a5e78e33d7f7915eb01ea3915e5acfdca4dafee24ebd6af72ec0eb52`다. 상태 누락 같은 사례에서는 JSON Schema가 보고하지 않는 문제도 고정 StructureDefinition의 카디널리티와 국소 판독으로 확인했다. [R4 원본과 검증 범위](../../review/m1-fhir/README.ko.md#두-검증-경로)

| 생성물 | 로컬 출력 SHA-256 |
|---|---|
| UCUM | `d2b27e1256b7aaa19e23cf46d6bf08d50fb135a9459b6e6bb97f2a224337d854` |
| DICOM PS3.6 | `29fdf21aaac8674746cb41be6fb8c7f19583bcce8e71ffb4cbb6d30fd29055d1` |
| HL7 THO | `998f91ccc54d82ead99639b7be1805fce9091863a2cb4f0c7e397530383fbcee` |

고정 원본으로 `SALUS_DICOM_PS36_XML`, `SALUS_FHIR_R4_DIR`, `SALUS_HL7_THO_DIR`를 지정하고 `SALUS_DICOM_CORPUS_DECODE=1`을 켠 M1 회귀는 건너뛴 시험 없이 65건 모두 통과했다. 앞 절의 M1·A01 명령과 함께 아래 명령을 사용한다. 가상환경에는 위 판의 Python 패키지를 설치하고 Rust 비교에는 `PATH`의 rustc를 사용한다. 생성기의 원본과 호출법은 표의 출처에 있다.

```sh
python3 -IB tests/m2/test_network.py -v
python3 -IB -m unittest discover -s tests/dicom -p test_store.py -k test_modality_scu_sends_the_committed_m1_ct_corpus
python3 -IB -m unittest discover -s tests/dicom -p test_echo.py -k test_pynetdicom_as_scp
```

G1 전 재사용할 M1 산출물 다섯 종류가 §8.3.2의 기술 범위를 충족했다. §8.3.3의 G1은 실제 참가자와 투자 조건을 포함해 프로젝트 판정권자인 `kcenon`이 판단한다(2026-12-06 결정으로 참가자 관측은 G1의 조건에서 빠졌다). 제품 경로의 FHIR 적합성, DICOM의 두 외부 구현 상호운용과 정식 HU 대조, 관문별 퍼징, 임상·사용적합성 승인과 관문 판정은 해당 기준과 실제 결과를 따로 기록한다. [단계와 관문](../08-roadmap.ko.md#832-트랙-m의-단계) · [역할과 검토](../08-roadmap.ko.md#811-역할-개발-기록-원문-확인)

## M2·M3 및 다음 단계

- **M2 MVP, P3 전** · 현재 Rust와 Salus 시제품은 A01의 ACK·최종 Patient·감사, 재전송·거부·강제 종료·FHIR 실패를 국소 리허설에서 대조했다. TCP·SQLite·FHIR 경계는 공유한다. 정식 참조에서 공통 인수와 M3 통제를 실제로 충족하는 경로, 재사용 범위, 작성 비용의 고정 시작판과 작업 기록이 남아 있다. M2 작성자의 G1 비교 구성, 결함 묶음, 실제 참가자 예비·본시험 절차와 자원 확인도 각 채택 기준을 따른다. [공통 인수](b-a01-acceptance.md) · [가설 B](mvp-authoring-cost.md) · [G1 설계](g1-hypothesis-a.md)
- **M3 MVP, P3 전** · 계획은 오환자 병합, 중복 등록, 문자셋 손상, ACK 유실, 감사 버퍼 장애, 시연 산출물의 운영 사용을 다룬다. 여섯 위해와 기존 A01 시험의 연결 및 남은 구현을 검토안에 기록했다. 제품 시나리오별 구현 위치와 `#[verifies]` 추적, P3 전에 동결할 현장 장애 연습 규약과 제품별 검토는 아직 이 자료의 관측 범위 밖이다. [M3 MVP 시험 연결](m3-mvp-hazards.md) · [P0 위해 대장](../../spec/p0-hazards.md) · [MVP 완료 기준](../08-roadmap.ko.md#89-첫-마일스톤mvp의-정의)
- **P3b 전** · M2 A08·A40의 실제 FHIR 반영, M3 영상 게이트웨이 부분, M4 참조와 전이 모델을 별도로 대조한다. M1의 A08·A40 원문과 FHIR 지연 쓰기 장치는 재사용할 입력과 관측점이다. [트랙 M 의존성](../08-roadmap.ko.md#832-트랙-m의-단계) · [G3b 기준](../08-roadmap.ko.md#833-관문)

다음 준비에서는 M2 참조 자료와 M3 MVP 위해·검증 연결을 보완할 수 있다. P3 제품 경로의 착수에는 앞단 관문, M2·M3 MVP, 장애 연습 규약 및 §8.11 FHIR 근거의 확인이 선행된다. [구성 요소 배정](../08-roadmap.ko.md#834-구성-요소-배정-표) · [G0 이후의 선행 작업](g0-review.md)
