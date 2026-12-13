# Salus DICOM 수신 구현 계획

> **언어**: [English](dicom-network.md) | **한국어**

Salus 프로그램이 DICOM TCP 연결에서 C-ECHO와 C-STORE 요청을 직접 처리하는 경로를 만든다. 첫 목표는 Verification SCP와 이를 확인하는 시험용 SCU다. 그다음 CT Image Storage SCP로 확장한다. 수신은 P3b의 작업이며 시험용 SCU는 협상과 응답을 검증하는 도구다. 제품용 C-STORE SCU와 조회·전송 서비스는 P4 일정에 따르며, 조회·전송의 루프백 선행 실습은 아래 절에 있다. [로드맵](../08-roadmap.md) · [PACS 설계](../06-pacs-3d.ko.md#62-pacs-네트워크-서비스dimse)

## 현재 구현과 기능 경계

현재 시제품의 `io::read_line()`은 UTF-8 텍스트 전용이다. 동적 바이트 버퍼와 소켓은 공개 타입에 없고, `u8`과 `extern`은 파서에서 예약되어 있다. 현재 모듈 로더는 진입 파일 기준으로 로컬 모듈을 연결한다. 기존 A01 리허설의 TCP 호스트는 시험 하네스의 전송 경계다. [입력 API](../usage.ko.md#실행-중-표준-입력에서-읽기) · [타입과 내장 함수](../../compiler/prototype/analysis.hpp) · [예약어](../../compiler/prototype/parse.cpp) · [모듈 연결](../../compiler/prototype/modules.cpp) · [A01 TCP 하네스](../../review/m2-equivalence/tcp_transport.py)

Salus 소스가 Association 상태, Presentation Context 선택, PDU·PDV 구성과 해석, DIMSE 명령과 상태 응답, 수신 데이터셋을 보관할 시점을 소유한다. 공통 C++ 런타임은 운영체제 TCP 리스너·스트림, 길이 제한 바이트 버퍼, 파일 쓰기·게시와 자원 해제를 제공한다. DCMTK와 pynetdicom은 독립 시험 피어로 사용한다. 기본 실행과 빌드에서 이 도구들을 설치할 필요가 없다. 첫 구현은 독립 worktree에서 macOS와 Linux의 숫자형 IPv4 루프백 주소로 시작한다.

시험 리스너는 `127.0.0.1`만 바인딩하고, 시험 SCU도 같은 주소에만 연결한다. 평문 사용은 이름에 드러내고 생성한 합성 데이터로 시험한다. 운영 환경으로 확장할 때에는 `std.net` 설계의 TLS 기본값, mTLS 피어 인증, 명시적인 평문 예외 및 PHI 정책을 적용한다. AE 제목은 호출 라우팅에 쓰며 노드 인증은 인증서와 연결한다. [네트워크 기본값](../05-network-hl7.ko.md#51-network-보안이-기본값)

## P3b 시제품 결과

Salus Verification SCU·SCP와 CT Image Storage SCU·SCP가 Association을 협상하고 DIMSE 메시지를 주고받는다. CT SCU는 경로를 지정한 로컬 PS3.10 파일을 읽으며, SCP는 지정 디렉터리에 UID별 PS3.10 파일을 게시한다. 합성 루프백 SCU는 P3b 수신 경로 및 외부 PACS의 동작을 확인하는 시험 도구다. 제품용 C-STORE SCU는 P4 범위에 둔다. [실행 방법과 입력 계약](../../examples/dicom/README.md)

macOS에서 AST·MIR·네이티브와 pynetdicom 3.0.4를 양방향으로 실행했다. C-ECHO의 ID·성공 상태·release, CT의 두 전송 구문, Explicit 파일의 Implicit 전송 대안, 512×512 16비트 픽셀을 대조했다. 분할된 TCP·PDV, 지원하지 않는 문맥, 길이 초과·중단에서의 종료 상태도 확인했다. pydicom 3.0.2로 보관 파일의 전송 구문, SOP UID, 위치·방향·간격과 픽셀 바이트를 다시 읽었다. 동일 재전송은 한 파일을 유지하고, UID 충돌과 저장 실패에서는 성공 응답을 하지 않는다. [독립 Verification 피어 시험](../../tests/dicom/test_echo.py) · [CT 저장과 재전송 시험](../../tests/dicom/test_store.py)

Linux 공유 루프백에서는 `dcmtk-docker` 리비전 `3ff75935d622039c0317ffb44fdd7df96c10cfbd`의 DCMTK 3.6.9 Test SCU와 PACS를 사용했다. 각 Salus 엔진에서 C-ECHO 양방향을 확인했다. C-STORE는 엔진·방향·전송 구문을 조합한 12건이 성공했고, 독립 파일 검사에서 양쪽 보관본의 SOP UID, 전송 구문, 영상 위치·방향, 치수와 합성 픽셀 바이트가 기대값과 일치했다. 참조한 DICOM 표준은 PS3.5·PS3.7·PS3.8·PS3.10 2026e 판이다. [Docker 상호운용 검사](../../tests/dicom/test_dcmtk.sh) · [DCMTK 시험 환경](https://github.com/kcenon/dcmtk-docker)

시제품 CT 프로필은 Implicit VR Little Endian과 Explicit VR Little Endian의 비압축 데이터셋으로 제한한다. 압축 전송 구문 및 미정 길이 데이터셋은 지원 범위 밖이다. 운영 TLS·mTLS, PHI 정책, 지속 수신 서비스, 영상 게이트웨이의 저널·복구 통합과 제품 관문의 퍼징은 후속 검증 범위에 둔다. [P3b 관문](../08-roadmap.ko.md#833-관문)

## Query/Retrieve 루프백 실습

2026-11-26에 Study Root Query/Retrieve의 C-FIND, C-MOVE, C-GET을 같은 루프백 실습에 더했다. 제품 계획에서 이 서비스는 v1 다음 단계인 P4(미니 PACS)에 있다. 여기 있는 것은 그 선행 실험이며, 평문 루프백과 합성 데이터로만 실행한다. 색인 복구, AE 인증, PHI 정책은 없다. [실행 방법과 지원 프로필](../../examples/dicom/README.ko.md#queryretrieve-지원-프로필) · [P4의 범위](../08-roadmap.ko.md#831-트랙-l의-단계)

| 항목 | 내용 |
|---|---|
| 정보 모델 | Study Root의 FIND·MOVE·GET. Patient Root와 Modality Worklist는 없다 |
| 질의 | 수준 `STUDY`·`SERIES`·`IMAGE`. 단일 값, 범용, UID 목록, 와일드카드(`*`, `?`) 매칭. 날짜 범위와 시퀀스 매칭은 없다 |
| 식별자 | Implicit VR Little Endian, 기본 문자 집합(ASCII) |
| C-MOVE | 목적지 AE 제목을 입력으로 받은 표에서 찾아 인스턴스마다 새 Association으로 C-STORE한다. 모르는 목적지는 A801H |
| C-GET | 같은 Association에서 역방향 C-STORE. SCP/SCU Role Selection으로 협상한 Storage 문맥만 쓴다 |
| 보관소 | 수신기가 PS3.10 파일의 경로 목록을 입력받아 색인한다. 디렉터리를 나열하는 내장은 없다 |
| 없는 것 | C-CANCEL 처리, 지속 수신(한 연결을 처리하고 끝난다), 압축 전송 구문 |

처리계에는 내장 두 개를 더했다. `tcp::try_connect_loopback_plaintext`는 연결에 실패해도 패닉하지 않고, `tcp::connect_status`가 성공 0, 연결 오류 −1, 시간 초과 −2를 돌려준다. C-MOVE의 목적지 하나가 꺼져 있어도 수신기가 그 인스턴스를 실패로 세고 나머지를 처리하게 하려는 것이다. 기존 `tcp::connect_loopback_plaintext`의 동작은 그대로다.

기준 판은 PS3.4·PS3.7 2026e다. 구현하면서 원문으로 확인해 고친 것이 있다.

- **최종 상태.** 하위 작업이 모두 성공하면 `0000H`, **모두 실패하면 Failure**(이 구현은 `C001H`), 그 밖은 `B000H`다. 처음 계약은 "실패가 하나라도 있으면 `B000H`"였는데 2026e C.4.2.3.1("Failure if all sub-operations yielded a Failure status")과 달라 고쳤다.
- **C-FIND 응답의 Retrieve AE Title.** C.4.1.1.3.2는 응답 식별자에 Retrieve AE Title이나 Storage Media File-Set을 요구한다. 첫 구현은 이를 생략했고, 반대로 SCU는 이 요소가 든 응답을 거절했다.
- **질의 수준의 고유 키.** C.4.1.2.1에 따라 요청에 반드시 넣는다. 사용자가 주지 않으면 SCU가 길이 0으로 넣는다.
- **카운트 요소.** 수신기는 최종 응답에 Remaining을 담지 않는다(C.4.2.1.6). 다만 pynetdicom 3.0.4가 최종 Success에 `Remaining=0`을 보내는 것을 실측했으므로, SCU는 최종 응답의 Remaining을 오류로 보지 않고 무시한다. 보내는 쪽은 표준대로, 받는 쪽은 관대하게 한 것이다.
- **Priority.** 요청의 Priority를 하위 C-STORE에 그대로 쓴다(C.4.2.1.2).

검증은 세 가지로 했다.

| 수단 | 범위 | 결과 |
|---|---|---|
| Salus 단위 시험(`salus test --engines=both examples/dicom`) | 식별자 코덱, 매칭 경계, 계층 규칙, 명령 인코딩, 역할 협상, 문맥의 전송 구문 선택, 소켓 없는 프로토콜 왕복 | AST·MIR·네이티브에서 통과 |
| 실소켓 시험(`tests/dicom/test_query_retrieve.py`) | Salus끼리, 그리고 pynetdicom 3.0.4와 양방향. 실패 경로(모르는 목적지, 꺼진 목적지, 저장 거절, 계층 규칙 위반, 역할 없는 C-GET, 표준에 어긋난 응답) | macOS arm64에서 `tests/dicom` 전체 통과 |
| DCMTK 3.6.9 상호운용(`tests/dicom/test_dcmtk.sh`) | 고정한 `kcenon/dcmtk-docker` 이미지의 `findscu`·`movescu`·`getscu`가 Salus 수신기에, Salus 요청 샘플이 `dcmqrscp` PACS에 붙는다. C-MOVE의 목적지는 `EXTRA_PEERS`로 등록한 DCMTK `storescp`다. 받은 파일은 `dcmdump`로 UID와 픽셀을 다시 확인한다 | Linux aarch64 컨테이너에서 세 실행기 모두 양방향 통과 |
| 별도 세션의 교차 검증 | 프로토콜 바이트의 표준 적합성, 매칭, 입력 견고성, 집계, 새 내장, 시험의 의미 | 지적을 반영하고 좁은 재검증을 거쳤다 |

실소켓 시험이 모두 통과한 뒤에도 교차 검증이 표준과 어긋난 점을 찾았다. 독립 피어 시험에서 pynetdicom 쪽의 응답은 시험 코드가 구성하는데, 그 응답을 Salus가 기대하는 모양으로 만들어 양쪽이 같은 누락을 공유했기 때문이다. 다른 라이브러리와 붙였더라도 상대의 동작을 시험 작성자가 정하면 독립성이 없다. 표준 원문은 보내는 바이트가 맞는지를, 실제 구현과의 대화는 받는 쪽이 현실을 견디는지를 확인해 주므로 둘 다 필요했다.

DCMTK와 붙였을 때 pynetdicom 시험이 모두 통과한 뒤에도 C-GET의 연결 협상이 양방향으로 실패했다. 실제로 오간 바이트를 캡처해 원인을 찾았다. [캡처](../../tests/dicom/captures)

- **큰 연결 요청.** DCMTK `getscu`는 기본으로 표현 문맥 121개와 Role Selection 항목 120개를 제안해 A-ASSOCIATE-RQ가 17,429바이트다. 수신기가 P-DATA-TF의 상한 16,384바이트를 연결 요청에도 적용해 끊었다. 연결 요청의 상한을 65,536바이트로 따로 두고, 표현 문맥 128개까지 받아 모든 문맥에 결과를 돌려주게 했다.
- **중복 Role Selection.** DCMTK `dcmqrscp`의 수락 응답은 같은 SOP Class의 Role Selection 항목을 그 SOP Class를 쓰는 문맥마다 하나씩 보낸다. 요청자가 중복을 오류로 보아 끊었다. 값이 같은 중복은 하나로 보고 값이 다르면 오류로 본다. 문맥 결과와 User Information 하위 항목의 순서에도 기대지 않는다.
- **고친 뒤의 좁은 교차 검토.** 외부 입력을 받는 연결 협상 해석이 바뀌었으므로 그 부분만 다시 검토했다. 차단은 없었고, Role Selection의 UID 길이를 읽기 전에 항목 길이를 확인하지 않는 것과 `echo_scp`·`store_scp`가 역할 값 `(0,0)`인 요청을 거절하게 된 회귀를 고쳤다. Role Selection은 모든 항목의 구조를 검사하되 값은 이 실습이 쓰는 CT Image Storage의 항목에서만 본다.

pynetdicom은 필요한 문맥만 제안하고 응답을 가지런히 보내지만 DCMTK는 가능한 문맥을 모두 제안하고 항목의 순서와 개수가 다르다. 한 구현과만 맞추면 그 구현의 습관에 맞춘 것이 된다.

남은 한계는 다음과 같다. 정식 타깃인 Linux x86-64에서는 실행하지 않았다(DCMTK 검사는 Linux aarch64 컨테이너, pynetdicom 검사는 macOS arm64에서 실행했다). 구현 작업 환경의 샌드박스가 루프백 바인딩과 Docker를 막아, 구현자는 실소켓 시험을 한 번도 실행하지 못했고 별도 환경에서 실행한 결과와 캡처한 바이트로 재작업했다. 시간 초과(−2) 경로는 실제 소켓으로 안정적으로 만들 수 없어 오류 주입으로만 확인했다.

## 구현 순서와 통과 기준

| 단계 | 구현 | 통과 기준 |
|---|---|---|
| 1. 바이트와 TCP | 길이 제한 바이트 버퍼와 바이트 읽기·추가, 루프백 TCP 리스너와 스트림의 읽기·쓰기·종료. 프로토콜 필드의 엔디언 변환은 Salus 함수에 둔다. | AST, MIR, 네이티브가 NUL과 UTF-8 밖의 바이트가 섞인 입력을 그대로 주고받는다. 부분 읽기와 부분 쓰기, 정상 EOF와 중간 EOF, 읽기·쓰기 기한, 길이 상한, 패닉 뒤 자원 해제를 각각 확인한다. macOS·Linux에서 시스템이 지정한 포트를 사용한다. |
| 2. Verification SCP | `A-ASSOCIATE`, `P-DATA-TF`, `A-RELEASE`, `A-ABORT`와 Verification SOP Context를 처리한다. `C-ECHO-RQ`의 Message ID를 응답에 연결하고 데이터셋 없이 응답한다. | 외부 `echoscu`에서 각 Salus 엔진의 SCP에 연결해 성공 상태 `0x0000`, 응답 Message ID, 정상 release를 확인한다. 역방향은 작은 Salus 시험 SCU와 외부 Verification SCP로 확인한다. 분할된 TCP 입력·복수 PDV, 지원하지 않는 Context, 제한 위반, 피어 중단에서 상태를 확인한다. |
| 3. CT Image Storage SCP | CT Image Storage에 Implicit VR Little Endian 및 Explicit VR Little Endian을 협상한다. DIMSE 명령은 고정 인코딩을 따른다. 수신 파일 크기를 제한하고 명령·협상·데이터셋의 SOP UID 일치를 검사한다. PS3.10 파일 메타를 생성하고 수신 데이터셋 바이트를 붙인다. | DCMTK와 별개 구현이 두 전송 구문으로 시험한다. 양쪽 피어가 확인한 전송 구문, C-STORE 응답 및 저장 결과를 대조한다. 저장 파일을 독립 리더로 열어 SOP Class/Instance UID, 전송 구문, 영상 위치와 픽셀 바이트를 비교한다. 임시 파일 쓰기 실패, 전송 중 연결 단절 및 UID 충돌에서 성공 응답이 없고 기존 최종 파일이 유지된다. |
| 4. 재전송과 P3b 연결 | 성공 응답 전에 저장을 게시하고, 응답 유실과 재전송을 확인한다. 영상 게이트웨이를 연결할 때에는 원본 보존과 작업 커밋을 맞춘다. | 동일 UID·동일 내용의 재전송은 최종 파일 한 개로 귀결된다. 같은 UID의 다른 내용은 기존 파일을 덮어쓰지 않는다. 저장 실패와 응답 유실을 구분한다. 게이트웨이 통합에서는 원본이 격리에 보존되고 작업이 커밋된 뒤 성공으로 응답하며 재시작 시험을 통과한다. |

UL 계층의 PDU·PDV와 연결 상태는 PS3.8을, 명령 집합과 응답 연계는 PS3.7을 따른다. 서비스별 상태는 PS3.4를 따른다. 이 계획의 Verification 및 비압축 CT Image Storage 시험 프로필에서 SCU는 제안하는 추상 구문마다 기본 전송 구문인 Implicit VR Little Endian을 포함한다. 저장 파일 메타의 전송 구문 UID는 수신 데이터셋 인코딩을 가리킨다. 시험에 사용한 표준 판과 외부 피어 버전은 실행 결과에 남긴다. [PS3.8](https://dicom.nema.org/medical/dicom/current/output/html/part08.html) · [PS3.7](https://dicom.nema.org/medical/dicom/current/output/html/part07.html) · [PS3.4](https://dicom.nema.org/medical/dicom/current/output/html/part04.html) · [PS3.5 §10.1](https://dicom.nema.org/medical/dicom/current/output/chtml/part05/chapter_10.html#sect_10.1) · [PS3.10](https://dicom.nema.org/medical/dicom/current/output/html/part10.html)

전송 바이트와 PDU·명령·데이터셋 크기의 상한은 배정 전에 확인한다. C-STORE에서는 최종 이름에 쓰기 전 임시 파일을 닫고 게시를 마친다. 발신자가 타임아웃을 관찰하면 보관 여부는 불확실하다. 이 시험에서 검증하는 저장은 단일 파일 게시다. 제품 영상 게이트웨이의 작업 저널, 실패 복구와 감사는 별도 통합 기준을 적용한다. [영상 게이트웨이 계약](../05-network-hl7.ko.md#58-영상-게이트웨이의-작업-저널과-오더-변경v1)

### 바이트와 길이 필드

Salus에서 바이트 하나는 `0..255` 범위의 `i32`로 읽고 쓴다. 길이 필드의 전체 폭이 입력에 있는지 먼저 확인하며, big endian은 앞에서 뒤로, little endian은 뒤에서 앞으로 순회해 최상위 바이트부터 누적한다. 누적값 `prefix`는 0으로 시작한다. 각 바이트 `digit`에 대해 `prefix > max / 256`이거나 `prefix == max / 256`이고 `digit > max % 256`이면 범위 오류를 반환한다. 두 검사에 걸리지 않은 경우에만 `prefix * 256 + digit`을 계산한다. `max`는 `i32` 양의 최댓값과 해당 필드 상한 중 더 작은 값이다. 이렇게 확인한 길이도 실제 남은 바이트와 비교한 뒤 사용한다.

PS3.8의 UL PDU·PDV 길이는 부호 없는 big endian 값이다. `FF FF FF FF`는 미정 길이 표지로 해석하지 않으며, 상한을 넘으므로 배정 전에 거절한다. PS3.5 데이터셋의 32비트 Value Length에서는 표준이 허용하는 VR과 전송 구문에서만 `FF FF FF FF`를 `Undefined Length`로 분류한다. 예를 들어 `SQ`, Explicit VR의 `UN`, 캡슐화 전송 구문에서 허용되는 `OB` 픽셀 데이터가 해당한다. 미정 길이 Item도 구조상 허용되는 위치에서만 인정한다. 지원하는 경우 Item 헤더 및 길이를 순서대로 해석하고 Item/Sequence Delimitation을 해당 중첩 수준에서 확인한다. 첫 합성 CT 프로필은 미정 길이 구성을 지원 범위 밖으로 두며, 미정 길이 표지가 허용되지 않는 위치 또는 구현이 지원하지 않는 위치에 있으면 C-STORE를 거절한다. 수신 데이터셋의 숫자 길이 검사에 앞서 이 문맥을 판정한다. [PS3.8 §9.3](https://dicom.nema.org/medical/dicom/current/output/html/part08.html#sect_9.3) · [PS3.5 §7.1](https://dicom.nema.org/medical/dicom/current/output/chtml/part05/chapter_7.html) · [PS3.5 §7.5](https://dicom.nema.org/medical/dicom/current/output/chtml/part05/sect_7.5.html)

AST·MIR·네이티브에서 `00`, `7F`, `80`, `FF`가 각각 `0`, `127`, `128`, `255`로 왕복하는지 확인한다. 양쪽 엔디언에서 `0x7fffffff`는 `max = 2147483647`인 누적 시험의 경계값으로 통과하고, `0x80000000`과 `0xffffffff`는 숫자 길이로 거절한다. 실제 필드의 상한과 입력 길이는 별도로 시험한다. UL에서는 `0xffffffff`가 항상 길이 오류이고, 데이터셋에서는 허용 문맥의 미정 길이와 문맥 위반을 구분하며 첫 프로필에서 둘 다 최종 파일을 생성하지 않는지 확인한다.

## 공개 API와 실행기 지원

1차 공개 경계의 후보는 `TcpListener::bind_loopback_plaintext`, `accept`, `TcpStream::connect_loopback_plaintext`, `read`, `write_all`, `close`다. `read`는 읽은 바이트, 정상 EOF, 오류를 식별하게 한다. 바이트 버퍼의 첨자는 범위를 검사하고, 디스크립터는 복사할 수 없는 타입으로 다룬다. 소유 값이 해제되면 연결이나 리스너도 닫힌다. 첫 버전은 연결 한 개에서 요청을 차례로 처리한다.

그 위의 Salus 모듈에서 `Association::echo`, `Association::release`, SCP의 요청 수신과 응답을 먼저 노출한다. C-STORE에서는 보관 대상과 핸들러를 연결하고, 저장이 끝난 요청만 성공으로 응답하도록 한다. API는 전송 오류와 수신한 DIMSE 상태를 구분하며 식별자·영상 본문을 기본 로그에 포함하지 않는다. 공개 모듈 이름과 구체 함수 시그니처는 첫 통신 구현으로 검증한 뒤 확정한다.

내장 호출은 `engine.cpp`의 타입 검사와 AST 실행기, `mir_lower.cpp`·`mir_vm.cpp`의 MIR 경로, `mir_llvm.cpp`의 C ABI 호출로 연결한다. 세 실행기의 소켓·파일 동작은 공통 런타임을 사용한다. Makefile의 컴파일러, 일반 런타임, 새니타이저 런타임 대상에 같은 진입점이 있게 한다. 입출력에 부수 효과가 있으므로 계약과 `assert` 조건식, CPU 잡에서 호출할 수 없다. 첫 버전에서는 라이브 네트워크·파일 효과를 기록·재생하거나 네이티브 REPL에서 실행하는 요청을 효과 발생 전에 진단한다. [타입 검사와 AST](../../compiler/prototype/engine.cpp) · [MIR 변환](../../compiler/prototype/mir_lower.cpp) · [MIR 실행](../../compiler/prototype/mir_vm.cpp) · [LLVM 방출](../../compiler/prototype/mir_llvm.cpp) · [빌드 대상](../../compiler/prototype/Makefile)

단위 시험에서 Salus 모듈에 바이트 픽스처를 넣어 엔진별 상태 및 출력 바이트를 대조하고, 실소켓 시험은 독립 외부 피어로 수행한다. 루프백 C-ECHO 통과를 먼저 판정한 뒤 CT 수신으로 넘어간다. 제품 P3b 관문에서는 두 외부 DICOM 구현과의 상호운용, UL·파서 퍼징 및 게이트웨이 복구 시나리오를 추가로 검증한다. [DCMTK SCU API](https://support.dcmtk.org/docs/classDcmSCU.html) · [pynetdicom SCP 문서](https://pydicom.github.io/pynetdicom/stable/tutorials/create_scp.html) · [G3b 관문](../08-roadmap.ko.md#833-관문)

## M1 PS3.6 태그 사전 생성

M1은 게시자의 변경 없는 PS3.6 **2026d** DocBook XML을 입력으로 받는다. SHA-256 `fa9f0f8d67eba692dcf95cfeae0a8f4e071beeb7844215a860bc4b9d5dfaad25`와 본문 판을 확인한다. 상호운용 절의 2026e 인용은 그 검토의 출처이고, 여기서는 바이트를 고정한 2026d를 사전 재현에 사용한다. [고정 원본 XML](https://dicom.nema.org/medical/dicom/2026d/source/docbook/part06/part06.xml) · [사전 생성기](../../review/m1-dicom/generate_dictionary.py)

| 원문 표 | JSON 레지스트리 | 출력 행 |
|---|---|---:|
| 6-1 데이터 요소 | `data_elements` | 5,268 |
| 7-1 파일 메타 | `file_meta` | 22 |
| 8-1 디렉터리 구조 | `directory` | 19 |
| 9-1 RTP | `rtp` | 1 |

스키마 1의 `source`가 판·원본 해시·출처와 표 번호를 적는다. 레지스트리 안에서는 태그순으로 정렬한다. `tag`는 그룹·요소를 잇는 8자리이고 반복 자리는 `x`다. `tag_value`와 `tag_mask`는 태그의 고정 4비트 자리를 나타내는 16진 문자열이다. 이 마스크는 표의 표기를 보존한다. 실제 Overlay 그룹 제한(짝수 `6000–601E`)이나 사설 태그의 사용 판단은 PS3.5의 별도 규칙을 따른다. [PS3.5 §7.6 반복 그룹](https://dicom.nema.org/medical/dicom/current/output/chtml/part05/sect_7.6.html)

`vr`은 대안의 순서를 보존하고 공란과 주석 참조를 각각 `unspecified`, `see_note`로 표시한다. `vm_expression`에는 원문 VM 표기, `vm`에는 각 대안의 최소값·최대값·배수 조건을 담는다. `max: null`은 상한이 없는 대안이고 `vm: null`은 원문 공란이다. `status`에는 폐기 표지, 해당 요소가 마지막으로 문서화된 판, 주석 참조와 DICOS·DICONDE 표식을 구분해 둔다. IOD의 필수 여부, 실제 VR 선택과 메시지 해석은 이 사전에서 판정하지 않는다.

```sh
dicom_work=$(mktemp -d)
curl -fsSL https://dicom.nema.org/medical/dicom/2026d/source/docbook/part06/part06.xml -o "$dicom_work/part06.xml"
python3 -IB review/m1-dicom/generate_dictionary.py "$dicom_work/part06.xml" > "$dicom_work/salus-ps36.json"
SALUS_DICOM_PS36_XML="$dicom_work/part06.xml" python3 -IB -m unittest discover -s tests/m1 -p test_dicom_dictionary.py
```

2026-11-24에 `eaa18d6` 기준판 위에서 기대값을 먼저 적었다. 합성 원본의 다섯 시험이 빈 생성기에서 실패하고 구현 뒤 통과했다. 고정 원본으로 실행한 시험은 총 5,310행의 표별 건수를 확인하고, 기존 PACS 소스의 CT 데이터 요소 38개·파일 메타 요소 7개·참조 시퀀스 4개의 태그와 VR을 대조했다. 별도 Sol 검토에서는 다른 XML 파서로 5,310행의 출력 필드를 원문과 각각 대조했다. 출력 두 번의 SHA-256은 `29fdf21aaac8674746cb41be6fb8c7f19583bcce8e71ffb4cbb6d30fd29055d1`이다. 오프라인 기본 CI는 합성 XML을 쓰며 원본을 내려받지 않는다. [합성 및 원본 확인](../../tests/m1/test_dicom_dictionary.py) · [비교 대상 PACS 예제](../../examples/dicom/dicom/dataset.sal)

NEMA의 DICOM 위원회 절차 §8.8은 변경 없는 발췌의 사용 및 공표에 출처·유지관리·책임 및 보증 조건을 둔다. 저장소에는 생성기와 합성 시험만 두며 원본 XML·생성 JSON은 로컬에서 이용한다. 배포하려면 실제 산출물에 적용되는 권한을 확인한다. 현재 생성기의 범위는 네 요소 표다. UID와 컨텍스트 목록, PS3.7 명령 필드, 사설 태그, 전송 파서, 실제 DICOM 적합성은 별도다. HL7 어휘 사전과 원시 말뭉치는 별도 경로에 있다. 나머지 M1 산출물은 별도로 확인한다. [HL7 어휘 사전](../../review/m1-hl7/README.md) · [NEMA DICOM 위원회 절차 §8.8](https://dicom.nema.org/dicom/geninfo/procedures.pdf)

## M1 합성 Part 10 말뭉치

기존 Salus `ct_fixture.sal`의 2×2 비압축 CT를 바탕으로 Explicit VR Little Endian과 Implicit VR Little Endian 각각에서 두 한국어 PN 인코딩을 교차해 파일 4개를 만들었다. 파일 메타는 모두 Explicit VR Little Endian이다. 생성기는 원본 데이터세트에 Specific Character Set을 삽입하고 Patient Name을 바꾼다. 문자셋별 SOP Instance UID를 File Meta와 데이터세트에 같은 길이로 맞춘다. Study·Series UID와 기하·Pixel Data는 원본 값을 사용한다. [기존 CT 생성 소스](../../examples/dicom/ct_fixture.sal) · [말뭉치 생성기](../../review/m1-dicom/make_corpus.py) · [PS3.10 §7](https://dicom.nema.org/medical/dicom/2026d/output/chtml/part10/chapter_7.html)

| 원시 파일 이름 | (0008,0005) | (0010,0010) |
|---|---|---|
| `ct-utf8-{explicit,implicit}.dcm` | `ISO_IR 192` 단일 값 | `Han^CaseU=韓^漢字=한^힣`. 알파벳·표의·표음 그룹과 U+D7A3의 UTF-8을 핀으로 둔다. |
| `ct-iso2022-{explicit,implicit}.dcm` | 첫 값이 빈 `\ISO 2022 IR 149` | `Han^CaseA=韓^漢字=한^가람`. 알파벳·표의·표음 그룹과 끝 SPACE 패딩을 핀으로 둔다. |

ISO 2022 사례는 PS3.5 §6.1.2.5.3과 부속서 I.2를 따른다. 기본 ASCII가 적용되는 `^`·`=` 뒤의 한글·한자 성분마다 `ESC $ ) C`(`1B 24 29 43`)로 G1을 다시 지정한다. ASCII G0는 계속 사용하며, 레거시 성분에는 선택한 KS X 1001의 2바이트 매핑만 쓴다. UTF-8 사례에는 코드 확장 escape가 없으며 첫 그룹은 ASCII이고 한자와 한글은 각각 둘째와 셋째 그룹에 둔다. [PS3.5 §6.2.1.2](https://dicom.nema.org/medical/dicom/2026d/output/chtml/part05/sect_6.2.html#sect_6.2.1.2) · [PS3.5 §6.1.2.5.3](https://dicom.nema.org/medical/dicom/2026d/output/chtml/part05/chapter_6.html#sect_6.1.2.5.3) · [PS3.5 부속서 I.2](https://dicom.nema.org/medical/dicom/2026d/output/chtml/part05/sect_I.2.html)

원시 검사는 preamble·`DICM`·메타 길이, UID의 File Meta/데이터세트 일치, 태그의 인코딩과 두 PN의 바이트를 정확히 비교한다. LPS 위치 `[10,20,30]`, 방향 `[1,0,0,0,1,0]`, 행·열 간격 각각 0.5 mm를 확인한다. 픽셀은 16비트 부호 없는 Little Endian `[0,127,128,65535]`의 8바이트다. 별도 오프라인 판독 경로에서 pydicom 3.0.2로 네 파일의 문자열·기하·픽셀을 확인했다. [원시 말뭉치와 해시](../../review/m1-dicom/corpus/) · [독립 판독 및 재생성 시험](../../tests/m1/test_dicom_corpus.py)

```sh
make -C compiler/prototype
python3 -IB -m unittest discover -s tests/m1 -p test_dicom_corpus.py
dicom_work=$(mktemp -d)
python3 -IB review/m1-dicom/make_corpus.py --salus compiler/prototype/build/salus "$dicom_work/corpus"
(cd "$dicom_work/corpus" && shasum -a 256 -c SHA256SUMS)
```

독립 판독은 `tests/dicom/requirements.txt`를 설치한 Python 환경에서 `SALUS_DICOM_CORPUS_DECODE=1`과 같은 unittest 명령으로 재현한다. CI는 기존 DICOM 가상환경을 사용한다. 기준판 `7796a4f`에서 파일·생성기를 추가하기 전 시험으로 목록 실패와 파일 누락을 확인한 뒤, 생성·원시·독립 판독 시험 4개가 모두 통과했다. 다시 생성한 네 파일의 바이트와 저장된 SHA-256은 일치했다.

이 결과의 범위는 합성 파일의 Part 10 구조, 두 전송 구문의 지정 값과 PN 디코딩이다. Salus의 PN API 통과, CT IOD 전체 적합성, 임상 영상 처리와 네트워크 왕복은 별도다.
