# Salus DICOM 루프백 실습

Salus 코드가 TCP에서 DICOM 연결을 협상하고 Verification 및 CT Image Storage를 처리한다. SCP는 IPv4 루프백에서 한 연결을 처리하고, SCU도 루프백만 사용한다. 이 실습은 평문과 합성 데이터로 실행한다. [구현 계획](../../docs/prereg/dicom-network.md)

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

## 프로토콜과 오류

- UL 헤더·아이템 길이는 big endian이다. 명령 집합의 필드는 협상 값과 별개의 Implicit VR Little Endian이다. [PS3.8 §9.3](https://dicom.nema.org/medical/dicom/current/output/chtml/part08/sect_9.3.html) · [PS3.7 §9.3.5](https://dicom.nema.org/medical/dicom/current/output/chtml/part07/sect_9.3.5.html)
- SCP는 Verification SOP Class와 기본 전송 구문 Implicit VR Little Endian을 협상한다. 제안한 문맥마다 수락 또는 거절 결과를 보낸다. 요청 하나에 여러 PDV가 들어오거나 여러 PDU에 걸쳐 명령이 들어와도 같은 문맥에서 재조립한다. 송신할 때는 상대가 협상에서 광고한 P-DATA 본문 크기를 지킨다. [PS3.8 Annex D](https://dicom.nema.org/medical/dicom/current/output/chtml/part08/chapter_D.html) · [PS3.8 Annex E](https://dicom.nema.org/medical/dicom/current/output/chtml/part08/chapter_E.html)
- SCP는 PDU 본문을 최대 16,384바이트, 명령을 최대 1,024바이트로 받는다. `peer-eof`는 새 PDU가 시작하기 전의 EOF, `truncated-pdu`는 프레임 중간의 EOF다. 형식 위반은 A-ABORT를 보내고 `protocol-error`를 출력한다. 피어가 A-ABORT를 보내면 `peer-abort`를 출력하고 닫는다. 예제는 10초 동안 연결을 기다리고, 연결 뒤 읽기와 쓰기에는 각 요청에서 3초 제한을 사용한다.
- [바이트 경계](dicom/wire.sal), [Association과 문맥 협상](dicom/ul.sal), [Command Set과 PDV](dicom/dimse.sal), [Verification 흐름](dicom/verification.sal)을 각각 Salus 모듈로 나눴다.

## 독립 피어와 양방향 검증

별도 Python 가상 환경을 만들어 pynetdicom Verification 및 CT Image Storage SCU와 SCP를 Salus의 세 실행기와 대조한다. 테스트는 반환된 Message ID와 상태, 정상 release, 분할된 TCP 헤더와 복수 PDV, 문맥 거절과 잘못된 길이, 파일 보관과 동일·충돌 재전송을 확인한다. pydicom이 보관된 파일의 UID, 전송 구문, 영상 위치와 픽셀 바이트를 확인한다.

```sh
work=$(mktemp -d)
python3 -m venv "$work/venv"
"$work/venv/bin/python" -m pip install -r tests/dicom/requirements.txt
"$work/venv/bin/python" -IB -m unittest discover -s tests/dicom -v
```

DCMTK 검증은 [kcenon/dcmtk-docker](https://github.com/kcenon/dcmtk-docker)의 Test SCU와 PACS 역할을 사용한다. 외부 저장소의 검증 리비전은 `3ff75935d622039c0317ffb44fdd7df96c10cfbd`이며, 해당 Dockerfile에서 만든 이미지를 지정한다. Salus 빌드용 이미지에는 C++20을 지원하는 GCC, Clang, Make와 Python 3를 설치한다. 두 피어는 같은 컨테이너 네트워크 네임스페이스의 루프백에서만 통신한다. 호스트에 DICOM 포트를 게시하지 않는다.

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

Linux 컨테이너에서 DCMTK 3.6.9로 C-ECHO를 세 Salus 엔진과 양방향으로 확인했다. C-STORE는 엔진 세 개와 전송 구문 두 종류를 양방향으로 대조해 12건 모두 성공과 정상 release를 확인했다. 양쪽 수신 파일은 `dcmdump`로 다시 열어 파일 메타와 데이터셋의 SOP UID, 전송 구문, LPS 위치·방향, 2×2 치수와 원시 픽셀 8바이트를 비교했다. 기본 실행과 Salus 컴파일에는 독립 시험 피어가 필요 없다. [Docker 상호운용 검사](../../tests/dicom/test_dcmtk.sh)
