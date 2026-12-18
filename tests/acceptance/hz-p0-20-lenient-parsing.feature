# language: ko
# 위해 행에 연결한 사례: case:hl7-lenient-profile(tests/run/p0-hl7-lenient-profile.sal. HL7의 허용 설정 유무에 따른
# 경고 대 거부 및 디코딩 오류의 조용한 대체 차단을 세 실행기에서 확인).
@HZ-P0-20
기능: 관대한 파싱 프로파일의 허용 경계와 디코딩 오류 차단
  통제: HL7은 인터페이스가 허용한 편차만 경고와 함께 받는다. DICOM은 데이터세트를 해석할 수 없으면 거부하고, 해석 가능한 편차를 기록해 보존한 뒤 사용 시에는 엄격하게 검증한다. 두 경로에서 디코딩 오류를 조용히 대체하지 않는다.
  구절 1: HL7은 인터페이스가 허용한 편차만 경고와 함께 받는다
  구절 2: DICOM은 데이터세트를 해석할 수 없으면 거부하고, 해석 가능한 편차를 기록해 보존한 뒤 사용 시에는 엄격하게 검증한다
  근거 없음 2: DICOM Part 10 바이너리 데이터세트 파싱과 VR 불일치 보존은 외부 바이너리 픽스처와 네이티브 FFI 경계가 필요해 순수 Salus 수용 시나리오 범위 밖이며 tests/dicom/ 회귀 묶음에서 별도로 검증한다
  구절 3: 두 경로에서 디코딩 오류를 조용히 대체하지 않는다

  배경:
    조건 다음 Salus 소스가 있다
      """
      module t;
      import salus.hl7;

      fn parse_hl7_profile(raw: str, allow_missing_msh12: bool) -> str {
          match hl7::parse(raw) {
              Err(e) => f"REJECT:{e.code}",
              Ok(msg) => {
                  if text::byte_len(msg.version()) == 0 {
                      if allow_missing_msh12 {
                          trace::audit("hl7.lenient.warn deviation=missing_msh12");
                          return "WARN:MISSING_MSH12";
                      }
                      return "REJECT:E_MISSING_MSH12";
                  }
                  "OK"
              },
          }
      }

      fn main() {
          let sel = text::field(io::read_line(), "\n", 0);
          let missing_ver = "MSH|^~\\&|HIS|HOSP|GW|HOSP|20260101120000||ADT^A01|CTL-1|P\rPID|1||MRN-1\r";
          let bad_msh2 = "MSH|^^\\&|HIS|HOSP|GW|HOSP|20260101120000||ADT^A01|CTL-2|P|2.5.1\rPID|1||MRN-2\r";
          if sel == "strict_missing_ver" {
              io::println(parse_hl7_profile(missing_ver, false));
          } else if sel == "lenient_missing_ver" {
              io::println(parse_hl7_profile(missing_ver, true));
          } else if sel == "bad_msh2" {
              io::println(parse_hl7_profile(bad_msh2, true));
          } else {
              io::println(parse_hl7_profile("NO_MSH|1|2", true));
          }
      }
      """

  @구절-1
  시나리오: 설정된 HL7 편차는 경고·감사 줄과 함께 받고 미설정 시 거부한다
    조건 표준 입력이 다음과 같다
      """
      lenient_missing_ver
      """
    만일 네 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      WARN:MISSING_MSH12
      """
    그리고 감사 줄은 차례대로 다음과 같다
      | hl7.lenient.warn deviation=missing_msh12 |
    그리고 진단이 없다
    그리고 네 실행기의 결과가 같다

  @구절-1
  시나리오: 인터페이스 허용 설정이 없으면 동일한 HL7 편차를 거부한다
    조건 표준 입력이 다음과 같다
      """
      strict_missing_ver
      """
    만일 네 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      REJECT:E_MISSING_MSH12
      """
    그리고 감사 줄이 없다
    그리고 진단이 없다
    그리고 네 실행기의 결과가 같다

  @구절-3
  시나리오 개요: HL7 디코딩 오류(<입력>)는 관대한 설정에서도 조용히 대체하지 않고 거부한다(<결과>)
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
      | 입력     | 결과               |
      | bad_msh2 | REJECT:E_HL7_ENC   |
      | no_msh   | REJECT:E_HL7_NO_MSH |
