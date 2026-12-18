# language: ko
# 위해 행에 연결한 사례: case:hl7-required-fields-ack(tests/run/p0-hl7-required-fields-ack.sal. MSH-10 누락,
# PID-3 누락, ORM^O01의 ORC-2 누락에 대한 AE와 유효한 ADT^A01/ORM^O01에 대한 AA를 세 실행기에서 확인).
@HZ-P0-17
기능: 수신 HL7 파싱과 필수 필드 누락 시 AE 반환
  통제: 필수 식별·오더 필드 누락에 AE를 반환하는지 프로토콜 경계에서 확인한다.
  구절 1: 필수 식별 필드가 빠진 메시지에는 AE를 반환하고 갖춘 메시지에는 AA를 반환한다
  구절 2: 오더 메시지에 필수 오더 필드가 빠지면 AE를 반환하고 갖추면 AA를 반환한다

  배경:
    조건 다음 Salus 소스가 있다
      """
      module t;
      import salus.hl7;

      fn boundary_ack(raw: str) -> str {
          match hl7::parse(raw) {
              Err(_) => "AE:E_PARSE",
              Ok(msg) => {
                  let pid3 = msg.patient_id().unwrap_or("");
                  if text::byte_len(pid3) == 0 {
                      let ack = hl7::build_ack(&msg, "AE", "MISSING_PID3", "GW", "HOSP").unwrap_or("MSA|AE|UNKNOWN|MISSING_PID3");
                      if text::contains(ack, "MSA|AE|") { return "AE:MISSING_PID3"; }
                      return "ERR";
                  }
                  if msg.message_type() == "ORM^O01" {
                      let orc2 = msg.field("ORC", 2).unwrap_or("");
                      if text::byte_len(orc2) == 0 {
                          let ack = hl7::build_ack(&msg, "AE", "MISSING_ORDER", "GW", "HOSP").unwrap_or("MSA|AE|UNKNOWN|MISSING_ORDER");
                          if text::contains(ack, "MSA|AE|") { return "AE:MISSING_ORDER"; }
                          return "ERR";
                      }
                  }
                  let ack = hl7::build_ack(&msg, "AA", "ACCEPTED", "GW", "HOSP").unwrap_or("");
                  if text::contains(ack, "MSA|AA|") { return "AA:ACCEPTED"; }
                  "ERR"
              },
          }
      }

      fn main() {
          let sel = text::field(io::read_line(), "\n", 0);
          if sel == "missing_ctrl" {
              io::println(boundary_ack("MSH|^~\\&|HIS|HOSP|GW|HOSP|20260101120000||ADT^A01||P|2.5.1\rPID|1||MRN-1\r"));
          } else if sel == "missing_pid" {
              io::println(boundary_ack("MSH|^~\\&|HIS|HOSP|GW|HOSP|20260101120000||ADT^A01|CTL-1|P|2.5.1\rPID|1||\r"));
          } else if sel == "valid_adt" {
              io::println(boundary_ack("MSH|^~\\&|HIS|HOSP|GW|HOSP|20260101120000||ADT^A01|CTL-2|P|2.5.1\rPID|1||MRN-2\r"));
          } else if sel == "missing_orc" {
              io::println(boundary_ack("MSH|^~\\&|HIS|HOSP|GW|HOSP|20260101120000||ORM^O01|CTL-3|P|2.5.1\rPID|1||MRN-3\rORC|NW|\r"));
          } else {
              io::println(boundary_ack("MSH|^~\\&|HIS|HOSP|GW|HOSP|20260101120000||ORM^O01|CTL-4|P|2.5.1\rPID|1||MRN-4\rORC|NW|ORD-4\r"));
          }
      }
      """

  @구절-1
  시나리오 개요: 식별 필드 유무(<입력>)에 따라 ACK 판정(<결과>)이 갈린다
    조건 표준 입력이 다음과 같다
      """
      <입력>
      """
    만일 네 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      <결과>
      """
    그리고 진단이 없다
    그리고 네 실행기의 결과가 같다

    예:
      | 입력         | 결과            |
      | missing_ctrl | AE:E_PARSE      |
      | missing_pid  | AE:MISSING_PID3 |
      | valid_adt    | AA:ACCEPTED     |

  @구절-2
  시나리오 개요: 오더 메시지 필수 오더 필드 유무(<입력>)에 따라 ACK 판정(<결과>)이 갈린다
    조건 표준 입력이 다음과 같다
      """
      <입력>
      """
    만일 네 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      <결과>
      """
    그리고 진단이 없다
    그리고 네 실행기의 결과가 같다

    예:
      | 입력        | 결과             |
      | missing_orc | AE:MISSING_ORDER |
      | valid_orm   | AA:ACCEPTED      |
