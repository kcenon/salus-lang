# M3 MVP 위해와 시험 연결

> **언어**: [English](m3-mvp-hazards.md) | **한국어**

2026-11-24 기준판 `94def5a`의 합성 A01 시제품을 §8.3.2의 MVP 위해 여섯 가지와 대조했다. 위해·통제 ID는 이 검토안의 추적 후보이며, 기존 주장 대장이나 P0 위해 ID의 상태를 변경하지 않는다. 경로는 Rust와 Salus의 업무 처리기, 그리고 공유 TCP·SQLite·FHIR 경계를 구분한다. 현재 시험 함수명은 재현 가능한 참조다. 제품용 `#[verifies]` 등록과 정식 인수 결과는 아래에 따로 기록한다. [트랙 M3](../08-roadmap.ko.md#832-트랙-m의-단계) · [P0 위해 분석](../../spec/p0-hazards.md)

| 위해와 통제 후보 | 실제 구현 위치 | 현재 시험과 기대 관측 | 정식 인수에 남은 검증 |
|---|---|---|---|
| `HZ-M3-A01-01` 오환자 병합. 같은 값의 식별자를 다른 발급처나 환자에게서 가져와 한 Patient에 붙일 수 있다. `RC-M3-A01-01`은 허용 신원 경계에 한해 등록하고 애매한 식별·기존 자원 충돌에 성공을 반환하지 않는다. | Rust `validate`·Salus `classify`는 합성 `SYNTH^MR`의 단일 PID-3만 쓰며 `register`는 확인한 값으로 ID를 구한다. 공유 `Patients.put_patient`는 미소유 Patient나 확인되지 않은 다른 본문을 덮어쓰지 않는다. [Rust](../../review/m2-equivalence/processor.rs#L74) · [Salus](../../review/m2-equivalence/admission.sal#L73) · [FHIR 경계](../../review/m2-equivalence/fhir_http.py#L243) | `test_rejections_alone_publish_empty_final_sinks`: Rust에서 다른 발급처·복수 식별·PID 중복의 AR 및 빈 저장소. `test_unregistered_messages_match_missing_pid_bad_structure_and_namespace`: Salus 세 실행기에서 잘못된 발급처를 거부하며, 수락한 합성 식별자만 Patient·감사로 남는다. `test_late_admission_cannot_overwrite_competing_patient`: Rust와 MIR의 공유 TCP 경로에서 상관 AR, 경쟁 판 2 및 이력 2·1의 정확한 본문을 확인한다. [Rust 시험](../../tests/m2/test_rehearsal.py#L119) · [Salus 시험](../../tests/m2/test_salus.py#L81) · [FHIR 경쟁 시험](../../tests/m2/test_network.py#L372) | 합성 단일 발급처 경계는 아래에서 대조했다. 실제 다중 발급처·식별 충돌의 허용/거부 근거와 결과를 고정한다. A40의 생존·폐기 식별자 방향과 실제 FHIR 병합 효과는 P3b 전 M2 확장에 둔다. |
| `HZ-M3-A01-02` 중복 등록. 응답이 유실되거나 입원을 다시 보내면 Patient·감사가 중복될 수 있다. `RC-M3-A01-02`는 (송신 앱, 시설, 원문 제어 ID)의 기존 영수증을 재사용하고, 같은 키의 다른 원문을 거부하며, 새 입원 건에서도 이미 연결된 Patient를 사용한다. | Rust `handle`와 Salus `main`의 재전송 키·원문 일치, 양쪽 `register`의 환자 키. 공유 `Journal.stage`·`finish`는 외부 쓰기 의도와 수락 영수증을 관리한다. [Rust](../../review/m2-equivalence/processor.rs#L153) · [Salus](../../review/m2-equivalence/admission.sal#L124) · [저널](../../review/m2-equivalence/a01_journal.py#L276) | 등록 `retry-and-rejection`은 네 실행에서 고정 ACK·Patient·감사를 비교한다. `test_distinct_registration_for_same_identifier_reuses_actual_patient` 및 `test_new_admissions_share_patient_and_conflicting_replay_aborts`는 제어 ID가 다른 합성 입원 두 건에서 Patient 1개 및 서로 다른 감사 2건을 확인한다. 완전히 같은 재전송은 같은 ACK이며 감사가 추가되지 않는다. [실제 등록 비교](../../tests/m2/test_salus.py#L63) · [Rust 재입원](../../tests/m2/test_rehearsal.py#L132) · [Salus 재입원](../../tests/m2/test_salus.py#L114) | 실제 배포의 수신자·발급처 범위, 배포·저장 주기와 상태가 바뀐 뒤에도 의도한 환자/사건 키와 개수가 유지되는지 인수 시험에서 확인한다. |
| `HZ-M3-A01-03` 문자셋 손상. 선언과 다른 바이트나 잘린 글자를 대체 문자로 처리하면 이름·식별이 잘못될 수 있다. `RC-M3-A01-03`은 인터페이스의 문자셋과 프로파일을 고정하고 디코딩 실패의 저장을 막는다. | Rust `handle`의 엄격한 `from_utf8`, 공유 Salus 프레임 `wire_message`의 엄격한 UTF-8 디코딩. 현재 A01 프로파일은 MSH-13 이후에 비어 있지 않은 값(MSH-18 포함)을 받지 않으며 본문도 ASCII로 제한한다. Patient 생성은 합성 PID-3에서만 이루어지고 PID-5는 저장하지 않는다. [Rust](../../review/m2-equivalence/processor.rs#L153) · [프레임](../../review/m2-equivalence/salus_transport.py#L19) · [Salus 프로파일](../../review/m2-equivalence/admission.sal#L73) | `test_incomplete_framing_and_uncorrelatable_requests` 및 `test_unfinished_handler_and_bad_wire_do_not_publish_effects`는 실제 Rust·Salus MIR 전송 경로의 잘못된 UTF-8에서 완결 저장 파일이 없음을 확인한다. 새 작업에서 MSH-18 없는 비ASCII 이름·식별자와 명시 선언, 원시 바이트 오류를 네 실제 워커로 대조했다. [A01 문자셋 경계](#a01-문자셋-경계) · [Rust 시험](../../tests/m2/test_rehearsal.py#L149) · [Salus 시험](../../tests/m2/test_salus.py#L181) · [M1 한글·한자 바이트](../../review/m1-hl7/README.ko.md#합성-원시-hl7-말뭉치) | MSH-18 및 인터페이스 기본 문자셋의 결정, 선언된 UTF-8·허용 한글 인코딩과 손상·절단 입력의 ACK 및 이름/식별 보존을 실제 수신·변환에서 대조한다. [HL7 입력 정책](../05-network-hl7.md#52-hl7-v2) · [CL-50](../../spec/claims.md) |
| `HZ-M3-A01-04` ACK 유실. 수신자가 저장했는데 발신자가 승인을 받지 못하거나, 저장 전에 승인해 입원 정보를 잃을 수 있다. `RC-M3-A01-04`는 외부 보존 확인과 로컬 상태 확정 뒤에 AA를 내고 같은 원문에는 같은 ACK를 재사용한다. | 공유 `NetworkStores.deliver`는 FHIR가 돌려준 표현 또는 필요한 재조회로 기대 Patient 내용을 확인한 뒤 영수증을 확정한다. `serve`는 반환된 ACK를 소켓에 보낸다. [공유 수신기](../../review/m2-equivalence/tcp_transport.py#L80) · [FHIR 읽기와 재시도](../../review/m2-equivalence/fhir_http.py#L243) | `test_ack_waits_for_put_and_reconnect_replays_after_lost_tcp_ack`: Rust 워커와 공유 수신기에 저장 전 ACK 부재를 확인하고 최초 송신 연결을 닫는다. 이후 두 재전송의 ACK 바이트가 같고 HTTP 판 1·감사 1건이 남는다. 별도의 `test_transient_failure_retries_without_duplicate_patient_or_audit`는 Rust·MIR에서 HTTP 응답 유실의 AR과 재전송의 AA, 실제 저장 판 1·감사 1건을 확인한다. [TCP ACK 시험](../../tests/m2/test_network.py#L324) · [HTTP 응답 시험](../../tests/m2/test_network.py#L340) | 양쪽 정식 진입점에서 외부 확인·저널·ACK 경계를 대조한다. 인터페이스별 재전송 합의와 채택한 루프백 한도, P3 전 장애 연습 규약을 별도 인수에 적용한다. [공통 인수](b-a01-acceptance.md) |
| `HZ-M3-A01-05` 감사 버퍼 장애. 기록이 실패했는데 성공으로 알려주거나, 재시도 뒤 감사가 서로 어긋날 수 있다. `RC-M3-A01-05`는 ACK에 필요한 감사와 영수증을 함께 확정하고, 끝나지 않은 작업을 복구할 수 있게 보존한다. | 공유 `Journal.stage`는 감사가 있는 의도를 저장하고 `finish`는 영수증·소유 상태·감사를 한 SQLite 트랜잭션으로 반영한다. `NetworkStores.deliver`에서는 원격 FHIR와 이 로컬 커밋이 별개다. [준비](../../review/m2-equivalence/a01_journal.py#L276) · [확정](../../review/m2-equivalence/a01_journal.py#L348) · [순서](../../review/m2-equivalence/tcp_transport.py#L80) | `test_finish_failure_rolls_back_receipt_audit_and_ownership_together`: SQLite 감사 INSERT 중단 시 영수증·감사 0건과 `attempted` 의도 유지, 재개 뒤 한 번만 확정한다. `test_kill_inside_local_receipt_and_audit_transaction`은 네 워커의 공용 수신기를 도중 종료해 소켓에 ACK가 없고 복구 후 Patient 판 1·감사 1건인 것을 확인한다. [로컬 감사 실패 시험](../../tests/m2/test_restart.py#L544) · [수신기 강제 종료](../../tests/m2/test_restart.py#L369) | 제품 감사 채널·버퍼의 실제 기록 실패, 수신·전달의 보류와 재개, ACK/경보 정책을 제품 경계에서 확인한다. 별도 TCP 회귀에서 감사 INSERT 실패 때 ACK 없이 종료했으며 원격 Patient 판 1은 남았다. [TCP 장애와 복구](#a01-로컬-감사-쓰기-실패와-복구) · [감사 정책](../05-network-hl7.ko.md#56-감사-로그) · [HZ-P0-15](../../spec/p0-hazards.md) |
| `HZ-M3-A01-06` 시연 산출물의 운영 사용. 훈련 경로를 실운영으로 배치하면 합성 동작이 실제 환자 등록으로 이어질 수 있다. `RC-M3-A01-06`은 MSH-11 T/D만 받아들이고 시연 표지를 보이며 MVP 시연판에 서명하지 않는다. | Rust `validate`·Salus `classify`가 처리 ID를 제한한다. Rust의 직접 진입점은 stderr로 `synthetic demo`를 출력한다. 공개 `rehearse.py`는 별도의 터미널 시작 표지를 보이고, 공유 워커 어댑터가 내부 워커의 stderr를 처리하는 방식은 유지한다. [Rust 검사](../../review/m2-equivalence/processor.rs#L74) · [Salus 검사](../../review/m2-equivalence/admission.sal#L73) · [Rust 표지](../../review/m2-equivalence/processor.rs#L399) · [워커 어댑터](../../review/m2-equivalence/salus_transport.py#L73) | 등록 `retry-and-rejection`은 네 실행에서 T/D 수락, P의 AR과 기대 Patient·감사만 남는지 검사한다. `A01Rehearsal.raw`는 직접 Rust 실행의 합성 시연 표지와 stderr의 합성 환자 식별자 부재를 검사한다. [네 실행기 시험](../../tests/m2/test_salus.py#L63) · [Rust 직접 실행](../../tests/m2/test_rehearsal.py#L57) | 제품 진입점의 시작 표지, 시연 산출물의 release 프로필·무서명 증거, 허용 파일·소켓과 합성 PHI 표시 검사, 제품별 검토가 남아 있다. [MVP 기준 3–7](../08-roadmap.ko.md#89-첫-마일스톤mvp의-정의) |

## A01 발급처·처리 ID의 교차 실행

후속 기준판 `e7b4b91`에서 여섯 원문을 Rust와 Salus AST·MIR·네이티브의 실제 워커에 보냈다. 같은 합성 외부 ID를 타 발급처로 보낸 요청을 허용 발급처의 등록 전후에 하나씩 배치했다. 원문 제어 ID는 요청마다 다르며 송신 시설과 수신 시설도 서로 다르다. 처리 ID `P`는 별도의 새 환자 식별자를 썼다. 각 ACK가 도착한 뒤에만 다음 요청을 보내어 저장 효과를 관찰했다.

| 순서 | 요청 | 상관 ACK | 누적 Patient PUT |
|---|---|---|---:|
| 1 | 외부 ID A, 다른 발급처, 훈련 T | AR | 0 |
| 2 | 외부 ID A, 허용 발급처, 훈련 T | AA | 1 |
| 3 | 외부 ID A, 같은 비허용 발급처, 훈련 T | AR | 1 |
| 4 | 별도 새 외부 ID, 허용 발급처, 운영 P | AR | 1 |
| 5 | 외부 ID A, 새 제어 ID, 디버깅 D | AA | 1 |
| 6 | 외부 ID B, 허용 발급처, 훈련 T | AA | 2 |

최종 Patient는 A·B 두 건으로 각각 판 1이다. 공용 FHIR 목 서버에 저장한 본문·이력과 수신기가 다시 읽은 전체 Patient를 고정 기대값과 대조한다. 감사 세 건은 A → A → B를 가리켜야 한다. 등록 두 사례에서 이미 검사하는 재전송은 추가하지 않았다. 이 시험은 합성 단일 발급처의 거부 정책과 공유 TCP·저장 경계를 확인한다. 타 발급처 환자를 자동으로 분리 등록하는 동작은 이 시제품의 인수 범위 밖이다. [새 실행 시험](../../tests/m2/test_restart.py#L621) · [등록 사례와 현 호스트 범위](m2-a01-equivalence.md)

## A01 로컬 감사 쓰기 실패와 복구

후속 기준판 `aeb0aa1`에서 Rust와 Salus AST·MIR·네이티브의 공유 TCP 수신기로 같은 합성 A01을 보냈다. FHIR 저장 확인 뒤 `Journal.finish`에 들어갔을 때 SQLite 임시 트리거로 감사 INSERT를 중단했다. 실제 SQLite 오류를 확인한 경우만 시험 표지를 남겼다. 기존 강제 종료 시험의 COMMIT 직전 중단과는 다른 장애다.

- 첫 소켓에서는 ACK 바이트가 하나도 없었고 수신기는 종료 코드 7로 끝났다. 관측 파일은 없었다. 읽기 전용 SQL에서 영수증과 확정 감사는 0건이고, 원문·예정 ACK·감사가 담긴 의도와 `attempted` 상태가 남았다. FHIR의 실제 GET과 이력은 기대 Patient 판 1을 반환했다.
- 같은 FHIR 서버와 저널에서 장애 없이 다시 시작했다. 수신 대기 신호 전에 의도는 비워지고 예정 감사가 한 번 확정됐다. 원문을 두 번 더 보내자 의도에 저장된 예정 ACK와 바이트가 같은 본문을 담은 상관 AA 프레임 두 건이 왔다. 총 PUT 한 건, 전체 Patient 판 1, 영수증과 감사 각각 한 건을 확인했다.

무결성 오류에 의한 이 종료는 유지한다. M2의 로컬 저널 오류 가운데 트랜잭션 시작 전의 확인된 SQLite 쓰기 경합만 상관 AR로 응답한다. 제품 감사 버퍼의 장애 분류와 운영 경보 정책은 별도 검증이다. [M2 경합 분류](m2-a01-equivalence.ko.md#m2-로컬-확정-시작-경합) · [실제 TCP 회귀](../../tests/m2/test_restart.py#L688) · [감사 통제 설계](../05-network-hl7.ko.md#56-감사-로그)

## A01 문자셋 경계

HL7 v2.5.1 §2.15.9.18에서 MSH-18을 비우면 ASCII가 기본값이다. 명시 ASCII도 표준 표기다. M2 합성 A01의 더 좁은 프로파일은 MSH-13 이후의 값이 모두 비어 있는 입력만 받는다. 초기 구현은 MSH-18이 없는 UTF-8 이름을 수락하고 이름을 버린 채 Patient를 등록했다. 기준판 `2e95101`의 네 워커에서 이 동작을 시험으로 확인했다. 수정 후에는 해독된 원문에서 인쇄 가능한 ASCII와 세그먼트 CR을 확인한다. [HL7 v2.5.1 제2장](https://www.hl7.eu/HL7v2x/v251/std251/ch02.html) · [Salus의 HL7 문자셋 설계](../05-network-hl7.md#52-hl7-v2)

| 새 원문의 조건 | 고정 기대값 |
|---|---|
| MSH-18 생략, ASCII 식별자와 이름 | 송수신처를 뒤집은 상관 AA. 합성 식별자의 Patient 판 1과 등록 감사·영수증 각 한 건. |
| MSH-18 생략, UTF-8의 `힣^漢字` 이름 또는 `힣` 식별자 | 상관 AR. Patient·감사·영수증 효과 없음. |
| 명시 `UNICODE UTF-8`와 UTF-8 이름, 명시 `KS X 1001` 또는 `ASCII`와 ASCII 본문 | 현재 프로파일의 명시 선언 거부로 상관 AR. 저장 효과 없음. |
| 명시 `KS X 1001`로 보낸 실제 EUC-KR 이름, 또는 잘린 UTF-8 | 전송 계층에서 원문 전체를 엄격히 읽을 수 없어 ACK가 없음. 저장 효과 없음. |
| MSH-10 누락 또는 비ASCII 제어 ID | 허용된 상관 ID를 얻을 수 없어 ACK가 없음. 저장 효과 없음. |

같은 TCP 원문으로 Rust와 Salus AST·MIR·네이티브를 실행했다. 거부·무응답 요청마다 원격 PUT은 0건이며, 마지막 정상 요청의 Patient를 HTTP로 다시 읽고, 목 서버의 저장 이력과 수신기의 감사·확정 저널에 기대한 한 건만 있는지 확인했다. 새 원문에는 문자셋을 분류한다. 같은 실행에서 이미 수락한 키와 다른 원문이 충돌하면 기존 규칙대로 ACK 없이 연결을 닫고, 정확히 같은 원문에는 같은 프레임을 재전송한다. M2는 ASCII 이름도 Patient에 매핑하지 않는다. 명시 문자셋 수신, 인터페이스 기본 문자셋 예외, `Phi` 이름의 FHIR 전달은 P3에서 별도 확인한다. [교차 실행 시험](../../tests/m2/test_restart.py#L799) · [합성 이름의 바이트 자료](../../review/m1-hl7/README.ko.md#합성-원시-hl7-말뭉치)

수신기는 시작할 때 내용이 바뀌지 않은 워커 파일·실행 인자의 다이제스트와 FHIR 주소를 기존 저널의 바인딩과 대조한다. 값이 다르면 종료 코드 6으로 닫고 이전 요청을 재생하지 않는다. 합성 워커의 이 수정은 Rust·네이티브 실행 파일과 AST/MIR 소스 바이트를 바꾸므로 이전 워커의 저널에는 기존 바인딩 거부 규칙이 적용된다. 이는 로컬 실행 자료의 일치 검사이며 서명 기반 인증으로 사용하지 않는다. 동일 바인딩의 재시작은 정확한 원문에만 보류 의도 또는 영수증을 재사용한다. [워커 바인딩](../../review/m2-equivalence/tcp_transport.py#L46) · [바뀐 워커 거부와 복원 후 재전송](../../tests/m2/test_restart.py#L587) · [네 실행의 재시작](../../tests/m2/test_restart.py#L420)

## A01 시연 시작 표지

공개 A01 리허설 명령은 인자를 확인한 뒤, 빌드·연결·송신 전에 운영자 터미널의 stderr에 `Salus M2 A01 synthetic demo. For training and debugging only. Do not use in production.`을 한 줄 출력한다. 터미널은 stderr의 `isatty()`로 판별한다. stdout의 JSON 형식과 내용, stderr가 파이프나 파일인 실행에 별도 표지가 없는 점, 내부 TCP 수신기의 READY와 워커 프로토콜은 기존 계약을 유지한다. Rust 바이너리의 직접 실행에는 기존 표지가 있다.

기준판 `37ea239`에서 먼저 추가한 시험 두 건은 시작 전 표지 부재로 실패했다. 수정 뒤 실제 가상 터미널을 stderr로 연결한 공개 명령은 고정 표지 한 줄과 기존 stdout JSON을 냈고, 두 스트림을 파이프로 수집한 공개 명령의 stderr는 비어 있었다. 실행 함수에 들어서는 시점의 독립 확인은 표지가 먼저 쓰인 것도 확인한다. 제품 배포 식별·무서명은 별도 인수 조건이다. [공개 리허설](../../review/m2-equivalence/rehearse.py) · [표지 회귀](../../tests/m2/test_rehearsal.py#L325)

## Salus A01 분류기 추적

`admission.salproj`는 실제 워커의 `admission.sal`과 별도 요구사항 목록을 읽는다. `main`이 호출하는 `classify`에 요구사항 `#[req]`와 범위가 좁은 `#[risk_control]`을 붙였다. 같은 파일의 세 `#[test]`가 고정 예제에서 그 함수를 호출하며 결과 코드와 식별자를 두 ID에 연결한다. [검증 프로젝트](../../review/m2-equivalence/admission.salproj) · [요구사항 목록](../../review/m2-equivalence/admission.requirements.txt) · [실제 분류 함수](../../review/m2-equivalence/admission.sal#L73)

| 요구사항·통제의 공통 ID 끝부분 | 분류기에 고정한 기대값 |
|---|---|
| `01-ISSUER` | `SYNTH^MR`의 합성 식별자는 AA와 원래 ID다. 다른 발급처, 누락 발급처, 다른 식별자 유형은 AR과 빈 식별자다. |
| `03-ASCII` | ASCII 원문의 MSH-18 생략과 빈 필드는 AA다. 비ASCII 이름·식별자와 명시 ASCII·UTF-8·KS X 1001 선언은 AR과 빈 식별자다. |
| `06-MODE` | T·D는 AA와 원래 ID다. P·다른 처리 ID는 AR과 빈 식별자다. |

```sh
compiler/prototype/build/salus trace --json review/m2-equivalence/admission.salproj
compiler/prototype/build/salus verify review/m2-equivalence/admission.salproj
```

기준판 `c0333df`에 시험과 요구사항 목록만 둔 상태에서 `verify`는 대응 구현이 누락된 세 ID에 `E_TRACE_IMPLEMENTATION`을 냈다. 같은 ID를 목록과 위험 속성 양쪽에 쓰면 `E_TRACE_CONFLICT`가 나므로 `REQ-…`와 `RC-…`를 나누었다. 최종 검증은 추적 6 ID·누락 0건과 AST·MIR·네이티브의 시험 3건 통과를 보고했다. 기존 M2 CI가 이 프로젝트의 정적 링크와 실제 검증을 실행한다. [M2 통합 확인](../../tests/m2/test_salus.py#L201)

이 변경은 분류기 본문을 그대로 두지만 워커 소스의 바이트를 바꾼다. 같은 경로의 임시 워커로 이 호스트에서 이전·새 네이티브 산출물의 SHA-256도 달랐다. 세 Salus 실행에서 이전 판으로 만든 저널을 새 워커가 종료 코드 6으로 거부했다. 해당 이전 소스·실행 파일을 다시 두면 원래 ACK가 바이트 단위로 재사용됐고 원격 PUT은 전체 한 건이었다. 기본 바인딩과 재생 정책은 유지한다. 다른 빌드의 네이티브 파일 SHA까지 고정한 결과는 아니다. [바인딩 구현](../../review/m2-equivalence/tcp_transport.py#L46) · [기존 재시작 사례](../../tests/m2/test_restart.py#L587)

## 재현과 정식 추적

macOS arm64의 Python 3.9.6, Rust 1.90.0과 일반 Salus 빌드에서 아래 명령으로 기준판의 M2 66건과 M1 HL7 원시 판독 8건이 통과했다. 발급처·처리 ID 시험을 더한 실행에서 M2 67건, 로컬 감사 장애를 추가한 실행에서는 68건이 통과했다. 문자셋을 추가한 실행에서 M2 72건, 시연 시작 표지를 추가한 실행에서 74건, 분류기 추적 검증을 포함한 실행에서 75건이 통과했다. 등록 A01은 저장소의 ACK·Patient·감사 기대값으로 각 실행을 따로 대조한다. 다른 행은 각 링크가 가리키는 고정 자극과 단언을 근거로 삼는다. M1의 파일 판독은 인코딩과 필드의 독립 대조에 한한다.

```sh
python3 -IB -m unittest discover -s tests/m2 -p 'test_*.py'
python3 -IB -m unittest discover -s tests/m1 -p test_hl7_corpus.py
```

위 세 ID 쌍은 합성 워커의 분류기 통제다. 바이트 디코딩과 ACK의 송수신·상관 관계, Patient 투입·감사 저장, 공개 터미널 표지와 배포·서명은 이 Salus 시험의 범위 밖이다. TCP와 Rust 참조의 Python 회귀는 명령과 독립 기대값을 가진 외부 증거로 연결한다. 제품 구현에는 §7.3의 실제 소스 속성과 검증 시험을 별도로 등록한다. [CLI 계약 시험](../../tests/prototype/test_cli_contract.py#L1129) · [추적성 계약](../07-regulatory.ko.md#73-추적성) · [실제 추적 명령](../usage.ko.md#위해-통제-하나를-검증하기)

정식 M3 MVP 분석과 M2 참조 인수, 시작판·업무 범위, 현장 장애 연습 규약은 P3 전 확인 항목이다. 실제 인·시나 리뷰 결함은 이 시험에 계상하지 않았고, 도메인·사용적합성 승인과 P3 착수 및 G3 통과를 판정하지 않았다. [M2·M3 의존성](m1-readiness.ko.md#m2m3-및-다음-단계) · [가설 B 비용 기록](mvp-authoring-cost.md) · [G3 관문](../08-roadmap.ko.md#833-관문)
