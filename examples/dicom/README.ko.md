# Salus DICOM 루프백 실습

> **언어**: [English](README.md) | **한국어**

Salus 코드가 TCP에서 DICOM 연결을 협상하고 Verification, CT Image Storage, Study Root Query/Retrieve를 처리한다. SCP는 IPv4 루프백에서 한 연결을 처리하고, SCU도 루프백만 사용한다. 이 실습은 평문과 합성 데이터로 실행한다. [구현 계획](../../docs/prereg/dicom-network.md)

## Salus끼리 C-ECHO 실행

저장소 루트에서 시제품을 빌드한 뒤 첫 터미널에서 수신기를 실행한다.

```sh
make -C compiler/prototype
compiler/prototype/build/salus run --engine mir examples/dicom/echo_scp.sal
```

`ready 12345`와 같은 출력에서 실제 포트 번호를 읽고, 두 번째 터미널에서 해당 번호를 전달한다. 두 번째 입력 줄은 Called AE Title이며 생략하면 `SALUS`를 쓴다.

```sh
printf '%s\nSALUS\n' 12345 |
  compiler/prototype/build/salus run --engine mir examples/dicom/echo_scu.sal
```

SCU는 Message ID 51966으로 요청하고, 응답의 ID와 정상 release를 확인한 뒤 `status 0 id 51966 released`를 출력한다. SCP의 마지막 출력은 `released`다. AST 실행은 두 명령에서 `--engine ast`를 사용한다. 네이티브 실행 파일은 아래처럼 준비하고 같은 순서로 시작한다.

```sh
work=$(mktemp -d)
salus=compiler/prototype/build/salus
"$salus" build -o "$work/echo_scp" examples/dicom/echo_scp.sal
"$salus" build -o "$work/echo_scu" examples/dicom/echo_scu.sal
"$work/echo_scp"
```

별도 터미널에서 같은 임시 디렉터리의 `echo_scu`에 포트를 전달한다. `$salus test --engines=both examples/dicom`는 이진 숫자 경계, 협상, Command Set과 파일 코덱의 테스트를 세 실행기에서 대조한다.

## CT 파일을 C-STORE로 송수신

첫 터미널에서 저장소 루트를 작업 디렉터리로 둔 채 합성 CT를 만들고, 수신 파일을 둘 디렉터리를 지정한다.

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

`fixture written` 뒤의 경로와 `ready PORT`에 표시되는 포트를 두 번째 터미널 명령에 넣는다. 세 번째 입력 줄에는 방금 만든 합성 파일이나 지원 프로필에 해당하는 로컬 PS3.10 CT 파일의 경로를 줄 수 있다. `implicit`으로 생성하면 기본 전송 구문으로도 같은 과정을 실행할 수 있다.

```sh
printf '%s\nSALUS\n%s\n' 12345 /path/to/input.dcm |
  compiler/prototype/build/salus run --engine mir examples/dicom/store_scu.sal
```

SCU는 `status 0 id 51966 released`, SCP는 `released`를 출력한다. 합성 파일을 보냈다면 수신 디렉터리의 파일 이름은 `2.25.251823734814795433188356063467571808540.dcm`이다. 해당 파일을 열면 CT SOP Class, 송신과 동일한 SOP Instance UID와 전송 구문, LPS 위치 `10\20\30` 및 픽셀 바이트 `00 00 7f 00 80 00 ff ff`가 들어 있다. AST 실행은 `--engine ast`로 바꾸고, 네이티브는 `build -o`로 세 진입 파일을 각각 빌드한 뒤 같은 입력을 실행 파일에 준다. [CT 파일 생성기](ct_fixture.sal) · [C-STORE SCU](store_scu.sal) · [C-STORE SCP](store_scp.sal)

지원 프로필은 CT Image Storage의 비압축 Implicit VR Little Endian 및 Explicit VR Little Endian이다. 데이터셋은 최대 1,044,480바이트이며, 로컬 파일의 시작 부분에는 최대 4,096바이트를 허용한다. 512×512 16비트 영상은 시험으로 확인한다. 수신 중 미정 길이가 나오면 파일을 생성하지 않는다. SCU가 Explicit VR 파일을 보낼 때는 기본 구문도 함께 제안한다. 기본 구문만 수락되면 평면 데이터셋의 요소 헤더를 Implicit VR로 변환한 뒤 요청을 보낸다. 시퀀스나 UN 요소로 변환할 수 없는 파일은 C-STORE 명령을 보내기 전에 연결을 해제하고 `store failed -5`를 출력한다. [PS3.7 Command Set](https://dicom.nema.org/medical/dicom/current/output/html/part07.html) · [PS3.5 데이터셋](https://dicom.nema.org/medical/dicom/current/output/chtml/part05/chapter_7.html) · [PS3.10 File Meta Information](https://dicom.nema.org/medical/dicom/current/output/chtml/part10/chapter_7.html)

SCP는 협상한 CT SOP Class와 명령·데이터셋의 UID 일치를 확인하고, PS3.10 파일을 게시한 뒤에만 성공을 응답한다. 기존 파일이 동일하면 성공으로 응답하고, UID가 같고 내용이 다르면 기존 파일을 보존하며 상태 `0xC211`을 반환한다. 저장 실패는 `0xA700`, 데이터셋 UID 불일치는 `0xA900`, 데이터셋 구문 오류는 `0xC210`이다. SCU는 받은 상태를 10진수로 출력한다. 프레임이 끊기거나 데이터셋 한도를 넘으면 성공 응답 및 파일 게시 없이 연결을 닫는다. [Storage 상태](https://dicom.nema.org/medical/dicom/current/output/chtml/part04/sect_B.2.3.html) · [파일 코덱](dicom/dataset.sal) · [Storage 흐름](dicom/storage.sal)

## Study Root 보관소 준비

저장소 루트에서 별도 디렉터리에 합성 보관본 네 개를 만들고 경로를 기록한다. 첫 Study `2.25.902.1`에는 Series `2.25.903.1`과 `2.25.903.2`가 있다. 첫 Series에는 SOP Instance `2.25.901.1`과 `2.25.901.2`가 있다. 둘째 Study `2.25.902.2`에는 나머지 인스턴스 한 개가 있다.

```sh
salus=compiler/prototype/build/salus
work=$(mktemp -d)
mkdir "$work/archive" "$work/received" "$work/moved"
printf '%s\nexplicit\n' "$work/archive" |
  "$salus" run --engine mir examples/dicom/qr_fixture.sal > "$work/paths"
cat "$work/paths"
```

`qr_fixture.sal`의 첫 입력 줄은 기존 디렉터리, 둘째 줄은 `explicit` 또는 `implicit`이다. 생성된 PS3.10 파일의 경로가 한 줄에 하나씩 출력된다. 오류에는 `invalid directory or transfer syntax` 또는 `fixture failed STATUS`가 출력된다.

`qr_scp.sal`에는 파일 수(0~128), 파일 경로(한 줄에 하나), MOVE 목적지 수(0~64), 목적지마다 AE 제목과 루프백 TCP 포트(각각 한 줄)를 순서대로 준다. 아래는 MOVE 목적지를 비워 둔 시작 명령이다.

```sh
{ printf '4\n'; cat "$work/paths"; printf '0\n'; } |
  "$salus" run --engine mir examples/dicom/qr_scp.sal
```

SCP는 보관본의 키를 읽은 뒤 `ready PORT`를 출력한다. 한 Association의 요청을 순서대로 처리하며 정상 release 뒤 `released`를 출력한다. 입력 오류에는 `invalid archive` 또는 `invalid destinations`를 출력한다. 아래 SCU는 각각 한 건을 보낸 뒤 release하므로 명령을 바꿔 실행할 때 SCP를 다시 시작한다. AST에서는 `--engine ast`를 쓰고, 네이티브에서는 진입 파일마다 `build -o`로 빌드한 실행 파일에 같은 입력을 준다.

## C-FIND로 조회

`find_scu.sal`에는 포트, Called AE Title(빈 줄이면 `SALUS`), `STUDY`·`SERIES`·`IMAGE` 중 질의 수준을 차례로 준다. 그 뒤에 `DICOM키워드=값`을 한 줄에 하나씩 넣고 빈 줄 또는 EOF로 끝낸다. `키워드=`는 범용 매칭과 반환 요청을 뜻한다. 현재 질의 수준의 고유 UID 키를 생략하면 SCU가 길이 0인 요소를 추가한다.

```sh
printf '%s\nSALUS\nSTUDY\nPatientName=SYNTHETIC^QR*\nPatientID=\n\n' 12345 |
  compiler/prototype/build/salus run --engine mir examples/dicom/find_scu.sal
```

실제 포트를 넣으면 아래처럼 한 매치마다 한 줄이 나온다. 일치하는 항목이 없으면 마지막 줄만 나온다.

```text
match QueryRetrieveLevel=STUDY RetrieveAETitle=SALUS PatientName=SYNTHETIC^QR1 PatientID=SYNTHETIC-1 StudyInstanceUID=2.25.902.1
match QueryRetrieveLevel=STUDY RetrieveAETitle=SALUS PatientName=SYNTHETIC^QR2 PatientID=SYNTHETIC-2 StudyInstanceUID=2.25.902.2
status 0 released
```

## C-MOVE로 별도 수신기에 전송

첫 터미널에서 CT Image Storage 수신기를 시작한다. 이 수신기는 Association 하나를 처리한다.

```sh
printf '%s\n' "$work/moved" |
  "$salus" run --engine mir examples/dicom/store_scp.sal
```

수신기가 출력한 포트를 `12346` 자리에 넣고 다른 터미널에서 Q/R SCP를 시작한다. 각 터미널의 `salus`와 `work`는 앞서 준비한 경로로 지정한다.

```sh
{ printf '4\n'; cat "$work/paths"; printf '1\nSALUS\n%s\n' 12346; } |
  "$salus" run --engine mir examples/dicom/qr_scp.sal
```

`move_scu.sal`에는 Q/R SCP의 포트, Called AE Title, Move Destination AE Title, 질의 수준을 차례로 준다. 이어서 `STUDY`는 Study UID, `SERIES`는 Study와 Series UID, `IMAGE`는 Study·Series·SOP Instance UID를 각각 한 줄씩 받는다. 아래는 목적지에 영상 하나를 보내는 명령이다.

```sh
printf '%s\nSALUS\nSALUS\nIMAGE\n2.25.902.1\n2.25.903.1\n2.25.901.1\n' 12345 |
  compiler/prototype/build/salus run --engine mir examples/dicom/move_scu.sal
```

출력은 `status 0 completed 1 failed 0 warning 0 released`다. 수신 파일은 `$work/moved/2.25.901.1.dcm`에 있다. 여러 인스턴스를 보내면 인스턴스마다 Storage Association을 새로 연다. 여러 연결을 받는 목적지로는 별도의 pynetdicom Storage SCP를 사용할 수 있다.

## C-GET으로 같은 연결에서 수신

MOVE 목적지를 비워 둔 Q/R SCP를 시작한다. `get_scu.sal`에는 포트, Called AE Title, 수신용 기존 디렉터리, 질의 수준과 C-MOVE와 같은 순서의 UID 줄을 준다.

```sh
printf '%s\nSALUS\n%s\nSERIES\n2.25.902.1\n2.25.903.1\n' 12345 "$work/received" |
  compiler/prototype/build/salus run --engine mir examples/dicom/get_scu.sal
```

출력은 `status 0 completed 2 failed 0 warning 0 released`다. 같은 연결의 Storage 문맥에서 받은 두 파일은 SOP Instance UID를 이름으로 사용해 `$work/received`에 게시한다. 저장에는 C-STORE의 동일 파일 재전송 및 충돌 처리 규칙을 적용한다.

## Query/Retrieve 지원 프로필

- Q/R의 기준 판은 DICOM PS3.4 2026e다. Study Root FIND·MOVE·GET, Implicit VR Little Endian 식별자, 기본 ASCII 문자 집합 및 `STUDY`·`SERIES`·`IMAGE` 수준을 지원한다. CT 하위 작업에는 기존 C-STORE 전송 구문과 크기 제한을 적용한다. Role Selection(54H)이 수락된 CT Storage 문맥으로만 역방향 C-STORE를 한다. [Study Root 서비스](https://dicom.nema.org/medical/dicom/2026e/output/chtml/part04/chapter_C.html) · [역할 선택](https://dicom.nema.org/medical/dicom/current/output/chtml/part07/sect_D.3.3.4.html)
- Study 키는 `StudyInstanceUID`, `PatientID`, `PatientName`, `StudyDate`, `AccessionNumber`다. Series 키는 `SeriesInstanceUID`, `Modality`, `SeriesNumber`다. Image 키는 `SOPInstanceUID`, `SOPClassUID`, `InstanceNumber`다. SCP는 없는 선택 속성을 빈 값으로 반환하고, Study와 Series 항목은 각각 고유 UID로 중복을 제거한다. Study 또는 Series Instance UID가 비어 있거나 빠진 보관 파일은 색인 단계에서 거절하고 `invalid archive`를 출력한다.
- Relational Query 협상 없이 현재 수준의 키와 상위 수준의 고유 UID 키를 허용한다. SERIES의 상위 Study UID와 IMAGE의 상위 Study·Series UID에는 각각 단일 UID가 필요하다. 매칭에는 단일 값, 빈 값, UID 목록(`\` 구분), UID가 아닌 문자열의 `*`·`?`를 쓴다. ASCII 대소문자를 구분한다. MOVE와 GET의 현재 수준에는 단일 UID 또는 구분자를 포함해 최대 8,192바이트인 UID 목록을 준다. FIND의 UID 목록에는 전체 식별자 한도 16,384바이트를 적용한다. 잘못된 식별자는 SCP가 `0xA900`으로 거절하며, SCU 샘플에서도 잘못된 입력은 송신 전에 걸러낸다.
- FIND는 매치마다 `0xFF00`과 식별자를 보내고 마지막에 `0x0000`을 보낸다. Pending 식별자는 요청 키, 질의 수준, 해당 수준의 고유 UID와 Retrieve AE Title `(0008,0054)`을 태그 오름차순으로 담는다. Retrieve AE Title의 값은 요청의 Called AE Title이다. SCU는 구조가 올바른 응답에서 아는 키를 출력하며, Retrieve AE Title이 있으면 `RetrieveAETitle=값`도 표시한다.
- MOVE와 GET의 최종 상태는 하위 작업이 모두 성공했거나 매치가 0건이면 `0x0000`, 전부 실패했으면 `0xC001`(10진수 `49153`), 일부 실패했거나 경고가 있으면 `0xB000`이다. Salus SCP는 최종 응답에 완료·실패·경고 수를 담는다. 실패한 인스턴스가 있으면 Failed SOP Instance UID List를 보내고, 경고만 있으면 식별자를 생략한다. 하위 작업 전에 미등록 MOVE 목적지는 `0xA801`(10진수 `43009`), 잘못된 MOVE·GET 식별자는 `0xA900`(10진수 `43264`)으로 거절하며, 두 응답 모두 카운트는 `0/0/0`이고 식별자는 생략한다.
- MOVE와 GET의 Pending 응답에는 잔여·완료·실패·경고 수가 필요하다. SCU는 최종 응답의 잔여 수를 무시한다. 최종 Success와 Warning에는 완료·실패·경고 수가 모두 필요하다. Failure(`0xAxxx`, `0xCxxx`)에서는 이 세 카운트를 모두 보내거나 모두 생략할 수 있다. 카운트가 있으면 `status 상태 completed 완료수 failed 실패수 warning 경고수 released`, 카운트가 없으면 `status 상태 released`를 출력한다. 상태는 10진수로 출력한다.
- Failure의 식별자는 생략할 수 있다. Warning에서 실패 수가 1 이상이면 식별자가 필요하다. Failure나 Warning에 식별자가 있으면 Failed SOP Instance UID List를 읽어 상태 줄 앞에 `failed-uids UID[\UID...]`를 출력한다. Success와 Pending에서는 식별자를 허용하지 않는다. 필수 카운트나 실패 UID 목록이 빠졌거나 상태에 맞지 않는 식별자가 있으면 `move failed` 또는 `get failed`를 출력한다.
- C-GET에서 하나의 CT Storage 문맥에 두 구문이 제안되면 Implicit VR Little Endian을 수락한다. 평면 Explicit VR 보관본은 기존 C-STORE 변환기로 바꾸며, UID와 픽셀 바이트를 보존한다. 별도 문맥으로 Explicit VR도 수락되면 Explicit 보관본에는 그 문맥을 우선 사용한다. 수락된 문맥으로 보낼 수 없는 보관본은 해당 하위 작업만 실패한다. Implicit VR 보관본에 Explicit VR 문맥만 있거나, SQ·UN이 있는 Explicit VR 보관본에 Implicit VR 문맥만 있는 경우가 이에 해당한다.
- 하위 C-STORE는 MOVE 또는 GET 요청의 Priority를 그대로 사용한다. C-MOVE는 목적지 접속·협상 또는 C-STORE 응답 수신에 실패하면 해당 인스턴스를 실패로 세고 나머지 하위 작업을 계속한다. C-STORE 응답을 받으면 그 상태로 완료·실패·경고를 집계한다. 이후 Storage Association의 release 결과와 관계없이 같은 Q/R Association에서 다음 요청을 받을 수 있다.
- 식별자는 최대 16,384바이트, 파일 경로는 최대 4,096바이트, 색인할 개별 키의 값은 최대 256바이트다. 실행 중 보관 파일을 교체하지 않는다. Patient Root, Modality Worklist, 날짜 범위 매칭, 시퀀스 매칭, C-CANCEL-RQ 및 제품용 보관 정책은 범위 밖이다. 프로토콜 오류에 식별자나 환자 이름을 출력하지 않는다. SCU의 결과는 표준 출력에 표시된다.

## 프로토콜과 오류

- UL 헤더·아이템 길이는 big endian이다. 명령 집합의 필드는 협상 값과 별개의 Implicit VR Little Endian이다. [PS3.8 §9.3](https://dicom.nema.org/medical/dicom/current/output/chtml/part08/sect_9.3.html) · [PS3.7 §9.3.5](https://dicom.nema.org/medical/dicom/current/output/chtml/part07/sect_9.3.5.html)
- SCP는 A-ASSOCIATE-RQ 본문을 최대 65,536바이트까지 받고, 본문에 메모리를 배정하기 전에 헤더의 길이를 확인한다. 홀수 ID 1~255로 최대 128개 표현 문맥을 제안할 수 있다. 제안한 모든 문맥에 수락(0), 미지원 추상 구문(3), 미지원 전송 구문(4) 중 하나로 응답한다.
- SCU는 A-ASSOCIATE-AC의 표현 문맥 결과를 ID로 대응시킨다. 제안하지 않은 ID, 중복 ID 또는 제안하지 않은 전송 구문의 수락은 프로토콜 오류다. User Information 하위 항목은 순서에 관계없이 읽고, 올바른 길이를 가진 미인식 항목은 건너뛴다.
- SCP와 SCU는 모든 Role Selection(54H) 항목에서 본문 길이가 5바이트 이상이고 UID 길이 값과 4바이트를 합한 값이 본문 길이와 일치하는지, 두 역할 바이트가 각각 0 또는 1인지 검사한다. CT Image Storage의 동일한 역할 항목은 하나로 처리하고 서로 다른 역할 항목은 프로토콜 오류로 처리한다. 그 밖의 SOP Class는 구조만 검사하며, 역할 값과 중복은 무시한다.
- Q/R SCP는 CT Storage 문맥을 수락하고 요청자가 CT SCP 역할(`SCP=1`)을 제안한 경우에 역할 응답을 보낸다. `SCP=0`이면 연결을 수락해도 역방향 C-STORE 역할은 협상되지 않는다. Echo SCP와 Storage SCP는 `(SCU=0, SCP=0)`을 포함한 유효한 역할 제안에 기존과 같은 연결 수락 응답을 보낸다. C-GET SCU가 제안하는 CT 역할은 SCP뿐이며, CT SCU 역할을 부여하는 응답은 프로토콜 오류다.
- P-DATA-TF 본문 수신 한도는 16,384바이트이고, 명령 수신 한도는 1,024바이트다. 여러 PDV나 PDU에 걸친 명령은 같은 문맥에서 재조립한다. 송신할 때는 상대가 Maximum Length(51H)로 광고한 P-DATA-TF 본문 한도를 지킨다. [PS3.8 Annex D](https://dicom.nema.org/medical/dicom/current/output/chtml/part08/chapter_D.html) · [PS3.8 Annex E](https://dicom.nema.org/medical/dicom/current/output/chtml/part08/chapter_E.html)
- `peer-eof`는 새 PDU가 시작하기 전의 EOF, `truncated-pdu`는 프레임 중간의 EOF다. 형식 위반은 A-ABORT를 보내고 `protocol-error`를 출력한다. 피어가 A-ABORT를 보내면 `peer-abort`를 출력하고 닫는다. 예제는 10초 동안 연결을 기다리고, 연결 뒤 읽기와 쓰기에는 각 요청에서 3초 제한을 사용한다.
- [바이트 경계](dicom/wire.sal), [Association과 문맥 협상](dicom/ul.sal), [Command Set과 PDV](dicom/dimse.sal), [Verification 흐름](dicom/verification.sal)을 각각 Salus 모듈로 나눴다.

## 독립 피어와 양방향 검증

별도 Python 가상 환경을 만들어 pynetdicom Verification, CT Image Storage 및 Study Root Query/Retrieve SCU와 SCP를 Salus의 세 실행기와 대조한다. 테스트는 반환된 Message ID와 상태, 정상 release, 분할된 TCP 헤더와 복수 PDV, 문맥 거절과 잘못된 길이, 파일 보관과 동일·충돌 재전송을 확인한다. pydicom이 보관된 파일의 UID, 전송 구문, 영상 위치와 픽셀 바이트를 확인한다.

```sh
work=$(mktemp -d)
python3 -m venv "$work/venv"
"$work/venv/bin/python" -m pip install -r tests/dicom/requirements.txt
"$work/venv/bin/python" -IB -m unittest discover -s tests/dicom -v
```

DCMTK 검증은 [kcenon/dcmtk-docker](https://github.com/kcenon/dcmtk-docker)의 Test SCU와 PACS 역할을 사용한다. DCMTK를 따로 설치하지 않는다. 외부 저장소의 검증 리비전은 `3ff75935d622039c0317ffb44fdd7df96c10cfbd`이며, 해당 Dockerfile에서 만든 이미지를 지정한다. Salus 빌드용 이미지에는 C++20을 지원하는 GCC, Clang, Make와 Python 3를 설치한다. 두 피어는 같은 컨테이너 네트워크 네임스페이스의 루프백에서만 통신한다. 호스트에 DICOM 포트를 게시하지 않는다.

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

Linux 컨테이너에서 DCMTK 3.6.9로 C-ECHO를 세 Salus 엔진과 양방향으로 확인했다. C-STORE는 엔진 세 개와 전송 구문 두 종류를 양방향으로 대조해 12건 모두 성공과 정상 release를 확인했다. 양쪽 수신 파일은 `dcmdump`로 다시 열어 파일 메타와 데이터셋의 SOP UID, 전송 구문, LPS 위치·방향, 2×2 치수와 원시 픽셀 8바이트를 비교했다. Study Root 조회·전송도 같은 스크립트가 세 엔진에서 양방향으로 확인한다. DCMTK `findscu`·`movescu`·`getscu`가 Salus `qr_scp`에 붙고, Salus `find_scu`·`get_scu`·`move_scu`가 DCMTK PACS(`dcmqrscp`)에 붙는다. PACS의 C-MOVE 목적지는 dcmtk-docker의 `EXTRA_PEERS`로 등록한 DCMTK `storescp`다. C-FIND 응답의 Retrieve AE Title, 미등록 목적지의 `A801H`, 받은 파일의 UID와 픽셀을 확인한다. `getscu`가 기본으로 보내는 큰 연결 요청(표현 문맥 121개)과 `dcmqrscp`의 수락 응답은 [캡처](../../tests/dicom/captures)해 pynetdicom 쪽 시험에서도 재생한다. 기본 실행과 Salus 컴파일에는 독립 시험 피어가 필요 없다. [Docker 상호운용 검사](../../tests/dicom/test_dcmtk.sh)
