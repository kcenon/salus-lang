# Salus DICOM 루프백 실습

> **언어**: [English](README.md) | **한국어**

Salus 코드가 TCP 위에서 DICOM Association을 협상하고 Verification, CT Image Storage, Study Root Query/Retrieve를 처리합니다. SCP는 IPv4 루프백에서 단일 연결을 처리하며, SCU도 루프백만 사용합니다. 이 실습은 평문 통신과 합성 데이터로 실행합니다. [구현 계획](../../docs/prereg/dicom-network.md)

## Salus끼리 C-ECHO 실행

저장소 루트에서 프로토타입을 빌드한 뒤 첫 번째 터미널에서 수신기를 실행합니다.

```sh
make -C compiler/prototype
compiler/prototype/build/salus run --engine mir examples/dicom/echo_scp.sal
```

`ready 12345`와 같은 출력에서 실제 포트 번호를 확인한 뒤, 두 번째 터미널에서 해당 포트 번호를 전달합니다. 두 번째 입력 줄은 Called AE Title이며 생략하면 `SALUS`를 사용합니다.

```sh
printf '%s\nSALUS\n' 12345 |
  compiler/prototype/build/salus run --engine mir examples/dicom/echo_scu.sal
```

SCU는 Message ID 51966으로 요청을 보내고, 응답의 ID와 정상 release를 확인한 뒤 `status 0 id 51966 released`를 출력합니다. SCP의 마지막 출력은 `released`입니다. AST로 실행할 때는 두 명령에서 `--engine ast`를 사용합니다. 네이티브 실행 파일은 아래와 같이 빌드하고 같은 순서로 실행합니다.

```sh
work=$(mktemp -d)
salus=compiler/prototype/build/salus
"$salus" build -o "$work/echo_scp" examples/dicom/echo_scp.sal
"$salus" build -o "$work/echo_scu" examples/dicom/echo_scu.sal
"$work/echo_scp"
```

별도 터미널에서 같은 임시 디렉터리의 `echo_scu`에 포트 번호를 전달합니다. `$salus test --engines=both examples/dicom`는 이진 숫자 경계, Association 협상, Command Set, 파일 코덱 테스트를 3개 실행 엔진에서 대조합니다.

## CT 파일을 C-STORE로 송수신

첫 번째 터미널에서 저장소 루트를 작업 디렉터리로 둔 채 합성 CT 파일을 생성하고, 수신 파일을 저장할 디렉터리를 지정합니다.

```sh
salus=compiler/prototype/build/salus
work=$(mktemp -d)
mkdir "$work/received"
printf '%s\nexplicit\n' "$work/input.dcm" |
  "$salus" run --engine mir examples/dicom/ct_fixture.sal
printf 'input file: %s\n' "$work/input.dcm"
printf '%s\n' "$work/received" |
  "$salus" run --engine mir examples/dicom/store_scp.sal
```

`fixture written` 뒤의 경로와 `ready PORT`에 표시되는 포트를 두 번째 터미널의 명령에 전달합니다. 세 번째 입력 줄에는 방금 생성한 합성 파일이나 지원 프로필에 부합하는 로컬 PS3.10 CT 파일의 경로를 입력할 수 있습니다. `implicit`으로 생성하면 기본 전송 구문(transfer syntax)으로도 같은 과정을 실행할 수 있습니다.

```sh
printf '%s\nSALUS\n%s\n' 12345 /path/to/input.dcm |
  compiler/prototype/build/salus run --engine mir examples/dicom/store_scu.sal
```

SCU는 `status 0 id 51966 released`, SCP는 `released`를 출력합니다. 합성 파일을 전송했다면 수신 디렉터리의 파일 이름은 `2.25.251823734814795433188356063467571808540.dcm`입니다. 해당 파일을 열어 보면 CT SOP Class, 송신한 파일과 동일한 SOP Instance UID 및 전송 구문, LPS 위치 `10\20\30`, 그리고 픽셀 바이트 `00 00 7f 00 80 00 ff ff`가 들어 있습니다. AST 실행은 `--engine ast`로 전환하면 되며, 네이티브 실행은 `build -o`로 3개 진입 파일을 각각 빌드한 뒤 실행 파일에 같은 입력을 전달합니다. [CT 파일 생성기](ct_fixture.sal) · [C-STORE SCU](store_scu.sal) · [C-STORE SCP](store_scp.sal)

지원 프로필은 CT Image Storage의 비압축 Implicit VR Little Endian 및 Explicit VR Little Endian입니다. 데이터셋 크기는 최대 1,044,480바이트로 제한되며, 로컬 파일의 시작 부분에는 최대 4,096바이트를 허용합니다. 512×512 16비트 영상은 테스트로 검증합니다. 수신 중 undefined length(미정 길이)가 나타나면 파일을 생성하지 않습니다. SCU가 Explicit VR 파일을 전송할 때는 기본 전송 구문도 함께 제안합니다. 기본 구문만 수락되면 flat 데이터셋의 요소 헤더를 Implicit VR로 변환한 뒤 요청을 보냅니다. 시퀀스나 UN 요소 때문에 변환할 수 없는 파일은 C-STORE 명령을 보내기 전에 Association을 해제하고 `store failed -5`를 출력합니다. [PS3.7 Command Set](https://dicom.nema.org/medical/dicom/current/output/html/part07.html) · [PS3.5 데이터셋](https://dicom.nema.org/medical/dicom/current/output/chtml/part05/chapter_7.html) · [PS3.10 File Meta Information](https://dicom.nema.org/medical/dicom/current/output/chtml/part10/chapter_7.html)

SCP는 협상된 CT SOP Class와 명령·데이터셋 간 UID 일치를 확인하고, PS3.10 파일을 디스크에 게시한 뒤에만 성공 응답을 보냅니다. 동일한 파일이 이미 존재하면 성공으로 응답하며, UID는 같지만 내용이 다르면 기존 파일을 보존하고 상태 `0xC211`을 반환합니다. 저장 실패는 `0xA700`, 데이터셋 UID 불일치는 `0xA900`, 데이터셋 구문 오류는 `0xC210`입니다. SCU는 수신한 상태를 10진수로 출력합니다. 프레임이 끊기거나 데이터셋 한도를 초과하면 성공 응답이나 파일 게시 없이 연결을 닫습니다. [Storage 상태](https://dicom.nema.org/medical/dicom/current/output/chtml/part04/sect_B.2.3.html) · [파일 코덱](dicom/dataset.sal) · [Storage 흐름](dicom/storage.sal)

## Study Root 보관소 준비

저장소 루트에서 별도 디렉터리에 합성 보관 파일 4개를 생성하고 경로를 기록합니다. 첫 번째 Study `2.25.902.1`에는 Series `2.25.903.1`과 `2.25.903.2`가 포함됩니다. 첫 번째 Series에는 SOP Instance `2.25.901.1`과 `2.25.901.2`가 들어 있습니다. 두 번째 Study `2.25.902.2`에는 나머지 인스턴스 1개가 포함됩니다.

```sh
salus=compiler/prototype/build/salus
work=$(mktemp -d)
mkdir "$work/archive" "$work/received" "$work/moved"
printf '%s\nexplicit\n' "$work/archive" |
  "$salus" run --engine mir examples/dicom/qr_fixture.sal > "$work/paths"
cat "$work/paths"
```

`qr_fixture.sal`의 첫 번째 입력 줄에는 기존 디렉터리를, 두 번째 줄에는 `explicit` 또는 `implicit`을 입력합니다. 생성된 PS3.10 파일의 경로가 한 줄에 하나씩 출력됩니다. 오류가 발생하면 `invalid directory or transfer syntax` 또는 `fixture failed STATUS`를 출력합니다.

`qr_scp.sal`에는 파일 수(0~128), 파일 경로(한 줄에 하나), MOVE 목적지 수(0~64), 그리고 각 목적지의 AE Title과 루프백 TCP 포트(각각 한 줄)를 순서대로 전달합니다. 아래는 MOVE 목적지를 비워 둔 시작 명령입니다.

```sh
{ printf '4\n'; cat "$work/paths"; printf '0\n'; } |
  "$salus" run --engine mir examples/dicom/qr_scp.sal
```

SCP는 보관 파일의 키를 읽은 뒤 `ready PORT`를 출력합니다. 단일 Association에서 요청을 순차적으로 처리하며 정상 release 후 `released`를 출력합니다. 입력 오류가 있으면 `invalid archive` 또는 `invalid destinations`를 출력합니다. 아래의 각 SCU는 요청 1건을 보낸 뒤 release하므로, 다른 명령을 실행할 때는 SCP를 다시 시작해야 합니다. AST 실행에는 `--engine ast`를 사용하고, 네이티브 실행에서는 진입 파일마다 `build -o`로 빌드한 실행 파일에 동일한 입력을 전달합니다.

## C-FIND로 조회

`find_scu.sal`에는 포트, Called AE Title(빈 줄이면 `SALUS` 기본값 적용), 그리고 `STUDY`·`SERIES`·`IMAGE` 중 질의 수준(query level)을 순서대로 전달합니다. 이어서 `DICOM키워드=값`을 한 줄에 하나씩 입력하고 빈 줄 또는 EOF로 끝냅니다. `키워드=`는 범용 매칭(universal matching)과 해당 속성 반환 요청을 의미합니다. 현재 질의 수준의 고유 UID 키를 생략하면 SCU가 길이 0인 요소를 추가합니다.

```sh
printf '%s\nSALUS\nSTUDY\nPatientName=SYNTHETIC^QR*\nPatientID=\n\n' 12345 |
  compiler/prototype/build/salus run --engine mir examples/dicom/find_scu.sal
```

실제 포트 번호를 넣으면 아래와 같이 일치 항목마다 한 줄씩 출력됩니다. 일치하는 항목이 없으면 마지막 줄만 출력됩니다.

```text
match QueryRetrieveLevel=STUDY RetrieveAETitle=SALUS PatientName=SYNTHETIC^QR1 PatientID=SYNTHETIC-1 StudyInstanceUID=2.25.902.1
match QueryRetrieveLevel=STUDY RetrieveAETitle=SALUS PatientName=SYNTHETIC^QR2 PatientID=SYNTHETIC-2 StudyInstanceUID=2.25.902.2
status 0 released
```

## C-MOVE로 별도 수신기에 전송

첫 번째 터미널에서 CT Image Storage 수신기를 시작합니다. 이 수신기는 Association 1건을 처리합니다.

```sh
printf '%s\n' "$work/moved" |
  "$salus" run --engine mir examples/dicom/store_scp.sal
```

수신기가 출력한 포트를 `12346` 자리에 넣고 다른 터미널에서 Q/R SCP를 시작합니다. 각 터미널의 `salus`와 `work`는 앞서 준비한 경로로 지정합니다.

```sh
{ printf '4\n'; cat "$work/paths"; printf '1\nSALUS\n%s\n' 12346; } |
  "$salus" run --engine mir examples/dicom/qr_scp.sal
```

`move_scu.sal`에는 Q/R SCP의 포트, Called AE Title, Move Destination AE Title, 질의 수준을 순서대로 전달합니다. 이어서 `STUDY`는 Study UID, `SERIES`는 Study·Series UID, `IMAGE`는 Study·Series·SOP Instance UID를 각각 한 줄씩 입력합니다. 아래는 목적지에 영상 1건을 전송하는 명령입니다.

```sh
printf '%s\nSALUS\nSALUS\nIMAGE\n2.25.902.1\n2.25.903.1\n2.25.901.1\n' 12345 |
  compiler/prototype/build/salus run --engine mir examples/dicom/move_scu.sal
```

출력은 `status 0 completed 1 failed 0 warning 0 released`입니다. 수신된 파일은 `$work/moved/2.25.901.1.dcm`에 저장됩니다. 여러 인스턴스를 전송할 때는 인스턴스마다 Storage Association을 새로 엽니다. 다중 연결을 수락하는 목적지로는 별도의 pynetdicom Storage SCP를 사용할 수 있습니다.

## C-GET으로 같은 연결에서 수신

MOVE 목적지를 비워 둔 상태로 Q/R SCP를 시작합니다. `get_scu.sal`에는 포트, Called AE Title, 수신용 기존 디렉터리, 질의 수준, 그리고 C-MOVE와 같은 순서의 UID 줄을 전달합니다.

```sh
printf '%s\nSALUS\n%s\nSERIES\n2.25.902.1\n2.25.903.1\n' 12345 "$work/received" |
  compiler/prototype/build/salus run --engine mir examples/dicom/get_scu.sal
```

출력은 `status 0 completed 2 failed 0 warning 0 released`입니다. 같은 연결의 Storage 문맥에서 수신한 두 파일은 SOP Instance UID를 파일 이름으로 사용해 `$work/received`에 게시합니다. 저장 시에는 C-STORE와 동일한 파일 재전송 및 충돌 처리 규칙을 적용합니다.

## Query/Retrieve 지원 프로필

- Q/R의 기준 판은 DICOM PS3.4 2026e입니다. Study Root FIND·MOVE·GET, Implicit VR Little Endian 식별자, 기본 ASCII 문자 집합 및 `STUDY`·`SERIES`·`IMAGE` 수준을 지원합니다. CT 하위 작업에는 기존 C-STORE 전송 구문과 크기 제한을 적용합니다. Role Selection(54H)이 수락된 CT Storage 문맥으로만 역방향 C-STORE를 수행합니다. [Study Root 서비스](https://dicom.nema.org/medical/dicom/2026e/output/chtml/part04/chapter_C.html) · [역할 선택](https://dicom.nema.org/medical/dicom/current/output/chtml/part07/sect_D.3.3.4.html)
- Study 키는 `StudyInstanceUID`, `PatientID`, `PatientName`, `StudyDate`, `AccessionNumber`입니다. Series 키는 `SeriesInstanceUID`, `Modality`, `SeriesNumber`입니다. Image 키는 `SOPInstanceUID`, `SOPClassUID`, `InstanceNumber`입니다. SCP는 누락된 선택 속성을 빈 값으로 반환하고, Study와 Series 항목은 각각 고유 UID 기준으로 중복을 제거합니다. Study 또는 Series Instance UID가 비어 있거나 누락된 보관 파일은 색인 단계에서 거부하고 `invalid archive`를 출력합니다.
- Relational Query 협상 없이 현재 수준의 키와 상위 수준의 고유 UID 키를 허용합니다. `SERIES`의 상위 Study UID와 `IMAGE`의 상위 Study·Series UID에는 각각 단일 UID가 필요합니다. 매칭에는 단일 값, 빈 값, UID 목록(`\` 구분), UID가 아닌 문자열의 `*`·`?` 와일드카드를 사용합니다. ASCII 비교는 대소문자를 구분합니다. MOVE와 GET의 현재 수준에는 단일 UID 또는 구분자를 포함해 최대 8,192바이트인 UID 목록을 전달합니다. FIND의 UID 목록에는 전체 식별자 한도 16,384바이트를 적용합니다. 잘못된 식별자는 SCP가 `0xA900`으로 거부하며, SCU 예제에서도 잘못된 입력은 송신 전에 걸러냅니다.
- FIND는 매치마다 `0xFF00`과 식별자를 보내고 마지막에 `0x0000`을 보냅니다. Pending 식별자는 요청 키, 질의 수준, 해당 수준의 고유 UID, 그리고 Retrieve AE Title `(0008,0054)`을 태그 오름차순으로 담습니다. Retrieve AE Title 값은 요청의 Called AE Title로 설정됩니다. SCU는 구조가 유효한 응답에서 인식하는 키를 출력하며, Retrieve AE Title이 포함된 경우 `RetrieveAETitle=값`도 함께 표시합니다.
- MOVE와 GET의 최종 상태는 하위 작업이 모두 성공했거나 매치가 0건이면 `0x0000`, 전부 실패했으면 `0xC001`(10진수 `49153`), 일부 실패나 경고가 있으면 `0xB000`입니다. Salus SCP는 최종 응답에 완료·실패·경고 수를 담습니다. 실패한 인스턴스가 있으면 Failed SOP Instance UID List를 전송하고, 경고만 있으면 식별자를 생략합니다. 하위 작업 시작 전에 미등록 MOVE 목적지는 `0xA801`(10진수 `43009`), 잘못된 MOVE·GET 식별자는 `0xA900`(10진수 `43264`)으로 거부하며, 두 응답 모두 카운트는 `0/0/0`이고 식별자는 생략합니다.
- MOVE와 GET의 Pending 응답에는 잔여·완료·실패·경고 수가 필요합니다. SCU는 최종 응답의 잔여 수를 무시합니다. 최종 Success와 Warning 응답에는 완료·실패·경고 수 세 가지가 모두 필요합니다. Failure(`0xAxxx`, `0xCxxx`) 응답에서는 이 세 카운트를 모두 보내거나 모두 생략할 수 있습니다. 카운트가 있으면 `status 상태 completed 완료수 failed 실패수 warning 경고수 released`, 생략되었으면 `status 상태 released`를 출력합니다. 상태는 10진수로 출력합니다.
- Failure 응답에서는 식별자를 생략할 수 있습니다. Warning 응답에서 실패 수가 1 이상이면 식별자가 필요합니다. Failure나 Warning 응답에 식별자가 있으면 Failed SOP Instance UID List를 읽어 상태 줄 앞에 `failed-uids UID[\UID...]`를 출력합니다. Success와 Pending 응답에서는 식별자를 허용하지 않습니다. 필수 카운트나 실패 UID 목록이 누락되었거나 상태와 맞지 않는 식별자가 있으면 `move failed` 또는 `get failed`를 출력합니다.
- C-GET에서 하나의 CT Storage 문맥에 두 구문이 함께 제안되면 Implicit VR Little Endian을 수락합니다. flat Explicit VR 보관 파일은 기존 C-STORE 변환기로 변환하며, UID와 픽셀 바이트를 그대로 보존합니다. 별도 문맥으로 Explicit VR도 수락된 경우에는 Explicit 보관 파일에 그 문맥을 우선 사용합니다. 수락된 문맥으로 전송할 수 없는 보관 파일은 해당 하위 작업만 실패 처리됩니다. Implicit VR 보관 파일에 Explicit VR 문맥만 있거나, SQ·UN 요소가 포함된 Explicit VR 보관 파일에 Implicit VR 문맥만 있는 경우가 이에 해당합니다.
- 하위 C-STORE 요청은 MOVE 또는 GET 요청의 Priority를 그대로 유지합니다. C-MOVE에서 목적지 접속·협상 또는 C-STORE 응답 수신에 실패하면 해당 인스턴스를 실패로 집계하고 나머지 하위 작업을 계속 진행합니다. C-STORE 응답을 수신하면 그 상태에 따라 완료·실패·경고를 집계합니다. 이후 Storage Association의 release 결과와 무관하게 같은 Q/R Association에서 후속 요청을 계속 처리할 수 있습니다.
- 식별자는 최대 16,384바이트, 파일 경로는 최대 4,096바이트, 색인되는 개별 키 값은 최대 256바이트로 제한됩니다. 실행 도중 보관 파일을 교체하지 않습니다. Patient Root, Modality Worklist, 날짜 범위 매칭, 시퀀스 매칭, C-CANCEL-RQ 및 제품용 보관 정책은 범위 밖입니다. 프로토콜 오류 출력에는 식별자나 환자 이름을 포함하지 않습니다. SCU의 결과는 표준 출력에 기록됩니다.

## 프로토콜과 오류

- UL 헤더와 아이템 길이는 big endian입니다. Command Set 필드는 협상된 전송 구문과 무관하게 항상 Implicit VR Little Endian입니다. [PS3.8 §9.3](https://dicom.nema.org/medical/dicom/current/output/chtml/part08/sect_9.3.html) · [PS3.7 §9.3.5](https://dicom.nema.org/medical/dicom/current/output/chtml/part07/sect_9.3.5.html)
- SCP는 A-ASSOCIATE-RQ 본문을 최대 65,536바이트까지 수신하며, 본문 메모리를 할당하기 전에 헤더 길이를 먼저 확인합니다. 홀수 ID 1~255를 사용해 최대 128개의 표현 문맥(presentation context)을 제안할 수 있습니다. 제안된 모든 문맥에는 수락(0), 미지원 추상 구문(3), 미지원 전송 구문(4) 중 하나로 응답합니다.
- SCU는 A-ASSOCIATE-AC의 표현 문맥 결과를 ID 기준으로 매핑합니다. 제안하지 않은 ID, 중복 ID, 또는 제안하지 않은 전송 구문에 대한 수락은 프로토콜 오류로 처리합니다. User Information 하위 항목은 순서와 무관하게 읽으며, 유효한 길이를 가진 미인식 항목은 건너뜁니다.
- SCP와 SCU는 모든 Role Selection(54H) 항목에서 본문 길이가 5바이트 이상인지, UID 길이 값과 4바이트를 합한 값이 본문 길이와 일치하는지, 그리고 두 역할 바이트가 각각 0 또는 1인지 검사합니다. CT Image Storage에 대한 동일한 역할 항목은 중복 제거하고, 서로 충돌하는 역할 항목은 프로토콜 오류로 처리합니다. 그 밖의 SOP Class는 구조만 검사하며 역할 값과 중복 여부는 무시합니다.
- Q/R SCP는 CT Storage 문맥을 수락하고 요청자가 CT SCP 역할(`SCP=1`)을 제안한 경우에 역할 응답을 전송합니다. `SCP=0`이면 Association을 수락하더라도 역방향 C-STORE 역할은 협상되지 않습니다. Echo SCP와 Storage SCP는 `(SCU=0, SCP=0)`을 포함한 유효한 역할 제안에 대해 기존과 동일하게 연결 수락 응답을 보냅니다. C-GET SCU는 CT SCP 역할만 제안하며, CT SCU 역할을 부여하는 응답은 프로토콜 오류입니다.
- P-DATA-TF 본문 수신 한도는 16,384바이트이고, 명령 수신 한도는 1,024바이트입니다. 여러 PDV나 PDU에 걸쳐 분할된 명령은 같은 문맥 내에서 재조립합니다. 송신 시에는 피어가 Maximum Length(51H)로 알린 P-DATA-TF 본문 한도를 준수합니다. [PS3.8 Annex D](https://dicom.nema.org/medical/dicom/current/output/chtml/part08/chapter_D.html) · [PS3.8 Annex E](https://dicom.nema.org/medical/dicom/current/output/chtml/part08/chapter_E.html)
- `peer-eof`는 새 PDU가 시작되기 전의 EOF이고, `truncated-pdu`는 프레임 중간의 EOF입니다. 형식 위반 시에는 A-ABORT를 전송하고 `protocol-error`를 출력합니다. 피어가 A-ABORT를 보내면 `peer-abort`를 출력하고 연결을 닫습니다. 예제는 연결 수립을 위해 10초간 대기하며, 연결 후에는 요청별 읽기·쓰기에 3초 타임아웃을 적용합니다.
- 프로토콜 구현은 [바이트 경계](dicom/wire.sal), [Association과 문맥 협상](dicom/ul.sal), [Command Set과 PDV](dicom/dimse.sal), [Verification 흐름](dicom/verification.sal)의 Salus 모듈로 분리되어 있습니다.

## 다중 Association TLS 1.3 PACS 데몬 (`pacs_scp.sal` / `pacs_scu.sal`)

위 순수 Salus 단일 Association 예제와 별도로 [pacs_scp.sal](pacs_scp.sal)과 [pacs_scu.sal](pacs_scu.sal)은 `salus.dicom` 네이티브 FFI를 연결해 대용량(`> 2 MiB` PixelData)·중첩 `SQ`·Implicit/Explicit VR LE·한국어 문자셋 DICOM Part 10 데이터셋을 처리하는 다중 Association TCP 및 TLS 1.3 mTLS C-ECHO/C-STORE를 시연합니다:

```sh
compiler/prototype/build/salus build -o /tmp/pacs_scp examples/dicom/pacs_scp.sal
compiler/prototype/build/salus build -o /tmp/pacs_scu examples/dicom/pacs_scu.sal
/tmp/pacs_scp tls SALUS /tmp/received /tmp/scp.port 3 server.pem server.key ca.pem
```

## 독립 피어와 양방향 검증

별도의 Python 가상 환경을 구성해 pynetdicom의 Verification, CT Image Storage, Study Root Query/Retrieve SCU·SCP를 Salus의 3개 실행 엔진과 대조합니다. 테스트에서는 반환된 Message ID와 상태, 정상 release, 분할된 TCP 헤더와 다중 PDV, 문맥 거부와 잘못된 길이 처리, 파일 보관 및 동일·충돌 재전송 동작을 검증합니다. 또한 pydicom으로 보관된 파일의 UID, 전송 구문, 영상 위치, 픽셀 바이트를 확인합니다.

```sh
work=$(mktemp -d)
python3 -m venv "$work/venv"
"$work/venv/bin/python" -m pip install -r tests/dicom/requirements.txt
"$work/venv/bin/python" -IB -m unittest discover -s tests/dicom -v
```

DCMTK 검증에는 별도의 DCMTK 설치 없이 [kcenon/dcmtk-docker](https://github.com/kcenon/dcmtk-docker)의 Test SCU와 PACS 역할을 사용합니다. 고정된 외부 저장소 리비전은 `3ff75935d622039c0317ffb44fdd7df96c10cfbd`이며, 해당 Dockerfile로 빌드한 이미지를 지정합니다. Salus 빌드용 이미지에는 C++20을 지원하는 GCC, Clang, Make와 Python 3를 설치합니다. 두 피어는 동일한 컨테이너 네트워크 네임스페이스 내부의 루프백으로만 통신하며, 호스트에 DICOM 포트를 노출하지 않습니다.

```sh
peer=$(mktemp -d)
git init "$peer"
git -C "$peer" fetch --depth=1 https://github.com/kcenon/dcmtk-docker.git 3ff75935d622039c0317ffb44fdd7df96c10cfbd
git -C "$peer" checkout --detach FETCH_HEAD
docker build -t salus-dcmtk-validation:3ff7593 "$peer"
docker build -t salus-test-toolchain:trixie - <<'EOF'
FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends g++ clang make python3 \
    && rm -rf /var/lib/apt/lists/*
EOF

SALUS_DOCKER_TOOLCHAIN=salus-test-toolchain:trixie \
  SALUS_DCMTK_IMAGE=salus-dcmtk-validation:3ff7593 \
  bash tests/dicom/test_dcmtk.sh
```

Linux 컨테이너 환경에서 DCMTK 3.6.9를 대상으로 C-ECHO를 3개 Salus 실행 엔진과 양방향으로 검증했습니다. C-STORE 역시 3개 실행 엔진과 2가지 전송 구문을 양방향으로 대조해 12건 모두 성공 및 정상 release를 확인했습니다. 양쪽에서 수신한 파일은 `dcmdump`로 다시 열어 파일 메타와 데이터셋의 SOP UID, 전송 구문, LPS 위치·방향, 2×2 치수, 원시 픽셀 8바이트를 비교했습니다. Study Root 조회·전송 또한 동일한 스크립트로 3개 실행 엔진에서 양방향 검증합니다. DCMTK `findscu`·`movescu`·`getscu`가 Salus `qr_scp`에 접속하고, Salus `find_scu`·`get_scu`·`move_scu`가 DCMTK PACS(`dcmqrscp`)에 접속합니다. PACS의 C-MOVE 목적지는 dcmtk-docker의 `EXTRA_PEERS`로 등록한 DCMTK `storescp`입니다. 테스트에서는 C-FIND 응답의 Retrieve AE Title, 미등록 목적지의 `A801H`, 수신 파일의 UID와 픽셀을 확인합니다. `getscu`가 기본으로 보내는 대규모 연결 요청(표현 문맥 121개)과 `dcmqrscp`의 수락 응답은 [캡처](../../tests/dicom/captures)해 pynetdicom 테스트 스위트에서도 재생합니다. 기본 실행과 Salus 컴파일에는 독립 테스트 피어가 필요하지 않습니다. [Docker 상호운용 검사](../../tests/dicom/test_dcmtk.sh)
