# language: ko
# 위해 행에 연결한 사례: case:units-display-entry(tests/run/p0-units-display-entry.sal. salus.clinical.units의
# format_dose 선행 0/후행 0 정책, format_measurement 원본 정밀도 보존, parse_entry 단위 필수 및 ISMP 금지 약어 거부를 세 실행기에서 확인).
@HZ-P0-14
기능: 단위 표시·정밀도 정책과 임상 입력 거부
  통제: 표시·입력 API의 단위·정밀도 정책과 입력 거부를 검증한다. 실제 화면은 사용적합성 검토에서 확인한다.
  구절 1: 표시·입력 API의 단위·정밀도 정책과 입력 거부를 검증한다
  구절 2: 실제 화면은 사용적합성 검토에서 확인한다
  근거 없음 2: 실제 제품 화면의 단위 표시·입력 사용적합성은 제품별 사용적합성 엔지니어링 검토(IEC 62366) 범위이며 처리계·라이브러리 자동 시험의 대상이 아니다

  배경:
    조건 다음 Salus 소스가 있다
      """
      module t;
      import salus.clinical.units;

      fn main() {
          let sel = text::field(io::read_line(), "\n", 0);
          let strict = units::strict_aliases();
          let aliases = units::clinical_aliases(true, true, true);
          if sel == "dose_leading_trailing" {
              let a = units::format_dose(".5", "mg").unwrap_or("ERR");
              let b = units::format_dose("5.00", "mL").unwrap_or("ERR");
              io::println(f"{a}; {b}");
          } else if sel == "measurement_precision" {
              let a = units::format_measurement(".50", "mL").unwrap_or("ERR");
              let b = units::format_measurement("1.50", "mm").unwrap_or("ERR");
              io::println(f"{a}; {b}");
          } else if sel == "reject_unitless_and_nonpos" {
              let u = units::parse_entry("500", &strict).is_err();
              let z = units::format_dose("0", "mg").is_err();
              let n = units::format_dose("-2", "mg").is_err();
              if u && z && n { io::println("REJECTED"); } else { io::println("BAD"); }
          } else if sel == "reject_ismp_forbidden" {
              let a = units::format_dose("5", "cc").is_err();
              let b = units::format_dose("10", "U/mL").is_err();
              let c = units::format_dose("10", "IU/L").is_err();
              let d = units::format_dose("1", "qd").is_err();
              if a && b && c && d { io::println("REJECTED"); } else { io::println("BAD"); }
          } else {
              let p1 = units::parse_entry("10.0 ml", &aliases);
              let p2 = units::parse_entry("120.0 mmHg", &aliases);
              match p1 {
                  Ok(v1) => {
                      match p2 {
                          Ok(v2) => io::println(f"{v1.dose_display}; {v2.measurement_display}"),
                          Err(_) => io::println("ERR"),
                      }
                  },
                  Err(_) => io::println("ERR"),
              }
          }
      }
      """

  @구절-1
  시나리오 개요: 임상 단위 표시·입력 정책(<입력>)은 지정된 결과(<결과>)를 낸다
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
      | 입력                       | 결과                   |
      | dose_leading_trailing      | 0.5 mg; 5 mL           |
      | measurement_precision      | 0.50 mL; 1.50 mm       |
      | reject_unitless_and_nonpos | REJECTED               |
      | reject_ismp_forbidden      | REJECTED               |
      | allowed_aliases            | 10 mL; 120.0 mm[Hg]    |
