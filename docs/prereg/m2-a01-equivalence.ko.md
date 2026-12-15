# M2 동등성 비교 초안 · ADT A01

> **언어**: [English](m2-a01-equivalence.md) | **한국어**

G0에서 이 문서의 A01 동등성, 정규화·정지 상태·독립 기대값·장애 대조 규칙을 채택했다. 이후 기능은 해당 단계에서 별도 고정한다. [2026-11-24 G0 위임 판정](g0-review.md)

채택한 A01 비교 범위의 첫 사례는 같은 합성 입원 메시지(ADT A01)를 순서대로 처리한 두 실행이다. 각 실행에서 수집한 ACK, 최종 FHIR Patient, 감사를 비교한다. 수기 관측 파일로 비교 규칙을 시험하고, 로컬 Rust와 Salus의 세 실행기에 같은 입력을 보내 실제 관측을 사례별 기대값과 대조한다. G0에서 위임 판정으로 이 비교 규칙을 채택했다. M2와 Salus MVP가 준비되면 각 구현의 수집기가 같은 형식으로 관측을 내보낸다. [로드맵 8.6](../08-roadmap.ko.md#86-검증-전략)

## 실행과 판독

저장소 루트에서 Python 3.9 이상으로 실행한다. 두 인수는 각각 기준 실행과 비교할 실행에서 수집한 JSON 파일이다.

```sh
python3 -B review/m2-equivalence/compare.py review/m2-equivalence/examples/reference.json review/m2-equivalence/examples/candidate.json
python3 -IB tests/m2/test_equivalence.py
```

| 종료 코드 | JSON의 `status` | 판독 |
|---|---|---|
| 0 | `equivalent` | 아래 규칙으로 정규화한 세 관측 영역이 모두 일치한다. |
| 1 | `different` | `differences`에 차이가 난 영역이 `acks`, `patients`, `audit` 순서로 나온다. |
| 2 | `incomparable` | 파일 형식, 입력 일치 여부, 정지 조건, 참조 무결성 중 하나를 확인해야 한다. 잘못된 CLI 인수는 도움말과 종료 코드 2를 돌려준다. |

보고서에는 상태, 영역 이름 또는 실패 사유 코드만 담는다. 실제 업무 값과 식별자는 관측 파일에서 확인한다. 두 구현이 같은 실수를 할 수 있으므로 정답 여부는 사전에 정한 기대 출력과도 대조한다.

제공된 두 예제는 생성 ID·시각과 감사 재전송 횟수가 달라도 `equivalent`가 나온다. `candidate.json`의 사본에서 `MSA-1`을 `AA`에서 `AE`로 바꿔 다시 비교하면 `differences`에 `acks`가 나온다. 같은 사본에서 `boundary.pending.audit`을 1로 바꾸면 감사 전달이 끝나지 않아 `incomparable`이 나온다.

## 실제 처리기로 A01 재현하기

저장소 루트에서 macOS 또는 Linux, Python 3.9 이상, `PATH`에 있는 `rustc`로 실행한다. 기본 명령은 표준 라이브러리만 쓰는 Rust 처리기를 임시 디렉터리에 빌드하고 재전송·거부를 포함한 8건을 처리한다. `--case training-admission`은 기존 단일 입원 예제의 원문과 기대값을 사용한다.

```sh
python3 -IB review/m2-equivalence/rehearse.py
m2_dir=$(mktemp -d)
python3 -IB review/m2-equivalence/rehearse.py --case training-admission --output "$m2_dir/observed.json"
python3 -IB review/m2-equivalence/compare.py review/m2-equivalence/examples/reference.json "$m2_dir/observed.json"
python3 -IB tests/m2/test_rehearsal.py
```

| 사례 | 주입 순서와 기대 결과 |
|---|---|
| `training-admission` | 훈련용 A01 한 건에 `AA`와 원래 메시지 ID를 반환한다. Patient 한 건과 그 Patient를 가리키는 등록 감사 한 건이 남는다. |
| `retry-and-rejection` | 첫 A01과 바이트가 같은 재전송에는 동일한 ACK를 돌려준다. 이어서 송신 앱만 바꾼 A01, 송신 시설을 바꾼 디버깅용 A01이 같은 원본 메시지 ID로 각각 처리된다. PID-3 누락에는 `AE`와 `ERR-3`의 101, 운영용 처리 ID·A08·미지원 버전에는 차례로 `AR`를 반환한다. ACK는 8개이고 최종 Patient와 등록 감사는 각각 3건이다. |

두 사례의 기대 ACK, Patient와 감사는 저장소의 고정 JSON에 있다. 수집기는 원문만 처리기에 전달한다. 각 메시지의 실제 응답을 받은 뒤 다음 메시지를 보내고, 마지막 ACK를 받으면 입력을 닫는다. 처리기가 정상 종료하고 출력이 닫힌 뒤 최종 저장소 두 개를 읽어 정지 시점을 판정한다. `equivalent`는 해당 실행이 사례의 기대값과 일치했다는 뜻이다. 두 실행이 똑같이 잘못된 원본 ID를 돌려주는 경우에도 각각 기대값과 대조하면 `different`와 `acks`가 나온다. [단일 입원 기대값](../../review/m2-equivalence/examples/reference.json) · [재전송·거부 기대값](../../review/m2-equivalence/examples/retry-and-rejection.json)

기본 파이프 모드에서 다른 동기식 처리기를 연결하려면 `--processor /path/to/executable`을 지정한다. 실행 파일은 빈 관측 디렉터리 경로 하나를 인수로 받는다. 표준 입력과 표준 출력은 메시지마다 MLLP의 시작 바이트 `0B`, 세그먼트 끝이 CR인 ER7 원문, 끝 바이트 `1C 0D`를 주고받는다. ACK의 송수신처를 확인하고 UTC 오프셋이 있는 MSH-7을 UTC로 변환한다. 이번 사례의 ACK 형식은 MSH·MSA와 선택적 ERR 세그먼트다. [MLLP 블록 형식](https://hl7.eu/refactored/transport01mllp.html) · [저장소의 original ACK 처리 규칙](../05-network-hl7.md)

처리기는 입력이 닫히면 최종 Patient 배열을 `patients.json`, 전달 순서의 감사 배열을 `audit.json`에 기록하고 종료한다. 수집기는 `urn:salus:example:patient`의 합성 식별자 `TEST-001`부터 `TEST-004`까지를 시험 키 `case-a`부터 `case-d`에 대응시킨다. 다른 식별자, 중복 환자, 해석할 수 없는 참조는 비교 불가다. 거부한 등록이 시험 키에 나타나면 기대값과의 차이로 드러난다. 새 파일 경로를 `--output`으로 주면 일치하거나 차이가 확인된 실제 관측을 저장한다.

종료 코드는 위 비교기와 같다. `different`이면 저장한 관측에서 해당 영역을 확인한다. `incomparable`의 `rustc_unavailable`은 빌드 도구 경로, `ack_route`는 응답 수신처와 송신처, `processor_timeout`은 입력 종료를 포함한 사례 전체의 제한 시간(기본 10초), `output_exists`는 결과 파일 경로를 가리킨다. `--timeout`으로 로컬 실행의 제한 시간을 조정할 수 있다.

리허설은 MSH-18이 비어 있는 ASCII 원문에서 합성 식별자 하나를 쓰는 순차 A01, 프로세스 안의 Patient 상태와 감사 전달을 다룬다. 이름은 Patient에 매핑하지 않는다. 재전송 키는 (송신 앱, 송신 시설, 원본 메시지 ID)다. 이미 승인한 키로 다른 원문을 받으면 실행을 종료하고 완결된 관측을 발행하지 않는다. TCP와 FHIR R4 서버를 쓰는 리허설 절차는 아래에 있다. [Rust 처리기](../../review/m2-equivalence/processor.rs) · [실행 수집기](../../review/m2-equivalence/rehearse.py) · [문자셋과 상관 ACK의 시험 경계](m3-mvp-hazards.ko.md#a01-문자셋-경계)

## Rust와 Salus의 실행 비교

저장소 루트에서 Python 3.9 이상, C++20 컴파일러, LLVM 16 이상을 지원하는 `clang++`와 `rustc`로 재현한다. `--engine all`은 한 시나리오를 Rust, Salus AST, MIR, 네이티브에 각각 독립된 저장소로 실행한다. `--engine ast`, `mir`, `native` 중 하나를 지정하면 해당 실행과 고정 기대값을 대조한다. 다른 위치의 Salus 컴파일러는 `--salus PATH`, 이미 빌드한 기준 실행 파일은 `--processor PATH`로 지정한다. Salus 단독 실행에는 Rust 도구 체인이 필요하지 않다.

```sh
make -C compiler/prototype
m2_dir=$(mktemp -d)
python3 -IB review/m2-equivalence/rehearse.py --engine all --case training-admission
python3 -IB review/m2-equivalence/rehearse.py --engine all --output "$m2_dir/captures"
python3 -IB review/m2-equivalence/compare.py "$m2_dir/captures/rust.json" "$m2_dir/captures/native.json"
python3 -IB -m unittest discover -s tests/m2 -p 'test_*.py'
```

터미널에서 stderr를 볼 수 있는 실행은 인자를 확인한 뒤 합성 시연의 훈련·디버깅 전용 표지를 한 줄 표시한다. stdout은 JSON 보고서 전용이다. stderr를 파이프나 파일로 받는 실행에는 표지를 쓰지 않는다. [시연 표지의 시험과 범위](m3-mvp-hazards.ko.md#a01-시연-시작-표지)

보고서의 `expected`에는 네 실행과 고정 기대값의 대조 결과가, `against_rust`에는 Rust와 각 Salus 실행 사이의 대조 결과가 들어간다. 일곱 대조가 모두 일치하면 종료 코드는 0이다. 어느 한 대조에서 차이가 나면 1이고, 한 실행이라도 관측이 불완전하면 2다. 네 실행이 같은 잘못된 ACK를 반환하면 `against_rust`의 세 항목이 일치해도 `expected`에서 차이가 검출된다. `--output`은 단일 실행에서는 새 관측 파일, 전체 비교에서는 `rust.json`, `ast.json`, `mir.json`, `native.json`을 담을 새 디렉터리 경로다. [실행기별 검증 시험](../../tests/m2/test_salus.py)

Salus는 세그먼트와 필드를 해석하고, 송신처·원본 ID로 재전송 여부를 판정하고, ACK 원문과 FHIR Patient·감사 JSON을 직접 만든다. Python 어댑터는 원문 한 건마다 같은 Salus 프로그램을 호출한다. 조회와 쓰기는 키·값으로 주고받고, 어댑터는 처리기가 마지막 ACK를 출력하고 정상 종료한 뒤 쓰기와 감사 전달을 함께 반영한다. 처리 중 실패하면 해당 ACK를 보내지 않는다. 기본 파이프 모드는 해당 프로세스의 최종 파일을 관측한다. [Salus 처리기](../../review/m2-equivalence/admission.sal) · [전송·저장 어댑터](../../review/m2-equivalence/salus_transport.py) · [분류기 위해 통제 검증](m3-mvp-hazards.ko.md#salus-a01-분류기-추적)

## TCP와 FHIR R4로 재현하기

`--fhir-base`를 지정하면 수집기가 루프백에 MLLP 수신기를 열고 실제 TCP 연결로 같은 합성 메시지를 보낸다. 수신기는 서버의 `CapabilityStatement.fhirVersion`을 확인하고 R4의 Patient 조회, 검색, 클라이언트가 정한 ID로 생성·갱신하는 `PUT`을 사용한다. 서버에는 시험 리소스가 남는다. 다른 작성자가 동시에 접근하지 않는 합성 데이터 전용 서버를 사용한다. 주소는 `http://127.0.0.1` 또는 `http://[::1]`로 시작한다. [FHIR R4 REST API](https://hl7.org/fhir/R4/http.html)

다음 명령은 Docker와 curl로 전용 HAPI FHIR 서버를 시작한다. 같은 터미널에서 재시작 실습과 서버 종료까지 이어서 실행할 수 있다. 관측 디렉터리는 서버를 종료한 뒤에도 남는다. 이미 전용 서버가 실행 중이라면 그 서버의 기본 URL을 `--fhir-base`에 지정해 두 Python 명령을 실행할 수 있다. [HAPI FHIR JPA Starter](https://github.com/hapifhir/hapi-fhir-jpaserver-starter)

```sh
make -C compiler/prototype
m2_dir=$(mktemp -d)
m2_hapi=$(docker run --rm -d -p 127.0.0.1::8080 hapiproject/hapi@sha256:0ff86aac4c7bd13a1ee226444a70263bb46ed1c28ef543c30a44f865b80ca04e)
m2_port=$(docker port "$m2_hapi" 8080/tcp | cut -d: -f2)
m2_base="http://127.0.0.1:$m2_port/fhir"
curl -fsS --retry 45 --retry-all-errors --retry-delay 2 --retry-max-time 120 --max-time 5 \
  -H 'Accept: application/fhir+json' "$m2_base/metadata" -o /dev/null
python3 -IB review/m2-equivalence/rehearse.py --engine all --fhir-base "$m2_base" \
  --timeout 30 --case training-admission --output "$m2_dir/admission"
python3 -IB review/m2-equivalence/rehearse.py --engine all --fhir-base "$m2_base" \
  --timeout 30 --case retry-and-rejection --output "$m2_dir/retries"
```

수신기는 원문·예정 ACK·Patient·감사를 SQLite에 먼저 기록한다. FHIR 저장 성공을 확인하면 재전송 영수증과 감사 기록을 한 트랜잭션에서 확정하고 `AA`를 보낸다. ACK가 유실되면 같은 원문에 저장해 둔 ACK를 다시 보낸다. FHIR 요청이 실패하면 상관 ID를 보존한 `AR`를 보낸다. 응답이 유실된 PUT은 환자 ID를 보관해 두고 재전송 때 같은 ID를 조회한다. 서버에 같은 내용이 있으면 기존 버전을 사용한다. PUT 결과가 미확정인 채 입력이 닫히면 종료 코드 2와 `not_quiescent`를 반환한다. 서버 조회나 버전 확인 실패는 `fhir_unavailable`이다.

수집기는 각 실행 전후의 Patient ID를 검색하고 모든 결과 페이지를 따라간다. 새 ID와 해당 저널에서 이전에 확정한 ID마다 `GET Patient/{id}`로 전체 리소스를 읽는다. 서버의 버전과 갱신 시각도 관측에 들어간다. 검색에는 `Cache-Control: no-cache`를 보내 방금 저장된 Patient가 검색 캐시에 가려지는 일을 막는다. 감사는 수신기가 전달한 순서대로 대조한다. TCP 모드에서 `--processor PATH`를 쓰려면 실행 파일이 `PATH --worker`로 한 건의 원문과 일련번호를 읽고 해당 건의 ACK와 저장 요청을 출력해야 한다. [HAPI 검색 캐시](https://hapifhir.io/hapi-fhir/docs/server_jpa/configuration.html) · [기준 처리기](../../review/m2-equivalence/processor.rs)

`python3 -IB tests/m2/test_network.py`는 Docker 없이 로컬 시험 서버로 저장 지연, TCP 연결 중단, HTTP 503, 저장 직후 응답 유실과 재전송을 재현한다. 기본 TCP 리허설은 임시 저널을 사용한다. 수신기 복구 시험은 아래 절차로 재현할 수 있으며 공통 입력과 별도 기대값을 적용한 정식 M2 구현 비교는 후속 검증 범위다. [TCP 수신기](../../review/m2-equivalence/tcp_transport.py) · [장애 회귀 시험](../../tests/m2/test_network.py)

## M2 로컬 확정 시작 경합

합성 TCP 리허설에서는 FHIR 내용을 확인한 뒤 `Journal.finish`의 `BEGIN IMMEDIATE`가 SQLite 쓰기 잠금 경합으로 실패하면 상관 `AR`을 반환한다. 연결에 시작 전후 모두 활성 트랜잭션이 없을 때만 이 경우로 분류한다. 준비한 의도와 원격 Patient를 보존하므로 같은 요청이 도착하거나 수신기가 다시 시작할 때 조회 후 확정을 다시 시도한다. 시작 중 경합에는 응답을 받을 요청이 없고 작업은 보류 상태로 남는다. 보류가 남은 채 결과를 수집하면 `not_quiescent`다. COMMIT 단계의 BUSY, 감사 INSERT 무결성 오류, 저널의 다른 실패와 롤백 불확실성에는 이 AR 분류를 적용하지 않는다. [SQLite 트랜잭션](https://www.sqlite.org/lang_transaction.html) · [M3 감사 실패 경계](m3-mvp-hazards.ko.md#a01-로컬-감사-쓰기-실패와-복구)

Python 3.11 이상은 이 문장의 `sqlite_errorcode`가 기본 코드 `SQLITE_BUSY`와 정확히 같아야 한다. 코드가 없거나 다른 코드면 이 AR로 처리하지 않는다. 코드 속성이 없는 Python 3.9·3.10에서는 같은 문장의 `OperationalError` 인자 하나가 정확히 `database is locked`일 때만 분류한다. 리허설의 SQLite 연결은 기본 잠금 대기 5초를 유지한다. 회귀 시험에서만 `busy_timeout=0`을 써서 읽기·쓰기 경합의 끝을 제어한다. 수집기의 전체 기한·요청별 ACK 기한이 이 대기보다 짧으면 발신자가 AR보다 먼저 시간 초과를 볼 수 있다. 250 ms 적합성 관측에는 넣지 않는다. [Python 3.11 sqlite3 오류 속성](https://docs.python.org/3.11/library/sqlite3.html#sqlite3.Error) · [Python 연결 대기](https://docs.python.org/3.9/library/sqlite3.html#sqlite3.connect) · [SQLite busy_timeout](https://www.sqlite.org/pragma.html#pragma_busy_timeout)

2026-11-24 기준판 `c4088aa`에서 시험을 먼저 추가했다. 별도 SQLite 쓰기 연결이 고정 잠금을 잡은 네 실행에서 ACK 없이 끝나 기존 동작이 새 기대에 어긋났다. 수정 뒤 같은 자극은 상관 AR, 미확정 종료 후 재시작과 바이트가 같은 AA 재전송, 원격 PUT·영수증·감사 각 한 건을 확인한다. 별도 읽기 연결 때문에 COMMIT에서 난 경합은 ACK 없는 종료 코드 7로 남는다. macOS arm64의 Python 3.9.6/SQLite 3.54.0과 Python 3.13.18/SQLite 3.54.1에서 각각 M2 71건이 통과했다. [쓰기 잠금 회귀](../../tests/m2/test_restart.py#L691) · [커밋 경합 회귀](../../tests/m2/test_restart.py#L694)

## M1 시뮬레이터 대조

| 도구 | 재현한 범위 | 별도 검증 |
|---|---|---|
| MLLP 송신기 | `rehearse.py`가 단일 입원과 재전송·거부 합성 원문을 파이프 또는 TCP로 보낸다. 루프백에서 송신 완료 뒤 상관 ACK의 검증까지 재며, 250 ms 기준과 Linux QEMU 실측은 아래에 남겼다. 네트워크 시험은 분할 프레임, 연결 종료와 재전송도 확인한다. | 실제망·부하·현장 장애 연습, A08·A40·오더 처리의 응답 판정. [루프백 리허설](#루프백-기술-리허설과-채택-기준) · [Linux 실측](#linux-x86-64-qemu-재측정) |
| 모달리티 SCU | 기존 합성 CT를 보내는 시험 SCU와 보관본 대조를 재사용한다. 지정 `kcenon/dcmtk-docker`와의 기존 루프백 기록은 양방향 C-ECHO 6건과 C-STORE 12건이다. | G3b의 외부 구현 두 가지 이상과의 상호운용, 제품의 게이트웨이 상태·장애 경계. [DCMTK 기록과 시험 범위](dicom-network.ko.md#p3b-시제품-결과) |
| FHIR 목 서버 | 로컬 HTTP Patient 저장소가 현재 자원과 성공한 쓰기의 버전별 사본을 같은 잠금에서 확정한다. 대기 중인 요청은 다른 요청의 저장을 막지 않는다. 실제 `GET Patient/{id}`와 `GET Patient/{id}/_history`로 내용과 판을 읽는다. | 모의 이력은 시험 중 실제 커밋만 기록하며 영속 서버의 복구, 전체 FHIR REST 적합성 및 M4의 영상 전이 비교는 별도다. [목 서버와 시험](../../tests/m2/test_network.py) |

Rust와 Salus MIR의 실제 A01 워커에 같은 합성 원문을 보낸 두 시험은 공용 TCP 수신기·SQLite·FHIR 클라이언트를 쓴다. 첫 시험은 Patient 판 1을 저장한 뒤 HTTP 응답만 끊는다. 두 워커 모두 상관 `AR` ACK를 반환하고, HTTP 재조회에서는 기대한 Patient와 이력 판 1이 보인다. 같은 원문을 두 번 더 보내면 동일한 상관 `AA`로 끝나고 Patient 내용·판 1과 등록 감사 1건을 확인한다.

둘째 시험은 두 워커의 A01 생성 PUT 본문과 `If-None-Match: *`를 받은 뒤 저장 전에 기다린다. 이때 Patient와 이력이 비어 있다. 다른 요청이 같은 ID에 서로 다른 내용의 판 1과 판 2를 순서대로 확정한 뒤 보류를 풀어 원래 PUT의 조건을 검사한다. 응답은 412이고 현재 판 2와 이력 2·1의 내용은 그대로다. 두 워커 모두 상관 `AR` ACK를 내며, 수신기를 닫으면 미확정으로 끝나 관측 파일을 발행하지 않는다. 클라이언트가 응답을 기다리는 동안 목 서버가 요청을 보류한다. 시험은 시계 대신 동기 신호로 이 순서를 정한다. 별도로 공용 FHIR 클라이언트에서 `If-Match: W/"1"` 갱신을 보류한다. 경쟁 갱신이 없으면 요청한 내용으로 판 2를 확정하고, 다른 내용의 판 2가 먼저 확정되면 412이며 이력에 늦은 요청의 내용은 없다. A01 워커의 갱신이나 G3b 영상 정정 결과로 해석하지 않는다. [FHIR R4 §3.1.0.5](https://hl7.org/fhir/R4/http.html#concurrency) · [RFC 9110 §13.1.2](https://www.rfc-editor.org/rfc/rfc9110.html#name-if-none-match)

저장소 루트에서 C++ 컴파일 환경과 `PATH`의 `rustc`로 실행한다. 이번 대조는 기존 DCMTK 기록을 참조했고 새 DICOM 통신은 하지 않았다.

```sh
python3 -IB tests/m2/test_network.py
```

## ACK의 단조 시계 계측

`--ack-deadline-ms N`은 같은 MLLP 송신기의 요청마다 양의 정수 밀리초 한도를 적용한다. 송신자가 프레임의 마지막 `1C 0D`까지 `write`하고 `drain`이 끝난 직후를 시작점으로 잡는다. 반환 프레임을 마지막 `1C 0D`까지 읽고, 구조·송수신처·원문 제어 ID(`MSH-10` ↔ `MSA-2`)와 사례에 기대한 응답(`AA`·`AE`·`AR`와 필요한 ERR)을 확인한 직후가 종료점이다. `time.monotonic_ns()`의 차를 구하며 한도와 같은 관측은 통과한다. 읽기가 늦게 완료된 경우도 검증 완료 시각을 다시 비교한다. 대기 종료부터 프레임 검사까지 걸린 호스트 시간은 포함된다. `drain`은 송신자 쪽 버퍼 경계다. 송신 대기는 사례 전체 한도에만 포함되고, 이미 버퍼에 있는 ACK는 곧바로 읽힐 수 있다. 이 계측은 실제 선로의 마지막 바이트 시각이나 상대의 수신 시각을 제공하지 않는다.

`--timeout`은 연결, 송신, 마지막 EOF와 프로세서 종료까지 포함한 기존 사례 전체의 한도다. 계측 한도는 그와 별도로 각 요청에서 다시 시작한다. MLLP 파이프 모드와 루프백 TCP 모두 같은 검사 경로를 쓰며 결과의 `transport`가 어느 쪽인지 나타낸다. 명령 전체의 종료 코드가 0일 때만 `ack_timing`을 보고한다. `elapsed_ns`의 엔진별 배열은 해당 사례의 요청 순서다. ACK 오류·미완료 또는 최종 기대값 불일치의 경우에는 성공 표본을 발행하지 않는다. 기존 관측 JSON에는 시간을 넣지 않으므로 비교 형식과 기대값 파일은 그대로다.

| 실측 실패 | 결과 |
|---|---|
| 응답 대기 또는 검증이 한도를 넘김 | `ack_timeout` |
| 응답 없이 상대가 EOF | `missing_ack` |
| 마지막 프레임이 잘린 EOF, 잘못된 프레임·응답 코드 또는 필요한 ERR 불일치 | `invalid_ack` |
| 송수신처 불일치 또는 원문 제어 ID 불일치 | `ack_route` 또는 `ack_correlation` |

전용 루프백 FHIR 상태에서 아래처럼 재현한다. 전체 응답은 기존 `--engine all`의 기대값 4건과 Rust 대조 3건도 충족해야 한다. [로컬 시험 FHIR와 테스트](../../tests/m2/test_network.py) · [지연·누락·정확한 한도 회귀](../../tests/m2/test_rehearsal.py)

```sh
python3 -IB review/m2-equivalence/rehearse.py --engine all --case retry-and-rejection \
  --fhir-base "$m2_base" --timeout 15 --ack-deadline-ms 250
```

### 루프백 측정 검증

`review/m2-equivalence/measure_ack.py --fail-on-error`는 중복 없는 실행기 목록을 하나 이상 요구한다. 네 실행기를 모두 지정하면 순서와 관계없이 Salus 세 실행기의 결과를 Rust와 대조한다. 성공한 시행은 실행기마다 `training-admission`에서 TCP ACK 1건, `retry-and-rejection`에서 8건을 기록해야 한다. 반올림하기 전 나노초 정숫값을 지정한 기한과 비교한다. 시간이 누락되거나 기록끼리 일치하지 않으면 해당 시행을 무효로 처리한다.

G3 Linux 작업은 현재 체크아웃의 결과에 `tests/m2/test_g3_evidence_contract.py --check-dir artifacts/g3-linux-x86-64`를 실행한다. 커밋과 두 사례의 비교 결과, 사례·반복 번호 조합 20개, 원본으로 다시 계산한 요약을 확인한다. 옵션을 생략하면 보관한 실행 기록을 검사한다.

Linux 워크플로는 빌드 실행기에서 회귀 시험을 수행하고 `processor.rs`와 `admission.sal`을 빌드한다. 두 오프라인 비교에 사용한 컴파일러와 워커를 다음 작업의 새 실행기로 전송한다. 측정 작업은 성공 여부와 관계없이 계측 전후에 커밋과 빌드 작업의 SHA-256 목록을 대조하며, 측정 직전 파일시스템의 쓰기를 동기화한다. 보관한 해시 목록으로 워커 해시, 빌드 정보, 비교 보고서가 서로 일치하는지 확인한다. 보관 자료만으로 실행 파일의 진위를 입증할 수는 없다.

`measure_ack.py`에서 `rehearse.py`로 `--processor`와 `--native-processor`를 넘긴다. 옵션을 생략한 실행기는 회차마다 빌드한다. 매회 새 모의 서버를 띄우고 실행기마다 새 저널을 사용하며 요청마다 워커 프로세스를 시작한다. 측정 호스트의 첫 실행도 포함한다. 예열이나 자동 재시도 없이 요청별 250 ms 기준을 적용한다.

2026-12-15 [단일 호스트 검사 `37a3415`](https://github.com/kcenon/salus-lang/actions/runs/49449100840)에서는 80회 중 79회가 완료됐고 ACK 328건을 집계했다. `retry-and-rejection` 9회차 Rust의 4번째 요청이 `frame_wait`에서 250.441492 ms로 기한을 넘겼다. 수신기가 `ordinal` 진입 67.797 ms 뒤 `finish`에 도달했으며 그 다음 전송 기록은 없다. 이 기록만으로 정체 원인을 확정할 수 없다. [원자료](../../review/m2-equivalence/evidence/37a3415-linux-x86-64/ack-measure.jsonl), [요약](../../review/m2-equivalence/evidence/37a3415-linux-x86-64/ack-summary.json), [호스트 자료](../../review/m2-equivalence/evidence/37a3415-linux-x86-64/)를 실패 표본으로 보존한다. 작업을 분리해 측정 호스트의 빌드 부하는 없앴으나 공유 호스트에서 지연은 다시 발생할 수 있다.

Linux 작업은 저널 파일시스템과 운영체제가 제공하는 CPU·입출력 대기 지표를 기록하고 `--trace-receiver`를 켠다. SQLite는 디스크 저장과 `synchronous=FULL`을 유지한다. 원본 JSONL의 `receiver_phases_ns`에 실행기별로 프레임 순서에 따라 단조 시각을 기록한다. 인접한 시각의 차이로 순번 저장, 워커 실행, 저널 준비, FHIR 확인, 시도 저장, HTTP PUT, 저널 확정, ACK 송신 구간을 나눌 수 있다. 재전송과 거부에서는 일부 단계를 건너뛴다. 강제 종료 시에는 앞부분만 남을 수 있다. 마지막 기록은 관찰이 끊긴 위치를 보여 주며 지연 원인까지 확정할 수는 없다. 송신 측의 250ms 기한에는 여전히 ACK 전체 검증 시간이 포함된다.

[`2b11b69`에서 실행기를 분리한 검사](https://github.com/kcenon/salus-lang/actions/runs/49461584595)는 Linux x86-64에서 80회 모두 완료됐고 ACK 360건을 검증했다. 최댓값은 8.837 ms였다. [보관한 측정 결과와 빌드 자료](../../review/m2-equivalence/evidence/2b11b69-linux-x86-64/)는 이 합성 시험에 한정한다. 별도 macOS arm64 시험에서는 워커 두 개가 첫 실행 때 기한을 넘겼다. 측정의 한계는 [점검 결과](../../review/quality/quality-d41e7d1.ko.md)에 기록했다.

이후 [실행기를 분리한 `d41e7d1` 검사](https://github.com/kcenon/salus-lang/actions/runs/49465420045)에서 AST의 첫 훈련 입원 요청이 250.426532 ms에 시간 초과됐다. [실패한 실행](../../review/m2-equivalence/evidence/d41e7d1-linux-x86-64/)에는 완료한 79회와 ACK 시간 356건을 보존했다. 이 프레임의 마지막 단계는 `mark_attempt`였다. 실행기를 분리해도 기한을 보장할 수는 없다.

계측 작업은 `measure_ack.py --journal-root DIR`로 실행할 때마다 새 전용 상태 디렉터리를 만든다. 게스트에서 별도 블록 장치에 쓰기 가능한 ext4 또는 XFS를 찾으면 우선 사용한다. 찾지 못하면 임시 작업 디렉터리가 ext4 또는 XFS 블록 장치에 있는지 확인한 뒤 사용한다. 계측용 컴파일러 빌드에서 디버그 섹션을 뺐다. 장치 식별자로는 게스트에서 보이는 구성만 확인할 수 있다.

`--trace-receiver`를 지정하면 `_locked`는 BEGIN 성공 직후, `_commit`은 COMMIT **직전**을 나타낸다. 잠금을 보유한 동안 추적 기록을 쓰는 시간도 지연에 영향을 줄 수 있다. 기한을 지정한 시험이 실패하면 수신기 재시작 전후로 검증한 ACK 시간을 진단용 `validated_ack_ns`에 따로 남긴다. 네 실행기의 전체 비교가 실패하면 `ack_timing`을 내보내지 않는다. CI가 성공하려면 요청별로 모든 단계의 시각이 순서대로 기록돼야 한다.

### ACK 기한 초과 진단

요청별 기한을 넘기면 종료 코드 2, `incomparable`, `ack_timeout`을 유지하고 `ack_timeout` 객체에 네 필드만 덧붙인다. `request_ordinal`은 사례 전체에서 1부터 세는 요청 순서다. 수신기를 재시작해도 이어서 센다. `deadline_ms`는 지정한 한도이며 `elapsed_ns`는 송신 `drain` 직후부터 해당 경계까지의 단조 시계 관측이다. 메시지·ACK 원문, 환자 식별자, 제어 ID는 이 객체에 포함하지 않는다. `--engine all`에서는 기한을 넘긴 실행기의 `expected` 항목에 객체가 들어간다. 이 오류로 전체 결과가 비교 불가이면 성공 시간 표본과 관측 파일은 발행하지 않는다.

- `frame_wait`는 완전한 프레임을 기다리던 타이머가 만료됐거나, 이벤트 루프에서 유효 프레임을 읽은 시각이 이미 한도를 넘은 경우다. 전자는 타이머가 발신자에게 보고된 시각, 후자는 완전한 프레임의 읽기 완료 시각을 기록한다.
- `post_validation`은 프레임을 한도 내에 읽었으나 구조·상관·기대 응답 검증을 마친 시각이 한도를 넘은 경우다. 한도와 같은 검증 완료는 통과한다. 두 단계에는 발신자 이벤트 루프의 스케줄 대기도 포함되며, 이 구분만으로 원격 처리나 검증 코드에 지연 원인을 귀속할 수 없다.
- 사례 전체의 `--timeout`은 `processor_timeout`으로 보고한다. 닫힌 연결과 잘못된 프레임·응답은 기존 오류 종류를 유지한다.

로컬 시험 FHIR에서 첫 ACK 뒤에 수신기를 재시작하고 두 번째 PUT을 보류한다. 두 번째 요청은 동일 원문의 재전송이므로 보류된 PUT은 세 번째 요청의 것이다. 저장소 루트에서 `rustc`가 있는 `PATH`로 아래 명령을 실행하면 합성 입력의 실패 보고가 출력된다. 1,500 ms는 의도적인 지연 재현을 위한 시험 설정이다.

```sh
python3 -IB - <<'PY'
import json
import subprocess
import sys

sys.path.insert(0, 'tests/m2')
from test_network import Fixture

fixture = Fixture()
try:
    fixture.pause_put_number = 2
    run = subprocess.run([sys.executable, '-IB', 'review/m2-equivalence/rehearse.py',
                          '--case', 'retry-and-rejection', '--fhir-base', fixture.base,
                          '--restart-after', '1', '--ack-deadline-ms', '1500'],
                         capture_output=True, text=True, timeout=90)
finally:
    fixture.close()
print(run.stdout.strip())
report = json.loads(run.stdout)
assert run.returncode == 2 and report['reason'] == 'ack_timeout'
assert report['ack_timeout']['request_ordinal'] == 3 and report['ack_timeout']['phase'] == 'frame_wait'
PY
```

출력 예시에서 `elapsed_ns`는 실행마다 달라진다.

```json
{
  "status": "incomparable",
  "reason": "ack_timeout",
  "ack_timeout": {
    "request_ordinal": 3,
    "phase": "frame_wait",
    "elapsed_ns": 1501141042,
    "deadline_ms": 1500
  }
}
```

이 재현은 진단 형식과 요청 순서를 확인하는 제어된 실패다. 기존 Linux x86-64 QEMU 관측을 재실행하거나 이전 실패를 재분류하지 않았다. [단조 시계 경계 시험](../../tests/m2/test_rehearsal.py) · [TCP 재시작과 발행 금지 시험](../../tests/m2/test_network.py)

### 루프백 기술 리허설과 채택 기준

`38f8a1d`를 기준으로 계측 변경을 적용한 macOS 27.2.1 arm64 호스트에서 실행했다. Python 3.9.6, Rust 1.90.0, Apple Clang 21.0.0과 일반 Salus 빌드를 사용했다. 고정 사례 `training-admission`과 `retry-and-rejection`을 각각 10회 순차 실행했다. 사례마다 시험 FHIR를 새로 띄우고 엔진마다 새 임시 저널을 썼다. 한 번의 호출에서 Rust·AST·MIR·네이티브가 각각 1건 또는 8건을 처리했다. 전체 360건의 ACK가 250 ms 안에 검증됐으며 20번 모두 고정 기대값과 Rust 대조를 통과했다. [원시 단조 시계 표본](../../review/m2-equivalence/evidence/g0-ack-250ms.json) · SHA-256 `cd07184a2721da5c002c6583a75cfee5d37b2f53c9784e71ed08a662a93b7f76`

| 실행기 | ACK 수 | 최솟값 ms | 중앙값 ms | 최댓값 ms |
|---|---:|---:|---:|---:|
| Rust | 90 | 3.973 | 5.900 | 102.273 |
| Salus AST | 90 | 5.083 | 6.690 | 14.304 |
| Salus MIR | 90 | 4.919 | 5.663 | 13.996 |
| Salus 네이티브 | 90 | 4.036 | 5.987 | 144.588 |

2026-11-24 사용자 결정으로 **루프백 MLLP 시뮬레이터에서 요청마다 250 ms 이하**를 채택했다. 위 계측과 같은 송신 `drain` 직후부터 완전한 ACK의 상관·성공 또는 거부 응답 검증까지의 단조 시계 간격을 적용한다. 이 리허설에서 가장 늦은 응답 검증은 144.588 ms였다. Linux x86-64 QEMU의 재측정은 아래에 기록했다. 실제 서버·네트워크·동시 부하 및 재시작·장애의 지연은 이 실측의 범위 밖이다. 제품 응답시간의 기준과 G3 판정은 남아 있다.

저장소 루트에서 `rustc`가 있는 `PATH`로 같은 반복을 재현한다. 출력 배열의 각 원소는 한 사례 보고서의 `ack_timing`에 반복 번호와 사례 이름을 붙인 값이다.

```sh
make -C compiler/prototype
python3 -IB - <<'PY'
import json
import subprocess
import sys

sys.path.insert(0, 'tests/m2')
from test_network import Fixture

rows = []
for repetition in range(1, 11):
    for case in ('training-admission', 'retry-and-rejection'):
        fixture = Fixture()
        try:
            command = [sys.executable, '-IB', 'review/m2-equivalence/rehearse.py',
                       '--engine', 'all', '--case', case, '--fhir-base', fixture.base,
                       '--timeout', '15', '--ack-deadline-ms', '250']
            run = subprocess.run(command, capture_output=True, check=True, timeout=75)
            report = json.loads(run.stdout)
            assert report['status'] == 'equivalent'
            rows.append({'repeat': repetition, 'case': case, **report['ack_timing']})
        finally:
            fixture.close()
print(json.dumps(rows, indent=2))
PY
```

### Linux x86-64 QEMU 재측정

2026-11-24에 `bce65f1166a91f1d33692e1d0e9dc553b24d6074`의 Git 아카이브를 Ubuntu 24.04.5 LTS `linux/amd64` 컨테이너에 풀어 실행했다. 아카이브의 463개 추적 파일을 컨테이너와 대조했다. macOS 27.2.1 arm64의 Apple Virtualization 기반 Colima 0.10.3 VM은 Linux `6.8.0-117-generic` aarch64, 4 vCPU·4 GiB 메모리였다. 컨테이너의 x86-64 ELF는 QEMU 7.0.0 사용자 모드로 실행했다. Rosetta는 꺼져 있었다. Salus는 GCC 13.3.0 `-O1`과 `-j2`, 일반 런타임은 기본 `-O2`로 빌드했다. 네이티브 링크에 Clang 18.1.3을 사용했고 나머지 도구는 Rust 1.75.0, Python 3.12.3, GNU Make 4.3이었다. [도구·입력 해시와 ELF 확인](../../review/m2-equivalence/evidence/bce65f1-linux-x86-64/environment.txt)

첫 빌드에서 `repl.cpp` 컴파일 명령이 상태 139를 내고 Make가 상태 2로 끝났다. 실패 대상의 생성물을 정리한 뒤 같은 설정으로 재실행하자 빌드가 성공했다. 이 준비 실패는 ACK 시도에 포함하지 않았다.

macOS 리허설과 같은 `training-admission` 1요청과 `retry-and-rejection` 8요청을 그 순서로 각각 10회 실행했다. 호출마다 새 루프백 FHIR 시험 서버와 새 임시 저널을 사용했다. `--engine all --timeout 15 --ack-deadline-ms 250`으로 Rust·AST·MIR·네이티브를 차례대로 실행하고, 채택한 요청별 **250 ms 이하**를 적용했다. 시도 20건의 종료 상태와 원래 비교 보고서를 보관한다. [측정 수집기](../../review/m2-equivalence/evidence/bce65f1-linux-x86-64/measure-loopback.py) · [시도별 원자료](../../review/m2-equivalence/evidence/bce65f1-linux-x86-64/measure.jsonl) · SHA-256 `a777af210c2ad1a3de494dfeff447781d840206d4f38e4d7b18d18219c3658da`

**19/20회 완료**, ACK 표본 **328건**이 모두 250 ms 이하였다. `training-admission`은 10/10, `retry-and-rejection`은 9/10이다. 5회차의 `retry-and-rejection`은 Rust의 `build_failed`로 전체 종료 상태 2였다. 해당 호출의 Salus 세 엔진은 고정 기대값과 일치했지만, 수집기는 전체 비교 불가 시 시간 표본을 발행하지 않는다. 이 호출을 교체하거나 추정 시간으로 채우지 않았다. 고정 20회에는 `ack_timeout` 보고가 없었다. `build_failed`는 빌드 단계의 보고이며 세부 컴파일 실패 원인은 이 보고에 없다.

| 실행기 | ACK 표본 수 | 최솟값 ms | 중앙값 ms | 최댓값 ms |
|---|---:|---:|---:|---:|
| Rust | 82 | 24.927 | 27.711 | 81.920 |
| Salus AST | 82 | 57.320 | 61.053 | 99.087 |
| Salus MIR | 82 | 54.313 | 58.609 | 139.359 |
| Salus 네이티브 | 82 | 26.428 | 28.977 | 73.189 |

완료한 호출 중 가장 긴 ACK 간격은 8회차 단일 입원의 MIR에서 139.359 ms였다.

**별도 독립 확인** · 고정 20회 이후 같은 컨테이너에서 두 사례를 각각 한 번씩 실행했다. `training-admission`은 네 실행기 모두 일치했다. `retry-and-rejection`은 Rust·AST·MIR이 고정 기대값과 일치했고, 네이티브가 `ack_timeout`으로 전체 종료 상태 2였다. 이 결과는 검토 콘솔의 요약이며 원자료 20회에 합산하지 않았다. 이 대조는 해당 환경에서 250 ms를 일관되게 충족했다고 판정할 수 없음을 보여준다.

`ack_timeout`은 송신 `drain` 뒤 ACK 프레임 전체를 기다리거나 검증 완료 시 한도를 확인하는 경로에서 난다. 당시 실패 보고에는 어느 요청이었는지, ACK 읽기 대기와 검증 완료 검사 중 어느 쪽에서 발생했는지, 초과 시간이나 내부 단계별 소요가 없었다. 후속 [기한 초과 진단](#ack-기한-초과-진단)은 새 실행에서 그 경계와 요청 순서를 기록한다. 이번 기록은 에뮬레이션과 시험 FHIR의 루프백 결과다. 제품의 응답시간 기준과 G0 착수 판정은 별도로 남아 있다.

동일 환경을 준비한 `/work`에서 일반 빌드를 마친 뒤 수집기를 실행한다. 수집기는 원본 명령의 종료 상태가 실패여도 결과 한 줄을 보존한다. 행별 `exit_code`와 `report`로 성공·실패를 판독한다.

```sh
make -C compiler/prototype -j2 CXX=g++ CXXFLAGS=-O1
python3 -IB /tmp/measure-loopback.py --repeats 10 > measure.jsonl
```

### 2026-12-10 Linux x86-64 CI 재측정 (이슈 #12, #21)

GitHub Actions `ubuntu-latest` Linux x86-64 러너(`.github/workflows/linux-x86-64-g3.yml`, run `48524009900`, `x86_64`, Linux `7.0.0-1020-azure`, `16365620 KiB` RAM, `Ubuntu clang version 21.1.8`, `rustc 1.100.1`, `Python 3.14.4`)에서 요청별 계측이 켜진 `review/m2-equivalence/measure_ack.py --repeats 10 --ack-deadline-ms 250`으로 두 시나리오와 4개 실행기(`rust`, `ast`, `mir`, `native`)를 반복 측정했다.

| 시나리오 | 실행기 | 시도 수 | 완료 수 | ACK 초과(>250 ms) | 빌드 실패 | 중단 | ACK 건수 | p95 (ms) | 최대 (ms) |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `training-admission` | Rust | 10 | 10 | 0 | 0 | 0 | 10 | 9.822 | 9.822 |
| `training-admission` | Salus AST | 10 | 10 | 0 | 0 | 0 | 10 | 10.041 | 10.041 |
| `training-admission` | Salus MIR | 10 | 10 | 0 | 0 | 0 | 10 | 9.753 | 9.753 |
| `training-admission` | Salus 네이티브 | 10 | 10 | 0 | 0 | 0 | 10 | 7.645 | 7.645 |
| `retry-and-rejection` | Rust | 10 | 10 | 0 | 0 | 0 | 80 | 8.291 | 8.684 |
| `retry-and-rejection` | Salus AST | 10 | 10 | 0 | 0 | 0 | 80 | 9.242 | 9.608 |
| `retry-and-rejection` | Salus MIR | 10 | 10 | 0 | 0 | 0 | 80 | 9.060 | 9.252 |
| `retry-and-rejection` | Salus 네이티브 | 10 | 10 | 0 | 0 | 0 | 80 | 6.615 | 6.791 |

- **합계**: 시도 80건, 완료 80건, ACK 250 ms 초과 `0`건, 빌드 실패 `0`건, 중단 `0`건, 수집된 ACK 총 `360`건.
- **최초 원인 확인 여부**: 정식 Linux x86-64 10회 반복(총 360건 ACK)에서는 `ack_timeout`이 재현되지 않았으며, 최초 `bce65f1` QEMU 단발 초과의 원인은 당시 단계 기록 부재로 확인되지 않았음을 명시한다.
- **Rust vs Salus 대조 (`#21`)**: `training-admission`·`retry-and-rejection` 모두 독립 기대값 및 Rust 참조 대비 AST·MIR·네이티브 `equivalent`(차이 `0`건), `tests/m2/`(4개 종료 지점 재시작 회귀 `test_restart.py` 포함) 전수 통과.
- **원자료**: [env.txt](../../review/m2-equivalence/evidence/4b3ec05-linux-x86-64/env.txt) · [ack-summary.json](../../review/m2-equivalence/evidence/4b3ec05-linux-x86-64/ack-summary.json) · [ack-measure.jsonl](../../review/m2-equivalence/evidence/4b3ec05-linux-x86-64/ack-measure.jsonl) · [a01-training-admission.json](../../review/m2-equivalence/evidence/4b3ec05-linux-x86-64/a01-training-admission.json) · [a01-retry-and-rejection.json](../../review/m2-equivalence/evidence/4b3ec05-linux-x86-64/a01-retry-and-rejection.json) · 계약 시험: `python3 -IB tests/m2/test_g3_evidence_contract.py -v`.

## 수신기 재시작과 재전송

위에서 시작한 합성 데이터 전용 HAPI 서버에 재전송·거부 시나리오를 두 번 실행한다. `--restart-after 1`은 첫 ACK를 받은 직후 TCP 연결을 열어 둔 상태로 수신기에 `SIGKILL`을 보내고, 새 프로세스에서 두 번째 메시지부터 이어 간다. 지정할 수 있는 번호는 1부터 시나리오 메시지 수까지다. 마지막 ACK 뒤에서 종료하면 새 수신기가 입력 없이 최종 상태를 수집한다.

```sh
m2_state="$m2_dir/state"
python3 -IB review/m2-equivalence/rehearse.py --engine all --fhir-base "$m2_base" \
  --state-dir "$m2_state" --restart-after 1 --timeout 40 --output "$m2_dir/first-run"
python3 -IB review/m2-equivalence/rehearse.py --engine all --fhir-base "$m2_base" \
  --state-dir "$m2_state" --restart-after 8 --timeout 40 --output "$m2_dir/replayed"
python3 -IB review/m2-equivalence/compare.py "$m2_dir/first-run/rust.json" "$m2_dir/replayed/rust.json"
```

두 번째 실행은 같은 원문 8건을 처음부터 보낸다. 앞서 수락한 네 요청의 ACK(중복 재전송 포함), Patient 3건과 등록 감사 3건은 두 관측에서 각각 일치한다. 각 실행기는 `$m2_state/<시나리오>/<실행기>.sqlite3`를 사용한다. `--state-dir`를 생략하면 한 명령 안에서만 저널이 유지된다. 저널은 원문과 ACK를 그대로 보관하므로 합성 입력으로 재현한다. 새 상태 디렉터리는 별도 실험을 시작한다. 이미 예약한 송신처·제어 ID로 다른 원문이 들어오면 그 TCP 연결을 닫고 원래 요청을 유지한다.

수신기는 시작할 때 FHIR 서버를 확인하고 저장해 둔 미완료 요청을 순서대로 처리한 뒤 TCP 연결을 받는다. 첫 PUT 직전에 시도한 리소스 ID를 디스크에 기록한다. 재시작 때 그 ID의 Patient가 요청 내용과 일치하면 기존 버전을 사용한다. 영수증·감사·Patient 소유 기록·미완료 요청 제거는 한 SQLite 트랜잭션에서 확정한다. FHIR 장애가 계속되면 미완료 요청이 다음 재시작까지 남는다. [저널 구현](../../review/m2-equivalence/a01_journal.py) · [SQLite의 원자적 커밋](https://www.sqlite.org/atomiccommit.html)

| 강제 종료 지점 | 재시작 후 확인하는 결과 |
|---|---|
| 요청 기록 후 첫 FHIR 조회 도중 | 송신자가 재전송하기 전에 원래 ID로 Patient를 한 번 저장한다. |
| FHIR 저장 후 HTTP 응답 전 | 서버를 다시 읽고 기존 버전으로 영수증과 감사를 확정한다. |
| 영수증과 감사의 SQLite COMMIT 실행 직전 | 원자적으로 미완료 상태를 복구하고 감사 한 건을 확정한다. |
| 로컬 COMMIT 후 TCP ACK 전 | 같은 원문에 이미 확정한 ACK를 바이트 단위로 재전송한다. |

`python3 -IB tests/m2/test_restart.py`는 로컬 시험 서버로 이 네 지점을 재현한다. 같은 검사에서 실제 HAPI의 `Patient/{id}/_history`까지 읽으려면 아래 명령을 사용한다. 공개 종료 코드 2에서 `journal_in_use`는 같은 저널을 사용하는 수신기가 실행 중임을, `journal_mismatch`는 서버 주소나 실행기 등 저널에 연결된 조건이 달라졌음을 뜻한다. `journal_invalid`는 저널을 읽거나 확정할 수 없는 경우이고 `fhir_state_mismatch`는 이전에 관측한 Patient가 서버에서 사라진 경우다. [재시작 회귀 시험](../../tests/m2/test_restart.py)

```sh
python3 -IB tests/m2/test_restart.py --fhir-base "$m2_base"
docker stop "$m2_hapi"
```

시험은 같은 FHIR 데이터베이스와 로컬 저널을 유지한 상태에서 수신기 프로세스를 재시작한다. 호스트 전원 차단, 디스크 손실 및 FHIR 데이터베이스 자체의 재해 복구는 별도 검증 대상이다.

## 관측 파일

| 최상위 필드 | 수집하는 값 |
|---|---|
| `format`, `scenario` | 형식은 `m2-a01-v1`이다. 같은 시나리오 이름을 사용한다. |
| `inputs` | 같은 순서로 주입한 원문 메시지 문자열 배열. 한 건 이상이어야 하고 각 메시지는 비어 있을 수 없다. 구분자와 세그먼트 끝 문자도 비교한다. |
| `boundary` | `input_closed`가 참이고 `in_flight`와 `pending`의 `work`·`fhir`·`audit`가 모두 정수 0일 때 수집한다. |
| `acks` | 송신 순서의 ACK 배열. 각 항목은 관측한 필드명과 값을 담는다. 이 초안의 original ACK에는 `MSH-7`, `MSH-10`, `MSA-1`(`AA`·`AE`·`AR`), `MSA-2`가 있어야 한다. |
| `patients` | 시험에서 미리 정한 환자 키를 실제 Patient 리소스에 대응시킨 객체. 두 수집기는 같은 시험 키를 쓰고, 한 실행 안에서는 리소스 ID가 서로 달라야 한다. |
| `audit` | 전달 순서의 감사 배열. 각 항목은 `record_id`, `recorded_at`, `body`(객체)로 구성한다. 본문에 사건 종류, 대상, 결과를 담을 수 있다. |

파일은 UTF-8 JSON이다. 중복 JSON 키, 유한하지 않은 수, 처리기가 정확히 읽을 수 없는 숫자 표현은 비교 불가다. 위 최상위 필드와 정지 조건·감사 항목의 필드는 고정한다. ACK의 추가 필드, Patient 본문, 감사 본문의 추가 값은 비교 대상이다. 객체 키 순서는 무관하며 배열 순서, 값의 유무, 문자열, 불리언, 수치 값은 보존한다. 수집기는 생성 시각을 이 관측 형식의 UTC 문자열(`YYYY-MM-DDTHH:MM:SS[.소수초]Z`, 소수 1~6자리)로 기록한다. `inputs`에 담는 원문은 그대로 보존한다.

## 정규화 규칙

1. **ACK**의 생성 시각 `MSH-7`은 형식을 확인하고 시각 차이를 허용한다. 출력 메시지 ID `MSH-10`은 처음 등장한 순서로 대응시켜 같은 ID를 재사용한 패턴을 보존한다. `MSA-1`의 응답 코드와 `MSA-2`가 돌려준 원본 메시지 ID는 그대로 비교한다.
2. **Patient**의 최상위 `id`는 시험 환자 키에 대응시킨다. 생성 필드 `meta.versionId`와 `meta.lastUpdated`는 존재 여부를 보존하고 값의 차이만 허용한다. `meta.security`, `meta.profile`, `meta.tag`와 업무상의 날짜·식별자는 그대로 비교한다. [FHIR R4 리소스 메타데이터](https://hl7.org/fhir/R4/resource.html#Meta)
3. Patient와 감사 본문의 `reference` 필드에 있는 로컬 `Patient/<id>`는 그 실행의 시험 환자 키로 해석한다. 등록되지 않은 ID나 로컬 버전 참조는 비교 불가다. 다른 종류의 참조와 일반 문자열은 그대로 비교한다.
4. **감사**는 한 실행 안에서 같은 `record_id`로 재전달된 동일 기록을 한 번만 센다. 같은 ID의 시각이나 본문이 달라지면 비교 불가다. 서로 다른 기록의 개수와 첫 전달 순서를 보존하고, 두 실행 사이에서 생성된 기록 ID와 시각의 값 차이를 허용한다.

이 초안은 순차 A01 입력과 최종 정지 상태를 다룬다. A08·A40, 영상 게이트웨이의 착수·요청·결과 경계에서 사건을 주입하는 규칙은 해당 시나리오의 사전 등록에서 확장한다. [두 관측 파일](../../review/m2-equivalence/examples/) · [독립 명령줄 시험](../../tests/m2/test_equivalence.py)

## 2026-11-18 기술 리허설

macOS에서 독립 명령줄 시험 17개가 통과했다. 두 실행이 같은 리소스 ID를 서로 다른 환자에게 배정한 사례에서도 감사 기록이 가리키는 실제 시험 환자를 대조했다. 예제의 ACK만 바꾼 경우에는 종료 코드 1과 `acks`, 미전달 감사 한 건이 남은 경우에는 종료 코드 2와 `not_quiescent`를 확인했다. 당시에는 합성 파일을 사용했다. 실제 M2·Salus 출력 대조와 현재 G0의 검토 절차는 위에 기록했다.

구현과 수정에 사용한 Claude Opus(`claude-opus-5-5`) 실행 2회의 기록은 입력 70,022토큰(일반 14, 캐시 쓰기 29,229, 캐시 읽기 40,779), 출력 19,557토큰이었다. Opus 실행 시간은 합계 2분 53초, 첫 실행 시작부터 검증을 거쳐 수정 실행이 끝날 때까지는 약 6분 41초였다.

## 2026-11-19 실제 처리기 리허설

macOS arm64(Rust 1.88, Python 3.9)와 Ubuntu 24.04 x86-64(Rosetta, Rust 1.75, Python 3.12)에서 관측 파일 비교 시험 17개와 실제 프로세스 시험 12개가 각각 통과했다. 두 환경에서 저장한 관측도 시나리오별로 서로 일치했다. 재전송과 두 송신처 구분, 거부 뒤의 빈 저장소, 잘못된 원본 ID와 감사 참조, 미완성 프레임, ACK 전후 시간 초과를 공개 명령으로 확인했다. [실제 처리기 회귀 시험](../../tests/m2/test_rehearsal.py)

Rust 처리기 초안을 작성한 Claude Opus(`claude-opus-5-5`) 1회의 경과 시간은 1분 46초였다. 입력은 22,868토큰(일반 6, 캐시 쓰기 13,056, 캐시 읽기 9,806), 출력은 11,512토큰이었다. 통합 과정에서 첫 프레임으로 MSH 필드 위치 오류를 재현하고 수정했다. 수집기 작성과 검증 시간은 별도로 집계하지 않았다.

## 2026-11-19 Salus 처리기 차등 리허설

macOS arm64와 Ubuntu 24.04 x86-64(Rosetta)에서 M2 회귀 시험 36개가 각각 통과했다. 단일 입원 1건과 재전송·거부 8건을 Rust 및 세 Salus 실행기에 각각 보냈다. 시나리오마다 고정 기대값 대조 4개와 Rust 기준 대조 3개가 일치했다. 실행기별로 두 운영체제에서 수집한 관측 파일 8쌍도 같은 규칙으로 대조했다. PID 세그먼트 전체 누락에서 초안의 `AR`를 재현해 `AE` 및 ERR 코드 101로 수정했고, 기대 파일에 없는 식별자도 원문으로부터 등록되는지 검증했다. [Salus 처리기와 회귀 시험](../../tests/m2/test_salus.py)

네 실행이 모두 같은 잘못된 원본 메시지 ID를 반환하도록 한 시험에서는 세 쌍의 실행 결과가 일치하고 네 기대값 대조가 모두 `acks`에서 실패했다. 표준 입력에서는 CR·LF와 마지막 개행의 유무를 보존했고, 잘못된 UTF-8은 읽기 위치에서 멈춘 뒤 이미 만든 자원을 해제했다. 네이티브 할당 수는 정상 종료와 패닉을 각각 20회 반복해 확인했다. [입력과 네이티브 수명 시험](../../tests/g2/test_engines.py)

독립된 작업 디렉터리에서 Claude Opus(`claude-opus-5-5`)로 컴파일러 전단·MIR, LLVM·네이티브 런타임, Salus 처리기 초안을 각각 작성했다. 세 호출의 첫 시작부터 마지막 종료까지 2분 22초, 개별 실행 시간 합계는 6분 48초였다. 기록된 입력 1,024,874토큰은 일반 42, 캐시 쓰기 163,597, 캐시 읽기 861,235이며 출력은 37,814토큰이다. 이 수치는 세 Opus 호출에서 측정했다.

## 2026-11-19 TCP와 HAPI FHIR 기술 리허설

HAPI FHIR JPA Starter 8.12.0(이미지 `v8.12.0-2`, FHIR 4.0.1)을 전용 로컬 서버로 실행했다. macOS arm64와 Ubuntu 24.04 x86-64(Rosetta)에서 두 시나리오를 Rust와 세 Salus 실행기에 주입했다. 환경·시나리오별로 고정 기대값 대조 4개와 Rust 기준 대조 3개가 모두 일치했다. 수집한 관측을 운영체제 간에도 8쌍 대조했다. 첫 시험에서는 HAPI가 저장 직전 검색을 재사용해 감사의 Patient 참조가 풀리지 않았다. 검색 캐시를 갱신한 뒤 각 ID를 다시 읽어 단일 입원에서 1건, 재전송·거부에서 3건을 확인했다.

Rust와 네이티브 Salus 앞에서는 로컬 HTTP 중계기로 503, HAPI 저장 직후 HTTP 응답 유실, HAPI 응답을 지연하는 동안의 TCP 송신자 연결 종료를 각각 재현했다. 재전송 후 여섯 경우 모두 HAPI의 `Patient/{id}/_history`에 버전 1개, 수신기에 등록 감사 1건이 있었다. 별도 회귀 시험에서 최종 GET의 `active`만 바꾸면 네 실행끼리는 일치해도 고정 기대값 대조 네 개가 모두 `patients` 차이를 보고한다. [재현 절차](#tcp와-fhir-r4로-재현하기)

Claude Opus(`claude-opus-5-5`)에 Rust 처리기의 단건 실행과 FHIR HTTP 클라이언트 초안을 각각 맡겼다. 두 호출은 각각 1분 55초와 1분 45초가 걸렸다. 실측 입력은 69,155토큰(일반 12, 캐시 쓰기 42,090, 캐시 읽기 27,053), 출력은 24,289토큰이다. 이 수치는 두 단위 작업의 호출 기록에 한정된다.

## 2026-11-19 수신기 재시작 검증

macOS arm64와 Ubuntu 24.04 x86-64(Rosetta)에서 HAPI FHIR 8.12.0(R4 4.0.1)을 사용했다. Rust와 Salus AST·MIR·네이티브마다 첫 FHIR 조회 도중, FHIR 저장 후 응답 전, SQLite COMMIT 실행 직전, 로컬 COMMIT 후 ACK 전의 네 지점에서 수신기 프로세스를 강제 종료했다. 운영체제당 16번의 종료에서 재시작 뒤 송신자의 추가 입력 없이 Patient와 감사를 확인했다. 같은 원문을 다시 보내면 예정된 ACK가 바이트 단위로 일치했고 HAPI의 Patient 버전 이력과 감사 기록은 각각 한 건이었다. [강제 종료 시험과 실행 명령](#수신기-재시작과-재전송)

공개 명령으로 단일 입원과 재전송·거부 시나리오를 각각 같은 저널로 두 번 실행해 운영체제 간 관측 파일 16쌍을 대조했다. 두 번째 실행에서 수락 영수증과 감사가 재사용됐고 Patient 버전도 유지됐다. 별도 시험에서는 감사 쓰기를 실패시켜 영수증까지 롤백되는지, 응답이 유실된 뒤 다른 내용의 Patient를 발견하면 덮어쓰기를 막는지, 기존 영수증을 가리키는 Patient가 사라지면 TCP 수신을 시작하기 전에 감지하는지를 확인했다. [재시작 회귀 시험](../../tests/m2/test_restart.py)

Claude Opus(`claude-opus-5-5`)에 SQLite 저널과 프로세스 강제 종료 시험의 초안을 각각 맡겼다. 두 호출은 2분 39초와 4분 2초가 걸렸다. 해당 호출의 실측 입력은 116,673토큰(일반 14, 캐시 쓰기 58,561, 캐시 읽기 58,098), 출력은 41,586토큰이다.

## 후속 세션에서 결과 읽기

일상 회귀는 `python3 -IB tools/verify.py --full --json`의 `m2-live`, `m2-salus`, `m2-network`, `m2-restart` 단계로 확인한다. HAPI FHIR 실서버에서 관측을 새로 만들 때는 위 절의 `--fhir-base`와 서버 버전을 기록한다. 공개 입력 8건, ACK·Patient·감사의 고정 기대값과 재시작 위치는 당시 리허설 조건을 유지한다. [전체 회귀와 종료 코드](../usage.ko.md#한-번에-검증하기)
